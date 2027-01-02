/*
exception_handler.cpp

*/
/*
Copyright © 2018 Far Group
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
#include "exception_handler.hpp"

// Internal:
#include "plugins.hpp"
#include "filepanels.hpp"
#include "manager.hpp"
#include "config.hpp"
#include "console.hpp"
#include "dialog.hpp"
#include "interf.hpp"
#include "lang.hpp"
#include "language.hpp"
#include "mix.hpp"
#include "strmix.hpp"
#include "tracer.hpp"
#include "pathmix.hpp"
#include "global.hpp"
#include "farversion.hpp"
#include "clipboard.hpp"
#include "eol.hpp"
#include "log.hpp"
#include "datetime.hpp"
#include "exception.hpp"
#ifdef _WIN32
#include "execute.hpp"
#endif
#include "FarDlgBuilder.hpp"

// Platform:
#include "platform.hpp"
#ifdef _WIN32
#include "platform.com.hpp"
#endif
#include "platform.debug.hpp"
#include "platform.env.hpp"
#include "platform.fs.hpp"
#ifdef _WIN32
#include "platform.imports.hpp"
#include "platform.process.hpp"
#else
#include "platform.security.hpp"
#include "platform.terminal.hpp"
#endif
#include "platform.version.hpp"

// Common:
#include "common/enum_substrings.hpp"
#include "common/expected.hpp"
#include "common/scope_exit.hpp"

// External:
#include "format.hpp"

#ifdef _WIN32
#include <crtdbg.h>
#else
#include <cfenv>
#include <csignal>
#include <filesystem>
#include <fstream>

#include <fcntl.h>
#include <poll.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __APPLE__
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <mach/mach.h>
#include <sys/ucontext.h> // <ucontext.h> is only for the deprecated functions
#else
#include <link.h>
#include <ucontext.h>
#endif
#endif

#if !LIBRARY(MSVC)
#include <cxxabi.h>
#endif

//----------------------------------------------------------------------------

#define BUGREPORT_NAME   "bug_report.txt"
#define MINIDUMP_NAME    "far.mdmp"
#define FULLDUMP_NAME    "far_full.mdmp"

#ifndef _WIN32
static constexpr auto CppExceptionName = L"C++ exception"sv;

class exception_context
{
public:
	NONCOPYABLE(exception_context);

	explicit exception_context(string_view const Name):
		m_Name(Name),
		m_ThreadId(os::get_current_thread_id()),
		m_ThreadName(os::debug::get_thread_name())
	{
	}

	// The exit code
	DWORD code() const noexcept { return EXIT_FAILURE; }
	string_view name() const noexcept { return m_Name; }
	auto thread_id() const noexcept { return m_ThreadId; }
	const auto& thread_name() const noexcept { return m_ThreadName; }

private:
	string_view m_Name;
	DWORD m_ThreadId;
	string m_ThreadName;
};

// For the exceptions that are caught in one place and thrown again in another, see far_wrapper_exception
struct exception_origin
{
	DWORD ThreadId;
	string ThreadName;
	std::vector<os::debug::stack_frame> Stack;
};
#else
class exception_context
{
public:
	NONCOPYABLE(exception_context);

	explicit exception_context(EXCEPTION_POINTERS const& Pointers) noexcept:
		m_ExceptionRecord(*Pointers.ExceptionRecord),
		m_ContextRecord(*Pointers.ContextRecord),
		m_ThreadHandle(os::OpenCurrentThread()),
		m_ThreadId(GetCurrentThreadId())
	{
	}

	auto code() const noexcept { return m_ExceptionRecord.ExceptionCode; }
	const auto& exception_record() const noexcept { return m_ExceptionRecord; }
	const auto& context_record() const noexcept { return m_ContextRecord; }
	auto thread_handle() const noexcept { return m_ThreadHandle.native_handle(); }
	auto thread_id() const noexcept { return m_ThreadId; }

private:
	EXCEPTION_RECORD m_ExceptionRecord;
	CONTEXT m_ContextRecord;
	os::handle m_ThreadHandle;
	DWORD m_ThreadId;
};

class seh_exception_context: public exception_context
{
public:
	NONMOVABLE(seh_exception_context);

	using exception_context::exception_context;

	~seh_exception_context()
	{
		ResumeThread(thread_handle());
	}
};
#endif

static bool HandleCppExceptions = true;
// Atomic: signal handlers read it
static std::atomic_bool HandleSehExceptions = true;
static bool ForceStderrExceptionUI = false;

// Atomic: signal handlers read it
static std::atomic_bool s_ReportToStdErr = false;
static_assert(std::atomic_bool::is_always_lock_free);

// On CI we can't access the filesystem, so just drop everything to stderr.
void report_to_stderr()
{
	s_ReportToStdErr = true;
}

[[noreturn]]
static void terminate_process(int const ExitCode)
{
#ifdef _WIN32
	os::process::terminate(ExitCode);
#else
	// The same idea as in os::process::terminate: no destructors, no atexit.
	// The only thing that will not be cleaned up by the system is the terminal.
	sigset_t Signals;
	sigfillset(&Signals);
	pthread_sigmask(SIG_BLOCK, &Signals, {});
	os::terminal::leave_on_crash();
	_exit(ExitCode);
#endif
}

#ifndef _WIN32
// Hardware faults and abort().
// A signal can interrupt anything, e.g. malloc(), so everything here must be async-signal-safe:
// no allocations, locks, stdio, logs and dialogs. Hence only a short report. C++ exceptions are not handled here.
namespace crash
{
	static std::array<char, PATH_MAX> s_Location;
	// The handler must not see a half-written location
	static std::atomic_bool s_IsLocationSet;

	// Only informational, so it can be truncated
	static std::array<char, 256> s_Version;

	// A part of the path is a different path, so it is all or nothing. Without the location the report goes to stderr.
	static bool set_location(std::string_view const Location)
	{
		s_IsLocationSet = false;

		if (Location.empty() || Location.size() >= s_Location.size())
			return false;

		*std::ranges::copy(Location, s_Location.begin()).out = '\0';
		s_IsLocationSet = true;
		return true;
	}

	static void set_version(std::string_view const Version)
	{
		*std::ranges::copy(Version.substr(0, s_Version.size() - 1), s_Version.begin()).out = '\0';
	}

	class text
	{
	public:
		text& operator<<(std::string_view const Str)
		{
			const auto Size = std::min(Str.size(), m_Data.size() - 1 - m_Size);
			m_IsTruncated = m_IsTruncated || Size != Str.size();
			std::ranges::copy(Str.substr(0, Size), m_Data.begin() + m_Size);
			m_Size += Size;
			m_Data[m_Size] = '\0';
			return *this;
		}

		text& number(unsigned long long Value, unsigned const Base = 10)
		{
			char Buffer[std::numeric_limits<unsigned long long>::digits10 + 1];
			auto Begin = std::end(Buffer);

			do
			{
				*--Begin = "0123456789ABCDEF"[Value % Base];
				Value /= Base;
			}
			while (Value);

			return *this << std::string_view(Begin, std::end(Buffer));
		}

		text& hex(unsigned long long const Value)
		{
			return (*this << "0x"sv).number(Value, 16);
		}

		const char* c_str() const { return m_Data.data(); }
		size_t size() const { return m_Size; }
		bool is_truncated() const { return m_IsTruncated; }

		bool write(int const Descriptor) const
		{
			for (std::string_view Tail(m_Data.data(), m_Size); !Tail.empty(); )
			{
				const auto Written = ::write(Descriptor, Tail.data(), Tail.size());
				if (Written > 0)
				{
					Tail.remove_prefix(Written);
					continue;
				}

				if (!Written)
					return false;

				if (errno == EINTR)
					continue;

				// Another process that uses the same terminal can make it non-blocking. Do not wait forever.
				if (pollfd Poll{ Descriptor, POLLOUT, 0 }; errno != EAGAIN || poll(&Poll, 1, 1000) <= 0)
					return false;
			}

			return true;
		}

	private:
		std::array<char, PATH_MAX + 1024> m_Data{};
		size_t m_Size{};
		bool m_IsTruncated{};
	};

	static std::string_view signal_name(int const Signal)
	{
		switch (Signal)
		{
		case SIGABRT: return "SIGABRT"sv;
		case SIGBUS:  return "SIGBUS"sv;
		case SIGFPE:  return "SIGFPE"sv;
		case SIGILL:  return "SIGILL"sv;
		case SIGSEGV: return "SIGSEGV"sv;
		default:      return "signal"sv;
		}
	}

	static int open_report(text& Path)
	{
		if (!s_IsLocationSet)
			return -1;

		timespec Time{};
		clock_gettime(CLOCK_REALTIME, &Time);

		Path << s_Location.data() << "/CrashLogs"sv;
		// Most likely it already exists. If there is any other reason, open will fail too.
		mkdir(Path.c_str(), S_IRWXU);

		(Path << "/crash_"sv).number(Time.tv_sec);
		(Path << "_"sv).number(getpid()) << ".txt"sv;

		// If it is longer than PATH_MAX, open will fail
		if (Path.is_truncated())
			return -1;

		return open(Path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, S_IRUSR | S_IWUSR);
	}

#ifdef __APPLE__
	// Unlike in Linux, si_code is not reliable: the kernel fills it as if it were a fault even if someone has sent the signal, and it can be 0 for a real fault.
	static bool is_sent(int const Signal, [[maybe_unused]] ucontext_t const& Context)
	{
		if (Signal == SIGABRT)
			return true;

#ifdef __aarch64__
		// The reason of the last transition to the kernel. If it is a system call, there was no fault.
		constexpr auto ExceptionClassSvc = 0x15;
		return ((Context.uc_mcontext->__es.__esr >> 26) & 0x3F) == ExceptionClassSvc;
#else
		return false;
#endif
	}
#endif

	// Only what the kernel has given to us.
	// No stack: backtrace() and backtrace_symbols_fd() are not async-signal-safe, they can take the locks of the loader.
	static void write_report(int const Signal, siginfo_t const& Info, [[maybe_unused]] ucontext_t const& Context)
	{
		text Report;
		((Report << "Far:     "sv << s_Version.data() << "\nSignal:  "sv << signal_name(Signal) << " ("sv).number(Signal) << "), code "sv);

		if (Info.si_code < 0)
			(Report << "-"sv).number(-static_cast<long long>(Info.si_code));
		else
			Report.number(Info.si_code);

#ifdef __APPLE__
		if (is_sent(Signal, Context))
			(Report << "\nSender:  process "sv).number(Info.si_pid);
		else
			(Report << "\nAddress: "sv).hex(std::bit_cast<uintptr_t>(Info.si_addr));
#else
		// A positive code means that it comes from the kernel. Otherwise someone has sent it, and there is no address.
		if (Info.si_code == SI_KERNEL)
			Report << "\nAddress: unknown"sv;
		else if (Info.si_code > 0)
			(Report << "\nAddress: "sv).hex(std::bit_cast<uintptr_t>(Info.si_addr));
		else if (Info.si_code == SI_USER || Info.si_code == SI_TKILL || Info.si_code == SI_QUEUE)
			(Report << "\nSender:  process "sv).number(Info.si_pid);
#endif

		(Report << "\nThread:  "sv).number(os::get_current_thread_id());
		(Report << " of process "sv).number(getpid());

		// The general purpose registers can hold pieces of user data, e.g. of a password, so only those that cannot
#ifdef __APPLE__
		const auto& Registers = Context.uc_mcontext->__ss;
#ifdef __aarch64__
		(Report << "\nPC:      "sv).hex(arm_thread_state64_get_pc(Registers));
		(Report << "\nSP:      "sv).hex(arm_thread_state64_get_sp(Registers));
		(Report << "\nPSTATE:  "sv).hex(Registers.__cpsr);
#else
		(Report << "\nRIP:     "sv).hex(Registers.__rip);
		(Report << "\nRSP:     "sv).hex(Registers.__rsp);
		(Report << "\nEFLAGS:  "sv).hex(Registers.__rflags);
#endif
#elif defined(__x86_64__)
		(Report << "\nRIP:     "sv).hex(Context.uc_mcontext.gregs[REG_RIP]);
		(Report << "\nRSP:     "sv).hex(Context.uc_mcontext.gregs[REG_RSP]);
		(Report << "\nEFLAGS:  "sv).hex(Context.uc_mcontext.gregs[REG_EFL]);
#elif defined(__aarch64__)
		(Report << "\nPC:      "sv).hex(Context.uc_mcontext.pc);
		(Report << "\nSP:      "sv).hex(Context.uc_mcontext.sp);
		(Report << "\nPSTATE:  "sv).hex(Context.uc_mcontext.pstate);
#endif
		Report << "\n"sv;

		text Path;
		const auto File = s_ReportToStdErr? -1 : open_report(Path);
		auto IsOnDisk = File >= 0 && Report.write(File);

		if (File >= 0 && close(File))
			IsOnDisk = false;

		text Message;
		Message << "\nFar Manager: fatal signal "sv << signal_name(Signal);
		if (IsOnDisk)
			Message << ", see "sv << Path.c_str();
		(Message << "\n"sv).write(STDERR_FILENO);

		// There is no file or it is incomplete, e.g. the disk is full
		if (!IsOnDisk)
			Report.write(STDERR_FILENO);
	}

	static std::atomic<pid_t> s_Thread;
	static_assert(std::atomic<pid_t>::is_always_lock_free);

	static void handler(int const Signal, siginfo_t* const Info, void* const Context)
	{
		const auto ThisThread = static_cast<pid_t>(os::get_current_thread_id());

		if (pid_t Thread{}; s_Thread.compare_exchange_strong(Thread, ThisThread))
		{
			// If nobody reads our stderr or the file is too large, these would be pending until we return,
			// and then the process could be killed by them rather than by the original signal.
			struct sigaction Ignore{};
			Ignore.sa_handler = SIG_IGN;
			sigaction(SIGPIPE, &Ignore, {});
			sigaction(SIGXFSZ, &Ignore, {});

			// The terminal leaves the fatal signals to us
			os::terminal::leave_on_crash();

			if (HandleSehExceptions)
				write_report(Signal, *Info, *static_cast<ucontext_t const*>(Context));
		}
		else if (Thread != ThisThread)
		{
			// Another thread is already on it, and the whole process is about to end
			for (;;)
				pause();
		}

		// The exit status and the core dump, if it is enabled, must be the same as without us
		struct sigaction Default{};
		Default.sa_handler = SIG_DFL;
		sigaction(Signal, &Default, {});

#ifdef __APPLE__
		// It is not known for sure if it is a real fault, see is_sent.
		// The signal is blocked now, so it will be delivered when we return, which is the same as another fault.
		raise(Signal);
#else
		// A real fault will happen again as soon as we return
		if (Info->si_code <= 0 || Signal == SIGABRT)
			raise(Signal);
#endif
	}

	struct signal_state
	{
		bool Installed;
		struct sigaction Previous;
	};

	static std::array<signal_state, NSIG> s_Signals;

	// Without a separate stack a stack overflow cannot be handled at all. It is set only for the current, i.e. main thread.
	alignas(16) static std::array<std::byte, 64 * 1024> s_Stack;

	static bool is_ours(struct sigaction const& Action)
	{
		return Action.sa_flags & SA_SIGINFO && Action.sa_sigaction == handler;
	}

	static void install(std::span<int const> const Signals)
	{
		set_version(encoding::utf8::get_bytes(build::version_string()));

		if (stack_t Stack; !sigaltstack({}, &Stack) && Stack.ss_flags & SS_DISABLE)
		{
			Stack = {};
			Stack.ss_sp = s_Stack.data();
			Stack.ss_size = s_Stack.size();
			if (sigaltstack(&Stack, {}))
				LOGWARNING(L"sigaltstack(): {}"sv, os::last_error());
		}

		for (const auto i: Signals)
		{
			auto& State = s_Signals[i];

			if (State.Installed || sigaction(i, {}, &State.Previous))
				continue;

			// A sanitizer, a test framework, or the terminal if it is already active
			if (State.Previous.sa_flags & SA_SIGINFO || State.Previous.sa_handler != SIG_DFL)
				continue;

			struct sigaction Action{};
			Action.sa_sigaction = handler;
			Action.sa_flags = SA_SIGINFO | SA_ONSTACK;
			sigfillset(&Action.sa_mask);

			State.Installed = !sigaction(i, &Action, {});
		}
	}

	static void uninstall(std::span<int const> const Signals)
	{
		for (const auto i: Signals)
		{
			auto& State = s_Signals[i];

			if (!State.Installed)
				continue;

			// Someone could have replaced it since then
			if (struct sigaction Current; !sigaction(i, {}, &Current) && is_ours(Current))
				sigaction(i, &State.Previous, {});

			State.Installed = false;
		}

		// The alternative stack is static and harmless, other handlers can still be using it
	}
}
#endif

#ifdef _WIN32
static wchar_t s_ReportLocation[MAX_PATH];
#else
// A character takes at least one byte, so everything that fits in the native buffer fits here too
static wchar_t s_ReportLocation[PATH_MAX];
static std::atomic_bool s_IsReportLocationTooLong;
#endif

// We can crash in the cleanup phase when profile paths are already destroyed.
// Keeping the location in a static buffer increases the chance of using the proper path.
void set_report_location(string_view Directory)
{
#ifndef _WIN32
	// The handler of fatal signals cannot convert it
	if (!crash::set_location(os::fs::to_native(Directory)))
	{
		// Not the previous one and not a part of this one: all the reports go to stderr
		*s_ReportLocation = L'\0';
		s_IsReportLocationTooLong = !Directory.empty();

		if (s_IsReportLocationTooLong)
			LOGWARNING(L"The path is too long, crash reports will be written to stderr: {}"sv, Directory);

		return;
	}

	s_IsReportLocationTooLong = false;
#endif

	if (Directory.size() < std::size(s_ReportLocation))
	{
		*std::ranges::copy(Directory, s_ReportLocation).out = L'\0';
	}
}

static bool is_report_to_stderr()
{
#ifndef _WIN32
	if (s_IsReportLocationTooLong)
		return true;
#endif

	return s_ReportToStdErr;
}

void disable_exception_handling()
{
	if (!HandleCppExceptions && !HandleSehExceptions)
		return;

	HandleCppExceptions = false;
	HandleSehExceptions = false;

	LOGWARNING(L"Exception handling disabled"sv);
}

bool is_exception_handling_enabled()
{
	return HandleCppExceptions && HandleSehExceptions;
}

static std::atomic_bool s_ExceptionHandlingInprogress{};
bool exception_handling_in_progress()
{
	return s_ExceptionHandlingInprogress;
}

void force_stderr_exception_ui(bool const Force)
{
	ForceStderrExceptionUI = Force;
}

#ifdef _WIN32
static constexpr NTSTATUS make_far_ntstatus(uint16_t const Number)
{
	// https://docs.microsoft.com/en-us/openspecs/windows_protocols/ms-erref/87fba13e-bf06-450e-83b1-9241dc81e781

	// These codes are used purely internally (so far), so we don't really need to do all this.
	// However, why not.

	const unsigned Severity = STATUS_SEVERITY_ERROR;

	const auto FarMagic =
		'F' << 16 |
		'A' << 8 |
		'R' << 0;

	const auto FarMagicCompressed =
		(FarMagic & 0x00FFF000) >> 12 ^
		(FarMagic & 0x00000FFF) >> 0;

	const auto FarFacility = FarMagicCompressed;

	return
		Severity    << 30 |
		1           << 29 |
		FarFacility << 16 |
		Number      << 0;
}

static constexpr NTSTATUS visual_cpp_exception(unsigned const Severity, unsigned const Error)
{
	return Severity | FACILITY_VISUALCPP << 16 | Error;
}

static constexpr NTSTATUS
	EH_EXCEPTION_NUMBER           = os::debug::EH_EXCEPTION_NUMBER,
	EH_DELAYLOAD_MODULE           = visual_cpp_exception(ERROR_SEVERITY_ERROR, ERROR_MOD_NOT_FOUND),
	EH_DELAYLOAD_PROCEDURE        = visual_cpp_exception(ERROR_SEVERITY_ERROR, ERROR_PROC_NOT_FOUND),
	EH_CLR_EXCEPTION              = 0xE0434352, // 'CCR'
	EH_SANITIZER                  = 0xE073616E, // 'san'
	EH_SANITIZER_ASAN             = EH_SANITIZER + 1,

	// Far-specific codes
	STATUS_FAR_ABORT              = make_far_ntstatus(0),
	STATUS_FAR_THREAD_RETHROW     = make_far_ntstatus(1);
#endif

static const auto DoubleSeparator = L"======================================================================"sv;
static const auto Separator       = L"----------------------------------------------------------------------"sv;
static const auto ColumnSeparator = L" | "sv;

static void make_header(string_view const Message, function_ref<void(string_view)> const Consumer)
{
	Consumer({});

	Consumer(DoubleSeparator);
	Consumer(Message);
	Consumer(DoubleSeparator);
}

static void make_subheader(string_view const Message, function_ref<void(string_view)> const Consumer)
{
	Consumer({});

	Consumer(Separator);
	Consumer(Message);
	Consumer(Separator);
}

static string get_report_location()
{
	const auto SubDir = unique_name();

	string_view ReportLocationBase =
		Global? Global->Opt->LocalProfilePath :
		*s_ReportLocation? s_ReportLocation :
		L"."sv;

	if (const auto CrashLogs = path::join(ReportLocationBase, L"CrashLogs"); os::fs::is_directory(CrashLogs) || os::fs::create_directory(CrashLogs))
	{
		if (const auto Path = path::join(CrashLogs, SubDir); os::fs::create_directory(Path))
		{
			return Path;
		}
	}

	if (string TempPath; os::fs::GetTempPath(TempPath))
	{
		if (const auto Path = path::join(TempPath, SubDir); os::fs::create_directory(Path))
		{
			return Path;
		}
	}

	if (os::fs::create_directory(SubDir))
		return SubDir;

	return L"."s;
}

#ifndef _WIN32
// The report contains paths, so it is only for the user, regardless of umask and where it is.
// Never overwrites anything and does not follow links: it can be in /tmp.
static bool write_private_file(string_view const FullPath, std::string_view const Data)
{
	const auto Descriptor = open(os::fs::to_native(FullPath).c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, S_IRUSR | S_IWUSR);
	if (Descriptor < 0)
	{
		const auto LastError = os::last_error();
		LOGERROR(L"Error opening {}: {}"sv, FullPath, LastError);
		return false;
	}

	SCOPE_EXIT{ close(Descriptor); };

	for (auto Tail = Data; !Tail.empty(); )
	{
		const auto Written = ::write(Descriptor, Tail.data(), Tail.size());
		if (Written > 0)
		{
			Tail.remove_prefix(Written);
			continue;
		}

		if (Written < 0 && errno == EINTR)
			continue;

		const auto LastError = os::last_error();
		LOGERROR(L"Error writing to {}: {}"sv, FullPath, LastError);
		return false;
	}

	return true;
}

static bool write_readme(string_view const FullPath)
{
	return write_private_file(FullPath,
		"Please send " BUGREPORT_NAME " to the developers:\n"
		"\n"
		"  https://github.com/FarGroup/FarManager/issues\n"
		"  https://bugs.farmanager.com\n"
		"  https://forum.farmanager.com/viewforum.php?f=37\n"
		"  https://forum.farmanager.com/viewforum.php?f=9\n"
		"\n"
		"Please include the steps needed to reproduce the problem\n"
		"and any other potentially useful information.\n"
		"\n"
		"It contains file paths, please check it before sending.\n"sv);
}

static bool write_report(string_view const Data, string_view const FullPath)
{
	return write_private_file(FullPath, encoding::utf8::get_bytes(Data));
}
#else
static bool write_readme(string_view const FullPath)
{
	os::fs::file const File(FullPath, GENERIC_WRITE, os::fs::file_share_read, nullptr, CREATE_ALWAYS);
	if (!File)
	{
		const auto LastError = os::last_error();
		LOGERROR(L"Error opening {}: {}"sv, FullPath, LastError);
		return false;
	}

#define EOL "\r\n"

	// English text, ANSI will do fine.
	const auto Data =
		"Please send " BUGREPORT_NAME " and " MINIDUMP_NAME " to the developers:" EOL
		EOL
		"  https://github.com/FarGroup/FarManager/issues" EOL
		"  https://bugs.farmanager.com" EOL
		"  https://forum.farmanager.com/viewforum.php?f=37" EOL
		"  https://forum.farmanager.com/viewforum.php?f=9" EOL
		EOL
		"Please include the steps needed to reproduce the problem" EOL
		"and any other potentially useful information." EOL
		EOL
		"------------------------------------------------------------" EOL
		"DO NOT SHARE " FULLDUMP_NAME " UNLESS EXPLICITLY ASKED TO DO SO." EOL
		"It could contain sensitive data." EOL
		"------------------------------------------------------------" EOL
		""sv;

#undef EOL

	if (File.Write(Data.data(), Data.size() * sizeof(Data[0])))
		return true;

	const auto LastError = os::last_error();
	LOGERROR(L"Error writing to {}: {}"sv, FullPath, LastError);
	return false;
}

static bool write_report(string_view const Data, string_view const FullPath)
{
	os::fs::file const File(FullPath, GENERIC_WRITE, os::fs::file_share_read, nullptr, CREATE_ALWAYS);
	if (!File)
	{
		const auto LastError = os::last_error();
		LOGERROR(L"Error opening {}: {}"sv, FullPath, LastError);
		return false;
	}

	if (File.Write(Data.data(), Data.size() * sizeof(decltype(Data)::value_type)))
		return true;

	const auto LastError = os::last_error();
	LOGERROR(L"Error writing to {}: {}"sv, FullPath, LastError);
	return false;
}
#endif

#ifdef _WIN32
static bool write_minidump(const exception_context& Context, string_view const FullPath, MINIDUMP_TYPE const Type)
{
#ifdef _DEBUG
	if (Type & MiniDumpWithFullMemory)
		return false;
#endif

	if (!os::imports.MiniDumpWriteDump)
		return false;

	const os::fs::file DumpFile(FullPath, GENERIC_WRITE, os::fs::file_share_read, nullptr, CREATE_ALWAYS);
	if (!DumpFile)
	{
		const auto LastError = os::last_error();
		LOGERROR(L"Error opening {}: {}"sv, FullPath, LastError);
		return false;
	}

	auto ExceptionRecord = Context.exception_record();
	auto ContextRecord = Context.context_record();
	EXCEPTION_POINTERS Pointers{ &ExceptionRecord, &ContextRecord };
	MINIDUMP_EXCEPTION_INFORMATION Mei{ Context.thread_id(), &Pointers };

	// https://docs.microsoft.com/en-us/windows/win32/api/minidumpapiset/nf-minidumpapiset-minidumpwritedump#remarks
	// MiniDumpWriteDump may not produce a valid stack trace for the calling thread.
	// You can call the function from a new worker thread and filter this worker thread from the dump.

	bool Result = false;
	os::thread([&]
	{
		struct writer_context
		{
			DWORD const ThreadId{ GetCurrentThreadId() };

			static BOOL WINAPI callback(void* const Param, MINIDUMP_CALLBACK_INPUT* const Input, MINIDUMP_CALLBACK_OUTPUT*)
			{
				const auto& Ctx = *static_cast<writer_context const*>(Param);

				if (Input->CallbackType == IncludeThreadCallback && Input->IncludeThread.ThreadId == Ctx.ThreadId)
					return FALSE;

				return TRUE;
			}
		}
		WriterContext;

		MINIDUMP_CALLBACK_INFORMATION Mci
		{
			&writer_context::callback,
			&WriterContext
		};

		auto DegradedType = Type;

		for (;;)
		{
			Result = os::imports.MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), DumpFile.get().native_handle(), DegradedType, &Mei, {}, &Mci) != FALSE;
			if (Result)
			{
				if (DegradedType != Type)
					LOGWARNING(L"MiniDumpWriteDump(): requested: 0x{:08X}, accepted: 0x{:08X}, rejected: 0x{:08X}"sv, Type, DegradedType, Type & ~DegradedType);

				break;
			}

			if (!any_of(static_cast<int>(os::last_error().Win32Error), ERROR_INVALID_PARAMETER, E_INVALIDARG))
				break;

			// 1. Each version of dbghelp.dll has its own set of supported flags and rejects everything else.
			// 2. It is not possible to reliably determine the version of dbghelp.dll.
			// As retarded as it gets.

			// The best we can do is try over and over, dropping the flags one by one from newest to oldest.
			DegradedType = static_cast<MINIDUMP_TYPE>(DegradedType & ~bit(std::bit_width(static_cast<uint32_t>(DegradedType)) - 1));
		}
	});

	return Result;
}

static void read_modules(std::span<HMODULE const> const Modules, string& To, string_view const Eol)
{
	string Name;
	os::version::file_version FileVersion;

	for (const auto& i: Modules)
	{
		if (MODULEINFO Info; GetModuleInformation(GetCurrentProcess(), i, &Info, sizeof(Info)))
			far::format_to(To, L"{} - {}"sv, str(Info.lpBaseOfDll), str(std::bit_cast<void*>(std::bit_cast<uintptr_t>(Info.lpBaseOfDll) + Info.SizeOfImage)));
		else
			To += str(static_cast<void const*>(i));

		if (!os::fs::get_module_file_name({}, i, Name))
		{
			append(To, ColumnSeparator, os::last_error().to_string(), Eol);
			continue;
		}

		append(To, ColumnSeparator, Name);

		if (!FileVersion.read(Name))
		{
			append(To, ColumnSeparator, os::last_error().Win32ErrorStr(), Eol);
			continue;
		}

		if (const auto Description = FileVersion.description(); !Description.empty())
			append(To, ColumnSeparator, Description);

		if (const auto Version = FileVersion.version(); !Version.empty())
			append(To, ColumnSeparator, Version);
		else
			append(To, ColumnSeparator, os::last_error().Win32ErrorStr());

		To += Eol;
	}
}

static void read_modules(string& To, string_view const Eol)
{
	HMODULE ModulesStatic[1024];
	std::vector<HMODULE> ModulesDynamic;

	auto Data = ModulesStatic;
	DWORD Size = sizeof(ModulesStatic);
	DWORD Needed = 0;

	for (;;)
	{
		if (!EnumProcessModules(GetCurrentProcess(), Data, Size, &Needed))
		{
			const auto LastError = os::last_error();
			far::format_to(To, L"{}"sv, LastError);
			LOGWARNING(L"EnumProcessModules(): {}"sv, LastError);
			return;
		}

		if (Needed <= Size)
			return read_modules({ Data, Needed / sizeof(HMODULE) }, To, Eol);

		ModulesDynamic.resize(Needed / sizeof(HMODULE));
		Data = ModulesDynamic.data();
		Size = Needed;
	}
}

static void read_env(string& To, string_view const Eol)
{
	const os::env::provider::strings EnvStrings;
	for (const auto& i: enum_substrings(EnvStrings.data()))
	{
		if (starts_with_icase(i, L"FAR"sv))
		{
			append(To, i, Eol);
		}
	}
}
#endif

static string self_version()
{
	const auto Version = far::format(L"{} {}"sv, version_to_string(build::version()), build::platform());
	const auto ScmRevision = build::scm_revision();
	return ScmRevision.empty()? Version : Version + far::format(L" ({:.7})"sv, ScmRevision);
}

static string file_timestamp()
{
	os::fs::find_data Data;
	const auto& ModuleName = Global? Global->g_strFarModuleName : os::fs::get_current_process_file_name();

	if (!os::fs::get_find_data(ModuleName, Data))
	{
		const auto LastError = os::last_error();
		LOGWARNING(L"get_find_data({}): {}"sv, ModuleName, LastError);
		return LastError.to_string();
	}

	return timestamp(Data.LastWriteTime);
}

static string system_timestamp()
{
	return timestamp(os::chrono::nt_clock::now());
}

static string local_timestamp()
{
	os::chrono::local_time LocalTime;
	if (!os::chrono::timepoint_to_localtime(os::chrono::nt_clock::now(), LocalTime))
		return {};

	return far::format(L"{} {}"sv, timestamp(LocalTime), MkStrFTime(L"%z, %Z"sv));
}

#ifdef _WIN32
static void read_registers(string& To, CONTEXT const& Context, string_view const Eol)
{
	const auto r = [&](string_view const Name, auto const Value)
	{
		far::format_to(To, L"{:3} = {:0{}X}{}"sv, Name, Value, sizeof(Value) * 2, Eol);
	};

#if defined _M_X64
	r(L"RAX"sv, Context.Rax);
	r(L"RBX"sv, Context.Rbx);
	r(L"RCX"sv, Context.Rcx);
	r(L"RDX"sv, Context.Rdx);
	r(L"RSI"sv, Context.Rsi);
	r(L"RDI"sv, Context.Rdi);
	r(L"R8 "sv, Context.R8);
	r(L"R9 "sv, Context.R9);
	r(L"R10"sv, Context.R10);
	r(L"R11"sv, Context.R11);
	r(L"R12"sv, Context.R12);
	r(L"R13"sv, Context.R13);
	r(L"R14"sv, Context.R14);
	r(L"R15"sv, Context.R15);
	r(L"RIP"sv, Context.Rip);
	r(L"RSP"sv, Context.Rsp);
	r(L"RBP"sv, Context.Rbp);
	r(L"EFL"sv, Context.EFlags);
#elif defined _M_IX86
	r(L"EAX"sv, Context.Eax);
	r(L"EBX"sv, Context.Ebx);
	r(L"ECX"sv, Context.Ecx);
	r(L"EDX"sv, Context.Edx);
	r(L"ESI"sv, Context.Esi);
	r(L"EDI"sv, Context.Edi);
	r(L"EIP"sv, Context.Eip);
	r(L"ESP"sv, Context.Esp);
	r(L"EBP"sv, Context.Ebp);
	r(L"EFL"sv, Context.EFlags);
#elif defined _M_ARM64
	r(L"X0 "sv, Context.X0);
	r(L"X1 "sv, Context.X1);
	r(L"X2 "sv, Context.X2);
	r(L"X3 "sv, Context.X3);
	r(L"X4 "sv, Context.X4);
	r(L"X5 "sv, Context.X5);
	r(L"X6 "sv, Context.X6);
	r(L"X7 "sv, Context.X7);
	r(L"X8 "sv, Context.X8);
	r(L"X9 "sv, Context.X9);
	r(L"X10"sv, Context.X10);
	r(L"X11"sv, Context.X11);
	r(L"X12"sv, Context.X12);
	r(L"X13"sv, Context.X13);
	r(L"X14"sv, Context.X14);
	r(L"X15"sv, Context.X15);
	r(L"X16"sv, Context.X16);
	r(L"X17"sv, Context.X17);
	r(L"X18"sv, Context.X18);
	r(L"X19"sv, Context.X19);
	r(L"X20"sv, Context.X20);
	r(L"X21"sv, Context.X21);
	r(L"X22"sv, Context.X22);
	r(L"X23"sv, Context.X23);
	r(L"X24"sv, Context.X24);
	r(L"X25"sv, Context.X25);
	r(L"X26"sv, Context.X26);
	r(L"X27"sv, Context.X27);
	r(L"X28"sv, Context.X28);
	r(L"FP "sv, Context.Fp);
	r(L"SP "sv, Context.Sp);
	r(L"LR "sv, Context.Lr);
	r(L"PC "sv, Context.Pc);
	r(L"CPS"sv, Context.Cpsr);
#elif defined _M_ARM
	r(L"R0 "sv, Context.R0);
	r(L"R1 "sv, Context.R1);
	r(L"R2 "sv, Context.R2);
	r(L"R3 "sv, Context.R3);
	r(L"R4 "sv, Context.R4);
	r(L"R5 "sv, Context.R5);
	r(L"R6 "sv, Context.R6);
	r(L"R7 "sv, Context.R7);
	r(L"R8 "sv, Context.R8);
	r(L"R9 "sv, Context.R9);
	r(L"R10"sv, Context.R10);
	r(L"R11"sv, Context.R11);
	r(L"R12"sv, Context.R12);
	r(L"SP "sv, Context.Sp);
	r(L"LR "sv, Context.Lr);
	r(L"PC "sv, Context.Pc);
	r(L"CPS"sv, Context.Cpsr);
#else
	COMPILER_WARNING("Unknown platform")
#endif
}

WARNING_PUSH()
WARNING_DISABLE_GCC("-Wnon-virtual-dtor")
class DebugOutputCallbacks final:
	public IDebugOutputCallbacks,
	public IDebugOutputCallbacksWide
{
public:
	static constexpr ULONG CallbackTypes =
		DEBUG_OUTPUT_NORMAL |
		DEBUG_OUTPUT_ERROR |
		DEBUG_OUTPUT_WARNING |
		DEBUG_OUTPUT_VERBOSE;

	explicit DebugOutputCallbacks(string* To):
		m_To(To)
	{}

	// IUnknown
	STDMETHOD(QueryInterface)(REFIID InterfaceId, PVOID* Interface) override
	{
		if (InterfaceId == IID_IUnknown)
			*Interface = static_cast<IUnknown*>(static_cast<IDebugOutputCallbacks*>(this));
		else if (InterfaceId == IID_IDebugOutputCallbacks)
			*Interface = static_cast<IDebugOutputCallbacks*>(this);
		else if (InterfaceId == IID_IDebugOutputCallbacksWide)
			*Interface = static_cast<IDebugOutputCallbacksWide*>(this);
		else
		{
			*Interface = {};
			return E_NOINTERFACE;
		}

		AddRef();
		return S_OK;
	}

	// IUnknown
	STDMETHOD_(ULONG, AddRef)() override
	{
		return 1;
	}

	// IUnknown
	STDMETHOD_(ULONG, Release)() override
	{
		return 1;
	}

	// IDebugOutputCallbacks
	STDMETHOD(Output)(ULONG Mask, PCSTR Text) override
	{
		output_impl(Mask, encoding::ansi::get_chars(Text));
		return S_OK;
	}

	// IDebugOutputCallbacksWide
	STDMETHOD(Output)(ULONG Mask, PCWSTR Text) override
	{
		output_impl(Mask, Text);
		return S_OK;
	}

private:
	static auto output_type_to_level(ULONG const OutputType)
	{
		switch (OutputType)
		{
		default:
		case DEBUG_OUTPUT_VERBOSE: return logging::level::info;
		case DEBUG_OUTPUT_WARNING: return logging::level::warning;
		case DEBUG_OUTPUT_ERROR:   return logging::level::error;
		}
	}

	void output_impl(ULONG const Mask, string_view const Text) const
	{
		switch (Mask & CallbackTypes)
		{
		case DEBUG_OUTPUT_NORMAL:
			*m_To += Text;
			return;

		default:
			LOG(output_type_to_level(Mask), L"{}"sv, Text);
		}
	}

	string* m_To;
};
WARNING_POP()

class debug_client
{
public:
	explicit debug_client(string& To):
		m_To(&To),
		m_Callbacks(m_To)
	{
	}

	void disassembly(string_view const Module, std::span<os::debug::stack_frame const> const Stack, string_view const Eol)
	{
		if (Stack.empty())
			return;

		try
		{
			if (!m_Initialized)
			{
				// One attempt is good enough, even if initialize() throws
				m_Initialized = true;

				initialize();
			}

			const auto DisassembleFlags =
				DEBUG_DISASM_EFFECTIVE_ADDRESS |
				DEBUG_DISASM_MATCHING_SYMBOLS |
				DEBUG_DISASM_SOURCE_LINE_NUMBER |
				DEBUG_DISASM_SOURCE_FILE_NAME;

			const auto MaxFrames = 10;
			auto Frames = 0;

			for (const auto i: Stack)
			{
				if (os::debug::is_inline_frame(i.InlineContext))
					continue;

				tracer.get_symbols(Module, { &i, 1 }, [&](string_view const Line)
				{
					append(*m_To, Line, L':', Eol);
				});

				const auto PrevLines = 10;
				if (const auto Result = m_DebugControl->OutputDisassemblyLines(
					DEBUG_OUTCTL_THIS_CLIENT,
					PrevLines,
					PrevLines + 1,
					i.Address,
					DisassembleFlags,
					{},
					{},
					{},
					{}
				); FAILED(Result))
				{
					LOGWARNING(L"OutputDisassemblyLines(): {}"sv, os::format_error(Result));
				}

				if (++Frames == MaxFrames)
					break;

				*m_To += Eol;
			}
		}
		catch (os::com::exception const& e)
		{
			LOGWARNING(L"{}"sv, e);
		}
	}

private:
	void initialize()
	{
		if (m_DebugControl)
			return;

		if (!os::imports.DebugCreate)
			return;

		COM_INVOKE(os::imports.DebugCreate)(IID_IDebugClient, IID_PPV_ARGS_Helper(&std::out_ptr(m_DebugClient)));

		COM_INVOKE(m_DebugClient->AttachProcess)({}, GetCurrentProcessId(), DEBUG_ATTACH_NONINVASIVE | DEBUG_ATTACH_NONINVASIVE_NO_SUSPEND);

		COM_INVOKE(m_DebugClient->QueryInterface)(IID_IDebugControl, IID_PPV_ARGS_Helper(&std::out_ptr(m_DebugControl)));

		if (const auto Result = m_DebugControl->WaitForEvent(DEBUG_WAIT_DEFAULT, INFINITE); FAILED(Result))
			LOGWARNING(L"WaitForEvent(): {}"sv, os::format_error(Result));

		if (const auto Result = m_DebugClient->SetOutputMask(DebugOutputCallbacks::CallbackTypes); FAILED(Result))
			LOGWARNING(L"SetOutputMask(): {}"sv, os::format_error(Result));

		if (os::com::ptr<IDebugClient5> DebugClient5; SUCCEEDED(m_DebugClient->QueryInterface(IID_IDebugClient5, IID_PPV_ARGS_Helper(&std::out_ptr(DebugClient5)))))
			COM_INVOKE(DebugClient5->SetOutputCallbacksWide)(&m_Callbacks);
		else
			COM_INVOKE(m_DebugClient->SetOutputCallbacks)(&m_Callbacks);
	}

	string* m_To;
	DebugOutputCallbacks m_Callbacks;
	bool m_Initialized{};
	os::com::ptr<IDebugClient> m_DebugClient;
	os::com::ptr<IDebugControl> m_DebugControl;
};
#endif

enum class handler_result
{
	execute_handler,
	continue_execution,
	continue_search,
};

static handler_result ExcDialog(DWORD const ExceptionCode, bool const CanContinue, string const& ReportLocation, string const& PluginInformation)
{
	// TODO: Far Dialog is not the best choice for exception reporting
	// replace with something trivial

	DialogBuilder Builder(lng::MExceptionDialogTitle);
	if (!PluginInformation.empty())
	{
		Builder.AddText(PluginInformation).Flags |= DIF_SHOWAMPERSAND;
		Builder.AddSeparator();
	}
	Builder.AddText(lng::MExceptionDialogMessage1);
	Builder.AddText(lng::MExceptionDialogMessage2);
	Builder.AddConstEditField(ReportLocation, 70);
	Builder.AddSeparator();

	std::vector<lng> Buttons;
	Buttons.reserve(4);
	std::optional<intptr_t> ContinueId, UnloadId;

	intptr_t const TerminateId = Buttons.size();
	Buttons.emplace_back(lng::MExcTerminate);

	if (!PluginInformation.empty())
	{
		UnloadId = Buttons.size();
		Buttons.emplace_back(lng::MExcUnload);
	}

	if (CanContinue)
	{
		ContinueId = Buttons.size();
		Buttons.emplace_back(lng::MExcContinue);
	}

	Buttons.emplace_back(lng::MIgnore);

	Builder.AddButtons(Buttons);

	Builder.SetDialogMode(DMODE_WARNINGSTYLE | DMODE_NOPLUGINS);
	Builder.SetScrObjFlags(FSCROBJ_SPECIAL);

	const auto Result = Builder.ShowDialogEx();

	if (Result == TerminateId)
		terminate_process(ExceptionCode);

	if (Result == UnloadId)
		return handler_result::execute_handler;

	if (Result == ContinueId)
		return handler_result::continue_execution;

	return handler_result::continue_search;
}

#ifndef _WIN32
// Dialogs and localised messages need almost the whole Far, and there are none until it has started.
// unhandled_exception_filter sets these, until then it is only the console in English.
// The tests do not have the UI, so everything else can be tested without it.
static decltype(&ExcDialog) s_ExcDialog;
static string(*s_GetMessage)(lng Id, string_view Default);
#endif

static void print_exception_message(string const& ReportLocation, string const& PluginInformation)
{
	const auto Eol = eol::std.str();

#ifndef _WIN32
	const auto message = [](lng const Id, string_view const Default)
	{
		return s_GetMessage? s_GetMessage(Id, Default) : string(Default);
	};

	// Not std::wcerr: it depends on the locale and does not work if someone has already written bytes to stderr, e.g. assert()
	string Message = concat(Eol, Eol, DoubleSeparator, Eol, message(lng::MExceptionDialogTitle, L"Oops"sv), Eol, Separator, Eol);

	if (!PluginInformation.empty())
		append(Message, PluginInformation, Eol, Separator, Eol);

	append(Message,
		message(lng::MExceptionDialogMessage1, L"Something went wrong."sv), Eol,
		message(lng::MExceptionDialogMessage2, L"Please send the bug report to the developers."sv), Eol,
		Separator, Eol,
		ReportLocation, Eol,
		Separator, Eol
	);

	os::terminal::write(STDERR_FILENO, Message);
#else

	std::array LngMsgs
	{
		L"Oops"sv,
		L"Something went wrong."sv,
		L"Please send the bug report to the developers."sv,
	};

	if (far_language::instance().is_loaded())
	{
		LngMsgs =
		{
			msg(lng::MExceptionDialogTitle),
			msg(lng::MExceptionDialogMessage1),
			msg(lng::MExceptionDialogMessage2),
		};
	}

	std::wcerr <<
		Eol <<
		Eol <<
		DoubleSeparator << Eol <<
		LngMsgs[0] << Eol <<
		Separator << Eol;

	if (!PluginInformation.empty())
	{
		std::wcerr <<
			PluginInformation << Eol <<
			Separator << Eol;
	}

	std::wcerr <<
		LngMsgs[1] << Eol <<
		LngMsgs[2] << Eol <<
		Separator << Eol <<
		ReportLocation << Eol <<
		Separator << Eol;
#endif
}

#ifndef _WIN32
// ConsoleChoice ignores errors, so it would ask forever if the terminal is closed.
// Nothing here means that nobody can answer.
static std::optional<size_t> ask_user(string_view const Message, string_view const Choices)
{
	// In the background an attempt to read would only stop the process
	if (s_ReportToStdErr || !isatty(STDIN_FILENO) || !isatty(STDERR_FILENO) || tcgetpgrp(STDIN_FILENO) != getpgrp())
		return {};

	for (;;)
	{
		if (!os::terminal::write(STDERR_FILENO, far::format(L"\n{} ({})? "sv, Message, join(L"/"sv, Choices))))
			return {};

		// The first character of the line is the answer
		std::optional<char> Answer;

		for (;;)
		{
			char Char;
			const auto Read = ::read(STDIN_FILENO, &Char, 1);

			if (Read < 0 && errno == EINTR)
				continue;

			if (Read <= 0)
				return {};

			if (Char == '\n' || Char == '\r')
				break;

			if (!Answer)
				Answer = Char;
		}

		if (!Answer)
			continue;

		if (const auto Index = Choices.find(upper(static_cast<wchar_t>(static_cast<unsigned char>(*Answer)))); Index != Choices.npos)
			return Index;
	}
}
#endif

static handler_result ExcConsole(DWORD const ExceptionCode, bool const CanContinue, string const& ReportLocation, string const& PluginInformation)
{
	string Message;
	string Keys;
	std::optional<intptr_t> ContinueId, UnloadId;

	intptr_t const TerminateId = Keys.size();
	Keys += L'T';
	Message += L"Terminate Far (T)\n"sv;

	if (!PluginInformation.empty())
	{
		UnloadId = Keys.size();
		Keys += L'U';
		Message += L"Unload plugin (U)\n"sv;
	}

	if (CanContinue)
	{
		ContinueId = Keys.size();
		Keys += L'C';
		Message += L"Continue (C)\n"sv;
	}

	Keys += L'I';
	Message += L"Ignore (I)\n"sv;

	Message += L"\nChoose one"sv;

#ifndef _WIN32
	os::terminal::leave_on_crash();
	print_exception_message(ReportLocation, PluginInformation);

	intptr_t const Result = ask_user(Message, Keys).value_or(TerminateId);
#else
	intptr_t const Result = ConsoleChoice(Message, Keys, TerminateId, [&]{ print_exception_message(ReportLocation, PluginInformation); });
#endif

	if (Result == TerminateId)
		terminate_process(ExceptionCode);

	if (Result == UnloadId)
		return handler_result::execute_handler;

	if (Result == ContinueId)
		return handler_result::continue_execution;

	return handler_result::continue_search;
}

#ifdef _WIN32
static string get_locale()
{
	string LocaleName;
	if (!os::get_locale_value(LOCALE_SYSTEM_DEFAULT, LOCALE_SNAME, LocaleName))
	{
		string LangName, CountryName;
		if (
			os::get_locale_value(LOCALE_SYSTEM_DEFAULT, LOCALE_SISO639LANGNAME, LangName) &&
			os::get_locale_value(LOCALE_SYSTEM_DEFAULT, LOCALE_SISO3166CTRYNAME, CountryName)
			)
			LocaleName = concat(LangName, L'-', CountryName);
		else
			LocaleName = L"Unknown"sv;
	}

	const auto LocaleId = GetUserDefaultLCID();
	const auto LanguageId = LANGIDFROMLCID(LocaleId);
	return far::format(L"{} | LCID={:08X} (Lang={:04X} (Primary={:03X} Sub={:02X}) Sort={:X} SortVersion={:X}) | ANSI={} OEM={}{}"sv,
		LocaleName,
		LocaleId,
		LanguageId,
		PRIMARYLANGID(LanguageId),
		SUBLANGID(LanguageId),
		SORTIDFROMLCID(LocaleId),
		SORTVERSIONFROMLCID(LocaleId),
		encoding::codepage::real_ansi(),
		encoding::codepage::real_oem(),
		encoding::codepage::is_system_utf8()? L" UTF-8"sv : L""sv
	);
}

static expected<DWORD, os::error_state> get_console_host_pid_from_nt()
{
	ULONG_PTR ConsoleHostProcess;
	if (const auto Status = os::imports.NtQueryInformationProcess(GetCurrentProcess(), ProcessConsoleHostProcess, &ConsoleHostProcess, sizeof(ConsoleHostProcess), {}); !NT_SUCCESS(Status))
		return os::error_state{ ERROR_SUCCESS, Status };

	return static_cast<DWORD>(ConsoleHostProcess & ~0b11);
}

static expected<DWORD, os::error_state> get_console_host_pid_from_window()
{
	// When you call GetWindowThreadProcessId(GetConsoleWindow()),
	// Windows lies and returns the ids of the hosted console process,
	// even though the console window is owned by the console host itself.
	// Amusingly, the HWND returned from ImmGetDefaultIMEWnd is not covered
	// by these shenanigans, allowing us to get real host ids.
	// Apparently this is also the only way to do it on WOW64,
	// since ProcessConsoleHostProcess doesn't work there.
	// Yes, it's horrible, but it's better than nothing.
	const auto ImeWnd = ImmGetDefaultIMEWnd(console.GetWindow());
	if (!ImeWnd)
		return os::error_state{ GetLastError(), 0 };

	DWORD ProcessId;
	if (!GetWindowThreadProcessId(ImeWnd, &ProcessId))
		return os::error_state{ GetLastError(), 0 };

	return ProcessId;
}

static expected<DWORD, string> get_console_host_pid()
{
	const auto NtResult = get_console_host_pid_from_nt();
	if (NtResult)
		return *NtResult;

	const auto WindowResult = get_console_host_pid_from_window();
	if (WindowResult)
		return *WindowResult;

	return concat(NtResult.error().to_string(), L", "sv, WindowResult.error().to_string());
}

static string get_console_host()
{
	const auto ConsoleHostProcessId = get_console_host_pid();
	if (!ConsoleHostProcessId)
		return ConsoleHostProcessId.error();

	const auto ConhostName = os::process::get_process_name(*ConsoleHostProcessId);
	if (ConhostName.empty())
		return {};

	const auto ConhostVersion = os::version::get_file_version(ConhostName);
	const auto ConhostLegacy = console.IsVtSupported()? L""sv : L" (legacy mode)"sv;

	return concat(ConhostName, L' ', ConhostVersion, ConhostLegacy);
}

template<typename process_basic_information_t>
static auto parent_process_id(process_basic_information_t const& Info)
{
	// GCC headers for once got it right
	if constexpr (requires {Info.InheritedFromUniqueProcessId; })
		return static_cast<DWORD>(Info.InheritedFromUniqueProcessId);
	// Windows SDK (at least up to 19041) defines it as "Reserved3".
	// Surprisingly, MSDN calls it InheritedFromUniqueProcessId, so it might get renamed one day.
	// For forward compatibility it's better to use the compiler rather than the preprocessor here.
	else if constexpr (requires { Info.Reserved3; })
		return static_cast<DWORD>(std::bit_cast<uintptr_t>(Info.Reserved3));
	else
		static_assert(false);
}

static string get_parent_process()
{
	PROCESS_BASIC_INFORMATION ProcessInfo;
	if (const auto Status = os::imports.NtQueryInformationProcess(GetCurrentProcess(), ProcessBasicInformation, &ProcessInfo, sizeof(ProcessInfo), {}); !NT_SUCCESS(Status))
		return os::format_ntstatus(Status);

	const auto ParentProcessId = parent_process_id(ProcessInfo);

	const auto ParentName = os::process::get_process_name(ParentProcessId);
	if (ParentName.empty())
		return {};

	const auto ParentVersion = os::version::get_file_version(ParentName);

	return concat(ParentName, L' ', ParentVersion);
}

static string get_elevation()
{
	const auto IsElevated = os::security::is_admin();
	const auto ElevationType = os::security::elevation_type();

	const auto ElevationTypeStr = [&]
	{
		switch (ElevationType)
		{
		case TokenElevationTypeDefault:    return L"Default"sv;
		case TokenElevationTypeFull:       return L"Full"sv;
		case TokenElevationTypeLimited:    return L"Limited"sv;
		default:                           return L""sv;
		}
	}();

	return far::format(L"{} ({})"sv,
		IsElevated? L"Yes"sv : L"No"sv,
		!ElevationTypeStr.empty()? ElevationTypeStr : str(ElevationType)
	);
}

static string get_uptime()
{
	os::chrono::time_point CreationTime;
	if (!os::chrono::get_process_creation_time(GetCurrentProcess(), CreationTime))
		return os::last_error().to_string();

	return duration_to_string_hms(os::chrono::nt_clock::now() - CreationTime);
}

static auto memory_status()
{
	const auto size_to_str = [](uint64_t const Size)
	{
		return FileSizeToStrInvariant(Size, 0, COLFLAGS_FLOATSIZE | COLFLAGS_SHOW_MULTIPLIER);
	};

	string MemoryStatus;

	if (MEMORYSTATUSEX ms{ sizeof(ms) }; GlobalMemoryStatusEx(&ms))
	{
		MemoryStatus = far::format(
			L"{} out of {} free ({}%)"sv,
			size_to_str(ms.ullAvailPageFile),
			size_to_str(ms.ullTotalPageFile),
			ToPercent(ms.ullAvailPageFile, ms.ullTotalPageFile)
		);
	}

	if (PROCESS_MEMORY_COUNTERS pmc{ sizeof(pmc) }; GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc)))
	{
		far::format_to(MemoryStatus, L"{}{} used by the process"sv, MemoryStatus.empty()? L""sv : L"; "sv, size_to_str(pmc.PagefileUsage));
	}

	return MemoryStatus;
}

namespace detail
{
	struct PMD
	{
		int mdisp; // Offset of intended data within base
		int pdisp; // Displacement to virtual base pointer
		int vdisp; // Index within vbTable to offset of base
	};

	using PMFN = int; // Image relative offset of Member Function

	struct CatchableType
	{
		unsigned int properties;        // Catchable Type properties (Bit field)
		int          pType;             // Image relative offset of TypeDescriptor
		PMD          thisDisplacement;  // Pointer to instance of catch type within thrown object.
		int          sizeOrOffset;      // Size of simple-type object or offset into buffer of 'this' pointer for catch object
		PMFN         copyFunction;      // Copy constructor or CC-closure
	};

	struct CatchableTypeArray
	{
		int nCatchableTypes;
		int arrayOfCatchableTypes; // Image relative offset of Catchable Types
	};

	struct ThrowInfo
	{
		unsigned int attributes;           // Throw Info attributes (Bit field)
		PMFN         pmfnUnwind;           // Destructor to call when exception has been handled or aborted
		int          pForwardCompat;       // Image relative offset of Forward compatibility frame handler
		int          pCatchableTypeArray;  // Image relative offset of CatchableTypeArray
	};

	using PCImgDelayDescr = void*;

	struct DelayLoadProc
	{
		BOOL       fImportByName;
		union
		{
			LPCSTR szProcName;
			DWORD  dwOrdinal;
		};
	};

	struct DelayLoadInfo
	{
		DWORD           cb;          // size of structure
		PCImgDelayDescr pidd;        // raw form of data (everything is there)
		FARPROC*        ppfn;        // points to address of function to load
		LPCSTR          szDll;       // name of dll
		DelayLoadProc   dlp;         // name or ordinal of procedure
		HMODULE         hmodCur;     // the hInstance of the library we have loaded
		FARPROC         pfnCur;      // the actual function that will be called
		DWORD           dwLastError; // error received (if an error notification)
	};

	// https://github.com/microsoft/onefuzz/blob/main/src/agent/input-tester/src/test_result/asan.rs
	// All pointers are probably 64-bit in the original definition, but we don't care here since it's all within the same process.
	struct EXCEPTION_ASAN_ERROR
	{
		// The description string from asan, such as heap-use-after-free
		UINT64 uiRuntimeDescriptionLength;
		LPCWSTR pwRuntimeDescription;

		// A translation of the description string to something more user-friendly, not localized
		UINT64 uiRuntimeShortMessageLength;
		LPCWSTR pwRuntimeShortMessage;

		// the full report from asan, not localized
		UINT64 uiRuntimeFullMessageLength;
		LPCWSTR pwRuntimeFullMessage;

		// azure payload, WIP
		UINT64 uiCustomDataLength;
		LPCWSTR pwCustomData;
	};

	struct EXCEPTION_SANITIZER_ERROR
	{
		DWORD cbSize;
		DWORD dwSanitizerKind;
		union
		{
			EXCEPTION_ASAN_ERROR Asan;
		}
		u;
	};

	struct THREAD_BASIC_INFORMATION
	{
		NTSTATUS  ExitStatus;
		PVOID     TebBaseAddress;
		CLIENT_ID ClientId;
		KAFFINITY AffinityMask;
		KPRIORITY Priority;
		KPRIORITY BasePriority;
	};
}

static bool is_cpp_exception(const EXCEPTION_RECORD& Record)
{
	return Record.ExceptionCode == static_cast<DWORD>(EH_EXCEPTION_NUMBER) && Record.NumberParameters >= 3;
}

static bool is_fake_cpp_exception(const EXCEPTION_RECORD& Record)
{
	return Record.ExceptionCode == static_cast<DWORD>(EH_EXCEPTION_NUMBER) && !Record.NumberParameters;
}

struct catchable_type_info
{
	char const* type_name;
	void const* object_ptr;
	size_t object_size;
};

class [[nodiscard]] enum_catchable_objects: public enumerator<enum_catchable_objects, catchable_type_info>
{
	IMPLEMENTS_ENUMERATOR(enum_catchable_objects);

public:
	explicit enum_catchable_objects(EXCEPTION_RECORD const& Record)
	{
		if (!is_cpp_exception(Record))
			return;

		m_ThrownObjectPtr = Record.NumberParameters >= 2? Record.ExceptionInformation[1] : 0;
		m_BaseAddress = Record.NumberParameters >= 4? Record.ExceptionInformation[3] : 0;
		const auto& ThrowInfoRef = view_as<detail::ThrowInfo>(Record.ExceptionInformation[2]);
		const auto& CatchableTypeArrayRef = view_as<detail::CatchableTypeArray>(m_BaseAddress + ThrowInfoRef.pCatchableTypeArray);
		m_CatchableTypesRVAs = { &CatchableTypeArrayRef.arrayOfCatchableTypes, static_cast<size_t>(CatchableTypeArrayRef.nCatchableTypes) };
	}

private:
	[[nodiscard, maybe_unused]]
	bool get(bool const Reset, catchable_type_info& Info) const
	{
		if (Reset)
			m_Index = 0;

		if (m_Index == m_CatchableTypesRVAs.size())
			return false;

		const auto& CatchableTypeRef = view_as<detail::CatchableType>(m_BaseAddress + m_CatchableTypesRVAs[m_Index++]);
		const auto& TypeInfoRef = view_as<std::type_info>(m_BaseAddress + CatchableTypeRef.pType);

		Info.type_name = TypeInfoRef.name();
		Info.object_size = CatchableTypeRef.sizeOrOffset;
		Info.object_ptr = std::bit_cast<void const*>(m_ThrownObjectPtr + CatchableTypeRef.thisDisplacement.mdisp);

		return true;
	}

	std::span<int const> m_CatchableTypesRVAs;
	size_t mutable m_Index{};
	uintptr_t m_BaseAddress{};
	uintptr_t m_ThrownObjectPtr{};
};

static auto extract_object_value(string_view const TypeName, void const* Data, std::optional<size_t> const DataSize)
{
	static_assert(sizeof(int) == sizeof(long));

	if ((!DataSize || *DataSize == sizeof(unsigned int)) && (
		TypeName == L"int"sv ||
		TypeName == L"unsigned int"sv ||
		TypeName == L"long"sv ||
		TypeName == L"unsigned long"sv
	))
	{
		const auto Value = *static_cast<unsigned int const*>(Data);
		return os::format_error(Value);
	}

	if (
		TypeName == L"char * __ptr64"sv ||       // MSVC 64
		TypeName == L"char *"sv ||               // MSVC 32
		TypeName == L"char const*"sv             // GCC
	)
	{
		const auto Value = *static_cast<char const* const*>(Data);
		return encoding::utf8_or_ansi::get_chars(Value);
	}

	if (
		TypeName == L"wchar_t * __ptr64"sv ||    // MSVC 64
		TypeName == L"wchar_t *"sv ||            // MSVC 32
		TypeName == L"wchar_t const*"sv          // GCC
	)
	{
		const auto Value = *static_cast<wchar_t const* const*>(Data);
		return string(Value);
	}

	return DataSize?
		far::format(L"[{} bytes]"sv, *DataSize) :
		L""s;
}

#else
// Only for the exception that is being handled: without it "throw;" is std::terminate()
static string extract_current_object_value()
{
	// There is no portable way to get the object other than to catch it again.
	// Unlike std::rethrow_exception, this does not allocate memory.
	try
	{
		throw;
	}
	catch (bool const Value)               { return far::format(L"{}"sv, Value); }
	catch (int const Value)                { return far::format(L"{}"sv, Value); }
	catch (unsigned const Value)           { return far::format(L"{}"sv, Value); }
	catch (long const Value)               { return far::format(L"{}"sv, Value); }
	catch (unsigned long const Value)      { return far::format(L"{}"sv, Value); }
	catch (long long const Value)          { return far::format(L"{}"sv, Value); }
	catch (unsigned long long const Value) { return far::format(L"{}"sv, Value); }
	catch (float const Value)              { return far::format(L"{}"sv, Value); }
	catch (double const Value)             { return far::format(L"{}"sv, Value); }
	catch (std::string const& Value)       { return encoding::utf8_or_ansi::get_chars(Value); }
	catch (std::wstring const& Value)      { return Value; }
	catch (...)
	{
		// Including char const* and wchar_t const*: these can point anywhere, e.g. to a destroyed buffer or to something that is not a string at all.
		// An attempt to read it could crash us in the middle of the report, so only the type is reported.
		return {};
	}
}

// For the exception that is being handled
static std::pair<string, string> extract_object_type_and_value()
{
	const auto TypeInfo = abi::__cxa_current_exception_type();
	if (!TypeInfo)
		return {};

	auto Type = os::debug::demangle(TypeInfo->name());

	// Foreign exceptions, e.g. cancellation of a thread, must not be touched
	if (!std::current_exception())
		return { std::move(Type), {} };

	return { std::move(Type), extract_current_object_value() };
}
#endif

#ifdef _WIN32
static std::pair<string, string> extract_object_type_and_value(EXCEPTION_RECORD const& xr)
{
	enum_catchable_objects const CatchableTypesEnumerator(xr);
	const auto Iterator = CatchableTypesEnumerator.cbegin();
	if (Iterator != CatchableTypesEnumerator.cend())
	{
		const auto TypeName = encoding::utf8::get_chars(Iterator->type_name);
		return { TypeName, extract_object_value(TypeName, Iterator->object_ptr, Iterator->object_size) };
	}

#if !LIBRARY(MSVC)
	if (const auto TypeInfo = abi::__cxa_current_exception_type(); TypeInfo)
	{
		const auto ExceptionPtr = std::current_exception();
		const auto Data = *std::bit_cast<void const* const*>(&ExceptionPtr);
		const auto TypeName = os::debug::demangle(TypeInfo->name());
		return { TypeName, extract_object_value(TypeName, Data, {}) };
	}
#endif

	return {};
}

static string_view exception_name(NTSTATUS const Code)
{
	switch (Code)
	{
#define CASE_STR(Code) case Code: return WIDE_SV(#Code);
	// TODO: Half of these probably can never occur and should be removed
	CASE_STR(STATUS_ACCESS_VIOLATION)
	CASE_STR(STATUS_DATATYPE_MISALIGNMENT)
	CASE_STR(STATUS_BREAKPOINT)
	CASE_STR(STATUS_SINGLE_STEP)
	CASE_STR(STATUS_ARRAY_BOUNDS_EXCEEDED)
	CASE_STR(STATUS_FLOAT_DENORMAL_OPERAND)
	CASE_STR(STATUS_FLOAT_DIVIDE_BY_ZERO)
	CASE_STR(STATUS_FLOAT_INEXACT_RESULT)
	CASE_STR(STATUS_FLOAT_INVALID_OPERATION)
	CASE_STR(STATUS_FLOAT_OVERFLOW)
	CASE_STR(STATUS_FLOAT_STACK_CHECK)
	CASE_STR(STATUS_FLOAT_UNDERFLOW)
	CASE_STR(STATUS_INTEGER_DIVIDE_BY_ZERO)
	CASE_STR(STATUS_INTEGER_OVERFLOW)
	CASE_STR(STATUS_PRIVILEGED_INSTRUCTION)
	CASE_STR(STATUS_IN_PAGE_ERROR)
	CASE_STR(STATUS_ILLEGAL_INSTRUCTION)
	CASE_STR(STATUS_NONCONTINUABLE_EXCEPTION)
	CASE_STR(STATUS_STACK_OVERFLOW)
	CASE_STR(STATUS_INVALID_DISPOSITION)
	CASE_STR(STATUS_GUARD_PAGE_VIOLATION)
	CASE_STR(STATUS_INVALID_HANDLE)
	CASE_STR(STATUS_POSSIBLE_DEADLOCK)
	CASE_STR(STATUS_CONTROL_C_EXIT)
	CASE_STR(STATUS_HEAP_CORRUPTION)
	CASE_STR(STATUS_NO_MEMORY)
	CASE_STR(STATUS_ASSERTION_FAILURE)
	CASE_STR(STATUS_INVALID_PARAMETER)
	CASE_STR(STATUS_INVALID_CRUNTIME_PARAMETER)
#undef CASE_STR

	case EH_EXCEPTION_NUMBER:           return L"C++ exception"sv;
	case EH_DELAYLOAD_MODULE:           return L"Delayload LoadLibrary error"sv;
	case EH_DELAYLOAD_PROCEDURE:        return L"Delayload GetProcAddress error"sv;
	case EH_CLR_EXCEPTION:              return L"CLR exception"sv;
	case EH_SANITIZER:                  return L"Sanitizer"sv;
	case STATUS_FAR_ABORT:              return L"std::abort"sv;
	default:                            return L"Unknown exception"sv;
	}
}

static std::pair<string, string> exception_name_and_value(EXCEPTION_RECORD const& ExceptionRecord, string_view const Type, string_view const Message)
{
	const auto AppendType = [](string& Str, string_view const ExceptionType)
	{
		append(Str, L" ("sv, ExceptionType, ')');
	};

	auto ExceptionFullName = far::format(L"0x{:0>8X} - {}"sv, ExceptionRecord.ExceptionCode, exception_name(ExceptionRecord.ExceptionCode));
	string ExceptionValue(Message);

	if (!Type.empty())
	{
		AppendType(ExceptionFullName, Type);
	}
	else if (const auto [ObjectType, ObjectValue] = extract_object_type_and_value(ExceptionRecord); !ObjectType.empty())
	{
		AppendType(ExceptionFullName, ObjectType);
		ExceptionValue = ObjectValue;
	}

	return { ExceptionFullName, ExceptionValue };
}

static string exception_details(string_view const Module, EXCEPTION_RECORD const& ExceptionRecord, string_view const Message, string& ExtraDetails)
{
	const auto default_details = [&]
	{
		return os::format_ntstatus(ExceptionRecord.ExceptionCode);
	};

	switch (const auto NtStatus = static_cast<NTSTATUS>(ExceptionRecord.ExceptionCode))
	{
	case STATUS_ACCESS_VIOLATION:
	case STATUS_IN_PAGE_ERROR:
		{
			if (!ExceptionRecord.NumberParameters)
				break;

			const auto Mode = [](ULONG_PTR Code)
			{
				switch (Code)
				{
				default:
				case EXCEPTION_READ_FAULT:    return L"read"sv;
				case EXCEPTION_WRITE_FAULT:   return L"written"sv;
				case EXCEPTION_EXECUTE_FAULT: return L"executed"sv;
				}
			}(ExceptionRecord.ExceptionInformation[0]);

			const auto Symbol = [&]
			{
				if (ExceptionRecord.NumberParameters < 2)
					return L"<unknown>"s;

				string SymbolName;
				tracer.get_symbols(Module, {{{ ExceptionRecord.ExceptionInformation[1], 0 }}}, [&](string&& Line)
				{
					SymbolName = trim_left(std::move(Line));
				});

				if (SymbolName.empty())
					SymbolName = to_hex_wstring(ExceptionRecord.ExceptionInformation[1]);

				return SymbolName;
			}();

			auto Result = far::format(L"Memory at [{}] could not be {}"sv, Symbol, Mode);
			if (NtStatus == EXCEPTION_IN_PAGE_ERROR && ExceptionRecord.NumberParameters >= 3)
				append(Result, L": "sv, os::format_ntstatus(static_cast<NTSTATUS>(ExceptionRecord.ExceptionInformation[2])));

			return Result;
		}

	case STATUS_NO_MEMORY:
		{
			if (!ExceptionRecord.NumberParameters)
				break;

			return far::format(L"Unable to allocate {} bytes: {}"sv, ExceptionRecord.ExceptionInformation[0], default_details());
		}

	case EH_DELAYLOAD_MODULE:
	case EH_DELAYLOAD_PROCEDURE:
		{
			if (!ExceptionRecord.NumberParameters || !ExceptionRecord.ExceptionInformation[0])
				return {};

			const auto& Info = view_as<detail::DelayLoadInfo>(ExceptionRecord.ExceptionInformation[0]);
			return concat(
				encoding::ansi::get_chars(Info.szDll),
				L"::"sv,
				Info.dlp.fImportByName?
					encoding::ansi::get_chars(Info.dlp.szProcName) :
					str(Info.dlp.dwOrdinal),
				L": "sv,
				os::format_error(Info.dwLastError)
			);
		}

	case EH_EXCEPTION_NUMBER:
	case STATUS_FAR_ABORT:
		return string(Message);

	case STATUS_INVALID_CRUNTIME_PARAMETER:
	case STATUS_ASSERTION_FAILURE:
		return Message.empty()?
			default_details() :
			far::format(L"{} Expression: {}"sv, default_details(), Message);

	case EH_CLR_EXCEPTION:
		{
			if (!ExceptionRecord.NumberParameters)
				return {};

			return os::format_error(ExceptionRecord.ExceptionInformation[0]);
		}

	case EH_SANITIZER:
		{
			if (!ExceptionRecord.NumberParameters || !ExceptionRecord.ExceptionInformation[0])
				return {};

			const auto& Record = view_as<detail::EXCEPTION_SANITIZER_ERROR>(ExceptionRecord.ExceptionInformation[0]);
			if (Record.cbSize < sizeof(Record))
				return L"Unrecognized sanitizer record size"s;

			switch (Record.dwSanitizerKind)
			{
			case static_cast<DWORD>(EH_SANITIZER_ASAN):
				if (Record.u.Asan.uiRuntimeFullMessageLength)
					ExtraDetails = { Record.u.Asan.pwRuntimeFullMessage, static_cast<size_t>(Record.u.Asan.uiRuntimeFullMessageLength) };
				else
					ExtraDetails = L"ASan report is missing, probably it is too large."s;

				return far::format(
					L"{} ({})"sv,
					string_view{ Record.u.Asan.pwRuntimeShortMessage, static_cast<size_t>(Record.u.Asan.uiRuntimeShortMessageLength) },
					string_view{ Record.u.Asan.pwRuntimeDescription, static_cast<size_t>(Record.u.Asan.uiRuntimeDescriptionLength) }
				);

			default:
				return L"Unrecognized sanitizer kind"s;
			}
		}
	}

	return default_details();
}

using thread_status = std::variant<NTSTATUS, os::error_state>;

static thread_status get_thread_status(HANDLE const Thread)
{
	if (!os::imports.NtQueryInformationThread)
		return STATUS_NOT_IMPLEMENTED;

	constexpr auto ThreadBasicInformation = static_cast<THREADINFOCLASS>(0);
	detail::THREAD_BASIC_INFORMATION BasicInformation;

	if (const auto Status = os::imports.NtQueryInformationThread(Thread, ThreadBasicInformation, &BasicInformation, sizeof(BasicInformation), {}); !NT_SUCCESS(Status))
		return Status;

	return os::error_state
	{
		os::get_last_error(BasicInformation.TebBaseAddress),
		os::get_last_nt_status(BasicInformation.TebBaseAddress)
	};
}

static auto format_thread_id(DWORD const ThreadId, string_view const Prefix = L"Thread"sv)
{
	return far::format(L"{0} {1} / 0x{1:X}"sv, Prefix, ThreadId);
}

static void format_thread_name(string& To, HANDLE const ThreadHandle)
{
	if (const auto ThreadName = os::debug::get_thread_name(ThreadHandle); !ThreadName.empty())
		far::format_to(To, L" ({})"sv, ThreadName);
}

static auto get_thread_name(HANDLE const ThreadHandle, DWORD const ThreadId, string_view const Prefix = L"Thread"sv)
{
	auto Result = format_thread_id(ThreadId, Prefix);
	format_thread_name(Result, ThreadHandle);
	return Result;
}

static std::pair<os::handle, string> open_thread_and_get_name(DWORD const ThreadId, string_view const Prefix = L"Thread"sv)
{
	os::handle Thread(OpenThread(THREAD_QUERY_INFORMATION | THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, false, ThreadId));
	if (!Thread)
	{
		auto Result = format_thread_id(ThreadId);
		far::format_to(Result, L" - Error opening thread: {}"sv, ThreadId, os::last_error());
		return { {}, Result };
	}

	return { std::move(Thread), get_thread_name(Thread.native_handle(), ThreadId, Prefix) };
}

static string collect_information(
	exception_context const& Context,
	source_location const& Location,
	string_view const PluginInfo,
	string_view ModuleName,
	string_view const Type,
	string_view const Message,
	error_state_ex const& ErrorState,
	HANDLE const ExceptionThread,
	DWORD const ExceptionThreadId,
	std::span<os::debug::stack_frame const> const NestedStack
)
{
	string Strings;
	Strings.reserve(1024);

	Strings.push_back(L'\uFEFF');

	const auto Eol = eol::system.str();

	const auto append_line = [&](string_view const Line = {})
	{
		append(Strings, Line, Eol);
	};

	const auto [Exception, ExceptionValue] = exception_name_and_value(Context.exception_record(), Type, Message);

	string ExtraDetails;
	const auto Details = exception_details(ModuleName, Context.exception_record(), ExceptionValue, ExtraDetails);

	string Address, Name, Source;
	tracer.get_symbol(ModuleName, Context.exception_record().ExceptionAddress, Address, Name, Source);

	if (!Name.empty())
		append(Address, L' ', Name);

	if (!Source.empty())
		append(Address, L" ("sv, Source, L')');

	const auto Errno = ErrorState.ErrnoStr();
	const auto LastError = ErrorState.Win32ErrorStr();
	const auto LastNtStatus = ErrorState.NtErrorStr();
	const auto LocationStr = source_location_to_string(Location);
	const auto PluginInfoStr = PluginInfo.empty()? L"N/A"sv : PluginInfo;

	const auto Version = self_version();
	const auto Compiler = build::compiler();
	const auto Library = build::library();
	const auto PeTime = pe_timestamp();
	const auto FileTime = file_timestamp();
	const auto SystemTime = system_timestamp();
	const auto LocalTime = local_timestamp();
	const auto Uptime = get_uptime();
	const auto OsVersion = os::version::os_version();
	const auto Locale = get_locale();
	const auto ConsoleHost = get_console_host();
	const auto Parent = get_parent_process();
	const auto Command = GetCommandLine();
	const auto IsElevated = get_elevation();
	const auto MemoryStatus = memory_status();

	const auto
		LastErrorTitle = L"LastError:"sv,
		NtStatusTitle = L"NTSTATUS: "sv;

	struct info_block
	{
		string_view Name, Value;
	}
	const ExceptionInfo[]
	{
		{ L"Exception:"sv, Exception,     },
		{ L"Details:  "sv, Details,       },
		{ L"errno:    "sv, Errno,         },
		{ LastErrorTitle,  LastError,     },
		{ NtStatusTitle,   LastNtStatus,  },
		{ L"Address:  "sv, Address,       },
		{ L"Location: "sv, LocationStr,   },
		{ L"Module:   "sv, ModuleName,    },
		{ L"Plugin:   "sv, PluginInfoStr, },
	},
	SystemInfo[]
	{
		{ L"Far:      "sv, Version,       },
		{ L"Compiler: "sv, Compiler,      },
		{ L"Library:  "sv, Library,       },
		{ L"PE time:  "sv, PeTime,        },
		{ L"File time:"sv, FileTime,      },
		{ L"Time:     "sv, SystemTime,    },
		{ L"Local:    "sv, LocalTime,     },
		{ L"Uptime:   "sv, Uptime,        },
		{ L"OS:       "sv, OsVersion,     },
		{ L"Locale:   "sv, Locale,        },
		{ L"Host:     "sv, ConsoleHost,   },
		{ L"Parent:   "sv, Parent,        },
		{ L"Command:  "sv, Command,       },
		{ L"Elevated: "sv, IsElevated,    },
		{ L"Memory:   "sv, MemoryStatus   },
	};

	const auto log_message = [](std::span<info_block const> const Info)
	{
		auto LogMessage = join(L"\n"sv, Info | std::views::transform([](info_block const& Param)
		{
			return far::format(L"{} {}"sv, Param.Name, Param.Value);
		}));

		LogMessage += L"\n\n"sv;

		return LogMessage;
	};

	LOGERROR(L"\n{}\n"sv, log_message(ExceptionInfo));

	const auto print_info_block = [&](std::span<info_block const> const Info)
	{
		for (const auto& [Label, Value] : Info)
		{
			far::format_to(Strings, L"{} {}{}"sv, Label, Value, Eol);
		}
	};

	make_header(L"Summary"sv, append_line);
	print_info_block(ExceptionInfo);

	make_header(L"System information"sv, append_line);
	print_info_block(SystemInfo);

	const auto
		StackTitle = L"Stack"sv,
		DisassemblyTitle = L"Disassembly"sv,
		RegistersTitle = L"Registers"sv;

	if (const auto ExceptionInThreadMessage = L"Exception in thread"sv; ExceptionThread)
	{
		const auto [Thread, ThreadTitle] = open_thread_and_get_name(ExceptionThreadId, ExceptionInThreadMessage);
		make_header(ThreadTitle, append_line);
	}
	else
	{
		const auto ThreadTitle = get_thread_name(Context.thread_handle(), Context.thread_id(), ExceptionInThreadMessage);
		make_header(ThreadTitle, append_line);
	}

	if (!ExtraDetails.empty())
	{
		make_subheader(L"Details"sv, append_line);
		append_line(ExtraDetails);
	}

	make_subheader(StackTitle, append_line);
	if (!NestedStack.empty())
	{
		tracer.get_symbols(ModuleName, NestedStack, append_line);

		const auto ThreadTitle = get_thread_name(Context.thread_handle(), Context.thread_id(), L"Rethrow in thread"sv);
		make_subheader(ThreadTitle, append_line);
	}
	const auto Stack = tracer.stacktrace(ModuleName, Context.context_record(), Context.thread_handle());
	tracer.get_symbols(ModuleName, Stack, append_line);

	make_subheader(RegistersTitle, append_line);
	read_registers(Strings, Context.context_record(), Eol);

	// Read disassembly before modules - it will load dbgeng.dll, and we might want to see it too just in case
	make_subheader(DisassemblyTitle, append_line);
	debug_client DebugClient(Strings);
	DebugClient.disassembly(ModuleName, NestedStack.empty()? Stack : NestedStack, Eol);

	const auto CurrentThreadId = GetCurrentThreadId();

	{
		const auto [Thread, ThreadTitle] = open_thread_and_get_name(CurrentThreadId, L"Exception handler thread"sv);
		make_header(ThreadTitle, append_line);
	}

	make_subheader(StackTitle, append_line);
	tracer.current_stacktrace(ModuleName, append_line);

	{
		os::process::enum_processes const Enum;
		const auto CurrentPid = GetCurrentProcessId();
		const auto CurrentEntry = std::ranges::find(Enum, CurrentPid, &os::process::enum_process_entry::Pid);
		if (CurrentEntry != Enum.cend())
		{
			for (const auto& i: CurrentEntry->Threads)
			{
				const auto Tid = std::bit_cast<uintptr_t>(i.ClientId.UniqueThread);
				if (Tid == CurrentThreadId)
					continue;

				const auto [Thread, ThreadTitle] = open_thread_and_get_name(Tid);

				make_header(ThreadTitle, append_line);

				if (!Thread)
					continue;

				SuspendThread(Thread.native_handle());
				SCOPE_EXIT{ ResumeThread(Thread.native_handle()); };

				std::visit(overload
				{
					[&](NTSTATUS const Status)
					{
						append_line(far::format(L"Error getting thread status: {}"sv, os::format_ntstatus(Status)));
					},
					[&](os::error_state const& State)
					{
						append_line(concat(LastErrorTitle, ' ', State.Win32ErrorStr()));
						append_line(concat(NtStatusTitle, ' ', State.NtErrorStr()));
					}
				}, get_thread_status(Thread.native_handle()));

				CONTEXT ThreadContext{};
				ThreadContext.ContextFlags = CONTEXT_ALL;
				if (!GetThreadContext(Thread.native_handle(), &ThreadContext))
				{
					append_line(far::format(L"Error getting thread context: {}"sv, os::last_error()));
					continue;
				}

				make_subheader(StackTitle, append_line);
				const auto ThreadStack = tracer.stacktrace(ModuleName, ThreadContext, Thread.native_handle());
				tracer.get_symbols(ModuleName, ThreadStack, append_line);

				make_subheader(RegistersTitle, append_line);
				read_registers(Strings, ThreadContext, Eol);

				make_subheader(DisassemblyTitle, append_line);
				DebugClient.disassembly(ModuleName, ThreadStack, Eol);
			}
		}
	}

	make_header(L"Modules"sv, append_line);
	read_modules(Strings, Eol);

	make_header(L"Environment"sv, append_line);
	read_env(Strings, Eol);

	return Strings;
}
#else
static string get_locale()
{
	const auto Name = setlocale(LC_CTYPE, {});
	return Name? encoding::utf8::get_chars(Name) : L"Unknown"s;
}

static string get_terminal()
{
	const auto Term = os::env::get(L"TERM"sv);
	return concat(Term.empty()? L"Unknown"sv : Term, isatty(STDOUT_FILENO)? L""sv : L" (redirected)"sv);
}

static string memory_status()
{
	rusage Usage;
	if (getrusage(RUSAGE_SELF, &Usage))
		return os::last_error().to_string();

#ifdef __APPLE__
	// In bytes
	Usage.ru_maxrss /= 1024;
#endif

	return far::format(L"{} KiB resident at most"sv, Usage.ru_maxrss);
}

static auto format_thread(DWORD const ThreadId, string_view const Name, string_view const Prefix)
{
	auto Result = far::format(L"{} {}"sv, Prefix, ThreadId);
	if (!Name.empty())
		far::format_to(Result, L" ({})"sv, Name);
	return Result;
}

// Only the ids and the names: there is no safe way to get the stack of another thread
static void read_threads(string& To, string_view const Eol)
{
#ifdef __APPLE__
	const auto Task = mach_task_self();

	thread_act_array_t Threads{};
	mach_msg_type_number_t ThreadsCount{};

	if (const auto Result = task_threads(Task, &Threads, &ThreadsCount); Result != KERN_SUCCESS)
	{
		append(To, encoding::utf8::get_chars(mach_error_string(Result)), Eol);
		return;
	}

	const std::span ThreadsSpan(Threads, ThreadsCount);

	SCOPE_EXIT
	{
		for (const auto i: ThreadsSpan)
			mach_port_deallocate(Task, i);

		vm_deallocate(Task, std::bit_cast<vm_address_t>(Threads), ThreadsSpan.size_bytes());
	};

	for (const auto i: ThreadsSpan)
	{
		thread_identifier_info_data_t Id{};
		mach_msg_type_number_t IdCount = THREAD_IDENTIFIER_INFO_COUNT;

		// The thread could have finished already
		if (thread_info(i, THREAD_IDENTIFIER_INFO, reinterpret_cast<thread_info_t>(&Id), &IdCount) != KERN_SUCCESS)
			continue;

		thread_extended_info_data_t Info{};
		mach_msg_type_number_t InfoCount = THREAD_EXTENDED_INFO_COUNT;
		if (thread_info(i, THREAD_EXTENDED_INFO, reinterpret_cast<thread_info_t>(&Info), &InfoCount) != KERN_SUCCESS)
			Info = {};

		const std::string_view Name(Info.pth_name, strnlen(Info.pth_name, std::size(Info.pth_name)));

		// The same as os::get_current_thread_id
		far::format_to(To, L"{}{}{}{}"sv, static_cast<DWORD>(Id.thread_id), ColumnSeparator, os::fs::from_native(Name), Eol);
	}
#else
	std::error_code Error;
	for (std::filesystem::directory_iterator Iterator("/proc/self/task", Error), End; !Error && Iterator != End; Iterator.increment(Error))
	{
		std::string Name;
		std::ifstream Stream(Iterator->path() / "comm");
		std::getline(Stream, Name);

		append(To, os::fs::from_native(Iterator->path().filename().native()), ColumnSeparator, os::fs::from_native(Name), Eol);
	}

	if (Error)
		append(To, os::format_errno(Error.value()), Eol);
#endif
}

static void read_modules(string& To, string_view const Eol)
{
	struct module_info
	{
		uintptr_t Begin, End;
		std::string Name;
	};

	std::vector<module_info> Modules;

#ifdef __APPLE__
	for (const auto i: std::views::iota(uint32_t{}, _dyld_image_count()))
	{
		// Another thread could have unloaded something in the meantime
		const auto Header = std::bit_cast<mach_header_64 const*>(_dyld_get_image_header(i));
		const auto Name = _dyld_get_image_name(i);
		if (!Header || !Name || Header->magic != MH_MAGIC_64)
			continue;

		const auto Slide = static_cast<uintptr_t>(_dyld_get_image_vmaddr_slide(i));
		auto Begin = std::numeric_limits<uintptr_t>::max(), End = uintptr_t{};

		auto Command = std::bit_cast<std::byte const*>(Header + 1);
		for (const auto CommandIndex: std::views::iota(uint32_t{}, Header->ncmds))
		{
			(void)CommandIndex;

			load_command Info;
			std::memcpy(&Info, Command, sizeof(Info));

			if (Info.cmd == LC_SEGMENT_64)
			{
				segment_command_64 Segment;
				std::memcpy(&Segment, Command, sizeof(Segment));

				// Only the code: in the shared cache of the loader the other segments are far away and mixed with those of other libraries
				if (Segment.initprot & VM_PROT_EXECUTE)
				{
					Begin = std::min(Begin, static_cast<uintptr_t>(Segment.vmaddr + Slide));
					End = std::max(End, static_cast<uintptr_t>(Segment.vmaddr + Slide + Segment.vmsize));
				}
			}

			Command += Info.cmdsize;
		}

		if (End)
			Modules.emplace_back(Begin, End, Name);
	}
#else
	// The loader is locked inside of the callback, so nothing complex there. Exceptions cannot cross C code.
	dl_iterate_phdr([](dl_phdr_info* const Info, size_t, void* const Param) -> int
	{
		try
		{
			auto Begin = std::numeric_limits<uintptr_t>::max(), End = uintptr_t{};

			for (const auto& i: std::span(Info->dlpi_phdr, Info->dlpi_phnum))
			{
				if (i.p_type != PT_LOAD)
					continue;

				Begin = std::min(Begin, static_cast<uintptr_t>(Info->dlpi_addr + i.p_vaddr));
				End = std::max(End, static_cast<uintptr_t>(Info->dlpi_addr + i.p_vaddr + i.p_memsz));
			}

			if (End)
				static_cast<std::vector<module_info>*>(Param)->emplace_back(Begin, End, Info->dlpi_name);

			return 0;
		}
		catch (...)
		{
			return 1;
		}
	}, &Modules);
#endif

	for (const auto& i: Modules)
	{
		// The name of the program itself is empty
		far::format_to(To, L"{:016X} - {:016X}{}{}{}"sv,
			i.Begin,
			i.End,
			ColumnSeparator,
			i.Name.empty()? os::fs::get_current_process_file_name() : os::fs::from_native(i.Name),
			Eol
		);
	}
}

static string collect_information(
	exception_context const& Context,
	source_location const& Location,
	string_view const PluginInfo,
	string_view const ModuleName,
	string_view const Type,
	string_view const Message,
	error_state_ex const& ErrorState,
	exception_origin const* const Origin
)
{
	string Strings;
	Strings.reserve(1024);

	const auto Eol = eol::system.str();

	const auto append_line = [&](string_view const Line = {})
	{
		append(Strings, Line, Eol);
	};

	string Exception(Context.name()), Details(Message);

	if (!Type.empty())
	{
		append(Exception, L" ("sv, Type, L')');
	}
	else if (const auto [ObjectType, ObjectValue] = extract_object_type_and_value(); !ObjectType.empty())
	{
		append(Exception, L" ("sv, ObjectType, L')');
		Details = ObjectValue;
	}

	// The command line and the environment can contain anything, e.g. passwords, so they are not here
	std::pair<string_view, string> const ExceptionInfo[]
	{
		{ L"Exception:"sv, Exception },
		{ L"Details:  "sv, Details },
		{ L"errno:    "sv, ErrorState.system_error() },
		{ L"Location: "sv, source_location_to_string(Location) },
		{ L"Module:   "sv, string(ModuleName) },
		{ L"Plugin:   "sv, PluginInfo.empty()? L"N/A"s : string(PluginInfo) },
	},
	SystemInfo[]
	{
		{ L"Far:      "sv, self_version() },
		{ L"Compiler: "sv, build::compiler() },
		{ L"Library:  "sv, build::library() },
		{ L"File time:"sv, file_timestamp() },
		{ L"Time:     "sv, system_timestamp() },
		{ L"Local:    "sv, local_timestamp() },
		{ L"OS:       "sv, os::version::os_version() },
		{ L"Locale:   "sv, get_locale() },
		{ L"Terminal: "sv, get_terminal() },
		{ L"Root:     "sv, os::security::is_admin()? L"Yes"s : L"No"s },
		{ L"Memory:   "sv, memory_status() },
	};

	const auto print_info_block = [&](string& To, std::span<std::pair<string_view, string> const> const Info)
	{
		for (const auto& [Label, Value]: Info)
			append(To, Label, L' ', Value, Eol);
	};

	string LogMessage;
	print_info_block(LogMessage, ExceptionInfo);
	LOGERROR(L"\n{}\n"sv, LogMessage);

	make_header(L"Summary"sv, append_line);
	print_info_block(Strings, ExceptionInfo);

	make_header(L"System information"sv, append_line);
	print_info_block(Strings, SystemInfo);

	if (Origin)
	{
		make_header(format_thread(Origin->ThreadId, Origin->ThreadName, L"Exception in thread"sv), append_line);
		make_subheader(L"Stack (where the exception was caught)"sv, append_line);
		tracer.get_symbols(ModuleName, Origin->Stack, append_line);
	}

	make_header(format_thread(Context.thread_id(), Context.thread_name(), Origin? L"Rethrow in thread"sv : L"Exception in thread"sv), append_line);
	make_subheader(L"Stack (exception handler)"sv, append_line);
	tracer.current_stacktrace(ModuleName, append_line);

	make_header(L"Threads"sv, append_line);
	read_threads(Strings, Eol);

	make_header(L"Modules"sv, append_line);
	read_modules(Strings, Eol);

	return Strings;
}
#endif

static auto plugin_info(Plugin const* const PluginModule)
{
	if (!PluginModule)
		return L""s;

	// If we don't even have the title, something must have gone terribly wrong during plugin loading, no point in looking further
	if (PluginModule->Title().empty())
		return PluginModule->ModuleName();

	return far::format(L"{} {} ({}, {})"sv,
		PluginModule->Title(),
		version_to_string(PluginModule->version()),
		PluginModule->Description(),
		PluginModule->Author()
	);
}

static handler_result handle_generic_exception(
	exception_context const& Context,
	source_location const& Location,
	Plugin const* const PluginModule,
	string_view const Type,
	string_view const Message,
	error_state_ex const& ErrorState,
#ifdef _WIN32
	HANDLE const ExceptionThread = {},
	DWORD const ExceptionThreadId = {},
	std::span<os::debug::stack_frame const> const NestedStack = {}
#else
	exception_origin const* const Origin = {}
#endif
)
{
	static bool ExceptionHandlingIgnored = false;
	if (ExceptionHandlingIgnored)
		return handler_result::continue_search;

	if (s_ExceptionHandlingInprogress)
	{
#ifndef _WIN32
		os::terminal::leave_on_crash();
		crash::text Text;
		(Text << "\nFar Manager: another exception while the previous one is being handled\n"sv).write(STDERR_FILENO);
#endif
		terminate_process(Context.code());
	}

	s_ExceptionHandlingInprogress = true;
	SCOPE_EXIT{ s_ExceptionHandlingInprogress = false; };

	const auto ModuleName = PluginModule?
		PluginModule->ModuleName() :
		Global?
			Global->g_strFarModuleName :
			os::fs::get_current_process_file_name();

#ifdef _WIN32
	SCOPED_ACTION(tracer_detail::tracer::with_symbols)(PluginModule? ModuleName : L""sv);
#endif

	const auto ReportToStdErr = is_report_to_stderr();
	const auto ReportLocation = ReportToStdErr? L"below"s : get_report_location();

	LOGERROR(L"Unhandled exception, see {} for details"sv, ReportLocation);

	const auto PluginInfo = plugin_info(PluginModule);

#ifdef _WIN32
	constexpr auto MinidumpFlags = static_cast<MINIDUMP_TYPE>(
		MiniDumpNormal |
		MiniDumpWithHandleData |
		MiniDumpWithUnloadedModules |
		MiniDumpWithIndirectlyReferencedMemory |
		MiniDumpWithProcessThreadData |
		MiniDumpWithThreadInfo
	);

	constexpr auto FulldumpFlags = static_cast<MINIDUMP_TYPE>(
		MinidumpFlags |
		MiniDumpWithFullMemory |
		MiniDumpIgnoreInaccessibleMemory
	);

	const auto MinidumpNormal = !s_ReportToStdErr && write_minidump(Context, path::join(ReportLocation, WIDE_SV(MINIDUMP_NAME)), MinidumpFlags);
	const auto MinidumpFull = !s_ReportToStdErr && write_minidump(Context, path::join(ReportLocation, WIDE_SV(FULLDUMP_NAME)), FulldumpFlags);
	const auto BugReport = collect_information(Context, Location, PluginInfo, ModuleName, Type, Message, ErrorState, ExceptionThread, ExceptionThreadId, NestedStack);
#else
	// We never dump the memory: it is full of other people's secrets. Core dumps are up to the system and its settings.
	const auto BugReport = collect_information(Context, Location, PluginInfo, ModuleName, Type, Message, ErrorState, Origin);
#endif
	const auto ReportOnDisk = !ReportToStdErr && write_report(BugReport, path::join(ReportLocation, WIDE_SV(BUGREPORT_NAME)));
#ifdef _WIN32
	const auto ReportInClipboard = !ReportToStdErr && !ReportOnDisk && SetClipboardText(BugReport);
#endif
	const auto ReadmeOnDisk = !ReportToStdErr && write_readme(path::join(ReportLocation, L"README.txt"sv));
#ifdef _WIN32
	const auto AnythingOnDisk = ReportOnDisk || MinidumpNormal || MinidumpFull || ReadmeOnDisk;

	if (AnythingOnDisk && os::is_interactive_user_session())
		OpenFolderInShell(ReportLocation);

	const auto UseDialog = !ReportToStdErr && !ForceStderrExceptionUI && Global && Global->WindowManager && !Global->WindowManager->ManagerIsDown();
	const auto CanContinue = !(Context.exception_record().ExceptionFlags & EXCEPTION_NONCONTINUABLE);

	const auto Result =
		(UseDialog? ExcDialog : ExcConsole)(
			Context.code(),
			CanContinue,
			AnythingOnDisk? ReportLocation : ReportInClipboard? msg(lng::MExceptionDialogClipboard) : BugReport,
			PluginInfo
		);
#else
	// The readme is useless without the report
	(void)ReadmeOnDisk;

	// Only the main thread can use the window manager.
	// If the report could not be saved, it goes to stderr, where it can be seen and redirected.
	// Not to the clipboard: in X11 its contents belong to the process, which is probably about to end.
	const auto UseDialog = s_ExcDialog && ReportOnDisk && !ForceStderrExceptionUI && Global && Global->IsMainThread() && Global->WindowManager && !Global->WindowManager->ManagerIsDown();
	// C++ exceptions are never continuable
	const auto CanContinue = false;

	const auto Result =
		(UseDialog? s_ExcDialog : ExcConsole)(
			Context.code(),
			CanContinue,
			ReportOnDisk? ReportLocation : BugReport,
			PluginInfo
		);
#endif

	switch (Result)
	{
	case handler_result::continue_execution:
		break;

	case handler_result::execute_handler:
		break;

	case handler_result::continue_search:
		ExceptionHandlingIgnored = true;
		break;
	}

	return Result;
}

void restore_system_exception_handler()
{
	disable_exception_handling();
#ifdef _WIN32
	os::unset_error_mode(SEM_NOGPFAULTERRORBOX);
#endif
	// In POSIX the system handler is the default action of the signal, and our handlers always end with it
}

class far_wrapper_exception final: public far_exception, public std::nested_exception
{
public:
	explicit far_wrapper_exception(source_location const& Location):
		far_exception(L"exception_ptr"sv, true, Location)
	{
	}

#ifdef _WIN32
	std::span<os::debug::stack_frame const> get_stack() const noexcept { return m_Stack; }
	auto get_thread_handle() const noexcept { return m_ThreadHandle->native_handle(); }
	auto get_thread_id() const noexcept { return m_ThreadId; }

private:
	std::shared_ptr<os::handle> m_ThreadHandle{ std::make_shared<os::handle>(os::OpenCurrentThread()) };
	DWORD m_ThreadId{ GetCurrentThreadId() };
	std::vector<os::debug::stack_frame> m_Stack{ tracer.exception_stacktrace({}) };
#else
	exception_origin const& origin() const noexcept { return m_Origin; }

private:
	// The stack of the exception itself is not available, see os::debug::exception_stacktrace.
	// The place where it was caught is the next best thing, and the report says what it is.
	exception_origin m_Origin
	{
		os::get_current_thread_id(),
		os::debug::get_thread_name(),
		tracer.current_stacktrace({})
	};
#endif
};

static_assert(std::derived_from<far_wrapper_exception, std::nested_exception>);

std::exception_ptr wrap_current_exception(source_location const& Location)
{
	try
	{
		throw far_wrapper_exception(Location);
	}
	catch (...)
	{
		return std::current_exception();
	}
}

void rethrow_if(std::exception_ptr& Ptr)
{
	if (Ptr)
		std::rethrow_exception(std::exchange(Ptr, {}));
}

#ifdef _WIN32
static std::pair<string, string> extract_nested_exceptions(EXCEPTION_RECORD const& Record, const std::exception& Exception, bool Top = true)
{
	auto Result = extract_object_type_and_value(Record);
#else
// The Exception must be the one that is being handled
static std::pair<string, string> extract_nested_exceptions(const std::exception& Exception, bool Top = true)
{
	auto Result = extract_object_type_and_value();
#endif
	auto& [ObjectType, What] = Result;

	// far_exception.what() returns additional information (function, file and line).
	// We don't need it on top level because it's extracted separately
	if (const auto FarException = Top? dynamic_cast<const detail::far_base_exception*>(&Exception) : nullptr)
	{
		What = FarException->message();
		if (ObjectType.empty())
			ObjectType = WIDE_SV_LITERAL(detail::far_base_exception);
	}
	else
	{
		What = encoding::utf8_or_ansi::get_chars(Exception.what());
		if (ObjectType.empty())
			ObjectType = WIDE_SV_LITERAL(std::exception);
	}

	try
	{
		std::rethrow_if_nested(Exception);
	}
	catch (std::exception const& e)
	{
#ifdef _WIN32
		const auto& [NestedObjectType, NestedWhat] = extract_nested_exceptions(*os::debug::exception_information().ExceptionRecord, e, false);
#else
		const auto& [NestedObjectType, NestedWhat] = extract_nested_exceptions(e, false);
#endif
		ObjectType = concat(NestedObjectType, L" -> "sv, ObjectType);
		What = concat(NestedWhat, L" -> "sv, What);
	}
	catch (...)
	{
#ifdef _WIN32
		auto [NestedObjectType, NestedObjectValue] = extract_object_type_and_value(*os::debug::exception_information().ExceptionRecord);
#else
		auto [NestedObjectType, NestedObjectValue] = extract_object_type_and_value();
#endif

		if (NestedObjectType.empty())
			NestedObjectType = L"Unknown"sv;

		if (NestedObjectValue.empty())
			NestedObjectValue = L"?"sv;

		ObjectType = concat(NestedObjectType, L" -> "sv, ObjectType);
		What = concat(NestedObjectValue, L" -> "sv, What);
	}

	return Result;
}

static bool handle_std_exception(
	exception_context const& Context,
	const std::exception& e,
	const Plugin* const Module,
	source_location const& Location
)
{
	error_state_ex const LastError{ os::last_error(), {}, errno };
#ifdef _WIN32
	const auto& [Type, What] = extract_nested_exceptions(Context.exception_record(), e);
#else
	const auto& [Type, What] = extract_nested_exceptions(e);
#endif

	if (const auto FarException = dynamic_cast<const detail::far_base_exception*>(&e))
	{
		const auto Wrapper = dynamic_cast<const far_wrapper_exception*>(&e);
#ifndef _WIN32
		return handle_generic_exception(Context, FarException->location(), Module, Type, What, *FarException, Wrapper? &Wrapper->origin() : nullptr) == handler_result::execute_handler;
#else
		const auto [ExceptionThread, ExceptionThreadId, NestedStack] = Wrapper? std::tuple{ Wrapper->get_thread_handle(), Wrapper->get_thread_id(), Wrapper->get_stack() } : std::tuple<HANDLE, DWORD, std::span<os::debug::stack_frame const>>{};

		return handle_generic_exception(Context, FarException->location(), Module, Type, What, *FarException, ExceptionThread, ExceptionThreadId, NestedStack) == handler_result::execute_handler;
#endif
	}

	return handle_generic_exception(Context, Location, Module, Type, What, LastError) == handler_result::execute_handler;
}

void handle_std_exception(const std::exception& e, const Plugin* const Module, source_location const& Location)
{
#ifdef _WIN32
	if (!handle_std_exception(exception_context(os::debug::exception_information()), e, Module, Location))
#else
	if (!handle_std_exception(exception_context(CppExceptionName), e, Module, Location))
#endif
		throw;
}

void handle_std_exception(const std::exception& e, source_location const& Location)
{
	handle_std_exception(e, {}, Location);
	std::unreachable();
}

#ifdef _WIN32
class seh_exception::seh_exception_impl
{
public:
	explicit seh_exception_impl(EXCEPTION_POINTERS const& Pointers):
		Context(Pointers),
		ErrorState(os::last_error())
	{}

	seh_exception_context Context;
	os::error_state ErrorState;
};

seh_exception::seh_exception():
	os::event(os::event::type::manual, os::event::state::nonsignaled)
{}

seh_exception::~seh_exception()
{
	if (m_Impl)
		raise();
}

void seh_exception::set(EXCEPTION_POINTERS const& Pointers)
{
	m_Impl = std::make_unique<seh_exception_impl>(Pointers);
	event::set();
}

void seh_exception::raise()
{
	assert(m_Impl);

	ULONG_PTR const Arguments[]
	{
		std::bit_cast<ULONG_PTR>(this)
	};

	RaiseException(STATUS_FAR_THREAD_RETHROW, 0, static_cast<DWORD>(std::size(Arguments)), Arguments);
}

void seh_exception::dismiss()
{
	m_Impl.reset();
	reset();
}

seh_exception::seh_exception_impl const& seh_exception::get() const
{
	return *m_Impl;
}

static handler_result handle_seh_exception(
	exception_context const& Context,
	Plugin const* const PluginModule,
	source_location const& Location
)
{
	error_state_ex const LastError{ os::last_error(), {}, errno };
	const auto& Record = Context.exception_record();

	if (Record.ExceptionCode == static_cast<DWORD>(STATUS_FAR_THREAD_RETHROW) && Record.NumberParameters == 1)
	{
		const auto& OriginalExceptionData = std::bit_cast<seh_exception const*>(Record.ExceptionInformation[0])->get();
		// We don't need to care about the rethrow stack here: SEH is synchronous, so it will be a part of the handler stack
		return handle_generic_exception(OriginalExceptionData.Context, Location, PluginModule, {}, {}, OriginalExceptionData.ErrorState);
	}

	for (const auto& i : enum_catchable_objects(Record))
	{
		if (contains(i.type_name, "std::exception"))
			return handle_std_exception(Context, view_as<std::exception>(Record.ExceptionInformation[1]), PluginModule, Location)?
				handler_result::execute_handler :
				handler_result::continue_search;
	}

	return handle_generic_exception(Context, Location, PluginModule, {}, {}, LastError);
}

#endif

void handle_unknown_exception(const Plugin* const Module, source_location const& Location)
{
#ifdef _WIN32
	if (handle_seh_exception(exception_context(os::debug::exception_information()), Module, Location) != handler_result::execute_handler)
		throw;
#else
	error_state_ex const LastError{ os::last_error(), {}, errno };

	if (handle_generic_exception(exception_context(CppExceptionName), Location, Module, {}, {}, LastError) != handler_result::execute_handler)
		throw;
#endif
}

void handle_unknown_exception(source_location const& Location)
{
	handle_unknown_exception({}, Location);
	std::unreachable();
}

#ifdef _WIN32
static handler_result abort_handler_impl()
{
	if (!HandleCppExceptions)
		return handler_result::continue_search;

	static std::atomic_bool InsideHandler{};
	if (InsideHandler.exchange(true))
		os::process::terminate(STATUS_FATAL_APP_EXIT);

	SCOPE_EXIT{ InsideHandler = false; };

	constexpr auto Location = source_location::current();

	// If it's a SEH or a C++ exception implemented in terms of SEH (and not a fake for GCC) it's better to handle it as SEH
	if (const auto Info = os::debug::exception_information(); Info.ContextRecord && Info.ExceptionRecord && !is_fake_cpp_exception(*Info.ExceptionRecord))
	{
		if (handle_seh_exception(exception_context(Info), {}, Location) == handler_result::continue_search)
			return handler_result::continue_search;
	}

	// It's a C++ exception, implemented in some other way (GCC)
	if (const auto CurrentException = std::current_exception())
	{
		try
		{
			std::rethrow_exception(CurrentException);
		}
		catch (std::exception const& e)
		{
			handle_std_exception(e, Location);
		}
		catch (...)
		{
			handle_unknown_exception(Location);
		}
	}

	// No exception in flight, must be a direct call
	exception_context const Context{ os::debug::fake_exception_information(STATUS_FAR_ABORT) };
	error_state_ex const LastError{ os::last_error(), {}, errno };

	return handle_generic_exception(Context, Location, {}, {}, L"Abnormal termination"sv, LastError);
}

static LONG WINAPI unhandled_exception_filter_impl(EXCEPTION_POINTERS* const Pointers)
{
	return detail::seh_filter(Pointers, {});
}

unhandled_exception_filter::unhandled_exception_filter():
	m_PreviousFilter(SetUnhandledExceptionFilter(unhandled_exception_filter_impl))
{
}

unhandled_exception_filter::~unhandled_exception_filter()
{
	SetUnhandledExceptionFilter(m_PreviousFilter);
}


#if !LIBRARY(MSVC)
// For GCC. For some reason the default one works in Debug, but not in Release.
#ifndef _DEBUG
extern "C"
{
	void __cxa_pure_virtual();

	void __cxa_pure_virtual()
	{
		std::abort();
	}
}
#endif
#endif

static void signal_handler_impl(int const Signal)
{
	switch (Signal)
	{
	case SIGABRT:
		// terminate() defaults to abort(), so this also covers various C++ runtime failures.
		if (abort_handler_impl() == handler_result::continue_search)
			restore_system_exception_handler();
		break;

	default:
		break;
	}
}

signal_handler::signal_handler():
	m_PreviousHandler(std::signal(SIGABRT, signal_handler_impl))
{
}

signal_handler::~signal_handler()
{
	if (m_PreviousHandler != SIG_ERR)
		std::signal(SIGABRT, m_PreviousHandler);
}
#else
static handler_result terminate_handler_report()
{

	error_state_ex const LastError{ os::last_error(), {}, errno };
	constexpr auto Location = source_location::current();
	exception_context const Context(L"std::terminate"sv);

	if (const auto CurrentException = std::current_exception())
	{
		// Nothing can leave this function, so unlike the public handlers these do not rethrow
		try
		{
			std::rethrow_exception(CurrentException);
		}
		catch (std::exception const& e)
		{
			return handle_std_exception(Context, e, {}, Location)?
				handler_result::execute_handler :
				handler_result::continue_search;
		}
		catch (...)
		{
			return handle_generic_exception(Context, Location, {}, {}, {}, LastError);
		}
	}

	return handle_generic_exception(Context, Location, {}, {}, L"Abnormal termination"sv, LastError);
}

static std::terminate_handler s_DefaultTerminateHandler;

// Unlike SIGABRT, this is a regular function call, so it is fine to allocate memory, write files and show dialogs here.
// If nobody is going to catch the exception, the stack is usually still intact.
[[noreturn]]
static void terminate_handler_impl()
{
	if (HandleCppExceptions)
	{
		static std::atomic<DWORD> s_Thread;
		const auto ThisThread = os::get_current_thread_id();

		if (DWORD Thread{}; !s_Thread.compare_exchange_strong(Thread, ThisThread))
		{
			// The report itself has failed. At least there will be a short one from the signal handler.
			if (Thread == ThisThread)
				std::abort();

			// Another thread is already on it, and the whole process is about to end. Do not interrupt its report.
			for (;;)
				pause();
		}

		// The name is static, it will survive anything
		const auto TypeInfo = abi::__cxa_current_exception_type();

		try
		{
			(void)terminate_handler_report();

			// It is not possible to continue from here, regardless of the choice.
			// Everything has been reported already, the signal handler will only restore the terminal.
			restore_system_exception_handler();
		}
		catch (...)
		{
			// E.g. there is no memory. The signal handler is still enabled and will add a short report.
			os::terminal::leave_on_crash();

			crash::text Text;
			Text << "\nFar Manager: unhandled exception"sv;
			if (TypeInfo)
				Text << " "sv << TypeInfo->name();
			(Text << ", failed to create a report\n"sv).write(STDERR_FILENO);
		}
	}
	else
	{
		// The default handler prints the exception, and it should be visible
		os::terminal::leave_on_crash();

		if (s_DefaultTerminateHandler)
			s_DefaultTerminateHandler();
	}

	std::abort();
}

static constexpr int HardwareSignals[]{ SIGSEGV, SIGBUS, SIGFPE, SIGILL };

unhandled_exception_filter::unhandled_exception_filter():
	m_PreviousHandler(std::set_terminate(terminate_handler_impl))
{
	s_DefaultTerminateHandler = m_PreviousHandler;
	s_ExcDialog = ExcDialog;
	s_GetMessage = [](lng const Id, string_view const Default)
	{
		return far_language::instance().is_loaded()? msg(Id) : string(Default);
	};

	crash::install(HardwareSignals);
}

unhandled_exception_filter::~unhandled_exception_filter()
{
	crash::uninstall(HardwareSignals);
	std::set_terminate(m_PreviousHandler);
}

// Direct calls of abort(): failed assertions, heap corruption detected by glibc, other libraries.
static constexpr int AbortSignals[]{ SIGABRT };

signal_handler::signal_handler()
{
	crash::install(AbortSignals);
}

signal_handler::~signal_handler()
{
	crash::uninstall(AbortSignals);
}
#endif

#ifdef _WIN32

static handler_result invalid_parameter_handler_impl(const wchar_t* const Expression, const wchar_t* const Function, const wchar_t* const File, unsigned int const Line)
{
	if (!HandleCppExceptions)
		return handler_result::continue_search;

	static auto InsideHandler = false;
	if (InsideHandler)
		os::process::terminate(STATUS_INVALID_CRUNTIME_PARAMETER);

	InsideHandler = true;
	SCOPE_EXIT{ InsideHandler = false; };

	exception_context const Context{ os::debug::fake_exception_information(STATUS_INVALID_CRUNTIME_PARAMETER, true) };
	error_state_ex const LastError{ os::last_error(), {}, errno };
	constexpr auto Location = source_location::current();

	return handle_generic_exception(
		Context,
		Function && File?
		source_location(encoding::utf8::get_bytes(Function).c_str(), encoding::utf8::get_bytes(File).c_str(), Line) :
		Location,
		{},
		{},
		NullToEmpty(Expression),
		LastError
	);
}

static void invalid_parameter_handler_impl(const wchar_t* const Expression, const wchar_t* const Function, const wchar_t* const File, unsigned int const Line, uintptr_t const Reserved)
{
	if (invalid_parameter_handler_impl(Expression, Function, File, Line) == handler_result::continue_search)
	{
		restore_system_exception_handler();
		_set_invalid_parameter_handler({});
#ifdef _UCRT
#ifdef _DEBUG
		_invalid_parameter(Expression, Function, File, Line, Reserved);
#else
		_invalid_parameter_noinfo();
#endif
#else
		os::process::terminate(STATUS_INVALID_CRUNTIME_PARAMETER);
#endif
	}
}

invalid_parameter_handler::invalid_parameter_handler():
	m_PreviousHandler(_set_invalid_parameter_handler(invalid_parameter_handler_impl))
{
}

invalid_parameter_handler::~invalid_parameter_handler()
{
	_set_invalid_parameter_handler(m_PreviousHandler);
}

static handler_result assert_handler_impl(string_view const Message, source_location const& Location = source_location::current())
{
	// We only want to intercept asserts on CI (where s_ReportToStdErr is set).
	// For normal interactive debugging the standard CRT dialog is more convenient.
	if (!HandleCppExceptions || !s_ReportToStdErr)
		return handler_result::continue_search;

	static auto InsideHandler = false;
	if (InsideHandler)
		os::process::terminate(STATUS_ASSERTION_FAILURE);

	InsideHandler = true;
	SCOPE_EXIT{ InsideHandler = false; };

	exception_context const Context{ os::debug::fake_exception_information(STATUS_ASSERTION_FAILURE, true) };
	error_state_ex const LastError{ os::last_error(), {}, errno };

	return handle_generic_exception(Context, Location, {}, {}, Message, LastError);
}

#ifdef _DEBUG
#ifdef _UCRT
static int crt_report_hook_impl(int const ReportType, wchar_t* const Message, int*)
{
	const auto MessageStr = trim_right(string_view{ Message });

	switch (ReportType)
	{
	case _CRT_WARN:
		LOGWARNING(L"{}"sv, MessageStr);
		return FALSE;

	case _CRT_ERROR:
		LOGERROR(L"{}"sv, MessageStr);
		return FALSE;

	case _CRT_ASSERT:
		LOGERROR(L"{}"sv, MessageStr);

		switch (assert_handler_impl(MessageStr))
		{
		case handler_result::execute_handler:
			return FALSE;

		case handler_result::continue_execution:
			return TRUE;

		case handler_result::continue_search:
			return FALSE;
		}
	}

	return FALSE;
}
#endif
#endif

crt_report_hook::crt_report_hook()
{
#ifdef _DEBUG
#ifdef _UCRT
	_CrtSetReportHookW2(_CRT_RPTHOOK_INSTALL, crt_report_hook_impl);
#endif
#endif
}

crt_report_hook::~crt_report_hook()
{
#ifdef _DEBUG
#ifdef _UCRT
	_CrtSetReportHookW2(_CRT_RPTHOOK_REMOVE, crt_report_hook_impl);
#endif
#endif
}

#pragma push_macro("_wassert")
#undef _wassert
extern "C" void _wassert(wchar_t const* Message, wchar_t const* File, unsigned Line);
constexpr auto real_wassert = _wassert;
#pragma pop_macro("_wassert")

WARNING_PUSH()
WARNING_DISABLE_MSC(4273) // 'function': inconsistent dll linkage
WARNING_DISABLE_CLANG("-Wmissing-prototypes")
void far_assert(wchar_t const* const Message, wchar_t const* const File, unsigned const Line)
{
	switch (assert_handler_impl(Message, { encoding::utf8::get_bytes(File).c_str(), "assert", Line }))
	{
	case handler_result::execute_handler:
		std::abort();

	case handler_result::continue_execution:
		return;

	case handler_result::continue_search:
		real_wassert(Message, File, Line);
		break;
	}
}
WARNING_POP()

static LONG NTAPI vectored_exception_handler_impl(EXCEPTION_POINTERS* const Pointers)
{
	if (static_cast<NTSTATUS>(Pointers->ExceptionRecord->ExceptionCode) == STATUS_HEAP_CORRUPTION)
	{
		// VEH handlers shouldn't do this in general, but it's not like we can make things much worse at this point anyways.
		return detail::seh_filter(Pointers, {});
	}

	return EXCEPTION_CONTINUE_SEARCH;
}

vectored_exception_handler::vectored_exception_handler():
	m_Handler(os::imports.AddVectoredExceptionHandler? os::imports.AddVectoredExceptionHandler(false, vectored_exception_handler_impl) : nullptr)
{
}

vectored_exception_handler::~vectored_exception_handler()
{
	if (m_Handler && os::imports.RemoveVectoredExceptionHandler)
		os::imports.RemoveVectoredExceptionHandler(m_Handler);
}
#endif

namespace detail
{
	void cpp_try(
		function_ref<void()> const Callable,
		function_ref<void(source_location const&)> const UnknownHandler,
		function_ref<void(std::exception const&, source_location const&)> const StdHandler,
		source_location const& Location
	)
	{
		if (!HandleCppExceptions)
		{
			return Callable();
		}

		if (StdHandler)
		{
			try
			{
				return Callable();
			}
			catch (std::exception const& e)
			{
				return StdHandler(e, Location);
			}
			catch (...)
			{
				return UnknownHandler(Location);
			}
		}

		try
		{
			return Callable();
		}
		catch (...)
		{
			return UnknownHandler(Location);
		}
	}

#ifdef _WIN32
	static thread_local bool StackOverflowHappened;

	void seh_try(function_ref<void()> const Callable, function_ref<DWORD(EXCEPTION_POINTERS*)> const Filter, function_ref<void(DWORD)> const Handler)
	{
#if COMPILER(GCC) || (COMPILER(CLANG) && !defined _WIN64 && defined __GNUC__)
		// GCC doesn't support these currently
		// Clang x86 crashes with "Assertion failed: STI.isTargetWindowsMSVC() && "funclets only supported in MSVC env""
		return Callable();
#else
#if COMPILER(CLANG)
		// Workaround for clang "filter expression type should be an integral value" error
		const auto FilterWrapper = [&](EXCEPTION_POINTERS* const Pointers){ return Filter(Pointers); };
#define Filter FilterWrapper
#endif

		__try
		{
			Callable();
		}
		__except (set_fp_exceptions(false), Filter(GetExceptionInformation()))
		{
			if (StackOverflowHappened)
			{
				if (!_resetstkoflw())
					os::process::terminate(GetExceptionCode());

				StackOverflowHappened = false;
			}

			Handler(GetExceptionCode());
		}

#if COMPILER(CLANG)
#undef Filter
#endif
#endif
	}

	int seh_filter(EXCEPTION_POINTERS const* const Info, Plugin const* const Module, source_location const& Location)
	{
		if (!HandleSehExceptions)
		{
			restore_system_exception_handler();
			return EXCEPTION_CONTINUE_SEARCH;
		}

		set_fp_exceptions(false);
		const exception_context Context(*Info);
		auto Result = handler_result::continue_search;

		if (static_cast<NTSTATUS>(Info->ExceptionRecord->ExceptionCode) == EXCEPTION_STACK_OVERFLOW)
		{
			{
				os::thread([&]
				{
					os::debug::set_thread_name(L"Stack overflow handler");
					Result = handle_seh_exception(Context, Module, Location);
				});
			}

			StackOverflowHappened = true;
		}
		else
		{
			Result = handle_seh_exception(Context, Module, Location);
		}

		switch (Result)
		{
		case handler_result::continue_execution:
			return EXCEPTION_CONTINUE_EXECUTION;

		case handler_result::execute_handler:
			return EXCEPTION_EXECUTE_HANDLER;

		case handler_result::continue_search:
			restore_system_exception_handler();
			return EXCEPTION_CONTINUE_SEARCH;

		default:
			std::unreachable();
		}
	}

	int seh_thread_filter(seh_exception& Exception, EXCEPTION_POINTERS const* const Info)
	{
		if (!HandleSehExceptions)
		{
			restore_system_exception_handler();
			return EXCEPTION_CONTINUE_SEARCH;
		}

		Exception.set(*Info);

		// The thread is about to quit, but we still need it to get the stack trace and write a minidump.
		// It will be released once the corresponding exception context is destroyed.
		// The thread has to be suspended right here in the filter to ensure a successful stack capture.
		SuspendThread(GetCurrentThread());

		return EXCEPTION_EXECUTE_HANDLER;
	}

	void seh_thread_handler(DWORD)
	{
	}
#endif

	void set_fp_exceptions(bool const Enable)
	{
#ifdef _WIN32
		_clearfp();
		_controlfp(Enable? 0 : _MCW_EM, _MCW_EM);
#else
		std::feclearexcept(FE_ALL_EXCEPT);

#ifdef __APPLE__
		// There is no feenableexcept
		std::fenv_t Environment;
		if (std::fegetenv(&Environment))
			return;

#ifdef __aarch64__
		constexpr auto Mask =
			__fpcr_trap_invalid |
			__fpcr_trap_divbyzero |
			__fpcr_trap_overflow |
			__fpcr_trap_underflow |
			__fpcr_trap_inexact;

		if (Enable)
			Environment.__fpcr |= Mask;
		else
			Environment.__fpcr &= ~static_cast<unsigned long long>(Mask);
#else
		// Here the bits disable the exceptions, separately for x87 and SSE
		constexpr unsigned Mask = FE_ALL_EXCEPT, SseMask = Mask << 7;

		if (Enable)
		{
			Environment.__control &= static_cast<unsigned short>(~Mask);
			Environment.__mxcsr &= ~SseMask;
		}
		else
		{
			Environment.__control |= static_cast<unsigned short>(Mask);
			Environment.__mxcsr |= SseMask;
		}
#endif
		std::fesetenv(&Environment);
#else
		if (Enable)
			feenableexcept(FE_ALL_EXCEPT);
		else
			fedisableexcept(FE_ALL_EXCEPT);
#endif
#endif
	}
}

#if defined ENABLE_TESTS && !defined _WIN32

#include "testing.hpp"

#ifdef __APPLE__
#include <sys/ioctl.h>
#include <util.h>
#else
#include <pty.h>
#include <sys/prctl.h>
#endif
#include <sys/wait.h>

namespace
{
	// 0 on success
	int make_pipe(int(&Pipe)[2])
	{
#ifdef __APPLE__
		if (pipe(Pipe))
			return -1;

		for (const auto i: Pipe)
		{
			if (fcntl(i, F_SETFD, FD_CLOEXEC) < 0)
				return -1;
		}

		return 0;
#else
		return pipe2(Pipe, O_CLOEXEC);
#endif
	}

	class report_directory
	{
	public:
		NONCOPYABLE(report_directory);

		report_directory():
			m_Path((std::filesystem::temp_directory_path() / "far_crash_XXXXXX").native())
		{
			REQUIRE(mkdtemp(m_Path.data()));
		}

		~report_directory()
		{
			std::error_code Error;
			std::filesystem::remove_all(m_Path, Error);
		}

		const auto& path() const { return m_Path; }

		// The contents of all the reports
		std::vector<std::string> reports(std::string_view const Name) const
		{
			std::vector<std::string> Result;
			for (const auto& i: std::filesystem::recursive_directory_iterator(m_Path))
			{
				if (!i.is_regular_file() || !i.path().filename().native().starts_with(Name))
					continue;

				// Only for the user
				struct stat Info;
				REQUIRE(!stat(i.path().c_str(), &Info));
				REQUIRE((Info.st_mode & 07777) == (S_IRUSR | S_IWUSR));

				std::ifstream Stream(i.path());
				Result.emplace_back(std::istreambuf_iterator(Stream), std::istreambuf_iterator<char>());
			}

			return Result;
		}

	private:
		std::string m_Path;
	};

	struct child_result
	{
		int Status;
		std::string Output;
	};

	// Everything dangerous happens only in a child process
	child_result run_child(function_ref<void()> const Callable, bool const Terminal = false, std::string_view const Keys = {})
	{
		int Input, Pipe[2]{ -1, -1 };
		winsize Size{ 25, 80, 0, 0 };

		if (!Terminal)
			REQUIRE(!make_pipe(Pipe));

		const auto Pid = Terminal? forkpty(&Input, {}, {}, &Size) : fork();

		if (!Pid)
		{
			// The test framework has its own handlers
			for (int i = 1; i != NSIG; ++i)
				signal(i, SIG_DFL);

			stack_t Stack{};
			Stack.ss_flags = SS_DISABLE;
			sigaltstack(&Stack, {});

			// No core dumps, regardless of the system settings
#ifdef __APPLE__
			rlimit const NoCore{};
			setrlimit(RLIMIT_CORE, &NoCore);
#else
			prctl(PR_SET_DUMPABLE, 0);
#endif
			alarm(30);

			if (Terminal)
			{
				setenv("TERM", "xterm-256color", 1);
			}
			else
			{
				const auto Null = open("/dev/null", O_RDONLY | O_CLOEXEC);
				dup2(Null, STDIN_FILENO);
				dup2(Pipe[1], STDOUT_FILENO);
				dup2(Pipe[1], STDERR_FILENO);
			}

			Callable();
			_exit(EXIT_SUCCESS);
		}

		REQUIRE(Pid > 0);

		if (!Terminal)
		{
			Input = Pipe[0];
			close(Pipe[1]);
		}

		if (!Keys.empty())
			REQUIRE(::write(Input, Keys.data(), Keys.size()) == static_cast<ssize_t>(Keys.size()));

		child_result Result{};
		char Buffer[4096];

		// The terminal returns EIO at the end
		for (ssize_t Read; (Read = ::read(Input, Buffer, std::size(Buffer))) > 0 || (Read < 0 && errno == EINTR); )
		{
			if (Read > 0)
				Result.Output.append(Buffer, Read);
		}

		close(Input);
		REQUIRE(waitpid(Pid, &Result.Status, 0) == Pid);
		return Result;
	}

	[[gnu::noinline]]
	int overflow_stack(int const Value)
	{
		volatile char Buffer[10240];
		Buffer[Value % 42] = 1;

		// Prevent the compiler from detecting recursion on all control paths
		if ([[maybe_unused]] volatile const auto Condition = false)
			return 0;

		// Not a tail call, and the result depends on the buffer
		return overflow_stack(Value + 1) + Buffer[0];
	}

	[[noreturn, gnu::noinline]]
	void throw_error()
	{
		throw std::runtime_error("Za\xC5\xBC");
	}

	void read_null()
	{
		int const* volatile Ptr{};
		[[maybe_unused]] volatile auto Value = *Ptr;
	}
}

TEST_CASE("exception_handler.posix.cpp_try")
{
	REQUIRE(cpp_try([]{ return 1; }, [](source_location const&){ return 2; }) == 1);
	REQUIRE(cpp_try([]() -> int { throw 1; }, [](source_location const&){ return 2; }) == 2);

	// Without the second handler everything is unknown
	REQUIRE(cpp_try([]() -> int { throw std::runtime_error("1"); }, [](source_location const&){ return 2; }) == 2);

	const auto Location = source_location::current();
	const auto run = [&](function_ref<void()> const Callable)
	{
		return cpp_try(
			[&]{ Callable(); return L"none"s; },
			[&](source_location const& ActualLocation)
			{
				REQUIRE(ActualLocation.line() == Location.line());
				return L"unknown"s;
			},
			[&](std::exception const& e, source_location const& ActualLocation)
			{
				REQUIRE(ActualLocation.line() == Location.line());
				return encoding::utf8::get_chars(e.what());
			},
			Location
		);
	};

	REQUIRE(run([]{}) == L"none"sv);
	REQUIRE(run([]{ throw 1; }) == L"unknown"sv);
	REQUIRE(run([]{ throw std::runtime_error("std"); }) == L"std"sv);
	REQUIRE(run([]{ throw far_exception(L"Za\u017C\u00F3\u0142\u0107"sv); }) == L"Za\u017C\u00F3\u0142\u0107"sv);

	// -x
	HandleCppExceptions = false;
	SCOPE_EXIT{ HandleCppExceptions = true; };
	REQUIRE(!is_exception_handling_enabled());
	REQUIRE_THROWS_AS(run([]{ throw 1; }), int);
	REQUIRE_THROWS_AS(run([]{ throw std::runtime_error("std"); }), std::runtime_error);
}

TEST_CASE("exception_handler.posix.exception_ptr")
{
	std::exception_ptr Ptr;
	REQUIRE_NOTHROW(rethrow_if(Ptr));

	DWORD ThreadId{};

	os::thread([&]
	{
		ThreadId = os::get_current_thread_id();
		os::debug::set_thread_name(L"thrower");

		cpp_try([]{ throw std::runtime_error("inner"); }, save_exception_to(Ptr));
	});

	REQUIRE(Ptr);

	auto IsCaught = false;

	try
	{
		rethrow_if(Ptr);
	}
	catch (far_wrapper_exception const& e)
	{
		IsCaught = true;

		REQUIRE(e.origin().ThreadId == ThreadId);
		REQUIRE(e.origin().ThreadId != os::get_current_thread_id());
		REQUIRE(e.origin().ThreadName == L"thrower"sv);
		REQUIRE(!e.origin().Stack.empty());

		const auto [Type, What] = extract_nested_exceptions(e);
		REQUIRE(Type == L"std::runtime_error -> far_wrapper_exception"sv);
		REQUIRE(What == L"inner -> exception_ptr"sv);

		const auto Report = collect_information(exception_context(CppExceptionName), e.location(), {}, {}, Type, What, e, &e.origin());
		REQUIRE(Report.contains(far::format(L"Exception in thread {} (thrower)"sv, ThreadId)));
		REQUIRE(Report.contains(far::format(L"Rethrow in thread {}"sv, os::get_current_thread_id())));
		REQUIRE(Report.contains(L"where the exception was caught"sv));
	}

	REQUIRE(IsCaught);
	REQUIRE(!Ptr);

	const auto Result = cpp_try([]() -> int { throw 1; }, save_exception_and_return<42>(Ptr));
	REQUIRE(Result == 42);
	REQUIRE(Ptr);
}

TEST_CASE("exception_handler.posix.types")
{
	const auto check = [](auto const& Value, string_view const Type, string_view const Result)
	{
		auto IsCaught = false;

		try
		{
			throw Value;
		}
		catch (...)
		{
			IsCaught = true;
			const auto [ActualType, ActualResult] = extract_object_type_and_value();
			REQUIRE(ActualType == Type);
			REQUIRE(ActualResult == Result);
		}

		REQUIRE(IsCaught);
	};

	check(-42, L"int"sv, L"-42"sv);
	check(42u, L"unsigned int"sv, L"42"sv);
	check(std::numeric_limits<long>::min(), L"long"sv, L"-9223372036854775808"sv);
	check(std::numeric_limits<unsigned long>::max(), L"unsigned long"sv, L"18446744073709551615"sv);
	check(-42ll, L"long long"sv, L"-42"sv);
	check(42ull, L"unsigned long long"sv, L"42"sv);
	check(true, L"bool"sv, L"true"sv);
	check(1.5, L"double"sv, L"1.5"sv);
	check(1.5f, L"float"sv, L"1.5"sv);

	const auto check_value = [](auto const& Value, string_view const Result)
	{
		auto IsCaught = false;

		try
		{
			throw Value;
		}
		catch (...)
		{
			IsCaught = true;
			const auto [ActualType, ActualResult] = extract_object_type_and_value();
			REQUIRE(!ActualType.empty());
			REQUIRE(ActualResult == Result);

			// It must remain the current one
			REQUIRE_THROWS_AS(std::rethrow_exception(std::current_exception()), std::remove_cvref_t<decltype(Value)>);
		}

		REQUIRE(IsCaught);
	};

	check_value("Za\xC5\xBC"s, L"Za\u017C"sv);
	check_value(L"Za\u017C"s, L"Za\u017C"sv);

	// Pointers must not be dereferenced, whatever they are
	const auto InvalidAddress = uintptr_t{ 1 };

	check("literal", L"char const*"sv, {});
	check(static_cast<char const*>(nullptr), L"char const*"sv, {});
	check(std::bit_cast<char const*>(InvalidAddress), L"char const*"sv, {});
	check(std::bit_cast<char*>(InvalidAddress), L"char*"sv, {});
	check(std::bit_cast<wchar_t const*>(InvalidAddress), L"wchar_t const*"sv, {});
	check(std::bit_cast<wchar_t*>(InvalidAddress), L"wchar_t*"sv, {});
	check(std::bit_cast<void const*>(InvalidAddress), L"void const*"sv, {});

	// Anything else
	enum class some_enum { value };
	check_value(some_enum::value, {});

	// No exception
	REQUIRE(extract_object_type_and_value() == std::pair<string, string>{});
}

TEST_CASE("exception_handler.posix.report")
{
	REQUIRE(!setenv("FAR_TEST_PASSWORD", "far_test_secret", 1));
	SCOPE_EXIT{ unsetenv("FAR_TEST_PASSWORD"); };

	const auto Report = collect_information(
		exception_context(CppExceptionName),
		source_location("file.cpp", "function", 42),
		L"Some plugin"sv,
		L"/module.so"sv,
		L"some_type"sv,
		L"Some message"sv,
		error_state_ex{ {}, {}, ENOENT }
	, {});

	for (const auto& i:
	{
		L"C++ exception (some_type)"sv,
		L"Some message"sv,
		L"function, file.cpp(42)"sv,
		L"/module.so"sv,
		L"Some plugin"sv,
#ifdef __APPLE__
		L"libSystem"sv,
#else
		L"libc.so"sv,
#endif
	})
	{
		REQUIRE(Report.contains(i));
	}

	REQUIRE(Report.contains(os::format_errno(ENOENT)));
	REQUIRE(Report.contains(os::fs::get_current_process_file_name()));

	// Whatever is in the environment is not our business
	REQUIRE(!Report.contains(L"far_test_secret"sv));
	REQUIRE(!Report.contains(L"FAR_TEST_PASSWORD"sv));

	report_directory const Directory;
	const auto Path = path::join(os::fs::from_native(Directory.path()), L"report.txt"sv);
	REQUIRE(write_report(L"Za\u017C"sv, Path));
	REQUIRE(Directory.reports("report.txt"sv) == std::vector{ "Za\xC5\xBC"s });

	// Existing files and links must survive
	REQUIRE(!write_report(L"other"sv, Path));
	REQUIRE(!symlink("target", (Directory.path() + "/link.txt").c_str()));
	REQUIRE(!write_report(L"other"sv, path::join(os::fs::from_native(Directory.path()), L"link.txt"sv)));
	REQUIRE(Directory.reports({}) == std::vector{ "Za\xC5\xBC"s });
}

TEST_CASE("exception_handler.posix.signals")
{
	static const struct
	{
		int Signal;
		void(*Callable)();
		std::string_view Text;
	}
	Tests[]
	{
		{ SIGSEGV, read_null,                       "Address: 0x0\n"sv },
		{ SIGSEGV, []{ (void)overflow_stack(0); },  "Address: 0x"sv    },
		{ SIGSEGV, []{ raise(SIGSEGV); },           "Sender:  "sv      },
		{ SIGBUS,  []{ raise(SIGBUS); },            "Sender:  "sv      },
		{ SIGFPE,  []{ raise(SIGFPE); },            "Sender:  "sv      },
#ifdef __aarch64__
		// GCC emits BRK for __builtin_trap on AArch64, which raises SIGTRAP.
		{ SIGILL,  []{ __asm__ volatile("udf #0"); }, "Address: 0x"sv },
#else
		{ SIGILL,  []{ __builtin_trap(); },         "Address: 0x"sv    },
#endif
		{ SIGABRT, []{ std::abort(); },             "Sender:  "sv      },
	};

	for (const auto& i: Tests)
	{
		for (const auto IsEnabled: { true, false })
		{
			CAPTURE(i.Signal, i.Text, IsEnabled);

			report_directory const Directory;

			const auto Result = run_child([&]
			{
				set_report_location(os::fs::from_native(Directory.path()));
				crash::install(HardwareSignals);
				crash::install(AbortSignals);
				HandleSehExceptions = IsEnabled;
				i.Callable();
			});

			// The same as without the handler
			REQUIRE(WIFSIGNALED(Result.Status));
			REQUIRE(WTERMSIG(Result.Status) == i.Signal);

			const auto Reports = Directory.reports("crash_"sv);

			if (!IsEnabled)
			{
				REQUIRE(Reports.empty());
				REQUIRE(Result.Output.empty());
				continue;
			}

			REQUIRE(Reports.size() == 1);
			REQUIRE(Reports[0].contains(crash::signal_name(i.Signal)));
			REQUIRE(Reports[0].contains(i.Text));
			REQUIRE(Reports[0].contains("\nThread:  "sv));
			REQUIRE(Reports[0].ends_with('\n'));

#if defined(__x86_64__) || defined(__aarch64__)
			const auto field = [&](std::string_view const Name)
			{
				const auto Begin = Reports[0].find(Name);
				REQUIRE(Begin != std::string::npos);
				const auto Value = std::string_view(Reports[0]).substr(Begin + Name.size());
				return Value.substr(0, Value.find('\n'));
			};

#ifdef __x86_64__
			REQUIRE(field("\nRIP:     "sv) != "0x0"sv);
			REQUIRE(field("\nRSP:     "sv) != "0x0"sv);
			REQUIRE(field("\nEFLAGS:  "sv).starts_with("0x"sv));

			// The address of an illegal instruction is the address of the instruction
			if (i.Signal == SIGILL)
				REQUIRE(field("\nRIP:     "sv) == field("\nAddress: "sv));
#else
			REQUIRE(field("\nPC:      "sv) != "0x0"sv);
			REQUIRE(field("\nSP:      "sv) != "0x0"sv);
			REQUIRE(field("\nPSTATE:  "sv).starts_with("0x"sv));
			if (i.Signal == SIGILL)
				REQUIRE(field("\nPC:      "sv) == field("\nAddress: "sv));
#endif
#endif
			REQUIRE(Result.Output.contains(crash::signal_name(i.Signal)));
			REQUIRE(Result.Output.contains(Directory.path()));
		}
	}
}

TEST_CASE("exception_handler.posix.signals.thread")
{
	report_directory const Directory;

	const auto Result = run_child([&]
	{
		set_report_location(os::fs::from_native(Directory.path()));
		crash::install(HardwareSignals);

		// All at once, but only one is the first
		std::vector<std::thread> Threads;
		for (int i = 0; i != 8; ++i)
			Threads.emplace_back(read_null);

		for (auto& i: Threads)
			i.join();
	});

	REQUIRE(WIFSIGNALED(Result.Status));
	REQUIRE(WTERMSIG(Result.Status) == SIGSEGV);
	REQUIRE(Directory.reports("crash_"sv).size() == 1);
}

TEST_CASE("exception_handler.posix.signals.stderr")
{
	report_directory const Directory;
	const auto Root = os::fs::from_native(Directory.path());

	// There is nowhere to write
	for (const auto& Location:
	{
		L""s,
		path::join(Root, L"missing"sv, L"directory"sv),
		// Too long on its own
		Root + string(PATH_MAX, L'/'),
		// It fits, but the name of the report does not
		Root + string(PATH_MAX - 1 - Root.size(), L'/'),
	})
	{
		CAPTURE(Location.size());

		const auto Result = run_child([&]
		{
			// It must not be used instead of the new one
			set_report_location(Root);
			set_report_location(Location);
			crash::install(HardwareSignals);
			read_null();
		});

		REQUIRE(WIFSIGNALED(Result.Status));
		REQUIRE(WTERMSIG(Result.Status) == SIGSEGV);
		REQUIRE(Result.Output.contains("Signal:  SIGSEGV"sv));
		REQUIRE(Result.Output.contains("Address: 0x0\n"sv));
		REQUIRE(!Result.Output.contains(", see "sv));
		REQUIRE(Directory.reports({}).empty());
	}
}

TEST_CASE("exception_handler.posix.signals.broken_output")
{
	// Nobody reads stderr and the file cannot be written. It must be still the original signal.
	for (const auto Signal: { SIGSEGV, SIGABRT })
	{
		CAPTURE(Signal);

		report_directory const Directory;

		const auto Result = run_child([&]
		{
			int Pipe[2];
			if (make_pipe(Pipe))
				_exit(2);

			dup2(Pipe[1], STDERR_FILENO);
			close(Pipe[0]);
			close(Pipe[1]);

			rlimit const Limit{ 1, 1 };
			if (setrlimit(RLIMIT_FSIZE, &Limit))
				_exit(3);

			set_report_location(os::fs::from_native(Directory.path()));
			crash::install(HardwareSignals);
			crash::install(AbortSignals);

			if (Signal == SIGABRT)
				std::abort();

			read_null();
		});

		REQUIRE(WIFSIGNALED(Result.Status));
		REQUIRE(WTERMSIG(Result.Status) == Signal);
	}
}

TEST_CASE("exception_handler.posix.signals.install")
{
	const auto Result = run_child([]
	{
		const auto check = [](bool const Condition, int const Code)
		{
			if (!Condition)
				_exit(Code);
		};

		const auto current = [](int const Signal)
		{
			struct sigaction Action;
			sigaction(Signal, {}, &Action);
			return Action;
		};

		// Somebody else's handlers stay
		signal(SIGBUS, SIG_IGN);

		crash::install(HardwareSignals);
		check(crash::is_ours(current(SIGSEGV)), 2);
		check(current(SIGBUS).sa_handler == SIG_IGN, 3);
		check(current(SIGABRT).sa_handler == SIG_DFL, 4);

		// This one is newer
		signal(SIGILL, SIG_IGN);

		crash::uninstall(HardwareSignals);
		check(current(SIGSEGV).sa_handler == SIG_DFL, 5);
		check(current(SIGBUS).sa_handler == SIG_IGN, 6);
		check(current(SIGILL).sa_handler == SIG_IGN, 7);
	});

	REQUIRE(WIFEXITED(Result.Status));
	REQUIRE(WEXITSTATUS(Result.Status) == EXIT_SUCCESS);
}

TEST_CASE("exception_handler.posix.signals.terminal")
{
	// In this order, as in main(): the terminal sees the existing handlers and does not install its own
	for (const auto Signal: { SIGSEGV, SIGABRT })
	{
		for (const auto IsEnabled: { true, false })
		{
			CAPTURE(Signal, IsEnabled);

			report_directory const Directory;

			const auto Result = run_child([&]
			{
				set_report_location(os::fs::from_native(Directory.path()));
				crash::install(HardwareSignals);
				crash::install(AbortSignals);
				HandleSehExceptions = IsEnabled;

				if (!console.SetMode(console.GetInputHandle(), ENABLE_WINDOW_INPUT | ENABLE_MOUSE_INPUT | ENABLE_EXTENDED_FLAGS))
					_exit(2);

				if (Signal == SIGABRT)
					std::abort();

				read_null();
			}, true);

			REQUIRE(WIFSIGNALED(Result.Status));
			REQUIRE(WTERMSIG(Result.Status) == Signal);

			const auto Enter = Result.Output.find("\x1B[?1049h"sv);
			const auto Leave = Result.Output.find("\x1B[?1049l"sv);
			REQUIRE(Enter != std::string::npos);
			REQUIRE(Leave != std::string::npos);
			REQUIRE(Enter < Leave);
			REQUIRE(Directory.reports("crash_"sv).size() == (IsEnabled? 1 : 0));

			// The message must be on the normal screen
			const auto Message = Result.Output.find("fatal signal"sv);
			REQUIRE((Message != std::string::npos) == IsEnabled);
			if (IsEnabled)
				REQUIRE(Leave < Message);
		}
	}
}

TEST_CASE("exception_handler.posix.terminate_process")
{
	const auto Result = run_child([]
	{
		if (!console.SetMode(console.GetInputHandle(), ENABLE_WINDOW_INPUT | ENABLE_MOUSE_INPUT | ENABLE_EXTENDED_FLAGS))
			_exit(2);

		terminate_process(42);
	}, true);

	REQUIRE(WIFEXITED(Result.Status));
	REQUIRE(WEXITSTATUS(Result.Status) == 42);
	REQUIRE(Result.Output.contains("\x1B[?1049l"sv));
}

TEST_CASE("exception_handler.posix.console")
{
	static const struct
	{
		std::string_view Keys;
		bool Plugin;
		int ExitCode;
	}
	Tests[]
	{
		{ "t\n"sv,      true,  42 },
		{ "U\n"sv,      true,  10 },
		{ "i\n"sv,      true,  11 },
		{ "ignore\n"sv, false, 11 },
		// There is no plugin, so nothing to unload
		{ "u\n\ni\n"sv, false, 11 },
		// End of file: nobody can answer
		{ "\x04"sv,     true,  42 },
		{ "x\n\x04"sv,  true,  42 },
	};

	const auto run = [](bool const Plugin)
	{
		switch (ExcConsole(42, false, L"Some report"s, Plugin? L"Some plugin"s : L""s))
		{
		case handler_result::execute_handler:    _exit(10);
		case handler_result::continue_search:    _exit(11);
		case handler_result::continue_execution: _exit(12);
		}
	};

	for (const auto& i: Tests)
	{
		CAPTURE(i.Keys, i.Plugin);

		const auto Result = run_child([&]{ run(i.Plugin); }, true, i.Keys);
		REQUIRE(WIFEXITED(Result.Status));
		REQUIRE(WEXITSTATUS(Result.Status) == i.ExitCode);
		REQUIRE(Result.Output.contains("Some report"sv));
		REQUIRE(Result.Output.contains("Some plugin"sv) == i.Plugin);
		REQUIRE(Result.Output.contains("Choose one"sv));
	}

	// There is no terminal, so no questions
	const auto Result = run_child([&]{ run(true); });
	REQUIRE(WIFEXITED(Result.Status));
	REQUIRE(WEXITSTATUS(Result.Status) == 42);
	REQUIRE(Result.Output.contains("Some report"sv));
	REQUIRE(!Result.Output.contains("Choose one"sv));
}

TEST_CASE("exception_handler.posix.terminate")
{
	static const struct
	{
		void(*Callable)();
		std::string_view Type, Text;
	}
	Tests[]
	{
		{ []{ []() noexcept { throw_error(); }(); },  "std::runtime_error"sv, "Za\xC5\xBC"sv },
		{ []{ std::thread([]{ throw 42; }).join(); }, "(int)"sv,              "42"sv },
		{ []{ std::thread([]{ throw std::bit_cast<char const*>(uintptr_t{ 1 }); }).join(); }, "(char const*)"sv, "char const*"sv },
		{ []{ std::terminate(); },                    "std::terminate"sv,     "Abnormal termination"sv },
	};

	// The same as unhandled_exception_filter, but without the UI, which cannot be linked here
	const auto install = []
	{
		s_DefaultTerminateHandler = std::set_terminate(terminate_handler_impl);
		crash::install(HardwareSignals);
		crash::install(AbortSignals);
	};

	for (const auto& i: Tests)
	{
		CAPTURE(i.Type);

		// Without a terminal it is always termination
		{
			report_directory const Directory;

			const auto Result = run_child([&]
			{
				set_report_location(os::fs::from_native(Directory.path()));
				install();
				i.Callable();
			});

			REQUIRE(WIFEXITED(Result.Status));
			REQUIRE(WEXITSTATUS(Result.Status) == EXIT_FAILURE);
			REQUIRE(Result.Output.contains(Directory.path()));

			const auto Reports = Directory.reports("bug_report.txt"sv);
			REQUIRE(Reports.size() == 1);
			REQUIRE(Reports[0].contains(i.Type));
			REQUIRE(Reports[0].contains(i.Text));
		}

		// Ignore: as if there were no handler. The report is already there, so the signal handler must not write another one.
		{
			report_directory const Directory;

			const auto Result = run_child([&]
			{
				set_report_location(os::fs::from_native(Directory.path()));
				install();
				i.Callable();
			}, true, "i\n"sv);

			REQUIRE(WIFSIGNALED(Result.Status));
			REQUIRE(WTERMSIG(Result.Status) == SIGABRT);
			REQUIRE(Directory.reports("bug_report.txt"sv).size() == 1);
			REQUIRE(Directory.reports("crash_"sv).empty());
		}

		// The location is too long, so the whole report is in stderr
		{
			const auto Result = run_child([&]
			{
				set_report_location(string(PATH_MAX, L'/'));
				install();
				i.Callable();
			});

			REQUIRE(WIFEXITED(Result.Status));
			REQUIRE(WEXITSTATUS(Result.Status) == EXIT_FAILURE);
			REQUIRE(Result.Output.contains("System information"sv));
			REQUIRE(Result.Output.contains(i.Type));
			REQUIRE(Result.Output.contains(i.Text));
		}
	}
}

// The plugins are tested in exception_handler_test.cpp: the Plugin class needs the whole UI to link

#endif
