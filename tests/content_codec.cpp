#include <nlohmann/json.hpp>
#include "storage/blob_format.hpp"
#include "storage/base64url.hpp"
import std;
import storage.encode;
import storage.state;

namespace
{
    auto check(bool value, const char* message) -> void
    {
        if (!value) throw std::runtime_error{message};
    }
    auto reject(auto action) -> void
    {
        bool rejected{};
        try { action(); } catch (const std::exception&) { rejected = true; }
        check(rejected, "Malformed input was accepted");
    }
    auto blob(const nlohmann::json& name, const std::string& content) -> nlohmann::json
    {
        return {{"name",name.dump()},{"description",content}};
    }
    auto check_text62_backups() -> void
    {
        // Fixed samples from the unversioned writer. '8' and '9' carry five bits.
        auto tag = nlohmann::json{{"e","62"}};
        check(content_blob_decode(blob(tag,"")).empty(),"Empty text62 slice failed");
        check(content_blob_decode(blob(tag,"8H9AIA")) == std::string{"\xf0\xff\0\x80",4},
              "Mixed-width text62 slice failed");
        check(content_blob_decode(blob(tag,"94")) == std::string(1,'\xff'),"Final padding failed");

        // The longest possible encoding of 18,750 bytes spans both fields.
        const std::string head(25000,'9');
        tag["t"] = std::string(5000,'9');
        check(content_blob_decode(blob(tag,head)) == std::string(18750,'\xff'),"Tail was lost");
        reject([&]{content_blob_decode(blob(tag,"94"));});
        tag["t"] = std::string(5001,'9');
        reject([&]{content_blob_decode(blob(tag,head));});
        tag.erase("t");
        reject([&]{content_blob_decode(blob(tag,"9!"));});
        reject([&]{content_blob_decode(blob(tag,"95"));});
        reject([&]{content_blob_decode(blob(tag,"A"));});
        reject([&]{content_blob_decode(blob(tag,std::string(25001,'A')));});

        // One zstd frame containing 1,024 copies of 'x'.
        const std::string frame{"KLUv9rAAAaaAAAg8HgBAPsrgAU"};
        tag["c"] = "zstd";
        reject([&]{content_blob_decode(blob(tag,frame));});
        tag["r"] = 1024;
        check(content_blob_decode(blob(tag,frame)) == std::string(1024,'x'),"Tagged zstd failed");
        reject([&]{content_blob_decode(blob(tag,"94"));});
        tag["r"] = 1023;
        reject([&]{content_blob_decode(blob(tag,frame));});
        tag["c"] = "unknown";
        reject([&]{content_blob_decode(blob(tag,frame));});
    }

    auto words_only(std::string_view text) -> bool
    {
        // Anything else would be split into words by the search of Google.
        return std::ranges::all_of(text, [](char c)
            { return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); });
    }
    auto roundtrip(const std::string& input, bool compress) -> void
    {
        auto name = nlohmann::json{{"parent","chunk"},{"parent_account","owner"}};
        const auto content = content_blob_encode(input, compress, name);
        check(content_blob_decode(blob(name,content)) == input, "Content roundtrip failed");
        const auto wire = blob(name,content).dump();
        check(content_blob_decode(nlohmann::json::parse(wire)) == input, "UTF-8 JSON roundtrip failed");
        check(content_blob_decode(nlohmann::json::parse(blob(name,content).dump(-1,' ',true))) == input,
              "Escaped Unicode JSON roundtrip failed");
        check(content.size() <= 25000, "Character limit exceeded");
        check(name.at("e") == "62" && !name.contains("n"), "Unexpected encoding tags");
        check(words_only(content) && words_only(name.value("t", "")), "Content would be split into words");
        name["version"] = storage_format::current_version;
        check(content_blob_decode(blob(name,content)) == input, "Versioned text62 roundtrip failed");
        check(name.contains("t") == (text62_encode(input).size() > 25000 && !name.contains("c")),
              "The rest of the content is missing or superfluous");
        check(name.dump().size() < 6000, "The name is too long");
        // Objects that were written before
        check(content_blob_decode(blob({{"parent","chunk"}},base64url_encode(input))) == input, "Base64URL is unreadable");
        if (name.contains("c"))
            check(compress && content_zstd_available() && name.at("c") == "zstd" &&
                  name.at("r") == input.size(), "Compression tags mismatch");
    }

    auto versioned_roundtrip(const std::string& input) -> void
    {
        auto name = nlohmann::json{{"parent","chunk"},{"parent_account","owner"}};
        auto legacy_name = name;
        const auto content = content_blob_encode(input,name);
        check(content_blob_encode_legacy(input,legacy_name,storage_format::current_version)==content && name==legacy_name,
              "Existing upload API changed the wire format");
        check(name.at("version")==storage_format::current_version,"Missing current version");
        check(!name.contains("e") && !name.contains("n") && !name.contains("c") && !name.contains("r"),"Unexpected tags");
        check(content.size()<=25000,"Description limit exceeded");
        check(content_blob_decode(blob(name,content))==input,"Roundtrip failed");
        name["version"]=1;
        check(content_blob_decode(nlohmann::json::parse(blob(name,content).dump()))==input,"Version 1 read failed");
        const auto frame=base64url_decode(content);
        check(!frame.empty(),"Empty input still requires a complete zstd frame");
        check(content_blob_decode(blob(nlohmann::json::object(),content))==frame,
              "Unversioned content was incorrectly decompressed");
        check(content_blob_decode(blob({{"e","unused"},{"n",-1},{"c","zstd"},{"r",input.size()}},content))==frame,
              "Discarded format tags changed unversioned decoding");
        reject([&]{content_blob_decode(blob({{"version",2}},base64url_encode(frame+"x")));});
        reject([&]{content_blob_decode(blob({{"version",2}},base64url_encode(frame+frame)));});
        reject([&]{content_blob_decode(blob({{"version",2}},base64url_encode(frame.substr(0,frame.size()-1))));});
    }


}

