/*
dirmix.cpp

Misc functions for working with directories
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
#include "dirmix.hpp"

// Internal:
#include "cvtname.hpp"
#include "message.hpp"
#include "lang.hpp"
#include "flink.hpp"
#include "treelist.hpp"
#include "pathmix.hpp"
#include "interf.hpp"
#include "elevation.hpp"
#include "network.hpp"
#include "string_utils.hpp"

// Platform:
#include "platform.hpp"
#include "platform.env.hpp"
#include "platform.fs.hpp"

// Common:
#include "common/function_ref.hpp"

// External:
#include "format.hpp"

//----------------------------------------------------------------------------

#ifdef _WIN32
static auto make_curdir_name(wchar_t Drive)
{
	return far::format(L"={}:"sv, upper(Drive));
}

static auto env_get_current_dir(wchar_t Drive)
{
	return os::env::get(make_curdir_name(Drive));
}

static auto env_set_current_dir(wchar_t Drive, const string_view Value)
{
	return os::env::set(make_curdir_name(Drive), Value);
}

void set_drive_env_curdir(string_view const Directory)
{
	if (Directory.size() > 1 && Directory[1] == L':')
		env_set_current_dir(Directory[0], Directory);
}
#endif

// Everything except the console notification. Directory is valid only if the function succeeds.
static bool change_directory(string_view const NewDir, string& Directory)
{
	if (NewDir.empty())
		return false;

#ifdef _WIN32
	// если указана только буква диска, то путь возьмем из переменной
	if (NewDir.size() == 2 && NewDir[1] == L':')
	{
		Directory = env_get_current_dir(NewDir[0]);
		if (Directory.empty())
			Directory = NewDir;
	}
	else
#endif
	{
		Directory = ConvertNameToFull(NewDir);
	}

	AddEndSlash(Directory);
	path::inplace::normalize_separators(Directory);
	PrepareDiskPath(Directory, false); // resolving not needed, very slow

#ifdef _WIN32
	const auto PathType = ParsePath(Directory);

	const auto IsNetworkPath = PathType == root_type::remote || PathType == root_type::unc_remote;

	if (os::fs::set_current_directory(Directory))
	{
		set_drive_env_curdir(Directory);
		return true;
	}

	const auto LastError = GetLastError();
	if (LastError != ERROR_PATH_NOT_FOUND && LastError != ERROR_ACCESS_DENIED && LastError != ERROR_LOGON_FAILURE)
		return false;

	{
		SCOPED_ACTION(os::last_error_guard);

		const auto IsDrive = PathType == root_type::drive_letter || PathType == root_type::win32nt_drive_letter;
		const auto IsNetworkDrive = IsDrive && os::fs::drive::is_standard_letter(Directory[0]) && GetSavedNetworkDrives()[os::fs::drive::get_number(Directory[0])];

		if (!IsNetworkDrive && !IsNetworkPath)
			return false;
	}

	ConnectToNetworkResource(Directory);

	if (os::fs::set_current_directory(Directory))
	{
		set_drive_env_curdir(Directory);
		return true;
	}

	return false;
#else
	// There are no drives, and network resources are mounted by the system
	return os::fs::set_current_directory(Directory);
#endif
}

bool FarChDir(string_view const NewDir)
{
	string Directory;
	if (!change_directory(NewDir, Directory))
		return false;

	PropagateCurrentDirectory(Directory);
	return true;
}

/*
  Функция TestFolder возвращает одно состояний тестируемого каталога:

    TSTFLD_NOTEMPTY   (2) - не пусто
    TSTFLD_EMPTY      (1) - пусто
    TSTFLD_NOTFOUND   (0) - нет такого
    TSTFLD_NOTACCESS (-1) - нет доступа
    TSTFLD_ERROR     (-2) - ошибка (кривые параметры или не хватило памяти для выделения промежуточных буферов)
*/
int TestFolder(string_view const Path)
{
	if (Path.empty())
		return TSTFLD_ERROR;

	// первая проверка - че-нить считать можем?
	if (os::fs::is_not_empty_directory(Path))
		return TSTFLD_NOTEMPTY;

#ifdef _WIN32
	const auto ErrorState = os::last_error();
	const auto LastError = ErrorState.Win32Error;
	if (LastError == ERROR_FILE_NOT_FOUND || LastError == ERROR_NO_MORE_FILES)
		return TSTFLD_EMPTY;

	if (LastError == ERROR_PATH_NOT_FOUND)
		return TSTFLD_NOTFOUND;

	// собственно... не факт, что диск не читаем, т.к. на чистом диске в корне нету даже "."
	// поэтому посмотрим на Root
	const auto Root = GetPathRoot(Path);
	if (Root == Path)
	{
		// проверка атрибутов гарантировано скажет - это бага BugZ#743 или пустой корень диска.
		if (os::fs::exists(Root))
		{
			if (LastError == ERROR_ACCESS_DENIED)
				return TSTFLD_NOTACCESS;

			return TSTFLD_EMPTY;
		}
	}

	if (!os::fs::exists(Path))
	{
		return TSTFLD_NOTFOUND;
	}

	{
#ifdef _WIN32
		SCOPED_ACTION(elevation::suppress);
#endif
		if (os::fs::is_file(Path))
			return TSTFLD_ERROR;
	}
	return TSTFLD_NOTACCESS;
#else
	switch (errno)
	{
	case 0:
		// The directory has been read to the end
		return TSTFLD_EMPTY;

	case ENOENT:
		return TSTFLD_NOTFOUND;

	case EACCES:
	case EPERM:
		return TSTFLD_NOTACCESS;

	case ENOTDIR:
		// Either the object itself or something in the middle of the path
		return os::fs::exists(Path)? TSTFLD_ERROR : TSTFLD_NOTFOUND;

	default:
		return os::fs::exists(Path)? TSTFLD_NOTACCESS : TSTFLD_NOTFOUND;
	}
#endif
}

