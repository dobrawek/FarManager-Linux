/*
TMPMIX.CPP

Temporary panel miscellaneous utility functions

*/

#include "plugin.hpp"

#include "TmpPanel.hpp"
#include "guid.hpp"

#include <enum_tokens.hpp>
#include <scope_exit.hpp>
#include <smart_ptr.hpp>
#include <string_utils.hpp>

#ifndef _WIN32
#include <posix/native_name.hpp>
#include <posix/mac_stat.hpp>

#include <fcntl.h>
#include <sys/stat.h>
#endif

const wchar_t* GetMsg(int MsgId)
{
	return(PsInfo.GetMsg(&MainGuid, MsgId));
}

std::pair<string_view, string_view> ParseParam(string_view Str)
{
	if (!Str.starts_with(L'|'))
		return {};

	auto Param = Str.substr(1);
	const auto ParamEnd = Param.find(L'|');
	if (ParamEnd == Param.npos)
		return {};

	const auto Tail = trim_left(Param.substr(ParamEnd + 1));
	Param.remove_suffix(Param.size() - ParamEnd);

	return { Param, Tail };
}

void GoToFile(const string& Target, bool AnotherPanel)
{
	const auto CleanTarget = unquote(trim(string_view(Target)));
	const string Name = FSF.PointToName(CleanTarget.c_str());
	const string Dir = CleanTarget.substr(0, CleanTarget.size() - Name.size());

	const auto PanelHandle = AnotherPanel? PANEL_PASSIVE : PANEL_ACTIVE;

	if (!Dir.empty())
	{
		FarPanelDirectory dirInfo = { sizeof(dirInfo), Dir.c_str() };
		PsInfo.PanelControl(PanelHandle, FCTL_SETPANELDIRECTORY, 0, &dirInfo);
	}

	PanelInfo PInfo{ sizeof(PanelInfo) };
	PsInfo.PanelControl(PanelHandle, FCTL_GETPANELINFO, 0, &PInfo);

	PanelRedrawInfo PRI{ sizeof(PanelRedrawInfo) };
	PRI.CurrentItem = PInfo.CurrentItem;
	PRI.TopPanelItem = PInfo.TopPanelItem;

	for (size_t J = 0; J < PInfo.ItemsNumber; J++)
	{
		const size_t Size = PsInfo.PanelControl(PanelHandle, FCTL_GETPANELITEM, J, {});
		const block_ptr<PluginPanelItem> ppi(Size);
		FarGetPluginPanelItem gpi{ sizeof(gpi), Size, ppi.data() };
		PsInfo.PanelControl(PanelHandle, FCTL_GETPANELITEM, J, &gpi);

#ifdef _WIN32
		if (!FSF.LStricmp(Name.c_str(), FSF.PointToName(ppi->FileName)))
#else
		if (Name == FSF.PointToName(ppi->FileName))
#endif
		{
			PRI.CurrentItem = J;
			PRI.TopPanelItem = J;
			break;
		}
	}

	PsInfo.PanelControl(PanelHandle, FCTL_REDRAWPANEL, 0, &PRI);
}

#ifdef _WIN32
void WFD2FFD(const WIN32_FIND_DATA& wfd, PluginPanelItem& ffd, string* NameData)
{
	ffd.FileAttributes = wfd.dwFileAttributes;
	ffd.CreationTime = wfd.ftCreationTime;
	ffd.LastAccessTime = wfd.ftLastAccessTime;
	ffd.LastWriteTime = wfd.ftLastWriteTime;
	ffd.FileSize = make_integer<unsigned long long>(wfd.nFileSizeLow, wfd.nFileSizeHigh);
	ffd.AllocationSize = 0;
	ffd.Reserved[0] = wfd.dwReserved0;
	ffd.Reserved[1] = wfd.dwReserved1;
	ffd.AlternateFileName = {};

	if (NameData)
	{
		*NameData = wfd.cFileName;
		ffd.FileName = NameData->c_str();
	}
}

