/*
codepage.cpp
*/
/*
Copyright © 2024 Far Group
All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions
are met:
1. Redistributions of source code must retain the above copyright
   notice, this list of conditions and the following disclaimer.
2. Redistributions in binary form must reproduce the above copyright
   notice, this list of conditions and the following disclaimer in the
   documentation and/or other materials provided with the distribution.
3. The name of the authors may not be used to endorse or promote products
   derived from this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS OR
IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY DIRECT, INDIRECT,
INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT
NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF
THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
*/

// BUGBUG
#include "platform.headers.hpp"

// Self:
#include "codepage.hpp"

// Internal:
#ifdef _WIN32
#include "exception_handler.hpp"
#include "log.hpp"
#endif
#include "plugin.hpp"

// Platform:
#include "platform.hpp"

// Common:
#include "common/algorithm.hpp"
#include "common/from_string.hpp"

// External:
#ifndef _WIN32
#include <iconv.h>
#include <langinfo.h>
#include <locale.h>
#endif

//----------------------------------------------------------------------------

#ifndef _WIN32
// The identifiers and names are the same as in Windows. Whether iconv really supports them is checked separately.
static constexpr struct
{
	unsigned Id;
	unsigned char MaxCharSize;
	char const* IconvName;
	string_view Name;
}
KnownCodepages[]
{
	{    37, 1, "IBM037",            L"IBM EBCDIC - U.S./Canada"sv },
	{   437, 1, "CP437",             L"OEM - United States"sv },
	{   500, 1, "IBM500",            L"IBM EBCDIC - International"sv },
	{   737, 1, "CP737",             L"OEM - Greek 437G"sv },
	{   775, 1, "CP775",             L"OEM - Baltic"sv },
	{   850, 1, "CP850",             L"OEM - Multilingual Latin I"sv },
	{   852, 1, "CP852",             L"OEM - Latin II"sv },
	{   855, 1, "CP855",             L"OEM - Cyrillic"sv },
	{   857, 1, "CP857",             L"OEM - Turkish"sv },
	{   858, 1, "CP858",             L"OEM - Multilingual Latin I + Euro"sv },
	{   860, 1, "CP860",             L"OEM - Portuguese"sv },
	{   861, 1, "CP861",             L"OEM - Icelandic"sv },
	{   862, 1, "CP862",             L"OEM - Hebrew"sv },
	{   863, 1, "CP863",             L"OEM - Canadian French"sv },
	{   864, 1, "CP864",             L"OEM - Arabic"sv },
	{   865, 1, "CP865",             L"OEM - Nordic"sv },
	{   866, 1, "CP866",             L"OEM - Russian"sv },
	{   869, 1, "CP869",             L"OEM - Modern Greek"sv },
	{   870, 1, "IBM870",            L"IBM EBCDIC - Multilingual/ROECE (Latin-2)"sv },
	{   874, 1, "CP874",             L"ANSI/OEM - Thai"sv },
	{   932, 2, "CP932",             L"ANSI/OEM - Japanese Shift-JIS"sv },
	{   936, 2, "GBK",               L"ANSI/OEM - Simplified Chinese GBK"sv },
	{   949, 2, "CP949",             L"ANSI/OEM - Korean"sv },
	{   950, 2, "BIG5",              L"ANSI/OEM - Traditional Chinese Big5"sv },
	{  1026, 1, "IBM1026",           L"IBM EBCDIC - Turkish (Latin-5)"sv },
	{  1047, 1, "IBM1047",           L"IBM EBCDIC - Latin-1/Open System"sv },
	{  1140, 1, "IBM1140",           L"IBM EBCDIC - U.S./Canada (37 + Euro)"sv },
	{  1141, 1, "IBM1141",           L"IBM EBCDIC - Germany (20273 + Euro)"sv },
	{  1142, 1, "IBM1142",           L"IBM EBCDIC - Denmark/Norway (20277 + Euro)"sv },
	{  1143, 1, "IBM1143",           L"IBM EBCDIC - Finland/Sweden (20278 + Euro)"sv },
	{  1144, 1, "IBM1144",           L"IBM EBCDIC - Italy (20280 + Euro)"sv },
	{  1145, 1, "IBM1145",           L"IBM EBCDIC - Latin America/Spain (20284 + Euro)"sv },
	{  1146, 1, "IBM1146",           L"IBM EBCDIC - United Kingdom (20285 + Euro)"sv },
	{  1147, 1, "IBM1147",           L"IBM EBCDIC - France (20297 + Euro)"sv },
	{  1148, 1, "IBM1148",           L"IBM EBCDIC - International (500 + Euro)"sv },
	{  1149, 1, "IBM1149",           L"IBM EBCDIC - Icelandic (20871 + Euro)"sv },
	{  1250, 1, "CP1250",            L"ANSI - Central Europe"sv },
	{  1251, 1, "CP1251",            L"ANSI - Cyrillic"sv },
	{  1252, 1, "CP1252",            L"ANSI - Latin I"sv },
	{  1253, 1, "CP1253",            L"ANSI - Greek"sv },
	{  1254, 1, "CP1254",            L"ANSI - Turkish"sv },
	{  1255, 1, "CP1255",            L"ANSI - Hebrew"sv },
	{  1256, 1, "CP1256",            L"ANSI - Arabic"sv },
	{  1257, 1, "CP1257",            L"ANSI - Baltic"sv },
	{  1258, 1, "CP1258",            L"ANSI/OEM - Viet Nam"sv },
	{  1361, 2, "JOHAB",             L"Korean - Johab"sv },
	{ 10000, 1, "MACINTOSH",         L"MAC - Roman"sv },
	{ 10007, 1, "MAC-CYRILLIC",      L"MAC - Cyrillic"sv },
	{ 10029, 1, "MAC-CENTRALEUROPE", L"MAC - Latin II"sv },
	{ 20127, 1, "US-ASCII",          L"US-ASCII"sv },
	{ 20866, 1, "KOI8-R",            L"Russian - KOI8"sv },
	{ 20936, 2, "GB2312",            L"Simplified Chinese GB2312"sv },
	{ 21866, 1, "KOI8-U",            L"Ukrainian - KOI8-U"sv },
	{ 28591, 1, "ISO-8859-1",        L"ISO 8859-1 Latin I"sv },
	{ 28592, 1, "ISO-8859-2",        L"ISO 8859-2 Central Europe"sv },
	{ 28593, 1, "ISO-8859-3",        L"ISO 8859-3 Latin 3"sv },
	{ 28594, 1, "ISO-8859-4",        L"ISO 8859-4 Baltic"sv },
	{ 28595, 1, "ISO-8859-5",        L"ISO 8859-5 Cyrillic"sv },
	{ 28596, 1, "ISO-8859-6",        L"ISO 8859-6 Arabic"sv },
	{ 28597, 1, "ISO-8859-7",        L"ISO 8859-7 Greek"sv },
	{ 28598, 1, "ISO-8859-8",        L"ISO 8859-8 Hebrew: Visual Ordering"sv },
	{ 28599, 1, "ISO-8859-9",        L"ISO 8859-9 Latin 5"sv },
	{ 28603, 1, "ISO-8859-13",       L"ISO 8859-13 Latin 7"sv },
	{ 28605, 1, "ISO-8859-15",       L"ISO 8859-15 Latin 9"sv },
	{ 50220, 5, "ISO-2022-JP",       L"ISO-2022 Japanese"sv },
	{ 50225, 5, "ISO-2022-KR",       L"ISO-2022 Korean"sv },
	{ 51932, 3, "EUC-JP",            L"EUC-Japanese"sv },
	{ 51949, 2, "EUC-KR",            L"EUC-Korean"sv },
	{ 54936, 4, "GB18030",           L"GB18030 Simplified Chinese"sv },
	{ 65000, 5, "UTF-7",             L"UTF-7"sv },
	// One wchar_t is a whole codepoint here, so, unlike in Windows, it is 1 to 4
	{ 65001, 4, "UTF-8",             L"UTF-8"sv },
};

