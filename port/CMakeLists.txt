# Marvel vs. Capcom 2 for Linux and Android. (Windows: ../CMakeLists.txt.)
#   cmake -S port -B build_linux -G Ninja -DCMAKE_BUILD_TYPE=Release -DXBOXRECOMP_DIR=<toolkit>
#   cmake --build build_linux
cmake_minimum_required(VERSION 3.20)
project(mvc2_recomp C CXX)
if(NOT CMAKE_C_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR "Use clang: -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++")
endif()
get_filename_component(MVC2_ROOT ${CMAKE_CURRENT_SOURCE_DIR} DIRECTORY)
set(XBOXRECOMP_DIR ${MVC2_ROOT}/../tools/xboxrecomp-netplay CACHE PATH "The xboxrecomp toolkit")
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_EXTENSIONS ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(XBOX_POSIX_SDL3 ON CACHE BOOL "" FORCE)
# No fused multiply-adds anywhere: they round differently, and two games must compute the same.
add_compile_options(-ffp-contract=off -fno-strict-aliasing -fno-omit-frame-pointer -fsigned-char)
add_compile_definitions(_GNU_SOURCE XBOX_POSIX_SDL3=1)
# Which paths of the code are busy, counted in real fights, so that the compiler lays it out for them (it changes no result).
# MVC2_PROFILE=gen: a build that counts; none: without; else the file with the counts (.profdata), made by the same clang.
set(MVC2_PROFILE "" CACHE STRING "gen, none or a .profdata file")
if(ANDROID AND NOT MVC2_PROFILE AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/android/mvc2.profdata)
    set(MVC2_PROFILE ${CMAKE_CURRENT_SOURCE_DIR}/android/mvc2.profdata)
endif()
if(MVC2_PROFILE STREQUAL "gen")
    add_compile_options(-fprofile-generate)
    add_link_options(-fprofile-generate)
    add_compile_definitions(MVC2_PROFILE_GEN=1)
elseif(MVC2_PROFILE AND NOT MVC2_PROFILE STREQUAL "none")
    file(SHA256 ${MVC2_PROFILE} PROFILE_ID)              # in the options, so that new counts build everything again
    add_compile_definitions(MVC2_PROFILE_ID="${PROFILE_ID}")
    add_compile_options(-fprofile-use=${MVC2_PROFILE} -Wno-profile-instr-out-of-date -Wno-profile-instr-unprofiled -Wno-backend-plugin)
endif()
if(ANDROID)      # where the game's registers are kept
    add_compile_options(-include ${CMAKE_CURRENT_SOURCE_DIR}/include/recomp_regs.h)
endif()

option(MVC2_RELEASE "Player release build" OFF)
set(MVC2_VERSION "dev" CACHE STRING "The version the log names")
add_compile_definitions(MVC2_VERSION="${MVC2_VERSION}")
if(MVC2_RELEASE)
    add_compile_definitions(MVC2_RELEASE=1)
endif()

add_subdirectory(${XBOXRECOMP_DIR} ${CMAKE_BINARY_DIR}/xboxrecomp)

