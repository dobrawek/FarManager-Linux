#pragma once

/*
The POSIX counterpart of the Windows shell interfaces used in Plugin.cpp.

Every command is an argument vector for posix_spawn. Nothing here is ever passed to a shell,
and all the file names are absolute, so they can never be taken for options.
*/

#ifdef _WIN32
#error This file is not for Windows
#endif

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <initializer_list>
#include <iterator>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <grp.h>
#include <pwd.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#ifdef __APPLE__
#include <crt_externs.h>
#include <sys/mount.h>
#include <sys/param.h>
#else
#include <mntent.h>
#endif

#include <posix/native_name.hpp>

#include "scope_exit.hpp"

namespace emenu_posix
{
	using namespace std::chrono_literals;

	// Names

	// Expands %NAME%, as ExpandEnvironmentStrings does. Unknown variables are left as is.
	inline std::wstring expand_environment(std::wstring Str)
	{
		for (size_t Begin = 0; (Begin = Str.find(L'%', Begin)) != Str.npos;)
		{
			const auto End = Str.find(L'%', Begin + 1);
			if (End == Str.npos)
				break;

			const auto Name = posix::to_native(std::wstring_view(Str).substr(Begin + 1, End - Begin - 1));
			if (const auto Value = Name.empty()? nullptr : std::getenv(Name.c_str()))
			{
				const auto Expanded = posix::from_native(Value);
				Str.replace(Begin, End - Begin + 1, Expanded);
				Begin += Expanded.size();
			}
			else
				Begin = End;
		}
		return Str;
	}

	// Removes only empty components and ".": ".." cannot be resolved lexically because of symbolic links.
	// The result is empty if the name is relative and the directory is unknown.
	inline std::wstring absolute_name(std::wstring_view const Directory, std::wstring_view const Name)
	{
		std::wstring Path;
		if (!Name.starts_with(L'/'))
			Path.append(Directory).append(1, L'/');
		Path += Name;

		if (Name.empty() || !Path.starts_with(L'/') || (!Name.starts_with(L'/') && Directory.empty()))
			return {};

		std::wstring Result;
		for (size_t Begin = 0; Begin < Path.size();)
		{
			const auto End = std::min(Path.find(L'/', Begin), Path.size());
			const auto Part = std::wstring_view(Path).substr(Begin, End - Begin);
			if (!Part.empty() && Part != L".")
				Result.append(1, L'/').append(Part);
			Begin = End + 1;
		}
		return Result.empty()? L"/" : Result;
	}

	inline std::string parent_directory(std::string const& Path)
	{
		const auto Slash = Path.rfind('/');
		return Slash? Path.substr(0, Slash) : "/";
	}

	inline std::string file_uri(std::string const& Path)
	{
		std::string Result = "file://";
		for (const auto Char: Path)
		{
			const auto Byte = static_cast<unsigned char>(Char);
			if ((Byte >= 'a' && Byte <= 'z') || (Byte >= 'A' && Byte <= 'Z') || (Byte >= '0' && Byte <= '9') ||
				std::string_view("/-._~").contains(Char))
			{
				Result += Char;
				continue;
			}
			constexpr char Digits[] = "0123456789ABCDEF";
			Result += '%';
			Result += Digits[Byte >> 4];
			Result += Digits[Byte & 15];
		}
		return Result;
	}

	// Processes

	// Only absolute directories: a program in the current directory must never be picked up.
	inline std::string find_program(std::string_view const Name)
	{
		const auto Variable = std::getenv("PATH");
		const std::string_view Directories = Variable? Variable : "/usr/bin:/bin";
		for (size_t Begin = 0; Begin <= Directories.size();)
		{
			const auto End = std::min(Directories.find(':', Begin), Directories.size());
			if (const auto Directory = Directories.substr(Begin, End - Begin); Directory.starts_with('/'))
			{
				const auto Path = std::string(Directory).append(1, '/').append(Name);
				struct stat Status;
				if (!stat(Path.c_str(), &Status) && S_ISREG(Status.st_mode) && !access(Path.c_str(), X_OK))
					return Path;
			}
			Begin = End + 1;
		}
		return {};
	}

