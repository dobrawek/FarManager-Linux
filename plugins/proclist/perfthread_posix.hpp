#pragma once

// The POSIX implementation of PerfThread and process_posix.hpp. Included only in perfthread.cpp.

#include "process_posix.hpp"

#include <posix/native_name.hpp>

#include <bitset>
#include <charconv>
#include <chrono>
#include <map>

#include <cerrno>
#include <csignal>
#include <ctime>

#include <dirent.h>
#include <fcntl.h>
#include <pwd.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __APPLE__
#include <libproc.h>
#include <mach/mach_time.h>
#include <sys/proc.h>
#include <sys/proc_info.h>
#include <sys/sysctl.h>
#else
#include <sys/syscall.h>
#endif

namespace process
{
	static constexpr uint64_t
		TicksPerSecond = 10'000'000, // 100 ns
		UnixEpoch = 11'644'473'600 * TicksPerSecond; // since 1601

	// Indices in Counters
	enum
	{
		c_total_time,
		c_system_time,
		c_user_time,
		c_handles,
		c_page_file,
		c_page_file_peak,
		c_working_set,
		c_working_set_peak,
		c_pool_nonpaged,
		c_pool_paged,
		c_private,
		c_page_faults,
		c_virtual,
		c_virtual_peak,
		c_io_bytes,
		c_io_read_bytes,
		c_io_write_bytes,
		c_io_other_bytes,
		c_io_operations,
		c_io_read_operations,
		c_io_write_operations,
		c_io_other_operations,
		c_working_set_private,

		c_count
	};

	static_assert(c_count == NCOUNTERS);
	static_assert(static_cast<int>(c_page_file) == IDX_PAGEFILE);
	static_assert(static_cast<int>(c_working_set) == IDX_WORKINGSET);

	static void set_counter(ProcessPerfData& Data, size_t const Index, uint64_t const Value)
	{
		Data.qwCounters[Index] = static_cast<int64_t>(Value);
		Data.Available |= 1u << Index;
	}

	static uint64_t from_unix(timespec const& Time)
	{
		return UnixEpoch + static_cast<uint64_t>(Time.tv_sec) * TicksPerSecond + static_cast<uint64_t>(Time.tv_nsec) / 100;
	}

	uint64_t now()
	{
		timespec Time{};
		clock_gettime(CLOCK_REALTIME, &Time);
		return from_unix(Time);
	}

	// The lookup can be slow (LDAP and so on), and there are only a few different users
	static std::wstring user_name(uid_t const Uid)
	{
		static std::mutex Mutex;
		static std::unordered_map<uid_t, std::wstring> Names;

		const std::scoped_lock Lock(Mutex);

		const auto [Iterator, Inserted] = Names.try_emplace(Uid);
		if (Inserted)
		{
			std::vector<char> Buffer(1024);
			passwd Entry{};
			passwd* Result{};
			int Error;

			while ((Error = getpwuid_r(Uid, &Entry, Buffer.data(), Buffer.size(), &Result)) == ERANGE && Buffer.size() < 1024 * 1024)
				Buffer.resize(Buffer.size() * 2);

			Iterator->second = !Error && Result? posix::from_native(Entry.pw_name) : std::to_wstring(Uid);
		}

		return Iterator->second;
	}

	static std::string_view base_name(std::string_view const Path)
	{
		return Path.substr(Path.rfind('/') + 1);
	}

	// The system keeps only the beginning of the name. The rest can be found in the path or in the command line.
	static std::wstring full_name(std::string const& Name, size_t const Limit, DWORD const Pid, std::string_view const Path, std::vector<std::string> const& Arguments)
	{
		if (Name.size() >= Limit)
		{
			for (const auto& i: { Path, Arguments.empty()? std::string_view{} : std::string_view(Arguments.front()) })
			{
				// argv[0] can be replaced with a free-form title
				if (const auto Candidate = base_name(i.substr(0, i.find(' '))); Candidate.starts_with(Name))
					return posix::from_native(Candidate);
			}
		}

		// These have a special meaning in the panel
		if (Name.empty() || Name == "." || Name == "..")
			return far::format(L"[{}]"sv, Pid);

		return posix::from_native(Name);
	}

	// Command lines are visible to everybody, unlike the files and the screenshots that we make of them

	static constexpr auto HiddenValue = L"***"sv;

	static bool is_secret_name(std::wstring_view const Name)
	{
		std::wstring Lower;
		for (const auto i: Name)
		{
			if (i != L'-' && i != L'_')
				Lower.push_back(static_cast<wchar_t>(std::towlower(static_cast<wint_t>(i))));
		}

		static constexpr std::wstring_view Words[]
		{
			L"password"sv, L"passwd"sv, L"passphrase"sv, L"passwort"sv, L"secret"sv, L"token"sv, L"apikey"sv, L"accesskey"sv, L"privatekey"sv, L"credential"sv,
		};

		return Lower == L"pwd"sv || Lower == L"pass"sv || std::ranges::any_of(Words, [&](std::wstring_view const i){ return Lower.contains(i); });
	}

	static std::wstring hide_url_password(std::wstring_view const Word)
	{
		std::wstring Result(Word);

		const auto Scheme = Result.find(L"://"sv);
		if (Scheme == Result.npos)
			return Result;

		const auto Begin = Scheme + 3;
		const auto End = Result.find_last_of(L'@', Result.find_first_of(L"/?#"sv, Begin));
		if (End == Result.npos || End < Begin)
			return Result;

		if (const auto Colon = Result.find(L':', Begin); Colon < End)
			Result.replace(Colon + 1, End - Colon - 1, HiddenValue);
		else if (Result.substr(0, Scheme).contains(L"http"sv)) // A lone token
			Result.replace(Begin, End - Begin, HiddenValue);

		return Result;
	}

