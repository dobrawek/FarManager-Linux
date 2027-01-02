/*
network.cpp

misc network functions
*/
/*
Copyright © 2009 Far Group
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
#include "network.hpp"

// Internal:
#include "lang.hpp"
#include "message.hpp"
#include "stddlg.hpp"
#include "pathmix.hpp"
#include "cvtname.hpp"
#include "strmix.hpp"

// Platform:
#include "platform.hpp"
#include "platform.fs.hpp"
#ifdef _WIN32
#include "platform.reg.hpp"
#endif

// Common:
#include "common.hpp"
#include "common/scope_exit.hpp"

// External:

//----------------------------------------------------------------------------

#ifdef _WIN32
static auto registry_path(wchar_t const DriveLetter)
{
	return concat(L"Network\\"sv, DriveLetter);
}

static string GetStoredUserName(wchar_t Drive)
{
	//Тут может быть надо заюзать WNetGetUser
	if (const auto Value = os::reg::key::current_user.get_string(registry_path(Drive), L"UserName"sv))
		return *Value;

	return {};
}

bool is_persistent_connection(wchar_t const DriveLetter)
{
	return os::reg::key::current_user.open(registry_path(DriveLetter), KEY_QUERY_VALUE).has_value();
}

os::fs::drives_set GetSavedNetworkDrives()
{
	HANDLE hEnum;
	if (WNetOpenEnum(RESOURCE_REMEMBERED, RESOURCETYPE_DISK, 0, nullptr, &hEnum) != NO_ERROR)
		return 0;

	SCOPE_EXIT{ WNetCloseEnum(hEnum); };

	os::fs::drives_set Drives;

	block_ptr<NETRESOURCE> Buffer(16 * 1024);

	for (;;)
	{
		DWORD Count = -1;
		auto BufferSize = static_cast<DWORD>(Buffer.size());
		const auto Result = WNetEnumResource(hEnum, &Count, Buffer.data(), &BufferSize);

		if (Result == ERROR_MORE_DATA)
		{
			Buffer.reset(BufferSize);
			continue;
		}

		if (Result != NO_ERROR || !Count)
			break;

		for (const auto& i: std::span(Buffer.data(), Count))
		{
			const auto Name = i.lpLocalName;
			if (os::fs::drive::is_standard_letter(Name[0]) && Name[1] == L':')
			{
				Drives.set(os::fs::drive::get_number(Name[0]));
			}
		}
	}

	return Drives;
}

bool ConnectToNetworkResource(string_view const NewDir)
{
	string LocalName, RemoteName;

	const auto IsDrive = ParsePath(NewDir) == root_type::drive_letter;
	if (IsDrive)
	{
		LocalName = NewDir.substr(0, 2);
		// TODO: check result
		DriveLocalToRemoteName(false, NewDir, RemoteName);
	}
	else
	{
		LocalName = NewDir;
		RemoteName = NewDir;
		DeleteEndSlash(RemoteName);
	}

	auto UserName = IsDrive? GetStoredUserName(NewDir[0]) : L""s;

	NETRESOURCE netResource{};
	netResource.dwType = RESOURCETYPE_DISK;
	netResource.lpLocalName = IsDrive? UNSAFE_CSTR(LocalName) : nullptr;
	netResource.lpRemoteName = UNSAFE_CSTR(RemoteName);
	netResource.lpProvider = nullptr;

	if (const auto Result = WNetAddConnection2(&netResource, nullptr, EmptyToNull(UserName), 0); Result == NO_ERROR ||
		(Result == ERROR_SESSION_CREDENTIAL_CONFLICT && WNetAddConnection2(&netResource, nullptr, nullptr, 0) == NO_ERROR))
	{
		return true;
	}

	string Password;

	for (;;)
	{
		if (!GetNameAndPassword(RemoteName, UserName, Password, {}, GNP_USELAST))
			return false;

		if (const auto Result = WNetAddConnection2(&netResource, Password.c_str(), EmptyToNull(UserName), 0); Result == NO_ERROR)
			return true;
		else if (Result != ERROR_ACCESS_DENIED && Result != ERROR_INVALID_PASSWORD && Result != ERROR_LOGON_FAILURE)
		{
			Message(MSG_WARNING, os::last_error(),
				msg(lng::MError),
				{
					string(NewDir)
				},
				{ lng::MOk });
			return false;
		}
	}
}

#endif

// In POSIX there are no network paths, so the result is always empty. The source of a mount, e.g. "server:/export",
// is not a replacement: the callers pass the name to the system to find the owners of the files, and there all of them are local.
string ExtractComputerName(const string_view CurDir, string* const strTail)
{
	if (strTail)
		strTail->clear();

	string strNetDir;

	const auto PathType = ParsePath(CurDir);

	if (PathType == root_type::remote || PathType == root_type::unc_remote)
	{
		strNetDir = CurDir;
	}
#ifdef _WIN32
	else if (PathType == root_type::drive_letter || PathType == root_type::win32nt_drive_letter)
	{
		if (!os::WNetGetConnection(CurDir.substr(PathType == root_type::drive_letter? 0 : L"\\\\?\\"sv.size(), L"C:"sv.size()), strNetDir))
			return {};
	}
#endif

	if (strNetDir.empty())
		return {};

	const auto NetDirPathType = ParsePath(strNetDir);
	if (NetDirPathType != root_type::remote && NetDirPathType != root_type::unc_remote)
		return {};

	auto Result = strNetDir.substr(NetDirPathType == root_type::remote? L"\\\\"sv.size() : L"\\\\?\\UNC\\"sv.size());
	const auto pos = FindSlash(Result);
	if (pos == string::npos)
		return {};

	if (strTail)
		strTail->assign(Result, pos + 1);

	Result.resize(pos);

	return Result;
}

#ifdef _WIN32
bool DriveLocalToRemoteName(bool const DetectNetworkDrive, string_view const LocalPath, string &strDest)
{
	const auto PathType = ParsePath(LocalPath);
	if (PathType != root_type::drive_letter && PathType != root_type::win32nt_drive_letter)
		return false;

	if (DetectNetworkDrive && os::fs::drive::get_type(LocalPath) != DRIVE_REMOTE)
		return false;

	string strRemoteName;
	if (!os::WNetGetConnection(LocalPath.substr(PathType == root_type::drive_letter ? 0 : L"\\\\?\\"sv.size(), L"C:"sv.size()), strRemoteName))
		return false;

	strDest = strRemoteName;
	return true;
}
#else
// Mount sources can be opaque strings, including URLs with credentials.
// Only expose the familiar host:/export and //host/share forms.
static bool remote_name(os::fs::mount const& Mount, string& Dest)
{
	const string_view Source = Mount.Source;
	if (Source.find_first_of(L"@?#=%;,\\\r\n\t") != Source.npos)
		return false;

	string_view Host, Share;
	if (any_of(Mount.FileSystem, L"cifs"sv, L"smb3"sv, L"smbfs"sv) && Source.starts_with(L"//"sv))
	{
		const auto Slash = Source.find(L'/', 2);
		if (Slash == Source.npos || Slash + 1 == Source.size())
			return false;
		Host = Source.substr(2, Slash - 2);
		Share = Source.substr(Slash + 1);
	}
	else if (any_of(Mount.FileSystem, L"nfs"sv, L"nfs4"sv))
	{
		const auto Separator = Source.find(L":/"sv);
		if (Separator == Source.npos)
			return false;
		Host = Source.substr(0, Separator);
		Share = Source.substr(Separator + 2);
	}
	else
		return false;

	if (Host.empty() || Host.find_first_of(L":/ ") != Host.npos || Share.contains(L':') || Share.starts_with(L'/') ||
		std::ranges::any_of(Source, [](wchar_t Char){ return Char < L' ' || Char == 0x7f; }))
		return false;

	Dest = Source;
	return true;
}

bool DriveLocalToRemoteName(bool const DetectNetworkDrive, string_view const LocalPath, string& Dest)
{
	std::vector<os::fs::mount> Mounts;
	if (!os::fs::get_mounts(Mounts))
		return false;

	const auto Mount = os::fs::find_mount(Mounts, ConvertNameToReal(LocalPath));
	return Mount && (!DetectNetworkDrive || os::fs::drive::get_type(*Mount) == DRIVE_REMOTE) && remote_name(*Mount, Dest);
}
#endif

#ifdef ENABLE_TESTS

#include "testing.hpp"

#ifndef _WIN32
TEST_CASE("network.posix.remote_name")
{
	os::fs::mount Mount;
	Mount.FileSystem = L"nfs4";
	Mount.Source = L"server:/export";
	string Name;
	REQUIRE(remote_name(Mount, Name));
	REQUIRE(Name == Mount.Source);
	Mount.FileSystem = L"cifs";
	Mount.Source = L"//server/share";
	REQUIRE(remote_name(Mount, Name));
	REQUIRE(Name == Mount.Source);

	for (const auto Source: { L"//user:password@server/share", L"//server/share?password=value", L"//server/share,pass=secret", L"//server:password/share" })
	{
		Mount.Source = Source;
		REQUIRE_FALSE(remote_name(Mount, Name));
		REQUIRE(Name == L"//server/share");
	}
	Mount.FileSystem = L"fuse.sshfs";
	Mount.Source = L"user@host:/path";
	REQUIRE_FALSE(remote_name(Mount, Name));
}
#endif

TEST_CASE("network.ExtractComputerName")
{
	static const struct
	{
		string_view Path, Name, Tail;
	}
	Tests[]
	{
		{ {} },
		{ L"dir"sv },
#ifdef _WIN32
		{ L"\\\\server\\share"sv,               L"server"sv, L"share"sv },
		{ L"\\\\server\\share\\dir"sv,          L"server"sv, L"share\\dir"sv },
		{ L"\\\\?\\UNC\\server\\share\\dir"sv,  L"server"sv, L"share\\dir"sv },
#else
		{ L"/"sv },
		{ L"/mnt/server/dir"sv },
		{ L"//server/share/dir"sv },
		{ L"server:/export"sv },
		{ L"\\\\server\\share\\dir"sv },
		{ L"\\\\?\\UNC\\server\\share\\dir"sv },
		{ L"/mnt/\\\\server\\share"sv },
		{ L"C:\\dir"sv },
#endif
	};

	for (const auto& i: Tests)
	{
		CAPTURE(&i - Tests);

		auto Tail = L"old"s;
		REQUIRE(ExtractComputerName(i.Path, &Tail) == i.Name);
		REQUIRE(Tail == i.Tail);
		REQUIRE(ExtractComputerName(i.Path) == i.Name);
	}
}
#endif
