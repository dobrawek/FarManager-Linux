#ifndef NETWORK_POSIX_HPP_0B9C7C55_5C0E_4C63_9D0E_6A4B0C1F9A27
#define NETWORK_POSIX_HPP_0B9C7C55_5C0E_4C63_9D0E_6A4B0C1F9A27
#pragma once

/*
The native backend of the network browser: network file systems that are already mounted by the system.

Everything comes from the local mount table. Nothing here scans the network, resolves names, connects or authenticates.
A mount is touched only by is_readable and unmount, i.e. when the user opens or disconnects it.

A share is represented as //server/share, whatever the file system is. Mount sources can contain credentials and arbitrary text,
so only well-known forms are parsed, user names are dropped, and everything else is shown as //type/mount/point.
*/

#ifdef _WIN32
#error This file is not for Windows
#endif

#include <posix/native_name.hpp>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <dirent.h>
#include <fcntl.h>
#include <sys/mount.h>
#include <unistd.h>

#ifdef __APPLE__
#include <sys/param.h>
#else
#include <mntent.h>
#include <spawn.h>
#include <sys/wait.h>
#endif

// The same values as in <winnetwk.h>. They are only used inside of the plugin.
#define RESOURCE_CONNECTED  1
#define RESOURCE_GLOBALNET  2
#define RESOURCE_REMEMBERED 3

#define RESOURCETYPE_ANY   0
#define RESOURCETYPE_DISK  1
#define RESOURCETYPE_PRINT 2

#define RESOURCEDISPLAYTYPE_DOMAIN  1
#define RESOURCEDISPLAYTYPE_SERVER  2
#define RESOURCEDISPLAYTYPE_SHARE   3
#define RESOURCEDISPLAYTYPE_NETWORK 6

#define RESOURCEUSAGE_CONTAINER 2

#define _wcsdup wcsdup

namespace network_posix
{
	struct location
	{
		std::wstring Server;
		std::wstring Share; // Can be empty only in what the user enters

		std::wstring name() const
		{
			return L"//" + Server + (Share.empty()? L"" : L"/" + Share);
		}
	};

	struct share: location
	{
		std::wstring Path; // The mount point
		std::wstring Type;
		bool ReadOnly{};

		bool hidden() const { return Share.ends_with(L'$'); }
		std::wstring description() const { return ReadOnly? Type + L", ro" : Type; }
	};

	// An entry of the mount table
	struct entry
	{
		std::string Source;
		std::string Path;
		std::string Type;
		bool ReadOnly{};
		bool Remote{}; // The system says so
	};

	// Host names are case-insensitive, non-ASCII ones are never in the mount table as is
	inline void fold_server(std::wstring& Name)
	{
		for (auto& i: Name)
		{
			if (i >= L'A' && i <= L'Z')
				i += L'a' - L'A';
		}
	}

	inline bool equal_icase(std::wstring_view const Str1, std::wstring_view const Str2)
	{
		return Str1.size() == Str2.size() && !wcsncasecmp(Str1.data(), Str2.data(), Str1.size());
	}

	inline void trim_slashes(std::wstring_view& Str)
	{
		while (Str.starts_with(L'/'))
			Str.remove_prefix(1);
		while (Str.ends_with(L'/'))
			Str.remove_suffix(1);
	}

	// Slashes and control characters would change the meaning of the name, so they stay encoded
	inline std::string percent_decode(std::string_view const Str)
	{
		const auto digit = [](char const Char)
		{
			return
				Char >= '0' && Char <= '9'? Char - '0' :
				Char >= 'a' && Char <= 'f'? Char - 'a' + 10 :
				Char >= 'A' && Char <= 'F'? Char - 'A' + 10 :
				-1;
		};

		std::string Result;
		for (size_t i = 0; i != Str.size(); ++i)
		{
			if (Str[i] == '%' && Str.size() - i > 2 && digit(Str[i + 1]) >= 0 && digit(Str[i + 2]) >= 0)
			{
				const auto Code = digit(Str[i + 1]) * 16 + digit(Str[i + 2]);
				if (Code >= ' ' && Code != '/' && Code != 0x7f)
				{
					Result.push_back(static_cast<char>(Code));
					i += 2;
					continue;
				}
			}
			Result.push_back(Str[i]);
		}
		return Result;
	}

