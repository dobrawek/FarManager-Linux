/*
execute.cpp

"Запускатель" программ.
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
#include "execute.hpp"

// Internal:
#include "keyboard.hpp"
#include "ctrlobj.hpp"
#include "cmdline.hpp"
#ifdef _WIN32
#include "elevation.hpp"
#endif
#include "encoding.hpp"
#include "interf.hpp"
#include "message.hpp"
#include "config.hpp"
#include "pathmix.hpp"
#include "strmix.hpp"
#include "console.hpp"
#include "lang.hpp"
#include "filetype.hpp"
#include "string_utils.hpp"
#include "cvtname.hpp"
#include "RegExp.hpp"
#include "scrbuf.hpp"
#include "global.hpp"
#include "keys.hpp"
#include "log.hpp"
#include "char_width.hpp"
#include "string_sort.hpp"
#include "datetime.hpp"

// Platform:
#include "platform.hpp"
#include "platform.env.hpp"
#include "platform.fs.hpp"
#ifdef _WIN32
#include "platform.process.hpp"
#endif

// Common:
#include "common.hpp"
#include "common/enum_tokens.hpp"
#include "common/scope_exit.hpp"

// External:
#include "format.hpp"
#ifndef _WIN32
#include "common/enum_substrings.hpp"
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#include <thread>
#endif

//----------------------------------------------------------------------------

#ifdef _WIN32
static bool FindObject(string_view const Command, string& strDest)
{
	const auto Module = unquote(Command);

	if (Module.empty())
		return false;

	SCOPED_ACTION(elevation::suppress);

	const auto ModuleExt = name_ext(Module).second;
	const auto PathExtList = enum_tokens(lower(os::env::get_pathext()), L";"sv);

	const auto TryWithExtOrPathExt = [&](string_view const Name, const auto& Predicate)
	{
		if (!ModuleExt.empty())
		{
			const auto Result = Predicate(Name, true);
			if (Result.first)
				return Result;
		}

		// Try all the %PATHEXT%:
		for (const auto& Ext: PathExtList)
		{
			const auto Result = Predicate(Name + Ext, !Ext.empty());
			if (Result.first)
				return Result;
		}

		// Try "as is".
		// Even though it could be the best possible match, picking a name without extension
		// is rather unexpected on the current target platform, it's better to disable it for good.
		// This comment is kept for historic purposes and to stop trying this again in the future.
		// If you really want to look for files w/o extension - add ";;" to the %PATHEXT%.
		// return Predicate(Name);

		return std::pair(false, L""s);
	};

	const auto IsWithPath = ContainsSlash(Module);

	if (IsWithPath)
	{
		// If a path has been specified it makes no sense to walk through the %PATH%.
		// Just try all the extensions and we are done here:
		const auto [Found, FoundName] = TryWithExtOrPathExt(Module, [](string_view const NameWithExt, bool)
		{
			return std::pair(os::fs::is_file(NameWithExt), string(NameWithExt));
		});

		if (Found)
		{
			strDest = FoundName;
			return true;
		}
	}

	{
		// Look in the current directory:
		const auto FullName = ConvertNameToFull(Module);
		const auto [Found, FoundName] = TryWithExtOrPathExt(FullName, [](string_view const NameWithExt, bool)
		{
			return std::pair(os::fs::is_file(NameWithExt), string(NameWithExt));
		});

		if (Found)
		{
			strDest = FoundName;
			return true;
		}
	}

	if (!IsWithPath)
	{
		// Look in the %PATH%:
		const auto PathEnv = os::env::get(L"PATH"sv);
		if (!PathEnv.empty())
		{
			for (const auto& Path: enum_tokens_with_quotes(PathEnv, L";"sv))
			{
				if (Path.empty())
					continue;

				const auto[Found, FoundName] = TryWithExtOrPathExt(path::join(Path, Module), [](string_view const NameWithExt, bool)
				{
					return std::pair(os::fs::is_file(NameWithExt), string(NameWithExt));
				});

				if (Found)
				{
					strDest = FoundName;
					return true;
				}
			}
		}

		// Use SearchPath:
		const auto [Found, FoundName] = TryWithExtOrPathExt(Module, [](string_view const NameWithExt, bool const HasExt)
		{
			string Str;
			return std::pair(os::fs::SearchPath(nullptr, NameWithExt, HasExt? nullptr : L".", Str) && os::fs::is_file(Str), Str);
		});

		if (Found)
		{
			strDest = FoundName;
			return true;
		}
	}

	return false;
}

static string get_comspec()
{
	if (auto Comspec = os::env::expand(Global->Opt->Exec.Comspec); !Comspec.empty())
		return Comspec;

	if (auto Comspec = os::env::get(L"COMSPEC"sv); !Comspec.empty())
		return Comspec;

	return {};
}

static std::span<string_view const> exclude_cmds()
{
	if (!Global->Opt->Exec.strExcludeCmds.empty())
		return Global->Opt->Exec.ExcludeCmds;

	if (equal_icase(PointToName(get_comspec()), L"cmd.exe"sv))
	{
		static constexpr std::array PredefinedCmdCommands
		{
			L"ASSOC"sv,
			L"CALL"sv,
			L"CD"sv,
			L"CHCP"sv,
			L"CHDIR"sv,
			L"CLS"sv,
			L"COLOR"sv,
			L"COPY"sv,
			L"DATE"sv,
			L"DEL"sv,
			L"DIR"sv,
			L"DPATH"sv,
			L"ECHO"sv,
			L"ERASE"sv,
			L"EXIT"sv,
			L"FOR"sv,
			L"FTYPE"sv,
			L"IF"sv,
			L"KEYS"sv,
			L"MD"sv,
			L"MKDIR"sv,
			L"MKLINK"sv,
			L"MOVE"sv,
			L"PATH"sv,
			L"PAUSE"sv,
			L"POPD"sv,
			L"PROMPT"sv,
			L"PUSHD"sv,
			L"RD"sv,
			L"REM"sv,
			L"REN"sv,
			L"RENAME"sv,
			L"RMDIR"sv,
			L"SET"sv,
			L"START"sv,
			L"TIME"sv,
			L"TITLE"sv,
			L"TYPE"sv,
			L"VER"sv,
			L"VERIFY"sv,
			L"VOL"sv,
		};

		return PredefinedCmdCommands;
	}

	return {};
}

/*
 true: ok, found command & arguments.
 false: it's too complex, let comspec deal with it.
*/
static bool PartCmdLine(string_view const FullCommand, string& Command, string& Parameters)
{
	auto UseDefaultCondition = true;

	// Custom comspec condition logic, gives the user ability to provide his own rules in form of regular expression, for example ^(?:[^"]|"[^"]*")*?[<>|&]

	// Do not use std::regex here.
	// VC implementation has limited complexity and throws regex_error on long strings.
	// gcc implementation is total rubbish - it just causes a stack overflow. Shame on them.

	// If anything goes wrong, e.g. pattern is incorrect or search failed - default condition (checking for presence of <>|& characters outside the quotes) will be used.
	const auto Condition = os::env::expand(Global->Opt->Exec.ComspecCondition);
	if (!Condition.empty())
	{
		auto& Re = Global->Opt->Exec.ComspecConditionRe;

		if (Re.Pattern != Condition)
		{
			Re.Re = std::make_unique<RegExp>();

			try
			{
				Re.Re->Compile(Condition, OP_OPTIMIZE);
			}
			catch (regex_exception const& e)
			{
				LOGERROR(L"ComspecCondition regex error: {}"sv, e.message());
				Re.Re.reset();
			}
			Re.Pattern = Condition;
		}

		if (Re.Re)
		{
			if (Re.Re->Search(FullCommand))
				return false;

			UseDefaultCondition = false;
		}
	}

	const auto Begin = std::ranges::find_if(FullCommand, [](wchar_t i){ return i != L' '; });
	const auto End = FullCommand.cend();
	auto CmdEnd = End;
	auto ParamsBegin = End;
	auto InQuotes = false;

	for (auto i = Begin; i != End; ++i)
	{
		if (*i == L'"')
		{
			InQuotes = !InQuotes;
			continue;
		}

		if (!InQuotes && UseDefaultCondition && L"<>|&"sv.contains(*i))
		{
			return false;
		}

		if (!InQuotes && *i == L' ')
		{
			// First unquoted space is definitely a command / parameter separator, iterators shall be updated now (and only once):
			if (CmdEnd == End)
			{
				CmdEnd = i;
				ParamsBegin = i + 1;
			}

			// However, if we are in 'default condition' mode, we can't exit early as there still might be unquoted special characters in the tail.
			if (!UseDefaultCondition)
			{
				break;
			}
		}
	}

	string_view const Cmd{ Begin, CmdEnd };
	if (std::ranges::binary_search(exclude_cmds(), Cmd, string_sort::ordinal::less_icase))
		return false;

	Command = Cmd;
	Parameters.assign(ParamsBegin, End);
	return true;
}

