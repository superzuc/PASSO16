# Turns a file into a C++ function returning its bytes (MSVC does not take string literals
# this big). cmake -DIN=<file> -DOUT=<cpp> -DFUNC=<function name> -P embed_page.cmake
if(NOT FUNC)
    set(FUNC builtinPage)
endif()
file(READ "${IN}" hex HEX)
string(LENGTH "${hex}" n)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," arr "${hex}")
math(EXPR bytes "${n} / 2")
file(WRITE "${OUT}" "// generated from ${IN} - do not edit\n#include <string>\nnamespace passo {\nstatic const unsigned char kData[${bytes}] = {${arr}};\nconst std::string& ${FUNC}() { static const std::string s((const char*)kData, sizeof kData); return s; }\n}\n")