	// An argument can be a whole script, e.g. sh -c "...", so it has to be processed by words.
	// HideNext is carried over to the next argument.
	static std::wstring hide_secrets(std::wstring_view const Argument, bool& HideNext)
	{
		if (HideNext)
		{
			HideNext = false;
			return std::wstring(HiddenValue);
		}

		constexpr auto Spaces = L" \t\r\n"sv;
		std::wstring Result;

		for (size_t Pos = 0; Pos < Argument.size();)
		{
			const auto WordBegin = std::min(Argument.find_first_not_of(Spaces, Pos), Argument.size());
			Result.append(Argument, Pos, WordBegin - Pos);
			if (WordBegin == Argument.size())
				break;

			const auto word_end = [&](size_t const From)
			{
				// A quoted value can contain spaces
				if (From < Argument.size() && (Argument[From] == L'"' || Argument[From] == L'\''))
				{
					const auto Quote = Argument.find(Argument[From], From + 1);
					return Quote == Argument.npos? Argument.size() : std::min(Argument.find_first_of(Spaces, Quote), Argument.size());
				}
				return std::min(Argument.find_first_of(Spaces, From), Argument.size());
			};

			if (HideNext)
			{
				HideNext = false;
				Result += HiddenValue;
				Pos = word_end(WordBegin);
				continue;
			}

			auto WordEnd = std::min(Argument.find_first_of(Spaces, WordBegin), Argument.size());
			const auto Word = Argument.substr(WordBegin, WordEnd - WordBegin);
			const auto Bare = Word.substr(std::min(Word.find_first_not_of(L"\"'"sv), Word.size()));

			if (const auto Equal = Word.find(L'='); Equal != Word.npos && is_secret_name(Word.substr(0, Equal)))
			{
				Result.append(Word, 0, Equal + 1);
				Result += HiddenValue;
				WordEnd = word_end(WordBegin + Equal + 1);
			}
			else if (Word.ends_with(L':') && (is_secret_name(Word) || Word.contains(L"uthorization"sv)))
			{
				// HTTP headers
				Result += Word;
				Result += L' ';
				Result += HiddenValue;
				return Result;
			}
			else
			{
				Result += hide_url_password(Word);
				HideNext = (Bare.starts_with(L'-') && !Word.contains(L'=') && is_secret_name(Bare)) || Word == L"Bearer"sv;
			}

			Pos = WordEnd;
		}

		return Result;
	}

	static std::wstring command_line(std::vector<std::string> const& Arguments)
	{
		std::wstring Result;
		bool HideNext = false;

		for (const auto& i: Arguments)
		{
			const auto Argument = hide_secrets(posix::from_native(i), HideNext);

			if (!Result.empty())
				Result += L' ';

			// A single string with spaces is a title
			if (Arguments.size() > 1 && (Argument.empty() || Argument.find_first_of(L" \t\r\n"sv) != Argument.npos))
				Result.append(L"\""sv).append(Argument).append(L"\""sv);
			else
				Result += Argument;
		}

		// It is shown in a single line
		std::ranges::replace_if(Result, [](wchar_t const i){ return i == L'\n' || i == L'\r' || i == L'\t'; }, L' ');
		return Result;
	}

	static std::vector<std::wstring> names_only(std::vector<std::string_view> const& Environment)
	{
		std::vector<std::wstring> Result;
		Result.reserve(Environment.size());

		for (const auto& i: Environment)
		{
			// No name - no way to tell what it is. It happens if the process reuses this memory.
			if (const auto Equal = i.find('='); Equal != i.npos && Equal)
				Result.emplace_back(posix::from_native(i.substr(0, Equal)));
		}

		return Result;
	}

	class module_list
	{
	public:
		void add(uint64_t const Base, uint64_t const Size, bool const Executable, std::string_view const Path)
		{
			auto& Region = m_Regions.try_emplace(std::string(Path), region{ Base, 0, false }).first->second;
			Region.Base = std::min(Region.Base, Base);
			Region.Size += Size;
			Region.Executable |= Executable;
		}

		std::vector<module_info> get() const
		{
			std::vector<module_info> Result;

			for (const auto& [Path, Region]: m_Regions)
			{
				if (Region.Executable)
					Result.push_back({ Region.Base, Region.Size, posix::from_native(Path) });
			}

			std::ranges::sort(Result, {}, &module_info::Base);
			return Result;
		}

	private:
		struct region
		{
			uint64_t Base;
			uint64_t Size;
			bool Executable;
		};

		std::map<std::string, region> m_Regions;
	};

	struct dir_closer
	{
		void operator()(DIR* const Dir) const { closedir(Dir); }
	};

	using dir_ptr = std::unique_ptr<DIR, dir_closer>;

	template<typename T>
	static bool parse(std::string_view const Str, T& Value, int const Base = 10)
	{
		const auto End = Str.data() + Str.size();
		const auto [Ptr, Error] = std::from_chars(Str.data(), End, Value, Base);
		return Error == std::errc{} && Ptr == End;
	}

#ifdef __APPLE__

	bool is_counter_supported(size_t const Index)
	{
		switch (Index)
		{
		case c_total_time:
		case c_system_time:
		case c_user_time:
		case c_handles:
		case c_working_set:
		case c_private:
		case c_page_faults:
		case c_virtual:
		case c_io_bytes:
		case c_io_read_bytes:
		case c_io_write_bytes:
			return true;

		default:
			return false;
		}
	}

