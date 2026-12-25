# The "...3.31" upper bound turns on newer policies when available, e.g. CMP0168:
# FetchContent downloads directly instead of running a nested sub-build.
cmake_minimum_required(VERSION 3.25...3.31)
project(TickForge VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)   # clang-tidy and clangd read this

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "" FORCE)
endif()

option(TICKFORGE_BUILD_TESTS "Build unit and fuzz tests" ON)
option(TICKFORGE_BUILD_BENCH "Build Google Benchmark benchmarks" ON)
option(TICKFORGE_WERROR "Treat warnings as errors" OFF)
# Comma-separated list passed to -fsanitize=, e.g. "address,undefined" or "thread".
set(TICKFORGE_SANITIZE "" CACHE STRING "Sanitizers to enable")

# ---- warnings / sanitizers, applied through an interface target -------------
add_library(tickforge_options INTERFACE)
target_compile_options(tickforge_options INTERFACE
  -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion
  -Wold-style-cast -Wnon-virtual-dtor -Woverloaded-virtual)
if(TICKFORGE_WERROR)
  target_compile_options(tickforge_options INTERFACE -Werror)
endif()
if(TICKFORGE_SANITIZE)
  target_compile_options(tickforge_options INTERFACE
    -fsanitize=${TICKFORGE_SANITIZE} -fno-omit-frame-pointer -fno-sanitize-recover=all)
  target_link_options(tickforge_options INTERFACE -fsanitize=${TICKFORGE_SANITIZE})
endif()

# ---- library ----------------------------------------------------------------
find_package(Threads REQUIRED)
add_library(tickforge
  src/cpu.cpp
  src/flat_book.cpp
  src/map_book.cpp
  src/pipeline.cpp)
target_include_directories(tickforge PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(tickforge PUBLIC tickforge_options Threads::Threads)

# ---- tests ------------------------------------------------------------------
if(TICKFORGE_BUILD_TESTS)
  enable_testing()
  include(FetchContent)
  FetchContent_Declare(googletest
    URL https://github.com/google/googletest/archive/refs/tags/v1.15.2.tar.gz
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SYSTEM)  # treat gtest headers as system headers: our strict warnings do not apply to them
  set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
  FetchContent_MakeAvailable(googletest)
  add_subdirectory(tests)
endif()

# ---- benchmarks -------------------------------------------------------------
if(TICKFORGE_BUILD_BENCH)
  include(FetchContent)
  set(BENCHMARK_ENABLE_TESTING OFF CACHE BOOL "" FORCE)
  set(BENCHMARK_ENABLE_GTEST_TESTS OFF CACHE BOOL "" FORCE)
  set(BENCHMARK_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
  # A dependency's warnings are not ours to fix; newer compilers add warnings it trips.
  set(BENCHMARK_ENABLE_WERROR OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(benchmark
    URL https://github.com/google/benchmark/archive/refs/tags/v1.9.1.tar.gz
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SYSTEM)
  FetchContent_MakeAvailable(benchmark)
  add_subdirectory(bench)
endif()
