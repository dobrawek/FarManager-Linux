/*
taskbar.cpp

Taskbar progress and notifications (Windows 7 and VT terminals)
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
#include "taskbar.hpp"

// Internal:
#include "console.hpp"
#include "mix.hpp"
#ifdef _WIN32
#include "log.hpp"
#endif

// Platform:
#ifdef _WIN32
#include "platform.hpp"
#include "platform.com.hpp"
#include "platform.concurrency.hpp"
#include "platform.debug.hpp"
#else
#include "platform.terminal.hpp"
#endif

// Common:
#include "common/algorithm.hpp"
#include "common/singleton.hpp"

// External:

//----------------------------------------------------------------------------

class taskbar_impl : public singleton<taskbar_impl>
{
	IMPLEMENTS_SINGLETON;

public:
#ifdef _WIN32
	void set_state(TBPFLAG const State)
	{
		if (!m_ComThread)
			return;

		if (m_State == State)
			return;

		m_State = State;

		console.set_progress_state(m_State);

		m_StateEvent.set();
	}

	void set_value(unsigned long long const Completed, unsigned long long const Total)
	{
		if (!m_ComThread)
			return;

		const auto NewState = any_of(m_State, TBPF_NOPROGRESS, TBPF_INDETERMINATE)? TBPF_NORMAL : m_State.load();

		if (m_State == NewState && m_Completed == Completed && m_Total == Total)
			return;

		m_State = NewState;
		m_Completed = Completed;
		m_Total = Total;

		console.set_progress_value(m_State, ToPercent(m_Completed, m_Total));

		m_ValueEvent.set();
	}

#else
	void set_state(TBPFLAG const State)
	{
		// The value can come directly from a plugin via ACTL_SETPROGRESSSTATE.
		if (!any_of(State, TBPF_NOPROGRESS, TBPF_INDETERMINATE, TBPF_NORMAL, TBPF_ERROR, TBPF_PAUSED))
			return;

		SCOPED_ACTION(std::scoped_lock)(m_Lock);
		if (m_State == State)
			return;

		m_State = State;
		if (any_of(State, TBPF_NOPROGRESS, TBPF_INDETERMINATE))
			m_Percent.reset();

		update();
	}

	void set_value(unsigned long long const Completed, unsigned long long const Total)
	{
		const auto Percent = ToPercent(std::min(Completed, Total), Total);

		SCOPED_ACTION(std::scoped_lock)(m_Lock);
		if (m_Percent == Percent)
			return;

		if (any_of(m_State, TBPF_NOPROGRESS, TBPF_INDETERMINATE))
			m_State = TBPF_NORMAL;

		m_Percent = Percent;
		update();
	}
#endif

	[[nodiscard]]
	TBPFLAG last_state() const
	{
		return m_State;
	}

private:
	taskbar_impl() = default;

	std::atomic<TBPFLAG> m_State{ TBPF_NOPROGRESS };

#ifdef _WIN32
	~taskbar_impl()
	{
		m_ExitEvent.set();
	}

	void handler() const
	{
		os::debug::set_thread_name(L"Taskbar processor");

		SCOPED_ACTION(os::com::initialize)(os::com::mode::sta);

		os::com::ptr<ITaskbarList3> TaskbarList;
		if (const auto Result = CoCreateInstance(CLSID_TaskbarList, nullptr, CLSCTX_INPROC_SERVER, IID_ITaskbarList3, IID_PPV_ARGS_Helper(&std::out_ptr(TaskbarList))); FAILED(Result))
		{
			LOGWARNING(L"CoCreateInstance(CLSID_TaskbarList): {}"sv, os::format_error(Result));
			return;
		}

		for (;;)
		{
			switch (os::handle::wait_any(m_ExitEvent, m_StateEvent, m_ValueEvent))
			{
			case 0:
				return;

			case 1:
				if (const auto Result = TaskbarList->SetProgressState(console.GetWindow(), m_State); FAILED(Result))
					LOGWARNING(L"SetProgressState(): {}"sv, os::format_error(Result));
				break;

			case 2:
				if (const auto Result = TaskbarList->SetProgressValue(console.GetWindow(), m_Completed, m_Total); FAILED(Result))
					LOGWARNING(L"SetProgressValue(): {}"sv, os::format_error(Result));
				break;
			}
		}
	}

	std::atomic_uint64_t
		m_Completed{},
		m_Total{};

	os::event
		m_ExitEvent{ os::event::type::manual, os::event::state::nonsignaled },
		m_StateEvent{ os::event::type::automatic, os::event::state::nonsignaled },
		m_ValueEvent{ os::event::type::automatic, os::event::state::nonsignaled };

	os::thread m_ComThread{ IsWindows7OrGreater()? os::thread(&taskbar_impl::handler, this) : os::thread() };
#else
	void update() const
	{
		// The Linux virtual console can print unsupported OSC payloads as text.
		if (const auto Term = getenv("TERM"); Term && Term == "linux"sv)
			return;

		// A terminal can reset its percentage on every change of state.
		if (m_Percent)
			console.set_progress_value(m_State, *m_Percent);
		else
			console.set_progress_state(m_State);
	}

	std::mutex m_Lock;
	std::optional<unsigned> m_Percent;
#endif
};

void taskbar::set_state(TBPFLAG const State)
{
	taskbar_impl::instance().set_state(State);
}

void taskbar::set_value(unsigned long long const Completed, unsigned long long const Total)
{
	taskbar_impl::instance().set_value(Completed, Total);
}

static auto last_state()
{
	return taskbar_impl::instance().last_state();
}

void taskbar::flash()
{
#ifdef _WIN32
	const auto ConsoleWindow = console.GetWindow();
	WINDOWINFO WindowInfo{ sizeof(WindowInfo)};

	if (!GetWindowInfo(ConsoleWindow, &WindowInfo))
	{
		LOGWARNING(L"GetWindowInfo(ConsoleWindow): {}"sv, os::last_error());
		return;
	}

	if (WindowInfo.dwWindowStatus == WS_ACTIVECAPTION)
		return;

	FLASHWINFO FlashInfo{sizeof(FlashInfo), ConsoleWindow, FLASHW_ALL | FLASHW_TIMERNOFG, 5, 0};
	// https://docs.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-flashwindowex#return-value
	// The return value specifies the window's state before the call to the FlashWindowEx function.
	// We don't care.
	FlashWindowEx(&FlashInfo);
#else
	// The terminal decides whether to flash its window, ring or stay silent.
	if (console.IsVtActive())
		os::terminal::write(STDOUT_FILENO, L"\a"sv);
#endif
}


taskbar::indeterminate::indeterminate(bool const EndFlash):
	m_EndFlash(EndFlash)
{
	set_state(TBPF_INDETERMINATE);
}

taskbar::indeterminate::~indeterminate()
{
	set_state(TBPF_NOPROGRESS);

	if(m_EndFlash)
	{
		flash();
	}
}

taskbar::state::state(TBPFLAG const State):
	m_PreviousState(last_state())
{
	if (m_PreviousState == State)
		return;

	if (m_PreviousState == TBPF_INDETERMINATE || m_PreviousState == TBPF_NOPROGRESS)
	{
		set_value(1, 1);
	}

	set_state(State);
	flash();
}

taskbar::state::~state()
{
	set_state(m_PreviousState);
}

#if defined(ENABLE_TESTS) && !defined(_WIN32)
#include "testing.hpp"
#include "common/scope_exit.hpp"

#include <pty.h>
#include <sys/wait.h>

TEST_CASE("taskbar.pty.progress")
{
	const auto output = [](char const* const Term, bool const Redirect)
	{
		int Read, Write;
		if (Redirect)
		{
			int Pipe[2];
			REQUIRE(!pipe(Pipe));
			Read = Pipe[0];
			Write = Pipe[1];
		}
		else
			REQUIRE(!openpty(&Read, &Write, {}, {}, {}));

		const auto Pid = fork();
		if (!Pid)
		{
			alarm(10);
			close(Read);
			if (dup2(Write, STDOUT_FILENO) < 0 || setenv("TERM", Term, 1))
				_exit(1);
			if (Write != STDOUT_FILENO)
				close(Write);

			{
				taskbar::indeterminate const Operation(false);
				taskbar::set_value(0, 0);
				taskbar::set_value(1, 4);
				taskbar::set_value(25, 100);
				{
					taskbar::state const Paused(TBPF_PAUSED);
					taskbar::set_value(2, 4);
					taskbar::state const Error(TBPF_ERROR);
				}
				taskbar::set_value(std::numeric_limits<unsigned long long>::max(), 1);
			}
			{
				taskbar::indeterminate const Operation;
			}
			_exit(0);
		}

		close(Write);
		SCOPE_EXIT{ close(Read); };
		REQUIRE(Pid > 0);
		int Status;
		REQUIRE(waitpid(Pid, &Status, 0) == Pid);
		REQUIRE(Status == 0);

		std::string Result;
		char Buffer[256];
		for (;;)
		{
			const auto Size = read(Read, Buffer, sizeof(Buffer));
			if (!Size || (Size < 0 && !Redirect && errno == EIO))
				return Result;
			REQUIRE(Size > 0);
			Result.append(Buffer, Size);
		}
	};

	REQUIRE(output("xterm-256color", false) ==
		"\x1B]9;4;3\x1B\\"
		"\x1B]9;4;1;0\x1B\\"
		"\x1B]9;4;1;25\x1B\\"
		"\x1B]9;4;4;25\x1B\\\a"
		"\x1B]9;4;4;50\x1B\\"
		"\x1B]9;4;2;50\x1B\\\a"
		"\x1B]9;4;4;50\x1B\\"
		"\x1B]9;4;1;50\x1B\\"
		"\x1B]9;4;1;100\x1B\\"
		"\x1B]9;4;0\x1B\\"
		"\x1B]9;4;3\x1B\\"
		"\x1B]9;4;0\x1B\\\a"sv);
	REQUIRE(output("linux", false) == "\a\a\a"sv);
	REQUIRE(output("dumb", false).empty());
	REQUIRE(output("xterm-256color", true).empty());
}
#endif