#endif
static auto full_command(string_view const Command, string_view const Parameters)
{
	return Parameters.empty()? string(Command) : concat(Command, L' ', Parameters);
}

void OpenFolderInShell(string_view const Folder)
{
	execute_info Info;
	Info.DisplayCommand = Folder;
	Info.Command = Folder;
	// To avoid collisions with bat/cmd/etc.
	AddEndSlash(Info.Command);
	Info.WaitMode = execute_info::wait_mode::no_wait;
	Info.SourceMode = execute_info::source_mode::known_external_folder;

	Execute(Info);
}

#ifdef _WIN32
[[nodiscard]]
static bool wait_for_process(os::handle const& Process, int const ConsoleDetachKey)
{
	if (!ConsoleDetachKey)
	{
		Process.wait();
		return true;
	}

	const auto ConfigVKey = TranslateKeyToVK(ConsoleDetachKey);

	enum class dual_key_t
	{
		none,
		right,
		any
	};

	const auto dual_key = [](DWORD const Mask, const DWORD Left, const DWORD Right)
	{
		return Mask & Left? dual_key_t::any : Mask & Right? dual_key_t::right : dual_key_t::none;
	};

	const auto match = [](dual_key_t Expected, dual_key_t Actual)
	{
		return Expected == dual_key_t::any? Actual != dual_key_t::none : Expected == Actual;
	};

	const auto
		ConfigCtrl  = dual_key(ConsoleDetachKey, KEY_CTRL,  KEY_RCTRL),
		ConfigAlt   = dual_key(ConsoleDetachKey, KEY_ALT,   KEY_RALT),
		ConfigShift = dual_key(ConsoleDetachKey, KEY_SHIFT, KEY_RSHIFT);

	const auto is_detach_key = [&](INPUT_RECORD const& i)
	{
		if (i.EventType != KEY_EVENT)
			return false;

		const auto ControlKeyState = i.Event.KeyEvent.dwControlKeyState;

		const auto
			Ctrl  = dual_key(ControlKeyState, LEFT_CTRL_PRESSED, RIGHT_CTRL_PRESSED),
			Alt   = dual_key(ControlKeyState, LEFT_ALT_PRESSED,  RIGHT_ALT_PRESSED),
			Shift = dual_key(ControlKeyState, SHIFT_PRESSED,     SHIFT_PRESSED); // BUGBUG

		return ConfigVKey == i.Event.KeyEvent.wVirtualKeyCode && match(ConfigCtrl, Ctrl) && match(ConfigAlt, Alt) && match(ConfigShift, Shift);
	};

	// Everywhere else we peek & read input records one by one,
	// so it does not make much sense to complicate things
	// and support multiple records everywhere because of this single case.
	::console_detail::console::input_queue_inspector QueueInspector;

	//Тут нельзя делать WaitForMultipleObjects из за бага в Win7 при работе в телнет
	while (!Process.is_signaled(100ms))
	{
		if (QueueInspector.search(is_detach_key))
			return false;
	}

	return true;
}

