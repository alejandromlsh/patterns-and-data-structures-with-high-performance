cmake_minimum_required(VERSION 3.10)
project(CustomUniquePtrTest LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_compile_options(-Wall -Wextra -Wpedantic -Werror)

find_package(Threads REQUIRED)

add_executable(test_mem_pool main.cpp)


target_include_directories(test_mem_pool PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/memory_pool_fix_size
)

target_link_libraries(test_mem_pool PRIVATE Threads::Threads)