bool CutToExistingParent(string_view& Path)
{
	for (auto PathView = Path; ;)
	{
		if (!CutToParent(PathView))
			return false;

#ifdef _WIN32
		if (!os::fs::exists(PathView))
			continue;
#else
		// "file/name" is a valid path syntactically, but a file or a link to it cannot be a parent
		if (!os::fs::is_directory(PathView))
			continue;
#endif

		Path.remove_suffix(Path.size() - PathView.size());
		return true;
	}
}

bool CutToExistingParent(string& Path)
{
	string_view PathView = Path;
	if (!CutToExistingParent(PathView))
		return false;

	Path.resize(PathView.size());
	return true;
}

bool TryParentFolder(string& Path)
{
	const auto ErrorState = os::last_error();
	if (Message(MSG_WARNING, ErrorState,
		msg(lng::MError),
		{
			Path,
			msg(lng::MNeedNearPath)
		},
		{ lng::MHYes, lng::MHNo }) != message_result::first_button)
		return false;

	return CutToExistingParent(Path);
}

static bool create_path(string_view const InputPath, function_ref<void(string_view)> const OnCreated)
{
	const auto Path = ConvertNameToFull(InputPath);

	size_t DirOffset = 0;
	ParsePath(Path, &DirOffset);

	for (const auto i: std::views::iota(DirOffset, Path.size() + 1))
	{
		if (i != Path.size() && !path::is_separator(Path[i]))
			continue;

		const auto Part = string_view(Path).substr(0, i);

		if (os::fs::is_directory(Part))
			continue;

		if (!os::fs::create_directory(Part))
			return false;

		if (OnCreated)
			OnCreated(Part);
	}

	return true;
}

bool CreatePath(string_view const InputPath, bool const AddToTreeCache)
{
	if (AddToTreeCache)
		return create_path(InputPath, TreeList::AddTreeName);

	return create_path(InputPath, nullptr);
}

#if defined ENABLE_TESTS && !defined _WIN32

#include "testing.hpp"

#include <filesystem>

// FarChDir and CreatePath themselves need the console and the tree, which are not ported yet.
// change_directory and create_path are everything else they do.

