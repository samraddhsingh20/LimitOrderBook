cmake_minimum_required(VERSION 3.18)
project(LimitOrderBook CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_CXX_FLAGS_RELEASE "-O3 -DNDEBUG")

option(LOB_NATIVE "Tune for this machine's CPU" ON)
set(LOB_SANITIZE "" CACHE STRING "Sanitizers to build with, e.g. thread or address,undefined")

find_package(Threads REQUIRED)
enable_testing()

add_library(lob STATIC src/server.cpp)
target_include_directories(lob PUBLIC include)
target_link_libraries(lob PUBLIC Threads::Threads)
target_compile_options(lob PUBLIC -Wall -Wextra -Wpedantic -Wshadow -Wconversion)
if(LOB_NATIVE)
  target_compile_options(lob PUBLIC -march=native)
endif()
if(LOB_SANITIZE)
  target_compile_options(lob PUBLIC -fsanitize=${LOB_SANITIZE} -fno-sanitize-recover=all -g)
  target_link_options(lob PUBLIC -fsanitize=${LOB_SANITIZE})
endif()

add_executable(lob_server src/main.cpp)
target_link_libraries(lob_server PRIVATE lob)

foreach(name containers order_book spsc_ring server)
  add_executable(test_${name} tests/test_${name}.cpp)
  target_link_libraries(test_${name} PRIVATE lob)
  target_include_directories(test_${name} PRIVATE bench)
  add_test(NAME ${name} COMMAND test_${name})
endforeach()

foreach(name engine_latency gateway_latency cache_misses)
  add_executable(${name} bench/${name}.cpp)
  target_link_libraries(${name} PRIVATE lob)
endforeach()