auto main() -> int
{
    try
    {
        check_text62_backups();
        std::mt19937 random{0x14c0de};
        for (std::size_t size{}; size <= 200; ++size)
        {
            std::string input(size, '\0');
            for (auto& c : input) c = static_cast<char>(random() & 255);
            if (content_zstd_available())
            {
                versioned_roundtrip(input);
                versioned_roundtrip(std::string(input.size(),'x'));
            }
            for (bool compress : {false,true})
            {
                roundtrip(input,compress);
                roundtrip(std::string(size,'x'),compress);
            }
        }
        {
            constexpr std::size_t capacity{18750};
            std::string input(capacity,'\0');
            for (auto& c : input) c = static_cast<char>(random() & 255);
            for (bool compress : {false,true})
            {
                roundtrip(input,compress);
                roundtrip(std::string(capacity,'A'),compress);
                roundtrip(std::string(capacity,'\xFF'),compress);  // the longest text
                roundtrip(std::string(capacity,'\0'),compress);
            }
            // Compression has to bring the text back to the size of the bytes: a character
            // must take as many bits as it stands for.
            auto tags = nlohmann::json::object();
            const auto text = content_blob_encode(input,false,tags);
            const auto rest = tags.at("t").get<std::string>();
            check(rest.size() > 100 && rest.size() < 500, "Unexpected length of the rest");
            for (std::size_t lost : {1, 100})
            {
                auto shorter = tags;
                shorter["t"] = rest.substr(0, rest.size() - lost);
                bool same{};
                try { same = content_blob_decode(blob(shorter,text)) == input; } catch (const std::exception&) {}
                check(!same, "A shortened rest was not noticed");
            }
            reject([&] { content_blob_decode(blob(tags,text.substr(1))); });
            tags["t"] = std::string(6000,'A');
            reject([&] { content_blob_decode(blob(tags,text)); });
            tags["t"] = 1;
            reject([&] { content_blob_decode(blob(tags,text)); });
            auto name = nlohmann::json::object();
            content_blob_encode(input,true,name);
            check(!name.contains("c"), "Incompressible data must fall back to raw");
            reject([&] { content_blob_encode(input+'x',false,name); });
            const auto packed = content_blob_encode(std::string(capacity,'A'),true,name);
            check(name.contains("c") == content_zstd_available(), "Missing zstd tag");
            if (content_zstd_available())
            {
                auto damaged = name;
                damaged["r"] = capacity - 1;
                reject([&] { content_blob_decode(blob(damaged,packed)); });
                const auto frame = text62_decode(packed);
                reject([&] { content_blob_decode(blob(name,text62_encode(frame + "x"))); });
                reject([&] { content_blob_decode(blob(name,text62_encode(frame + frame))); });
                reject([&] { content_blob_decode(blob(name,text62_encode(frame.substr(0,frame.size()-1)))); });
                auto corrupt = packed;
                corrupt[0] ^= 1;
                reject([&] { content_blob_decode(blob(name,corrupt)); });
                // Written before this encoding
                auto before = name;
                before.erase("e");
                check(content_blob_decode(blob(before,base64url_encode(frame))) == std::string(capacity,'A'),
                      "Compressed Base64URL is unreadable");
            }
        }
        // The Android build encodes with storage/base64url.hpp; both directions
        // must interoperate with this platform's base64url_encode/decode.
        for (std::size_t size=0;size<=1000;++size)
        {
            std::string input(size,'\0');
            for(auto& byte:input) byte=static_cast<char>(random()&255);
            const auto encoded=base64url_encode(input);
            check(storage_base64url::decode(encoded)==input,"Portable decoder rejected native Base64URL");
            check(base64url_decode(storage_base64url::encode(input))==input,"Native decoder rejected portable Base64URL");
            auto trimmed=storage_base64url::encode(input);
            while(!trimmed.empty() && trimmed.back()=='=') trimmed.pop_back();
            check(storage_base64url::decode(trimmed)==input,"Portable decoder rejected unpadded Base64URL");
        }
        check(!storage_base64url::decode("!") && !storage_base64url::decode("A") && !storage_base64url::decode("QQ=A"),
              "Portable decoder accepted malformed Base64URL");
        if (content_zstd_available())
        {
        std::string full(storage_format::content_capacity,'\0');
        for(auto& byte:full) byte=static_cast<char>(random()&255);
        versioned_roundtrip(full); versioned_roundtrip(std::string(full.size(),'A'));
        auto name=nlohmann::json::object();
        reject([&]{content_blob_encode_legacy(full+'x', name, storage_format::current_version);});
        }
        // Legacy tasks keep both their 18,750-byte offsets and wire format.
        std::string legacy(storage_format::legacy_content_capacity,'x');
        auto old_name=nlohmann::json::object();
        auto old_payload=content_blob_encode_legacy(legacy,old_name,0);
        check(!old_name.contains("version") && !old_name.contains("c"),"Legacy upload changed format");
        check(base64url_decode(old_payload)==legacy,"Version 0 upload was compressed");
        check(content_blob_decode(blob(old_name,old_payload))==legacy,"Version 0 roundtrip failed");
        check(content_blob_decode({{"description",base64url_encode("legacy")}})=="legacy","Old checkpoint read failed");
        for(const auto& invalid:{nlohmann::json(-1),nlohmann::json(3),nlohmann::json(1.5),nlohmann::json("2"),nlohmann::json(true)})
            reject([&]{content_blob_decode(blob({{"version",invalid}},base64url_encode("x")));});
        reject([]{content_blob_decode(blob({{"version",2}},base64url_encode("not zstd")));});
        reject([]{content_blob_decode(blob(nlohmann::json::object(),"!"));});
        reject([]{content_blob_decode(blob(nlohmann::json::object(),std::string(25001,'A')));});
        reject([]{storage_format::minimum({{"version",2},{"version_min",3}});});
        reject([] { content_blob_decode(blob({{"version",2},{"e","unknown"}},"")); });
        reject([] { content_blob_decode(blob({{"c","unknown"}},"")); });
        reject([] { content_blob_decode(blob(nlohmann::json::object(),std::string(25001,'A'))); });
        reject([] { content_blob_decode(blob(nlohmann::json::object(),"!")); });
        for (const auto* text : {"!", "A-", "A_", "AA=", "A\xC3\xB8", "AB", "AAAAAAAAB", "9", "A"})
            reject([&] { content_blob_decode(blob({{"e","62"}},text)); });
        reject([] { content_blob_decode(blob({{"e","62"},{"t","AA"}},"AA")); });
        check(text62_encode("") == "" && text62_decode("") == "", "Empty text failed");
        check(text62_encode(std::string(5,'\xFF')) == std::string(8,'9') && text62_encode(std::string(3,'\0')) == "AAAA",
              "The text has changed, so that older objects are unreadable");
        check(text62_encode("lingogoogol") == "bGluZ28zt7ezt7Y", "The text has changed, so that older objects are unreadable");
        for (auto value : {nlohmann::json(-1),nlohmann::json(1.0),nlohmann::json("1"),nlohmann::json(18751u)})
            reject([&] { content_blob_decode(blob({{"c","zstd"},{"r",value}},"")); });
        reject([] { content_blob_decode(blob({{"c","zstd"}},"")); });
        if (!content_zstd_available())
            reject([] { content_blob_decode(blob({{"c","zstd"},{"r",1}},base64url_encode("x"))); });
        check(content_blob_decode({{"description",base64url_encode("legacy")}}) == "legacy",
              "Old description-only response is unreadable");
        const auto previous=std::filesystem::current_path();
        const auto scratch=std::filesystem::temp_directory_path()/(
            "versioned-journal-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::filesystem::create_directory(scratch);
        struct cleanup_t{std::filesystem::path previous,scratch;~cleanup_t(){std::filesystem::current_path(previous);std::filesystem::remove_all(scratch);}} cleanup{previous,scratch};
        std::filesystem::current_path(scratch);
        const auto timestamp=storage_format::now();
        auto journal=task_journal_t::create({{"kind","upload-file"},{"blob_version",storage_format::current_version},{"time",timestamp}});
        const auto path=journal->path();journal.reset();
        auto restored=task_journal_t::restore();
        check(restored.size()==1 && restored.front()->path()==path && restored.front()->data().at("blob_version")==2 &&
              restored.front()->data().at("time")==timestamp,"Restored upload lost format or timestamp");
        restored.front()->finish();restored.clear();
        // Allow the background cleanup worker to release its last directory handle.
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds{5};
        while(std::filesystem::exists(path) && std::chrono::steady_clock::now()<deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds{10});
        check(!std::filesystem::exists(path),"Completed journal was not cleaned up");
        std::cout<<"PASS: versions 0/1/2, mandatory zstd, full incompressible slices, empty frames, uncompressed legacy uploads/checkpoints, malformed frames and versions.\n";
        return 0;
    }
    catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}
}