static void ReplaceSlashToBackslash(string& Str)
{
	std::replace(ALL_RANGE(Str), L'/', L'\\');
}

string FormNtPath(string_view Path)
{
	if (Path.size() > 4 && Path[0] == L'\\' && Path[1] == L'\\')
	{
		if ((Path[2] == L'?' || Path[2] == L'.') && Path[3] == L'\\')
			return string(Path);

		string Str(Path.substr(2));
		ReplaceSlashToBackslash(Str);
		return L"\\\\?\\UNC\\"sv + Str;
	}

	string Str(Path);
	ReplaceSlashToBackslash(Str);
	return L"\\\\?\\"sv + Str;
}

string ExpandEnvStrs(const string_view Input)
{
	string Result(MAX_PATH, 0);
	const null_terminated_t C_Input(Input);

	for (;;)
	{
		const size_t Size = ExpandEnvironmentStrings(C_Input.c_str(), Result.data(), static_cast<DWORD>(Result.size()));
		if (!Size)
			return {};

		const auto CurrentSize = Result.size();
		Result.resize(Size - 1);
		if (Size - 1 <= CurrentSize)
			return Result;
	}
}

static string search_path(const string& Path, const string& Filename)
{
	for (string Result(MAX_PATH, 0);;)
	{
		const auto Size = SearchPath(Path.c_str(), Filename.c_str(), {}, static_cast<DWORD>(Result.size()), Result.data(), {});
		if (!Size)
			return {};

		const auto CurrentSize = Result.size();
		Result.resize(Size);
		if (Size <= CurrentSize)
			return Result;
	}
}

#else

string ExpandEnvStrs(const string_view Input)
{
	string Result;
	for (size_t Pos = 0; Pos < Input.size();)
	{
		if (Input[Pos] == L'%')
		{
			const auto End = Input.find(L'%', Pos + 1);
			if (End != Input.npos)
			{
				const auto Name = posix::to_native(Input.substr(Pos + 1, End - Pos - 1));
				if (const auto Value = std::getenv(Name.c_str()))
				{
					Result += posix::from_native(Value);
					Pos = End + 1;
					continue;
				}
			}
		}
		Result += Input[Pos++];
	}
	return Result;
}

static string search_path(string_view Directory, const string& Filename)
{
	string Path(Directory);
	if (!Path.empty() && Path.back() != PathSeparator)
		Path += PathSeparator;

	Path += Filename;
	const auto FullPath = GetFullPath(Path);
	struct stat Status;
	if (stat(posix::to_native(FullPath).c_str(), &Status) == 0 && S_ISREG(Status.st_mode))
		return FullPath;

	return {};
}

string FindListFile(const string& Filename)
{
	if (auto Result = search_path({}, Filename); !Result.empty())
		return Result;

	if (Filename.empty() || Filename.front() == PathSeparator)
		return {};

	const auto NamePtr = FSF.PointToName(PsInfo.ModuleName);
	if (auto Result = search_path({ PsInfo.ModuleName, NamePtr }, Filename); !Result.empty())
		return Result;

	for (const auto Variable: { "FARHOME", "PATH" })
	{
		if (const auto Value = std::getenv(Variable))
		{
			const auto Paths = posix::from_native(Value);
			for (const auto& Path: enum_tokens(Paths, L":"))
			{
				if (!Path.empty())
					if (auto Result = search_path(Path, Filename); !Result.empty())
						return Result;
			}
		}
	}
	return {};
}
#endif

#ifdef _WIN32
string FindListFile(const string& Filename)
{
	const auto FullPath = GetFullPath(Filename);
	const auto NtPath = FormNtPath(FullPath);

	if (GetFileAttributes(NtPath.c_str()) != INVALID_FILE_ATTRIBUTES)
		return FullPath;

	{
		const auto NamePtr = FSF.PointToName(PsInfo.ModuleName);
		const string Path(PsInfo.ModuleName, NamePtr - PsInfo.ModuleName);

		if (auto Result = search_path(Path, Filename); !Result.empty())
			return Result;
	}

	for (const auto& Path: enum_tokens_with_quotes(ExpandEnvStrs(L"%FARHOME%;%PATH%"sv), L";"sv))
	{
		if (Path.empty())
			continue;

		if (auto Result = search_path(string(Path), Filename); !Result.empty())
			return Result;
	}

	return {};
}