static void detach(point const& ConsoleSize, rectangle const& ConsoleWindowRect)
{
	auto Aliases = console.GetAllAliases();

#ifdef _WIN32
	consoleicons::instance().restore_icon();
#endif

	FlushInputBuffer();
	ClearKeyQueue();

	/*
	  Не будем вызывать CloseConsole, потому, что она поменяет
	  ConsoleMode на тот, что был до запуска Far'а,
	  чего работающее приложение могло и не ожидать.
	*/

	if (const auto Window = console.GetWindow())   // если окно имело HOTKEY, то старое должно его забыть.
		SendMessage(Window, WM_SETHOTKEY, 0, 0);

	console.Free();
	console.Allocate();

	InitConsole();
	Global->ScrBuf->FillBuf();

	console.SetSize(ConsoleSize);
	console.SetWindowRect(ConsoleWindowRect);
	console.SetSize(ConsoleSize);

	console.SetAllAliases(std::move(Aliases));
}

[[nodiscard]]
static os::handle wait_for_process_or_detach(os::handle Process, int const ConsoleDetachKey, point const& ConsoleSize, rectangle const& ConsoleWindowRect)
{
	if (wait_for_process(Process, ConsoleDetachKey))
	{
		if (point Size; !console.GetSize(Size) && GetLastError() == ERROR_PIPE_NOT_CONNECTED)
		{
			// The process has crashed the conhost. Well done. *slow clap*
			detach(ConsoleSize, ConsoleWindowRect);
		}

		return Process;
	}

	detach(ConsoleSize, ConsoleWindowRect);
	return {};
}

static void log_process_exit_code(execute_info const& Info, os::handle const& Process, bool const UsingComspec)
{
	DWORD ExitCode;
	if (!GetExitCodeProcess(Process.native_handle(), &ExitCode))
	{
		LOGWARNING(L"GetExitCodeProcess({}): {}"sv, Info.Command, os::last_error());
		return;
	}

	string ElapsedTime{ L"?s"sv };
	if (os::chrono::time_point CreationTime; os::chrono::get_process_creation_time(Process.native_handle(), CreationTime))
		ElapsedTime = duration_to_string_hr(os::chrono::nt_clock::now() - CreationTime);
	else
		LOGWARNING(L"get_process_creation_time(): {}"sv, os::last_error());

	if (ExitCode == EXIT_SUCCESS)
		LOGINFO(L"Command [{}] took {}"sv, Info.Command, ElapsedTime);
	else
		LOGWARNING(
			L"Command [{}] took {} and failed (exit code {}{})"sv,
			Info.Command,
			ElapsedTime,
			ExitCode,
			ExitCode == EXIT_FAILURE?
				L""sv :
				far::format(L", {}"sv, os::error_state{ExitCode, static_cast<NTSTATUS>(ExitCode)})
		);

	console.command_finished(ExitCode);

	if (UsingComspec && ExitCode == EXIT_FAILURE)
		console.command_not_found(Info.Command);
}

static void after_process_creation(
	execute_info const& Info,
	os::handle Process,
	execute_info::wait_mode const WaitMode,
	point const& ConsoleSize,
	rectangle const& ConsoleWindowRect,
	bool const UsingComspec
)
{
	switch (WaitMode)
	{
	case execute_info::wait_mode::no_wait:
		console.command_finished();
		return;

	case execute_info::wait_mode::if_needed:
		{
			if (os::process::get_process_subsystem(Process.get()) == os::process::image_type::graphical)
			{
				console.command_finished();
				return;
			}

			Process = wait_for_process_or_detach(std::move(Process), KeyNameToKey(Global->Opt->ConsoleDetachKey), ConsoleSize, ConsoleWindowRect);
			if (Process)
				log_process_exit_code(Info, Process, UsingComspec);
			else
				console.command_finished();
		}
		return;

	case execute_info::wait_mode::wait_finish:
		Process.wait();
		log_process_exit_code(Info, Process, UsingComspec);
		return;
	}
}

static bool UseComspec(string& FullCommand, string& Command, string& Parameters)
{
	Command = get_comspec();

	if (Command.empty())
	{
		Message(MSG_WARNING,
			msg(lng::MError),
			{
				msg(lng::MComspecNotFound)
			},
			{ lng::MOk });
		return false;
	}

	try
	{
		Parameters = far::vformat(os::env::expand(Global->Opt->Exec.ComspecArguments), FullCommand);
	}
	catch (fmt::format_error const& e)
	{
		// The user entered something weird
		// TODO: use the default?
		Message(MSG_WARNING,
			msg(lng::MError),
			{
				concat(L"System.Executor.ComspecArguments: \""sv, Global->Opt->Exec.ComspecArguments, L'"'),
				encoding::utf8::get_chars(e.what())
			},
			{ lng::MOk });
		return false;
	}

	FullCommand = full_command(Command, Parameters);
	return true;
}

static bool execute_createprocess(string const& Command, string const& Parameters, string const& Directory, bool const RunAs, bool const Wait, PROCESS_INFORMATION& pi)
{
	if (RunAs)
		return false;

	auto FullCommand = full_command(quote(Command), Parameters);
	STARTUPINFO si{ sizeof(si) };

	LOGDEBUG(L"CreateProcess({})"sv, FullCommand);

	if (!CreateProcess(
		// We can't pass ApplicationName - if it's a bat file with a funny name (e.g. containing '&')
		// it will fail because CreateProcess doesn't quote it properly when spawning comspec,
		// and we can't quote it ourselves because it's not supported.
		{},
		FullCommand.data(),
		{},
		{},
		false,
		CREATE_DEFAULT_ERROR_MODE | (Wait? 0 : CREATE_NEW_CONSOLE),
		{},
		Directory.c_str(),
		&si,
		&pi
	))
	{
		LOGDEBUG(L"CreateProcess({}): {}"sv, FullCommand, os::last_error());
		return false;
	}

	return true;
}

