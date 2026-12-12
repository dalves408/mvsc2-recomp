# The lobby server (docs/LOBBY.md): standalone, separate from the game's build, for Windows and Linux.
#   cmake -S lobby -B build_lobby && cmake --build build_lobby --config Release
cmake_minimum_required(VERSION 3.16)
project(mvc2_lobby C)

add_executable(mvc2_lobby mvc2_lobby.c)
if(WIN32)
    target_link_libraries(mvc2_lobby PRIVATE ws2_32)
    if(MSVC)
        # the C runtime linked in, so the server runs on a PC without the Visual C++ redistributable
        set_property(TARGET mvc2_lobby PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
        target_compile_options(mvc2_lobby PRIVATE /W3)
    endif()
else()
    find_package(Threads REQUIRED)
    target_link_libraries(mvc2_lobby PRIVATE Threads::Threads)
    target_compile_options(mvc2_lobby PRIVATE -Wall -Wextra -O2)
endif()