#endif

string GetFullPath(string_view Input)
{
	string Result(MAX_PATH, 0);

	for (const null_terminated_t C_Input(Input);;)
	{
		const size_t Size = FSF.ConvertPath(CPM_FULL, C_Input.c_str(), Result.data(), Result.size());
		if (!Size)
			return {};

		const auto CurrentSize = Result.size();
		Result.resize(Size - 1);
		if (Size - 1 <= CurrentSize)
			return Result;
	}
}

#ifdef _WIN32
bool IsTextUTF8(const char* Buffer, size_t Length)
{
	bool Ascii = true;
	size_t Octets = 0;
	size_t LastOctetsPos = 0;
	const size_t MaxCharSize = 4;

	for (size_t i = 0; i < Length; i++)
	{
		BYTE c = Buffer[i];

		if (c & 0x80)
			Ascii = false;

		if (Octets)
		{
			if ((c & 0xC0) != 0x80)
				return false;

			Octets--;
		}
		else
		{
			LastOctetsPos = i;

			if (c & 0x80)
			{
				while (c & 0x80)
				{
					c <<= 1;
					Octets++;
				}

				Octets--;

				if (!Octets)
					return false;
			}
		}
	}

	return (!Octets || Length - LastOctetsPos < MaxCharSize) && !Ascii;
}

static bool isDevice(const string_view Filename, const string_view DevicePrefix)
{
	if (Filename.size() <= DevicePrefix.size())
		return false;

	if (FSF.LStrnicmp(Filename.data(), DevicePrefix.data(), DevicePrefix.size()))
		return false;

	const auto Tail = Filename.substr(DevicePrefix.size());
	return std::ranges::all_of(Tail, std::iswdigit);
}

#else

#ifdef __APPLE__
static FILETIME file_time(const timespec& Time)
#else
static FILETIME file_time(const statx_timestamp& Time)
#endif
{
	constexpr int64_t Epoch = 11644473600;
	if (Time.tv_sec < -Epoch)
		return {};

	const auto Ticks = (static_cast<uint64_t>(Time.tv_sec) + Epoch) * 10000000 + Time.tv_nsec / 100;
	return { static_cast<DWORD>(Ticks), static_cast<DWORD>(Ticks >> 32) };
}

static bool get_file_info(const string& FullPath, PluginPanelItem& Item)
{
	const auto Path = posix::to_native(FullPath);
#ifdef __APPLE__
	posix::mac_file_status Status;
	if (posix::mac_read_status(AT_FDCWD, Path.c_str(), Status))
#else
	struct statx Status;
	if (statx(AT_FDCWD, Path.c_str(), AT_SYMLINK_NOFOLLOW, STATX_BASIC_STATS | STATX_BTIME, &Status) != 0)
#endif
		return false;

	const auto Mode = Status.stx_mode;
	uintptr_t Attributes{};
	if (S_ISLNK(Mode))
	{
		Attributes |= FILE_ATTRIBUTE_REPARSE_POINT;
		struct stat Target;
		if (stat(Path.c_str(), &Target) == 0 && S_ISDIR(Target.st_mode))
			Attributes |= FILE_ATTRIBUTE_DIRECTORY;
	}
	else
	{
		if (S_ISDIR(Mode))
			Attributes |= FILE_ATTRIBUTE_DIRECTORY;
		else if (!S_ISREG(Mode))
			Attributes |= FILE_ATTRIBUTE_DEVICE;

		if (!(Mode & (S_IWUSR | S_IWGRP | S_IWOTH)))
			Attributes |= FILE_ATTRIBUTE_READONLY;
	}

	const string_view Name = FSF.PointToName(FullPath.c_str());
	if (Name.starts_with(L'.') && Name != L"."sv && Name != L".."sv)
		Attributes |= FILE_ATTRIBUTE_HIDDEN;

	Item.FileAttributes = Attributes? Attributes : FILE_ATTRIBUTE_NORMAL;
#ifdef __APPLE__
	Item.CreationTime = file_time(Status.stx_btime);
#else
	Item.CreationTime = Status.stx_mask & STATX_BTIME? file_time(Status.stx_btime) : FILETIME{};
#endif
	Item.LastAccessTime = file_time(Status.stx_atime);
	Item.LastWriteTime = file_time(Status.stx_mtime);
	Item.ChangeTime = file_time(Status.stx_ctime);
	Item.FileSize = S_ISREG(Mode)? Status.stx_size : 0;
	Item.AllocationSize = S_ISREG(Mode)? Status.stx_blocks * 512 : 0;
	Item.AlternateFileName = {};
	return true;
}
#endif

