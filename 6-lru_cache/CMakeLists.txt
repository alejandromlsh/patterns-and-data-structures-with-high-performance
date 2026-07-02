cmake_minimum_required(VERSION 3.11)

# Project name and language
project(LRUCacheTest LANGUAGES CXX)

# Enforce strictly standard C++17 globally
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Create the executable from main.cpp
add_executable(lru_test main.cpp)

# Enable strict warnings to catch common errors (best practice for interviews/HFT)
target_compile_options(lru_test PRIVATE -Wall -Wextra -Wpedantic)