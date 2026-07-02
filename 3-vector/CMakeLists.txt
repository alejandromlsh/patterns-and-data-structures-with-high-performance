cmake_minimum_required(VERSION 3.10)
project(CustomVectorTest LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_compile_options(-g -Wall -Wextra -Wpedantic -Werror)


# add_executable(test_ptr main.cpp unique_ptr.hpp unique_ptr_practice.hpp)
add_executable(test_standard_vector main.cpp)


target_include_directories(test_standard_vector PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)