	std::vector<DWORD> enumerate()
	{
		const auto Count = proc_listallpids(nullptr, 0);
		if (Count <= 0)
			return {};

		// New processes can appear between the calls
		for (std::vector<pid_t> Pids(static_cast<size_t>(Count) + 64);; Pids.resize(Pids.size() * 2))
		{
			const auto Size = proc_listallpids(Pids.data(), static_cast<int>(Pids.size() * sizeof(pid_t)));
			if (Size <= 0)
				return {};

			if (static_cast<size_t>(Size) < Pids.size())
				return { Pids.cbegin(), Pids.cbegin() + Size };
		}
	}

	static bool read_kinfo(DWORD const Pid, kinfo_proc& Info)
	{
		int Mib[]{ CTL_KERN, KERN_PROC, KERN_PROC_PID, static_cast<int>(Pid) };
		auto Size = sizeof(Info);
		return !sysctl(Mib, 4, &Info, &Size, nullptr, 0) && Size == sizeof(Info) && static_cast<DWORD>(Info.kp_proc.p_pid) == Pid;
	}

	static uint64_t start_id(kinfo_proc const& Info)
	{
		const auto& Time = Info.kp_proc.p_starttime;
		return static_cast<uint64_t>(Time.tv_sec) * 1'000'000 + static_cast<uint64_t>(Time.tv_usec);
	}

	std::optional<uint64_t> start_id(DWORD const Pid)
	{
		kinfo_proc Info{};
		if (!read_kinfo(Pid, Info))
			return {};

		return start_id(Info);
	}

	template<typename T>
	static bool read_info(DWORD const Pid, int const Flavor, uint64_t const Argument, T& Info)
	{
		return proc_pidinfo(static_cast<int>(Pid), Flavor, Argument, &Info, sizeof(Info)) == static_cast<int>(sizeof(Info));
	}

	// argc, the path, padding, arguments, environment. All but the first are null-terminated strings.
	static std::vector<std::string_view> read_strings(DWORD const Pid, std::vector<char>& Buffer, size_t& ArgumentsCount)
	{
		ArgumentsCount = 0;

		int MaxSize{};
		auto Size = sizeof(MaxSize);
		int MaxMib[]{ CTL_KERN, KERN_ARGMAX };
		if (sysctl(MaxMib, 2, &MaxSize, &Size, nullptr, 0) || MaxSize <= 0)
			return {};

		Buffer.resize(static_cast<size_t>(MaxSize));
		Size = Buffer.size();
		int Mib[]{ CTL_KERN, KERN_PROCARGS2, static_cast<int>(Pid) };
		int Count{};
		if (sysctl(Mib, 3, Buffer.data(), &Size, nullptr, 0) || Size <= sizeof(Count))
			return {};

		std::memcpy(&Count, Buffer.data(), sizeof(Count));
		std::string_view Data(Buffer.data() + sizeof(Count), Size - sizeof(Count));

		Data.remove_prefix(std::min(Data.find('\0'), Data.size()));
		Data.remove_prefix(std::min(Data.find_first_not_of('\0'), Data.size()));

		std::vector<std::string_view> Result;
		const auto ExpectedCount = static_cast<size_t>(std::max(Count, 0));

		while (!Data.empty())
		{
			const auto End = std::min(Data.find('\0'), Data.size());

			// The end of the environment. Arguments can be empty.
			if (!End && Result.size() >= ExpectedCount)
				break;

			Result.emplace_back(Data.substr(0, End));
			Data.remove_prefix(std::min(End + 1, Data.size()));
		}

		ArgumentsCount = std::min(ExpectedCount, Result.size());
		return Result;
	}

	// Mach time units are not nanoseconds on Apple Silicon
	static uint64_t from_mach_time(uint64_t const Value)
	{
		static const auto Info = []
		{
			mach_timebase_info_data_t Result{};
			if (mach_timebase_info(&Result) != KERN_SUCCESS || !Result.denom)
				Result = { 1, 1 };
			return Result;
		}();

		return static_cast<uint64_t>(static_cast<unsigned __int128>(Value) * Info.numer / Info.denom / 100);
	}

