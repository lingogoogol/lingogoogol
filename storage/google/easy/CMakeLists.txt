add_library(storage.google.easy STATIC)

target_sources(
    storage.google.easy
    PUBLIC
        FILE_SET CXX_MODULES
        FILES
            .cppm
    PRIVATE
        .cpp
)

target_link_libraries(
    storage.google.easy
    PRIVATE
        common
        storage.google.account
    PUBLIC
        storage.google.limiter
)

if(LGO_BUILD_CONTENT_TESTS)
    add_executable(google-errors-test "${PROJECT_SOURCE_DIR}/tests/google_errors.cpp")
    target_link_libraries(google-errors-test PRIVATE common storage.google.easy storage.http.curl.easy)
    add_test(NAME google-errors COMMAND google-errors-test)
endif()
