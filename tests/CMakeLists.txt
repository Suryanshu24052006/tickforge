add_executable(tickforge_tests
  test_book_scenarios.cpp
  test_fuzz.cpp)
target_link_libraries(tickforge_tests PRIVATE tickforge GTest::gtest_main)
target_include_directories(tickforge_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})

include(GoogleTest)
gtest_discover_tests(tickforge_tests DISCOVERY_TIMEOUT 60)
