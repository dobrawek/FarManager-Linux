#pragma once

/*
The part of COM and <windows.h> that the 7-Zip interfaces and ArcLite need on non-Windows platforms.

It replaces two files of the 7-Zip SDK, 7zTypes.h and MyWindows.h: their non-Windows branches redefine the types
provided by common/posix/windows.h and need MyGuidDef.h, which is not in the repository.
The layout of the interfaces is private to the plugin, both sides of them are in this library.

As in common/posix/windows.h, there are no stubs here: everything declared is completely implemented.
*/

#ifdef _WIN32
#error This file is not for Windows
#endif

#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>

#include <windows.h>

// Used instead of these headers
#define ZIP7_7Z_TYPES_H
#define ZIP7_INC_MY_WINDOWS_H

//----------------------------------------------------------------------------- 7zTypes.h

#define EXTERN_C extern "C"
#define EXTERN_C_BEGIN extern "C" {
#define EXTERN_C_END }

using Byte = unsigned char;
using Int16 = int16_t;
using UInt16 = uint16_t;
using Int32 = int32_t;
using UInt32 = uint32_t;
using Int64 = int64_t;
using UInt64 = uint64_t;

#define Z7_ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

//----------------------------------------------------------------------------- Basic types

using UINT = unsigned;
using INT = int;
using CHAR = char;
using LPVOID = void*;
using LPBYTE = BYTE*;
using LPCSTR = const char*;
using LPCWSTR = const wchar_t*;
using SIZE_T = size_t;
using HINSTANCE = HMODULE;

using CLSID = GUID;
using IID = GUID;
using REFIID = const GUID&;
using REFCLSID = const GUID&;

union LARGE_INTEGER
{
	__extension__ struct
	{
		DWORD LowPart;
		LONG HighPart;
	};
	int64_t QuadPart;
};

#define LOWORD(Value) static_cast<WORD>((Value) & 0xFFFF)
#define HIWORD(Value) static_cast<WORD>(((Value) >> 16) & 0xFFFF)

//----------------------------------------------------------------------------- Errors

// The system errors are errno values. HRESULT keeps them in a separate facility, as 7-Zip does.
#define FACILITY_ITF   4
#define FACILITY_WIN32 7
#define FACILITY_ERRNO 0x800

#define SEVERITY_ERROR 1

#define MAKE_HRESULT(Severity, Facility, Code) \
	static_cast<HRESULT>(static_cast<uint32_t>(Severity) << 31 | static_cast<uint32_t>(Facility) << 16 | static_cast<uint32_t>(Code))

#define HRESULT_FACILITY(Result) ((static_cast<uint32_t>(Result) >> 16) & 0x1FFF)
#define HRESULT_CODE(Result) (static_cast<uint32_t>(Result) & 0xFFFF)

#define SUCCEEDED(Result) (static_cast<HRESULT>(Result) >= 0)
#define FAILED(Result) (static_cast<HRESULT>(Result) < 0)

#define NO_ERROR      0
#define S_OK          (HRESULT{0})
#define S_FALSE       (HRESULT{1})
#define E_NOTIMPL     (static_cast<HRESULT>(0x80004001u))
#define E_NOINTERFACE (static_cast<HRESULT>(0x80004002u))
#define E_ABORT       (static_cast<HRESULT>(0x80004004u))
#define E_FAIL        (static_cast<HRESULT>(0x80004005u))
#define E_PENDING     (static_cast<HRESULT>(0x8000000Au))
#define E_OUTOFMEMORY (static_cast<HRESULT>(0x8007000Eu))
#define E_INVALIDARG  (static_cast<HRESULT>(0x80070057u))

inline HRESULT HRESULT_FROM_WIN32(DWORD const Error)
{
	return Error? MAKE_HRESULT(SEVERITY_ERROR, FACILITY_ERRNO, Error & 0xFFFF) : S_OK;
}

#define ERROR_FILE_NOT_FOUND    ENOENT
#define ERROR_PATH_NOT_FOUND    ENOENT
#define ERROR_ACCESS_DENIED     EACCES
#define ERROR_ALREADY_EXISTS    EEXIST
#define ERROR_INVALID_DATA      EILSEQ

