# mkw100-server: MKW100's online lobby and race rooms alone (docs/mkw100/netplay-server.md).
#
#   cmake -S runtime/netplay-server -B build-server -DCMAKE_BUILD_TYPE=Release
#   cmake --build build-server
#
# Builds with any C++17 compiler on Linux or Windows; it needs nothing but the lobby's and relay's
# sources from runtime/src/hle.
cmake_minimum_required(VERSION 3.16)
project(mkw100_server CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release)
endif()

set(MKW100_HLE ${CMAKE_CURRENT_SOURCE_DIR}/../src/hle)
add_executable(mkw100-server
    main.cpp
    ${MKW100_HLE}/netplay_lobby.cpp
    ${MKW100_HLE}/netplay_relay.cpp)
# include/ first: its runtime_log.h stands in for the runtime's.
target_include_directories(mkw100-server PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include ${MKW100_HLE})

find_package(Threads REQUIRED)
target_link_libraries(mkw100-server PRIVATE Threads::Threads)
if(WIN32)
    target_link_libraries(mkw100-server PRIVATE ws2_32)
    if(MINGW)
        target_link_options(mkw100-server PRIVATE -static)
    endif()
endif()
