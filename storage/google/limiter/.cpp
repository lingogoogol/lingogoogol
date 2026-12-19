module storage.google.limiter;

import std;

namespace
{
    // How long to hold back after the given number of refusals in a row: 1, 2, 4 ...
    // seconds, at most `limit`. Accounts that were refused together would all try
    // again at the same moment, so from the second refusal on each waits up to a
    // quarter longer, depending on its name. With a limit of one second every
    // refusal waits exactly one second.
    auto backoff_wait(std::size_t refusals, std::string_view key, std::chrono::milliseconds limit)
        -> std::chrono::milliseconds
    {
        constexpr std::chrono::milliseconds first{ 1000 };
        if (limit <= first || refusals <= 1) return first;
        auto wait = first;
        for (std::size_t n{ 1 }; n < refusals && wait < limit; ++n) wait *= 2;
        wait = std::min(wait, limit);
        return wait + wait * static_cast<long long>(std::hash<std::string_view>{}(key) % 251) / 1000;
    }
}

auto google_rate_limiter_t::lease_t::release() noexcept -> void
{
    if (m_limiter)
    {
        m_limiter->release_slot(m_project, m_account);
        m_limiter = nullptr;
    }
}

auto google_rate_limiter_t::instance() -> google_rate_limiter_t&
{
    static google_rate_limiter_t singleton{};
    return singleton;
}

google_rate_limiter_t::google_rate_limiter_t()
    : m_config{}
{}

google_rate_limiter_t::google_rate_limiter_t(config_t config)
    : m_config{ config }
{}

auto google_rate_limiter_t::set_clock_for_test(
    std::function<std::chrono::steady_clock::time_point()> clock_fn) -> void
{
    std::lock_guard lock{ m_mutex };
    m_clock = std::move(clock_fn);
}

auto google_rate_limiter_t::configure(config_t config) -> void
{
    std::lock_guard lock{ m_mutex };
    m_config = config;
}

auto google_rate_limiter_t::now_locked() const -> std::chrono::steady_clock::time_point
{
    return m_clock ? m_clock() : std::chrono::steady_clock::now();
}

auto google_rate_limiter_t::try_acquire(const std::string& project, const std::string& account)
    -> std::optional<lease_t>
{
    std::lock_guard lock{ m_mutex };
    const auto now = now_locked();

    auto* proj = project.empty() ? nullptr : &m_projects[project];
    if (proj && proj->window == 0) proj->window = m_config.proj_init;
    auto* sa = account.empty() ? nullptr : &m_accounts[account];
    if (sa && sa->window == 0) sa->window = m_config.sa_init;

    if (proj && (now < proj->cooldown_until || proj->inflight >= proj->window))
        return std::nullopt;
    if (sa && (now < sa->cooldown_until || sa->inflight >= sa->window))
        return std::nullopt;

    if (proj) ++proj->inflight;
    if (sa) ++sa->inflight;
    return lease_t{ this, project, account };
}

auto google_rate_limiter_t::release_slot(const std::string& project, const std::string& account) noexcept -> void
{
    std::lock_guard lock{ m_mutex };
    if (!project.empty())
    {
        if (auto it = m_projects.find(project); it != m_projects.end() && it->second.inflight > 0)
            --it->second.inflight;
    }
    if (!account.empty())
    {
        if (auto it = m_accounts.find(account); it != m_accounts.end() && it->second.inflight > 0)
            --it->second.inflight;
    }
}

auto google_rate_limiter_t::record_success(const std::string& project, const std::string& account,
                                           bool clears_account_quota) -> void
{
    std::lock_guard lock{ m_mutex };
    auto reward = [](bucket_t& bucket, std::size_t init_win, std::size_t max_win, bool clear_quota)
    {
        if (bucket.window == 0) bucket.window = init_win;
        bucket.refusals = 0;
        bucket.auth_degraded_until = {};
        if (clear_quota) bucket.quota_exhausted_until = {};
        // Slow start: until the first limit is seen, a window that is really in
        // use doubles every round. One slot per round would need minutes to reach
        // the rate the server accepts.
        if (bucket.last_shrink == std::chrono::steady_clock::time_point{} &&
            bucket.inflight * 2 >= bucket.window)
        {
            bucket.success_streak = 0;
            bucket.window = std::min(max_win, bucket.window + 1);
            return;
        }
        if (++bucket.success_streak >= bucket.window)
        {
            bucket.success_streak = 0;
            bucket.window = std::min(max_win, bucket.window + 1);
        }
    };
    if (!project.empty()) reward(m_projects[project], m_config.proj_init, m_config.proj_max, false);
    if (!account.empty()) reward(m_accounts[account], m_config.sa_init, m_config.sa_max, clears_account_quota);
}