	bool read(DWORD const Pid, const ProcessPerfData*, ProcessPerfData& Data)
	{
		// Unlike proc_pidinfo, it works for the processes of other users
		kinfo_proc Info{};
		if (!read_kinfo(Pid, Info))
			return false;

		Data.dwProcessId = Pid;
		Data.StartId = start_id(Info);
		Data.CreationTime = Data.StartId? UnixEpoch + Data.StartId * 10 : 0;
		Data.dwCreatingPID = static_cast<DWORD>(Info.kp_eproc.e_ppid);
		Data.dwProcessPriority = static_cast<DWORD>(20 - Info.kp_proc.p_nice);
		Data.Bitness = Info.kp_proc.p_flag & P_LP64? 64 : 32;

		const auto Uid = Info.kp_eproc.e_ucred.cr_uid;
		Data.Owner = user_name(Uid);
		Data.Sid = std::to_wstring(Uid);

		if (const auto Session = getsid(static_cast<pid_t>(Pid)); Session >= 0)
			Data.SessionId = Session;

		char Path[PROC_PIDPATHINFO_MAXSIZE]{};
		if (proc_pidpath(static_cast<int>(Pid), Path, sizeof(Path)) > 0)
			Data.FullPath = posix::from_native(Path);

		std::vector<std::string> Arguments;
		{
			static thread_local std::vector<char> Buffer;
			size_t Count{};
			const auto Strings = read_strings(Pid, Buffer, Count);
			Arguments.assign(Strings.cbegin(), Strings.cbegin() + static_cast<ptrdiff_t>(Count));
		}

		if (!Arguments.empty())
			Data.CommandLine = command_line(Arguments);

		const std::string Name(Info.kp_proc.p_comm, strnlen(Info.kp_proc.p_comm, sizeof(Info.kp_proc.p_comm)));
		Data.ProcessName = full_name(Name, MAXCOMLEN - 1, Pid, Path, Arguments);

		if (proc_bsdinfo Bsd{}; read_info(Pid, PROC_PIDTBSDINFO, 0, Bsd))
			set_counter(Data, c_handles, Bsd.pbi_nfiles);

		if (proc_taskinfo Task{}; read_info(Pid, PROC_PIDTASKINFO, 0, Task))
		{
			Data.dwThreads = static_cast<DWORD>(Task.pti_threadnum);
			const auto User = from_mach_time(Task.pti_total_user), System = from_mach_time(Task.pti_total_system);
			set_counter(Data, c_total_time, User + System);
			set_counter(Data, c_system_time, System);
			set_counter(Data, c_user_time, User);
			set_counter(Data, c_working_set, Task.pti_resident_size);
			set_counter(Data, c_virtual, Task.pti_virtual_size);
			set_counter(Data, c_page_faults, static_cast<uint32_t>(Task.pti_faults));
		}

		rusage_info_v4 Usage{};
		if (!proc_pid_rusage(static_cast<int>(Pid), RUSAGE_INFO_V4, reinterpret_cast<rusage_info_t*>(&Usage)))
		{
			set_counter(Data, c_private, Usage.ri_phys_footprint);
			set_counter(Data, c_io_read_bytes, Usage.ri_diskio_bytesread);
			set_counter(Data, c_io_write_bytes, Usage.ri_diskio_byteswritten);
			set_counter(Data, c_io_bytes, Usage.ri_diskio_bytesread + Usage.ri_diskio_byteswritten);
		}

		return true;
	}

	std::wstring current_directory(DWORD const Pid)
	{
		proc_vnodepathinfo Info{};
		if (!read_info(Pid, PROC_PIDVNODEPATHINFO, 0, Info))
			return {};

		return posix::from_native(Info.pvi_cdir.vip_path);
	}

	std::vector<std::wstring> environment_names(DWORD const Pid)
	{
		std::vector<char> Buffer;
		size_t Count{};
		auto Strings = read_strings(Pid, Buffer, Count);
		Strings.erase(Strings.begin(), Strings.begin() + static_cast<ptrdiff_t>(Count));
		return names_only(Strings);
	}

	std::vector<module_info> modules(DWORD const Pid)
	{
		module_list Result;
		proc_regionwithpathinfo Info{};

		for (uint64_t Address = 0; read_info(Pid, PROC_PIDREGIONPATHINFO, Address, Info);)
		{
			const auto& Region = Info.prp_prinfo;
			if (*Info.prp_vip.vip_path)
				Result.add(Region.pri_address, Region.pri_size, (Region.pri_protection & 4) != 0, Info.prp_vip.vip_path); // VM_PROT_EXECUTE

			const auto Next = Region.pri_address + Region.pri_size;
			if (Next <= Address)
				break;

			Address = Next;
		}

		return Result.get();
	}

	std::vector<descriptor> descriptors(DWORD const Pid)
	{
		const auto Size = proc_pidinfo(static_cast<int>(Pid), PROC_PIDLISTFDS, 0, nullptr, 0);
		if (Size <= 0)
			return {};

		std::vector<proc_fdinfo> List(static_cast<size_t>(Size) / sizeof(proc_fdinfo) + 16);
		const auto ReadSize = proc_pidinfo(static_cast<int>(Pid), PROC_PIDLISTFDS, 0, List.data(), static_cast<int>(List.size() * sizeof(proc_fdinfo)));
		if (ReadSize <= 0)
			return {};

		List.resize(static_cast<size_t>(ReadSize) / sizeof(proc_fdinfo));
		std::ranges::sort(List, {}, &proc_fdinfo::proc_fd);

		std::vector<descriptor> Result;
		Result.reserve(List.size());

		for (const auto& i: List)
		{
			auto& Item = Result.emplace_back(descriptor{ i.proc_fd, 0, L"Other", {}, false });

			switch (i.proc_fdtype)
			{
			case PROX_FDTYPE_VNODE:
				Item.Type = L"File";
				if (vnode_fdinfowithpath Info{}; proc_pidfdinfo(static_cast<int>(Pid), i.proc_fd, PROC_PIDFDVNODEPATHINFO, &Info, sizeof(Info)) == static_cast<int>(sizeof(Info)))
				{
					Item.Flags = Info.pfi.fi_openflags;
					Item.Name = posix::from_native(Info.pvip.vip_path);
					Item.HasPath = !Item.Name.empty();
				}
				break;

			case PROX_FDTYPE_SOCKET: Item.Type = L"Socket"; break;
			case PROX_FDTYPE_PIPE:   Item.Type = L"Pipe"; break;
			case PROX_FDTYPE_KQUEUE: Item.Type = L"KQueue"; break;
			case PROX_FDTYPE_PSHM:   Item.Type = L"SharedMemory"; break;
			case PROX_FDTYPE_PSEM:   Item.Type = L"Semaphore"; break;
			default: break;
			}
		}

		return Result;
	}

	static bool set_nice(pid_t const Pid, int const Nice)
	{
		return !setpriority(PRIO_PROCESS, static_cast<id_t>(Pid), Nice);
	}

