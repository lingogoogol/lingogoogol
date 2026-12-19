#include <nlohmann/json.hpp>
import std;
import storage.state;
using namespace std::chrono_literals;
namespace
{
    auto persistence() -> void
    {
        auto check=[](bool value,const char* text){if(!value)throw std::runtime_error{text};};
        const auto previous = std::filesystem::current_path();
        const auto scratch = previous / ("settings-fixture-" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        check(std::filesystem::create_directory(scratch), "Cannot create isolated test directory");
        struct cleanup_t
        {
            std::filesystem::path previous, scratch;
            ~cleanup_t()
            {
                std::filesystem::current_path(previous);
                std::filesystem::remove_all(scratch);
            }
        } cleanup{previous,scratch};
        std::filesystem::current_path(scratch);
        auto settings = storage_settings_t::load();
        check(!settings.content_zstd && settings.avoid_phone_network, "Wrong settings defaults");
        settings.content_zstd = true;
        settings.avoid_phone_network = false;
        settings.save();
        settings = storage_settings_t::load();
        check(settings.content_zstd && !settings.avoid_phone_network, "Settings did not persist");
        auto journal = task_journal_t::create({{"kind","upload-file"},
            {"content_zstd",settings.content_zstd},{"blob_version",2},{"time",123}});
        const auto id = journal->path();
        journal.reset();
        settings.content_zstd = false;
        settings.save();
        const auto restored = task_journal_t::restore();
        check(restored.size() == 1 && restored.front()->path() == id, "Task journal was not restored");
        const auto intent = restored.front()->data();
        check(intent.at("blob_version") == 2 && intent.at("time") == 123, "Version or timestamp was not restored");
        check(intent.at("content_zstd") == true, "Saved task compression changed with settings");
        auto legacy = task_journal_t::create({{"kind","upload-file"}});
        check(!legacy->data().value("content_zstd",false), "Legacy journal defaults changed");
        storage_atomic_write("settings.json",R"({"content_zstd":"true"})");
        bool rejected{};
        try { storage_settings_t::load(); } catch(const std::exception&) { rejected=true; }
        check(rejected,"Invalid compression setting was accepted");
        storage_atomic_write("settings.json","{}");
        settings = storage_settings_t::load();
        check(!settings.content_zstd && settings.avoid_phone_network, "Legacy settings defaults changed");
    }
}
int main()
{
    try
    {
        auto check=[](bool value,const char* text){if(!value)throw std::runtime_error{text};};
        {
            request_control_t control;
            const auto now=std::chrono::steady_clock::now();
            control.wait_set(1,"retry",now+3s);control.wait_set(2,"retry",now+3s);
            check(control.wait_status().find("3 秒（2 個請求）")!=std::string::npos,"Concurrent retry waits were lost");
            control.wait_set(1,"retry",now+1s);
            const auto status=control.wait_status();
            check(status.find("1 秒")!=std::string::npos && status.find("3 秒")!=std::string::npos,"Independent deadlines were overwritten");
            control.wait_clear(1);control.wait_set(2,"retry",now-1s);
            check(control.wait_status().empty(),"Expired countdown remained visible");
            control.wait_set(3,"retry",now+3s);control.retry();
            check(control.wait_status().empty(),"Manual retry retained a stale countdown");
        }
        const auto previous=std::filesystem::current_path();
        const auto scratch=std::filesystem::temp_directory_path()/("storage-async-state-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::filesystem::create_directory(scratch);std::filesystem::current_path(scratch);
        struct cleanup_t{std::filesystem::path previous,scratch;~cleanup_t(){std::filesystem::current_path(previous);std::error_code error;std::filesystem::remove_all(scratch,error);}} cleanup{previous,scratch};
        persistence();
        storage_gui_thread_set();
        storage_write_queue_t queue;
        std::atomic_bool started{};
        queue.push([&]{started=true;std::this_thread::sleep_for(300ms);});
        while(!started)std::this_thread::yield();
        const auto start=std::chrono::steady_clock::now();
        auto journal=task_journal_t::create({{"kind","upload-file"},{"path","fixture"},{"routing",{{"owners",nlohmann::json::object()},{"kinds",nlohmann::json::object()}}}});
        journal->set("user_paused",true);
        journal->progress("task",{{"progress",123}});
        check(std::chrono::steady_clock::now()-start<150ms,"GUI state calls waited for disk worker");
        check(!journal->ready(),"Durability gate opened before queued state was written");
        check(journal->field("user_paused")==nlohmann::json(true),"Pending pause was not visible in memory");
        journal->wait();
        check(journal->progress("task")->at("progress")==123,"Progress was not persisted");
        for(int i=0;i<200;++i)journal->set("counter",i);
        journal->wait();
        const auto path=journal->path();journal.reset();
        const auto stale=storage_read(path/"00000000000000000000.record");
        auto restored=std::async(std::launch::async,[]{return task_journal_t::restore();}).get();
        check(restored.size()==1 && restored.front()->field("counter")==nlohmann::json(199),"Replay lost a committed update");
        std::size_t records{};for(const auto& f:std::filesystem::directory_iterator{path})records+=f.path().extension()==".record";
        check(records==0,"Recovery did not compact the historical record generation");
        storage_atomic_write(path/"00000000000000000000.record",stale);
        restored.clear();
        restored=std::async(std::launch::async,[]{return task_journal_t::restore();}).get();
        check(restored.front()->field("counter")==nlohmann::json(199),"A stale pre-compaction record overwrote the snapshot");
        restored.front()->set("counter",200);restored.front()->wait();restored.clear();
        restored=std::async(std::launch::async,[]{return task_journal_t::restore();}).get();
        check(restored.front()->field("counter")==nlohmann::json(200),"The new record generation did not replay");
        auto replay=[&]{
            restored.clear();
            restored=std::async(std::launch::async,[]{return task_journal_t::restore();}).get();
            check(restored.size()==1,"Journal disappeared during recovery");
        };
        journal_change_t change;
        change.confirmed_blobs={"part-A","part-B"};
        change.progress.emplace_back("task",nlohmann::json{{"progress",456}});
        restored.front()->apply_deferred(std::move(change));
        restored.front()->flush();
        replay();
        check(restored.front()->is_blob_confirmed("part-A") && restored.front()->is_blob_confirmed("part-B"),
              "Confirmed parts did not survive a deferred checkpoint");
        check(restored.front()->progress("task")->at("progress")==456,"Checkpoint lost matching progress");
        journal_change_t retire;
        retire.retire.confirmed_blobs={"part-A"};
        restored.front()->apply(std::move(retire));
        restored.front()->compact_now();
        replay();
        check(!restored.front()->is_blob_confirmed("part-A") && restored.front()->is_blob_confirmed("part-B"),
              "Compaction lost a live confirmation or resurrected a retired one");
        std::atomic_int attempts{},after{};
        storage_write_queue_t retry;
        retry.push([&]{if(++attempts==1)throw std::runtime_error{"injected disk failure"};});
        retry.push([&]{++after;});
        bool rejected{};try{retry.wait();}catch(const std::exception&){rejected=true;}
        check(rejected && after==0,"Writes passed a failed durable operation");
        retry.retry();retry.wait();check(attempts==2 && after==1,"Retry lost or duplicated queued state");
        restored.front()->finish();restored.front()->wait();restored.clear();
        check(nlohmann::json::parse(storage_read("task")).empty(),"Completion was acknowledged before index removal");
        std::cout<<"PASS: nonblocking GUI state writes, durability gates, pause/progress persistence, ordered disk-error retry, crash-safe journal compaction and terminal index removal.\n";
        return 0;
    }
    catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}
}
