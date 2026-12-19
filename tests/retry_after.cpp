import std;
import storage.http.curl.easy;

auto main() -> int
{
    try
    {
        auto check = [](bool ok, const char* message) {
            if (!ok) throw std::runtime_error{message};
        };
        const auto fixed_now = std::chrono::system_clock::from_time_t(1792567680); // 2026-10-21T07:28:00Z
        check(parse_retry_after_header("  7 ") == std::chrono::seconds{ 7 }, "Retry-After seconds failed.");
        check(parse_retry_after_header("0") == std::chrono::seconds{ 0 }, "Retry-After 0 failed.");
        check(parse_retry_after_header("-5") == std::nullopt, "Negative Retry-After should be nullopt.");
        check(parse_retry_after_header("not-a-date") == std::nullopt, "Garbage Retry-After should be nullopt.");
        check(parse_retry_after_header("Wed, 21 Oct 2026 07:28:05 GMT", fixed_now) == std::chrono::seconds{ 5 },
              "HTTP-date Retry-After parsing failed.");
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
