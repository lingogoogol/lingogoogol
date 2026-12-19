add_library(storage.http.curl.easy STATIC)

target_sources(
    storage.http.curl.easy
    PUBLIC
        FILE_SET CXX_MODULES
        FILES
            .cppm
    PRIVATE
        .cpp
)

target_link_libraries(
    storage.http.curl.easy
    PRIVATE
        storage.state
        common
        external.curl
        lgo.dev
        lgo.io.file
        storage.http.curl.curl
        storage.http.network
)

if(LGO_BUILD_CONTENT_TESTS)
    add_executable(retry-after-test "${PROJECT_SOURCE_DIR}/tests/retry_after.cpp")
    target_link_libraries(retry-after-test PRIVATE common storage.http.curl.easy)
    add_test(NAME retry-after COMMAND retry-after-test)
endif()