include(${MVC2_ROOT}/cmake/sync_sources.cmake)
file(GLOB GEN CONFIGURE_DEPENDS ${MVC2_ROOT}/src/recomp/gen/*.c)
set(SRC ${MVC2_ROOT}/src)
set(CM ${MVC2_ROOT}/third_party/core_math)

add_library(core_math STATIC ${CM}/sin.c ${CM}/cos.c ${CM}/tan.c ${CM}/atan2.c ${CM}/log2.c)
target_compile_options(core_math PRIVATE -O2 -w)

add_library(game_code STATIC ${GEN} ${SRC}/recomp_manual.c)
target_compile_options(game_code PRIVATE -O2 -w -fms-extensions "SHELL:-include ${SRC}/mvc2_math.h")
target_include_directories(game_code PRIVATE include ${SRC} ${SRC}/recomp ${XBOXRECOMP_DIR}/include ${XBOXRECOMP_DIR}/src)

# The 7z reader for the texture pack (public domain).
set(LZ ${MVC2_ROOT}/third_party/lzma)
add_library(lzma STATIC ${LZ}/7zArcIn.c ${LZ}/7zBuf.c ${LZ}/7zCrc.c ${LZ}/7zCrcOpt.c ${LZ}/7zStream.c ${LZ}/7zAlloc.c ${LZ}/7zFile.c ${LZ}/LzmaDec.c ${LZ}/Lzma2Dec.c
    ${LZ}/7zDec.c ${LZ}/Bcj2.c ${LZ}/Bra.c ${LZ}/Bra86.c ${LZ}/BraIA64.c ${LZ}/Delta.c ${LZ}/CpuArch.c)
target_compile_options(lzma PRIVATE -O2 -w)
target_compile_definitions(lzma PRIVATE Z7_NO_METHODS_FILTERS)

set(MVC2_SOURCES
    ${SRC}/mvc2_keymap.c ${SRC}/mvc2_unlocks.c ${SRC}/mvc2_rules.c ${SRC}/mvc2_vibrate.c ${SRC}/mvc2_buttons.c ${SRC}/mvc2_music.c ${SRC}/mvc2_mods.c
    ${SRC}/mvc2_music_dec.c ${SRC}/mvc2_paths.c ${SRC}/mvc2_netplay.c ${SRC}/mvc2_bot.c ${SRC}/mvc2_bot_moves.c
    ${SRC}/mvc2_fighters.c
    ${SRC}/mvc2_ui.c ${SRC}/mvc2_art.c ${SRC}/mvc2_overlay.c ${SRC}/mvc2_prompt.c ${SRC}/mvc2_icons.c ${SRC}/mvc2_find.c ${SRC}/mvc2_panel.c
    ${SRC}/mvc2_room.c ${SRC}/mvc2_phone.c ${SRC}/mvc2_borders.c
    src/main_posix.c src/win_extra.c src/render_null.c src/render_gpu.c src/sprite_filter_gpu.c src/pack.c src/window.c src/stubs.c
    src/gdi.c src/user.c src/proc.c src/share.c src/texture_job_posix.c src/picture.c src/firstrun_posix.c src/storage.c src/diag_posix.c src/touch.c)
option(MVC2_BOT_ONLY "A room's bot: no window, sound or pads, and no SDL library" OFF)
if(MVC2_BOT_ONLY)
    list(APPEND MVC2_SOURCES src/sdl_none.c)
    add_compile_definitions(MVC2_BOT_ONLY=1)
    set_source_files_properties(${XBOXRECOMP_DIR}/src/kernel/nv2a_pb_exec.c TARGET_DIRECTORY xbox_kernel PROPERTIES
        COMPILE_DEFINITIONS xbox_nv2a_skip_draws=port_bot_skip_draws)
    set_source_files_properties(${XBOXRECOMP_DIR}/src/kernel/xbox_memory_layout.c TARGET_DIRECTORY xbox_kernel PROPERTIES
        COMPILE_DEFINITIONS Sleep=port_bot_sleep)
endif()
if(ANDROID)
    list(APPEND MVC2_SOURCES src/android.c src/layer_android.c src/regs_android.c)
    set_source_files_properties(${GEN} PROPERTIES COMPILE_DEFINITIONS RECOMP_REGS_READY)
endif()

include(${MVC2_ROOT}/cmake/pubsrv.cmake)
include(${MVC2_ROOT}/cmake/texture_payload.cmake)
set(PHONE_CHAT_H ${CMAKE_CURRENT_BINARY_DIR}/generated/phone_chat_html.h)
add_custom_command(OUTPUT ${PHONE_CHAT_H}
    COMMAND ${CMAKE_COMMAND} -DIN=${MVC2_ROOT}/resources/phone_chat.html -DOUT=${PHONE_CHAT_H} -DNAME=PHONE_HTML -P ${MVC2_ROOT}/lobby/embed.cmake
    DEPENDS ${MVC2_ROOT}/resources/phone_chat.html ${MVC2_ROOT}/lobby/embed.cmake)
list(APPEND MVC2_SOURCES ${PHONE_CHAT_H})
if(ANDROID)
    add_library(mvc2_recomp SHARED ${MVC2_SOURCES} ${MVC2_SYNC_H})
    set_target_properties(mvc2_recomp PROPERTIES OUTPUT_NAME main)
    target_link_libraries(mvc2_recomp PRIVATE log android)
    target_link_options(mvc2_recomp PRIVATE -Wl,-z,max-page-size=16384 -Wl,-Bsymbolic -Wl,--no-dependent-libraries)
else()
    add_executable(mvc2_recomp ${MVC2_SOURCES} ${MVC2_SYNC_H})
endif()
target_compile_options(mvc2_recomp PRIVATE -O2 -fms-extensions -fshort-wchar -Wno-everything)
set_source_files_properties(${SRC}/mvc2_netplay.c PROPERTIES COMPILE_OPTIONS "-include;${MVC2_SYNC_H}" OBJECT_DEPENDS ${MVC2_SYNC_H})
target_include_directories(mvc2_recomp PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/generated ${MVC2_ROOT}/installer ${LZ} include ${SRC} ${SRC}/recomp ${XBOXRECOMP_DIR}/include ${XBOXRECOMP_DIR}/src)
target_link_libraries(mvc2_recomp PRIVATE lzma -Wl,--start-group game_code core_math xboxrecomp -Wl,--end-group m)