namespace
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
			auto Native = os::fs::to_native(path::join(Temp, L"far_dirmix_test_XXXXXX"sv));
			REQUIRE(mkdtemp(Native.data()));
			m_Native = std::filesystem::canonical(Native);
			REQUIRE(os::fs::set_current_directory(path()));
		}

		~test_directory()
		{
			if (!m_OldDirectory.empty())
				os::fs::set_current_directory(m_OldDirectory, false);

			std::error_code Error;
			std::filesystem::remove_all(m_Native, Error);
		}

		string path() const { return os::fs::from_native(m_Native.native()); }
		string operator/(string_view const Name) const { return path() + L'/' + Name; }

	private:
		string m_OldDirectory;
		std::filesystem::path m_Native;
	};

	class mode_guard
	{
	public:
		NONCOPYABLE(mode_guard);

		mode_guard(string_view const Name, mode_t const Mode):
			m_Name(os::fs::to_native(Name))
		{
			REQUIRE(chmod(m_Name.c_str(), Mode) == 0);
		}

		// Otherwise it cannot be deleted
		~mode_guard() { chmod(m_Name.c_str(), 0700); }

	private:
		std::string m_Name;
	};

	class env_guard
	{
	public:
		NONCOPYABLE(env_guard);

		explicit env_guard(string_view const Name):
			m_Name(Name),
			m_Exists(os::env::get(Name, m_Value))
		{
		}

		~env_guard()
		{
			if (m_Exists)
				os::env::set(m_Name, m_Value);
			else
				os::env::del(m_Name);
		}

	private:
		string m_Name;
		string m_Value;
		bool m_Exists;
	};

	bool create_file(string_view const Name)
	{
		const os::fs::file File(Name, GENERIC_WRITE, os::fs::file_share_all, nullptr, CREATE_NEW);
		return File && File.Write("data", 4);
	}

	bool is_intact(string_view const Name)
	{
		char Buffer[8];
		size_t Read;
		const os::fs::file File(Name, GENERIC_READ, os::fs::file_share_all, nullptr, OPEN_EXISTING);
		return File && File.Read(Buffer, sizeof(Buffer), Read) && std::string_view(Buffer, Read) == "data"sv;
	}

	// Privileged users can access everything, so ask the system rather than rely on the mode
	bool can_access(string_view const Name, int const Access)
	{
		return faccessat(AT_FDCWD, os::fs::to_native(Name).c_str(), Access, AT_EACCESS) == 0;
	}

	constexpr string_view TestNames[]
	{
		L"name"sv,
		L"with space"sv,
		L" "sv,
		L"a:"sv,
		L"C:"sv,
		L":"sv,
		L"back\\slash"sv,
		L"*?"sv,
		L"..."sv,
		L"\x17C\xF3\x142\x107"sv,
		L"\x1F600"sv,
	};
}

