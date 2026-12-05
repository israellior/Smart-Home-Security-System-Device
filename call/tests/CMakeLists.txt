find_package(GTest QUIET)
if(NOT GTest_FOUND)
  message(STATUS "GTest not installed; fetching it")
  include(FetchContent)
  FetchContent_Declare(
    googletest
    GIT_REPOSITORY https://github.com/google/googletest.git
    GIT_TAG v1.15.2
    GIT_SHALLOW TRUE)
  FetchContent_MakeAvailable(googletest)
endif()

# Links call_pure and nothing else: no GStreamer, no SDK. That is what lets
# these run on a machine with only a compiler.
add_executable(call_tests
  options_test.cpp
  pipeline_text_test.cpp
  bitrate_test.cpp)
target_link_libraries(call_tests PRIVATE call_pure GTest::gtest_main)

include(GoogleTest)
gtest_discover_tests(call_tests)
