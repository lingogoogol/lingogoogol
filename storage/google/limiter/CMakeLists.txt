add_library(storage.google.limiter STATIC)
target_sources(storage.google.limiter PUBLIC FILE_SET CXX_MODULES FILES .cppm PRIVATE .cpp)
target_link_libraries(storage.google.limiter PRIVATE common)

if(LGO_BUILD_CONTENT_TESTS)
    add_executable(rate-limiter-test "${PROJECT_SOURCE_DIR}/tests/rate_limiter.cpp")
    target_link_libraries(rate-limiter-test PRIVATE common storage.google.limiter)
    add_test(NAME rate-limiter COMMAND rate-limiter-test)
endif()