TEST_CASE("dirmix.posix.change_directory")
{
	test_directory const Dir;
	const auto current = []{ return os::fs::get_current_directory(); };

	string ProcessDirectory;
	REQUIRE(os::fs::GetProcessRealCurrentDirectory(ProcessDirectory));

	string Result;

	SECTION("names")
	{
		for (const auto& i: TestNames)
		{
			CAPTURE(&i - TestNames);

			REQUIRE(os::fs::create_directory(Dir / i));

			REQUIRE(change_directory(i, Result));
			REQUIRE((Result == Dir / i + L'/'));
			REQUIRE((current() == Dir / i));

			REQUIRE(change_directory(L"."sv, Result));
			REQUIRE((current() == Dir / i));

			REQUIRE(change_directory(L".."sv, Result));
			REQUIRE((current() == Dir.path()));

			REQUIRE(change_directory(Dir / i + L"//"sv, Result));
			REQUIRE((Result == Dir / i + L'/'));
			REQUIRE((current() == Dir / i));

			REQUIRE(change_directory(L"./../"sv, Result));
			REQUIRE((current() == Dir.path()));
		}

		// Drive directories must not leak into the environment
		string Value;
		REQUIRE(!os::env::get(L"=C:"sv, Value));
	}

	SECTION("root")
	{
		for (const auto& i: { L"/"sv, L"//"sv, L"/."sv, L"/.."sv, L"/../.."sv })
		{
			REQUIRE(os::fs::set_current_directory(Dir.path()));
			REQUIRE(change_directory(i, Result));
			REQUIRE((Result == L"/"sv));
			REQUIRE((current() == L"/"sv));
		}

		REQUIRE(change_directory(L".."sv, Result));
		REQUIRE((current() == L"/"sv));
	}

	SECTION("links")
	{
		for (const auto& i: { L"real"sv, L"real/target"sv, L"real/target/inner"sv, L"other"sv })
			REQUIRE(os::fs::create_directory(Dir / i));

		REQUIRE(os::fs::CreateSymbolicLink(Dir / L"other/link"sv, L"../real/target"sv, SYMBOLIC_LINK_FLAG_DIRECTORY));
		REQUIRE(os::fs::CreateSymbolicLink(Dir / L"other/loop"sv, L"loop"sv, 0));
		REQUIRE(os::fs::CreateSymbolicLink(Dir / L"other/dangling"sv, L"missing"sv, 0));

		// The name of the link is preserved
		REQUIRE(change_directory(L"other/link"sv, Result));
		REQUIRE((current() == Dir / L"other/link"sv));
		REQUIRE(os::fs::is_directory(L"inner"sv));

		// The parent of the target, same as in the system
		REQUIRE(change_directory(L".."sv, Result));
		REQUIRE(os::fs::is_directory(L"target"sv));
		REQUIRE(!os::fs::exists(L"link"sv));

		REQUIRE(os::fs::set_current_directory(Dir / L"other"sv));

		REQUIRE(!change_directory(L"dangling"sv, Result));
		REQUIRE(errno == ENOENT);
		REQUIRE(!change_directory(L"loop"sv, Result));
		REQUIRE(errno == ELOOP);
		REQUIRE((current() == Dir / L"other"sv));

		// The current directory can disappear
		REQUIRE(change_directory(L"link"sv, Result));
		REQUIRE(change_directory(current(), Result));
		REQUIRE(unlink(os::fs::to_native(Dir / L"other/link"sv).c_str()) == 0);
		REQUIRE(!change_directory(current(), Result));
		REQUIRE(errno == ENOENT);
		REQUIRE((current() == Dir / L"other/link"sv));
	}

	SECTION("failures")
	{
		REQUIRE(create_file(Dir / L"file"sv));

		static const struct
		{
			string_view Name;
			int Error;
		}
		Tests[]
		{
			{ L"missing"sv,      ENOENT },
			{ L"missing/.."sv,   ENOENT },
			{ L"missing/."sv,    ENOENT },
			{ L"file"sv,         ENOTDIR },
			{ L"file/"sv,        ENOTDIR },
			{ L"file/.."sv,      ENOTDIR },
			{ L"file/missing"sv, ENOTDIR },
			{ L"D:"sv,           ENOENT },
			{ L"\\\\"sv,         ENOENT },
			{ L"a\0b"sv,         ENOENT },
		};

		for (const auto& i: Tests)
		{
			CAPTURE(&i - Tests);
			errno = 0;
			REQUIRE(!change_directory(i.Name, Result));
			REQUIRE(errno == i.Error);
			REQUIRE((current() == Dir.path()));
		}

		REQUIRE(!change_directory({}, Result));
		REQUIRE((current() == Dir.path()));
		REQUIRE(is_intact(Dir / L"file"sv));
	}

	SECTION("no access")
	{
		const auto Closed = Dir / L"closed"sv;
		REQUIRE(os::fs::create_directory(Closed));
		REQUIRE(os::fs::create_directory(Closed + L"/inner"sv));

		for (const mode_t Mode: { 0000, 0111, 0444, 0555 })
		{
			CAPTURE(Mode);
			mode_guard const Guard(Closed, Mode);

			for (const auto& i: { Closed, Closed + L"/inner"sv })
			{
				const auto Expected = can_access(i, R_OK | X_OK);

				REQUIRE(os::fs::set_current_directory(Dir.path()));
				errno = 0;
				REQUIRE(change_directory(i, Result) == Expected);

				if (!Expected)
					REQUIRE(errno == EACCES);

				REQUIRE((current() == (Expected? i : Dir.path())));
			}
		}
	}

	// It is logical, the process directory must stay the same
	string NewProcessDirectory;
	REQUIRE(os::fs::GetProcessRealCurrentDirectory(NewProcessDirectory));
	REQUIRE((NewProcessDirectory == ProcessDirectory));
}

