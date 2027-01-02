#ifndef WINDOWS_H_8C0E6F0B_53A7_4E0C_9C5B_2B1F6D0A7E34
#define WINDOWS_H_8C0E6F0B_53A7_4E0C_9C5B_2B1F6D0A7E34
#pragma once

/*
What the plugin API and the ported plugins need from <windows.h> on non-Windows platforms.

plugin.hpp is generated and includes <windows.h> unconditionally, so the name has to be the same.
This directory is in the include path only in makefile_gcc_linux.

This is NOT an emulation of the Windows API. Only data types and string functions with a complete native
implementation belong here. Do not add any stubs: a call to an API that has not been ported must remain a compilation error.
*/

#ifdef _WIN32
#error This file is not for Windows
#endif

#ifndef __cplusplus
#error C++ only
#endif

#ifndef UNICODE
#error Only Unicode plugins are supported
#endif

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cwchar>

#include "../../../far/platform.sdk/sdk_posix.h"

#define __int64 long long

#define ARRAYSIZE(Array) (sizeof(Array) / sizeof(*(Array)))

using INT_PTR = intptr_t;
using LPWSTR = wchar_t*;

union ULARGE_INTEGER
{
	__extension__ struct
	{
		DWORD LowPart;
		DWORD HighPart;
	};
	uint64_t QuadPart;
};

// Only declares the GUID. Include <initguid.h> to define it.
#define DEFINE_GUID(Name, l, w1, w2, b1, b2, b3, b4, b5, b6, b7, b8) \
	extern "C" const GUID Name

// As in Windows, null pointers are allowed in all these functions.

inline int lstrlenW(const wchar_t* const Str)
{
	return Str? static_cast<int>(std::wcslen(Str)) : 0;
}

inline wchar_t* lstrcpyW(wchar_t* const Dest, const wchar_t* const Src)
{
	return Dest && Src? std::wcscpy(Dest, Src) : nullptr;
}

inline wchar_t* lstrcatW(wchar_t* const Dest, const wchar_t* const Src)
{
	return Dest && Src? std::wcscat(Dest, Src) : nullptr;
}

// Size includes the terminating null character, which is always written
inline wchar_t* lstrcpynW(wchar_t* const Dest, const wchar_t* const Src, int const Size)
{
	if (!Dest || !Src)
		return nullptr;

	if (Size <= 0)
		return Dest;

	const auto Length = wcsnlen(Src, Size - 1);
	std::wmemcpy(Dest, Src, Length);
	Dest[Length] = L'\0';
	return Dest;
}

// Unlike in Windows, the order is ordinal, not linguistic: only identical strings are equal
inline int lstrcmpW(const wchar_t* const Str1, const wchar_t* const Str2)
{
	if (!Str1 || !Str2)
		return (Str1 != nullptr) - (Str2 != nullptr);

	return std::wcscmp(Str1, Str2);
}

// Ditto. The case of non-ASCII characters is ignored according to LC_CTYPE of the process.
inline int lstrcmpiW(const wchar_t* const Str1, const wchar_t* const Str2)
{
	if (!Str1 || !Str2)
		return (Str1 != nullptr) - (Str2 != nullptr);

	return wcscasecmp(Str1, Str2);
}

#define lstrlen lstrlenW
#define lstrcpy lstrcpyW
#define lstrcat lstrcatW
#define lstrcpyn lstrcpynW
#define lstrcmp lstrcmpW
#define lstrcmpi lstrcmpiW

#endif // WINDOWS_H_8C0E6F0B_53A7_4E0C_9C5B_2B1F6D0A7E34
