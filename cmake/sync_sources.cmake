# What decides the game's state, for cmake/sync_id.cmake. MVC2_ROOT and XBOXRECOMP_DIR are set by the including file.
# Used by the Windows build (CMakeLists.txt) and the Linux and Android one (port/CMakeLists.txt).
file(GLOB MVC2_SYNC_SOURCES CONFIGURE_DEPENDS
    ${MVC2_ROOT}/src/recomp/gen/*.c ${MVC2_ROOT}/src/recomp/gen/*.h
    ${MVC2_ROOT}/src/recomp_manual.c ${MVC2_ROOT}/src/mvc2_math.h ${MVC2_ROOT}/src/mvc2_netplay.c
    ${MVC2_ROOT}/src/mvc2_unlocks.c ${MVC2_ROOT}/src/mvc2_rules.c ${MVC2_ROOT}/src/mvc2_buttons.c
    ${MVC2_ROOT}/third_party/core_math/*.c ${MVC2_ROOT}/third_party/core_math/*.h
    ${XBOXRECOMP_DIR}/src/kernel/*.c ${XBOXRECOMP_DIR}/src/kernel/*.h
    ${XBOXRECOMP_DIR}/src/usb/*.c ${XBOXRECOMP_DIR}/src/usb/*.h)
set(MVC2_SYNC_H ${CMAKE_CURRENT_BINARY_DIR}/generated/mvc2_sync_id.h)
set(_l ${CMAKE_CURRENT_BINARY_DIR}/generated/sync_sources.txt)
list(JOIN MVC2_SYNC_SOURCES "\n" _t)
file(CONFIGURE OUTPUT ${_l} CONTENT "${_t}\n" @ONLY)
add_custom_command(OUTPUT ${MVC2_SYNC_H}
    COMMAND ${CMAKE_COMMAND} -DLIST=${_l} -DOUT=${MVC2_SYNC_H} -P ${MVC2_ROOT}/cmake/sync_id.cmake
    DEPENDS ${MVC2_SYNC_SOURCES} ${MVC2_ROOT}/cmake/sync_id.cmake
    COMMENT "Sync ID" VERBATIM)
