/*
cvtname.cpp

Функций для преобразования имен файлов/путей.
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
#include "cvtname.hpp"

// Internal:
#include "flink.hpp"
#include "pathmix.hpp"
#include "network.hpp"
#include "strmix.hpp"
#include "elevation.hpp"
#include "string_utils.hpp"
#include "drivemix.hpp"

// Platform:
#include "platform.env.hpp"
#include "platform.fs.hpp"
#include "platform.imports.hpp"

// Common:
#include "common/enum_substrings.hpp"

// External:

//----------------------------------------------------------------------------

#ifdef _WIN32
static void MixToFullPath(string& strPath)
{
	//Skip all path to root (with slash if exists)
	size_t DirOffset = 0;
	ParsePath(strPath, &DirOffset);

	//Process "." and ".." if exists
	for (size_t Pos = DirOffset; Pos < strPath.size();)
	{
		//fragment "."
		if (strPath[Pos] != L'.' || (Pos && !path::is_separator(strPath[Pos - 1])))
		{
			++Pos;
			continue;
		}

		//fragment "." at the end
		if(strPath.size() == Pos + 1)
		{
			strPath.resize(Pos);
			// don't change x:\ to x:
			if (strPath[Pos - 2] != L':')
			{
				strPath.pop_back();
			}
			continue;
		}

		switch (strPath[Pos + 1])
		{
			//fragment ".\"
		case L'\\':
			//fragment "./"
		case L'/':
			strPath.erase(Pos, 2);
			continue;

			//fragment "..\" or "../" or ".." at the end
		case L'.':
			if (Pos + 2 == strPath.size() || path::is_separator(strPath[Pos + 2]))
			{
				//Calculate subdir name offset
				size_t n = strPath.find_last_of(path::separators, Pos-2);
				n = (n == string::npos || n < DirOffset) ? DirOffset : n+1;

				//fragment "..\" or "../"
				if (Pos + 2 < strPath.size())
				{
					strPath.erase(n, Pos + 3 - n);
				}
					//fragment ".." at the end
				else
				{
					strPath.resize(n);
				}

				Pos = n;
				continue;
			}
			break;
		}

		++Pos;
	}
}

static void MixToFullPath(const string_view stPath, string& Dest, const string_view stCurrentDir)
{
	string strDest;
	string_view pstCurrentDir;
	bool blIgnore = false;
	size_t PathDirOffset = 0;
	const auto PathType = ParsePath(stPath, &PathDirOffset);
	size_t PathOffset = PathDirOffset;

	switch (PathType)
	{
	case root_type::unknown:
		if (HasPathPrefix(stPath)) // \\?\<ANY_UNKNOWN_FORMAT>
		{
			blIgnore = true;
		}
		else if (!stPath.empty() && path::is_separator(stPath.front())) //"\" or "\abc"
		{
			++PathOffset;
			if (!stCurrentDir.empty())
			{
				size_t CurDirDirOffset = 0;
				if (ParsePath(stCurrentDir, &CurDirDirOffset) != root_type::unknown)
				{
					strDest = stCurrentDir.substr(0, CurDirDirOffset);
				}
			}
		}
		else //"abc" or whatever
		{
			pstCurrentDir = stCurrentDir;
		}
		break;

	case root_type::drive_letter: //"C:" or "C:abc"
		if(stPath.size() > 2 && path::is_separator(stPath[2]))
		{
			PathOffset = 0;
		}
		else
		{
			const auto Drive = os::fs::drive::get_device_path(stPath[0]);
			const auto Value = os::env::get(L'=' + Drive);

			strDest = !Value.empty()?
				Value :
				upper(stPath[0]) == upper(stCurrentDir[0])?
					stCurrentDir :
					Drive;

			AddEndSlash(strDest);
		}
		break;

	case root_type::remote: //"\\abc"
		PathOffset = 0;
		break;

	case root_type::win32nt_drive_letter: //"\\?\whatever"
	case root_type::unc_remote:
	case root_type::volume:
	case root_type::unknown_rootlike:
		blIgnore=true;
		PathOffset = 0;
		break;
	}

	if (!pstCurrentDir.empty())
	{
		append(strDest, pstCurrentDir);
		AddEndSlash(strDest);
	}

	append(strDest, stPath.substr(PathOffset));

	if (!blIgnore && !HasPathPrefix(strDest))
		MixToFullPath(strDest);

	Dest = std::move(strDest);
}
#else
// "." and ".." are removed only if that does not affect the lookup:
// - "dir/.." - only if dir is not a link (otherwise ".." is the parent of its target) and the system can look it up.
//   If dir does not exist, is not a directory or cannot be searched, the lookup fails and must still fail afterwards.
// - "." at the end - only if the system can look it up: unlike "dir/", "dir/." requires the permission to search dir.
// - The trailing slash is preserved: "link/" and "link/." are the target, "link" is the link itself.
// This is a snapshot: if the file system is changed later or at the same time, the source and the result can diverge.
static void MixToFullPath(string& strPath)
{
	size_t RootSize = 0;
	ParsePath(strPath, &RootSize);

	// Either empty or ends with a separator before each iteration
	string Result(RootSize? 1 : 0, path::separator);
	const auto ResultRootSize = Result.size();

	const auto remove_last_directory = [&]
	{
		const auto Directory = DeleteEndSlash(string_view(Result));
		const auto Name = PointToName(Directory);

		if (Name.empty() || Name == L".."sv)
			return false;

		const auto Attributes = os::fs::get_file_attributes(Directory);
		if (!os::fs::is_directory(Attributes) || os::fs::is_directory_reparse_point(Attributes))
			return false;

		// Not a check of the mode: only the system knows about ACLs, privileges etc.
		if (!os::fs::exists(Result + L".."sv))
			return false;

		Result.resize(Directory.size() - Name.size());
		return true;
	};

	for (auto Pos = RootSize; Pos < strPath.size();)
	{
		const auto End = std::min(strPath.find(path::separator, Pos), strPath.size());
		const auto Name = string_view(strPath).substr(Pos, End - Pos);
		const auto Next = std::min(strPath.find_first_not_of(path::separator, End), strPath.size());
		Pos = Next;

		// If there is something else after it, the same permission is required anyway
		if (Name == L"."sv && (Pos != strPath.size() || os::fs::exists(Result + Name)))
			continue;

		// "/.." is "/"
		if (Name == L".."sv && ((ResultRootSize && Result.size() == ResultRootSize) || remove_last_directory()))
			continue;

		Result += Name;

		if (End != strPath.size())
			Result += path::separator;
	}

	// Relative and nothing left, e.g. "."
	if (!Result.empty())
		strPath = std::move(Result);
}

static void MixToFullPath(const string_view stPath, string& Dest, const string_view stCurrentDir)
{
	string strDest;

	if (!IsAbsolutePath(stPath) && !stCurrentDir.empty())
	{
		strDest = stCurrentDir;
		AddEndSlash(strDest);
	}

	strDest += stPath;
	MixToFullPath(strDest);
	Dest = std::move(strDest);
}
#endif

string ConvertNameToFull(string_view const Object)
{
	string strDest;
	MixToFullPath(Object, strDest, os::fs::get_current_directory());
	return strDest;
}

#ifdef _WIN32
std::optional<wchar_t> get_volume_drive(string_view const VolumePath)
{
	const auto SrcVolumeName = extract_root_directory(VolumePath);

	if (os::imports.GetVolumePathNamesForVolumeNameW)
	{
		string VolumePathNames;
		if (os::fs::GetVolumePathNamesForVolumeName(SrcVolumeName, VolumePathNames))
		{
			for (const auto& i: enum_substrings(VolumePathNames))
			{
				if (IsRootPath(i))
					return upper(i.front());
			}
		}

		return {};
	}

	string VolumeName;
	const os::fs::enum_drives Enumerator(os::fs::get_logical_drives());

	const auto ItemIterator = std::ranges::find_if(Enumerator, [&](const wchar_t i)
	{
		return os::fs::GetVolumeNameForVolumeMountPoint(os::fs::drive::get_win32nt_root_directory(i), VolumeName) && equal_icase(VolumeName, SrcVolumeName);
	});

	if (ItemIterator != Enumerator.cend())
		return *ItemIterator;

	return {};
}

static void ReplaceVolumeNameWithDriveLetter(string& Path)
{
	size_t DirectoryOffset;

	if (ParsePath(Path, &DirectoryOffset) != root_type::volume)
		return;

	const auto DriveLetter = get_volume_drive(Path);
	if (!DriveLetter)
		return;

	Path.replace(0, DirectoryOffset, os::fs::drive::get_root_directory(*DriveLetter));
}

/*
  Преобразует Src в полный РЕАЛЬНЫЙ путь с учетом reparse point.
  Note that Src can be partially non-existent.
*/
string ConvertNameToReal(string_view const Object)
{
	const auto PathPrefix = ExtractPathPrefix(Object);

	SCOPED_ACTION(elevation::suppress);

	// Получим сначала полный путь до объекта обычным способом
	const auto FullPath = ConvertNameToFull(Object);

	string Path = FullPath;
	os::fs::file File;

	while (!File.Open(Path, 0, os::fs::file_share_all, nullptr, OPEN_EXISTING))
	{
		if (IsRootPath(Path))
			break;

		Path = ExtractFilePath(Path);
	}

	if (!File)
		return FullPath;

	string FinalFilePath;
	const auto Result = File.GetFinalPathName(FinalFilePath);
	File.Close();

	if (!Result || FinalFilePath.empty())
		return FullPath;

	// append non-existent path part (if present)
	DeleteEndSlash(Path);

	if (FullPath.size() > Path.size() + 1)
		path::append(FinalFilePath, string_view(FullPath).substr(Path.size() + 1));

	ReplaceVolumeNameWithDriveLetter(FinalFilePath);

	// not needed or already there
	if (PathPrefix.empty() || HasPathPrefix(FinalFilePath))
		return FinalFilePath;

	if (PathPrefix.size() == 8) // \\?\UNC\...
	{
		// network -> network
		if (FinalFilePath.starts_with(L"\\\\"sv))
			return PathPrefix + string_view(FinalFilePath).substr(2);

		// network -> local
		return PathPrefix.substr(0, 2) + FinalFilePath;
	}

	// local -> network
	if (FinalFilePath.starts_with(L"\\\\"sv))
		return L"\\\\?\\UNC\\"sv + string_view(FinalFilePath).substr(2);

	// local -> local
	return PathPrefix + FinalFilePath;
}

