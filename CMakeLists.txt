cmake_minimum_required(VERSION 3.20)
project(orderbook CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# OB_SANITIZE: "" (none), "address,undefined" or "thread".
set(OB_SANITIZE "" CACHE STRING "Sanitizers to enable")

find_package(Threads REQUIRED)

add_library(ob_flags INTERFACE)
target_compile_options(ob_flags INTERFACE -Wall -Wextra -Wpedantic -Werror)
target_include_directories(ob_flags INTERFACE ${CMAKE_SOURCE_DIR}/include)
if(OB_SANITIZE)
  target_compile_options(ob_flags INTERFACE -fsanitize=${OB_SANITIZE} -fno-omit-frame-pointer -g)
  target_link_options(ob_flags INTERFACE -fsanitize=${OB_SANITIZE})
  if(OB_SANITIZE MATCHES "undefined")
    target_compile_options(ob_flags INTERFACE -fno-sanitize-recover=undefined)
  endif()
endif()

add_library(ob STATIC src/feed.cpp src/replay.cpp)
target_link_libraries(ob PUBLIC ob_flags Threads::Threads)

enable_testing()
add_subdirectory(tests)
