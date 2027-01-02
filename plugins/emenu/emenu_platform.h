#ifndef _EMENU_PLATFORM_H_
#define _EMENU_PLATFORM_H_

// The system types used by the sources shared between Windows and POSIX

#ifdef _WIN32
#include <shlobj.h>
#else
#include <windows.h>
using LPCWSTR = const wchar_t*;
#endif

#endif
