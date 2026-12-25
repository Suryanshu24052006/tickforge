add_executable(book_bench book_bench.cpp)
target_link_libraries(book_bench PRIVATE tickforge benchmark::benchmark)
