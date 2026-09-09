cmake_minimum_required(VERSION 3.18)
project(LowLatencyOrderBook CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Optimization flags for ultra-low latency
if(MSVC)
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} /O2 /Oi /GL /MD")
else()
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -O3 -march=native -flto -Wall -Wextra -Wpedantic")
endif()

include_directories(include)

add_library(lob_core STATIC src/order_book.cpp)
add_executable(lob_engine src/main.cpp)
target_link_libraries(lob_engine PRIVATE lob_core pthread)
add_executable(benchmark_latency benchmark/benchmark_latency.cpp)
target_link_libraries(benchmark_latency PRIVATE lob_core)
add_executable(benchmark_baseline benchmark/benchmark_baseline.cpp)