	struct command
	{
		std::vector<std::string> Arguments;
		// The result of a command that is still running after that is not known, e.g. a viewer. It counts as started.
		std::chrono::milliseconds Limit{ 1s };
		std::string Input{};
	};

	struct plan
	{
		std::vector<command> Commands;
		// Run the commands until one of them succeeds. Otherwise all of them must succeed.
		bool Alternatives{};
	};

	class launcher
	{
	public:
		launcher() = default;
		~launcher() { reap(); }
		launcher(launcher const&) = delete;
		launcher& operator=(launcher const&) = delete;

		bool run(plan const& Plan)
		{
			reap();
			if (Plan.Commands.empty())
				return false;

			bool All = true;
			for (const auto& i: Plan.Commands)
			{
				const auto Result = run(i);
				if (Result && Plan.Alternatives)
					return true;
				All = All && Result;
			}
			return All;
		}

		// Far outlives the commands, so the finished ones must not remain zombies.
		void reap()
		{
			std::erase_if(m_Children, [](pid_t const Child)
			{
				int Status;
				return waitpid(Child, &Status, WNOHANG) != 0;
			});
		}

	private:
		bool run(command const& Command)
		{
			posix_spawn_file_actions_t Actions;
			if (posix_spawn_file_actions_init(&Actions))
				return false;
			SCOPE_EXIT{ posix_spawn_file_actions_destroy(&Actions); };

			posix_spawnattr_t Attributes;
			if (posix_spawnattr_init(&Attributes))
				return false;
			SCOPE_EXIT{ posix_spawnattr_destroy(&Attributes); };

			// An unlinked file rather than a pipe: the child can neither block Far nor kill it with SIGPIPE.
			int Input = -1;
			SCOPE_EXIT{ if (Input >= 0) close(Input); };
			if (!Command.Input.empty())
			{
				const auto Directory = std::getenv("TMPDIR");
				auto Name = std::string(Directory && *Directory == '/'? Directory : "/tmp") + "/emenu_XXXXXX";
				Input = mkostemp(Name.data(), O_CLOEXEC);
				if (Input < 0)
					return false;
				unlink(Name.c_str());

				for (std::string_view Data = Command.Input; !Data.empty();)
				{
					const auto Size = write(Input, Data.data(), Data.size());
					if (Size < 0 && errno == EINTR)
						continue;
					if (Size <= 0)
						return false;
					Data.remove_prefix(Size);
				}
				if (lseek(Input, 0, SEEK_SET) < 0)
					return false;
			}

			if (Input >= 0?
				posix_spawn_file_actions_adddup2(&Actions, Input, STDIN_FILENO) :
				posix_spawn_file_actions_addopen(&Actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0))
				return false;

			// The screen belongs to Far
			for (const auto Fd: { STDOUT_FILENO, STDERR_FILENO })
				if (posix_spawn_file_actions_addopen(&Actions, Fd, "/dev/null", O_WRONLY, 0))
					return false;

			short Flags = POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSID;
#ifdef __APPLE__
			Flags |= POSIX_SPAWN_CLOEXEC_DEFAULT;
#else
			if (posix_spawn_file_actions_addclosefrom_np(&Actions, 3))
				return false;
#endif
			sigset_t Empty, Defaults;
			sigemptyset(&Empty);
			sigfillset(&Defaults);
			if (posix_spawnattr_setsigmask(&Attributes, &Empty) ||
				posix_spawnattr_setsigdefault(&Attributes, &Defaults) ||
				posix_spawnattr_setflags(&Attributes, Flags))
				return false;

			auto Arguments = Command.Arguments;
			std::vector<char*> Pointers;
			for (auto& i: Arguments)
				Pointers.emplace_back(i.data());
			Pointers.emplace_back(nullptr);

#ifdef __APPLE__
			const auto Environment = *_NSGetEnviron();
#else
			const auto Environment = environ;
#endif
			m_Children.reserve(m_Children.size() + 1);
			pid_t Child;
			if (posix_spawn(&Child, Pointers.front(), &Actions, &Attributes, Pointers.data(), Environment))
				return false;

			for (const auto End = std::chrono::steady_clock::now() + Command.Limit;;)
			{
				int Status;
				const auto Result = waitpid(Child, &Status, WNOHANG);
				if (Result == Child)
					return WIFEXITED(Status) && !WEXITSTATUS(Status);
				if (Result < 0 && errno != EINTR)
					return errno == ECHILD; // Somebody else has got the status
				if (std::chrono::steady_clock::now() >= End)
					break;
				std::this_thread::sleep_for(10ms);
			}

			m_Children.emplace_back(Child);
			return true;
		}