static auto find_known_codepage(uintptr_t const Codepage)
{
	const auto Iterator = std::ranges::find(KnownCodepages, Codepage, [](auto const& i){ return uintptr_t{ i.Id }; });
	return Iterator == std::ranges::cend(KnownCodepages)? nullptr : &*Iterator;
}

char const* encoding::codepage::iconv_name(uintptr_t const Codepage)
{
	const auto Known = find_known_codepage(Codepage);
	return Known? Known->IconvName : nullptr;
}

// It depends on the installed gconv modules
static bool is_codepage_installed(char const* const IconvName)
{
	for (const auto& [To, From]: { std::pair{ "UTF-32LE", IconvName }, std::pair{ IconvName, "UTF-32LE" } })
	{
		const auto Descriptor = iconv_open(To, From);
		if (Descriptor == reinterpret_cast<iconv_t>(-1))
			return false;

		iconv_close(Descriptor);
	}

	return true;
}

static uintptr_t codepage_from_codeset(std::string_view const Codeset)
{
	// Different systems and users spell the same name differently: UTF-8, utf8, ISO8859-2 etc.
	const auto normalise_name = [](std::string_view const Str)
	{
		std::string Result;
		for (const auto c: Str)
		{
			if (in_closed_range('a', c, 'z'))
				Result.push_back(static_cast<char>(c - 'a' + 'A'));
			else if (in_closed_range('A', c, 'Z') || in_closed_range('0', c, '9'))
				Result.push_back(c);
		}
		return Result;
	};

	const auto Name = normalise_name(Codeset);

	for (const auto& i: KnownCodepages)
	{
		// ASCII is the locale "C", i.e. nothing is known, and everything else here is UTF-8 by default
		if (i.Id != 20127 && normalise_name(i.IconvName) == Name && is_codepage_installed(i.IconvName))
			return i.Id;
	}

	return CP_UTF8;
}