	static bool send_kill(pid_t const Pid, uint64_t const StartId)
	{
		if (start_id(static_cast<DWORD>(Pid)) != StartId)
		{
			errno = ESRCH;
			return false;
		}

		return !kill(Pid, SIGKILL);
	}

#else // Linux

	bool is_counter_supported(size_t const Index)
	{
		switch (Index)
		{
		case c_page_file_peak:
		case c_pool_nonpaged:
		case c_pool_paged:
		case c_io_other_bytes:
		case c_io_other_operations:
			return false;

		default:
			return true;
		}
	}

	static std::string proc_path(DWORD const Pid, const char* const Name)
	{
		return "/proc/" + std::to_string(Pid) + '/' + Name;
	}

	// The size of the files in procfs is not known beforehand
	static std::optional<std::string> read_file(std::string const& Name, size_t const MaxSize = std::string::npos)
	{
		const auto File = open(Name.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOCTTY);
		if (File < 0)
			return {};

		std::string Result;
		char Buffer[4096];

		while (Result.size() < MaxSize)
		{
			const auto Size = ::read(File, Buffer, std::min(sizeof(Buffer), MaxSize - Result.size()));
			if (Size < 0 && errno == EINTR)
				continue;

			if (Size < 0)
			{
				close(File);
				return {};
			}

			if (!Size)
				break;

			Result.append(Buffer, static_cast<size_t>(Size));
		}

		close(File);
		return Result;
	}

	static std::optional<std::string> read_link(std::string const& Name)
	{
		for (std::string Buffer(256, '\0');; Buffer.resize(Buffer.size() * 2))
		{
			const auto Size = readlink(Name.c_str(), Buffer.data(), Buffer.size());
			if (Size < 0)
				return {};

			if (static_cast<size_t>(Size) < Buffer.size())
			{
				Buffer.resize(static_cast<size_t>(Size));
				return Buffer;
			}
		}
	}

	static std::vector<std::string_view> split(std::string_view Str, char const Separator)
	{
		std::vector<std::string_view> Result;

		while (!Str.empty())
		{
			const auto End = std::min(Str.find(Separator), Str.size());
			Result.emplace_back(Str.substr(0, End));
			Str.remove_prefix(std::min(End + 1, Str.size()));
		}

		return Result;
	}

	// The names of files and directories that are numbers: processes, threads, descriptors
	static std::vector<DWORD> read_numbers(std::string const& Name)
	{
		const dir_ptr Dir(opendir(Name.c_str()));
		if (!Dir)
			return {};

		std::vector<DWORD> Result;

		while (const auto Entry = readdir(Dir.get()))
		{
			if (DWORD Value; parse(std::string_view(Entry->d_name), Value))
				Result.emplace_back(Value);
		}

		std::ranges::sort(Result);
		return Result;
	}

	// /proc/<pid>/stat: "pid (name) state ppid ...". The name can contain anything, including brackets and line breaks.
	struct stat_data
	{
		std::string Name;

		// See man proc_pid_stat, where the first one is pid
		enum
		{
			f_parent = 4,
			f_session = 6,
			f_minor_faults = 10,
			f_major_faults = 12,
			f_user_time = 14,
			f_system_time = 15,
			f_nice = 19,
			f_threads = 20,
			f_start_time = 22,
		};

		int64_t Fields[f_start_time + 1]{};
	};

	static std::optional<stat_data> read_stat(DWORD const Pid)
	{
		const auto Str = read_file(proc_path(Pid, "stat"));
		if (!Str)
			return {};

		const auto NameBegin = Str->find('('), NameEnd = Str->rfind(')');
		if (NameBegin == Str->npos || NameEnd == Str->npos || NameEnd < NameBegin || NameEnd + 4 > Str->size())
			return {};

		stat_data Result;
		Result.Name = Str->substr(NameBegin + 1, NameEnd - NameBegin - 1);

		const auto Fields = split(std::string_view(*Str).substr(NameEnd + 4), ' '); // ") S "
		for (size_t i = stat_data::f_parent; i != std::size(Result.Fields); ++i)
		{
			const auto Index = i - stat_data::f_parent;
			if (Index >= Fields.size() || !parse(Fields[Index], Result.Fields[i]))
				return {};
		}

		return Result;
	}

	std::vector<DWORD> enumerate()
	{
		return read_numbers("/proc");
	}

	std::optional<uint64_t> start_id(DWORD const Pid)
	{
		const auto Stat = read_stat(Pid);
		if (!Stat)
			return {};

		return static_cast<uint64_t>(Stat->Fields[stat_data::f_start_time]);
	}

	static uint64_t from_clock_ticks(int64_t const Ticks)
	{
		static const auto TicksPerSec = static_cast<uint64_t>(std::max(sysconf(_SC_CLK_TCK), 1L));
		return static_cast<uint64_t>(Ticks) * TicksPerSecond / TicksPerSec;
	}

	static uint64_t boot_time()
	{
		// Calculated once, otherwise the start time of the same process would be slightly different each time
		static const auto Result = []
		{
			timespec SinceBoot{};
			clock_gettime(CLOCK_BOOTTIME, &SinceBoot);
			return now() - (from_unix(SinceBoot) - UnixEpoch);
		}();

		return Result;
	}