TEST_CASE("dirmix.posix.test_folder")
{
	test_directory const Dir;

	for (const auto& i: TestNames)
	{
		CAPTURE(&i - TestNames);

		REQUIRE(TestFolder(Dir / i) == TSTFLD_NOTFOUND);
		REQUIRE(os::fs::create_directory(Dir / i));
		REQUIRE(TestFolder(Dir / i) == TSTFLD_EMPTY);
		REQUIRE(TestFolder(i) == TSTFLD_EMPTY);
		REQUIRE(TestFolder(Dir / i + L'/') == TSTFLD_EMPTY);
		REQUIRE(create_file(Dir / i + L"/.hidden"sv));
		REQUIRE(TestFolder(Dir / i) == TSTFLD_NOTEMPTY);
		REQUIRE(TestFolder(i) == TSTFLD_NOTEMPTY);
	}

	REQUIRE(create_file(Dir / L"file"sv));
	REQUIRE(os::fs::create_directory(Dir / L"empty"sv));
	REQUIRE(os::fs::CreateSymbolicLink(Dir / L"empty_link"sv, L"empty"sv, SYMBOLIC_LINK_FLAG_DIRECTORY));
	REQUIRE(os::fs::CreateSymbolicLink(Dir / L"name_link"sv, L"name"sv, SYMBOLIC_LINK_FLAG_DIRECTORY));
	REQUIRE(os::fs::CreateSymbolicLink(Dir / L"file_link"sv, L"file"sv, 0));
	REQUIRE(os::fs::CreateSymbolicLink(Dir / L"dangling"sv, L"missing"sv, 0));
	REQUIRE(os::fs::CreateSymbolicLink(Dir / L"loop"sv, L"loop"sv, 0));

	static const struct
	{
		string_view Name;
		int Result;
	}
	Tests[]
	{
		{ L""sv,             TSTFLD_ERROR },
		{ L"/"sv,            TSTFLD_NOTEMPTY },
		{ L"."sv,            TSTFLD_NOTEMPTY },
		{ L".."sv,           TSTFLD_NOTEMPTY },
		{ L"empty/."sv,      TSTFLD_EMPTY },
		{ L"empty/.."sv,     TSTFLD_NOTEMPTY },
		{ L"empty_link"sv,   TSTFLD_EMPTY },
		{ L"name_link"sv,    TSTFLD_NOTEMPTY },
		{ L"file"sv,         TSTFLD_ERROR },
		{ L"file_link"sv,    TSTFLD_ERROR },
		{ L"file/missing"sv, TSTFLD_NOTFOUND },
		{ L"dangling"sv,     TSTFLD_NOTFOUND },
		{ L"missing/.."sv,   TSTFLD_NOTFOUND },
		{ L"loop"sv,         TSTFLD_NOTACCESS },
	};

	for (const auto& i: Tests)
	{
		CAPTURE(&i - Tests);
		REQUIRE(TestFolder(i.Name) == i.Result);
	}

	{
		const auto Closed = Dir / L"closed"sv;
		REQUIRE(os::fs::create_directory(Closed));
		REQUIRE(os::fs::create_directory(Closed + L"/inner"sv));

		for (const mode_t Mode: { 0000, 0111, 0444, 0555 })
		{
			CAPTURE(Mode);
			mode_guard const Guard(Closed, Mode);

			REQUIRE(TestFolder(Closed) == (can_access(Closed, R_OK)? TSTFLD_NOTEMPTY : TSTFLD_NOTACCESS));
			REQUIRE(TestFolder(Closed + L"/inner"sv) == (can_access(Closed, X_OK)? TSTFLD_EMPTY : TSTFLD_NOTACCESS));
		}
	}

	REQUIRE(is_intact(Dir / L"file"sv));
	REQUIRE((os::fs::get_current_directory() == Dir.path()));
}

