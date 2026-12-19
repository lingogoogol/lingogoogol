module;
#include <nlohmann/json.hpp>
#include "storage/blob_format.hpp"
export module storage.encode;

import std;

export
{
	auto base64url_encode(std::string in) -> std::string;
	auto base64url_decode(std::string in) -> std::string;
    auto content_zstd_available() -> bool;

    // Bytes as letters and digits, nothing else.
    //
    // Google indexes descriptions for its search, where '-' and '_' of Base64URL end a word.
    // Each content would then add about 400 words that occur nowhere else. After some hundred
    // to some thousand contents such an account stores nothing for half a minute to several
    // minutes, again and again. Without them a content is a single word that is too long for
    // the index, and the account goes on at full speed. Letters that are not ASCII do not help.
    //
    // 60 of the 62 characters stand for six bits, the others for the five bits 11110 and
    // 11111. That is a complete prefix code, so compression brings it back to the size of
    // the bytes.
    auto text62_encode(std::string_view raw) -> std::string;
    // The two parts of one text. Throws if it has not been written by text62_encode().
    auto text62_decode(std::string_view text, std::string_view rest = {}) -> std::string;

    // Returns the description. What does not fit in there, about 1 %, becomes a part of the name.
    auto content_blob_encode(std::string raw, bool zstd,
                             nlohmann::json& name) -> std::string;
    // Keep existing callers on the versioned Base64URL writer.
    auto content_blob_encode(std::string raw, nlohmann::json& name,
                             std::uint64_t version = storage_format::current_version) -> std::string;
    // Reproduce the wire data of an upload that used the original versioned codec.
    auto content_blob_encode_legacy(std::string raw, nlohmann::json& name, std::uint64_t version) -> std::string;
    auto content_blob_decode(const nlohmann::json& blob) -> std::string;
}
