# Writes a file's bytes as a C array: cmake -DIN=<file> -DOUT=<header> -P embed.cmake
file(READ ${IN} HEX HEX)
string(LENGTH "${HEX}" N)
math(EXPR LEN "${N} / 2")
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," BYTES "${HEX}")
string(REGEX REPLACE "(0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,)" "\\1\n" BYTES "${BYTES}")
file(WRITE ${OUT}.new "/* Generated from webui.html by embed.cmake; do not edit. */\nstatic const unsigned char WEBUI_HTML[] = {\n${BYTES}0 };\n#define WEBUI_HTML_LEN ${LEN}u\n")
file(COPY_FILE ${OUT}.new ${OUT} ONLY_IF_DIFFERENT)