		std::vector<pid_t> m_Children;
	};

	// Volumes

	struct volume
	{
		std::string Path;
		bool Removable;
	};

	inline std::vector<volume> volumes()
	{
		std::vector<volume> Result{ { "/", false } };
		const auto add = [&](std::string const& Path, std::initializer_list<std::string_view> const Prefixes)
		{
			if (std::ranges::find(Result, Path, &volume::Path) == Result.end())
				Result.push_back({ Path, std::ranges::any_of(Prefixes, [&](const auto i){ return Path.starts_with(i); }) });
		};

#ifdef __APPLE__
		struct statfs* Mounts;
		const auto Count = getmntinfo(&Mounts, MNT_NOWAIT);
		for (int i = 0; i < Count; ++i)
			if (!(Mounts[i].f_flags & MNT_DONTBROWSE))
				add(Mounts[i].f_mntonname, { "/Volumes/" });
#else
		const auto File = setmntent("/proc/self/mounts", "re");
		if (!File)
			return Result;
		SCOPE_EXIT{ endmntent(File); };

		mntent Entry;
		std::vector<char> Buffer(65536);
		while (getmntent_r(File, &Entry, Buffer.data(), static_cast<int>(Buffer.size())))
		{
			const std::string_view Type = Entry.mnt_type, Device = Entry.mnt_fsname;
			const auto Service = Type == "squashfs" || Type == "fuse.portal" || Type == "fuse.gvfsd-fuse" || Type == "fuse.lxcfs";
			const auto Storage = Device.starts_with('/') || Type == "zfs" || Type == "cifs" || Type == "smb3" ||
				Type == "9p" || Type == "virtiofs" || Type.starts_with("nfs") || Type.starts_with("fuse.");
			if (Storage && !Service)
				add(Entry.mnt_dir, { "/media/", "/run/media/", "/mnt/" });
		}
#endif
		return Result;
	}

	// Actions

	enum class action
	{
		open,
		reveal,
		quick_look,
		copy,
		cut,
		copy_path,
		trash,
		rename,
		information,
		properties,
		unmount,
	};

	inline plan for_each_path(std::vector<std::string> const& Prefix, std::vector<std::string> const& Paths)
	{
		plan Result;
		for (const auto& i: Paths)
		{
			Result.Commands.push_back({ Prefix });
			Result.Commands.back().Arguments.emplace_back(i);
		}
		return Result;
	}

	inline plan for_all_paths(std::vector<std::string> Prefix, std::vector<std::string> const& Paths, std::chrono::milliseconds const Limit = 1s)
	{
		Prefix.insert(Prefix.end(), Paths.begin(), Paths.end());
		return { { { std::move(Prefix), Limit } } };
	}

#ifdef __APPLE__
	// The scripts are constant. The names are their arguments, not a part of the text.
	inline constexpr auto
		CopyScript =
			"ObjC.import('AppKit');"
			"function run(argv) {"
			" const list = $.NSMutableArray.array;"
			" argv.forEach(i => list.addObject($.NSURL.fileURLWithPath(i)));"
			" const board = $.NSPasteboard.generalPasteboard;"
			" board.clearContents;"
			" if (!board.writeObjects(list)) throw new Error('pasteboard');"
			"}",
		// Not Finder: an AppleScript alias can resolve a symbolic link, and its target must not be deleted
		TrashScript =
			"ObjC.import('Foundation');"
			"function run(argv) {"
			" argv.forEach(i => {"
			"  if (!$.NSFileManager.defaultManager.trashItemAtURLResultingItemURLError($.NSURL.fileURLWithPath(i), null, null))"
			"   throw new Error('trash');"
			" });"
			"}",
		PropertiesScript =
			"on run argv\n"
			"repeat with i in argv\n"
			"set f to (POSIX file (contents of i)) as alias\n"
			"tell application \"Finder\" to open information window of f\n"
			"end repeat\n"
			"tell application \"Finder\" to activate\n"
			"end run";