static bool execute_shell(string const& Command, string const& Parameters, string const& Directory, execute_info::source_mode const SourceMode, bool const RunAs, bool const Wait, HANDLE& Process)
{
	SHELLEXECUTEINFO Info
	{
		.cbSize = sizeof(Info),
		.fMask = SEE_MASK_FLAG_NO_UI | SEE_MASK_NOASYNC | SEE_MASK_NOCLOSEPROCESS | (Wait? SEE_MASK_NO_CONSOLE : 0ul),
		.hwnd = console.GetWindow(),
		.lpVerb = RunAs? L"runas" : nullptr,
		.lpFile = Command.c_str(),
		.lpParameters = EmptyToNull(Parameters),
		.lpDirectory = Directory.c_str(),
		.nShow = SW_SHOWNORMAL,
	};

	if (any_of(SourceMode, execute_info::source_mode::known, execute_info::source_mode::known_executable))
	{
		assert(Parameters.empty());

		// In this mode we know exactly what we're launching,
		// but ShellExecuteEx might still resort to some AI
		// and turn path\file_without_ext into path\file_without_ext.exe.
		// To prevent that, we specify the extension explicitly.
		if (auto Extension = name_ext(Command).second; !equal_icase(Extension, L".lnk"sv))
		{
			if (Extension.empty())
				Extension = L"."sv;
			// .data() is fine, the underlying string is in the outer scope and null-terminated.
			Info.lpClass = Extension.data();
			Info.fMask |= SEE_MASK_CLASSNAME;
		}
	}

	LOGDEBUG(L"ShellExecuteEx({})"sv, Command);

	if (!ShellExecuteEx(&Info))
	{
		LOGDEBUG(L"ShellExecuteEx({}): {}"sv, Command, os::last_error());
		return false;
	}

	Process = Info.hProcess;

	return true;
}

#endif
class external_execution_context
{
public:
	NONCOPYABLE(external_execution_context);

	external_execution_context()
	{
		FlushInputBuffer();

		ChangeConsoleMode(console.GetInputHandle(), InitialConsoleMode->Input);
		ChangeConsoleMode(console.GetOutputHandle(), InitialConsoleMode->Output);
		ChangeConsoleMode(console.GetErrorHandle(), InitialConsoleMode->Error);
	}

	~external_execution_context()
	{
		SCOPED_ACTION(os::last_error_guard);

		SetFarConsoleMode(true);
		SetPalette();

		point ConSize;
		if (console.GetSize(ConSize) && (ConSize.x != ScrX + 1 || ConSize.y != ScrY + 1))
		{
			ChangeVideoMode(ConSize.y, ConSize.x);
		}

		if (Global->Opt->Exec.RestoreCPAfterExecute)
		{
			console.SetInputCodepage(ConsoleCP);
			console.SetOutputCodepage(ConsoleOutputCP);
		}
		else
		{
			if (console.GetOutputCodepage() != ConsoleOutputCP)
			{
				char_width::invalidate();
			}
		}

		// Could be changed by the external program
		Global->ScrBuf->Invalidate();
	}

private:
	uintptr_t ConsoleCP = console.GetInputCodepage();
	uintptr_t ConsoleOutputCP = console.GetOutputCodepage();
};

#ifdef _WIN32
static bool execute_impl(
	const execute_info& Info,
	function_ref<void(bool NoWait)> const ConsoleActivator,
	string& FullCommand,
	string& Command,
	string& Parameters,
	string const& CurrentDirectory,
	bool& UsingComspec
)
{
	rectangle ConsoleWindowRect;
	point ConsoleSize;
	std::optional<external_execution_context> Context;

	const auto ExtendedActivator = [&](bool NoWait)
	{
		assert(!Context);
		ConsoleActivator(NoWait);
		console.GetWindowRect(ConsoleWindowRect);
		console.GetSize(ConsoleSize);
		Context.emplace();
	};

	const auto exec_with_short_names_fallback = [&](auto Invocable, string const& ExecCommand, string const& ExecDirectory)
	{
		if (Invocable(ExecCommand, ExecDirectory))
			return true;

		string ShortCommand, ShortDirectory;

		for ([[maybe_unused]] const auto i: std::views::iota(0uz, 2uz))
		{
			switch (os::last_error().Win32Error)
			{
			case ERROR_FILENAME_EXCED_RANGE:
				if (!os::fs::shorten(ExecCommand, ShortCommand, os::fs::is_file_name_too_long))
					continue;
				break;

			case ERROR_DIRECTORY:
				if (!os::fs::shorten(ExecDirectory, ShortDirectory, os::fs::is_directory_name_too_long))
					continue;
				break;

			default:
				return false;
			}

			if (Invocable(ShortCommand.empty()? ExecCommand : ShortCommand, ShortDirectory.empty()? ExecDirectory : ShortDirectory))
				return true;
		}

		return false;
	};

	const auto execute_process = [&]
	{
		PROCESS_INFORMATION pi{};
		const auto exec = [&](string const& ExecCommand, string const& ExecDirectory)
		{
			return execute_createprocess(ExecCommand, Parameters, ExecDirectory, Info.RunAs, Info.WaitMode != execute_info::wait_mode::no_wait, pi);
		};

		if (!exec_with_short_names_fallback(exec, Command, CurrentDirectory))
			return false;

		os::handle{ pi.hThread };

		if (pi.hProcess)
			after_process_creation(Info, os::handle(pi.hProcess), Info.WaitMode, ConsoleSize, ConsoleWindowRect, UsingComspec);

		return true;
	};

	if (Info.SourceMode != execute_info::source_mode::known_external_folder)
		ExtendedActivator(Info.WaitMode == execute_info::wait_mode::no_wait);

	// Filter out the cases where the source is known, but is not a known executable (exe, com, bat, cmd, see IsExecutable in filelist.cpp)
	// This should cover gh-449 and is usually pointless anyway.
	if (
		Info.SourceMode == execute_info::source_mode::known_executable ||
		Info.SourceMode == execute_info::source_mode::unknown)
	{
		if (execute_process())
			return true;

		if (os::last_error().Win32Error == ERROR_EXE_MACHINE_TYPE_MISMATCH)
			return false;
	}

	const auto execute_shell = [&]
	{
		HANDLE Process;

		const auto exec = [&](string const& ExecCommand, string const& ExecDirectory)
		{
			return ::execute_shell(ExecCommand, Parameters, ExecDirectory, Info.SourceMode, Info.RunAs, Info.WaitMode != execute_info::wait_mode::no_wait, Process);
		};

		if (!exec_with_short_names_fallback(exec, Command, CurrentDirectory))
			return false;

		if (Process)
			after_process_creation(Info, os::handle(Process), Info.WaitMode, ConsoleSize, ConsoleWindowRect, UsingComspec);

		return true;
	};

	if (execute_shell())
		return true;

	if (os::last_error().Win32Error != ERROR_FILE_NOT_FOUND || UsingComspec || !UseComspec(FullCommand, Command, Parameters))
		return false;

	UsingComspec = true;
	return execute_process() || execute_shell();
}

