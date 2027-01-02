// The metadata of the plugin comes from _globalinfo.lua.
// This is the same information for the tests of the native build, see common/posix/plugin_load_test.cpp
#include <farversion.hpp>

#define PLUGIN_BUILD 960
#define PLUGIN_DESC L"Far macros in Lua"
#define PLUGIN_NAME L"LuaMacro"
#define PLUGIN_FILENAME L"luamacro.dll"
#define PLUGIN_AUTHOR L"Shmuel Zeigerman & Far Group"
#define PLUGIN_VERSION MAKEFARVERSION(FARMANAGERVERSION_MAJOR,FARMANAGERVERSION_MINOR,FARMANAGERVERSION_REVISION,PLUGIN_BUILD,VS_RELEASE)