bool GetFileInfoAndValidate(const string_view FilePath, PluginPanelItem& FindData, string& NameData, const bool Any)
{
#ifdef _WIN32
	const auto ExpFilePath = ExpandEnvStrs(FilePath);
#else
	// An existing panel item already holds a full native name. Do not expand
	// a literal %NAME% in it again when refreshing the panel.
	const auto ExpFilePath = FilePath.starts_with(PathSeparator)? string(FilePath) : ExpandEnvStrs(FilePath);
#endif
	const auto [ParamPart, FileNamePart] = ParseParam(ExpFilePath);
	const auto FileName = FileNamePart.empty()? ExpFilePath : FileNamePart;

	if (FileName.empty())
		return false;

	const auto FullPath = GetFullPath(FileName);
#ifdef _WIN32
	const auto NtPath = FormNtPath(FullPath);

	if (FileName.starts_with(L"\\\\.\\") && FSF.LIsAlpha(FileName[4]) && FileName[5] == L':' && FileName[6] == 0)
	{
		FindData.FileAttributes = FILE_ATTRIBUTE_ARCHIVE;
		NameData = FileName;
		FindData.FileName = NameData.c_str();
		return true;
	}

	if (isDevice(FileName, L"\\\\.\\PhysicalDrive"sv) || isDevice(FileName, L"\\\\.\\cdrom"sv))
	{
		FindData.FileAttributes = FILE_ATTRIBUTE_ARCHIVE;
		NameData = FileName;
		FindData.FileName = NameData.c_str();
		return true;
	}

	const auto Attr = GetFileAttributes(NtPath.c_str());

	if (Attr == INVALID_FILE_ATTRIBUTES)
	{
#else
	if (!get_file_info(FullPath, FindData))
	{
#endif
		if (!Any)
			return false;

		FindData.FileAttributes = FILE_ATTRIBUTE_ARCHIVE;
		NameData = FileName;
		FindData.FileName = NameData.c_str();
		return true;
	}

#ifdef _WIN32
	WIN32_FIND_DATA wfd{};
	const auto Find = FindFirstFile(NtPath.c_str(), &wfd);

	if (Find != INVALID_HANDLE_VALUE)
	{
		SCOPE_EXIT{ FindClose(Find); };

		WFD2FFD(wfd, FindData, {});
		NameData = FullPath;
		FindData.FileName = NameData.c_str();
		return true;
	}

	wfd.dwFileAttributes = Attr;
	const auto File = CreateFile(NtPath.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, {}, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_POSIX_SEMANTICS, {});
	if (File != INVALID_HANDLE_VALUE)
	{
		SCOPE_EXIT{ CloseHandle(File); };

		GetFileTime(File, &wfd.ftCreationTime, &wfd.ftLastAccessTime, &wfd.ftLastWriteTime);
		wfd.nFileSizeLow = GetFileSize(File, &wfd.nFileSizeHigh);
	}

	WFD2FFD(wfd, FindData, {});
#endif
	NameData = FullPath;
	FindData.FileName = NameData.c_str();
	return true;
}
