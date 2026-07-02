cmake_minimum_required(VERSION 3.10)

# FORCE GCC 14 BEFORE THE PROJECT IS INITIALIZED
set(CMAKE_C_COMPILER gcc-14)
set(CMAKE_CXX_COMPILER g++-14)

project(CustomUniquePtrTest LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Threads REQUIRED)

add_compile_options(-Wall -Wextra -Wpedantic -Werror)



# add_executable(test_ptr main.cpp unique_ptr.hpp unique_ptr_practice.hpp)
add_executable(test_lfABAstack main.cpp)

target_link_libraries(test_lfABAstack PRIVATE Threads::Threads)

target_include_directories(test_lfABAstack PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/aba_stack
)