TEST_CASE("dirmix.posix.existing_parent")
{
	test_directory const Dir;
	REQUIRE(os::fs::create_directory(Dir / L"a"sv));
	REQUIRE(create_file(Dir / L"a/file"sv));

	const auto cut = [](string Path)
	{
		REQUIRE(CutToExistingParent(Path));
		return Path;
	};

	REQUIRE((cut(Dir / L"a/b/c/d"sv) == Dir / L"a"sv));
	REQUIRE((cut(Dir / L"a/b//"sv) == Dir / L"a"sv));
	REQUIRE((cut(Dir / L"a"sv) == Dir.path()));
	REQUIRE((cut(L"/far_test_missing/a"s) == L"/"sv));

	// Only a directory can be a parent
	REQUIRE(os::fs::create_directory(Dir / L"a/dir"sv));
	REQUIRE(os::fs::CreateSymbolicLink(Dir / L"a/file_link"sv, L"file"sv, 0));
	REQUIRE(os::fs::CreateSymbolicLink(Dir / L"a/dangling"sv, L"missing"sv, 0));
	REQUIRE(os::fs::CreateSymbolicLink(Dir / L"a/dir_link"sv, L"dir"sv, SYMBOLIC_LINK_FLAG_DIRECTORY));

	for (const auto& i: { L"a/file/wanted"sv, L"a/file/b/wanted"sv, L"a/file_link/wanted"sv, L"a/dangling/wanted"sv })
		REQUIRE((cut(Dir / i) == Dir / L"a"sv));

	REQUIRE((cut(Dir / L"a/dir_link/wanted"sv) == Dir / L"a/dir_link"sv));

	for (const auto& i: { L""sv, L"/"sv, L"far_test_missing"sv })
	{
		string Path(i);
		REQUIRE(!CutToExistingParent(Path));
		REQUIRE((Path == i));
	}
}

TEST_CASE("dirmix.posix.create_path")
{
	test_directory const Dir;
	const auto create = [](string_view const Path){ return create_path(Path, nullptr); };

	SECTION("names")
	{
		for (const auto& i: TestNames)
		{
			CAPTURE(&i - TestNames);

			const auto Path = string(i) + L"/inner/"sv + i;
			REQUIRE(create(Path));
			REQUIRE(os::fs::is_directory(Dir / Path));

			// Again, and the existing content must survive
			REQUIRE(create_file(Dir / Path + L"/file"sv));
			REQUIRE(create(Dir / Path));
			REQUIRE(create(Dir / Path + L'/'));
			REQUIRE(is_intact(Dir / Path + L"/file"sv));
		}
	}

	SECTION("existing")
	{
		for (const auto& i: { L"/"sv, L"."sv, L".."sv, L"./"sv })
			REQUIRE(create(i));

		// The same as in Windows: an empty path is the current directory
		REQUIRE(create({}));
		REQUIRE(TestFolder(Dir.path()) == TSTFLD_EMPTY);
	}

	SECTION("dots and slashes")
	{
		REQUIRE(create(L"./a//b/./c///"sv));
		REQUIRE(os::fs::is_directory(Dir / L"a/b/c"sv));

		REQUIRE(create(L"a/b/../d"sv));
		REQUIRE(os::fs::is_directory(Dir / L"a/d"sv));
		REQUIRE(!os::fs::exists(Dir / L"a/b/d"sv));
	}

	SECTION("links")
	{
		REQUIRE(os::fs::create_directory(Dir / L"real"sv));
		REQUIRE(os::fs::CreateSymbolicLink(Dir / L"link"sv, L"real"sv, SYMBOLIC_LINK_FLAG_DIRECTORY));
		REQUIRE(os::fs::CreateSymbolicLink(Dir / L"dangling"sv, L"missing"sv, 0));

		REQUIRE(create(L"link"sv));
		REQUIRE(create(L"link/a/b"sv));
		REQUIRE(os::fs::is_directory(Dir / L"real/a/b"sv));

		for (const auto& i: { L"dangling"sv, L"dangling/a"sv })
		{
			REQUIRE(!create(i));
			REQUIRE(errno == EEXIST);
		}
		REQUIRE(!os::fs::exists(Dir / L"missing"sv));
	}

	SECTION("collisions")
	{
		REQUIRE(create_file(Dir / L"file"sv));

		for (const auto& i: { L"file"sv, L"file/a"sv, L"file/a/b"sv })
		{
			REQUIRE(!create(i));
			REQUIRE(errno == EEXIST);
		}

		REQUIRE(is_intact(Dir / L"file"sv));
	}

	SECTION("no access")
	{
		for (const mode_t Mode: { 0000, 0444, 0555 })
		{
			CAPTURE(Mode);

			const auto Closed = Dir / L"closed"sv + static_cast<wchar_t>(L'0' + Mode % 8);
			REQUIRE(os::fs::create_directory(Closed));

			bool Expected;
			{
				mode_guard const Guard(Closed, Mode);
				Expected = can_access(Closed, W_OK | X_OK);
				errno = 0;
				REQUIRE(create(Closed + L"/a/b"sv) == Expected);

				if (!Expected)
					REQUIRE(errno == EACCES);
			}

			REQUIRE(os::fs::exists(Closed + L"/a"sv) == Expected);
			REQUIRE(os::fs::is_directory(Closed + L"/a/b"sv) == Expected);
		}
	}

	REQUIRE((os::fs::get_current_directory() == Dir.path()));
}