#define MY_E_ERROR_NEGATIVE_SEEK HRESULT_FROM_WIN32(EINVAL)

inline DWORD GetLastError()
{
	return static_cast<DWORD>(errno);
}

inline void SetLastError(DWORD const Error)
{
	errno = static_cast<int>(Error);
}

//----------------------------------------------------------------------------- COM

#define STDMETHODCALLTYPE
#define STDMETHOD_(Type, Name) virtual Type Name
#define STDMETHOD(Name) STDMETHOD_(HRESULT, Name)
#define STDMETHODIMP_(Type) Type
#define STDMETHODIMP STDMETHODIMP_(HRESULT)

#define PURE = 0
#define DECLARE_INTERFACE(Name) struct Name
#define DECLARE_INTERFACE_(Name, Base) struct Name: public Base

// {00000000-0000-0000-C000-000000000046}
constexpr inline GUID IID_IUnknown{ 0, 0, 0, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 } };

struct IUnknown
{
	STDMETHOD(QueryInterface)(REFIID riid, void** object) = 0;
	STDMETHOD_(ULONG, AddRef)() = 0;
	STDMETHOD_(ULONG, Release)() = 0;

protected:
	// Never deleted through the interface
	~IUnknown() = default;
};

using PROPID = ULONG;
using VARTYPE = unsigned short;
using VARIANT_BOOL = short;
using SCODE = LONG;
using OLECHAR = wchar_t;
using BSTR = OLECHAR*;

#define VARIANT_TRUE  (static_cast<VARIANT_BOOL>(-1))
#define VARIANT_FALSE (static_cast<VARIANT_BOOL>(0))

enum VARENUM
{
	VT_EMPTY    = 0,
	VT_NULL     = 1,
	VT_I2       = 2,
	VT_I4       = 3,
	VT_R4       = 4,
	VT_R8       = 5,
	VT_BSTR     = 8,
	VT_ERROR    = 10,
	VT_BOOL     = 11,
	VT_VARIANT  = 12,
	VT_I1       = 16,
	VT_UI1      = 17,
	VT_UI2      = 18,
	VT_UI4      = 19,
	VT_I8       = 20,
	VT_UI8      = 21,
	VT_INT      = 22,
	VT_UINT     = 23,
	VT_VOID     = 24,
	VT_HRESULT  = 25,
	VT_LPWSTR   = 31,
	VT_FILETIME = 64,
};

struct PROPVARIANT
{
	VARTYPE vt;
	WORD wReserved1;
	WORD wReserved2;
	WORD wReserved3;
	__extension__ union
	{
		signed char cVal;
		unsigned char bVal;
		short iVal;
		unsigned short uiVal;
		LONG lVal;
		ULONG ulVal;
		INT intVal;
		UINT uintVal;
		LARGE_INTEGER hVal;
		ULARGE_INTEGER uhVal;
		VARIANT_BOOL boolVal;
		SCODE scode;
		FILETIME filetime;
		BSTR bstrVal;
		wchar_t* pwszVal;
	};
};

//----------------------------------------------------------------------------- BSTR

// As in Windows, the size in bytes is stored before the string and binary data of any size is allowed.
// The header is as large as the strictest alignment, so the data is suitable for anything.
namespace posix_com
{
	inline constexpr size_t bstr_header_size = alignof(std::max_align_t);

	inline char* bstr_base(BSTR const Str)
	{
		return reinterpret_cast<char*>(Str) - bstr_header_size;
	}
}

inline UINT SysStringByteLen(BSTR const Str)
{
	if (!Str)
		return 0;

	UINT Size;
	std::memcpy(&Size, posix_com::bstr_base(Str), sizeof(Size));
	return Size;
}

inline UINT SysStringLen(BSTR const Str)
{
	return SysStringByteLen(Str) / sizeof(OLECHAR);
}

