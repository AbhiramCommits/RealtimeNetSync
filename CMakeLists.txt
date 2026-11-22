cmake_minimum_required(VERSION 3.20)
project(RealtimeNetSync LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(NETSYNC_SANITIZE "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

set(NETSYNC_WARNINGS -Wall -Wextra -Wpedantic -Werror)

add_library(netsync STATIC
    src/sim/sim.cpp
    src/proto/bitstream.cpp
    src/proto/protocol.cpp
    src/net/socket.cpp
    src/net/link.cpp
    src/net/connection.cpp
    src/net/snapshot_buffer.cpp
    src/game/server.cpp
    src/game/client.cpp
)

target_include_directories(netsync PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_options(netsync PUBLIC ${NETSYNC_WARNINGS})
target_compile_features(netsync PUBLIC cxx_std_20)

if(NETSYNC_SANITIZE)
    target_compile_options(netsync PUBLIC -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(netsync PUBLIC -fsanitize=address,undefined)
endif()

enable_testing()

add_executable(test_sim tests/test_sim.cpp)
target_link_libraries(test_sim PRIVATE netsync)
add_test(NAME sim COMMAND test_sim)

add_executable(test_protocol tests/test_protocol.cpp)
target_link_libraries(test_protocol PRIVATE netsync)
add_test(NAME protocol COMMAND test_protocol)

add_executable(test_connection tests/test_connection.cpp)
target_link_libraries(test_connection PRIVATE netsync)
add_test(NAME connection COMMAND test_connection)

add_executable(test_replication tests/test_replication.cpp)
target_link_libraries(test_replication PRIVATE netsync)
add_test(NAME replication COMMAND test_replication)

add_executable(test_integration tests/test_integration.cpp)
target_link_libraries(test_integration PRIVATE netsync)
add_test(NAME integration COMMAND test_integration)

add_executable(netsync_server apps/server_main.cpp)
target_link_libraries(netsync_server PRIVATE netsync)
set_target_properties(netsync_server PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/apps)

add_executable(netsync_client apps/client_main.cpp)
target_link_libraries(netsync_client PRIVATE netsync)
set_target_properties(netsync_client PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/apps)

add_executable(netsync_bench apps/bench_main.cpp)
target_link_libraries(netsync_bench PRIVATE netsync)
set_target_properties(netsync_bench PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/apps)

set(NETSYNC_APP_TARGETS netsync_server netsync_client netsync_bench)