	// host, host:port and [IPv6] only
	inline bool is_server(std::wstring_view Name, bool const AllowPort)
	{
		if (Name.starts_with(L'['))
		{
			const auto End = Name.find(L']');
			if (End == Name.npos || End == 1 || Name.substr(1, End - 1).find_first_not_of(L"0123456789abcdefABCDEF:.") != Name.npos)
				return false;
			Name.remove_prefix(End + 1);
			if (Name.empty())
				return true;
			if (!Name.starts_with(L':'))
				return false;
		}
		else if (Name.empty() || Name.starts_with(L':') || Name == L"." || Name == L"..")
			return false;

		if (const auto Colon = Name.find(L':'); Colon != Name.npos)
		{
			const auto Port = Name.substr(Colon + 1);
			if (!AllowPort || Port.empty() || Port.find_first_not_of(L"0123456789") != Port.npos)
				return false;
			Name = Name.substr(0, Colon);
		}

		return std::ranges::none_of(Name, [](wchar_t const Char){ return Char <= L' ' || Char == 0x7f || std::wcschr(L"/\\@?#=%;,[]\"", Char); });
	}

	// //[user@]server[/share], scheme://[user@]server[:port][/path] and [user@]server:path
	inline std::optional<location> parse_location(std::wstring_view Source, bool Encoded = false)
	{
		if (std::ranges::any_of(Source, [](wchar_t const Char){ return Char < L' ' || Char == 0x7f; }))
			return {};

		std::wstring_view Server, Share;
		const auto Scheme = Source.find(L"://");
		const auto IsUrl = Scheme && Scheme != Source.npos && Source.find_first_of(L":/@") == Scheme;
		std::wstring Root = L".";

		if (IsUrl || Source.starts_with(L"//"))
		{
			Encoded |= IsUrl;
			Source.remove_prefix(IsUrl? Scheme + 3 : 2);
			if (IsUrl)
				Source = Source.substr(0, Source.find_first_of(L"?#"));

			const auto Slash = Source.find(L'/');
			Server = Source.substr(0, Slash);
			if (Slash != Source.npos)
				Share = Source.substr(Slash + 1);
			Root.clear();

			// A password with a slash or mount options
			if (Share.find_first_of(L"@?#=;") != Share.npos)
				return {};
		}
		else
		{
			// Brackets contain colons
			const auto Begin = Source.find(L'[');
			const auto Separator = Source.find(L':', Begin == Source.npos || Begin > Source.find(L':')? 0 : Source.find(L']', Begin));
			if (Separator == Source.npos || Separator > Source.find(L'/'))
				return {};

			Server = Source.substr(0, Separator);
			Share = Source.substr(Separator + 1);

			// Relative to the home directory. A part of a password or of a list of servers looks the same.
			if (!Share.starts_with(L'/'))
			{
				if (Share.find_first_of(L":@") != Share.npos || Share.starts_with(L'\\'))
					return {};
				Root = L"~";
			}
		}

		if (const auto At = Server.rfind(L'@'); At != Server.npos)
			Server.remove_prefix(At + 1);

		if (!is_server(Server, IsUrl))
			return {};

		trim_slashes(Share);

		location Result;
		Result.Server = Server;
		fold_server(Result.Server);
		Result.Share = Encoded? posix::from_native(percent_decode(posix::to_native(Share))) : std::wstring(Share);

		if (Root == L"~" && !Result.Share.empty())
			Result.Share.insert(0, L"~/");
		else if (Result.Share.empty())
			Result.Share = Root;

		return Result;
	}

	// The same list as in os::fs::drive::get_type
	inline bool is_remote(entry const& Entry)
	{
		static constexpr std::string_view Types[]
		{
			"9p", "afs", "ceph", "cifs", "coda", "davfs", "fuse.curlftpfs", "fuse.glusterfs", "fuse.rclone", "fuse.s3fs", "fuse.sshfs",
			"fuse.vmhgfs-fuse", "lustre", "ncpfs", "nfs", "nfs4", "afpfs", "ftp", "webdav", "prl_fs", "smb3", "smbfs", "vboxsf", "virtiofs",
		};

		return
			Entry.Remote ||
			std::ranges::find(Types, Entry.Type) != std::end(Types) ||
			// davfs2
			(Entry.Type == "fuse" && Entry.Source.contains("://"));
	}

