module storage.local;

import std;

import lgo.io.file;
import storage.state;

// File system paths (Windows). Each function keeps the exact call the transfer
// code used before this module existed, so journals and orderings are unchanged.
namespace storage_local
{
    auto children(const std::string& directory) -> std::vector<child_t>
    {
        std::vector<std::filesystem::path> paths;
        for (const auto& child : std::filesystem::directory_iterator{lgo::utf8_path(directory)})
            paths.push_back(child.path());
        std::ranges::sort(paths);
        std::vector<child_t> result;
        for (const auto& path : paths)
            result.push_back({lgo::path_utf8(path), std::filesystem::is_regular_file(path) ? kind_t::file :
                std::filesystem::is_directory(path) ? kind_t::directory : kind_t::other});
        return result;
    }

    auto exists(const std::string& path) -> bool
    {
        return std::filesystem::symlink_status(lgo::utf8_path(path)).type() != std::filesystem::file_type::not_found;
    }

    auto kind(const std::string& path) -> kind_t
    {
        const auto status = std::filesystem::status(lgo::utf8_path(path));
        if (std::filesystem::is_directory(status)) return kind_t::directory;
        return std::filesystem::is_regular_file(status) ? kind_t::file : kind_t::other;
    }

    auto size(const std::string& path) -> std::uint64_t
    {
        return std::filesystem::file_size(lgo::utf8_path(path));
    }

    auto modified(const std::string& path) -> std::int64_t
    {
        return std::filesystem::last_write_time(lgo::utf8_path(path)).time_since_epoch().count();
    }

    auto name(const std::string& path) -> std::string
    {
        return lgo::path_utf8(lgo::utf8_path(path).filename());
    }

    auto display(const std::string& path) -> std::string
    {
        return path;
    }

    auto child(const std::string& directory, const std::string& name) -> std::string
    {
        return lgo::path_utf8(lgo::utf8_path(directory) / lgo::utf8_path(name));
    }

    auto open_read(const std::string& path) -> std::unique_ptr<std::istream>
    {
        return std::make_unique<std::ifstream>(lgo::create_ifstream(path));
    }

    auto open_write(const std::string& path) -> std::unique_ptr<std::ostream>
    {
        return std::make_unique<std::ofstream>(lgo::create_ofstream_preserve(path));
    }

    auto create(const std::string& path) -> bool
    {
        return static_cast<bool>(lgo::create_ofstream_destroy(path));
    }

    auto resize(const std::string& path, std::uint64_t size) -> void
    {
        std::filesystem::resize_file(lgo::utf8_path(path), size);
    }

    auto flush(const std::string& path) -> void
    {
        storage_flush_file(lgo::utf8_path(path));
    }

    auto create_directories(const std::string& path) -> void
    {
        std::filesystem::create_directories(lgo::utf8_path(path));
    }

    auto remove_all(const std::string& path) -> void
    {
        std::filesystem::remove_all(lgo::utf8_path(path));
    }
}
