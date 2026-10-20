# =============================================================================
# market_data_feed — inbound market-data / connectivity study project
#
# Layout:
#   mdfeed          static library: the deterministic reference implementation.
#                   Depends on nothing but the standard library, so it builds and
#                   its tests pass on any platform with a C++23 compiler.
#   mdfeed_linux    OPTIONAL Linux-only adapters (UDP multicast receiver, TCP
#                   recovery client). Educational sketches. No test depends on it,
#                   so correctness never depends on a live socket.
#   mdfeed_demo     runnable deterministic end-to-end demo.
#   tests/          CTest suites, each a standalone executable with no external
#                   test framework.
# =============================================================================
cmake_minimum_required(VERSION 3.20)
project(market_data_feed LANGUAGES CXX VERSION 1.0.0)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "" FORCE)
endif()

option(MDFEED_BUILD_LINUX_ADAPTERS "Build the optional Linux socket adapters" ON)
option(MDFEED_WERROR "Treat warnings as errors" OFF)

add_library(mdfeed_flags INTERFACE)
target_compile_options(mdfeed_flags INTERFACE
  -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion
  -Wold-style-cast -Wnon-virtual-dtor -Woverloaded-virtual)
if(MDFEED_WERROR)
  target_compile_options(mdfeed_flags INTERFACE -Werror)
endif()

# ---- reference library (tier 1: deterministic, portable) ---------------------
add_library(mdfeed STATIC
  src/protocol/decoder.cpp
  src/protocol/packet_builder.cpp
  src/transport/stream_framer.cpp
  src/instrument/instrument_map.cpp
  src/sequence/sequence_tracker.cpp
  src/sequence/recovery_controller.cpp
  src/book/order_book.cpp
  src/book/book_invariants.cpp
  src/pipeline/feed_handler.cpp
)
target_include_directories(mdfeed PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(mdfeed PRIVATE mdfeed_flags)

# ---- optional Linux adapters (tier 2: sketches, not on the test path) -------
if(MDFEED_BUILD_LINUX_ADAPTERS AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_library(mdfeed_linux STATIC
    adapters/linux/udp_multicast_receiver.cpp
    adapters/linux/tcp_recovery_client.cpp
  )
  target_include_directories(mdfeed_linux PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR})
  target_link_libraries(mdfeed_linux PUBLIC mdfeed PRIVATE mdfeed_flags)
endif()

# ---- demo -------------------------------------------------------------------
add_executable(mdfeed_demo apps/demo_replay.cpp)
target_link_libraries(mdfeed_demo PRIVATE mdfeed mdfeed_flags)

# ---- tests ------------------------------------------------------------------
find_package(Threads REQUIRED)

enable_testing()

set(MDFEED_TESTS
  test_byte_order
  test_decoder
  test_sequence_tracker
  test_stream_framer
  test_instrument_map
  test_order_book
  test_book_invariants
  test_node_pool
  test_spsc_ring
  test_recovery
  test_end_to_end
)

foreach(test_name IN LISTS MDFEED_TESTS)
  add_executable(${test_name} tests/${test_name}.cpp)
  # Threads::Threads is needed by test_spsc_ring, which runs a real producer and
  # consumer thread. Linking it everywhere keeps the loop simple and costs nothing.
  target_link_libraries(${test_name} PRIVATE mdfeed mdfeed_flags Threads::Threads)
  target_include_directories(${test_name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
  # Test-only mutable access to book internals, used by test_book_invariants to
  # corrupt a book on purpose and prove the invariant checker detects it. Defined
  # for test targets only: the library and demo never see these accessors.
  target_compile_definitions(${test_name} PRIVATE MDFEED_ENABLE_TEST_HOOKS)
  add_test(NAME ${test_name} COMMAND ${test_name})
endforeach()
