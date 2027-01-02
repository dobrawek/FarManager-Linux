/*
plist.cpp

Список процессов (Ctrl-W)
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
#include "plist.hpp"

// Internal:
#include "keys.hpp"
#include "help.hpp"
#include "vmenu.hpp"
#include "vmenu2.hpp"
#include "lang.hpp"
#include "message.hpp"
#include "interf.hpp"
#include "exception_handler.hpp"
#include "console.hpp"
#include "keyboard.hpp"
#include "log.hpp"

// Platform:
#include "platform.hpp"
#include "platform.imports.hpp"
#ifdef _WIN32
#include "platform.process.hpp"
#endif

// Common:
#include "common/scope_exit.hpp"

// External:
#include "format.hpp"
#ifndef _WIN32
#include "platform.fs.hpp"
#include <charconv>
#include <filesystem>
#include <fstream>
#include <poll.h>
#ifdef __APPLE__
#include <libproc.h>
#include <mach/mach.h>
#else
extern "C"
{
#include <sys/pidfd.h>
}
#endif
#include <signal.h>
#endif

//----------------------------------------------------------------------------

struct menu_data
{
	string Title;
	DWORD Pid;
#ifdef _WIN32
	HWND Hwnd;
#elif defined(__APPLE__)
	std::shared_ptr<mach_port_t> Process;
#else
	std::shared_ptr<os::fs::detail::file_descriptor> Process;
#endif
};

#ifdef _WIN32
struct ProcInfo
{
	struct proc_item
	{
		HWND Window;
		DWORD Pid;
	};

	std::vector<proc_item> Windows;
	std::exception_ptr ExceptionPtr;
};

static bool is_cloaked_window(HWND const Window)
{
	if (!os::imports.DwmGetWindowAttribute)
		return false;

	int Cloaked = 0;
	if (const auto Result = os::imports.DwmGetWindowAttribute(Window, DWMWA_CLOAKED, &Cloaked, sizeof(Cloaked)); FAILED(Result))
	{
		LOGWARNING(L"DwmGetWindowAttribute: {}"sv, os::format_error(Result));
		return false;
	}

	return Cloaked != 0;
}

// https://blogs.msdn.microsoft.com/oldnewthing/20071008-00/?p=24863/
static bool is_alttab_window(HWND const Window)
{
	if (!IsWindowVisible(Window))
		return false;

	auto Try = GetAncestor(Window, GA_ROOTOWNER);
	HWND Walk = nullptr;
	while (Try != Walk)
	{
		Walk = Try;
		Try = GetLastActivePopup(Walk);
		if (IsWindowVisible(Try))
			break;
	}
	if (Walk != Window)
		return false;

	// Tool windows should not be displayed either, these do not appear in the task bar
	if (GetWindowLongPtr(Window, GWL_EXSTYLE) & WS_EX_TOOLWINDOW)
		return false;

	return !is_cloaked_window(Window);
}

static BOOL CALLBACK EnumWindowsProc(HWND const Window, LPARAM const Param)
{
	auto& Info = edit_as<ProcInfo>(Param);

	return cpp_try(
	[&]
	{
		if (!is_alttab_window(Window))
			return true;

		DWORD Pid;
		if (!GetWindowThreadProcessId(Window, &Pid))
			return true;

		Info.Windows.emplace_back(Window, Pid);
		return true;
	},
	save_exception_and_return<false>(Info.ExceptionPtr)
	);
}

static void AddMenuItem(HWND const Window, DWORD const Pid, size_t const PidWidth, bool const ShowImage, vmenu2_ptr const& Menu)
{
	string WindowTitle;
	os::GetWindowText(Window, WindowTitle);

	string MenuItem;

	if (ShowImage)
	{
		MenuItem = os::process::get_process_name(Pid);

		if (MenuItem.empty())
			MenuItem = L"???"sv;
	}
	else
	{
		MenuItem = WindowTitle;
	}

	const auto Self = Pid == GetCurrentProcessId() || Window == console.GetWindow();

	menu_item_ex NewItem{ far::format(L"{:{}} {} {}"sv, Pid, PidWidth, BoxSymbols[BS_V1], MenuItem), Self? MIF_CHECKED : MIF_NONE };
	NewItem.ComplexUserData = menu_data{ WindowTitle, Pid, Window };
	Menu->AddItem(NewItem);
}

#elif defined(__APPLE__)
static bool enumerate_processes(std::vector<menu_data>& Items, bool ShowImage)
{
	std::vector<pid_t> Pids;
	int Count;
	do
	{
		Pids.resize(Pids.empty()? std::max(proc_listallpids(nullptr, 0), 128) * 2 : Pids.size() * 2);
		Count = proc_listallpids(Pids.data(), static_cast<int>(Pids.size() * sizeof(pid_t)));
		if (Count < 0) return false;
	} while (static_cast<size_t>(Count) == Pids.size());
	Pids.resize(Count);
	for (const auto Pid: Pids)
	{
		if (Pid <= 0) continue;
		// A task port pins identity; never terminate a potentially reused numeric PID.
		mach_port_t Task = MACH_PORT_NULL;
		std::shared_ptr<mach_port_t> Process;
		if (task_for_pid(mach_task_self(), Pid, &Task) == KERN_SUCCESS)
			Process = std::shared_ptr<mach_port_t>(new mach_port_t(Task), [](mach_port_t* Port)
			{
				mach_port_deallocate(mach_task_self(), *Port);
				delete Port;
			});
		char Name[PROC_PIDPATHINFO_MAXSIZE]{};
		if (ShowImage) proc_pidpath(Pid, Name, sizeof(Name));
		if (!*Name) proc_name(Pid, Name, sizeof(Name));
		if (!*Name) continue;
		auto Title = os::fs::from_native(Name);
		for (auto& Char: Title)
			if (Char < 32 || (Char >= 127 && Char <= 159)) Char = L'?';
		Items.emplace_back(std::move(Title), static_cast<DWORD>(Pid), std::move(Process));
	}
	std::ranges::sort(Items, {}, &menu_data::Pid);
	return true;
}

static bool terminate_process(menu_data const& Item)
{
	if (Item.Pid == os::get_current_process_id() || Item.Pid == 1 || !Item.Process)
	{
		errno = EPERM;
		return false;
	}
	if (task_terminate(*Item.Process) == KERN_SUCCESS) return true;
	errno = EPERM;
	return false;
}
#else
static std::optional<pid_t> process_id(std::string_view Name)
{
	pid_t Pid{};
	const auto End = Name.data() + Name.size();
	const auto Result = std::from_chars(Name.data(), End, Pid);
	if (Result.ec != std::errc{} || Result.ptr != End || Pid <= 0)
		return {};

	return Pid;
}

static string process_title(const std::filesystem::path& Directory, bool ShowImage)
{
	std::string Name;
	if (ShowImage)
	{
		std::error_code Error;
		Name = std::filesystem::read_symlink(Directory / "exe", Error).native();
	}

	if (Name.empty())
	{
		std::ifstream Comm(Directory / "comm", std::ios::binary);
		Name.assign(std::istreambuf_iterator<char>(Comm), {});
		if (Name.ends_with('\n'))
			Name.pop_back();
	}

	// Process names can contain control characters, including ESC.
	for (auto& Char: Name)
	{
		if (static_cast<unsigned char>(Char) < 32 || Char == 127)
			Char = '?';
	}
	auto Title = os::fs::from_native(Name);
	for (auto& Char: Title)
	{
		if (Char >= 0x80 && Char <= 0x9f)
			Char = L'?';
	}
	return Title;
}

static bool process_alive(int Descriptor)
{
	pollfd Poll{ Descriptor, POLLIN, 0 };
	const auto Result = poll(&Poll, 1, 0);
	if (Result > 0)
		errno = ESRCH;
	return Result == 0;
}

static bool enumerate_processes(std::vector<menu_data>& Items, bool ShowImage)
{
	std::error_code Error;
	for (std::filesystem::directory_iterator i("/proc", Error), End; !Error && i != End; i.increment(Error))
	{
		const auto Pid = process_id(i->path().filename().native());
		if (!Pid)
			continue;

		// Pin the identity before reading the title. Never signal a numeric PID:
		// it could be reused while the confirmation dialog is open.
		auto Process = std::make_shared<os::fs::detail::file_descriptor>(pidfd_open(*Pid, 0));
		if (!*Process && errno == ESRCH)
			continue;

		auto Title = process_title(i->path(), ShowImage);
		if (Title.empty() || (*Process && !process_alive(Process->native_handle())))
			continue;

		Items.emplace_back(std::move(Title), static_cast<DWORD>(*Pid), std::move(Process));
	}
	if (Error)
		return false;

	std::ranges::sort(Items, {}, &menu_data::Pid);
	return true;
}

static bool terminate_process(menu_data const& Item)
{
	if (Item.Pid == os::get_current_process_id() || Item.Pid == 1)
	{
		errno = EPERM;
		return false;
	}

	if (!Item.Process || !*Item.Process)
	{
		errno = ENOTSUP;
		return false;
	}

	const auto Descriptor = Item.Process->native_handle();
	return process_alive(Descriptor) && pidfd_send_signal(Descriptor, SIGTERM, nullptr, 0) == 0;
}
#endif

void ShowProcessList()
{
	static bool Active = false;
	if (Active)
		return;
	Active = true;
	SCOPE_EXIT{ Active = false; };

	const auto ProcList = VMenu2::create(msg(lng::MProcessListTitle), {}, ScrY - 4);
	ProcList->SetMenuFlags(VMENU_WRAPMODE | VMENU_SHOWAMPERSAND);
	ProcList->SetPosition({ -1, -1, 0, 0 });
	bool ShowImage = false;

#ifdef _WIN32
	ProcInfo Info;
	Info.Windows.reserve(128);
#endif

	const auto FillProcList = [&]
	{
		SCOPED_ACTION(Dialog::suppress_redraw)(ProcList.get());

		ProcList->clear();
#ifdef _WIN32
		Info.Windows.clear();

		if (!EnumWindows(EnumWindowsProc, std::bit_cast<LPARAM>(&Info)))
		{
			rethrow_if(Info.ExceptionPtr);
			return false;
		}

		const auto MaxPid = std::ranges::fold_left(Info.Windows, DWORD{}, [](DWORD const Value, auto const& Item) { return std::max(Value, Item.Pid); });
		const auto PidWidth = static_cast<size_t>(std::log10(MaxPid)) + 1;

		for (const auto& i: Info.Windows)
		{
			AddMenuItem(i.Window, i.Pid, PidWidth, ShowImage, ProcList);
		}

#else
		std::vector<menu_data> Items;
		if (!enumerate_processes(Items, ShowImage))
			return false;

		const auto PidWidth = Items.empty()? 1uz : str(Items.back().Pid).size();
		for (auto& Item: Items)
		{
			const auto Self = Item.Pid == os::get_current_process_id();
			menu_item_ex NewItem{ far::format(L"{:{}} {} {}"sv, Item.Pid, PidWidth, BoxSymbols[BS_V1], Item.Title), Self? MIF_CHECKED : MIF_NONE };
			NewItem.ComplexUserData = std::move(Item);
			ProcList->AddItem(NewItem);
		}
#endif
		return true;
	};

	if (!FillProcList())
		return;

	ProcList->EnableAutoHighlight();
	ProcList->SetBottomTitle(KeysToLocalizedText(KEY_DEL, KEY_F2, KEY_CTRLR));

	ProcList->Run([&](const Manager::Key& RawKey)
	{
		const auto Key=RawKey();
		int KeyProcessed = 1;
		switch (Key)
		{
			case KEY_F1:
				help::show(L"TaskList"sv);
				break;

			case KEY_NUMDEL:
			case KEY_DEL:
			{
				if (const auto MenuData = ProcList->GetComplexUserDataPtr<menu_data>())
				{
					if (Message(MSG_WARNING,
						msg(lng::MKillProcessTitle),
						{
							msg(lng::MAskKillProcess),
#ifdef _WIN32
							MenuData->Title,
#else
							far::format(L"{}: {}"sv, MenuData->Pid, MenuData->Title),
#endif
							msg(lng::MKillProcessWarning)
						},
						{ lng::MKillProcessKill, lng::MCancel }) == message_result::first_button)
					{
#ifdef _WIN32
						if (!os::process::terminate_other(MenuData->Pid))
#else
						if (!terminate_process(*MenuData))
#endif
						{
							const auto ErrorState = os::last_error();

							Message(MSG_WARNING, ErrorState,
								msg(lng::MKillProcessTitle),
								{
									msg(lng::MCannotKillProcess)
								},
								{ lng::MOk });
						}
					}
				}
			}
			[[fallthrough]];
			case KEY_CTRLR:
			case KEY_RCTRLR:
			{
				if (!FillProcList())
					ProcList->Close(-1);
				break;
			}

			case KEY_F2:
			{
				// TODO: change titles, don't enumerate again
				ShowImage = !ShowImage;
				const auto SelectPos = ProcList->GetSelectPos();
				if (!FillProcList())
				{
					ProcList->Close(-1);
				}
				else
				{
					ProcList->SetSelectPos(SelectPos);
				}
				break;
			}


			default:
				KeyProcessed = 0;
		}
		return KeyProcessed;
	});

#ifdef _WIN32
	if (ProcList->GetExitCode() < 0)
		return;

	const auto MenuData = ProcList->GetComplexUserDataPtr<menu_data>();
	if (!MenuData)
		return;

	SwitchToWindow(MenuData->Hwnd);
#endif
}

#ifdef _WIN32
void SwitchToWindow(HWND Window)
{
	SetForegroundWindow(Window);

	if (IsIconic(Window))
		ShowWindowAsync(Window, SW_RESTORE);
}

#endif

#if defined(ENABLE_TESTS) && !defined(_WIN32)
#include "testing.hpp"

TEST_CASE("plist.posix.pid")
{
	REQUIRE(process_id("123"sv) == 123);
	for (const auto Invalid: { ""sv, "0"sv, "-1"sv, "1x"sv, "999999999999999999"sv })
		REQUIRE_FALSE(process_id(Invalid));
}

TEST_CASE("plist.posix.title")
{
	string Temp;
	REQUIRE(os::fs::GetTempPath(Temp));
	auto Directory = os::fs::to_native(Temp + L"far-plist-XXXXXX");
	REQUIRE(mkdtemp(Directory.data()));
	SCOPE_EXIT{ std::filesystem::remove_all(Directory); };
	std::ofstream(Directory + "/comm") << "test\x1b\nname\n";
	REQUIRE(process_title(Directory, false) == L"test??name");
	REQUIRE(process_title(Directory, true) == L"test??name");
	std::filesystem::create_symlink("/bin/example", Directory + "/exe");
	REQUIRE(process_title(Directory, true) == L"/bin/example");
}

TEST_CASE("plist.posix.stale")
{
	int Pipe[2];
	REQUIRE(pipe(Pipe) == 0);
	os::fs::detail::file_descriptor Read(Pipe[0]);
	REQUIRE(close(Pipe[1]) == 0);
	REQUIRE_FALSE(process_alive(Read.native_handle()));
	REQUIRE(errno == ESRCH);
}
#endif
