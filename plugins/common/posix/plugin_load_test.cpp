/*
Smoke test for a natively built plugin, see "check" in makefile_gcc_linux.

Loads the library with all its symbols resolved, looks up the exported functions and compares the result of GetGlobalInfoW
with version.hpp and guid.hpp of the plugin. They are found through the include path, so the test is compiled for each plugin.

This is not a host: no other functions are called, because they need the Far API.

Usage: plugin_load_test <library> <exported function>...
*/

#include <plugin.hpp>

#include <initguid.h>
#include "guid.hpp"
#include "version.hpp"

#include <cstdio>

#include <dlfcn.h>

static bool check(bool const Condition, const char* const Description)
{
	if (!Condition)
		std::fprintf(stderr, "GetGlobalInfoW: unexpected %s\n", Description);

	return Condition;
}

static bool same(const wchar_t* const Actual, const wchar_t* const Expected)
{
	return Actual && !std::wcscmp(Actual, Expected);
}

static bool same(const VersionInfo& Actual, const VersionInfo& Expected)
{
	return
		Actual.Major == Expected.Major &&
		Actual.Minor == Expected.Minor &&
		Actual.Revision == Expected.Revision &&
		Actual.Build == Expected.Build &&
		Actual.Stage == Expected.Stage;
}

int main(int const Argc, char** const Argv)
{
	if (Argc < 3)
	{
		std::fprintf(stderr, "Usage: %s <library> <exported function>...\n", Argv[0]);
		return 2;
	}

	const auto Module = dlopen(Argv[1], RTLD_NOW | RTLD_LOCAL);
	if (!Module)
	{
		std::fprintf(stderr, "%s\n", dlerror());
		return 1;
	}

	bool Result = true;

	for (int i = 2; i != Argc; ++i)
	{
		if (!dlsym(Module, Argv[i]))
		{
			std::fprintf(stderr, "%s: %s not found\n", Argv[1], Argv[i]);
			Result = false;
		}
	}

	if (const auto GetInfo = reinterpret_cast<decltype(&GetGlobalInfoW)>(dlsym(Module, "GetGlobalInfoW")))
	{
		GlobalInfo Info{};
		GetInfo(&Info);

		Result = check(Info.StructSize == sizeof(Info), "StructSize") && Result;
		Result = check(same(Info.MinFarVersion, FARMANAGERVERSION), "MinFarVersion") && Result;
		Result = check(same(Info.Version, PLUGIN_VERSION), "Version") && Result;
		Result = check(Info.Guid == MainGuid, "Guid") && Result;
		Result = check(same(Info.Title, PLUGIN_NAME), "Title") && Result;
		Result = check(same(Info.Description, PLUGIN_DESC), "Description") && Result;
		Result = check(same(Info.Author, PLUGIN_AUTHOR), "Author") && Result;
	}
	else
	{
		std::fprintf(stderr, "%s: no GetGlobalInfoW\n", Argv[1]);
		Result = false;
	}

	if (dlclose(Module))
	{
		std::fprintf(stderr, "%s\n", dlerror());
		Result = false;
	}

	return Result? 0 : 1;
}
