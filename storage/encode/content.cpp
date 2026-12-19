module;
#include <nlohmann/json.hpp>
#include "storage/blob_format.hpp"
#ifdef LGO_HAVE_ZSTD
#include <zstd.h>
#endif
module storage.encode;
import std;

namespace
{
    constexpr std::uint64_t content_size_max_base64{18750};
    constexpr std::size_t description_limit{25000};

    // Some unversioned backups use the explicit "e":"62" tag. Symbols 0..59
    // encode six bits. '8' and '9' encode 11110 and 11111 respectively.
    auto decode_text62(std::string_view head, std::string_view tail) -> std::string
    {
        constexpr std::string_view alphabet{"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789"};
        constexpr auto max_symbols = content_size_max_base64 * 8 / 5;
        if ((!tail.empty() && head.size() != description_limit) || head.size() + tail.size() > max_symbols)
            throw std::runtime_error{"Invalid text62 tail."};

        std::string raw;
        raw.reserve(content_size_max_base64);
        unsigned bits{}, count{};
        for (const auto part : {head, tail})
        {
            for (const char c : part)
            {
                const auto index = alphabet.find(c);
                if (index == std::string_view::npos)
                    throw std::runtime_error{"Invalid text62 character."};
                const unsigned width = index < 60 ? 6 : 5;
                const auto value = static_cast<unsigned>(index < 60 ? index : index - 30);
                bits = (bits << width) | value;
                count += width;
                if (count < 8) continue;
                if (raw.size() == content_size_max_base64)
                    throw std::runtime_error{"Decoded content exceeds capacity."};
                count -= 8;
                raw.push_back(static_cast<char>((bits >> count) & 0xffu));
            }
        }
        // Only the last symbol may be padded, with at most five zero bits.
        if (count > 5 || (bits & ((1u << count) - 1)))
            throw std::runtime_error{"Invalid text62 padding."};
        return raw;
    }
}

auto content_blob_encode(std::string raw, nlohmann::json& name, std::uint64_t version) -> std::string
{
    if (raw.size() > (version ? storage_format::content_capacity : content_size_max_base64))
        throw std::runtime_error{"Content raw slice exceeds capacity."};
    storage_format::version(nlohmann::json{{"version",version}});
    if (version) name["version"] = version;
    else name.erase("version");
#ifdef LGO_HAVE_ZSTD
    if (version)
    {
        std::string compressed(ZSTD_compressBound(raw.size()), '\0');
        const auto size = ZSTD_compress(compressed.data(), compressed.size(), raw.data(), raw.size(), 3);
        if (ZSTD_isError(size)) throw std::runtime_error{ZSTD_getErrorName(size)};
        compressed.resize(size);
        raw = std::move(compressed);
    }
#else
    if (version) throw std::runtime_error{"New uploads require a build with zstd."};
#endif
    auto content = base64url_encode(std::move(raw));
    if (content.size() > 25000) throw std::runtime_error{"Content character limit exceeded."};
    return content;
}

auto content_blob_decode(const nlohmann::json& blob) -> std::string
{
    // Old saved responses may only contain description; absence means legacy.
    const auto name = blob.contains("name") ? nlohmann::json::parse(blob.at("name").get<std::string>())
                                            : nlohmann::json::object();
    const auto& content = blob.at("description").get_ref<const std::string&>();
    if (content.size() > description_limit) throw std::runtime_error{"Content character limit exceeded."};
    const auto version = storage_format::version(name);
    const bool text62 = version == 0 && name.contains("e") && name.at("e") == "62";
    const std::string_view tail = text62 && name.contains("t")
        ? std::string_view{name.at("t").get_ref<const std::string&>()} : std::string_view{};
    auto raw = text62 ? decode_text62(content, tail) : base64url_decode(content);
    if (raw.size() > content_size_max_base64) throw std::runtime_error{"Decoded content exceeds capacity."};
    // Untagged legacy data remains raw, even when it resembles a zstd frame.
    if (version == 0 && !(text62 && name.contains("c"))) return raw;
    if (text62 && (name.at("c") != "zstd" || !name.contains("r") || !name.at("r").is_number_unsigned()))
        throw std::runtime_error{"Invalid text62 compression metadata."};
#ifdef LGO_HAVE_ZSTD
    // Bound allocation, require one complete frame, reject trailing data and wrong output length.
    const auto frame_size = ZSTD_getFrameContentSize(raw.data(), raw.size());
    if (frame_size > content_size_max_base64 || (text62 && name.at("r") != frame_size))
        throw std::runtime_error{"Invalid zstd content size."};
    const auto size = static_cast<std::size_t>(frame_size);
    if (ZSTD_findFrameCompressedSize(raw.data(), raw.size()) != raw.size() ||
        ZSTD_getFrameContentSize(raw.data(), raw.size()) != size)
        throw std::runtime_error{"Invalid zstd content frame or size."};
    std::string output(size, '\0');
    const auto decoded = ZSTD_decompress(output.data(), output.size(), raw.data(), raw.size());
    if (ZSTD_isError(decoded) || decoded != size) throw std::runtime_error{"Invalid zstd content."};
    return output;
#else
    throw std::runtime_error{"This build cannot decode zstd content; rebuild with zstd."};
#endif
}