auto google_rate_limiter_t::record_rate_limit(const std::string& project, const std::string& account,
                                              std::chrono::seconds retry_after, bool project_scoped) -> void
{
    std::lock_guard lock{ m_mutex };
    const auto now = now_locked();
    auto penalize = [&](bucket_t& bucket, std::string_view key, std::size_t init_win, std::size_t min_win)
    {
        if (bucket.window == 0) bucket.window = init_win;
        if (bucket.last_shrink == std::chrono::steady_clock::time_point{} ||
            now - bucket.last_shrink >= m_config.shrink_debounce)
        {
            bucket.last_shrink = now;
            bucket.window = std::max(min_win, bucket.window / 2);
            bucket.success_streak = 0;
        }
        // A refusal that arrives after the wait is over is one more in a row: the
        // next wait is twice as long. Refusals of requests that were sent before
        // the wait began arrive while it lasts; they only hold it until a second
        // after the last of them, as every refusal did before.
        std::chrono::milliseconds cooldown = std::max<std::chrono::milliseconds>(retry_after, std::chrono::seconds{ 1 });
        if (now >= bucket.cooldown_until)
        {
            if (bucket.refusals < 16) ++bucket.refusals;
            cooldown = std::max(cooldown, backoff_wait(bucket.refusals, key, m_config.backoff_max));
        }
        if (now + cooldown > bucket.cooldown_until)
            bucket.cooldown_until = now + cooldown;
    };
    if (!account.empty()) penalize(m_accounts[account], account, m_config.sa_init, m_config.sa_min);
    if ((project_scoped || m_config.account_limit_holds_project) && !project.empty())
        penalize(m_projects[project], project, m_config.proj_init, m_config.proj_min);
}

auto google_rate_limiter_t::record_quota_exhausted(const std::string& project, const std::string& account,
                                                   std::string_view reason) -> void
{
    std::lock_guard lock{ m_mutex };
    const auto until = now_locked() + std::chrono::minutes{ 10 };
    if (reason == "dailyLimitExceeded")
    {
        if (!project.empty())
        {
            auto& b = m_projects[project];
            if (b.window == 0) b.window = m_config.proj_init;
            b.quota_exhausted_until = std::max(b.quota_exhausted_until, until);
        }
    }
    else
    {
        if (!account.empty())
        {
            auto& b = m_accounts[account];
            if (b.window == 0) b.window = m_config.sa_init;
            b.quota_exhausted_until = std::max(b.quota_exhausted_until, until);
        }
    }
}

auto google_rate_limiter_t::record_auth_error(const std::string& account) -> void
{
    if (account.empty()) return;
    std::lock_guard lock{ m_mutex };
    const auto until = now_locked() + std::chrono::seconds{ 15 };
    auto& b = m_accounts[account];
    if (b.window == 0) b.window = m_config.sa_init;
    b.auth_degraded_until = std::max(b.auth_degraded_until, until);
}

auto google_rate_limiter_t::health(const std::string& project, const std::string& account) const -> health_t
{
    std::lock_guard lock{ m_mutex };
    const auto now = now_locked();
    health_t out{};
    out.window = m_config.sa_init;

    auto apply = [&](const std::map<std::string, bucket_t>& map, const std::string& key,
                     std::size_t init_win, bool update_window)
    {
        const auto it = map.find(key);
        if (it == map.end()) return;
        const auto& b = it->second;
        if (b.quota_exhausted_until > now) out.quota_exhausted = true;
        if (b.auth_degraded_until > now) out.auth_degraded = true;
        if (b.cooldown_until > now)
        {
            out.in_cooldown = true;
            const auto rem = std::chrono::duration_cast<std::chrono::milliseconds>(b.cooldown_until - now);
            if (rem > out.cooldown_remaining) out.cooldown_remaining = rem;
        }
        if (update_window)
        {
            out.window = b.window ? b.window : init_win;
            out.inflight = b.inflight;
            out.refusals = b.refusals;
        }
    };
    if (!project.empty()) apply(m_projects, project, m_config.proj_init, false);
    if (!account.empty()) apply(m_accounts, account, m_config.sa_init, true);
    return out;
}

auto google_rate_limiter_t::project_window(const std::string& project) const -> std::size_t
{
    std::lock_guard lock{ m_mutex };
    const auto it = m_projects.find(project);
    return (it == m_projects.end() || it->second.window == 0) ? m_config.proj_init : it->second.window;
}

auto google_rate_limiter_t::account_window(const std::string& account) const -> std::size_t
{
    std::lock_guard lock{ m_mutex };
    const auto it = m_accounts.find(account);
    return (it == m_accounts.end() || it->second.window == 0) ? m_config.sa_init : it->second.window;
}

auto google_rate_limiter_t::inflight(const std::string& project, const std::string& account) const
    -> std::pair<std::size_t, std::size_t>
{
    std::lock_guard lock{ m_mutex };
    const auto p = m_projects.find(project);
    const auto a = m_accounts.find(account);
    return {
        p == m_projects.end() ? 0 : p->second.inflight,
        a == m_accounts.end() ? 0 : a->second.inflight
    };
}