	// An empty plan means that the action is not available
	inline plan make_plan(action const Action, std::vector<std::string> const& Paths)
	{
		const auto with = [&](const char* const Name, std::vector<std::string> Options, std::chrono::milliseconds const Limit = 1s) -> plan
		{
			auto Program = find_program(Name);
			if (Program.empty())
				return {};
			Options.insert(Options.begin(), std::move(Program));
			return for_all_paths(std::move(Options), Paths, Limit);
		};

		switch (Action)
		{
		case action::open:
			return with("open", {});
		case action::reveal:
			return with("open", { "-R" });
		case action::quick_look:
			return with("qlmanage", { "-p" });
		case action::copy:
			return with("osascript", { "-l", "JavaScript", "-e", CopyScript }, 10s);
		case action::trash:
			if (auto Plan = with("trash", {}, 30s); !Plan.Commands.empty())
				return Plan;
			return with("osascript", { "-l", "JavaScript", "-e", TrashScript }, 30s);
		case action::properties:
			return with("osascript", { "-e", PropertiesScript });
		case action::unmount:
			return with("diskutil", { "eject" }, 30s);
		default:
			return {};
		}
	}
#else
	// https://www.freedesktop.org/wiki/Specifications/file-manager-interface/
	// The URIs are encoded, so they contain neither quotes nor commas.
	inline plan file_manager_call(std::string const& Method, std::vector<std::string> const& Paths)
	{
		plan Result;
		Result.Alternatives = true;
		const std::string Name = "org.freedesktop.FileManager1", Object = "/org/freedesktop/FileManager1";

		const auto join = [&](std::string const& Quote)
		{
			std::string Str;
			for (const auto& i: Paths)
				Str.append(Str.empty()? "" : ",").append(Quote).append(file_uri(i)).append(Quote);
			return Str;
		};

		if (const auto Program = find_program("gdbus"); !Program.empty())
			Result.Commands.push_back({ { Program, "call", "--session", "--timeout", "10", "--dest", Name, "--object-path", Object,
				"--method", Name + '.' + Method, '[' + join("'") + ']', "" } });
		if (const auto Program = find_program("dbus-send"); !Program.empty())
			Result.Commands.push_back({ { Program, "--session", "--print-reply", "--dest=" + Name, Object, Name + '.' + Method,
				"array:string:" + join(""), "string:" } });
		return Result;
	}

	// KDE does not understand the format of GNOME, which is also used by Cinnamon, MATE and Xfce.
	// It marks a cut with an additional format, but the tools can set only one.
	inline plan clipboard_plan(bool const Cut, std::vector<std::string> const& Paths)
	{
		const auto Desktop = std::getenv("XDG_CURRENT_DESKTOP");
		const auto Kde = Desktop && std::string_view(Desktop).contains("KDE");
		if (Kde && Cut)
			return {};

		const std::string Type = Kde? "text/uri-list" : "x-special/gnome-copied-files";
		std::string Data = Kde? "" : Cut? "cut" : "copy";
		for (const auto& i: Paths)
			Data += Kde? file_uri(i) + "\r\n" : '\n' + file_uri(i);

		const auto set = [](const char* const Name){ const auto Value = std::getenv(Name); return Value && *Value; };
		if (set("WAYLAND_DISPLAY"))
			if (const auto Program = find_program("wl-copy"); !Program.empty())
				return { { { { Program, "--type", Type }, 1s, Data } } };
		if (set("DISPLAY"))
			if (const auto Program = find_program("xclip"); !Program.empty())
				return { { { { Program, "-selection", "clipboard", "-t", Type, "-i" }, 1s, Data } } };
		return {};
	}

