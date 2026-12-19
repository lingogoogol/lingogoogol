import std;
import storage.http;
import storage.google.batch;

namespace
{
    struct test_batch_t : google_batch_t
    {
        using google_batch_t::request_body;
    };

    auto check(bool ok) -> void
    {
        if (!ok) throw std::runtime_error{"Serialized request bytes differ"};
    }

    auto run(unsigned count) -> void
    {
        test_batch_t batch;
        batch.boundary_set("test-boundary");
        std::string expected;
        for (unsigned i{}; i < count; ++i)
        {
            auto& request = batch.request_add_handle();
            const auto path = "/objects/" + std::to_string(i);
            request.path_set(path);
            request.method_set("PATCH");
            request.query_set("fields", "name");
            request.header_set("Content-Type", "application/json");
            request.header_set("HOST", "ignored");
            request.header_set("content-length", "999");
            const auto body = i == 0 ? std::string{} :
                i == 1 ? std::string{"a\0b\r\n", 5} : std::string(25000, 'x');
            request.body_set(body);
            const auto bytes = "PATCH " + path + "?fields=name HTTP/1.1\r\n"
                "Host: www.googleapis.com\r\nContent-Type: application/json\r\n"
                "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
            check(request.to_str() == bytes);
            expected += "--test-boundary\r\nContent-Type: application/http\r\n"
                "Content-Transfer-Encoding: binary\r\nContent-ID: " + std::to_string(i)
                + "\r\n\r\n" + bytes + "\r\n";
        }
        expected += "--test-boundary--\r\n";
        batch.method_post();
        check(batch.request_body() == expected);
        // Regenerating the body must not append to the previous attempt.
        batch.method_post();
        check(batch.request_body() == expected);
    }
}

auto main() -> int
{
    try
    {
        run(1);
        run(google_batch_t::part_count_max());
        return 0;
    }
    catch (const std::exception& e)
    {
        std::println("{}", e.what());
        return 1;
    }
}
