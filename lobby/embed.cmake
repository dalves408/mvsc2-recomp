# Writes a file's bytes as a C array: cmake -DIN=<file> -DOUT=<header> [-DNAME=<array name>] -P embed.cmake
if(NOT NAME)
    set(NAME WEBUI_HTML)
endif()
get_filename_component(FROM ${IN} NAME)
file(READ ${IN} HEX HEX)
string(LENGTH "${HEX}" N)
math(EXPR LEN "${N} / 2")
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," BYTES "${HEX}")
string(REGEX REPLACE "(0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,)" "\\1\n" BYTES "${BYTES}")
string(RANDOM LENGTH 8 TMPID)   # its own file: two targets may run this at once
file(WRITE ${OUT}.${TMPID}.new "/* Generated from ${FROM} by embed.cmake; do not edit. */\nstatic const unsigned char ${NAME}[] = {\n${BYTES}0 };\n#define ${NAME}_LEN ${LEN}u\n")
file(COPY_FILE ${OUT}.${TMPID}.new ${OUT} ONLY_IF_DIFFERENT)
file(REMOVE ${OUT}.${TMPID}.new)