	inline bool is_case_insensitive(std::wstring_view const Type)
	{
		return Type == L"cifs" || Type == L"smb3" || Type == L"smbfs" || Type == L"afpfs";
	}

	// Unlike hasmntopt, does not accept "ro=value"
	inline bool is_read_only(std::string_view const Options)
	{
		return ("," + std::string(Options) + ",").contains(",ro,");
	}

	// The same as read_table. There is no getmntent in Darwin, other systems only use this to test it.
	inline bool parse_table(const char* const Name, std::vector<entry>& Entries)
	{
		const auto File = std::fopen(Name, "re");
		if (!File)
			return false;

		const auto unescape = [](std::string_view const Str)
		{
			std::string Result;
			for (size_t i = 0; i != Str.size(); ++i)
			{
				const auto is_octal = [&](size_t const n){ return Str[i + n] >= '0' && Str[i + n] <= '7'; };
				if (Str[i] == '\\' && Str.size() - i > 3 && is_octal(1) && is_octal(2) && is_octal(3))
				{
					Result.push_back(static_cast<char>((Str[i + 1] - '0') * 64 + (Str[i + 2] - '0') * 8 + (Str[i + 3] - '0')));
					i += 3;
				}
				else
					Result.push_back(Str[i]);
			}
			return Result;
		};

		char* Buffer{};
		size_t Capacity{};
		while (getline(&Buffer, &Capacity, File) > 0)
		{
			std::string_view Line = Buffer;
			std::string_view Fields[4];
			for (auto& Field: Fields)
			{
				Line.remove_prefix(std::min(Line.find_first_not_of(" \t\r\n"), Line.size()));
				Field = Line.substr(0, Line.find_first_of(" \t\r\n"));
				Line.remove_prefix(Field.size());
			}

			if (Fields[0].starts_with('#') || Fields[2].empty())
				continue;

			Entries.push_back({ unescape(Fields[0]), unescape(Fields[1]), unescape(Fields[2]), is_read_only(Fields[3]) });
		}

		const auto Error = std::ferror(File)? errno : 0;
		std::free(Buffer);
		std::fclose(File);
		errno = Error;
		return !Error;
	}

#ifdef __APPLE__
	// Only for an explicitly specified table, see get_shares
	inline bool read_table(const char* const Name, std::vector<entry>& Entries)
	{
		return parse_table(Name, Entries);
	}

	inline bool read_system_table(std::vector<entry>& Entries)
	{
		std::vector<struct statfs> Mounts;
		for (;;)
		{
			// MNT_NOWAIT: only what the system already knows, unavailable servers must not block us
			const auto Count = getfsstat(nullptr, 0, MNT_NOWAIT);
			if (Count < 0)
				return false;

			// Something can be mounted in between
			Mounts.resize(Count + 8);
			const auto RealCount = getfsstat(Mounts.data(), static_cast<int>(Mounts.size() * sizeof(struct statfs)), MNT_NOWAIT);
			if (RealCount < 0)
				return false;

			if (static_cast<size_t>(RealCount) == Mounts.size())
				continue;

			Mounts.resize(RealCount);
			break;
		}

		for (const auto& i: Mounts)
		{
			const std::string_view Type = i.f_fstypename;
			Entries.push_back(
			{
				i.f_mntfromname, i.f_mntonname, i.f_fstypename, (i.f_flags & MNT_RDONLY) != 0,
				// Third-party file systems, e.g. macFUSE
				!(i.f_flags & MNT_LOCAL) && Type != "autofs" && Type != "devfs"
			});
		}
		return true;
	}
#else
	inline bool read_table(const char* const Name, std::vector<entry>& Entries)
	{
		const auto File = setmntent(Name, "re");
		if (!File)
			return false;

		// The options of local file systems can be very long. What does not fit is ignored.
		std::vector<char> Buffer(65536);
		mntent Entry;
		while (getmntent_r(File, &Entry, Buffer.data(), static_cast<int>(Buffer.size())))
			Entries.push_back({ Entry.mnt_fsname, Entry.mnt_dir, Entry.mnt_type, is_read_only(Entry.mnt_opts) });

		const auto Error = std::ferror(File)? errno : 0;
		endmntent(File);
		errno = Error;
		return !Error;
	}

