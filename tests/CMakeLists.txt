include(GoogleTest)

add_executable(tickforge_tests
  test_book_scenarios.cpp
  test_flat_book.cpp
  test_fuzz.cpp
  test_spsc_queue.cpp)
target_link_libraries(tickforge_tests PRIVATE tickforge GTest::gtest_main)
target_include_directories(tickforge_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
gtest_discover_tests(tickforge_tests DISCOVERY_TIMEOUT 60)

# Replaces global operator new, so it must be its own binary. Skipped under sanitizers,
# which install their own allocator.
if(NOT TICKFORGE_SANITIZE)
  add_executable(tickforge_no_alloc_tests test_no_alloc.cpp)
  target_link_libraries(tickforge_no_alloc_tests PRIVATE tickforge GTest::gtest_main)
  gtest_discover_tests(tickforge_no_alloc_tests DISCOVERY_TIMEOUT 60)
endif()
