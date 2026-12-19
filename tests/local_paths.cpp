import std;
import lgo.io.file;
import storage.local;

auto main() -> int
{
    namespace fs = std::filesystem;
    namespace local = storage_local;
    try
    {
        auto check = [](bool ok, const char* message) {
            if (!ok) throw std::runtime_error{message};
        };
        const auto root = fs::temp_directory_path() / ("storage-paths-" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        check(fs::create_directory(root), "Cannot create isolated directory");
        struct cleanup_t
        {
            fs::path path;
            ~cleanup_t() { std::error_code ec; fs::remove_all(path, ec); }
        } cleanup{root};
        const auto folder = local::child(lgo::path_utf8(root), "測試 資料夾");
        const auto file = local::child(folder, "résumé-檔案.txt");
        local::create_directories(folder);
        check(local::kind(folder) == local::kind_t::directory, "Directory lookup failed");
        check(local::create(file), "File creation failed");
        *local::open_write(file) << "abc";
        local::flush(file);
        check(local::exists(file) && local::kind(file) == local::kind_t::file, "File lookup failed");
        check(local::name(file) == "résumé-檔案.txt", "Filename changed");
        check(local::size(file) == 3 && local::open_read(file)->get() == 'a', "Read failed");
        const auto children = local::children(folder);
        check(children.size() == 1 && children.front().path == file, "Directory listing changed the path");
        std::error_code ec;
        check(!lgo::is_reparse_or_symlink(lgo::utf8_path(file), ec) && !ec, "Unexpected reparse point");
        local::resize(file, 1);
        check(local::size(file) == 1, "Resize failed");
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