static uintptr_t locale_codepage()
{
	const auto Locale = newlocale(LC_CTYPE_MASK, "", {});
	if (!Locale)
		return CP_UTF8;

	const auto Result = codepage_from_codeset(nl_langinfo_l(CODESET, Locale));
	freelocale(Locale);
	return Result;
}

struct legacy_codepages
{
	unsigned Ansi, Oem;
};

// The codepages that Windows uses for the same language.
// The system is almost always UTF-8, but files from other systems are not.
static legacy_codepages get_legacy_codepages(std::string_view const Locale)
{
	static constexpr struct
	{
		std::string_view Prefix;
		legacy_codepages Codepages;
	}
	Languages[]
	{
		{ "ar"sv,    { 1256,  864 } },
		{ "az"sv,    { 1254,  857 } },
		{ "be"sv,    { 1251,  866 } },
		{ "bg"sv,    { 1251,  866 } },
		{ "bs"sv,    { 1250,  852 } },
		{ "cs"sv,    { 1250,  852 } },
		{ "el"sv,    { 1253,  737 } },
		{ "en_US"sv, { 1252,  437 } },
		{ "et"sv,    { 1257,  775 } },
		{ "fa"sv,    { 1256,  864 } },
		{ "he"sv,    { 1255,  862 } },
		{ "hr"sv,    { 1250,  852 } },
		{ "hu"sv,    { 1250,  852 } },
		{ "ja"sv,    {  932,  932 } },
		{ "kk"sv,    { 1251,  866 } },
		{ "ko"sv,    {  949,  949 } },
		{ "lt"sv,    { 1257,  775 } },
		{ "lv"sv,    { 1257,  775 } },
		{ "mk"sv,    { 1251,  866 } },
		{ "pl"sv,    { 1250,  852 } },
		{ "ro"sv,    { 1250,  852 } },
		{ "ru"sv,    { 1251,  866 } },
		{ "sk"sv,    { 1250,  852 } },
		{ "sl"sv,    { 1250,  852 } },
		{ "sq"sv,    { 1250,  852 } },
		{ "sr"sv,    { 1251,  855 } },
		{ "th"sv,    {  874,  874 } },
		{ "tr"sv,    { 1254,  857 } },
		{ "uk"sv,    { 1251,  866 } },
		{ "vi"sv,    { 1258, 1258 } },
		{ "zh_HK"sv, {  950,  950 } },
		{ "zh_TW"sv, {  950,  950 } },
		{ "zh"sv,    {  936,  936 } },
	};

	const auto is_boundary = [&](size_t const Pos)
	{
		return Pos == Locale.size() || "_.@"sv.contains(Locale[Pos]);
	};

	for (const auto& i: Languages)
	{
		if (Locale.starts_with(i.Prefix) && is_boundary(i.Prefix.size()))
			return i.Codepages;
	}

	// No language at all
	if (Locale.empty() || Locale.starts_with("C."sv) || Locale == "C"sv || Locale == "POSIX"sv)
		return { 1252, 437 };

	return { 1252, 850 };
}