	inline bool read_system_table(std::vector<entry>& Entries)
	{
		return read_table("/proc/self/mounts", Entries);
	}
#endif

	// Table is the name of a file in the format of fstab to use instead of the mount table of the system
	inline bool get_shares(std::wstring const& Table, std::vector<share>& Shares)
	{
		Shares.clear();

		std::vector<entry> Entries;
		if (!(Table.empty()? read_system_table(Entries) : read_table(posix::to_native(Table).c_str(), Entries)))
			return false;

		for (auto i = Entries.cbegin(); i != Entries.cend(); ++i)
		{
			if (!is_remote(*i) || !i->Path.starts_with('/'))
				continue;

			// Something else is mounted on top of it
			if (std::any_of(i + 1, Entries.cend(), [&](entry const& Other){ return Other.Path == i->Path; }))
				continue;

			share Share;
			Share.Path = posix::from_native(i->Path);
			Share.Type = posix::from_native(i->Type);
			Share.ReadOnly = i->ReadOnly;

			// Darwin encodes special characters
			const auto Encoded = i->Type == "smbfs" || i->Type == "afpfs";
			// The source is an arbitrary tag if the other side is the host of a virtual machine
			const auto IsTag = i->Type == "9p" || i->Type == "virtiofs" || i->Type == "vboxsf" || i->Type == "prl_fs" || i->Type == "fuse.vmhgfs-fuse";
			if (auto Location = IsTag? std::nullopt : parse_location(posix::from_native(i->Source), Encoded))
			{
				static_cast<location&>(Share) = std::move(*Location);
				if (Share.Share.empty())
					Share.Share = L".";
			}
			else
			{
				std::wstring_view Path = Share.Path;
				trim_slashes(Path);
				Share.Server = Share.Type;
				fold_server(Share.Server);
				Share.Share = Path.empty()? L"." : Path;
			}

			Shares.emplace_back(std::move(Share));
		}

		return true;
	}

	// Mount points of the share. The case is ignored only if the file system does it and there is no exact match.
	inline std::vector<std::wstring> find_paths(std::vector<share> const& Shares, std::wstring const& Name)
	{
		std::vector<std::wstring> Result;
		for (const auto& i: Shares)
		{
			if (i.name() == Name)
				Result.emplace_back(i.Path);
		}

		if (Result.empty())
		{
			for (const auto& i: Shares)
			{
				if (is_case_insensitive(i.Type) && equal_icase(i.name(), Name))
					Result.emplace_back(i.Path);
			}
		}
		return Result;
	}

	// The same for a directory in a share. On return Name is the name of the share, and Tail is the rest, with the leading slash.
	inline std::vector<std::wstring> find_paths(std::vector<share> const& Shares, std::wstring& Name, std::wstring& Tail)
	{
		Tail.clear();
		for (auto Prefix = Name;;)
		{
			if (auto Result = find_paths(Shares, Prefix); !Result.empty())
			{
				Name = Prefix;
				return Result;
			}

			const auto Slash = Prefix.rfind(L'/');
			if (Slash == Prefix.npos || Slash < 2)
				return {};

			Tail = Name.substr(Slash);

			// The root of the server contains everything else
			if (Prefix.find(L'/', 2) == Slash)
			{
				Prefix.resize(Slash);
				Prefix += L"/.";
				auto Result = find_paths(Shares, Prefix);
				if (!Result.empty())
					Name = Prefix;
				return Result;
			}

			Prefix.resize(Slash);
		}
	}

