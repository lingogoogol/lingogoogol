module;
#include <nlohmann/json.hpp>
export module storage.state;
import std;

export {
    // The render thread only enqueues ordered state writes. Network workers
    // wait for the corresponding journal before sending remote mutations.
    auto storage_gui_thread_set() -> void;
    auto storage_is_gui_thread() -> bool;
    auto storage_background(std::function<void()> work) -> std::shared_future<void>;
    class storage_write_queue_t
    {
        struct implementation_t;
        std::shared_ptr<implementation_t> m_impl;
      public:
        storage_write_queue_t();
        auto push(std::function<void()> work) -> void;
        auto ready() const -> bool;
        auto wait() const -> void;
        auto retry() -> void;
    };
    // All snapshots are replaced atomically, after flushing their temporary file.
    auto storage_atomic_write(const std::filesystem::path& path, std::string_view content) -> void;
    auto storage_flush_file(const std::filesystem::path& path) -> void;
    // Caller must durably journal this edit before changing the live file.
    auto storage_rewrite_tail(const std::filesystem::path& path, std::uint64_t offset,
                              std::string_view tail) -> void;
    auto storage_read(const std::filesystem::path& path) -> std::string;
    auto storage_digest(std::string_view content) -> std::string;
    auto storage_file_prefix_sha256(const std::filesystem::path& path, std::uint64_t bytes) -> std::string;

    // Incremental SHA-256 hasher backed by EVP_MD_CTX; copyable so callers can
    // snapshot intermediate prefix digests without re-reading the file.
    class storage_sha256_t
    {
        void* m_ctx{};
      public:
        storage_sha256_t();
        ~storage_sha256_t();
        storage_sha256_t(const storage_sha256_t& other);
        storage_sha256_t(storage_sha256_t&& other) noexcept;
        auto operator=(const storage_sha256_t& other) -> storage_sha256_t&;
        auto operator=(storage_sha256_t&& other) noexcept -> storage_sha256_t&;
        auto reset() -> void;
        auto update(std::string_view data) -> void;
        auto update_file_prefix(const std::filesystem::path& path, std::uint64_t bytes) -> void;
        auto hex() const -> std::string;
    };

    struct blob_create_verify_t
    {
        std::string id;
        std::string expected_space;
        std::string expected_name_sha256;
        std::string expected_desc_sha256;
        std::string op_nonce;
        bool durable_reservation{};
        auto operator==(const blob_create_verify_t&) const -> bool = default;
    };

    struct storage_space_t
    {
        std::string id, name;
        std::vector<std::string> accounts;
        bool signed_in{};
    };

    struct storage_settings_t
    {
        std::string logfile_path{"logfile"};
        std::string font_path{"font/NotoSansTC-VariableFont_wght.ttf"};
        std::string account_path{"client.json"};
        // Directory containing one account/ID root record per space.
        std::string root_path{"root"};
        std::vector<storage_space_t> spaces;
        std::string selected_space;
        int network_retries{-1};
        bool batch_request{true};
        bool content_zstd{};
        // Use the hotspot of a phone only when no other network reaches Google.
        bool avoid_phone_network{true};
        bool batch_gzip{true};
        std::size_t worker_count{64};
        static auto parse_worker_count(std::string_view text) -> std::size_t;
        std::size_t batch_size{100};
        static auto parse_batch_size(std::string_view text) -> std::size_t;
        std::size_t frame_rate_limit{60};
        static auto parse_frame_rate_limit(std::string_view text) -> std::size_t;
        std::size_t reserve_in_flight_limit{64};
        static auto parse_reserve_in_flight_limit(std::string_view text) -> std::size_t;
        // Empty disables request/response diagnostics, including batch subrequests.
        std::string http_log_codes;
        static auto parse_http_log_codes(std::string_view text) -> std::set<long>;
        static auto load() -> storage_settings_t;
        auto save() const -> void;
    };

    // Logical allocation/creation load expires after one minute, including
    // pending creates. Transport retries must not record the same work again.
    class storage_usage_window_t
    {
        using clock = std::chrono::steady_clock;
        std::mutex m_mutex;
        std::deque<std::pair<clock::time_point,std::uint64_t>> m_events;
        unsigned __int128 m_total{};
        auto expire(clock::time_point now) -> void
        {
            while (!m_events.empty() && m_events.front().first<=now-std::chrono::minutes{1})
            {
                m_total-=m_events.front().second;
                m_events.pop_front();
            }
        }
      public:
        auto add(std::uint64_t units, clock::time_point now = clock::now()) -> void
        {
            std::lock_guard lock{m_mutex};
            expire(now);
            m_events.emplace_back(now,units);
            m_total+=units;
        }
        auto count(clock::time_point now = clock::now()) -> std::uint64_t
        {
            std::lock_guard lock{m_mutex};
            expire(now);
            return static_cast<std::uint64_t>(std::min<unsigned __int128>(
                m_total, std::numeric_limits<std::uint64_t>::max()));
        }
    };

    struct request_control_t
    {
        std::atomic_bool cancelled{};
        std::atomic_bool paused{};
        // User pause is independent of an exhausted network retry budget.
        std::atomic_bool user_paused{};
        std::atomic_uint pause_epoch{};
        std::atomic_int retry_limit{-1};
        std::atomic_uint epoch{};
        mutable std::mutex mutex;
        std::string error;
        std::string activity_text, retry_text;
        struct wait_t { std::string reason; std::chrono::steady_clock::time_point until; };
        std::map<std::uintptr_t,wait_t> waits;
        auto wait_set(std::uintptr_t key,std::string reason,std::chrono::steady_clock::time_point until) -> void
        {
            std::lock_guard lock{mutex};
            const auto now=std::chrono::steady_clock::now();
            std::erase_if(waits,[&](const auto& entry){return entry.second.until<=now;});
            waits[key]={std::move(reason),until};
        }
        auto wait_clear(std::uintptr_t key) -> void {std::lock_guard lock{mutex};waits.erase(key);}
        auto wait_deadline() const -> std::chrono::steady_clock::time_point
        {
            std::lock_guard lock{mutex};std::chrono::steady_clock::time_point until{};
            for(const auto& [key,wait]:waits)until=std::max(until,wait.until);
            return until;
        }
        auto wait_status() const -> std::string
        {
            std::lock_guard lock{mutex};
            const auto now=std::chrono::steady_clock::now();
            std::map<std::pair<std::string,std::int64_t>,std::size_t> groups;
            for(const auto& [key,wait]:waits)if(wait.until>now)
                ++groups[{wait.reason,std::chrono::ceil<std::chrono::seconds>(wait.until-now).count()}];
            std::string text;
            for(const auto& [group,count]:groups)
            {
                if(!text.empty())text+="；";
                text+=group.first+"：剩餘 "+std::to_string(group.second)+" 秒";
                if(count>1)text+="（"+std::to_string(count)+" 個請求）";
            }
            return text;
        }
        auto activity_set(std::string text) -> void
        { std::lock_guard lock{mutex}; activity_text=std::move(text); retry_text.clear(); }
        auto retry_status_set(std::string text) -> void
        { std::lock_guard lock{mutex}; retry_text=std::move(text); }
        auto activity() const -> std::string
        {
            std::string text;
            {std::lock_guard lock{mutex};text=activity_text+(retry_text.empty() ? "" : " · "+retry_text);}
            const auto wait=wait_status();if(!wait.empty())text+=" · "+wait;
            return text;
        }
        std::set<std::uintptr_t> sockets;
        auto cancel() -> void;
        auto pause(bool value) -> void;
        auto socket_open(int family, int type, int protocol) -> std::uintptr_t;
        auto socket_close(std::uintptr_t socket) -> int;
        auto fail(std::string reason) -> void;
        auto retry() -> void;
        auto reason() const -> std::string;
    };

    struct journal_retire_t
    {
        std::vector<std::string> create_intents;
        std::vector<std::string> confirmed_blobs;
        std::vector<std::string> allocations;
        std::vector<std::string> routing;
        std::vector<std::string> fields;
        auto empty() const -> bool
        {
            return create_intents.empty() && confirmed_blobs.empty() &&
                   allocations.empty() && routing.empty() && fields.empty();
        }
    };

    // One change set. Either all of it reaches the disk or none of it.
    struct journal_change_t
    {
        std::vector<std::pair<std::string, nlohmann::json>> fields;
        std::vector<std::pair<std::string, std::vector<std::string>>> allocations;
        std::vector<std::string> confirmed_blobs;
        std::vector<std::pair<std::string, nlohmann::json>> progress;
        journal_retire_t retire;
        auto empty() const -> bool
        {
            return fields.empty() && allocations.empty() && confirmed_blobs.empty() &&
                   progress.empty() && retire.empty();
        }
    };

    // A task records its intent and ID reservations before remote mutations.
    // Successful responses are kept in task.data so a crash can replay the
    // scheduler without re-transferring completed content or duplicating IDs.
    class task_journal_t
    {
        std::filesystem::path m_path;
        mutable std::mutex m_mutex;
        std::mutex m_allocation_mutex;
        storage_write_queue_t m_writes;
        bool m_gui_commit_queued{};
        nlohmann::json m_data;
        nlohmann::json m_pending=nlohmann::json::object();
        std::map<std::string, nlohmann::json> m_pending_progress{};
        std::set<std::string> m_pending_retire_intents{};
        std::set<std::string> m_pending_retire_confirmed{};
        std::set<std::string> m_pending_retire_allocations{};
        std::set<std::string> m_pending_retire_routing{};
        std::set<std::string> m_pending_retire_fields{};
        std::set<std::string> m_restored_intents;
        std::uint64_t m_next_record{};
        std::uint64_t m_snapshot_seq{};
        std::size_t m_compaction_threshold{2048};
        std::uint64_t m_compaction_next_retry_seq{};
        std::uint64_t m_compaction_fail_streak{};
        std::size_t m_coalesce_limit{4};
        std::chrono::milliseconds m_coalesce_window{100};
        std::size_t m_coalesced_events{};
        std::chrono::steady_clock::time_point m_last_flush{};
        std::uint64_t m_flush_count{};
        bool m_initial_saved{};
        bool m_finished{};
        bool m_dirty{};
        // Disk writes run outside m_mutex, one ordered commit at a time. Callers that
        // arrive meanwhile share the next commit instead of queueing one write each.
        struct commit_t;
        mutable std::condition_variable m_written;
        bool m_writing{};
        std::size_t m_side_writes{};
        std::uint64_t m_change_seq{};
        std::uint64_t m_durable_seq{};
        std::uint64_t m_record_bytes{};
        std::map<std::string, nlohmann::json> m_writing_progress{};
        // Deferred changes never wait for m_mutex, so the GUI thread can report
        // completions while a large snapshot is being written.
        std::mutex m_inbox_mutex;
        std::condition_variable_any m_inbox_ready;
        std::vector<journal_change_t> m_inbox;
        std::jthread m_flusher;
        auto has_pending_retire_locked() const -> bool;
        auto has_pending_locked() const -> bool;
        auto merge_locked(journal_change_t&& change) -> void;
        auto drain_inbox_locked() -> void;
        auto commit_begin_locked() -> commit_t;
        auto commit_rollback_locked(commit_t& commit) -> void;
        auto compact(std::unique_lock<std::mutex>& lock) -> void;
        auto save(std::unique_lock<std::mutex>& lock) -> void;
        auto maybe_flush(std::unique_lock<std::mutex>& lock) -> void;
        auto flusher_run(std::stop_token stop) -> void;
        auto queue_gui_commit_locked() -> void;
        auto finish_durable() -> void;

      public:
        task_journal_t(std::filesystem::path path, nlohmann::json intent, const std::atomic_bool* cancelled = nullptr);
        ~task_journal_t();
        auto set_coalesce_policy(std::size_t max_events, std::chrono::milliseconds max_age) -> void;
        auto set_compaction_threshold(std::size_t record_count) -> void;
        auto flush() -> void;
        auto flush_deferred() -> void;
        auto flush_count() const -> std::uint64_t;
        auto record_count_since_snapshot() const -> std::uint64_t;
        auto data() const -> nlohmann::json;
        auto intent() const -> nlohmann::json;
        // Only a retired task may discard its in-memory replay tables.
        auto retire_memory() -> void;
        auto ready() const -> bool { return m_writes.ready(); }
        auto wait() const -> void { m_writes.wait(); }
        auto retry_writes() -> void { m_writes.retry(); }
        auto field(std::string_view key) const -> std::optional<nlohmann::json>;
        auto progress(std::string_view key) const -> std::optional<nlohmann::json>;
        auto progress(std::string_view key, const nlohmann::json& value) -> void;
        auto progress_coalesced(std::string_view key, const nlohmann::json& value) -> void;
        // Replaces saved progress that nothing depends on any more by something smaller.
        // Fast, because it may get lost.
        auto progress_shrink(std::string_view key, const nlohmann::json& value) -> void;
        auto record_routing(const std::vector<std::string>& ids, const std::string& address,
                            const std::string& type) -> void;
        auto confirm_blobs(const std::vector<std::string>& ids) -> void;
        auto confirm_blobs_coalesced(const std::vector<std::string>& ids) -> void;
        auto is_blob_confirmed(std::string_view id) const -> bool;
        auto record_create_intents(const std::vector<blob_create_verify_t>& intents) -> void;
        auto create_intent(std::string_view id) const -> std::optional<blob_create_verify_t>;
        auto has_restored_create_intent(std::string_view id) const -> bool;
        auto retire_coalesced(const journal_retire_t& retire) -> void;
        // Returns once the change is durable; on failure none of it is kept.
        auto apply(journal_change_t change) -> void;
        // Returns at once. A background commit writes the change within a fraction
        // of a second, and flush() writes it immediately. Readers see it afterwards.
        auto apply_deferred(journal_change_t change) -> void;
        auto allocation(std::string_view key) const -> std::optional<std::vector<std::string>>;
        // Digests of all keys that have saved progress, to avoid probing for each.
        auto saved_progress() const -> std::set<std::string>;
        auto compact_now() -> void;
        auto path() const -> const std::filesystem::path& { return m_path; }
        auto set(std::string key, nlohmann::json value) -> void;
        auto allocate(std::string key, std::size_t count,
                      const std::function<std::vector<std::string>(std::size_t)>& reserve,
                      const nlohmann::json& fields=nlohmann::json::object(),
                      const std::string& address={}, const std::string& type={})
            -> std::vector<std::string>;
        auto response(std::string_view key) const -> std::optional<std::string>;
        auto response(std::string_view key, std::string_view value) -> void;
        // Durably remove from the task index, then delete caches in background.
        auto finish() -> void;
        static auto restore(const std::atomic_bool* cancelled=nullptr,
                            const std::set<std::filesystem::path>& known = {}) -> std::vector<std::shared_ptr<task_journal_t>>;
        static auto create(nlohmann::json intent) -> std::shared_ptr<task_journal_t>;
    };
}