static legacy_codepages get_legacy_codepages()
{
	for (const auto Name: { "LC_ALL", "LC_CTYPE", "LANG" })
	{
		if (const auto Value = std::getenv(Name); Value && *Value)
			return get_legacy_codepages(std::string_view{ Value });
	}

	return get_legacy_codepages({});
}
#endif

uintptr_t encoding::codepage::detail::utf8::id()
{
	return CP_UTF8;
}

uintptr_t encoding::codepage::detail::ansi::id()
{
#ifdef _WIN32
	static const auto Result = GetACP();
#else
	static const auto Result = locale_codepage();
#endif
	return Result;
}

uintptr_t encoding::codepage::detail::oem::id()
{
#ifdef _WIN32
	static const auto Result = GetOEMCP();
#else
	// The console is the same terminal as everything else
	static const auto Result = ansi::id();
#endif
	return Result;
}

uintptr_t encoding::codepage::is_system_utf8()
{
	static const auto Result = ansi() == utf8() && oem() == utf8();
	return Result;
}

uintptr_t encoding::codepage::real_ansi()
{
	static const auto Result = []
	{
#ifdef _WIN32
		if (is_system_utf8())
			if (int Value; os::get_locale_value(LOCALE_USER_DEFAULT, LOCALE_IUSEUTF8LEGACYACP, Value))
				return static_cast<uintptr_t>(Value);
#else
		if (is_system_utf8())
			if (const auto Value = get_legacy_codepages().Ansi; is_codepage_installed(iconv_name(Value)))
				return uintptr_t{ Value };
#endif
		return ansi();
	}();
	return Result;
}

uintptr_t encoding::codepage::real_oem()
{
	static const auto Result = []
	{
#ifdef _WIN32
		if (is_system_utf8())
			if (int Value; os::get_locale_value(LOCALE_USER_DEFAULT, LOCALE_IUSEUTF8LEGACYOEMCP, Value))
				return static_cast<uintptr_t>(Value);
#else
		if (is_system_utf8())
			if (const auto Value = get_legacy_codepages().Oem; is_codepage_installed(iconv_name(Value)))
				return uintptr_t{ Value };
#endif
		return oem();
	}();
	return Result;
}

uintptr_t encoding::codepage::normalise(uintptr_t const Codepage)
{
	switch (Codepage)
	{
	case CP_OEMCP: return oem();
	case CP_ACP:   return ansi();
	default:       return Codepage;
	}
}

#ifdef _WIN32
static string_view extract_codepage_name(string_view const Str)
{
	// Windows: "XXXX (Name)", Wine: "Name"

	const auto OpenBracketPos = Str.find(L'(');
	if (OpenBracketPos == Str.npos)
		return Str;

	const auto Name = Str.substr(OpenBracketPos + 1);

	const auto CloseBracketPos = Name.rfind(L')');
	if (CloseBracketPos == Str.npos)
		return Str;

	return Name.substr(0, CloseBracketPos);
}

static std::optional<cp_info> get_codepage_info(unsigned const Codepage, wchar_t const* const CodepageStr)
{
	if (CPINFOEX Info; GetCPInfoEx(Codepage, 0, &Info))
	{
		// GetCPInfoEx returns 4, which is technically correct, but can only happen for non-BMP,
		// which we encode as 2 wchar_t, so it's never 1 to 4.
		if (Codepage == CP_UTF8)
			Info.MaxCharSize = 3;

		return
		{{
			string(extract_codepage_name(Info.CodePageName)),
			static_cast<unsigned char>(Info.MaxCharSize)
		}};
	}

	if (const auto LastError = os::last_error(); LastError.Win32Error)
		LOGDEBUG(L"GetCPInfoEx({}): {}"sv, Codepage, LastError);

	if (const auto MaxCharSize = GetCodePageMaxCharSize(Codepage))
	{
		return
		{{
			CodepageStr,
			static_cast<unsigned char>(MaxCharSize)
		}};
	}

	return {};
}

