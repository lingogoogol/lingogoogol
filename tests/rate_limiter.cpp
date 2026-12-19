import std;
import storage.google.limiter;

auto main() -> int
{
    try
    {
        auto check = [](bool ok, const char* message) {
            if (!ok) throw std::runtime_error{message};
        };
        const auto base_t = std::chrono::steady_clock::time_point{ std::chrono::seconds{ 5000 } };
        std::atomic<std::int64_t> offset_ms{ 0 };

        google_rate_limiter_t::config_t cfg{};
        cfg.sa_init = 4;
        cfg.sa_min = 1;
        cfg.sa_max = 8;
        cfg.proj_init = 6;
        cfg.proj_min = 2;
        cfg.proj_max = 12;
        cfg.shrink_debounce = std::chrono::milliseconds{ 500 };

        google_rate_limiter_t limiter{ cfg };
        limiter.set_clock_for_test([&] { return base_t + std::chrono::milliseconds{ offset_ms.load() }; });

        // Window limit & RAII lease cleanup.
        {
            std::vector<google_rate_limiter_t::lease_t> leases;
            for (int i = 0; i < 4; ++i)
            {
                auto l = limiter.try_acquire("projA", "sa1@projA");
                check(l.has_value(), "Failed to acquire initial SA lease.");
                leases.push_back(std::move(*l));
            }
            check(!limiter.try_acquire("projA", "sa1@projA").has_value(), "Exceeded SA window 4.");
            const auto inf = limiter.inflight("projA", "sa1@projA");
            check(inf.first == 4 && inf.second == 4, "Unexpected inflight counts.");
        }
        check(limiter.inflight("projA", "sa1@projA").second == 0, "RAII lease did not release slot.");

        // Debounced burst shrink: 3x 429 at same timestamp halves window ONCE (4 -> 2).
        limiter.record_rate_limit("projA", "sa1@projA", std::chrono::seconds{ 2 }, false);
        limiter.record_rate_limit("projA", "sa1@projA", std::chrono::seconds{ 2 }, false);
        limiter.record_rate_limit("projA", "sa1@projA", std::chrono::seconds{ 2 }, false);
        check(limiter.account_window("sa1@projA") == 2, "Multiple 429s in one round shrank window more than once.");
        check(!limiter.try_acquire("projA", "sa1@projA").has_value(), "Cooldown did not block try_acquire.");

        // After cooldown, 1 full round (2 successes) grows window 2 -> 3.
        offset_ms.store(2500);
        check(limiter.try_acquire("projA", "sa1@projA").has_value(), "Cooldown did not expire at +2.5s.");
        limiter.record_success("projA", "sa1@projA");
        check(limiter.account_window("sa1@projA") == 2, "Window grew before full round.");
        limiter.record_success("projA", "sa1@projA");
        check(limiter.account_window("sa1@projA") == 3, "Window did not grow after full round.");

        using namespace std::chrono_literals;
        limiter.record_rate_limit("projA", "sa1@projA", 0s);
        check(limiter.try_acquire("projA", "sa2@projA").has_value(), "Account limit blocked another account");
        offset_ms.store(3500);
        limiter.record_rate_limit("projA", "sa1@projA", 0s);
        auto health = limiter.health("projA", "sa1@projA");
        check(health.cooldown_remaining >= 2s && health.cooldown_remaining <= 2500ms,
              "Repeated refusals did not back off");
        offset_ms.store(6500);
        limiter.record_rate_limit("projA", "sa1@projA", 12s, true);
        check(!limiter.try_acquire("projA", "sa2@projA"), "Project cooldown did not block dispatch");
        check(limiter.try_acquire("projB", "sa3@projB").has_value(), "Unrelated project was blocked");
        offset_ms.store(18499);
        check(!limiter.try_acquire("projA", "sa2@projA"), "Retry-After ended early");
        offset_ms.store(18500);
        check(limiter.try_acquire("projA", "sa2@projA").has_value(), "Retry-After did not expire");
        limiter.record_quota_exhausted("projA", "sa1@projA", "dailyLimitExceeded");
        // Quota status guides routing. Dispatch slots also serve reads and recovery probes.
        check(limiter.health("projA", "sa2@projA").quota_exhausted, "Project quota not visible to other accounts");
        check(!limiter.health("projB", "sa3@projB").quota_exhausted, "Unrelated project marked exhausted");
        limiter.record_success("projA", "sa1@projA");
        check(limiter.health("projA", "sa2@projA").quota_exhausted, "Read cleared project quota");
        offset_ms.fetch_add(600000);
        check(!limiter.health("projA", "sa2@projA").quota_exhausted, "Stale project quota status");
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
