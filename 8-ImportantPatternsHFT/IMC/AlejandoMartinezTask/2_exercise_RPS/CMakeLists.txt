cmake_minimum_required(VERSION 3.15)

project(rps_game
    VERSION 1.0
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_executable(rps_game
    src/main.cpp
    src/Domain.cpp
    src/Player.cpp
    src/RoundResolver.cpp
    src/Game.cpp
)

target_include_directories(rps_game
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

include(CTest)

add_executable(rps_tests
    tests/rps_tests.cpp
    src/Domain.cpp
    src/Game.cpp
    src/Player.cpp
    src/RoundResolver.cpp
)

target_include_directories(rps_tests PRIVATE include)

target_compile_features(rps_tests PRIVATE cxx_std_23)

target_compile_options(rps_tests PRIVATE -Wall -Wextra -Wpedantic -Wconversion)

add_test(NAME rps_tests COMMAND rps_tests)