class installed_codepages
{
public:
	explicit installed_codepages(cp_map& InstalledCp):
		m_InstalledCp(&InstalledCp)
	{
		Context = this;

		if (!EnumSystemCodePages(callback, CP_INSTALLED))
			LOGWARNING(L"EnumSystemCodePages(): {}"sv, os::last_error());

		Context = {};

		rethrow_if(m_ExceptionPtr);
	}

private:
	static inline thread_local installed_codepages* Context;

	static BOOL WINAPI callback(wchar_t* const cpNum)
	{
		return Context->enum_cp_callback(cpNum);
	}

	BOOL enum_cp_callback(wchar_t const* CpStr)
	{
		return cpp_try(
		[&]
		{
			const auto Codepage = from_string<unsigned>(CpStr);

			if (const auto Info = get_codepage_info(Codepage, CpStr); Info && Info->MaxCharSize)
				m_InstalledCp->try_emplace(Codepage, *Info);

			return TRUE;
		},
		save_exception_and_return<FALSE>(m_ExceptionPtr)
		);
	}

	cp_map* m_InstalledCp;
	std::exception_ptr m_ExceptionPtr;
};

static auto get_installed_codepages()
{
	cp_map InstalledCodepages;
	SCOPED_ACTION(installed_codepages)(InstalledCodepages);
	return InstalledCodepages;
}
#else
static auto get_installed_codepages()
{
	cp_map InstalledCodepages;

	for (const auto& i: KnownCodepages)
	{
		if (is_codepage_installed(i.IconvName))
			InstalledCodepages.try_emplace(i.Id, string(i.Name), i.MaxCharSize);
	}

	return InstalledCodepages;
}
#endif

const cp_map& InstalledCodepages()
{
	static const auto s_InstalledCodepages = get_installed_codepages();
	return s_InstalledCodepages;
}

size_t GetCodePageMaxCharSize(uintptr_t cp)
{
#ifndef _WIN32
	const auto Known = find_known_codepage(encoding::codepage::normalise(cp));
	return Known? Known->MaxCharSize : 0;
#else
	// GetCPInfo returns 4, which is technically correct, but can only happen for non-BMP,
	// which we encode as 2 wchar_t, so it's never 1 to 4.
	if (cp == CP_UTF8)
		return 3;

	if (CPINFO Info; GetCPInfo(cp, &Info))
		return Info.MaxCharSize;

	if (const auto LastError = os::last_error(); LastError.Win32Error)
		LOGWARNING(L"GetCPInfo({}): {}"sv, cp, LastError);

	return 0;
#endif
}

cp_info const* GetCodePageInfo(uintptr_t cp)
{
	// Standard unicode CPs (1200, 1201, 65001) are NOT in the list.
	const auto& InstalledCp = InstalledCodepages();

	if (const auto found = InstalledCp.find(static_cast<unsigned>(cp)); found != InstalledCp.cend())
		return &found->second;

	return {};
}

bool IsCodePageSupported(uintptr_t CodePage, size_t MaxCharSize)
{
	if (CodePage == CP_DEFAULT || IsStandardCodePage(CodePage))
		return true;

	const auto Info = GetCodePageInfo(CodePage);
	return Info && Info->MaxCharSize <= MaxCharSize;
}

bool IsVirtualCodePage(uintptr_t cp)
{
	return cp == CP_DEFAULT || cp == CP_REDETECT || cp == CP_ALL;
}

bool IsUtf16CodePage(uintptr_t cp)
{
	return cp == CP_UTF16LE || cp == CP_UTF16BE;
}

bool IsStandardCodePage(uintptr_t cp)
{
	return IsUtfCodePage(cp) || cp == encoding::codepage::real_ansi() || cp == encoding::codepage::real_oem();
}

bool IsUtfCodePage(uintptr_t cp)
{
	return cp == CP_UTF8 || IsUtf16CodePage(cp) || cp == CP_UTF7;
}