static string ConvertName(string_view const Object, bool(*Mutator)(string_view, string&))
{
	string strDest;

	if (Mutator(Object, strDest))
		return strDest;

	strDest = Object;

	if (HasPathPrefix(Object) || !Mutator(nt_path(Object), strDest))
		return string(Object);

	switch (ParsePath(strDest))
	{
	case root_type::win32nt_drive_letter:
		strDest.erase(0, 4); // \\?\X:\path -> X:\path
		break;

	case root_type::unc_remote:
		strDest.erase(2, 6); // \\?\UNC\server -> \\server
		break;

	default:
		// should never happen
		break;
	}

	return strDest;
}

string ConvertNameToShort(string_view const Object)
{
	return ConvertName(Object, os::fs::GetShortPathName);
}

string ConvertNameToLong(string_view const Object)
{
	return ConvertName(Object, os::fs::GetLongPathName);
}

string ConvertNameToUNC(string_view const Object)
{
	auto strFileName = ConvertNameToFull(Object);
	// Посмотрим на тип файловой системы
	string strFileSystemName;
	// применяем WNetGetUniversalName для чего угодно, только не для Novell`а
	if (os::fs::GetVolumeInformation(GetPathRoot(strFileName), nullptr, nullptr, nullptr, nullptr, &strFileSystemName) && equal_icase(strFileSystemName, L"NWFS"sv) && strFileName.size() > 1 && strFileName[1] == L':')
	{
		// BugZ#449 - Неверная работа CtrlAltF с ресурсами Novell DS
		// Здесь, если не получилось получить UniversalName и если это
		// мапленный диск - получаем как для меню выбора дисков
		if (string strTemp; DriveLocalToRemoteName(true, strFileName, strTemp))
		{
			const auto SlashPos = FindSlash(strFileName);
			if (SlashPos != string::npos)
				path::append(strTemp, string_view(strFileName).substr(SlashPos + 1));

			strFileName = std::move(strTemp);
		}
	}
	else
	{
		DWORD uniSize = 1024;
		block_ptr<UNIVERSAL_NAME_INFO> uni(uniSize);
		switch (WNetGetUniversalName(strFileName.c_str(), UNIVERSAL_NAME_INFO_LEVEL, uni.data(), &uniSize))
		{
		case NO_ERROR:
			strFileName = uni->lpUniversalName;
			break;

		case ERROR_MORE_DATA:
			uni.reset(uniSize);
			if (WNetGetUniversalName(strFileName.c_str(), UNIVERSAL_NAME_INFO_LEVEL, uni.data(), &uniSize) == NO_ERROR)
				strFileName = uni->lpUniversalName;
			break;
		}
	}

	return ConvertNameToReal(strFileName);
}
#else
// TODO: ConvertNameToUNC is not ported, so using it is a linker error.