	static void read_status(DWORD const Pid, ProcessPerfData& Data)
	{
		const auto Status = read_file(proc_path(Pid, "status"));
		if (!Status)
			return;

		std::unordered_map<std::string_view, std::string_view> Values;
		for (const auto& i: split(*Status, '\n'))
		{
			if (const auto Colon = i.find(':'); Colon != i.npos)
				Values.emplace(i.substr(0, Colon), i.substr(std::min(i.find_first_not_of(" \t", Colon + 1), i.size())));
		}

		if (const auto Uids = split(Values["Uid"], '\t'); Uids.size() > 1)
		{
			if (uid_t Uid; parse(Uids[1], Uid)) // Effective
			{
				Data.Owner = user_name(Uid);
				Data.Sid = std::to_wstring(Uid);
			}
		}

		// Kernel threads and zombies do not have any memory, 0 is the correct value for them
		const auto kilobytes = [&](std::string_view const Name)
		{
			const auto Str = Values[Name];
			uint64_t Value = 0;
			return parse(Str.substr(0, Str.find(' ')), Value)? Value * 1024 : 0;
		};

		const auto Swap = kilobytes("VmSwap"), Anonymous = kilobytes("RssAnon");
		set_counter(Data, c_page_file, Swap);
		set_counter(Data, c_working_set, kilobytes("VmRSS"));
		set_counter(Data, c_working_set_peak, kilobytes("VmHWM"));
		set_counter(Data, c_private, Anonymous + Swap);
		set_counter(Data, c_virtual, kilobytes("VmSize"));
		set_counter(Data, c_virtual_peak, kilobytes("VmPeak"));
		set_counter(Data, c_working_set_private, Anonymous);
	}

	static void read_io(DWORD const Pid, ProcessPerfData& Data)
	{
		const auto Io = read_file(proc_path(Pid, "io"));
		if (!Io)
			return;

		uint64_t ReadBytes{}, WriteBytes{}, Reads{}, Writes{};

		for (const auto& i: split(*Io, '\n'))
		{
			const auto Separator = i.find(": ");
			if (Separator == i.npos)
				continue;

			const auto Name = i.substr(0, Separator), Value = i.substr(Separator + 2);
			if (const auto Destination =
				Name == "rchar"? &ReadBytes :
				Name == "wchar"? &WriteBytes :
				Name == "syscr"? &Reads :
				Name == "syscw"? &Writes :
				nullptr)
				parse(Value, *Destination);
		}

		set_counter(Data, c_io_bytes, ReadBytes + WriteBytes);
		set_counter(Data, c_io_read_bytes, ReadBytes);
		set_counter(Data, c_io_write_bytes, WriteBytes);
		set_counter(Data, c_io_operations, Reads + Writes);
		set_counter(Data, c_io_read_operations, Reads);
		set_counter(Data, c_io_write_operations, Writes);
	}

	static int read_bitness(DWORD const Pid)
	{
		const auto Header = read_file(proc_path(Pid, "exe"), 5);
		if (!Header || Header->size() != 5 || !Header->starts_with("\x7f" "ELF"))
			return -1;

		return
			Header->back() == 1? 32 :
			Header->back() == 2? 64 :
			-1;
	}

	bool read(DWORD const Pid, const ProcessPerfData* const Old, ProcessPerfData& Data)
	{
		const auto Stat = read_stat(Pid);
		if (!Stat)
			return false;

		const auto& Fields = Stat->Fields;

		Data.dwProcessId = Pid;
		Data.StartId = static_cast<uint64_t>(Fields[stat_data::f_start_time]);
		Data.CreationTime = boot_time() + from_clock_ticks(Fields[stat_data::f_start_time]);
		Data.dwCreatingPID = static_cast<DWORD>(Fields[stat_data::f_parent]);
		Data.dwProcessPriority = static_cast<DWORD>(20 - Fields[stat_data::f_nice]);
		Data.dwThreads = static_cast<DWORD>(Fields[stat_data::f_threads]);
		Data.SessionId = static_cast<int>(Fields[stat_data::f_session]);

		const auto User = from_clock_ticks(Fields[stat_data::f_user_time]), System = from_clock_ticks(Fields[stat_data::f_system_time]);
		set_counter(Data, c_total_time, User + System);
		set_counter(Data, c_system_time, System);
		set_counter(Data, c_user_time, User);
		set_counter(Data, c_page_faults, static_cast<uint64_t>(Fields[stat_data::f_minor_faults] + Fields[stat_data::f_major_faults]));

		read_status(Pid, Data);
		read_io(Pid, Data);

		if (const dir_ptr Descriptors(opendir(proc_path(Pid, "fd").c_str())); Descriptors)
		{
			uint64_t Count = 0;
			while (const auto Entry = readdir(Descriptors.get()))
				Count += Entry->d_name[0] != '.';
			set_counter(Data, c_handles, Count);
		}

		const auto Path = read_link(proc_path(Pid, "exe"));
		if (Path)
		{
			Data.FullPath = posix::from_native(*Path);
			Data.Bitness = Old && Old->StartId == Data.StartId && Old->FullPath == Data.FullPath? Old->Bitness : read_bitness(Pid);
		}

		// Everything can change after exec, so it is not cached
		std::vector<std::string> Arguments;
		if (auto Str = read_file(proc_path(Pid, "cmdline")))
		{
			// A title instead of arguments is padded with nulls
			if (const auto End = Str->find('\0'); End != Str->npos && Str->find_first_not_of('\0', End) == Str->npos && Str->find(' ') < End)
				Str->resize(End);

			for (const auto& i: split(*Str, '\0'))
				Arguments.emplace_back(i);
		}

		if (!Arguments.empty())
			Data.CommandLine = command_line(Arguments);

		Data.ProcessName = full_name(Stat->Name, 15, Pid, Path? std::string_view(*Path) : std::string_view{}, Arguments);
		return true;
	}

