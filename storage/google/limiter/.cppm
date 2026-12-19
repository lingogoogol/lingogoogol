export module storage.google.limiter;

import std;

export
{
    struct google_rate_limiter_config_t
    {
        // Independent bounds for concurrent requests per account and per project.
        std::size_t sa_init{ 16 };
        std::size_t sa_min{ 1 };
        std::size_t sa_max{ 32 };
        std::size_t proj_init{ 112 };
        std::size_t proj_min{ 2 };
        std::size_t proj_max{ 256 };
        std::chrono::milliseconds shrink_debounce{ 500 };
        // Repeated refusals double the base delay before jitter. A successful
        // request resets the streak. Always respect a longer Retry-After.
        std::chrono::milliseconds backoff_max{ 32000 };
        // Optional comparison mode for the offline benchmark.
        bool account_limit_holds_project{};
    };

    class google_rate_limiter_t
    {
    public:
        using config_t = google_rate_limiter_config_t;

        struct health_t
        {
            bool quota_exhausted{};
            bool auth_degraded{};
            bool in_cooldown{};
            std::chrono::milliseconds cooldown_remaining{};
            std::size_t window{};
            std::size_t inflight{};
            std::size_t refusals{};     // of the account, in a row
        };

        class lease_t
        {
            google_rate_limiter_t* m_limiter{};
            std::string m_project{};
            std::string m_account{};
            friend class google_rate_limiter_t;
            lease_t(google_rate_limiter_t* limiter, std::string project, std::string account)
                : m_limiter{ limiter }, m_project{ std::move(project) }, m_account{ std::move(account) }
            {}
        public:
            lease_t() = default;
            lease_t(const lease_t&) = delete;
            auto operator=(const lease_t&) -> lease_t& = delete;
            lease_t(lease_t&& other) noexcept
                : m_limiter{ std::exchange(other.m_limiter, nullptr) },
                  m_project{ std::move(other.m_project) },
                  m_account{ std::move(other.m_account) }
            {}
            auto operator=(lease_t&& other) noexcept -> lease_t&
            {
                if (this == &other) return *this;
                release();
                m_limiter = std::exchange(other.m_limiter, nullptr);
                m_project = std::move(other.m_project);
                m_account = std::move(other.m_account);
                return *this;
            }
            ~lease_t() { release(); }
            auto release() noexcept -> void;
        };

        static auto instance() -> google_rate_limiter_t&;
        google_rate_limiter_t();
        explicit google_rate_limiter_t(config_t config);

        auto set_clock_for_test(std::function<std::chrono::steady_clock::time_point()> clock_fn) -> void;
        // For measurements that compare settings: takes effect with the next request.
        auto configure(config_t config) -> void;
        auto try_acquire(const std::string& project, const std::string& account) -> std::optional<lease_t>;
        auto record_success(const std::string& project, const std::string& account,
                            bool clears_account_quota = false) -> void;
        auto record_rate_limit(const std::string& project, const std::string& account,
                               std::chrono::seconds retry_after, bool project_scoped = false) -> void;
        auto record_quota_exhausted(const std::string& project, const std::string& account,
                                    std::string_view reason) -> void;
        auto record_auth_error(const std::string& account) -> void;
        auto health(const std::string& project, const std::string& account) const -> health_t;
        auto project_window(const std::string& project) const -> std::size_t;
        auto account_window(const std::string& account) const -> std::size_t;
        auto inflight(const std::string& project, const std::string& account) const
            -> std::pair<std::size_t, std::size_t>;

    private:
        struct bucket_t
        {
            std::size_t window{};
            std::size_t inflight{};
            std::size_t success_streak{};
            std::size_t refusals{};
            std::chrono::steady_clock::time_point cooldown_until{};
            std::chrono::steady_clock::time_point last_shrink{};
            std::chrono::steady_clock::time_point quota_exhausted_until{};
            std::chrono::steady_clock::time_point auth_degraded_until{};
        };

        config_t m_config;
        mutable std::mutex m_mutex{};
        std::map<std::string, bucket_t> m_projects{};
        std::map<std::string, bucket_t> m_accounts{};
        std::function<std::chrono::steady_clock::time_point()> m_clock{};

        auto now_locked() const -> std::chrono::steady_clock::time_point;
        auto release_slot(const std::string& project, const std::string& account) noexcept -> void;
    };
}