#else
string quote_for_shell(string_view const Name)
{
	string Result{ L"'" };
	for (const auto i: Name)
	{
		if (i == L'\'')
			Result += L"'\\''"sv;
		else
			Result += i;
	}
	Result += L'\'';
	return Result;
}

static int wait_for_child(pid_t const Pid, bool const Foreground)
{
	for (;;)
	{
		int Status;
		if (waitpid(Pid, &Status, Foreground? WUNTRACED : 0) < 0)
		{
			if (errno == EINTR)
				continue;
			return -1;
		}

		// Far has no job table. Do not leave a stopped foreground job
		// holding the terminal with Far waiting for it forever.
		if (WIFSTOPPED(Status))
		{
			kill(-Pid, SIGCONT);
			continue;
		}
		return WIFSIGNALED(Status)? 128 + WTERMSIG(Status) : WEXITSTATUS(Status);
	}
}

int execute_posix(execute_info const& Info, string_view const Shell, string_view const ShellArguments)
{
	const auto fail = [](int const Error)
	{
		errno = Error;
		return -1;
	};

	if (Info.RunAs)
		return fail(ENOTSUP);

	const auto Directory = os::fs::to_native(Info.Directory.empty()? os::fs::get_current_directory() : Info.Directory);
	auto Command = os::fs::to_native(Info.Command);
	if (Directory.empty() || Command.empty())
		return fail(EINVAL);

	// Only command lines go through the shell. Panel names and URLs must
	// remain one literal argument even if they contain shell syntax.
	std::vector<std::string> Args;
	switch (Info.SourceMode)
	{
	case execute_info::source_mode::unknown:
	{
		Args.emplace_back(os::fs::to_native(Shell));
		if (Args.front().empty())
			return fail(EINVAL);

		bool Inserted = false;
		for (const auto Arg: enum_tokens_with_quotes(ShellArguments, L" \t"sv))
		{
			if (Arg.empty())
				continue;
			if (Arg == L"{0}"sv)
			{
				if (Inserted)
					return fail(EINVAL);
				// A leading '-' must not become a shell option.
				if (Command.starts_with('-'))
					Command.insert(0, " ");
				Args.emplace_back(std::move(Command));
				Inserted = true;
			}
			else
			{
				if (auto Value = os::fs::to_native(Arg); !Value.empty())
					Args.emplace_back(std::move(Value));
				else
					return fail(EINVAL);
			}
		}
		if (!Inserted)
			return fail(EINVAL);
		break;
	}

	case execute_info::source_mode::known_executable:
		if (!Command.contains('/'))
			Command.insert(0, "./");
		Args.emplace_back(std::move(Command));
		break;

	default:
		if (Command.starts_with('-'))
			Command.insert(0, "./");
#ifdef __APPLE__
		Args = { "/usr/bin/open", std::move(Command) };
#else
		Args = { "xdg-open", std::move(Command) };
#endif
		break;
	}

	const auto pointers = [](std::vector<std::string>& Strings)
	{
		std::vector<char*> Result;
		for (auto& i: Strings)
			Result.emplace_back(i.data());
		Result.emplace_back(nullptr);
		return Result;
	};

	os::env::provider::strings const Environment;
	std::vector<std::string> Variables;
	for (const auto i: enum_substrings(Environment.data()))
		if (!i.starts_with(L"PWD="sv))
			Variables.emplace_back(os::fs::to_native(i));
	if (Directory.starts_with('/'))
		Variables.emplace_back("PWD=" + Directory);

	auto const Argv = pointers(Args);
	auto const Envp = pointers(Variables);

	posix_spawn_file_actions_t Actions;
	if (const auto Error = posix_spawn_file_actions_init(&Actions))
		return fail(Error);
	SCOPE_EXIT{ posix_spawn_file_actions_destroy(&Actions); };

	posix_spawnattr_t Attributes;
	if (const auto Error = posix_spawnattr_init(&Attributes))
		return fail(Error);
	SCOPE_EXIT{ posix_spawnattr_destroy(&Attributes); };

	if (const auto Error = posix_spawn_file_actions_addchdir_np(&Actions, Directory.c_str()))
		return fail(Error);
#ifndef __APPLE__
	if (const auto Error = posix_spawn_file_actions_addclosefrom_np(&Actions, 3))
		return fail(Error);
#else
	for (int Fd = 0; Fd != 3; ++Fd)
		if (const auto Error = posix_spawn_file_actions_addinherit_np(&Actions, Fd))
			return fail(Error);
#endif

	sigset_t Empty, Defaults;
	sigemptyset(&Empty);
	sigfillset(&Defaults);
	if (const auto Error = posix_spawnattr_setsigmask(&Attributes, &Empty))
		return fail(Error);
	if (const auto Error = posix_spawnattr_setsigdefault(&Attributes, &Defaults))
		return fail(Error);

	const auto Background = Info.WaitMode == execute_info::wait_mode::no_wait;
	const auto Foreground = !Background && tcgetpgrp(STDIN_FILENO) == getpgrp();
	short Flags = POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF;
#ifdef __APPLE__
	Flags |= POSIX_SPAWN_CLOEXEC_DEFAULT;
#endif
	termios Saved{};
	std::array<int, 3> FileFlags{};
	if (Background)
	{
		Flags |= POSIX_SPAWN_SETSID;
		for (int Fd = 0; Fd != 3; ++Fd)
			if (const auto Error = posix_spawn_file_actions_addopen(&Actions, Fd, "/dev/null", Fd? O_WRONLY : O_RDONLY, 0))
				return fail(Error);
	}
	else if (Foreground)
	{
		if (tcgetattr(STDIN_FILENO, &Saved))
			return -1;

		// Status flags (e.g. O_NONBLOCK) are shared with the child.
		for (int Fd = 0; Fd != 3; ++Fd)
			FileFlags[Fd] = isatty(Fd)? fcntl(Fd, F_GETFL) : -1;

		// Transfer the terminal before exec, so even the first read is safe.
		Flags |= POSIX_SPAWN_SETPGROUP;
		if (const auto Error = posix_spawnattr_setpgroup(&Attributes, 0))
			return fail(Error);
#ifdef __APPLE__
		// Darwin can suspend before the first instruction, allowing a safe terminal handoff.
		Flags |= POSIX_SPAWN_START_SUSPENDED;
#else
		if (const auto Error = posix_spawn_file_actions_addtcsetpgrp_np(&Actions, STDIN_FILENO))
			return fail(Error);
#endif
	}
	if (const auto Error = posix_spawnattr_setflags(&Attributes, Flags))
		return fail(Error);

	// The child may already have acquired the terminal when exec fails.
	SCOPE_EXIT
	{
		if (!Foreground)
			return;

		const auto Error = errno;
		sigset_t Block, Previous;
		sigemptyset(&Block);
		sigaddset(&Block, SIGTTOU);
		pthread_sigmask(SIG_BLOCK, &Block, &Previous);
		while (tcsetpgrp(STDIN_FILENO, getpgrp()) == -1 && errno == EINTR) {}
		while (tcsetattr(STDIN_FILENO, TCSANOW, &Saved) == -1 && errno == EINTR) {}
		for (int Fd = 0; Fd != 3; ++Fd)
			if (FileFlags[Fd] >= 0)
				fcntl(Fd, F_SETFL, FileFlags[Fd]);
		pthread_sigmask(SIG_SETMASK, &Previous, nullptr);
		errno = Error;
	};

	pid_t Pid;
	if (const auto Error = posix_spawnp(&Pid, Argv.front(), &Actions, &Attributes, Argv.data(), Envp.data()))
		return fail(Error);

#ifdef __APPLE__
	if (Foreground)
	{
		sigset_t Block, Previous;
		sigemptyset(&Block);
		sigaddset(&Block, SIGTTOU);
		pthread_sigmask(SIG_BLOCK, &Block, &Previous);
		int Result;
		do { Result = tcsetpgrp(STDIN_FILENO, Pid); } while (Result == -1 && errno == EINTR);
		const auto Error = errno;
		pthread_sigmask(SIG_SETMASK, &Previous, nullptr);
		if (Result == -1)
		{
			kill(Pid, SIGKILL);
			wait_for_child(Pid, false);
			return fail(Error);
		}
		kill(Pid, SIGCONT);
	}
#endif
	if (!Background)
		return wait_for_child(Pid, Foreground);

	try
	{
		std::thread(wait_for_child, Pid, false).detach();
	}
	catch (std::system_error const&)
	{
		// The child is running already. Do not lose its exit status.
		return wait_for_child(Pid, Foreground);
	}
	return 0;
}
#endif

