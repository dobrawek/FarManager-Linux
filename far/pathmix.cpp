/*
pathmix.cpp

Misc functions for processing of path names
*/
/*
Copyright © 1996 Eugene Roshal
Copyright © 2000 Far Group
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
#include "pathmix.hpp"

// Internal:
#include "strmix.hpp"
#include "regex_helpers.hpp"
#include "string_utils.hpp"
#include "cvtname.hpp"
#include "filelist.hpp"
#include "plugin.hpp"
#include "datetime.hpp"

// Platform:
#include "platform.fs.hpp"

// Common:
#include "common.hpp"

// External:
#include "format.hpp"

//----------------------------------------------------------------------------

static string_view append_arg_process(string_view Str)
{
	const auto Begin = Str.find_first_not_of(path::separators);
	if (Begin == Str.npos)
		return {};

	Str.remove_prefix(Begin);

	const auto LastCharPos = Str.find_last_not_of(path::separators);
	if (LastCharPos == Str.npos)
		return {};

	Str.remove_suffix(Str.size() - LastCharPos - 1);

	return Str;
}

path::detail::append_arg::append_arg(string_view const Str):
	string_view(append_arg_process(Str))
{
}

path::detail::append_arg::append_arg(const wchar_t& Char):
	string_view(&Char, separators.contains(Char)? 0 : 1)
{
}

void path::detail::append_impl(string& Str, const std::initializer_list<append_arg>& Args)
{
	const auto LastCharPos = HasPathPrefix(Str)? Str.find_last_not_of(separator) : Str.find_last_not_of(separators);
#ifndef _WIN32
	// The root must survive, otherwise the result is a relative path
	if (LastCharPos == string::npos && !Str.empty())
		Str.resize(1);
	else
#endif
	Str.resize(LastCharPos == string::npos? 0 : LastCharPos + 1);

	const auto TotalSize = std::ranges::fold_left(Args, Str.size() + (Args.size() - 1), [](size_t const Value, const append_arg& Element)
	{
		return Value + Element.size();
	});

	reserve_exp(Str, TotalSize);

	for (const auto& i: Args)
	{
		if (
			!Str.empty() &&
#ifndef _WIN32
			// The root
			!is_separator(Str.back()) &&
#endif
			(!i.empty() || &i + 1 == Args.end())
		)
			Str += separators.front();

		Str += i;
	}
}

void path::inplace::normalize_separators([[maybe_unused]] string& Path)
{
	// There is only one separator in POSIX
#ifdef _WIN32
	if (!HasPathPrefix(Path))
		ReplaceSlashToBackslash(Path);
#endif
}

decltype(path::is_separator)* path::get_is_separator(string_view const Path)
{
	return HasPathPrefix(Path)? is_nt_separator : is_separator;
}

string path::normalize_separators(string Path)
{
	inplace::normalize_separators(Path);
	return Path;
}

string path::normalize_separators(string_view Path)
{
	return normalize_separators(string(Path));
}

string path::parent_path(string&& Path)
{
	CutToParent(Path);
	return Path;
}

string_view path::parent_path(string_view Path)
{
	CutToParent(Path);
	return Path;
}

string nt_path(string Path)
{
	if (Path.empty())
		return Path;

#ifdef _WIN32
	if(!HasPathPrefix(Path))
	{
		Path = ConvertNameToFull(Path);

		if (!HasPathPrefix(Path))
		{
			ReplaceSlashToBackslash(Path);

			const auto RootType = ParsePath(Path);
			if (RootType == root_type::unknown)
				return Path;

			const auto Prefix = ParsePath(Path) == root_type::drive_letter? L"\\\\?\\"sv : L"\\\\?\\UNC"sv;
			remove_duplicates(Path, path::separator);
			Path.insert(0, Prefix);
		}
	}

	static const bool is_win2k = !IsWindowsXPOrGreater();

	if(is_win2k && Path.size() > 5 && Path[5] == L':')
	{
		// "\\?\C:" -> "\\?\c:"
		// Some file operations fail on Win2k if a drive letter is in upper case
		inplace::lower(Path, 4, 1);
	}

	return Path;
#else
	return ConvertNameToFull(Path);
#endif
}

string nt_path(string_view const Path)
{
	return nt_path(string(Path));
}

#ifdef _WIN32
string kernel_path(string_view const NtPath)
{
	return kernel_path(string(NtPath));
}

string kernel_path(string NtPath)
{
	if (HasPathPrefix(NtPath))
	{
		NtPath[1] = NtPath[2] = L'?';
	}
	return NtPath;
}
#endif


root_type ParsePath(const string_view Path, size_t* const RootSize, bool* const RootOnly)
{
#ifdef _WIN32
	// Do not use regex::icase here.
	// The case-insensitive data is minimal here ("unc" / "volume{hex}") and ASCII by definition.
	// Doing it manually should be way faster than letting wregex delegate it to OS locale facilities.
	const auto re = [](const wchar_t* const Str) { return std::wregex(Str, std::regex::optimize); };


	// TODO: get rid of regexes
	static const struct
	{
		root_type Type;
		std::wregex re;
	}
	PathTypes[]
	{
#define RE_PATH_PREFIX(x) RE_C_GROUP(RE_BEGIN RE_BACKSLASH RE_NC_GROUP(RE_BACKSLASH RE_Q_MARK RE_OR RE_BACKSLASH RE_DOT RE_OR RE_Q_MARK RE_Q_MARK) RE_BACKSLASH x )

		{
			// x:(...)
			root_type::drive_letter,
			re(RE_C_GROUP(RE_BEGIN RE_ANY RE_ESCAPE(L":")) RE_NC_GROUP(RE_ANY_SLASH RE_ZERO_OR_ONE_GREEDY)),
		},
		{
			// \\?\x:(\...)
			root_type::win32nt_drive_letter,
			re(RE_PATH_PREFIX(L".\\:") RE_BACKSLASH_OR_NONE),
		},
		{
			// \\server\share(\...)
			root_type::remote,
			re(RE_C_GROUP(RE_BEGIN RE_ANY_SLASH RE_REPEAT(2) RE_NONE_OF(RE_DOT RE_SPACE RE_SLASHES RE_Q_MARK) RE_NONE_OF(RE_SPACE RE_SLASHES RE_Q_MARK) RE_ZERO_OR_MORE_LAZY RE_ANY_SLASH RE_ONE_OR_MORE_LAZY RE_NONE_OF(RE_SLASHES) RE_ONE_OR_MORE_GREEDY) RE_ANY_SLASH_OR_NONE),
		},
		{
			// \\?\unc\server\share(\...)
			root_type::unc_remote,
			re(RE_PATH_PREFIX(L"[Uu][Nn][Cc]" RE_BACKSLASH RE_NONE_OF(RE_DOT RE_SPACE RE_SLASHES RE_Q_MARK) RE_NONE_OF(RE_SPACE RE_SLASHES RE_Q_MARK) RE_ZERO_OR_MORE_LAZY RE_BACKSLASH RE_NONE_OF(RE_SLASHES) RE_ONE_OR_MORE_GREEDY) RE_BACKSLASH_OR_NONE),
		},
		{
			// \\?\Volume{UUID}(\...)
			root_type::volume,
			re(RE_PATH_PREFIX(L"[Vv][Oo][Ll][Uu][Mm][Ee]" RE_ESCAPE(L"{") RE_ANY_UUID RE_ESCAPE(L"}")) RE_BACKSLASH_OR_NONE),
		},
		{
			// \\?\<anything_else>(\...)
			root_type::unknown_rootlike,
			re(RE_PATH_PREFIX(L"." RE_ONE_OR_MORE_LAZY) RE_BACKSLASH_OR_NONE),
		}

#undef RE_PATH_PREFIX
	};

	std::wcmatch Match;

	const auto ItemIterator = std::ranges::find_if(PathTypes, [&](auto const& i)
	{
		return std::regex_search(Path.data(), Path.data() + Path.size(), Match, i.re);
	});

	if (ItemIterator == std::cend(PathTypes))
		return root_type::unknown;

	const size_t MatchLength = Match[0].length();

	if (RootSize)
		*RootSize = MatchLength;

	if (RootOnly)
		*RootOnly = Path.size() == MatchLength || (Path.size() == MatchLength + 1 && path::is_separator(Path[MatchLength]));

	return ItemIterator->Type;
#else
	// "//", "///" etc. are the same as "/"
	const size_t Size = std::ranges::find_if_not(Path, path::is_separator) - Path.cbegin();
	if (!Size)
		return root_type::unknown;

	if (RootSize)
		*RootSize = Size;

	if (RootOnly)
		*RootOnly = Path.size() == Size;

	return root_type::posix;
#endif
}

bool IsAbsolutePath(const string_view Path)
{
	const auto Type = ParsePath(Path);

	return
		(Type != root_type::unknown && Type != root_type::drive_letter) ||
		(Type == root_type::drive_letter && (Path.size() > 2 && path::is_separator(Path[2])));
}

#ifdef _WIN32
static bool HasPathPrefix(const std::string_view Path)
{
	return
		Path.starts_with("\\\\?\\"sv) ||
		Path.starts_with("\\\\.\\"sv) ||
		Path.starts_with("\\??\\"sv);
}

bool HasPathPrefix(const string_view Path)
{
	return
		Path.starts_with(L"\\\\?\\"sv) ||
		Path.starts_with(L"\\\\.\\"sv) ||
		Path.starts_with(L"\\??\\"sv);
}
#else
// There are no prefixes in POSIX: everything that looks like one is a valid file name
static bool HasPathPrefix(std::string_view)
{
	return false;
}

bool HasPathPrefix(string_view)
{
	return false;
}
#endif

string_view ExtractPathPrefix(const string_view Path)
{
#ifdef _WIN32
	if (starts_with_icase(Path, L"\\\\?\\UNC\\"sv))
		return Path.substr(0, 8);
#endif

	return HasPathPrefix(Path)? Path.substr(0, 4) : L""sv;
}

bool PathCanHoldRegularFile(string_view const Path)
{
	return ParsePath(Path) != root_type::unknown;
}

std::optional<string_view> GetPluginPrefixPath(string_view const Path) //Max:
{
	if (Path.empty() || path::is_separator(Path[0]))
		return {};

	const auto pos = Path.find(L':');

	if (pos == string::npos || !pos)
		return {};

#ifdef _WIN32
	if (pos == 1) // односимвольный префикс
	{
		if (os::fs::drive::is_standard_letter(Path[0]))
			return {};

		string dev;
		if (os::fs::QueryDosDevice(Path.substr(0,2), dev))
			return {};
	}
#else
	// A colon is valid in names, so "dir/a:b" is a path. There are no drives, so "c:" is a prefix.
	// "a:b" is ambiguous and is a prefix too, the file with this name is "./a:b".
	if (ContainsSlash(Path.substr(0, pos)))
		return {};
#endif

	return Path.substr(0, pos);
}

bool IsParentDirectory(string_view const Str)
{
	return DeleteEndSlash(Str) == L".."sv;
}

bool IsParentDirectory(const FileListItem& Data)
{
	return Data.UserFlags & PPIF_RESERVED && IsParentDirectory(static_cast<const os::fs::find_data&>(Data));
}

bool IsParentDirectory(const os::fs::find_data& Data)
{
	return
		Data.Attributes & FILE_ATTRIBUTE_DIRECTORY &&
		IsParentDirectory(Data.FileName) &&
		(!Data.HasAlternateFileName() || Data.AlternateFileName() == Data.FileName);
}

bool IsParentDirectory(const PluginPanelItem& Data)
{
	return
		// Plugins are unreliable and sometimes don't set this attribute
		// Data.FileAttributes & FILE_ATTRIBUTE_DIRECTORY &&
		IsParentDirectory(NullToEmpty(Data.FileName)) &&
		(!Data.AlternateFileName || !*Data.AlternateFileName || equal(NullToEmpty(Data.AlternateFileName), NullToEmpty(Data.FileName)));
}

bool IsCurrentDirectory(string_view const Str)
{
	return Str.starts_with(L"."sv) && (Str.size() == 1 || (Str.size() == 2 && path::is_separator(Str[1])));
}

string_view PointToName(string_view const Path)
{
	const auto NameStart = std::ranges::find_if(Path | std::views::reverse, path::get_is_separator(Path));
	return Path.substr(Path.crend() - NameStart);
}

//   Аналог PointToName, только для строк типа
//   "name\" (оканчивается на слеш) возвращает указатель на name, а не на пустую
//   строку
string_view PointToFolderNameIfFolder(string_view Path)
{
	return PointToName(DeleteEndSlash(Path));
}

std::pair<string_view, string_view> name_ext(string_view const Path)
{
	auto ExtensionStart = std::ranges::find_if(Path | std::views::reverse, [](wchar_t const Char){ return Char == L'.' || path::is_separator(Char); });
	if (ExtensionStart != Path.crend() && *ExtensionStart != L'.')
		ExtensionStart = Path.crend();

	const auto NameSize = ExtensionStart == Path.crend()? Path.size() : Path.crend() - ExtensionStart - 1;

	return { Path.substr(0, NameSize), Path.substr(NameSize) };
}

template<typename char_type>
static bool LegacyAddEndSlash(char_type* const Path)
{
	if (!Path)
		return false;

	auto LastSeenSeparator = path::separator;

	auto end = Path;

	for (; *end; ++end)
	{
		if (path::is_separator(*end))
			LastSeenSeparator = *end;
	}

	std::basic_string_view const PathView(Path, end);

	if (HasPathPrefix(PathView) && PathView.back() != path::separator)
	{
		end[0] = path::separator;
		end[1] = {};
		return true;
	}

	if (!PathView.empty() && path::is_separator(PathView.back()))
		return true;

	end[0] = LastSeenSeparator;
	end[1] = {};
	return true;
}

bool legacy::AddEndSlash(wchar_t* const Path)
{
	return LegacyAddEndSlash(Path);
}

#ifndef NO_WRAPPER
bool legacy::AddEndSlash(char* const Path)
{
	return LegacyAddEndSlash(Path);
}
#endif

void AddEndSlash(string& Path)
{
	if (HasPathPrefix(Path) && Path.back() != path::separator)
	{
		Path += path::separator;
		return;
	}

	if (!Path.empty() && path::is_separator(Path.back()))
		return;

	auto LastSeenSeparator = path::separator;

	if (const auto Pos = Path.find_last_of(path::separators); Pos != Path.npos)
		LastSeenSeparator = Path[Pos];

	Path += LastSeenSeparator;
}

string AddEndSlash(string_view const Path)
{
	string Result;

	if (!Path.empty() && path::get_is_separator(Path)(Path.back()))
		return Result = Path;

	Result.reserve(Path.size() + 1);
	Result = Path;
	AddEndSlash(Result);
	return Result;
}

static auto final_separators_count(string_view const Path)
{
	const auto Count = std::find_if_not(Path.rbegin(), Path.rend(), path::get_is_separator(Path)) - Path.rbegin();

#ifndef _WIN32
	// The root is not a trailing slash: "/" and "" are different paths
	if (Count && static_cast<size_t>(Count) == Path.size())
		return Count - 1;
#endif

	return Count;
}

void legacy::DeleteEndSlash(wchar_t* const Path)
{
	string_view NewPath = Path;
	NewPath.remove_suffix(final_separators_count(Path));
	Path[NewPath.size()] = 0;
}

void DeleteEndSlash(string& Path)
{
	string_view NewPath = Path;
	NewPath.remove_suffix(final_separators_count(Path));
	Path.resize(NewPath.size());
}

string_view DeleteEndSlash(string_view Path)
{
	auto NewPath = Path;
	NewPath.remove_suffix(final_separators_count(Path));
	return NewPath;
}

bool CutToSlash(string_view& Str, bool const RemoveSlash)
{
	const auto pos = FindLastSlash(Str);
	if (pos == string::npos)
		return false;

	if (pos == 3 && HasPathPrefix(Str))
		return false;

#ifdef _WIN32
	Str.remove_suffix(Str.size() - pos - (RemoveSlash? 0 : 1));
#else
	// "/name" -> "/"
	Str.remove_suffix(Str.size() - pos - (RemoveSlash && pos? 0 : 1));
#endif

	return true;
}

bool CutToSlash(string& Str, bool const RemoveSlash)
{
	string_view View(Str);
	if (!CutToSlash(View, RemoveSlash))
		return false;

	Str.resize(View.size());
	return true;
}

bool CutToParent(string_view& Str)
{
	if (Str.empty())
		return false;

	size_t RootLength = 0;
	ParsePath(Str, &RootLength);

	if (RootLength == Str.size())
		return false;

	const auto IsSeparator = path::get_is_separator(Str);
	const auto REnd = Str.crend() - RootLength;
	const auto LastNotSlash = std::find_if_not(Str.crbegin(), REnd, IsSeparator);
	const auto PrevSlash = std::find_if(LastNotSlash, REnd, IsSeparator);
	const auto PrevNotSlash = std::find_if_not(PrevSlash, REnd, IsSeparator);

	const auto NewSize = RootLength + REnd - PrevNotSlash;
	if (!NewSize)
		return false;

	Str.remove_suffix(Str.size() - NewSize);
	return true;
}

bool CutToParent(string& Str)
{
	string_view View(Str);
	if (!CutToParent(View))
		return false;

	Str.resize(View.size());
	return true;
}

bool ContainsSlash(const string_view Str)
{
	return FindSlash(Str) != string::npos;
}

size_t FindSlash(const string_view Str)
{
	const auto SlashPos = std::ranges::find_if(Str, path::get_is_separator(Str));
	return SlashPos == Str.cend()? string::npos : SlashPos - Str.cbegin();
}

size_t FindLastSlash(const string_view Str)
{
	const auto SlashPos = std::ranges::find_if(Str | std::views::reverse, path::get_is_separator(Str));
	return SlashPos == Str.crend()? string::npos : Str.crend() - SlashPos - 1;
}

// find path root component (drive letter / volume name / server share) and calculate its length
static size_t GetPathRootLength(string_view const Path)
{
	size_t DirOffset = 0;
	return ParsePath(Path, &DirOffset) == root_type::unknown? 0 : DirOffset;
}

string_view extract_root_device(string_view const Path)
{
	const auto RootSize = GetPathRootLength(Path);
	if (!RootSize)
		return{};

	return Path.substr(0, RootSize - (path::get_is_separator(Path)(Path[RootSize - 1])? 1 : 0));
}

string extract_root_directory(string_view const Path)
{
	const auto RootSize = GetPathRootLength(Path);
	if (!RootSize)
		return{};

#ifdef _WIN32
	if (path::get_is_separator(Path)(Path[RootSize - 1]))
		return string{ Path.substr(0, RootSize) };
#endif

	// A fancy way to add a trailing slash
	return path::join(Path.substr(0, RootSize), L""sv);
}

string_view ExtractFileName(string_view const Path)
{
	auto p = FindLastSlash(Path);
	p = p == string::npos? 0 : p + 1;
	p = std::max(p, GetPathRootLength(Path));
	return Path.substr(p);
}

string ExtractFilePath(string_view const Path)
{
	auto p = FindLastSlash(Path);
	if (p == string::npos)
	{
		p = 0;
	}

	const auto PathRootLen = GetPathRootLength(Path);

	if (p <= PathRootLen && PathRootLen)
		return path::join(Path.substr(0, PathRootLen), L""sv);

	return string(Path.substr(0, p));
}

string unique_name()
{
	auto [Date, Time] = format_datetime(os::chrono::now_utc());

	const auto not_digit = [](wchar_t const Char){ return !std::iswdigit(Char); };

	std::erase_if(Date, not_digit);
	std::erase_if(Time, not_digit);

#ifdef _WIN32
	const auto ProcessId = GetCurrentProcessId();
#else
	const auto ProcessId = getpid();
#endif

	return far::format(L"Far_{}_{}_{}"sv, Date, Time, ProcessId);
}

bool IsRootPath(const string_view Path)
{
	bool IsRoot = false;
	ParsePath(Path, nullptr, &IsRoot);
	return IsRoot || IsRelativeRoot(Path);
}

bool PathStartsWith(const string_view Path, const string_view Start)
{
	const auto PathPart = DeleteEndSlash(Start);

#ifndef _WIN32
	if (IsRootPath(PathPart))
		return Path.starts_with(PathPart);
#endif

	return Path.starts_with(PathPart) && (Path.size() == PathPart.size() || path::get_is_separator(Path)(Path[PathPart.size()]));
}

bool equal_paths(string_view const Path1, string_view const Path2)
{
#ifdef _WIN32
	return equal_icase(Path1, Path2);
#else
	return Path1 == Path2;
#endif
}

std::optional<size_t> find_file_name(string_view const Name, size_t const Count, function_ref<string_view(size_t)> const GetName)
{
	std::optional<size_t> Result;

	for (const auto i: std::views::iota(0uz, Count))
	{
		const auto CurName = GetName(i);

		if (Name == CurName)
			return i;

		// In POSIX there is nothing else to look for: a name in a different case is a different file
		if (!Result && equal_paths(Name, CurName))
			Result = i;
	}

	return Result;
}

void use_forward_slashes([[maybe_unused]] string& Path)
{
#ifdef _WIN32
	ReplaceBackslashToSlash(Path);
#endif
}

#ifdef ENABLE_TESTS

#include "testing.hpp"

TEST_CASE("path.use_forward_slashes")
{
	auto Path = L"/dir\\sub/a\\b"s;
	use_forward_slashes(Path);
#ifdef _WIN32
	REQUIRE(Path == L"/dir/sub/a/b"sv);
#else
	REQUIRE((Path == L"/dir\\sub/a\\b"sv));
#endif
}

TEST_CASE("path.equal_paths")
{
#ifdef _WIN32
	constexpr auto IgnoreCase = true;
#else
	constexpr auto IgnoreCase = false;
#endif

	REQUIRE(equal_paths({}, {}));
	REQUIRE(equal_paths(L"/tmp/A"sv, L"/tmp/A"sv));
	REQUIRE(!equal_paths(L"/tmp/A"sv, L"/tmp/B"sv));
	REQUIRE(!equal_paths(L"/tmp/A"sv, L"/tmp/A/b"sv));
	REQUIRE(equal_paths(L"/tmp/A"sv, L"/tmp/a"sv) == IgnoreCase);
	REQUIRE(equal_paths(L"/tmp/\x141"sv, L"/tmp/\x142"sv) == IgnoreCase);
}

TEST_CASE("path.find_file_name")
{
#ifdef _WIN32
	const auto IgnoreCase = true;
#else
	const auto IgnoreCase = false;
#endif

	static constexpr string_view Names[]{ L".."sv, L"README"sv, L"Readme"sv, L"file"sv, L"file"sv, L"\x141"sv };

	const auto find = [&](string_view const Name)
	{
		return find_file_name(Name, std::size(Names), [&](size_t const Index){ return Names[Index]; });
	};

	using result = std::optional<size_t>;

	// The exact match always wins, even if it is not the first one
	REQUIRE(find(L".."sv) == result(0));
	REQUIRE(find(L"README"sv) == result(1));
	REQUIRE(find(L"Readme"sv) == result(2));
	REQUIRE(find(L"file"sv) == result(3));

	// E.g. "readme" was current or selected and has been deleted or renamed
	REQUIRE(find(L"readme"sv) == (IgnoreCase? result(1) : result{}));
	REQUIRE(find(L"FILE"sv) == (IgnoreCase? result(3) : result{}));
	REQUIRE(find(L"\x142"sv) == (IgnoreCase? result(5) : result{}));

	REQUIRE(!find(L"fil"sv));
	REQUIRE(!find(L"files"sv));
	REQUIRE(!find({}));
	REQUIRE(!find_file_name(L"file"sv, 0, [&](size_t const Index){ return Names[Index]; }));
}

#ifdef _WIN32
TEST_CASE("path.is_separator")
{
	STATIC_REQUIRE(path::is_separator(path::separator));

	STATIC_REQUIRE(path::is_separator(L'\\'));
	STATIC_REQUIRE(path::is_separator(L'/'));
	STATIC_REQUIRE_FALSE(path::is_separator(L'a'));
	STATIC_REQUIRE_FALSE(path::is_separator(L'\0'));

	for (unsigned int Char = 0; Char <= 0xffff; ++Char)
		REQUIRE(path::is_separator(static_cast<wchar_t>(Char)) == path::separators.contains(static_cast<wchar_t>(Char)));
}

TEST_CASE("path.join")
{
	REQUIRE(path::join(L"foo"sv, L""sv)                         == L"foo\\"sv);
	REQUIRE(path::join(L"foo"sv, L"\\"sv)                       == L"foo\\"sv);
	REQUIRE(path::join(L""sv, L""sv)                            == L""sv);
	REQUIRE(path::join(L""sv, L"\\"sv)                          == L""sv);
	REQUIRE(path::join(L""sv, L"foo"sv)                         == L"foo"sv);
	REQUIRE(path::join(L"\\foo"sv, L""sv)                       == L"\\foo\\"sv);
	REQUIRE(path::join(L"\\foo"sv, L"\\"sv)                     == L"\\foo\\"sv);
	REQUIRE(path::join(L"\\"sv, L"foo\\"sv)                     == L"foo"sv);
	REQUIRE(path::join(L"foo"sv, L"bar"sv)                      == L"foo\\bar"sv);
	REQUIRE(path::join(L"\\foo"sv, L"bar\\"sv)                  == L"\\foo\\bar"sv);
	REQUIRE(path::join(L"foo\\"sv, L"bar"sv)                    == L"foo\\bar"sv);
	REQUIRE(path::join(L"foo\\"sv, L"\\bar"sv)                  == L"foo\\bar"sv);
	REQUIRE(path::join(L"foo\\"sv, L'\\', L"\\bar"sv)           == L"foo\\bar"sv);
	REQUIRE(path::join(L"foo\\"sv, L""sv, L"\\bar"sv)           == L"foo\\bar"sv);
	REQUIRE(path::join(L"\\\\foo\\\\"sv, L"\\\\bar\\"sv)        == L"\\\\foo\\bar"sv);
	REQUIRE(path::join(L"\\\\?\\foo/"sv, L"bar"sv)              == L"\\\\?\\foo/\\bar"sv);
}

TEST_CASE("path.extract_root")
{
	static const struct
	{
		string_view Input, RootDevice;
	}
	Tests[]
	{
		{{},                                                                       {}},
		{L"\\"sv,                                                                  {}},
		{L"file"sv,                                                                {}},
		{L"path\\file"sv,                                                          {}},
		{L"C:"sv,                                                                  L"C:"sv},
		{L"C:\\"sv,                                                                L"C:"sv},
		{L"C:\\path\\file"sv,                                                      L"C:"sv},
		{L"\\\\?\\Volume{01e45c83-9ce4-11db-b27f-806d6172696f}"sv,                 L"\\\\?\\Volume{01e45c83-9ce4-11db-b27f-806d6172696f}"sv},
		{L"\\\\?\\Volume{01e45c83-9ce4-11db-b27f-806d6172696f}\\"sv,               L"\\\\?\\Volume{01e45c83-9ce4-11db-b27f-806d6172696f}"sv},
		{L"\\\\?\\Volume{01e45c83-9ce4-11db-b27f-806d6172696f}\\path\\file"sv,     L"\\\\?\\Volume{01e45c83-9ce4-11db-b27f-806d6172696f}"sv},
		{L"\\\\server\\share"sv,                                                   L"\\\\server\\share"sv},
		{L"\\\\server\\share\\"sv,                                                 L"\\\\server\\share"sv},
		{L"\\\\server\\share\\path\\file"sv,                                       L"\\\\server\\share"sv},
		{L"\\\\1.2.3.4\\share\\path\\file"sv,                                      L"\\\\1.2.3.4\\share"sv},
		{L"\\\\?\\UNC\\server\\share"sv,                                           L"\\\\?\\UNC\\server\\share"sv},
		{L"\\\\?\\UNC\\server\\share\\"sv,                                         L"\\\\?\\UNC\\server\\share"sv},
		{L"\\\\?\\UNC\\server\\share\\path\\file"sv,                               L"\\\\?\\UNC\\server\\share"sv},
		{L"\\\\?\\UNC\\1.2.3.4\\share\\path\\file"sv,                              L"\\\\?\\UNC\\1.2.3.4\\share"sv},
	};

	for (const auto& i: Tests)
	{
		REQUIRE(i.RootDevice == extract_root_device(i.Input));

		const auto RootDirectory = extract_root_directory(i.Input);
		if (i.RootDevice.empty())
			REQUIRE(RootDirectory.empty());
		else
			REQUIRE(RootDirectory == i.RootDevice + L"\\"sv);
	}
}

TEST_CASE("path.ExtractFilePath")
{
	static const struct
	{
		string_view Input, Result;
	}
	Tests[]
	{
		{{},                                                                       {}},
		{L"\\"sv,                                                                  {}},
		{L"\\file"sv,                                                              {}},
		{L"file"sv,                                                                {}},
		{L"path\\"sv,                                                              L"path"sv},
		{L"path\\file"sv,                                                          L"path"sv},
		{L"C:"sv,                                                                  L"C:\\"sv},
		{L"C:\\"sv,                                                                L"C:\\"sv},
		{L"C:\\file"sv,                                                            L"C:\\"sv},
		{L"C:\\path\\file"sv,                                                      L"C:\\path"sv},
		{L"\\\\?\\Volume{01e45c83-9ce4-11db-b27f-806d6172696f}"sv,                 L"\\\\?\\Volume{01e45c83-9ce4-11db-b27f-806d6172696f}\\"sv},
		{L"\\\\?\\Volume{01e45c83-9ce4-11db-b27f-806d6172696f}\\"sv,               L"\\\\?\\Volume{01e45c83-9ce4-11db-b27f-806d6172696f}\\"sv},
		{L"\\\\?\\Volume{01e45c83-9ce4-11db-b27f-806d6172696f}\\file"sv,           L"\\\\?\\Volume{01e45c83-9ce4-11db-b27f-806d6172696f}\\"sv},
		{L"\\\\?\\Volume{01e45c83-9ce4-11db-b27f-806d6172696f}\\path\\file"sv,     L"\\\\?\\Volume{01e45c83-9ce4-11db-b27f-806d6172696f}\\path"sv},
		{L"\\\\server\\share"sv,                                                   L"\\\\server\\share\\"sv},
		{L"\\\\server\\share\\"sv,                                                 L"\\\\server\\share\\"sv},
		{L"\\\\server\\share\\file"sv,                                             L"\\\\server\\share\\"sv},
		{L"\\\\server\\share\\path\\file"sv,                                       L"\\\\server\\share\\path"sv},
		{L"\\\\?\\UNC\\server\\share"sv,                                           L"\\\\?\\UNC\\server\\share\\"sv},
		{L"\\\\?\\UNC\\server\\share\\"sv,                                         L"\\\\?\\UNC\\server\\share\\"sv},
		{L"\\\\?\\UNC\\server\\share\\file"sv,                                     L"\\\\?\\UNC\\server\\share\\"sv},
		{L"\\\\?\\UNC\\server\\share\\path\\file"sv,                               L"\\\\?\\UNC\\server\\share\\path"sv},
	};

	for (const auto& i: Tests)
	{
		REQUIRE(i.Result == ExtractFilePath(i.Input));
	}
}

TEST_CASE("path.ExtractFileName")
{
	static const struct
	{
		string_view Input, Result;
	}
	Tests[]
	{
		{{},                                                                       {}},
		{L"\\"sv,                                                                  {}},
		{L"\\file"sv,                                                              L"file"sv},
		{L"file"sv,                                                                L"file"sv},
		{L"path\\"sv,                                                              {}},
		{L"path\\file"sv,                                                          L"file"sv},
		{L"C:"sv,                                                                  {}},
		{L"C:\\"sv,                                                                {}},
		{L"C:\\file"sv,                                                            L"file"sv},
		{L"C:\\path\\file"sv,                                                      L"file"sv},
		{L"\\\\?\\Volume{01e45c83-9ce4-11db-b27f-806d6172696f}"sv,                 {}},
		{L"\\\\?\\Volume{01e45c83-9ce4-11db-b27f-806d6172696f}\\"sv,               {}},
		{L"\\\\?\\Volume{01e45c83-9ce4-11db-b27f-806d6172696f}\\file"sv,           L"file"sv},
		{L"\\\\?\\Volume{01e45c83-9ce4-11db-b27f-806d6172696f}\\path\\file"sv,     L"file"sv},
		{L"\\\\server\\share"sv,                                                   {}},
		{L"\\\\server\\share\\"sv,                                                 {}},
		{L"\\\\server\\share\\file"sv,                                             L"file"sv},
		{L"\\\\server\\share\\path\\file"sv,                                       L"file"sv},
		{L"\\\\?\\UNC\\server\\share"sv,                                           {}},
		{L"\\\\?\\UNC\\server\\share\\"sv,                                         {}},
		{L"\\\\?\\UNC\\server\\share\\file"sv,                                     L"file"sv},
		{L"\\\\?\\UNC\\server\\share\\path\\file"sv,                               L"file"sv},
	};

	for (const auto& i: Tests)
	{
		REQUIRE(i.Result == ExtractFileName(i.Input));
	}
}

TEST_CASE("path.PointToName")
{
	static const struct
	{
		string_view Input, Result;
	}
	Tests[]
	{
		{{},                                                                       {}},
		{L"\\"sv,                                                                  {}},
		{L"\\file"sv,                                                              L"file"sv},
		{L"file"sv,                                                                L"file"sv},
		{L"path\\"sv,                                                              {}},
		{L"path\\file"sv,                                                          L"file"sv},
		{L"C:"sv,                                                                  L"C:"sv}, // !
		{L"C:\\"sv,                                                                {}},
		{L"C:\\file"sv,                                                            L"file"sv},
		{L"C:\\path\\file"sv,                                                      L"file"sv},
		{L"\\\\?\\Volume{01e45c83-9ce4-11db-b27f-806d6172696f}"sv,                 L"Volume{01e45c83-9ce4-11db-b27f-806d6172696f}"sv}, // !
		{L"\\\\?\\Volume{01e45c83-9ce4-11db-b27f-806d6172696f}\\"sv,               {}},
		{L"\\\\?\\Volume{01e45c83-9ce4-11db-b27f-806d6172696f}\\file"sv,           L"file"sv},
		{L"\\\\?\\Volume{01e45c83-9ce4-11db-b27f-806d6172696f}\\path\\file"sv,     L"file"sv},
		{L"\\\\server\\share"sv,                                                   L"share"sv}, // !
		{L"\\\\server\\share\\"sv,                                                 {}},
		{L"\\\\server\\share\\file"sv,                                             L"file"sv},
		{L"\\\\server\\share\\path\\file"sv,                                       L"file"sv},
		{L"\\\\?\\UNC\\server\\share"sv,                                           L"share"sv}, // !
		{L"\\\\?\\UNC\\server\\share\\"sv,                                         {}},
		{L"\\\\?\\UNC\\server\\share\\file"sv,                                     L"file"sv},
		{L"\\\\?\\UNC\\server\\share\\path\\file"sv,                               L"file"sv},
	};

	for (const auto& i: Tests)
	{
		REQUIRE(i.Result == PointToName(i.Input));
	}
}

TEST_CASE("path.name_ext")
{
	static const struct
	{
		string_view Input, Name, Extension;
	}
	Tests[]
	{
		{ {},                                 {},                        {}         },
		{ L"file"sv,                          L"file"sv,                 {}         },
		{ L"path\\file"sv,                    L"path\\file"sv,           {}         },
		{ L"path.ext\\file"sv,                L"path.ext\\file"sv,       {}         },
		{ L".\\"sv,                           L".\\"sv,                  {}         },
		{ L"\\."sv,                           L"\\"sv,                   L"."sv     },
		{ L"."sv,                             {},                        L"."sv     },
		{ L".."sv,                            L"."sv,                    L"."sv     },
		{ L"..."sv,                           L".."sv,                   L"."sv     },
		{ L"file."sv,                         L"file"sv,                 L"."sv     },
		{ L".e"sv,                            {},                        L".e"sv    },
		{ L".ext"sv,                          {},                        L".ext"sv  },
		{ L"..ext"sv,                         L"."sv,                    L".ext"sv  },
		{ L"file.ext"sv,                      L"file"sv,                 L".ext"sv  },
		{ L"path\\file.ext"sv,                L"path\\file"sv,           L".ext"sv  },
		{ L"file.ext1.ext2"sv,                L"file.ext1"sv,            L".ext2"sv },
		{ L"path\\file.ext1.ext2"sv,          L"path\\file.ext1"sv,      L".ext2"sv },
	};

	for (const auto& i: Tests)
	{
		const auto& [Name, Extension] = name_ext(i.Input);
		REQUIRE(i.Name == Name);
		REQUIRE(i.Extension == Extension);
	}
}

TEST_CASE("path.ParsePath")
{
	static const struct
	{
		string_view Str;
		root_type Type;
		size_t DirOffset;
		bool Root;
	}
	Tests[]
	{
		{ {},                                                              root_type::unknown,                 0,   false, },
		{ L"1"sv,                                                          root_type::unknown,                 0,   false, },
		{ L"\\"sv,                                                         root_type::unknown,                 0,   false, },
		{ L"path\\file"sv,                                                 root_type::unknown,                 0,   false, },
		{ L"A:"sv,                                                         root_type::drive_letter,            2,   true,  },
		{ L"a:"sv,                                                         root_type::drive_letter,            2,   true,  },
		{ L"1:"sv,                                                         root_type::drive_letter,            2,   true,  },
		{ L"A:path"sv,                                                     root_type::drive_letter,            2,   false, },
		{ L"B:\\"sv,                                                       root_type::drive_letter,            3,   true,  },
		{ L"C:\\path"sv,                                                   root_type::drive_letter,            3,   false, },
		{ L"CC:\\path"sv,                                                  root_type::unknown,                 0,   false, },
		{ L"\\\\?\\A:"sv,                                                  root_type::win32nt_drive_letter,    6,   true,  },
		{ L"\\\\?\\a:"sv,                                                  root_type::win32nt_drive_letter,    6,   true,  },
		{ L"\\\\?\\B:\\"sv,                                                root_type::win32nt_drive_letter,    7,   true,  },
		{ L"\\\\?\\C:\\path"sv,                                            root_type::win32nt_drive_letter,    7,   false, },
		{ L"\\\\?\\CC:\\path"sv,                                           root_type::unknown_rootlike,        8,   false, },
		{ L"\\\\.\\A:"sv,                                                  root_type::win32nt_drive_letter,    6,   true,  },
		{ L"\\\\.\\B:\\"sv,                                                root_type::win32nt_drive_letter,    7,   true,  },
		{ L"\\\\.\\C:\\path"sv,                                            root_type::win32nt_drive_letter,    7,   false, },
		{ L"\\\\.\\CC:\\path"sv,                                           root_type::unknown_rootlike,        8,   false, },
		{ L"\\??\\A:"sv,                                                   root_type::win32nt_drive_letter,    6,   true,  },
		{ L"\\??\\B:\\"sv,                                                 root_type::win32nt_drive_letter,    7,   true,  },
		{ L"\\??\\C:\\path"sv,                                             root_type::win32nt_drive_letter,    7,   false, },
		{ L"\\??\\C:\\p"sv,                                                root_type::win32nt_drive_letter,    7,   false, },
		{ L"\\??\\CC:\\path"sv,                                            root_type::unknown_rootlike,        8,   false, },
		{ L"\\\\server\\share"sv,                                          root_type::remote,                 14,   true,  },
		{ L"\\\\server\\share\\"sv,                                        root_type::remote,                 15,   true,  },
		{ L"\\\\server\\share\\path"sv,                                    root_type::remote,                 15,   false, },
		{ L"\\\\s\\s"sv,                                                   root_type::remote,                  5,   true,  },
		{ L"\\\\s\\s\\"sv,                                                 root_type::remote,                  6,   true,  },
		{ L"\\\\s\\s\\p"sv,                                                root_type::remote,                  6,   false, },
		{ L"\\\\server"sv,                                                 root_type::unknown,                 0,   false, },
		{ L"\\\\s"sv,                                                      root_type::unknown,                 0,   false, },
		{ L"\\\\?\\UNC\\server\\share"sv,                                  root_type::unc_remote,             20,   true,  },
		{ L"\\\\?\\uNc\\server\\share"sv,                                  root_type::unc_remote,             20,   true,  },
		{ L"\\\\?\\UNC\\server\\share\\"sv,                                root_type::unc_remote,             21,   true,  },
		{ L"\\\\?\\UNC\\server\\share\\path"sv,                            root_type::unc_remote,             21,   false, },
		{ L"\\\\?\\UNC\\s\\s"sv,                                           root_type::unc_remote,             11,   true,  },
		{ L"\\\\?\\UNC\\s\\s\\"sv,                                         root_type::unc_remote,             12,   true,  },
		{ L"\\\\?\\UNC\\s\\s\\p"sv,                                        root_type::unc_remote,             12,   false, },
		{ L"\\\\?\\UNC\\s"sv,                                              root_type::unknown_rootlike,        8,   false, },
		{ L"\\\\?\\Volume{01234567-89AB-CDEF-0123-456789ABCDEF}"sv,        root_type::volume,                 48,   true,  },
		{ L"\\\\?\\VoLuMe{01234567-89aB-CdEf-0123-456789aBcDeF}"sv,        root_type::volume,                 48,   true,  },
		{ L"\\\\?\\Volume{01234567-89AB-CDEF-0123-456789ABCDEF}\\"sv,      root_type::volume,                 49,   true,  },
		{ L"\\\\?\\Volume{01234567-89AB-CDEF-0123-456789ABCDEF}\\path"sv,  root_type::volume,                 49,   false, },
		{ L"\\\\?\\Volume{01234567-89AB-CDEF-0123-456789ABCDEF}\\p"sv,     root_type::volume,                 49,   false, },
		{ L"\\\\?\\Volume{01234567-89AB-CDEF-0123-456789ABCDEZ}\\path"sv,  root_type::unknown_rootlike,       49,   false, },
		{ L"\\\\?\\Volume{01234567-89AB-CDEF-0123-456789ABCDEF}_\\"sv,     root_type::unknown_rootlike,       50,   true,  },
		{ L"\\\\?\\pipe"sv,                                                root_type::unknown_rootlike,        8,   true,  },
		{ L"\\\\?\\PiPe"sv,                                                root_type::unknown_rootlike,        8,   true,  },
		{ L"\\\\?\\pipe\\"sv,                                              root_type::unknown_rootlike,        9,   true,  },
		{ L"\\\\?\\pipe\\path"sv,                                          root_type::unknown_rootlike,        9,   false, },
		{ L"\\\\?\\pipe\\p"sv,                                             root_type::unknown_rootlike,        9,   false, },
		{ L"\\\\?\\pepe\\path"sv,                                          root_type::unknown_rootlike,        9,   false, },
		{ L"\\\\?\\pipe_\\"sv,                                             root_type::unknown_rootlike,       10,   true,  },
		{ L"\\\\?\\storage#volume#_??_usbstor#disk&ven_usb&prod_flash_disk&rev_1100#6&295c6d19&0#{53f56307-b6bf-11d0-94f2-00a0c91efb8b}#{53f5630d-b6bf-11d0-94f2-00a0c91efb8b}\\"sv, root_type::unknown_rootlike, 160, true, },
	};

	for (const auto& i: Tests)
	{
		size_t DirOffset{};
		bool Root{};
		REQUIRE(ParsePath(i.Str, &DirOffset, &Root) == i.Type);
		REQUIRE(DirOffset == i.DirOffset);
		REQUIRE(Root == i.Root);
	}
}

TEST_CASE("path.PathStartsWith")
{
	static const struct
	{
		bool Result;
		string_view Path, Prefix;
	}
	Tests[]
	{
		{ true,  {},                    {}                },
		{ false, {},                    L"Q"sv            },
		{ true,  L"\\"sv,               {}                },
		{ true,  L"\\"sv,               L"\\"sv           },
		{ false, L"C:\\path\\file"sv,   {}                },
		{ true,  L"C:\\path\\file"sv,   L"C:\\path"sv     },
		{ true,  L"C:\\path\\file"sv,   L"C:\\path\\"sv   },
		{ false, L"C:\\path\\file"sv,   L"C:\\pat"sv      },
	};

	for (const auto& i: Tests)
	{
		REQUIRE(i.Result == PathStartsWith(i.Path, i.Prefix));
	}
}

TEST_CASE("path.CutToParent")
{
	static const string_view TestRoots[]
	{
		{},
		L"C:"sv,
		L"C:\\"sv,
		L"\\\\server\\share\\"sv,
		L"\\\\?\\C:\\"sv,
		L"\\\\?\\UNC\\server\\share\\"sv,
		L"\\\\?\\Volume{f26b206c-f912-11e1-b516-806e6f6e6963}\\"sv,
		L"\\\\?\\pipe\\"sv,
		L"\\\\?\\pineapple#pizza\\"sv,
	};

	static const struct
	{
		const string_view InputPath;
		const string_view ExpectedPath;
		bool RootMustExist;
		bool ExpectedResult;
	}
	TestCases[]
	{
		// root directory, shall fail
		{ L"{}"sv,                  L"{}"sv,        false, false},

		// one level, shall return root directory
		{ L"{}dir1"sv,              L"{}"sv,        true,  true },

		// one level without root, shall fail
		{ L"dir1"sv,                L"dir1"sv,      false, false },

		// two levels, shall return first level
		{ L"{}dir1\\dir2"sv,        L"{}dir1"sv,    false, true },

		// two levels with trailing slash, shall return first level
		{ L"{}dir1\\dir2\\"sv,      L"{}dir1"sv,    false, true },
	};

	for (const auto& Root: TestRoots)
	{
		for (const auto& Test: TestCases)
		{
			if (Root.empty() && Test.RootMustExist)
				continue;

			const auto Baseline = far::vformat(Test.ExpectedPath, Root);
			auto Path = far::vformat(Test.InputPath, Root);

			REQUIRE(Test.ExpectedResult == CutToParent(Path));
			REQUIRE(Baseline == Path);
		}
	}
}

TEST_CASE("path.AddEndSlash")
{
	static const struct
	{
		string_view Input, Result;
	}
	Tests[]
	{
		{ {},              L"\\"sv },
		{ L"\\"sv,         L"\\"sv },
		{ L"/"sv,          L"/"sv },
		{ L"a"sv,          L"a\\"sv },
		{ L"a\\"sv,        L"a\\"sv },
		{ L"a\\\\"sv,      L"a\\\\"sv },
		{ L"a\\b/"sv,      L"a\\b/"sv },
		{ L"a\\b/c/d"sv,   L"a\\b/c/d/"sv },
		{ L"\\\\?\\1"sv,   L"\\\\?\\1\\"sv },
		{ L"\\\\?\\1/"sv,  L"\\\\?\\1/\\"sv },
		{ L"\\\\?\\1/2"sv, L"\\\\?\\1/2\\"sv },
	};

	for (const auto& i: Tests)
	{
		string Str(i.Input);
		AddEndSlash(Str);
		REQUIRE(Str == i.Result);
		REQUIRE(AddEndSlash(i.Input) == i.Result);

		wchar_t Buffer[64];
		REQUIRE(i.Input.size() < std::size(Buffer));
		*copy_string(i.Input, Buffer) = {};
		legacy::AddEndSlash(Buffer);
		REQUIRE(Buffer == i.Result);
	}
}

TEST_CASE("path.DeleteEndSlash")
{
	static const struct
	{
		string_view Input, Result;
	}
	Tests[]
	{
		{ {},              {} },
		{ L"\\"sv,         {} },
		{ L"/"sv,          {} },
		{ L"a"sv,          L"a"sv },
		{ L"a\\"sv,        L"a"sv },
		{ L"a\\\\"sv,      L"a"sv },
		{ L"a\\b/"sv,      L"a\\b"sv },
		{ L"a\\b/c/d"sv,   L"a\\b/c/d"sv },
		{ L"\\??\\1/"sv,   L"\\??\\1/"sv },
		{ L"\\??\\1/\\"sv, L"\\??\\1/"sv },
	};

	for (const auto& i : Tests)
	{
		string Str(i.Input);
		DeleteEndSlash(Str);
		REQUIRE(Str == i.Result);

		wchar_t Buffer[64];
		REQUIRE(i.Input.size() < std::size(Buffer));
		*copy_string(i.Input, Buffer) = {};
		legacy::DeleteEndSlash(Buffer);
		REQUIRE(Buffer == i.Result);
	}
}
#else
TEST_CASE("path.posix.separator")
{
	STATIC_REQUIRE(path::separator == L'/');
	STATIC_REQUIRE(path::is_separator(L'/'));
	STATIC_REQUIRE_FALSE(path::is_separator(L'\\'));
	STATIC_REQUIRE_FALSE(path::is_separator(L':'));
	STATIC_REQUIRE_FALSE(path::is_separator(L'\0'));

	REQUIRE((path::normalize_separators(L"/a\\b/c"sv) == L"/a\\b/c"sv));
	REQUIRE(!ContainsSlash(L"a\\b:c"sv));
	REQUIRE(FindSlash(L"a\\b/c/d"sv) == 3);
	REQUIRE(FindLastSlash(L"a/b/c\\d"sv) == 3);
	REQUIRE(FindLastSlash(L"a\\b"sv) == string::npos);
}

TEST_CASE("path.posix.join")
{
	// The default profile, see InitProfile
	REQUIRE((path::join(L"/home/user/.config"sv, L"Far Manager"sv, L"Profile"sv) == L"/home/user/.config/Far Manager/Profile"sv));
	REQUIRE((path::join(L"/home/user/"sv, L".local/state"sv) == L"/home/user/.local/state"sv));
	// HOME=/
	REQUIRE((path::join(L"/"sv, L".config"sv) == L"/.config"sv));
	REQUIRE((path::join(L"%FARHOME%"sv, L"Profile"sv) == L"%FARHOME%/Profile"sv));

	REQUIRE((path::join(L""sv, L""sv) == L""sv));
	REQUIRE((path::join(L""sv, L"foo"sv) == L"foo"sv));
	REQUIRE((path::join(L"foo"sv, L""sv) == L"foo/"sv));
	REQUIRE((path::join(L"foo"sv, L'/') == L"foo/"sv));
	REQUIRE((path::join(L"foo"sv, L'*') == L"foo/*"sv));
	REQUIRE((path::join(L"foo//"sv, L"//bar//"sv) == L"foo/bar"sv));
	REQUIRE((path::join(L"foo"sv, L""sv, L"bar"sv) == L"foo/bar"sv));
	REQUIRE((path::join(L"/"sv, L""sv) == L"/"sv));
	REQUIRE((path::join(L"//"sv, L"/"sv, L"foo"sv, L""sv) == L"/foo/"sv));

	// Not separators
	REQUIRE((path::join(L"foo\\"sv, L"\\bar\\"sv) == L"foo\\/\\bar\\"sv));
	REQUIRE((path::join(L"foo"sv, L'\\') == L"foo/\\"sv));
	REQUIRE((path::join(L"\\\\?\\foo/"sv, L"bar"sv) == L"\\\\?\\foo/bar"sv));

	// Only the system knows where that is
	REQUIRE((path::join(L"/a/link"sv, L"../b"sv) == L"/a/link/../b"sv));
}

TEST_CASE("path.posix.ParsePath")
{
	static const struct
	{
		string_view Str;
		root_type Type;
		size_t RootSize;
		bool Root;
	}
	Tests[]
	{
		{ {},                     root_type::unknown, 0, false },
		{ L"a"sv,                 root_type::unknown, 0, false },
		{ L"a/b"sv,               root_type::unknown, 0, false },
		{ L"../a"sv,              root_type::unknown, 0, false },
		{ L"/"sv,                 root_type::posix,   1, true  },
		{ L"//"sv,                root_type::posix,   2, true  },
		{ L"/a"sv,                root_type::posix,   1, false },
		{ L"/a/"sv,               root_type::posix,   1, false },
		{ L"//server/share"sv,    root_type::posix,   2, false },
		// Just names
		{ L"C:"sv,                root_type::unknown, 0, false },
		{ L"C:/a"sv,              root_type::unknown, 0, false },
		{ L"\\"sv,                root_type::unknown, 0, false },
		{ L"\\\\server\\share"sv, root_type::unknown, 0, false },
		{ L"\\\\?\\C:\\"sv,       root_type::unknown, 0, false },
	};

	for (const auto& i: Tests)
	{
		CAPTURE(&i - Tests);

		size_t RootSize{};
		bool Root{};
		REQUIRE(ParsePath(i.Str, &RootSize, &Root) == i.Type);
		REQUIRE(RootSize == i.RootSize);
		REQUIRE(Root == i.Root);

		const auto IsAbsolute = i.Type != root_type::unknown;
		REQUIRE(IsAbsolutePath(i.Str) == IsAbsolute);
		REQUIRE(PathCanHoldRegularFile(i.Str) == IsAbsolute);
		REQUIRE(IsRootPath(i.Str) == i.Root);
		REQUIRE(!HasPathPrefix(i.Str));
		REQUIRE(ExtractPathPrefix(i.Str).empty());
		REQUIRE((extract_root_directory(i.Str) == (IsAbsolute? L"/"sv : L""sv)));
	}
}

TEST_CASE("path.posix.GetPluginPrefixPath")
{
	static const struct
	{
		string_view Path;
		std::optional<string_view> Prefix;
	}
	Tests[]
	{
		{ {},                     {} },
		{ L"a"sv,                 {} },
		{ L":a"sv,                {} },
		{ L"/a:b"sv,              {} },
		{ L"/tmp/a:b"sv,          {} },
		{ L"dir/a:b"sv,           {} },
		{ L"./a:b"sv,             {} },
		{ L"../a:b"sv,            {} },
		{ L"dir/a:b/c:d"sv,       {} },
		{ L"far:config"sv,        L"far"sv },
		{ L"far:"sv,              L"far"sv },
		{ L"ftp://host/a:b"sv,    L"ftp"sv },
		{ L"arc:/tmp/a:b"sv,      L"arc"sv },
		// Not a drive
		{ L"c:dir"sv,             L"c"sv },
	};

	for (const auto& i: Tests)
	{
		CAPTURE(&i - Tests);
		REQUIRE((GetPluginPrefixPath(i.Path) == i.Prefix));
	}
}

TEST_CASE("path.posix.names")
{
	static const struct
	{
		string_view Input, FilePath, FileName, FolderName;
	}
	Tests[]
	{
		{ {},                 {},            {},            {} },
		{ L"/"sv,             L"/"sv,        {},            {} },
		{ L"/file"sv,         L"/"sv,        L"file"sv,     L"file"sv },
		{ L"file"sv,          {},            L"file"sv,     L"file"sv },
		{ L"path/"sv,         L"path"sv,     {},            L"path"sv },
		{ L"path/file"sv,     L"path"sv,     L"file"sv,     L"file"sv },
		{ L"/path/file"sv,    L"/path"sv,    L"file"sv,     L"file"sv },
		{ L"/path/a\\b"sv,    L"/path"sv,    L"a\\b"sv,     L"a\\b"sv },
		{ L"/path/C:"sv,      L"/path"sv,    L"C:"sv,       L"C:"sv },
		{ L"C:\\file"sv,      {},            L"C:\\file"sv, L"C:\\file"sv },
	};

	for (const auto& i: Tests)
	{
		CAPTURE(&i - Tests);
		REQUIRE((ExtractFilePath(i.Input) == i.FilePath));
		REQUIRE((ExtractFileName(i.Input) == i.FileName));
		REQUIRE((PointToName(i.Input) == i.FileName));
		REQUIRE((PointToFolderNameIfFolder(i.Input) == i.FolderName));
	}

	REQUIRE((name_ext(L"a.b/file"sv) == std::pair{ L"a.b/file"sv, L""sv }));
	REQUIRE((name_ext(L"a/file.ext"sv) == std::pair{ L"a/file"sv, L".ext"sv }));
	REQUIRE((name_ext(L"a.b\\c"sv) == std::pair{ L"a"sv, L".b\\c"sv }));

	REQUIRE(IsParentDirectory(L".."sv));
	REQUIRE(IsParentDirectory(L"../"sv));
	REQUIRE(!IsParentDirectory(L"..\\"sv));
	REQUIRE(IsCurrentDirectory(L"."sv));
	REQUIRE(IsCurrentDirectory(L"./"sv));
	REQUIRE(!IsCurrentDirectory(L".\\"sv));
}

TEST_CASE("path.posix.PathStartsWith")
{
	REQUIRE(PathStartsWith(L"/a/b"sv, L"/a"sv));
	REQUIRE(PathStartsWith(L"/a/b"sv, L"/a/"sv));
	REQUIRE(PathStartsWith(L"/a"sv, L"/a"sv));
	REQUIRE(PathStartsWith(L"/a"sv, L"/"sv));
	REQUIRE(PathStartsWith(L"/"sv, L"/"sv));
	REQUIRE(!PathStartsWith(L"a"sv, L"/"sv));
	REQUIRE(!PathStartsWith(L"/ab"sv, L"/a"sv));
	REQUIRE(!PathStartsWith(L"/a\\b"sv, L"/a"sv));
	REQUIRE(!PathStartsWith(L"/A/b"sv, L"/a"sv));
}

TEST_CASE("path.posix.cut")
{
	static const struct
	{
		string_view Input, Parent, WithSlash, WithoutSlash;
		bool HasParent, HasSlash;
	}
	Tests[]
	{
		{ {},               {},            {},            {},           false, false },
		{ L"a"sv,           L"a"sv,        L"a"sv,        L"a"sv,       false, false },
		{ L"/"sv,           L"/"sv,        L"/"sv,        L"/"sv,       false, true  },
		{ L"/a"sv,          L"/"sv,        L"/"sv,        L"/"sv,       true,  true  },
		{ L"/a/"sv,         L"/"sv,        L"/a/"sv,      L"/a"sv,      true,  true  },
		{ L"/a/b"sv,        L"/a"sv,       L"/a/"sv,      L"/a"sv,      true,  true  },
		{ L"/a//b//"sv,     L"/a"sv,       L"/a//b//"sv,  L"/a//b/"sv,  true,  true  },
		{ L"a/b"sv,         L"a"sv,        L"a/"sv,       L"a"sv,       true,  true  },
		{ L"/a/b\\c"sv,     L"/a"sv,       L"/a/"sv,      L"/a"sv,      true,  true  },
		{ L"a\\b"sv,        L"a\\b"sv,     L"a\\b"sv,     L"a\\b"sv,    false, false },
	};

	for (const auto& i: Tests)
	{
		CAPTURE(&i - Tests);

		string Str(i.Input);
		REQUIRE(CutToParent(Str) == i.HasParent);
		REQUIRE((Str == i.Parent));
		REQUIRE((path::parent_path(i.Input) == i.Parent));

		Str = i.Input;
		REQUIRE(CutToSlash(Str) == i.HasSlash);
		REQUIRE((Str == i.WithSlash));

		Str = i.Input;
		REQUIRE(CutToSlash(Str, true) == i.HasSlash);
		REQUIRE((Str == i.WithoutSlash));
	}
}

TEST_CASE("path.posix.end_slash")
{
	static const struct
	{
		string_view Input, Added, Deleted;
	}
	Tests[]
	{
		{ {},              L"/"sv,         {} },
		{ L"/"sv,          L"/"sv,         L"/"sv },
		{ L"//"sv,         L"//"sv,        L"/"sv },
		{ L"a"sv,          L"a/"sv,        L"a"sv },
		{ L"/a//"sv,       L"/a//"sv,      L"/a"sv },
		{ L"a\\"sv,        L"a\\/"sv,      L"a\\"sv },
		{ L"/a\\b"sv,      L"/a\\b/"sv,    L"/a\\b"sv },
		{ L"\\\\?\\a"sv,   L"\\\\?\\a/"sv, L"\\\\?\\a"sv },
	};

	for (const auto& i: Tests)
	{
		CAPTURE(&i - Tests);

		string Str(i.Input);
		AddEndSlash(Str);
		REQUIRE((Str == i.Added));
		REQUIRE((AddEndSlash(i.Input) == i.Added));

		Str = i.Input;
		DeleteEndSlash(Str);
		REQUIRE((Str == i.Deleted));
		REQUIRE((DeleteEndSlash(i.Input) == i.Deleted));

		wchar_t Buffer[64];
		REQUIRE(i.Input.size() + 1 < std::size(Buffer));
		*copy_string(i.Input, Buffer) = {};
		REQUIRE(legacy::AddEndSlash(Buffer));
		REQUIRE((Buffer == i.Added));

		*copy_string(i.Input, Buffer) = {};
		legacy::DeleteEndSlash(Buffer);
		REQUIRE((Buffer == i.Deleted));
	}

#ifndef NO_WRAPPER
	char Buffer[16] = "a\\b";
	REQUIRE(legacy::AddEndSlash(Buffer));
	REQUIRE(Buffer == "a\\b/"sv);
#endif
}

TEST_CASE("path.posix.nt_path")
{
	REQUIRE(nt_path(L""sv).empty());
	REQUIRE((nt_path(L"/"sv) == L"/"sv));
	REQUIRE((nt_path(L"/a\\b//C:/"sv) == L"/a\\b/C:/"sv));
}
#endif
#endif