inline BSTR SysAllocStringByteLen(LPCSTR const Data, UINT const Size)
{
	const auto Base = static_cast<char*>(std::calloc(1, posix_com::bstr_header_size + size_t{ Size } + sizeof(OLECHAR) * 2));
	if (!Base)
		return nullptr;

	std::memcpy(Base, &Size, sizeof(Size));

	const auto Result = Base + posix_com::bstr_header_size;
	if (Data && Size)
		std::memcpy(Result, Data, Size);

	return reinterpret_cast<BSTR>(Result);
}

inline BSTR SysAllocStringLen(const OLECHAR* const Str, UINT const Length)
{
	if (Length > (UINT{ 0 } - 1) / sizeof(OLECHAR))
		return nullptr;

	return SysAllocStringByteLen(reinterpret_cast<LPCSTR>(Str), static_cast<UINT>(Length * sizeof(OLECHAR)));
}

inline BSTR SysAllocString(const OLECHAR* const Str)
{
	return Str? SysAllocStringLen(Str, static_cast<UINT>(std::wcslen(Str))) : nullptr;
}

inline void SysFreeString(BSTR const Str)
{
	if (Str)
		std::free(posix_com::bstr_base(Str));
}

inline BOOL SysReAllocStringLen(BSTR* const Str, const OLECHAR* const Source, UINT const Length)
{
	// Source can be a part of the old string
	const auto NewStr = SysAllocStringLen(Source, Length);
	if (!NewStr)
		return FALSE;

	SysFreeString(*Str);
	*Str = NewStr;
	return TRUE;
}

//----------------------------------------------------------------------------- PROPVARIANT

inline void PropVariantInit(PROPVARIANT* const Value)
{
	std::memset(static_cast<void*>(Value), 0, sizeof(*Value));
}

inline HRESULT PropVariantClear(PROPVARIANT* const Value)
{
	if (Value->vt == VT_BSTR)
		SysFreeString(Value->bstrVal);
	else if (Value->vt == VT_LPWSTR)
		std::free(Value->pwszVal);

	PropVariantInit(Value);
	return S_OK;
}

// As in Windows, the previous value of Dest is ignored
inline HRESULT PropVariantCopy(PROPVARIANT* const Dest, const PROPVARIANT* const Source)
{
	std::memcpy(static_cast<void*>(Dest), static_cast<const void*>(Source), sizeof(*Dest));

	if (Source->vt == VT_BSTR && Source->bstrVal)
	{
		Dest->bstrVal = SysAllocStringByteLen(reinterpret_cast<LPCSTR>(Source->bstrVal), SysStringByteLen(Source->bstrVal));
		if (!Dest->bstrVal)
		{
			PropVariantInit(Dest);
			return E_OUTOFMEMORY;
		}
	}
	else if (Source->vt == VT_LPWSTR && Source->pwszVal)
	{
		const auto Size = (std::wcslen(Source->pwszVal) + 1) * sizeof(wchar_t);
		Dest->pwszVal = static_cast<wchar_t*>(std::malloc(Size));
		if (!Dest->pwszVal)
		{
			PropVariantInit(Dest);
			return E_OUTOFMEMORY;
		}
		std::memcpy(Dest->pwszVal, Source->pwszVal, Size);
	}

	return S_OK;
}

//----------------------------------------------------------------------------- Streams

enum
{
	STREAM_SEEK_SET = 0,
	STREAM_SEEK_CUR = 1,
	STREAM_SEEK_END = 2,
};

//----------------------------------------------------------------------------- Files

struct WIN32_FILE_ATTRIBUTE_DATA
{
	DWORD dwFileAttributes;
	FILETIME ftCreationTime;
	FILETIME ftLastAccessTime;
	FILETIME ftLastWriteTime;
	DWORD nFileSizeHigh;
	DWORD nFileSizeLow;
};

inline uint64_t filetime_to_uint(FILETIME const& Time)
{
	return static_cast<uint64_t>(Time.dwHighDateTime) << 32 | Time.dwLowDateTime;
}

inline LONG CompareFileTime(const FILETIME* const Time1, const FILETIME* const Time2)
{
	const auto Value1 = filetime_to_uint(*Time1), Value2 = filetime_to_uint(*Time2);
	return Value1 < Value2? -1 : Value1 > Value2? 1 : 0;
}
