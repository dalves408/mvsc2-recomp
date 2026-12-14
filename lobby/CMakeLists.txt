# The lobby server (docs/LOBBY.md): standalone, separate from the game's build, for Windows and Linux.
#   cmake -S lobby -B build_lobby && cmake --build build_lobby --config Release
cmake_minimum_required(VERSION 3.21)
project(mvc2_lobby C)

# The web UI page, built into the server as generated/webui_html.h.
set(WEBUI_HTML ${CMAKE_CURRENT_SOURCE_DIR}/webui.html)
set(WEBUI_H ${CMAKE_CURRENT_BINARY_DIR}/generated/webui_html.h)
add_custom_command(OUTPUT ${WEBUI_H}
    COMMAND ${CMAKE_COMMAND} -DIN=${WEBUI_HTML} -DOUT=${WEBUI_H} -P ${CMAKE_CURRENT_SOURCE_DIR}/embed.cmake
    DEPENDS ${WEBUI_HTML} ${CMAKE_CURRENT_SOURCE_DIR}/embed.cmake
    COMMENT "Building the web UI page into the server")

add_executable(mvc2_lobby mvc2_lobby.c ${WEBUI_H})
target_include_directories(mvc2_lobby PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/generated)
if(WIN32)
    target_link_libraries(mvc2_lobby PRIVATE ws2_32 bcrypt advapi32 iphlpapi)
    if(MSVC)
        # the C runtime linked in, so the server runs on a PC without the Visual C++ redistributable
        set_property(TARGET mvc2_lobby PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
        target_compile_options(mvc2_lobby PRIVATE /W3)
    endif()
else()
    find_package(Threads REQUIRED)
    target_link_libraries(mvc2_lobby PRIVATE Threads::Threads m)
    target_compile_options(mvc2_lobby PRIVATE -Wall -Wextra -Wno-format-truncation -O2)   # truncating copies into fixed fields are intended
endif()
