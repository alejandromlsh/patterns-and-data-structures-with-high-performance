cmake_minimum_required(VERSION 3.15)

project(shape_visitor_project VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)


set(LIB_SOURCES
    src/shapes.cpp
    src/visitor.cpp
)

add_executable(${PROJECT_NAME} src/main.cpp ${LIB_SOURCES})
target_include_directories(${PROJECT_NAME} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)

enable_testing()

add_executable(visitor_tests
    tests/shape_visitor_tests.cpp
    ${LIB_SOURCES}
)

target_include_directories(visitor_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)

add_test(
    NAME visitor_tests
    COMMAND visitor_tests
)