	// What the user enters: any form of the source, \\server\share, server/share or a mount point
	inline std::wstring normalize_name(std::vector<share> const& Shares, std::wstring Name)
	{
		if (Name.starts_with(L"\\\\"))
			std::ranges::replace(Name, L'\\', L'/');

		if (Name.starts_with(L'/') && !Name.starts_with(L"//"))
		{
			std::wstring_view Path = Name;
			while (Path.size() > 1 && Path.ends_with(L'/'))
				Path.remove_suffix(1);

			const auto Share = std::ranges::find(Shares, Path, &share::Path);
			if (Share != Shares.cend())
				return Share->name();
		}

		if (const auto Location = parse_location(Name))
			return Location->name();

		if (!Name.contains(L'/'))
			std::ranges::replace(Name, L'\\', L'/');

		std::wstring_view Path = Name;
		trim_slashes(Path);
		std::wstring Server(Path.substr(0, Path.find(L'/')));
		const auto Share = Path.substr(Server.size());
		fold_server(Server);
		return L"//" + Server + std::wstring(Share);
	}

	// Name is normalized
	inline bool is_server_name(std::wstring_view const Name)
	{
		return Name.size() > 2 && Name.starts_with(L"//") && Name.find(L'/', 2) == Name.npos;
	}

	// This is what opening a panel there does anyway
	inline bool is_readable(std::wstring const& Path)
	{
		const auto Directory = opendir(posix::to_native(Path).c_str());
		if (!Directory)
			return false;

		closedir(Directory);
		return true;
	}

	inline std::wstring expand_environment(std::wstring_view const Str)
	{
		std::wstring Result;
		for (size_t Pos = 0; Pos < Str.size();)
		{
			if (Str[Pos] == L'%')
			{
				if (const auto End = Str.find(L'%', Pos + 1); End != Str.npos)
				{
					if (const auto Value = std::getenv(posix::to_native(Str.substr(Pos + 1, End - Pos - 1)).c_str()))
					{
						Result += posix::from_native(Value);
						Pos = End + 1;
						continue;
					}
				}
			}
			Result += Str[Pos++];
		}
		return Result;
	}

	// The current directory keeps the file system busy
	inline bool leave_directory(std::wstring const& Path)
	{
		const auto Current = getcwd(nullptr, 0);
		if (!Current)
			return false;

		const std::string Directory = Current;
		std::free(Current);

		const auto Prefix = posix::to_native(Path);
		if (!Directory.starts_with(Prefix) || (Directory.size() != Prefix.size() && Directory[Prefix.size()] != '/'))
			return false;

		return chdir("/") == 0;
	}

#ifndef __APPLE__
	// umount(8) is set-user-ID and knows what the user is allowed to unmount: "user" in fstab, FUSE
	inline bool run_umount(std::string const& Path)
	{
		posix_spawn_file_actions_t Actions;
		if (posix_spawn_file_actions_init(&Actions))
			return false;

		posix_spawn_file_actions_addopen(&Actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
		posix_spawn_file_actions_addopen(&Actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
		posix_spawn_file_actions_addopen(&Actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);

		char Name[] = "umount", Separator[] = "--";
		auto Argument = Path;
		char* const Arguments[]{ Name, Separator, Argument.data(), nullptr };
		pid_t Process;
		const auto Error = posix_spawnp(&Process, Name, &Actions, nullptr, Arguments, environ);
		posix_spawn_file_actions_destroy(&Actions);
		if (Error)
			return false;

		int Status;
		while (waitpid(Process, &Status, 0) < 0)
		{
			if (errno != EINTR)
				return false;
		}
		return WIFEXITED(Status) && !WEXITSTATUS(Status);
	}
#endif

	inline bool unmount(std::wstring const& Path, bool const Force)
	{
		const auto NativePath = posix::to_native(Path);
#ifdef __APPLE__
		return ::unmount(NativePath.c_str(), Force? MNT_FORCE : 0) == 0;
#else
		if (!umount2(NativePath.c_str(), UMOUNT_NOFOLLOW | (Force? MNT_DETACH : 0)))
			return true;

		if (errno != EPERM)
			return false;

		if (!Force && run_umount(NativePath))
			return true;

		errno = EPERM;
		return false;
#endif
	}
}

#endif // NETWORK_POSIX_HPP_0B9C7C55_5C0E_4C63_9D0E_6A4B0C1F9A27
