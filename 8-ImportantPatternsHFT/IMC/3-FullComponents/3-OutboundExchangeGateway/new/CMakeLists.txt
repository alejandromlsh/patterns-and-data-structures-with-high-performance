cmake_minimum_required(VERSION 3.16)
project(outbound_gateway CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_compile_options(-Wall -Wextra)

add_executable(demo src/main.cpp)
target_include_directories(demo PRIVATE include)
