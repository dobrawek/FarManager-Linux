/*
<windows.h> of the native (non-Windows) build of LuaMacro.

LuaFar is written in C, while common/posix/windows.h is for C++ only. This directory precedes common/posix in the include path:
C++ sources (the tests) get the common file, C sources get the same data types in C and the functions implemented in posix_api.c.

The layouts must be the same as in far/platform.sdk/sdk_posix.h, see posix_test.cpp and the assertions below.

Same rule as in the common file: no stubs. A function that has no native implementation is not declared,
so the code that needs it must be excluded explicitly.
*/

#ifdef _WIN32
#error This file is not for Windows
#endif

#ifdef __cplusplus

#include_next <windows.h>

#else

#ifndef LUAMACRO_POSIX_WINDOWS_H
#define LUAMACRO_POSIX_WINDOWS_H

#include <errno.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <wchar.h>
#include <wctype.h>

#define WINAPI
#define WINAPIV
#define CALLBACK
#define __cdecl
#define __declspec(Attribute)
#define __int64 __INT64_TYPE__ // the same type as int64_t, can be combined with "unsigned"

#define FALSE 0
#define TRUE  1
#define MAX_PATH 260

typedef uint8_t BYTE;
typedef uint8_t BOOLEAN;
typedef uint16_t WORD;
typedef uint32_t DWORD;
typedef uint32_t UINT;
typedef uint32_t ULONG;
typedef int BOOL;
typedef int INT;
typedef int16_t SHORT;
typedef int32_t LONG;
typedef int64_t INT64;
typedef uint64_t UINT64;
typedef intptr_t INT_PTR;
typedef wchar_t WCHAR;
typedef wchar_t* LPWSTR;
typedef const wchar_t* LPCWSTR;
typedef void* LPVOID;
typedef DWORD COLORREF;
typedef DWORD LCID;
typedef void* LPSECURITY_ATTRIBUTES;

typedef void* HANDLE;
#define INVALID_HANDLE_VALUE ((HANDLE)(intptr_t)-1)

typedef struct HWND__* HWND;
typedef struct HICON__* HICON;
typedef struct HKL__* HKL;
typedef struct HMODULE__* HMODULE;
typedef HMODULE HINSTANCE;
typedef intptr_t (*FARPROC)(void);

typedef struct GUID
{
	uint32_t Data1;
	uint16_t Data2;
	uint16_t Data3;
	uint8_t Data4[8];
} GUID;

#define IsEqualGUID(Guid1, Guid2) (memcmp((Guid1), (Guid2), sizeof(GUID)) == 0)

typedef struct FILETIME
{
	DWORD dwLowDateTime;
	DWORD dwHighDateTime;
} FILETIME;

typedef union LARGE_INTEGER
{
	__extension__ struct
	{
		DWORD LowPart;
		LONG HighPart;
	};
	long long QuadPart;
} LARGE_INTEGER;

typedef struct SYSTEMTIME
{
	WORD wYear;
	WORD wMonth;
	WORD wDayOfWeek;
	WORD wDay;
	WORD wHour;
	WORD wMinute;
	WORD wSecond;
	WORD wMilliseconds;
} SYSTEMTIME;

typedef struct POINT { LONG x, y; } POINT;
typedef struct RECT { LONG left, top, right, bottom; } RECT;
typedef struct COORD { SHORT X, Y; } COORD;
typedef struct SMALL_RECT { SHORT Left, Top, Right, Bottom; } SMALL_RECT;

typedef struct KEY_EVENT_RECORD
{
	BOOL bKeyDown;
	WORD wRepeatCount;
	WORD wVirtualKeyCode;
	WORD wVirtualScanCode;
	union
	{
		WCHAR UnicodeChar;
		char AsciiChar;
	} uChar;
	DWORD dwControlKeyState;
} KEY_EVENT_RECORD;

typedef struct MOUSE_EVENT_RECORD
{
	COORD dwMousePosition;
	DWORD dwButtonState;
	DWORD dwControlKeyState;
	DWORD dwEventFlags;
} MOUSE_EVENT_RECORD;

typedef struct WINDOW_BUFFER_SIZE_RECORD { COORD dwSize; } WINDOW_BUFFER_SIZE_RECORD;
typedef struct MENU_EVENT_RECORD { unsigned dwCommandId; } MENU_EVENT_RECORD;
typedef struct FOCUS_EVENT_RECORD { BOOL bSetFocus; } FOCUS_EVENT_RECORD;

