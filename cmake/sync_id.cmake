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
file(WRITE ${OUT} "#define MVC2_SYNC_ID 0x${_id}u\n")
message(STATUS "Sync ID ${_id}")