	std::wstring current_directory(DWORD const Pid)
	{
		return posix::from_native(read_link(proc_path(Pid, "cwd")).value_or(""));
	}

	std::vector<std::wstring> environment_names(DWORD const Pid)
	{
		const auto Data = read_file(proc_path(Pid, "environ"));
		if (!Data)
			return {};

		return names_only(split(*Data, '\0'));
	}

	std::vector<module_info> modules(DWORD const Pid)
	{
		const auto Maps = read_file(proc_path(Pid, "maps"));
		if (!Maps)
			return {};

		module_list Result;

		// begin-end rwxp offset device inode      /path
		for (const auto& i: split(*Maps, '\n'))
		{
			const auto Path = i.find('/');
			const auto Dash = i.find('-'), Space = i.find(' ');
			if (Path == i.npos || Space == i.npos || Dash > Space || Space > Path)
				continue;

			uint64_t Begin, End;
			if (!parse(i.substr(0, Dash), Begin, 16) || !parse(i.substr(Dash + 1, Space - Dash - 1), End, 16))
				continue;

			Result.add(Begin, End - Begin, i.substr(Space + 1, 4).contains('x'), i.substr(Path));
		}

		return Result.get();
	}

	std::vector<descriptor> descriptors(DWORD const Pid)
	{
		std::vector<descriptor> Result;

		for (const auto i: read_numbers(proc_path(Pid, "fd")))
		{
			const auto Number = std::to_string(i);
			const auto Target = read_link(proc_path(Pid, "fd/") + Number);
			if (!Target)
				continue;

			unsigned Flags = 0;
			if (const auto Info = read_file(proc_path(Pid, "fdinfo/") + Number))
			{
				for (const auto& Line: split(*Info, '\n'))
				{
					if (Line.starts_with("flags:"))
						parse(Line.substr(std::min(Line.find_first_of("01234567"), Line.size())), Flags, 8);
				}
			}

			const auto Type =
				Target->starts_with("pipe:")? L"Pipe" :
				Target->starts_with("socket:")? L"Socket" :
				Target->starts_with("anon_inode:")? L"Anonymous" :
				Target->starts_with("/memfd:")? L"SharedMemory" :
				Target->starts_with("/dev/")? L"Device" :
				Target->starts_with("/")? L"File" :
				L"Other";

			Result.push_back({ static_cast<int>(i), Flags, Type, posix::from_native(*Target), Target->starts_with("/") });
		}

		return Result;
	}

	// In Linux it is a property of a thread, not of a process
	static bool set_nice(pid_t const Pid, int const Nice)
	{
		bool Result = false;

		for (const auto i: read_numbers(proc_path(static_cast<DWORD>(Pid), "task")))
		{
			if (!setpriority(PRIO_PROCESS, i, Nice))
				Result = true;
			else if (errno != ESRCH) // The thread is gone
				return false;
		}

		return Result;
	}

	static bool send_kill(pid_t const Pid, uint64_t const StartId)
	{
		// The descriptor always refers to the same process, so there is no race between the check and the signal
		const auto Descriptor = static_cast<int>(syscall(SYS_pidfd_open, Pid, 0));
		if (Descriptor < 0 && errno != ENOSYS)
			return false;

		bool Result = false;

		if (start_id(static_cast<DWORD>(Pid)) != StartId)
			errno = ESRCH;
		else if (Descriptor >= 0)
			Result = !syscall(SYS_pidfd_send_signal, Descriptor, SIGKILL, nullptr, 0);
		else
			Result = !kill(Pid, SIGKILL);

		if (Descriptor >= 0)
		{
			const auto Error = errno;
			close(Descriptor);
			errno = Error;
		}

		return Result;
	}

#endif

	// 0 and negative numbers mean groups of processes or even all of them, and _Total is -1. 1 is the init process.
	static bool is_valid_target(DWORD const Pid)
	{
		if (Pid > 1 && Pid <= static_cast<DWORD>(std::numeric_limits<int>::max()))
			return true;

		errno = EPERM;
		return false;
	}

	bool terminate(DWORD const Pid, uint64_t const StartId)
	{
		return is_valid_target(Pid) && send_kill(static_cast<pid_t>(Pid), StartId);
	}

	bool change_priority(DWORD const Pid, uint64_t const StartId, bool const Raise)
	{
		if (!is_valid_target(Pid))
			return false;

		if (start_id(Pid) != StartId)
		{
			errno = ESRCH;
			return false;
		}

		errno = 0;
		const auto Nice = getpriority(PRIO_PROCESS, static_cast<id_t>(Pid));
		if (Nice == -1 && errno)
			return false;

		// From idle to realtime, as the priority classes in Windows
		static constexpr int Levels[]{ 19, 10, 0, -5, -10, -20 };

		if (Raise)
		{
			const auto Iterator = std::ranges::find_if(Levels, [&](int const i){ return i < Nice; });
			return Iterator == std::cend(Levels) || set_nice(static_cast<pid_t>(Pid), *Iterator);
		}

		const auto Iterator = std::find_if(std::crbegin(Levels), std::crend(Levels), [&](int const i){ return i > Nice; });
		return Iterator == std::crend(Levels) || set_nice(static_cast<pid_t>(Pid), *Iterator);
	}
}

