#ifndef NATIVE_NAME_HPP_5F1E3B52_0D0B_4E0B_8A55_6C1B0B6E7A19
#define NATIVE_NAME_HPP_5F1E3B52_0D0B_4E0B_8A55_6C1B0B6E7A19
#pragma once

/*
Conversion between the names that Far passes to plugins and the names that the system understands.

The rules must be the same as in os::fs::to_native and os::fs::from_native in far/platform.fs.cpp:
a name is a sequence of bytes, and those that are not valid UTF-8 are represented as U+DC80 - U+DCFF.
Do not use wcstombs & co for names: they depend on the locale and cannot do this.
*/

#ifdef _WIN32
#error This file is not for Windows
#endif

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace posix
{
	// Code must be a valid code point
	inline void append_utf8(std::string& Str, uint32_t const Code)
	{
		const auto push = [&](uint32_t const Byte)
		{
			Str.push_back(static_cast<char>(Byte));
		};

		if (Code < 0x80)
		{
			push(Code);
		}
		else if (Code < 0x800)
		{
			push(0xC0 | Code >> 6);
			push(0x80 | (Code & 0x3F));
		}
		else if (Code < 0x10000)
		{
			push(0xE0 | Code >> 12);
			push(0x80 | (Code >> 6 & 0x3F));
			push(0x80 | (Code & 0x3F));
		}
		else
		{
			push(0xF0 | Code >> 18);
			push(0x80 | (Code >> 12 & 0x3F));
			push(0x80 | (Code >> 6 & 0x3F));
			push(0x80 | (Code & 0x3F));
		}
	}

	inline bool is_code_point(uint32_t const Code)
	{
		return Code < 0xD800 || (Code > 0xDFFF && Code <= 0x10FFFF);
	}

	// An empty result means that there cannot be such a name. The system functions fail with ENOENT for it.
	inline std::string to_native(std::wstring_view const Name)
	{
		std::string Result;
		Result.reserve(Name.size());

		for (const auto Char: Name)
		{
			const auto Code = static_cast<uint32_t>(Char);

			if (Code >= 0xDC80 && Code <= 0xDCFF)
				Result.push_back(static_cast<char>(Code & 0xFF));
			else if (Code && is_code_point(Code))
				append_utf8(Result, Code);
			else
				return {};
		}

		return Result;
	}

	inline std::wstring from_native(std::string_view const Name)
	{
		std::wstring Result;
		Result.reserve(Name.size());

		for (size_t i = 0; i != Name.size();)
		{
			const auto byte = [&](size_t const Index){ return static_cast<uint32_t>(static_cast<unsigned char>(Name[Index])); };

			const auto First = byte(i);
			const size_t Size =
				First < 0x80? 1 :
				First >= 0xC2 && First <= 0xDF? 2 :
				First >= 0xE0 && First <= 0xEF? 3 :
				First >= 0xF0 && First <= 0xF4? 4 :
				0;

			auto Valid = Size && Size <= Name.size() - i;
			auto Code = Size > 1? First & (0x7Fu >> Size) : First;

			for (size_t n = 1; Valid && n < Size; ++n)
			{
				const auto Next = byte(i + n);
				Valid = (Next & 0xC0) == 0x80;
				Code = Code << 6 | (Next & 0x3F);
			}

			// Overlong sequences, surrogates and everything above U+10FFFF
			if (Valid && ((Size == 3 && Code < 0x800) || (Size == 4 && Code < 0x10000) || !is_code_point(Code)))
				Valid = false;

			Result.push_back(static_cast<wchar_t>(Valid? Code : 0xDC00 | First));
			i += Valid? Size : 1;
		}

		return Result;
	}
}

#endif // NATIVE_NAME_HPP_5F1E3B52_0D0B_4E0B_8A55_6C1B0B6E7A19