void Execute(execute_info& Info, function_ref<void(bool NoWait)> const ConsoleActivator)
{
#ifdef _WIN32
	auto CurrentDirectory = Info.Directory.empty()? os::fs::get_current_directory() : Info.Directory;
	// For funny names that end with spaces
	// We do this for SetCurrentDirectory already
	// Here it is for paths that go into CreateProcess & ShellExecuteEx
	AddEndSlash(CurrentDirectory);

	// CreateProcess retardedly doesn't take into account CurrentDirectory when searching for the executable.
	// SearchPath looks there as well and if it's set to something else we could get unexpected results.
	os::fs::process_current_directory_guard const Guard(CurrentDirectory);

	string FullCommand, Command, Parameters;

	bool UsingComspec = false;

	if (Info.RunAs)
	{
		Info.WaitMode = execute_info::wait_mode::no_wait;
	}

	if (Info.SourceMode != execute_info::source_mode::unknown)
	{
		FullCommand = Info.Command;
		Command = Info.Command;
	}
	else
	{
		FullCommand = os::env::expand(Info.Command);

		if (PartCmdLine(FullCommand, Command, Parameters))
		{
			// Can happen if the user entered only spaces.
			// No point in going further.
			if (Command.empty())
				return;

			// Unfortunately it's not possible to avoid the manual search, see gh-290.
			if (string FullName; FindObject(Command, FullName))
			{
				Command = std::move(FullName);
			}
		}
		else
		{
			// Complex expression (pipe or redirection): fallback to comspec as is
			if (!UseComspec(FullCommand, Command, Parameters))
				return;
			UsingComspec = true;
		}
	}

#else
	// Only plain file names can go through Far associations. Leave shell
	// quoting, redirections and compound commands to the shell.
	string Command, Parameters;
	const auto UsingComspec = Info.Command.starts_with(L' ') || Info.Command.starts_with(L'\t') || Info.Command.find_first_of(L"\\\"'&|;()<>$*?[]{}~#`\n\r"sv) != string::npos;
	if (!UsingComspec)
	{
		const auto Separator = Info.Command.find_first_of(L" \t"sv);
		Command = Info.Command.substr(0, Separator);
		if (Separator != string::npos)
			Parameters = Info.Command.substr(Separator + 1);
	}
#endif

	const auto IgnoreInternalAssociations =
		!Info.UseAssociations ||
		Info.SourceMode != execute_info::source_mode::unknown ||
		Info.WaitMode == execute_info::wait_mode::no_wait ||
		UsingComspec ||
		!Global->Opt->Exec.UseAssociations;

	static unsigned ProcessingAsssociation = 0;

	if (!IgnoreInternalAssociations && !ProcessingAsssociation)
	{
		++ProcessingAsssociation;
		SCOPE_EXIT{ --ProcessingAsssociation; };

		const auto ObjectNameShort = ConvertNameToShort(Command);
		const auto LastX = WhereX(), LastY = WhereY();
		if (ProcessLocalFileTypes(Command, ObjectNameShort, FILETYPE_EXEC, Info.WaitMode == execute_info::wait_mode::wait_finish, Info.Directory, false, Info.RunAs, [&](execute_info& AssocInfo)
		{
			GotoXY(LastX, LastY);

			if (!Parameters.empty())
			{
				AssocInfo.Command = full_command(AssocInfo.Command, Parameters);
				AssocInfo.DisplayCommand = Info.DisplayCommand;
			}

			Global->CtrlObject->CmdLine()->ExecString(AssocInfo);
		}))
		{
			return;
		}
		GotoXY(LastX, LastY);
	}

#ifdef _WIN32
	if (execute_impl(Info, ConsoleActivator, FullCommand, Command, Parameters, CurrentDirectory, UsingComspec))
		return;

	const auto ErrorState = os::last_error();

	if (ErrorState.Win32Error == ERROR_CANCELLED)
	{
		console.command_finished();
		return;
	}

	console.command_finished(ErrorState.Win32Error);

	std::vector<string> Strings;
	if (UsingComspec)
		Strings = { msg(lng::MCannotInvokeComspec), Command, msg(lng::MCheckComspecVar) };
	else
		Strings = { msg(lng::MCannotExecute), Command };

#else
	auto Shell = os::env::expand(Global->Opt->Exec.Comspec);
	if (Shell.empty() || Shell == L"%SHELL%"sv)
		Shell = L"/bin/sh"sv;

	const auto NoWait = Info.WaitMode == execute_info::wait_mode::no_wait;
	if (Info.SourceMode != execute_info::source_mode::known_external_folder)
		ConsoleActivator(NoWait);

	std::optional<external_execution_context> Context;
	if (!NoWait && InitialConsoleMode)
		Context.emplace();

	const auto Status = execute_posix(Info, Shell, os::env::expand(Global->Opt->Exec.ComspecArguments));
	const auto ErrorState = os::last_error();
	Context.reset();
	if (Status >= 0)
	{
		if (NoWait)
			console.command_finished();
		else
			console.command_finished(Status);
		return;
	}

	console.command_finished(ErrorState.Win32Error);
	Command = Info.Command;
	std::vector<string> Strings{ msg(lng::MCannotExecute), Command };
#endif
	Message(MSG_WARNING, ErrorState,
		msg(lng::MError),
		std::move(Strings),
		{ lng::MOk },
		L"ErrCannotExecute"sv,
		nullptr,
		{ Command });
}

