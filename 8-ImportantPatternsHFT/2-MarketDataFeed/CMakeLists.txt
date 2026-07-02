cmake_minimum_required(VERSION 3.10)


# FORCE GCC 14 BEFORE THE PROJECT IS INITIALIZED
set(CMAKE_C_COMPILER gcc-14)
set(CMAKE_CXX_COMPILER g++-14)

project(CustomUniquePtrTest LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_compile_options(-Wall -Wextra -Wpedantic -Werror)

find_package(Threads REQUIRED)

add_executable(test_market_feed main.cpp)


target_include_directories(test_market_feed PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/market_data
)

target_link_libraries(test_market_feed PRIVATE Threads::Threads)
