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

set(NETSYNC_APP_TARGETS "")
