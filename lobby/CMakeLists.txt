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
    # What players get on Windows (in the game's installer and ZIP): mvc2_server.exe, the icon in the notification area
    # (lobby_tray.c; -cli for a console window), and mvc2_server_cli.exe, the same server in the terminal it is started
    # from. mvc2_lobby.exe is the plain build the scripts and tests use. Built beside the game when this folder is
    # added from the game's CMakeLists.txt.
    # the tray's windows in the game's look: src/mvc2_ui.c, as config.exe and the F1 menu
    add_executable(mvc2_server WIN32 mvc2_lobby.c lobby_tray.c lobby_qr.c ${CMAKE_CURRENT_SOURCE_DIR}/../src/mvc2_ui.c server.rc ${WEBUI_H})
    target_compile_definitions(mvc2_server PRIVATE MVC2_TRAY)
    add_executable(mvc2_server_cli mvc2_lobby.c server.rc ${WEBUI_H})
    set_source_files_properties(lobby_tray.c lobby_qr.c PROPERTIES HEADER_FILE_ONLY TRUE)   # included by mvc2_lobby.c
    target_include_directories(mvc2_server PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../src)
    foreach(t mvc2_lobby mvc2_server mvc2_server_cli)
        target_include_directories(${t} PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/generated)
        target_link_libraries(${t} PRIVATE ws2_32 bcrypt advapi32 iphlpapi)
        set_target_properties(${t} PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
        if(MSVC)
            # the C runtime linked in, so the server runs on a PC without the Visual C++ redistributable
            set_property(TARGET ${t} PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
            target_compile_options(${t} PRIVATE /W3)
        endif()
    endforeach()
    target_link_libraries(mvc2_server PRIVATE shell32 user32 gdi32)
    if(MSVC)
        target_link_options(mvc2_server PRIVATE /ENTRY:mainCRTStartup)   # main(), as the other two
    endif()
else()
    find_package(Threads REQUIRED)
    # dl: the tray icon's GTK and AppIndicator, loaded when the server starts on a desktop (lobby_tray_linux.c)
    target_link_libraries(mvc2_lobby PRIVATE Threads::Threads m ${CMAKE_DL_LIBS})
    target_compile_definitions(mvc2_lobby PRIVATE _GNU_SOURCE)                            # pipe2, accept4
    target_compile_options(mvc2_lobby PRIVATE -Wall -Wextra -O2 $<$<C_COMPILER_ID:GNU>:-Wno-format-truncation>)   # truncating copies into fixed fields are intended (GCC)
    target_sources(mvc2_lobby PRIVATE lcd_hub.c lcd_hub_main.c)                                         # the Pi's LCD HAT, shared with other servers
    set_property(SOURCE mvc2_lobby.c APPEND PROPERTY OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/lobby_tray_linux.c;${CMAKE_CURRENT_SOURCE_DIR}/lobby_qr.c;${CMAKE_CURRENT_SOURCE_DIR}/lcd_mvc2.c;${CMAKE_CURRENT_SOURCE_DIR}/lcd_hub.h;${CMAKE_CURRENT_SOURCE_DIR}/lcd_draw.h;${CMAKE_CURRENT_SOURCE_DIR}/menu_font.h")
    # the tray's icon, beside the program
    configure_file(packaging/mvc2-server.png ${CMAKE_BINARY_DIR}/mvc2-server.png COPYONLY)
endif()