PerfThread::PerfThread(Plist* const Owner):
	m_Owner(Owner),
	DefaultBitness(static_cast<int>(sizeof(void*) * 8))
{
	for (size_t i = 0; i != std::size(Counters); ++i)
	{
		if (!process::is_counter_supported(i))
			continue;

		pf.dwCounterTitles[i] = 1;
		pf.CounterTypes[i] =
			Counters[i].Type == counter_type::duration? PERF_100NSEC_TIMER :
			std::wstring_view(Counters[i].Name).ends_with(L"/sec"sv)? PERF_COUNTER_BULK_COUNT :
			PERF_COUNTER_LARGE_RAWCOUNT;
	}

	Refresh();

	// Signals must be handled by the threads of Far
	sigset_t All, Old;
	sigfillset(&All);
	pthread_sigmask(SIG_SETMASK, &All, &Old);

	try
	{
		m_Thread = std::thread(&PerfThread::ThreadProc, this);
	}
	catch (const std::system_error&)
	{
		bOK = false;
	}

	pthread_sigmask(SIG_SETMASK, &Old, nullptr);
}

PerfThread::~PerfThread()
{
	{
		const std::scoped_lock Lock(m_EventMutex);
		m_Break = true;
	}
	m_Event.notify_all();

	if (m_Thread.joinable())
		m_Thread.join();
}

void PerfThread::lock()
{
	m_DataMutex.lock();
}

void PerfThread::unlock()
{
	m_DataMutex.unlock();
}

ProcessPerfData* PerfThread::GetProcessData(DWORD const Pid)
{
	const auto Iterator = m_ProcessesData.find(Pid);
	return Iterator != m_ProcessesData.end()? &Iterator->second : nullptr;
}

bool PerfThread::RefreshImpl()
{
	const auto Start = std::chrono::steady_clock::now();
	const auto DeltaMs = std::chrono::duration_cast<std::chrono::milliseconds>(Start - m_LastRefresh).count();
	const auto DeltaValid = m_LastRefresh != std::chrono::steady_clock::time_point{} && DeltaMs > 0;

	const auto Pids = process::enumerate();
	if (Pids.empty())
		return false;

	const auto ProcessorCount = std::max(sysconf(_SC_NPROCESSORS_ONLN), 1L);

	const auto calculate_results = [&](ProcessPerfData& Task, const ProcessPerfData* const Old)
	{
		for (size_t i = 0; i != std::size(Counters); ++i)
		{
			// For _Total the difference can be negative, e.g. if the process that was in the previous snapshot is gone.
			const auto Delta = Old && DeltaValid? std::max(Task.qwCounters[i] - Old->qwCounters[i], int64_t{}) : 0;

			switch (pf.CounterTypes[i])
			{
			case PERF_COUNTER_LARGE_RAWCOUNT:
				Task.qwResults[i] = Task.qwCounters[i];
				break;

			case PERF_100NSEC_TIMER:
				Task.qwResults[i] = Delta? Delta / (DeltaMs * 100) / ProcessorCount : 0;
				break;

			case PERF_COUNTER_BULK_COUNT:
				Task.qwResults[i] = Delta? Delta * 1000 / DeltaMs : 0;
				break;
			}
		}
	};

	// Nobody else changes m_ProcessesData, so it is safe to read it here without a lock
	decltype(m_ProcessesData) NewPData;
	NewPData.reserve(Pids.size() + 1);

	ProcessPerfData Total;
	Total.dwProcessId = static_cast<DWORD>(-1);
	Total.ProcessName = L"_Total"s;

	const auto Now = process::now();

	for (const auto Pid: Pids)
	{
		auto Old = GetProcessData(Pid);

		ProcessPerfData Task;
		if (!process::read(Pid, Old, Task))
			continue;

		// The pid has been reused
		if (Old && Old->StartId != Task.StartId)
			Old = {};

		if (Task.CreationTime && Task.CreationTime < Now)
			Task.dwElapsedTime = Now - Task.CreationTime;

		calculate_results(Task, Old);

		Total.dwThreads += Task.dwThreads;
		Total.Available |= Task.Available;
		for (size_t i = 0; i != std::size(Counters); ++i)
			Total.qwCounters[i] += Task.qwCounters[i];

		NewPData.emplace(Pid, std::move(Task));
	}

	calculate_results(Total, GetProcessData(Total.dwProcessId));
	NewPData.emplace(Total.dwProcessId, std::move(Total));

	{
		const std::scoped_lock l(*this);
		m_ProcessesData = std::move(NewPData);
	}

	m_LastRefresh = Start;
	dwLastRefreshTicks = static_cast<DWORD>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - Start).count());
	return true;
}

void PerfThread::Refresh()
{
	try
	{
		bOK = RefreshImpl();
	}
	catch (const std::exception&)
	{
		bOK = false;
	}
}

void PerfThread::ThreadProc()
{
	for (std::unique_lock Lock(m_EventMutex);;)
	{
		m_Event.wait_for(Lock, std::chrono::seconds(1), [&]{ return m_Break || m_Requested != m_Completed; });
		if (m_Break)
			break;

		const auto Serving = m_Requested;

		Lock.unlock();
		Refresh();
		Lock.lock();

		m_Completed = Serving;
		Lock.unlock();

		m_Event.notify_all();
		PsInfo.AdvControl(&MainGuid, ACTL_SYNCHRO, 0, m_Owner);

		Lock.lock();
	}
}

void PerfThread::AsyncReread()
{
	{
		const std::scoped_lock Lock(m_EventMutex);
		++m_Requested;
	}
	m_Event.notify_all();
}

void PerfThread::SyncReread()
{
	if (!m_Thread.joinable())
	{
		Refresh();
		return;
	}

	std::unique_lock Lock(m_EventMutex);
	const auto Ticket = ++m_Requested;
	m_Event.notify_all();
	m_Event.wait(Lock, [&]{ return m_Completed >= Ticket; });
}