typedef struct INPUT_RECORD
{
	WORD EventType;
	union
	{
		KEY_EVENT_RECORD KeyEvent;
		MOUSE_EVENT_RECORD MouseEvent;
		WINDOW_BUFFER_SIZE_RECORD WindowBufferSizeEvent;
		MENU_EVENT_RECORD MenuEvent;
		FOCUS_EVENT_RECORD FocusEvent;
	} Event;
} INPUT_RECORD;

_Static_assert(sizeof(wchar_t) == 4, "UTF-32 is expected");
_Static_assert(sizeof(GUID) == 16, "GUID");
_Static_assert(sizeof(KEY_EVENT_RECORD) == 20, "KEY_EVENT_RECORD");
_Static_assert(sizeof(INPUT_RECORD) == 24, "INPUT_RECORD");

#define FILE_ATTRIBUTE_READONLY            0x00000001
#define FILE_ATTRIBUTE_HIDDEN              0x00000002
#define FILE_ATTRIBUTE_SYSTEM              0x00000004
#define FILE_ATTRIBUTE_DIRECTORY           0x00000010
#define FILE_ATTRIBUTE_ARCHIVE             0x00000020
#define FILE_ATTRIBUTE_DEVICE              0x00000040
#define FILE_ATTRIBUTE_NORMAL              0x00000080
#define FILE_ATTRIBUTE_TEMPORARY           0x00000100
#define FILE_ATTRIBUTE_SPARSE_FILE         0x00000200
#define FILE_ATTRIBUTE_REPARSE_POINT       0x00000400
#define FILE_ATTRIBUTE_COMPRESSED          0x00000800
#define FILE_ATTRIBUTE_OFFLINE             0x00001000
#define FILE_ATTRIBUTE_NOT_CONTENT_INDEXED 0x00002000
#define FILE_ATTRIBUTE_ENCRYPTED           0x00004000
#define FILE_ATTRIBUTE_VIRTUAL             0x00010000
#define FILE_ATTRIBUTE_NO_SCRUB_DATA       0x00020000
#define INVALID_FILE_ATTRIBUTES            ((DWORD)-1)

#define CP_ACP   0
#define CP_OEMCP 1
#define CP_UTF8  65001

// Data exposed to scripts in far.Flags, see makeflags.lua
#define FOREGROUND_BLUE      0x0001
#define FOREGROUND_GREEN     0x0002
#define FOREGROUND_RED       0x0004
#define FOREGROUND_INTENSITY 0x0008
#define BACKGROUND_BLUE      0x0010
#define BACKGROUND_GREEN     0x0020
#define BACKGROUND_RED       0x0040
#define BACKGROUND_INTENSITY 0x0080

#define CTRL_C_EVENT        0
#define CTRL_BREAK_EVENT    1
#define CTRL_CLOSE_EVENT    2
#define CTRL_LOGOFF_EVENT   5
#define CTRL_SHUTDOWN_EVENT 6

#define ENABLE_PROCESSED_INPUT    0x0001
#define ENABLE_LINE_INPUT         0x0002
#define ENABLE_ECHO_INPUT         0x0004
#define ENABLE_WINDOW_INPUT       0x0008
#define ENABLE_MOUSE_INPUT        0x0010
#define ENABLE_INSERT_MODE        0x0020
#define ENABLE_QUICK_EDIT_MODE    0x0040
#define ENABLE_EXTENDED_FLAGS     0x0080
#define ENABLE_AUTO_POSITION      0x0100
#define ENABLE_PROCESSED_OUTPUT   0x0001
#define ENABLE_WRAP_AT_EOL_OUTPUT 0x0002

#define KEY_EVENT                0x0001
#define MOUSE_EVENT              0x0002
#define WINDOW_BUFFER_SIZE_EVENT 0x0004
#define MENU_EVENT               0x0008
#define FOCUS_EVENT              0x0010

#define RIGHT_ALT_PRESSED  0x0001
#define LEFT_ALT_PRESSED   0x0002
#define RIGHT_CTRL_PRESSED 0x0004
#define LEFT_CTRL_PRESSED  0x0008
#define SHIFT_PRESSED      0x0010
#define NUMLOCK_ON         0x0020
#define SCROLLLOCK_ON      0x0040
#define CAPSLOCK_ON        0x0080
#define ENHANCED_KEY       0x0100

