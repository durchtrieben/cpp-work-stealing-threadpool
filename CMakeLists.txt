cmake_minimum_required(VERSION 3.20)
project(work_stealing_threadpool LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(POLICY CMP0135)
  cmake_policy(SET CMP0135 NEW)
endif()

option(WS_BUILD_TESTS "Build unit tests" ON)
option(WS_BUILD_BENCHMARKS "Build benchmarks" ON)
option(WS_BUILD_EXAMPLES "Build examples" ON)
option(WS_ENABLE_ASAN "Build with AddressSanitizer (plus UBSan on GCC/Clang)" OFF)

find_package(Threads REQUIRED)

# Warnings and sanitizers for our own targets, not for fetched dependencies.
add_library(ws_build_flags INTERFACE)
if(MSVC)
  target_compile_options(ws_build_flags INTERFACE /W4)
  if(WS_ENABLE_ASAN)
    target_compile_options(ws_build_flags INTERFACE /fsanitize=address)
  endif()
else()
  target_compile_options(ws_build_flags INTERFACE -Wall -Wextra -Wpedantic)
  if(WS_ENABLE_ASAN)
    set(sanitize -fsanitize=address,undefined -fno-sanitize-recover=all)
    target_compile_options(ws_build_flags INTERFACE ${sanitize} -fno-omit-frame-pointer)
    target_link_options(ws_build_flags INTERFACE ${sanitize})
  endif()
endif()

add_library(ws_thread_pool src/thread_pool.cpp)
add_library(ws::thread_pool ALIAS ws_thread_pool)
target_include_directories(ws_thread_pool PUBLIC include)
target_compile_features(ws_thread_pool PUBLIC cxx_std_20)
target_link_libraries(ws_thread_pool
  PUBLIC Threads::Threads
  PRIVATE $<BUILD_INTERFACE:ws_build_flags>)

if(WS_BUILD_EXAMPLES)
  add_executable(parallel_sum examples/parallel_sum.cpp)
  target_link_libraries(parallel_sum PRIVATE ws::thread_pool ws_build_flags)
endif()

include(FetchContent)

if(WS_BUILD_TESTS)
  set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
  set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(googletest
    URL https://github.com/google/googletest/archive/refs/tags/v1.18.0.tar.gz)
  FetchContent_MakeAvailable(googletest)

  enable_testing()
  include(GoogleTest)
  add_executable(thread_pool_test tests/thread_pool_test.cpp)
  target_link_libraries(thread_pool_test
    PRIVATE ws::thread_pool ws_build_flags GTest::gtest_main)
  # A deadlock or lost wake-up should fail the run, not hang it.
  gtest_discover_tests(thread_pool_test PROPERTIES TIMEOUT 60)
endif()

if(WS_BUILD_BENCHMARKS)
  set(BENCHMARK_ENABLE_TESTING OFF CACHE BOOL "" FORCE)
  set(BENCHMARK_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(benchmark
    URL https://github.com/google/benchmark/archive/refs/tags/v1.10.0.tar.gz)
  FetchContent_MakeAvailable(benchmark)

  add_executable(pool_benchmarks bench/pool_benchmarks.cpp)
  target_link_libraries(pool_benchmarks
    PRIVATE ws::thread_pool ws_build_flags benchmark::benchmark_main)
endif()