static bool exist_predicate(string_view const Str)
{
	auto ExpandedStr = os::env::expand(Str);

	if (!IsAbsolutePath(ExpandedStr))
		ExpandedStr = ConvertNameToFull(ExpandedStr);

	os::fs::find_data Data;
	return os::fs::exists(ExpandedStr) || os::fs::get_find_data(ExpandedStr, Data);
}

static bool defined_predicate(string_view const Str)
{
	string Value;
	return os::env::get(Str, Value);
}

/*
CmdLine:
- "IF [NOT] EXIST filename command"
- "IF [NOT] DEFINED variable command"

Returns:
- a view to the "command" part if the condition is met
- an empty view if the condition is not met
- a view to the whole string in case of any errors
 */
using predicate = bool(string_view);
static string_view PrepareOSIfExist(string_view const CmdLine, predicate IsExists, predicate IsDefined)
{
	if (CmdLine.empty())
		return CmdLine;

	auto Command = CmdLine;

	while (Command.starts_with(L'@'))
		Command.remove_prefix(1);

	const auto skip_spaces = [](string_view& Str)
	{
		while (!Str.empty() && std::iswblank(Str.front()))
			Str.remove_prefix(1);

		return !Str.empty();
	};

	const auto get_token = [](string_view & Str, string_view const Token)
	{
		if (!starts_with_icase(Str, Token))
			return false;

		Str.remove_prefix(Token.size());
		return true;
	};

	bool SkippedSomethingValid = false;

	for (;;)
	{
		if (!skip_spaces(Command))
			break;

		if (!get_token(Command, L"if "sv))
			break;

		if (!skip_spaces(Command))
			break;

		const auto IsNot = get_token(Command, L"not "sv);

		if (!skip_spaces(Command))
			break;

		const auto IsExistToken = get_token(Command, L"exist "sv);

		if (!IsExistToken && !get_token(Command, L"defined "sv))
			break;

		if (!skip_spaces(Command))
			break;

		const auto ExpressionStart = Command;

		auto InQuotes = false;
		while (!Command.empty())
		{
			if (Command.front() == L'"')
				InQuotes = !InQuotes;
			else if (Command.front() == L' ' && !InQuotes)
				break;

			Command.remove_prefix(1);
		}

		if (Command.empty())
			break;

		if ((IsExistToken? IsExists : IsDefined)(unquote(ExpressionStart.substr(0, ExpressionStart.size() - Command.size()))) == IsNot)
			return {};

		SkippedSomethingValid = true;
	}

	return SkippedSomethingValid? CmdLine.substr(CmdLine.size() - Command.size()) : CmdLine;
}

/* $ 25.04.2001 DJ
обработка @ в IF EXIST: функция, которая извлекает команду из строки
с IF EXIST с учетом @ и возвращает TRUE, если условие IF EXIST
выполено, и FALSE в противном случае/
*/

bool ExtractIfExistCommand(string& strCommandText)
{
	const auto Cmd = PrepareOSIfExist(strCommandText, exist_predicate, defined_predicate);

	if (Cmd.empty())
		return false; // Do not execute

	if (Cmd.size() == strCommandText.size())
		return true; // Something went wrong, continue as is

	const auto Pos = strCommandText.find_first_not_of(L'@');
	strCommandText.erase(Pos, strCommandText.size() - Cmd.size() - Pos);

	return true;
}

#ifdef _WIN32
bool ExpandOSAliases(string& FullCommand)
{
	string Command, Parameters;

	if (!PartCmdLine(FullCommand, Command, Parameters))
		return false;

	if (!console.GetAlias(Command, Command, PointToName(Global->g_strFarModuleName)))
	{
		const auto Comspec = os::env::get(L"COMSPEC"sv);
		if (Comspec.empty() || !console.GetAlias(Command, Command, PointToName(Comspec)))
			return false;
	}

	FullCommand = ReplaceStrings(Command, L"$*"sv, Parameters)?
		Command :
		full_command(Command, Parameters);

	return true;
}