string ConvertNameToReal(string_view const Object)
{
	const auto FullPath = ConvertNameToFull(Object);

	// Object can be partially non-existent
	string_view Path = FullPath;
	os::fs::file File;

	while (!File.Open(Path, 0, os::fs::file_share_all, nullptr, OPEN_EXISTING))
	{
		if (!CutToParent(Path))
			return FullPath;
	}

	string FinalFilePath;
	if (!File.GetFinalPathName(FinalFilePath))
		return FullPath;

	// Append the non-existent part as is, including the trailing slash
	auto Tail = string_view(FullPath).substr(Path.size());
	Tail.remove_prefix(std::min(Tail.find_first_not_of(path::separator), Tail.size()));

	if (!Tail.empty())
	{
		AddEndSlash(FinalFilePath);
		FinalFilePath += Tail;
	}

	return FinalFilePath;
}

// There is only one name here. The result is the same as in Windows when the volume does not have short names.
string ConvertNameToShort(string_view const Object)
{
	return string(Object);
}

string ConvertNameToLong(string_view const Object)
{
	return string(Object);
}
#endif

// Косметические преобразования строки пути.
// CheckFullPath используется в FCTL_SET[ANOTHER]PANELDIR
void PrepareDiskPath(string &strPath, bool CheckFullPath)
{
#ifdef _WIN32
	if (strPath.size() <= 1 || (strPath[1] != L':' && (!path::is_separator(strPath[0]) || !path::is_separator(strPath[1]))))
		return;

	// elevation not required during cosmetic operation
	SCOPED_ACTION(elevation::suppress);

	path::inplace::normalize_separators(strPath);
	const auto DoubleSlash = strPath[1] == L'\\';
	remove_duplicates(strPath, L'\\');
	if(DoubleSlash)
	{
		strPath.insert(0, 1, L'\\');
	}

	if (CheckFullPath)
	{
		strPath = ConvertNameToFull(strPath);

		size_t DirOffset = 0;
		switch (ParsePath(strPath, &DirOffset))
		{
		case root_type::drive_letter:
			strPath[0] = upper(strPath[0]);
			break;

		case root_type::win32nt_drive_letter:
			strPath[4] = upper(strPath[4]);
			break;

		default:
			break;
		}

		const auto StartPos = DirOffset;

		if (StartPos >= strPath.size())
			return;

		string TmpStr;
		TmpStr.reserve(strPath.size());
		size_t LastPos = StartPos;
		const auto EndsWithSlash = path::is_separator(strPath.back());

		for (size_t i = StartPos; i <= strPath.size(); ++i)
		{
			if (!((i < strPath.size() && path::is_separator(strPath[i])) || (i == strPath.size() && !EndsWithSlash)))
				continue;

			os::fs::find_data fd;
			if (os::fs::get_find_data(string_view(strPath).substr(0, i), fd))
			{
				strPath.replace(LastPos, i - LastPos, fd.FileName);
				i += fd.FileName.size() - (i - LastPos);
			}

			if (i != strPath.size())
			{
				LastPos = i + 1;
			}
		}
	}
#else
	if (!IsAbsolutePath(strPath))
		return;

	// The names are case-sensitive, so there is nothing else to correct
	string Result;
	Result.reserve(strPath.size());

	for (const auto Char: strPath)
	{
		if (!path::is_separator(Char) || Result.empty() || !path::is_separator(Result.back()))
			Result += Char;
	}

	strPath = std::move(Result);

	if (CheckFullPath)
		strPath = ConvertNameToFull(strPath);
#endif
}