TEST_CASE("dirmix.posix.case")
{
	test_directory const Dir;

	const auto Upper = Dir / L"A"sv, Lower = Dir / L"a"sv;
	REQUIRE(os::fs::create_directory(Upper));
	REQUIRE(create_file(Upper + L"/file"sv));
	REQUIRE(os::fs::create_directory(Lower));

	REQUIRE(equal_paths(Upper, Upper));
	REQUIRE(!equal_paths(Upper, Lower));

	// The current directory must follow the case
	string Result;
	for (const auto& i: { Upper, Lower, Upper })
	{
		REQUIRE(change_directory(i, Result));
		REQUIRE(equal_paths(os::fs::get_current_directory(), i));
		REQUIRE(os::fs::exists(L"file"sv) == equal_paths(i, Upper));
	}

	REQUIRE(change_directory(Dir.path(), Result));

	// Two different profiles, the same steps as in InitProfile
	const auto Profile = Upper + L"/Profile"sv, LocalProfile = Lower + L"/Profile"sv;
	REQUIRE(create_path(Profile + L"/PluginsData"sv, nullptr));
	REQUIRE(!os::fs::exists(LocalProfile));

	const auto SingleProfile = equal_paths(Profile, LocalProfile);
	REQUIRE(!SingleProfile);
	REQUIRE(create_path(LocalProfile + L"/PluginsData"sv, nullptr));

	for (const auto& i: { Profile, LocalProfile })
	{
		REQUIRE(os::fs::is_directory(i + L"/PluginsData"sv));
		REQUIRE(os::fs::can_create_file_in(i));
	}
}

TEST_CASE("dirmix.posix.profile")
{
	test_directory const Dir;

	env_guard const
		HomeGuard(L"HOME"sv),
		ConfigGuard(L"XDG_CONFIG_HOME"sv),
		StateGuard(L"XDG_STATE_HOME"sv);

	static const struct
	{
		string_view Variable, HomeSubdirectory;
	}
	Tests[]
	{
		{ L"XDG_CONFIG_HOME"sv, L".config"sv },
		{ L"XDG_STATE_HOME"sv,  L".local/state"sv },
	};

	const auto Home = Dir / L"home \x105"sv;
	REQUIRE(os::env::set(L"HOME"sv, Home));

	for (const auto& i: Tests)
	{
		CAPTURE(&i - Tests);

		// The same steps as in InitProfile
		const auto verify = [&](string_view const Expected)
		{
			const auto Directory = os::env::get_xdg_directory(i.Variable, i.HomeSubdirectory);
			REQUIRE((Directory == Expected));

			const auto Profile = path::join(Directory, L"Far Manager"sv, L"Profile"sv);
			REQUIRE(!os::fs::exists(Profile));

			// The first start and the next one
			for (const auto Repeat: { false, true })
			{
				CAPTURE(Repeat);
				REQUIRE(create_path(path::join(Profile, L"PluginsData"sv), nullptr));
				REQUIRE(os::fs::is_directory(Profile + L"/PluginsData"sv));
				REQUIRE(os::fs::can_create_file_in(Profile));
			}
		};

		REQUIRE(os::env::set(i.Variable, Dir / i.Variable));
		verify(Dir / i.Variable);

		// Relative paths must be ignored
		REQUIRE(os::env::set(i.Variable, L"relative"sv));
		verify(Home + L'/' + i.HomeSubdirectory);
		REQUIRE(!os::fs::exists(Dir / L"relative"sv));

		REQUIRE(os::env::set(i.Variable, {}));
		REQUIRE((os::env::get_xdg_directory(i.Variable, i.HomeSubdirectory) == Home + L'/' + i.HomeSubdirectory));

		REQUIRE(os::env::del(i.Variable));
		REQUIRE((os::env::get_xdg_directory(i.Variable, i.HomeSubdirectory) == Home + L'/' + i.HomeSubdirectory));
	}
}
#endif
