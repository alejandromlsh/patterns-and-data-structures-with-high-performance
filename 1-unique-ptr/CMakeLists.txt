cmake_minimum_required(VERSION 3.10)
project(CustomUniquePtrTest LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_compile_options(-Wall -Wextra -Wpedantic -Werror)


# add_executable(test_ptr main.cpp unique_ptr.hpp unique_ptr_practice.hpp)
add_executable(test_ptr main.cpp)


target_include_directories(test_ptr PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/unique_src
    ${CMAKE_CURRENT_SOURCE_DIR}/move_forward_src
)