#if defined ENABLE_TESTS && !defined _WIN32

#include "testing.hpp"

#include <filesystem>

TEST_CASE("cvtname.posix")
{
	// Everything is created in TMPDIR and deleted at the end
	class test_directory
	{
	public:
		NONCOPYABLE(test_directory);

		test_directory():
			m_OldDirectory(os::fs::get_current_directory())
		{
			string Temp;
			REQUIRE(os::fs::GetTempPath(Temp));
			auto Native = os::fs::to_native(path::join(Temp, L"far_cvtname_test_XXXXXX"sv));
			REQUIRE(mkdtemp(Native.data()));
			m_Native = std::filesystem::canonical(Native);
		}

		~test_directory()
		{
			if (!m_OldDirectory.empty())
				os::fs::set_current_directory(m_OldDirectory);

			std::error_code Error;
			std::filesystem::remove_all(m_Native, Error);
		}

		string path() const { return os::fs::from_native(m_Native.native()); }

	private:
		string m_OldDirectory;
		std::filesystem::path m_Native;
	};

	test_directory const Dir;
	const auto Root = Dir.path();
	const auto in_root = [&](string_view const Name){ return Root + L'/' + Name; };

	// real/target/inner, other/link -> real/target
	for (const auto& i: { L"real"sv, L"real/target"sv, L"real/target/inner"sv, L"other"sv })
		REQUIRE(os::fs::create_directory(in_root(i)));

	REQUIRE(os::fs::CreateSymbolicLink(in_root(L"other/link"sv), in_root(L"real/target"sv), SYMBOLIC_LINK_FLAG_DIRECTORY));
	REQUIRE(os::fs::CreateSymbolicLink(in_root(L"other/dangling"sv), L"nowhere"sv, 0));

	for (const auto& i: { L"real/file"sv, L"other/a:b"sv, L"other/a\\..\\b"sv })
		REQUIRE(os::fs::file(in_root(i), GENERIC_WRITE, os::fs::file_share_all, nullptr, CREATE_NEW));

	REQUIRE(os::fs::set_current_directory(in_root(L"other"sv)));

	SECTION("full")
	{
		static const struct
		{
			string_view Input, Result;
		}
		Tests[]
		{
			{ L""sv,                       L"other/"sv },
			{ L"."sv,                      L"other/"sv },
			{ L"name"sv,                   L"other/name"sv },
			{ L"name/"sv,                  L"other/name/"sv },
			{ L"./name"sv,                 L"other/name"sv },
			{ L".//./name/.//x"sv,         L"other/name/x"sv },
			{ L"a:b"sv,                    L"other/a:b"sv },
			{ L"a\\..\\b"sv,               L"other/a\\..\\b"sv },
			{ L"C:\\name"sv,               L"other/C:\\name"sv },
			{ L"..name/...\\.."sv,         L"other/..name/...\\.."sv },

			// Real directories
			{ L"../real/file"sv,           L"real/file"sv },
			{ L"../real/target/.."sv,      L"real/"sv },
			{ L"../real/target/../file"sv, L"real/file"sv },
			{ L"../real/target/inner/../../file"sv, L"real/file"sv },

			// Links
			{ L"link/../file"sv,           L"other/link/../file"sv },
			{ L"link/.."sv,                L"other/link/.."sv },
			{ L"link/../../other"sv,       L"other/link/../../other"sv },
			{ L"link/inner/../../file"sv,  L"other/link/../file"sv },
			{ L"link/../target/../file"sv, L"other/link/../file"sv },
			{ L"link/."sv,                 L"other/link/"sv },

			// Invalid
			{ L"missing/../a:b"sv,         L"other/missing/../a:b"sv },
			{ L"a:b/../a:b"sv,             L"other/a:b/../a:b"sv },
			{ L"dangling/../a:b"sv,        L"other/dangling/../a:b"sv },
		};

		for (const auto& i: Tests)
		{
			CAPTURE(&i - Tests);
			const auto Result = ConvertNameToFull(i.Input);
			REQUIRE((Result == in_root(i.Result)));
			REQUIRE((ConvertNameToFull(Result) == Result));

			// An empty path is not valid
			if (i.Input.empty())
				continue;

			REQUIRE((nt_path(i.Input) == Result));

			// The system must agree that it is the same object
			struct stat Source, Destination;
			const auto SourceResult = lstat(os::fs::to_native(in_root(L"other/"sv) + i.Input).c_str(), &Source);
			REQUIRE(SourceResult == lstat(os::fs::to_native(Result).c_str(), &Destination));
			if (!SourceResult)
			{
				REQUIRE(Source.st_dev == Destination.st_dev);
				REQUIRE(Source.st_ino == Destination.st_ino);
			}
		}

		REQUIRE((ConvertNameToFull(L"/"sv) == L"/"sv));
		REQUIRE((ConvertNameToFull(L"//"sv) == L"/"sv));
		REQUIRE((ConvertNameToFull(L"/.."sv) == L"/"sv));
		REQUIRE((ConvertNameToFull(L"/../.././a"sv) == L"/a"sv));
		REQUIRE((ConvertNameToFull(L"//a//b"sv) == L"/a/b"sv));
	}

	SECTION("search permission")
	{
		REQUIRE(os::fs::create_directory(in_root(L"opaque"sv)));
		REQUIRE(os::fs::file(in_root(L"a"sv), GENERIC_WRITE, os::fs::file_share_all, nullptr, CREATE_NEW));

		const auto NativeOpaque = os::fs::to_native(in_root(L"opaque"sv));

		// Otherwise it cannot be deleted
		struct mode_guard
		{
			NONCOPYABLE(mode_guard);
			explicit mode_guard(const char* const Name): m_Name(Name) {}
			~mode_guard() { chmod(m_Name, 0700); }
			const char* m_Name;
		}
		const Guard(NativeOpaque.c_str());

		static const struct
		{
			string_view Input, Collapsed;
		}
		Tests[]
		{
			{ L"opaque/../a"sv,      L"a"sv },
			{ L"opaque/./../a"sv,    L"a"sv },
			{ L"opaque/.."sv,        L""sv },
			{ L"opaque/."sv,         L"opaque/"sv },
			{ L"opaque/./"sv,        L"opaque/"sv },
		};

		for (const mode_t Mode: { 0000, 0444, 0111, 0700 })
		{
			REQUIRE(chmod(NativeOpaque.c_str(), Mode) == 0);

			for (const auto& i: Tests)
			{
				CAPTURE(Mode, &i - Tests);

				const auto Source = in_root(i.Input);
				struct stat SourceStatus, ResultStatus;

				// Privileged users can search any directory, so ask the system rather than rely on the mode
				const auto IsFound = lstat(os::fs::to_native(Source).c_str(), &SourceStatus) == 0;
				if (!IsFound)
					REQUIRE(errno == EACCES);

				if (Mode & 0100)
					REQUIRE(IsFound);

				for (const auto& Result: { ConvertNameToFull(Source), ConvertNameToReal(Source) })
				{
					REQUIRE(os::fs::exists(Result) == IsFound);

					if (IsFound)
					{
						REQUIRE(lstat(os::fs::to_native(Result).c_str(), &ResultStatus) == 0);
						REQUIRE(SourceStatus.st_dev == ResultStatus.st_dev);
						REQUIRE(SourceStatus.st_ino == ResultStatus.st_ino);
					}
				}

				if (IsFound)
					REQUIRE((ConvertNameToFull(Source) == in_root(i.Collapsed)));
			}
		}
	}

	SECTION("real")
	{
		static const struct
		{
			string_view Input, Result;
		}
		Tests[]
		{
			{ L"."sv,                      L"other"sv },
			{ L"a:b"sv,                    L"other/a:b"sv },
			{ L"link"sv,                   L"real/target"sv },
			{ L"link/"sv,                  L"real/target"sv },
			{ L"link/inner"sv,             L"real/target/inner"sv },
			{ L"link/.."sv,                L"real"sv },
			{ L"link/../file"sv,           L"real/file"sv },
			{ L"link/missing"sv,           L"real/target/missing"sv },
			{ L"link/missing/x/"sv,        L"real/target/missing/x/"sv },
			{ L"link/../missing"sv,        L"real/missing"sv },
			{ L"missing/../a:b"sv,         L"other/missing/../a:b"sv },
			{ L"dangling"sv,               L"other/dangling"sv },
		};

		for (const auto& i: Tests)
		{
			CAPTURE(&i - Tests);
			REQUIRE((ConvertNameToReal(i.Input) == in_root(i.Result)));
		}

		REQUIRE((ConvertNameToReal(L"/"sv) == L"/"sv));
		REQUIRE((ConvertNameToReal(L"/far_test_missing/a"sv) == L"/far_test_missing/a"sv));
	}

	SECTION("disk path")
	{
		const auto prepare = [](string Path, bool const CheckFullPath)
		{
			PrepareDiskPath(Path, CheckFullPath);
			return Path;
		};

		REQUIRE((prepare(L"//a\\\\b///c:/"s, false) == L"/a\\\\b/c:/"sv));
		REQUIRE((prepare(L"/a/../b"s, false) == L"/a/../b"sv));
		REQUIRE((prepare(L"a//b"s, true) == L"a//b"sv));
		REQUIRE((prepare(in_root(L"real//target/.././file"sv), true) == in_root(L"real/file"sv)));
		REQUIRE((prepare(in_root(L"other/link/../file"sv), true) == in_root(L"other/link/../file"sv)));
	}

	SECTION("short and long")
	{
		REQUIRE((ConvertNameToShort(L"/a b/c.long extension"sv) == L"/a b/c.long extension"sv));
		REQUIRE((ConvertNameToLong(L"/PROGRA~1"sv) == L"/PROGRA~1"sv));
	}
}
#endif
