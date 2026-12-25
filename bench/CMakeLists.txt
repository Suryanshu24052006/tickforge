add_executable(book_bench book_bench.cpp)
target_link_libraries(book_bench PRIVATE tickforge benchmark::benchmark)

# Multi-threaded, so it times itself instead of using Google Benchmark.
add_executable(spsc_bench spsc_bench.cpp)
target_link_libraries(spsc_bench PRIVATE tickforge)
