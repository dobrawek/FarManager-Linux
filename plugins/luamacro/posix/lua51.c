/*
Lua 5.1 as a single translation unit, same as etc/all.c in its distribution. The sources are not modified, see LUA_DIR in makefile_gcc.

This is the interpreter built into luamacro.so. LuaFar has its own versions of linit, loadlib and liolib.
*/

#define luaall_c

#if defined(__GNUC__) && !defined(__clang__)
// Third-party code
#pragma GCC diagnostic ignored "-Waddress"
#pragma GCC diagnostic ignored "-Wcast-qual"
#pragma GCC diagnostic ignored "-Wduplicated-branches"
#pragma GCC diagnostic ignored "-Wlogical-op"
#pragma GCC diagnostic ignored "-Wmisleading-indentation"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-function"
#endif

// Before the macros of Lua: ldebug.h defines getline
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lapi.c"
#include "lcode.c"
#include "ldebug.c"
#include "ldo.c"
#include "ldump.c"
#include "lfunc.c"
#include "lgc.c"
#include "llex.c"
#include "lmem.c"
#include "lobject.c"
#include "lopcodes.c"
#include "lparser.c"
#include "lstate.c"
#include "lstring.c"
#include "ltable.c"
#include "ltm.c"
#include "lundump.c"
#include "lvm.c"
#include "lzio.c"

#include "lauxlib.c"
#include "lbaselib.c"
#include "ldblib.c"
#include "lmathlib.c"
#include "loslib.c"
#include "lstrlib.c"
#include "ltablib.c"
