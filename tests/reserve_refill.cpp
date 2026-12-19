#include <nlohmann/json.hpp>
import std;
import storage.google;
import storage.http;
import storage.kernel;
import lgo.io;
using namespace std::chrono_literals;
using nlohmann::json;

void check(bool ok,const char* message)
{ if (!ok) throw std::runtime_error{message}; }

int main(int argc,char** argv)
{
    try
    {
        check(argc==2,"Missing mode.");
        const std::string mode=argv[1];
        lgo::init_logfile("refill.log");
        {
            curl_easy_t uncontrolled;
            uncontrolled.failed("Synthetic connection failure.");
            check(!uncontrolled.runnable(),"Uncontrolled synchronous requests retried without backoff.");
        }
        {
            auto control=std::make_shared<request_control_t>();
            curl_easy_t request;
            request.host_set("https://fixture.invalid");request.path_set("/retry");request.control_set(control);
            for(int i=0;i<1000;++i)
            {
                request.log_failure("Synthetic connection failure.");
                const auto written=storage_read("refill.log");
                check(std::count(written.begin(),written.end(),'\n')==i+1,
                    "A repeated failure was not immediately flushed to the log.");
            }
            control->fail("Synthetic connection failure.");
            request.log_failure("Synthetic connection failure.");
            const auto written=storage_read("refill.log");
            check(std::count(written.begin(),written.end(),'\n')==1001,
                "Terminal failure was not immediately written.");
        }
        auto account=std::make_shared<google_account_t>("user1@storage-ai-project1.iam.gserviceaccount.com","synthetic-key");
        std::atomic_bool close{};
        if(mode=="root-first")
        {
            storage_atomic_write("key/test.json",json{{"private_key","synthetic-key"}}.dump());
            storage_atomic_write("key/accounts.json",json{{account->address(),"key/test.json"}}.dump());
            storage_settings_t settings;settings.root_path="test-root";
            storage_space_t space{"root-first","fixture",{account->address()},true};
            storage_runtime_t runtime{&close};
            auto session=runtime.open_space(settings,space,std::make_shared<request_control_t>());
            check(session->root=="root-first-fixture","Root was not saved before reserve startup.");
            check(std::filesystem::exists("test-root/root-first"),"Root checkpoint is missing.");
            runtime.stop();
            std::println("PASS: root-first");return 0;
        }
        auto budget=std::make_shared<blob_reserve_budget_t>();
        const bool shared = mode=="shared-budget" || mode=="dynamic-budget" || mode=="large-budget";
        const std::size_t initial = mode=="dynamic-budget" ? 12 : mode=="large-budget" ? 80 : 64;
        budget->limit = initial;
        auto queue=std::make_shared<blob_queue_t>("test-queue",account.get(),&close,
            blob_queue_mode_t::generated,true,budget);
        auto wait=[&](auto done)
        {
            const auto deadline=std::chrono::steady_clock::now()+15s;
            while (!done())
            {
                queue->check_error();
                check(std::chrono::steady_clock::now()<deadline,"Reserve refill timed out.");
                std::this_thread::sleep_for(10ms);
            }
        };
        auto request=[&](std::string path)
        {
            google_easy_t easy;
            easy.path_set(path); easy.method_get(); easy.run();
            return json::parse(easy.payload());
        };
        if (shared)
        {
            const auto peak = mode=="dynamic-budget" ? 28 : initial;
            std::vector<std::shared_ptr<google_account_t>> accounts;
            std::vector<std::shared_ptr<blob_queue_t>> others;
            for (std::size_t i=1;i<peak/2;++i)
            {
                const auto address="user@fixture-"+std::to_string(i)+".iam.gserviceaccount.com";
                accounts.push_back(std::make_shared<google_account_t>(address,"synthetic-key"));
                others.push_back(std::make_shared<blob_queue_t>("shared-queue-"+std::to_string(i),
                    accounts.back().get(),&close,blob_queue_mode_t::generated,true,budget));
            }
            wait([&]{return request("/fixture/status").at("active")==initial;});
            check(budget->active==initial,"Queues exceeded the shared reserve budget.");
            if (mode=="dynamic-budget")
            {
                budget->limit=peak;
                wait([&]{return request("/fixture/status").at("active")==peak;});
                budget->limit=4;
                std::this_thread::sleep_for(400ms);
                check(request("/fixture/status").at("active")==peak,"Reducing the limit cancelled in-flight requests.");
                check(request("/fixture/status").at("attempts")==peak,"Reducing the limit dispatched extra work.");
                request("/fixture/release?count=28");
                wait([&]{return budget->active==0 && queue->count()==2000;});
                for (auto& other : others) { other->check_error(); other->get(2000); }
                wait([&]{return request("/fixture/status").at("active")==4;});
                check(request("/fixture/status").at("attempts")==32,"Reduced budget allowed more than four new requests.");
            }
            close=true;
            queue->stop();
            for (auto& other:others) other->stop();
            check(budget->active==0,"Shutdown leaked shared reserve slots.");
            check(queue->planned_creations()==0,"generateIds created placeholders.");
        }
        else if (mode=="full")
        {
            std::this_thread::sleep_for(400ms);
            check(queue->planned_refills()==0 && queue->planned_creations()==0,"A full reserve started replenishing.");
        }
        else if (mode=="high-watermark-edge")
        {
            std::this_thread::sleep_for(400ms);
            check(queue->planned_refills()==0 && queue->count()==1999,"A 1999-ID reserve above low watermark triggered refill.");
        }
        else if (mode=="partial-fill")
        {
            wait([&] { return queue->count()==2000; });
            std::this_thread::sleep_for(300ms);
            check(queue->planned_refills()==2 && queue->planned_creations()==0,"Partial refill count mismatch.");
            check(queue->count()==2000,"Refill overshot high watermark.");
        }
        else if (mode=="near-empty-balance")
        {
            wait([&] { return request("/fixture/status").at("active")>=2; });
            std::this_thread::sleep_for(300ms);
            check(queue->planned_refills()==2,"Per-account inflight limit should cap active refills to 2.");
            request("/fixture/release?count=2");
            wait([&] { return queue->count()==2000; });

            storage_session_t session;
            const std::string first="user0@storage-ai-project1.iam.gserviceaccount.com";
            const std::string other="user0@storage-ai-project2.iam.gserviceaccount.com";
            session.accounts[first]=std::make_shared<google_account_t>(first,"synthetic-key");
            session.accounts[account->address()]=account;
            session.accounts[other]=std::make_shared<google_account_t>(other,"synthetic-key");
            session.queues[account->address()]=queue;
            // Background generateIds creates no Drive files and must not skew write routing.
            check(session.choose(drive_write_quota_units)==first,"Reserve traffic skewed project routing.");
            check(session.choose(drive_write_quota_units)==other,"Project routing did not balance work.");
            check(session.choose(drive_write_quota_units)==account->address(),"Reserve traffic skewed account routing.");
            const auto now = std::chrono::steady_clock::now();
            storage_usage_window_t usage;
            usage.add(100,now-61s);
            usage.add(200,now-30s);
            check(usage.count(now)==200 && usage.count(now+31s)==0,"Allocation history did not expire.");
            check(queue->planned_creations()==0,"generateIds must report zero planned file creations.");
        }
        else if (mode=="empty-retry")
        {
            wait([&] { return queue->count()>=2000; });
            std::this_thread::sleep_for(300ms);
            check(queue->count()==2000,"Empty reserve overshot the target.");
            check(queue->planned_refills()==2,"Transport retry double-counted a logical refill.");
            check(queue->planned_creations()==0,"generateIds must report zero planned file creations.");
        }
        else throw std::runtime_error{"Unknown mode."};
        queue->stop();
        std::println("PASS: {}",mode);
    }
    catch (const std::exception& error) { std::println("FAIL: {}",error.what()); return 1; }
}