#define FROM_LEFT_1ST_BUTTON_PRESSED 0x0001
#define RIGHTMOST_BUTTON_PRESSED     0x0002
#define FROM_LEFT_2ND_BUTTON_PRESSED 0x0004
#define FROM_LEFT_3RD_BUTTON_PRESSED 0x0008
#define FROM_LEFT_4TH_BUTTON_PRESSED 0x0010

#define MOUSE_MOVED    0x0001
#define DOUBLE_CLICK   0x0002
#define MOUSE_WHEELED  0x0004
#define MOUSE_HWHEELED 0x0008

#define KEY_WOW64_64KEY 0x0100
#define KEY_WOW64_32KEY 0x0200

// Implemented in posix_api.c. Failures are reported through errno, which is what GetLastError returns.

#define GetLastError() ((DWORD)errno)

// Strings. Only UTF-8 is supported; the ANSI and OEM code pages are UTF-8 as well.
// Bytes that are not valid UTF-8 are represented as U+DC80 - U+DCFF, same as in Far.
#define MB_PRECOMPOSED       0x0001
#define MB_COMPOSITE         0x0002
#define MB_USEGLYPHCHARS     0x0004
#define MB_ERR_INVALID_CHARS 0x0008
#define WC_DISCARDNS         0x0010
#define WC_SEPCHARS          0x0020
#define WC_DEFAULTCHAR       0x0040
#define WC_COMPOSITECHECK    0x0200

int MultiByteToWideChar(UINT CodePage, DWORD Flags, const char* Src, int SrcSize, wchar_t* Dest, int DestSize);
int WideCharToMultiByte(UINT CodePage, DWORD Flags, const wchar_t* Src, int SrcSize, char* Dest, int DestSize, const char* DefaultChar, BOOL* UsedDefaultChar);

#define GetACP()   ((UINT)CP_UTF8)
#define GetOEMCP() ((UINT)CP_UTF8)

#define _wcsdup  wcsdup
#define _wcsicmp wcscasecmp
#define _stricmp strcasecmp
char* _strupr(char* Str);

#define LOCALE_NEUTRAL        0x0000
#define LOCALE_USER_DEFAULT   0x0400
#define LOCALE_SYSTEM_DEFAULT 0x0800
#define NORM_IGNORECASE       0x00000001
#define NORM_IGNORENONSPACE   0x00000002
#define NORM_IGNORESYMBOLS    0x00000004
#define SORT_STRINGSORT       0x00001000
#define NORM_IGNOREKANATYPE   0x00010000
#define NORM_IGNOREWIDTH      0x00020000
// The order is that of LC_COLLATE of the process. Any flags except NORM_IGNORECASE and SORT_STRINGSORT are an error.
int CompareStringW(LCID Locale, DWORD Flags, const wchar_t* Str1, int Size1, const wchar_t* Str2, int Size2);

// C runtime with Unicode names
FILE* _wfopen(const wchar_t* Name, const wchar_t* Mode);
FILE* _wfreopen(const wchar_t* Name, const wchar_t* Mode, FILE* File);
FILE* _wpopen(const wchar_t* Command, const wchar_t* Mode);
int _wsystem(const wchar_t* Command);

// A native (char*) copy of the name, must be freed. NULL if there cannot be such a name.
char* lf_to_native(const wchar_t* Name);
// The wide version of a native string, must be freed.
wchar_t* lf_from_native(const char* Name);

// Environment
extern char** lf_environ(void);
DWORD GetEnvironmentVariableW(const wchar_t* Name, wchar_t* Buffer, DWORD Size);
BOOL SetEnvironmentVariableW(const wchar_t* Name, const wchar_t* Value);

// Files
typedef struct WIN32_FIND_DATAW
{
	DWORD dwFileAttributes;
	FILETIME ftCreationTime;
	FILETIME ftLastAccessTime;
	FILETIME ftLastWriteTime;
	FILETIME ftChangeTime;
	DWORD nFileSizeHigh;
	DWORD nFileSizeLow;
	wchar_t cFileName[MAX_PATH];
} WIN32_FIND_DATAW;

