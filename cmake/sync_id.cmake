# cmake -DLIST=<file: one source path a line> -DOUT=<header> -P sync_id.cmake
# The number two games compare before they play each other (mvc2_net_build_id): made from the text of everything that
# decides what a frame computes, so the Windows, Linux and Android builds of one version have the same one. Line endings
# don't count, and neither does the order or place of the files.
file(STRINGS ${LIST} _files)
set(_all "")
foreach(_f IN LISTS _files)
    file(READ "${_f}" _t HEX)
    string(REGEX REPLACE "(..)" "\\1 " _t "${_t}")
    string(REPLACE "0d " "" _t "${_t}")
    string(SHA256 _h "${_t}")
    get_filename_component(_n "${_f}" NAME)
    list(APPEND _all "${_n}:${_h}")
endforeach()
list(SORT _all)
string(SHA256 _h "${_all}")
string(SUBSTRING ${_h} 0 8 _id)
# The tag is for scripts/build_id.py, which reads the ID from a finished game; nothing in the game uses it, so the
# compilers and linkers are told to keep it. Only mvc2_netplay.c includes this header.
file(WRITE ${OUT} "#define MVC2_SYNC_ID 0x${_id}u
#if defined(_MSC_VER)
extern const char mvc2_sync_tag[];
#pragma comment(linker, \"/include:mvc2_sync_tag\")
#else
#if defined(__has_attribute)
#if __has_attribute(retain)
__attribute__((retain))
#endif
#endif
__attribute__((used, visibility(\"default\")))
#endif
const char mvc2_sync_tag[] = \"MVC2-SYNC-ID:${_id}\";
")
message(STATUS "Sync ID ${_id}")
