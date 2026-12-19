import std;
import storage.google.easy;
import storage.http.curl.easy;

auto main() -> int
{
    try
    {
        auto check = [](bool ok, const char* message) {
            if (!ok) throw std::runtime_error{message};
        };
        // 1. Exhaustive classification matrix.
        check(classify_google_http(200, "") == http_error_class_t::ok, "200 should be ok.");
        check(classify_google_http(204, "") == http_error_class_t::ok, "204 should be ok.");
        check(classify_google_http(404, "", true) == http_error_class_t::ok, "Allowed 404 should be ok.");
        check(classify_google_http(404, "", false) == http_error_class_t::permanent_client,
              "Disallowed 404 should be permanent_client.");
        check(classify_google_http(401, "") == http_error_class_t::auth_rejected, "401 should be auth_rejected.");
        check(classify_google_http(403, "authError") == http_error_class_t::auth_rejected,
              "authError should be auth_rejected.");
        check(classify_google_http(429, "") == http_error_class_t::rate_limited, "429 should be rate_limited.");
        check(classify_google_http(403, "rateLimitExceeded") == http_error_class_t::rate_limited,
              "rateLimitExceeded should be rate_limited.");
        check(classify_google_http(403, "userRateLimitExceeded") == http_error_class_t::rate_limited,
              "userRateLimitExceeded should be rate_limited.");
        check(classify_google_http(403, "sharingRateLimitExceeded") == http_error_class_t::rate_limited,
              "sharingRateLimitExceeded should be rate_limited.");
        check(classify_google_http(403, "storageQuotaExceeded") == http_error_class_t::quota_exhausted,
              "storageQuotaExceeded should be quota_exhausted.");
        check(classify_google_http(403, "dailyLimitExceeded") == http_error_class_t::quota_exhausted,
              "dailyLimitExceeded should be quota_exhausted.");
        check(classify_google_http(403, "activeItemCreationLimitExceeded") == http_error_class_t::quota_exhausted,
              "activeItemCreationLimitExceeded should be quota_exhausted.");
        check(classify_google_http(408, "") == http_error_class_t::transient_server, "408 should be transient.");
        check(classify_google_http(500, "") == http_error_class_t::transient_server, "500 should be transient.");
        check(classify_google_http(503, "") == http_error_class_t::transient_server, "503 should be transient.");
        check(classify_google_http(403, "backendError") == http_error_class_t::transient_server,
              "backendError should be transient.");
        check(classify_google_http(400, "") == http_error_class_t::permanent_client, "400 should be permanent.");
        check(classify_google_http(403, "forbidden") == http_error_class_t::permanent_client,
              "403 forbidden should be permanent.");

        // 2. Reason parser safety.
        check(google_api_error_reason("{not json") == "", "Malformed JSON should yield empty reason.");
        check(google_api_error_reason(R"({"error":{"errors":[{"reason":"customSecretLeak"}]}})") == "",
              "Unknown reason must not be echoed.");
        check(google_api_error_reason(std::string(70000, 'a')) == "", "Oversized body should be ignored.");
        check(verify_create_2xx_id(R"({"id":"wanted"})", "wanted"), "Valid confirmation rejected");
        check(!verify_create_2xx_id(R"({"id":"other"})", "wanted"), "Wrong object accepted");
        check(!verify_create_2xx_id("{}", "wanted"), "Missing object ID accepted");
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