#define MOVEFILE_REPLACE_EXISTING   0x00000001
#define MOVEFILE_COPY_ALLOWED       0x00000002
#define MOVEFILE_DELAY_UNTIL_REBOOT 0x00000004
#define MOVEFILE_WRITE_THROUGH      0x00000008

// The exact name only, no wildcards. Links are not followed.
BOOL lf_get_find_data(const wchar_t* Name, WIN32_FIND_DATAW* Data);
// NULL: leave as is
BOOL lf_set_file_times(const wchar_t* Name, const FILETIME* LastAccessTime, const FILETIME* LastWriteTime);

DWORD GetFileAttributesW(const wchar_t* Name);
BOOL SetFileAttributesW(const wchar_t* Name, DWORD Attributes);
BOOL CreateDirectoryW(const wchar_t* Name, void* SecurityAttributes);
BOOL RemoveDirectoryW(const wchar_t* Name);
BOOL DeleteFileW(const wchar_t* Name);
BOOL CopyFileW(const wchar_t* From, const wchar_t* To, BOOL FailIfExists);
BOOL MoveFileExW(const wchar_t* From, const wchar_t* To, DWORD Flags);
BOOL ReplaceFileW(const wchar_t* Replaced, const wchar_t* Replacement, const wchar_t* Backup, DWORD Flags, void*, void*);
DWORD GetCurrentDirectoryW(DWORD Size, wchar_t* Buffer);
BOOL SetCurrentDirectoryW(const wchar_t* Name);
// The default path is PATH
DWORD SearchPathW(const wchar_t* Path, const wchar_t* Name, const wchar_t* Extension, DWORD Size, wchar_t* Buffer, wchar_t** FilePart);

// Time
void Sleep(DWORD Milliseconds);
void GetSystemTime(SYSTEMTIME* Time);
void GetLocalTime(SYSTEMTIME* Time);
void GetSystemTimeAsFileTime(FILETIME* Time);
BOOL FileTimeToSystemTime(const FILETIME* FileTime, SYSTEMTIME* SystemTime);
BOOL SystemTimeToFileTime(const SYSTEMTIME* SystemTime, FILETIME* FileTime);
BOOL FileTimeToLocalFileTime(const FILETIME* FileTime, FILETIME* LocalFileTime);

// UUID
#define RPC_S_OK 0
int UuidCreate(GUID* Uuid);
int UuidToStringA(const GUID* Uuid, unsigned char** Str);
int UuidFromStringA(const unsigned char* Str, GUID* Uuid);
int RpcStringFreeA(unsigned char** Str);

// Modules
DWORD lf_get_own_file_name(wchar_t* Buffer, DWORD Size);
// Only the already loaded ones, the reference count is not changed
HMODULE GetModuleHandleW(const wchar_t* Name);
FARPROC GetProcAddress(HMODULE Module, const char* Name);

// Synchronisation
typedef pthread_mutex_t CRITICAL_SECTION;
void InitializeCriticalSection(CRITICAL_SECTION* Section);
#define DeleteCriticalSection(Section)   ((void)pthread_mutex_destroy(Section))
#define TryEnterCriticalSection(Section) (pthread_mutex_trylock(Section) == 0)
#define LeaveCriticalSection(Section)    ((void)pthread_mutex_unlock(Section))

// Timers. Deletion always waits for the running callbacks, as it does in Windows with INVALID_HANDLE_VALUE.
typedef void (CALLBACK* WAITORTIMERCALLBACK)(void* Parameter, BOOLEAN TimerOrWaitFired);
#define WT_EXECUTEDEFAULT 0
HANDLE CreateTimerQueue(void);
BOOL DeleteTimerQueueEx(HANDLE Queue, HANDLE Event);
BOOL CreateTimerQueueTimer(HANDLE* Timer, HANDLE Queue, WAITORTIMERCALLBACK Callback, void* Parameter, DWORD DueTime, DWORD Period, ULONG Flags);
BOOL ChangeTimerQueueTimer(HANDLE Queue, HANDLE Timer, ULONG DueTime, ULONG Period);
BOOL DeleteTimerQueueTimer(HANDLE Queue, HANDLE Timer, HANDLE Event);

// Goes to syslog
void OutputDebugStringW(const wchar_t* Str);

#endif // LUAMACRO_POSIX_WINDOWS_H

#endif // __cplusplus