	// An empty plan means that the action is not available
	inline plan make_plan(action const Action, std::vector<std::string> const& Paths)
	{
		const auto Gio = find_program("gio");
		const auto open = [&](std::vector<std::string> const& Names) -> plan
		{
			// xdg-open takes only one name
			if (const auto Program = find_program("xdg-open"); !Program.empty())
				return for_each_path({ Program }, Names);
			return Gio.empty()? plan{} : for_each_path({ Gio, "open" }, Names);
		};

		switch (Action)
		{
		case action::open:
			return open(Paths);
		case action::reveal:
			{
				auto Plan = file_manager_call("ShowItems", Paths);
				// Not every file manager has the interface. At least show the folder then.
				std::ranges::move(open({ parent_directory(Paths.front()) }).Commands, std::back_inserter(Plan.Commands));
				return Plan;
			}
		case action::properties:
			return file_manager_call("ShowItemProperties", Paths);
		case action::copy:
		case action::cut:
			return clipboard_plan(Action == action::cut, Paths);
		case action::trash:
			return Gio.empty()? plan{} : for_all_paths({ Gio, "trash" }, Paths, 30s);
		case action::unmount:
			return Gio.empty()? plan{} : for_all_paths({ Gio, "mount", "-u" }, Paths, 30s);
		default:
			return {};
		}
	}
#endif

	struct item
	{
		action Action{};
		// The same as in Windows where possible, so the macros work too. Null for separators.
		const wchar_t* Verb{};
		int Title{};
		std::wstring Help{};
		bool Disabled{};
		plan Plan{};
	};

	// Information

	inline std::wstring permissions(mode_t const Mode)
	{
		std::wstring Result = L"rwxrwxrwx";
		for (size_t i = 0; i != Result.size(); ++i)
			if (!(Mode & (0400 >> i)))
				Result[i] = L'-';

		const auto special = [&](mode_t const Flag, size_t const Index, wchar_t const Set, wchar_t const SetOnly)
		{
			if (Mode & Flag)
				Result[Index] = Result[Index] == L'-'? SetOnly : Set;
		};
		special(S_ISUID, 2, L's', L'S');
		special(S_ISGID, 5, L's', L'S');
		special(S_ISVTX, 8, L't', L'T');

		char Octal[8];
		std::snprintf(Octal, sizeof(Octal), "%04o", static_cast<unsigned>(Mode & 07777));
		return Result + L" (" + posix::from_native(Octal) + L')';
	}

	inline std::wstring owner(uid_t const User, gid_t const Group)
	{
		std::vector<char> Buffer(65536);
		auto Result = std::to_string(User), GroupName = std::to_string(Group);

		passwd UserData, *UserResult{};
		if (!getpwuid_r(User, &UserData, Buffer.data(), Buffer.size(), &UserResult) && UserResult)
			Result = UserData.pw_name;

		group GroupData, *GroupResult{};
		if (!getgrgid_r(Group, &GroupData, Buffer.data(), Buffer.size(), &GroupResult) && GroupResult)
			GroupName = GroupData.gr_name;

		return posix::from_native(Result + ':' + GroupName);
	}

	inline std::wstring local_time(time_t const Time)
	{
		tm Local;
		char Buffer[64];
		if (!localtime_r(&Time, &Local) || !std::strftime(Buffer, sizeof(Buffer), "%Y-%m-%d %H:%M:%S", &Local))
			return {};
		return posix::from_native(Buffer);
	}

	inline std::wstring link_target(std::string const& Path)
	{
		for (std::string Buffer(256, '\0');; Buffer.resize(Buffer.size() * 2))
		{
			const auto Size = readlink(Path.c_str(), Buffer.data(), Buffer.size());
			if (Size < 0)
				return {};
			if (static_cast<size_t>(Size) < Buffer.size())
				return posix::from_native(std::string_view(Buffer).substr(0, Size));
		}
	}
}