#endif
#ifdef ENABLE_TESTS

#include "testing.hpp"

#ifndef _WIN32
#include <pty.h>

TEST_CASE("execute.posix.conditions")
{
	string Command = L"@if exist /bin/sh if not exist /dev/null/missing echo ok";
	REQUIRE(ExtractIfExistCommand(Command));
	REQUIRE(Command == L"@echo ok"sv);
	Command = L"if not exist /bin/sh false";
	REQUIRE_FALSE(ExtractIfExistCommand(Command));

	REQUIRE(quote_for_shell(L""sv) == L"''"sv);
	REQUIRE(quote_for_shell(L"a'b $x"sv) == L"'a'\\''b $x'"sv);
}

TEST_CASE("execute.posix.terminal")
{
	// Never change the foreground group or the attributes of the user's tty.
	int Master;
	const auto Child = forkpty(&Master, nullptr, nullptr, nullptr);
	if (!Child)
	{
		alarm(10);
		execute_info Info;
		Info.Directory = L"/";
		termios Initial{};
		if (tcgetattr(STDIN_FILENO, &Initial))
			_exit(1);

		const auto check = [&](string const& Command, int const Expected)
		{
			Info.Command = Command;
			if (execute_posix(Info, L"/bin/sh"sv) != Expected)
				return false;
			termios Current{};
			return tcgetpgrp(STDIN_FILENO) == getpgrp() &&
				!tcgetattr(STDIN_FILENO, &Current) &&
				Current.c_lflag == Initial.c_lflag && Current.c_iflag == Initial.c_iflag;
		};

		if (!check(L"test -t 0 && test \"$PWD\" = / && stty -echo", 0))
			_exit(2);
		if (!check(L"stty -icanon; exit 23", 23))
			_exit(3);
		if (!check(L"stty -echo; kill -TERM $$", 128 + SIGTERM))
			_exit(4);
		if (!check(L"kill -STOP $$; exit 17", 17))
			_exit(5);
		if (!check(concat(L"test "sv, quote_for_shell(L"ą'$(exit 1) \xDCFF"sv), L" = \"ą'\\$(exit 1) \xDCFF\""sv), 0))
			_exit(6);

		Info.SourceMode = execute_info::source_mode::known_executable;
		if (!check(L"/bin/true", 0) || !check(L"/dev/null/missing", -1))
			_exit(7);

		Info.SourceMode = execute_info::source_mode::unknown;
		Info.Directory = L"/dev/null/missing";
		if (!check(L"exit 0", -1))
			_exit(8);

		Info.Directory = L"/";
		Info.Command = L"exit 31";
		if (execute_posix(Info, L"/bin/sh"sv, L"-c"sv) != -1 || errno != EINVAL)
			_exit(9);
		Info.RunAs = true;
		if (execute_posix(Info, L"/bin/sh"sv) != -1 || errno != ENOTSUP)
			_exit(10);

		Info.RunAs = false;
		Info.WaitMode = execute_info::wait_mode::no_wait;
		if (!check(L"exit 31", 0))
			_exit(11);
		_exit(0);
	}

	REQUIRE(Child > 0);
	SCOPE_EXIT{ close(Master); };
	int Status{};
	pid_t Result;
	do
	{
		Result = waitpid(Child, &Status, 0);
	}
	while (Result < 0 && errno == EINTR);
	REQUIRE(Result == Child);
	REQUIRE(WIFEXITED(Status));
	REQUIRE(WEXITSTATUS(Status) == 0);
}
#endif

TEST_CASE("execute.exist.defined")
{
	static const struct
	{
		string_view From;
		string_view To_ed, To_eD, To_Ed, To_ED;
	}
	Tests[]
	{
		{
			{},

			{}, // ed
			{}, // eD
			{}, // Ed
			{}, // ED
		},
		{
			L" "sv,

			L" "sv, // ed
			L" "sv, // eD
			L" "sv, // Ed
			L" "sv, // ED
		},
		{
			L"foo"sv,

			L"foo"sv, // ed
			L"foo"sv, // eD
			L"foo"sv, // Ed
			L"foo"sv, // ED
		},
		{
			L"  if  exist  bar  foo"sv,

			{},       // ed
			{},       // eD
			L"foo"sv, // Ed
			L"foo"sv  // ED
		},
		{
			L"  if  exist  bar  if  defined  ham  foo"sv,

			{},       // ed
			{},       // eD
			{},       // Ed
			L"foo"sv, // ED
		},
		{
			L"  if  exist  bar  if  not  defined  ham  foo"sv,

			{},       // ed
			{},       // eD
			L"foo"sv, // Ed
			{},       // ED
		},
		{
			L"  if  not  exist  bar  foo"sv,

			L"foo"sv, // ed
			L"foo"sv, // eD
			{},       // Ed
			{},       // ED
		},
		{
			L"  if  not  exist  bar  if  defined  ham  foo"sv,

			{},       // ed
			L"foo"sv, // eD
			{},       // Ed
			{},       // ED
		},
		{
			L"  if  not  exist  bar  if  not  defined  ham  foo"sv,

			L"foo"sv, // ed
			{},       // eD
			{},       // Ed
			{},       // ED
		},
	};

	const auto Exist      = [](string_view const Str) { REQUIRE(Str == L"bar"sv); return true; };
	const auto NotExist   = [](string_view const Str) { REQUIRE(Str == L"bar"sv); return false; };
	const auto Defined    = [](string_view const Str) { REQUIRE(Str == L"ham"sv); return true; };
	const auto NotDefined = [](string_view const Str) { REQUIRE(Str == L"ham"sv); return false; };

	for (const auto& i: Tests)
	{
		REQUIRE(i.To_ed == PrepareOSIfExist(i.From, NotExist, NotDefined));
		REQUIRE(i.To_eD == PrepareOSIfExist(i.From, NotExist, Defined));
		REQUIRE(i.To_Ed == PrepareOSIfExist(i.From, Exist, NotDefined));
		REQUIRE(i.To_ED == PrepareOSIfExist(i.From, Exist, Defined));
	}
}
#endif