string ShortReadableCodepageName(uintptr_t cp)
{
	switch (cp)
	{
	case CP_UTF7:    return L"UTF-7"s;
	case CP_UTF8:    return L"UTF-8"s;
	case CP_UTF16LE: return L"U16LE"s;
	case CP_UTF16BE: return L"U16BE"s;
	default: return
		cp == encoding::codepage::real_ansi()? L"ANSI"s :
		cp == encoding::codepage::real_oem()?  L"OEM"s :
		str(cp);
	}
}


#ifdef ENABLE_TESTS

#include "testing.hpp"

#ifndef _WIN32
TEST_CASE("codepage.posix")
{
	static const struct
	{
		std::string_view Codeset;
		uintptr_t Codepage;
	}
	Codesets[]
	{
		{ "UTF-8"sv,          CP_UTF8 },
		{ "utf8"sv,           CP_UTF8 },
		{ "ISO-8859-2"sv,     28592 },
		{ "ISO8859-2"sv,      28592 },
		{ "CP1251"sv,         1251 },
		{ "ANSI_X3.4-1968"sv, CP_UTF8 },
		{ "US-ASCII"sv,       CP_UTF8 },
		{ "banana"sv,         CP_UTF8 },
		{ {},                 CP_UTF8 },
	};

	for (const auto& i: Codesets)
	{
		REQUIRE(codepage_from_codeset(i.Codeset) == i.Codepage);
	}

	static const struct
	{
		std::string_view Locale;
		unsigned Ansi, Oem;
	}
	Locales[]
	{
		{ {},                 1252, 437 },
		{ "C"sv,              1252, 437 },
		{ "C.UTF-8"sv,        1252, 437 },
		{ "POSIX"sv,          1252, 437 },
		{ "en_US.UTF-8"sv,    1252, 437 },
		{ "en_GB.UTF-8"sv,    1252, 850 },
		{ "pl_PL.UTF-8"sv,    1250, 852 },
		{ "pl"sv,             1250, 852 },
		{ "plt_MG"sv,         1252, 850 },
		{ "ru_RU.KOI8-R"sv,   1251, 866 },
		{ "sr_RS@latin"sv,    1251, 855 },
		{ "zh_CN.UTF-8"sv,    936,  936 },
		{ "zh_TW.UTF-8"sv,    950,  950 },
	};

	for (const auto& i: Locales)
	{
		const auto Codepages = get_legacy_codepages(i.Locale);
		REQUIRE(Codepages.Ansi == i.Ansi);
		REQUIRE(Codepages.Oem == i.Oem);
		REQUIRE(find_known_codepage(i.Ansi));
		REQUIRE(find_known_codepage(i.Oem));
	}

	REQUIRE(GetCodePageMaxCharSize(CP_UTF8) == 4);
	REQUIRE(GetCodePageMaxCharSize(932) == 2);
	REQUIRE(GetCodePageMaxCharSize(1250) == 1);
	REQUIRE(GetCodePageMaxCharSize(42) == 0);

	REQUIRE(!GetCodePageInfo(42));
	REQUIRE(!IsCodePageSupported(42));
	REQUIRE(IsCodePageSupported(CP_UTF8, 2));
	REQUIRE(IsCodePageSupported(CP_UTF16LE, 2));

	for (const auto& [Id, Info]: InstalledCodepages())
	{
		REQUIRE(!Info.Name.empty());
		REQUIRE(Info.MaxCharSize == GetCodePageMaxCharSize(Id));
		REQUIRE(IsCodePageSupported(Id));
	}
}
#endif

#ifdef _WIN32
TEST_CASE("encoding.extract_codepage_name")
{
	static const struct
	{
		string_view Str, Name;
	}
	Tests[]
	{
		{ {},                        {} },
		{ L"banana"sv,               L"banana"sv },
		{ L"69 (ANSI - Klingon)"sv,  L"ANSI - Klingon"sv },
		{ L"(((deeper)))"sv,         L"((deeper))"sv },
		{ L"(no"sv,                  L"(no"sv },
		{ L")(oh no"sv,              L")(oh no"sv },
		{ L")(oh yes)("sv,           L"oh yes"sv },
	};

	for (const auto& i: Tests)
	{
		REQUIRE(extract_codepage_name(i.Str) == i.Name);
	}
}
#endif
#endif
