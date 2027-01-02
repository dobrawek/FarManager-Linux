/*
wm_listener.cpp

Обработка оконных сообщений
*/
/*
Copyright © 2010 Far Group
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
#include "wm_listener.hpp"

// Internal:
#include "notification.hpp"
#ifdef _WIN32
#include "exception_handler.hpp"
#include "log.hpp"
#else
#include "keyboard.hpp"
#endif

// Platform:
#include "platform.hpp"
#include "platform.debug.hpp"
#include "platform.fs.hpp"
#include "platform.imports.hpp"
#ifndef _WIN32
#include "platform.terminal.hpp"
#endif

// Common:
#include "common.hpp"
#include "common/scope_exit.hpp"

// External:
#ifndef _WIN32
#include <fcntl.h>
#include <poll.h>
#ifdef __APPLE__
#include <notify.h>
#include <unistd.h>
#else
#include <linux/netlink.h>
#include <sys/inotify.h>
#include <sys/socket.h>
#endif
#endif

//----------------------------------------------------------------------------

#ifdef _WIN32
static std::exception_ptr* WndProcExceptionPtr;
static LRESULT CALLBACK WndProc(HWND Hwnd, UINT Msg, WPARAM wParam, LPARAM lParam)
{
	cpp_try(
	[&]
	{
		switch (Msg)
		{
		case WM_DEVICECHANGE:
			{
				switch (wParam)
				{
				case DBT_DEVICEARRIVAL:
				case DBT_DEVICEREMOVECOMPLETE:
					{
						const auto& BroadcastHeader = view_as<DEV_BROADCAST_HDR>(lParam);
						if (BroadcastHeader.dbch_devicetype == DBT_DEVTYP_VOLUME)
						{
							const auto& BroadcastVolume = view_as<DEV_BROADCAST_VOLUME>(&BroadcastHeader);

							const auto Drives = BroadcastVolume.dbcv_unitmask;
							const auto IsArrival = wParam == DBT_DEVICEARRIVAL;
							const auto IsMedia = (BroadcastVolume.dbcv_flags & DBTF_MEDIA) != 0;

							LOGINFO(L"WM_DEVICECHANGE(type: {}, media: {}, drives: {})"sv, IsArrival? L"arrival"sv : L"removal"sv, IsMedia, join({}, os::fs::enum_drives(Drives)));

							message_manager::instance().notify(update_devices, update_devices_message{ Drives, IsArrival, IsMedia });
						}
					}
					break;
				}
			}
			break;

		case WM_SETTINGCHANGE:
			if (lParam)
			{
				// https://docs.microsoft.com/en-us/windows/win32/winmsg/wm-settingchange
				// Some applications send this message with lParam set to NULL
				const auto Area = NullToEmpty(std::bit_cast<const wchar_t*>(lParam));

				if (Area == L"Environment"sv)
				{
					LOGINFO(L"WM_SETTINGCHANGE(Environment)"sv);
					message_manager::instance().notify(update_environment);
				}
				else if (Area == L"intl"sv)
				{
					LOGINFO(L"WM_SETTINGCHANGE(intl)"sv);
					message_manager::instance().notify(update_intl);
				}
			}
			break;

		case WM_POWERBROADCAST:
			switch (wParam)
			{
			case PBT_APMPOWERSTATUSCHANGE: // change status
				LOGINFO(L"WM_POWERBROADCAST(PBT_APMPOWERSTATUSCHANGE)"sv);
				message_manager::instance().notify(update_power);
				break;

			case PBT_POWERSETTINGCHANGE: // change percent
				{
					const auto& Data = view_as<POWERBROADCAST_SETTING>(lParam);
					if (Data.PowerSetting == GUID_BATTERY_PERCENTAGE_REMAINING)
					{
						LOGINFO(L"WM_POWERBROADCAST(PBT_POWERSETTINGCHANGE): {}% battery remaining"sv, view_as<DWORD>(Data.Data));
						message_manager::instance().notify(update_power);
					}
				}
				break;

			// TODO:
			// PBT_APMSUSPEND & PBT_APMRESUMEAUTOMATIC handlers

			}

			break;

		}
	},
	save_exception_to(*WndProcExceptionPtr)
	);

	return DefWindowProc(Hwnd, Msg, wParam, lParam);
}


void wm_listener::powernotify_deleter::operator()(HPOWERNOTIFY const Ptr) const
{
	if (!os::imports.UnregisterPowerSettingNotification)
		return;

	if (!os::imports.UnregisterPowerSettingNotification(Ptr))
		LOGWARNING(L"UnregisterPowerSettingNotification(): {}"sv, os::last_error());
}

// for PBT_POWERSETTINGCHANGE
void wm_listener::enable_power_notifications()
{
	if (++m_PowerNotifyRefCount > 1)
		return;

	if (!os::imports.RegisterPowerSettingNotification)
		return;

	if (!m_Hwnd)
		return;

	m_PowerNotify.reset(os::imports.RegisterPowerSettingNotification(m_Hwnd, &GUID_BATTERY_PERCENTAGE_REMAINING, DEVICE_NOTIFY_WINDOW_HANDLE));
	if (!m_PowerNotify)
		LOGWARNING(L"RegisterPowerSettingNotification(): {}"sv, os::last_error());
}

void wm_listener::disable_power_notifications()
{
	assert(m_PowerNotifyRefCount);

	if (!--m_PowerNotifyRefCount)
		m_PowerNotify.reset();
}

HWND wm_listener::service_window()
{
	return m_Hwnd;
}

wm_listener::wm_listener()
{
	os::event ReadyEvent(os::event::type::manual, os::event::state::nonsignaled);
	m_Thread = os::thread(&wm_listener::WindowThreadRoutine, this, std::ref(ReadyEvent));
	ReadyEvent.wait();
}

wm_listener::~wm_listener()
{
	if(m_Hwnd)
		PostMessage(m_Hwnd, WM_QUIT, 0, 0);
}

void wm_listener::Check()
{
	rethrow_if(m_ExceptionPtr);
}

void wm_listener::WindowThreadRoutine(const os::event& ReadyEvent)
{
	os::debug::set_thread_name(L"Window messages processor");

	WNDCLASSEX wc{ sizeof(wc) };
	wc.lpfnWndProc = WndProc;
	wc.lpszClassName = L"FarHiddenWindowClass";

	if (!RegisterClassEx(&wc))
	{
		LOGERROR(L"RegisterClassEx(): {}"sv, os::last_error());
		ReadyEvent.set();
		return;
	}

	SCOPE_EXIT
	{
		if (!UnregisterClass(wc.lpszClassName, {}))
			LOGWARNING(L"UnregisterClass(): {}"sv, os::last_error());
	};

	WndProcExceptionPtr = &m_ExceptionPtr;

	m_Hwnd = CreateWindowEx(0, wc.lpszClassName, nullptr, 0, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, nullptr, nullptr, nullptr, nullptr);
	if (!m_Hwnd)
	{
		LOGERROR(L"CreateWindowEx(): {}"sv, os::last_error());
		ReadyEvent.set();
		return;
	}

	MSG Msg;

	ReadyEvent.set();

	while (!m_ExceptionPtr)
	{
		const auto Result = GetMessage(&Msg, nullptr, 0, 0);
		if (!Result)
			break;

		if (Result < 0)
		{
			LOGERROR(L"GetMessage(): {}"sv, os::last_error());
			break;
		}

		DispatchMessage(&Msg);
	}

	if (!DestroyWindow(m_Hwnd))
		LOGWARNING(L"DestroyWindow(): {}"sv, os::last_error());

	m_Hwnd = {};
}
#else

#ifdef __APPLE__
namespace
{
	// System-wide notifications, see notify(3)
	class notification_source
	{
	public:
		NONCOPYABLE(notification_source);

		explicit notification_source(std::initializer_list<const char*> const Names)
		{
			for (const auto& Name: Names)
			{
				int Token;
				if (notify_register_file_descriptor(Name, &m_Descriptor, m_Tokens.empty()? 0 : NOTIFY_REUSE, &Token) == NOTIFY_STATUS_OK)
					m_Tokens.emplace_back(Token);
			}

			if (m_Tokens.empty())
			{
				m_Descriptor = -1;
				return;
			}

			(void)fcntl(m_Descriptor, F_SETFD, FD_CLOEXEC);
			(void)fcntl(m_Descriptor, F_SETFL, fcntl(m_Descriptor, F_GETFL) | O_NONBLOCK);
		}

		notification_source(notification_source&& rhs) noexcept:
			m_Descriptor(std::exchange(rhs.m_Descriptor, -1)),
			m_Tokens(std::exchange(rhs.m_Tokens, {}))
		{
		}

		~notification_source()
		{
			// The descriptor belongs to the library and is closed with the last token
			for (const auto& Token: m_Tokens)
				notify_cancel(Token);
		}

		[[nodiscard]]
		int native_handle() const { return m_Descriptor; }

	private:
		int m_Descriptor{ -1 };
		std::vector<int> m_Tokens;
	};
}

// Each notification is a token. It does not matter which one and how many of them are there.
static bool is_notified(int const Descriptor)
{
	auto Result = false;

	for (char Buffer[256];;)
	{
		const auto Size = read(Descriptor, Buffer, sizeof(Buffer));
		if (Size > 0)
			Result = true;
		else if (!Size || errno != EINTR)
			return Result;
	}
}

static bool settings_changed(int const Descriptor)
{
	return is_notified(Descriptor);
}

static bool power_changed(int const Descriptor)
{
	return is_notified(Descriptor);
}

// Register synchronously so that changes right after construction are observed.
// Individual sources can be unavailable. poll ignores -1.
struct wm_listener::watches
{
	// kNotifyVFSMount, kNotifyVFSUnmount
	notification_source Mounts{ "com.apple.system.kernel.mount", "com.apple.system.kernel.unmount" };
	// kNotifyTimeZoneChange
	notification_source Settings{ "com.apple.system.timezone" };
	// kIOPSNotifyPowerSource, kIOPSNotifyPercentChange
	notification_source Power{ "com.apple.system.powersources.source", "com.apple.system.powersources.percent" };
};
#else
static int watch_settings()
{
	const auto Descriptor = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	if (Descriptor < 0)
		return -1;

	// Watch the parent so that replacing the file or symlink also works.
	if (inotify_add_watch(Descriptor, "/etc", IN_MOVED_TO | IN_MOVED_FROM | IN_CREATE | IN_DELETE | IN_CLOSE_WRITE) >= 0)
		return Descriptor;

	close(Descriptor);
	return -1;
}

static bool settings_changed(int const Descriptor)
{
	alignas(inotify_event) char Buffer[4096];
	const auto Size = read(Descriptor, Buffer, sizeof(Buffer));
	if (Size <= 0)
		return false;

	for (auto Ptr = Buffer; Ptr < Buffer + Size;)
	{
		const auto& Event = view_as<inotify_event>(Ptr);
		if (Event.mask & IN_Q_OVERFLOW)
			return true;

		if (Event.len && (Event.name == "localtime"sv || Event.name == "locale.conf"sv))
			return true;

		Ptr += sizeof(Event) + Event.len;
	}

	return false;
}

static int watch_power()
{
	const auto Descriptor = socket(AF_NETLINK, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, NETLINK_KOBJECT_UEVENT);
	if (Descriptor < 0)
		return -1;

	sockaddr_nl Address{};
	Address.nl_family = AF_NETLINK;
	Address.nl_groups = 1;
	if (bind(Descriptor, reinterpret_cast<const sockaddr*>(&Address), sizeof(Address)) == 0)
		return Descriptor;

	close(Descriptor);
	return -1;
}

static bool power_changed(int const Descriptor)
{
	char Buffer[8192];
	sockaddr_nl Sender{};
	socklen_t Length = sizeof(Sender);
	const auto Size = recvfrom(Descriptor, Buffer, sizeof(Buffer), 0, reinterpret_cast<sockaddr*>(&Sender), &Length);
	if (Size < 0)
		return errno == ENOBUFS;

	// Only kernel-originated events, with an exact NUL-delimited field.
	return !Sender.nl_pid && std::string_view(Buffer, Size).contains("\0SUBSYSTEM=power_supply\0"sv);
}

// Register synchronously so that changes right after construction are observed.
// Individual sources can be unavailable in containers. poll ignores -1.
struct wm_listener::watches
{
	os::fs::detail::file_descriptor Mounts{ open("/proc/self/mountinfo", O_RDONLY | O_CLOEXEC) };
	os::fs::detail::file_descriptor Settings{ watch_settings() };
	os::fs::detail::file_descriptor Power{ watch_power() };
};
#endif

wm_listener::wm_listener(message_manager& Manager)
{
	// Construct the keyboard wake event before the manager finishes construction,
	// so it outlives the notification thread during static destruction.
	main_loop_process_messages();
	m_Thread = os::thread([this, &Manager, Watches = watches{}]
	{
		try
		{
			listen(Manager, Watches);
		}
		catch (...)
		{
			m_ExceptionPtr = std::current_exception();
			m_Failed = true;
			main_loop_process_messages();
		}
	});
}

wm_listener::~wm_listener()
{
	m_Stop.set();
	// m_Thread joins before any of the state it uses is destroyed.
}

void wm_listener::Check()
{
	if (m_Failed)
		std::rethrow_exception(m_ExceptionPtr);
}

void wm_listener::enable_power_notifications()
{
	++m_PowerNotifyRefCount;
}

void wm_listener::disable_power_notifications()
{
	assert(m_PowerNotifyRefCount);
	--m_PowerNotifyRefCount;
}

void wm_listener::listen(message_manager& Manager, watches const& Watches)
{
	pollfd Sources[]
	{
		{ os::terminal::to_descriptor(m_Stop.native_handle()), POLLIN, 0 },
#ifdef __APPLE__
		{ Watches.Mounts.native_handle(), POLLIN, 0 },
#else
		{ Watches.Mounts.native_handle(), POLLPRI, 0 },
#endif
		{ Watches.Settings.native_handle(), POLLIN, 0 },
		{ Watches.Power.native_handle(), POLLIN, 0 },
	};
	auto& [Stop, Devices, Locale, Supply] = Sources;

	for (;;)
	{
		if (poll(Sources, std::size(Sources), -1) < 0)
		{
			if (errno == EINTR)
				continue;
			throw std::system_error(errno, std::generic_category(), "poll");
		}

		if (Stop.revents)
			return;

		// mountinfo reports POLLPRI | POLLERR. POSIX panels reread the
		// mount list, so no drive letter mask is needed in the payload.
#ifdef __APPLE__
		if ((Devices.revents & POLLIN) && is_notified(Devices.fd))
#else
		if (Devices.revents & POLLPRI)
#endif
			Manager.notify(update_devices);

		if ((Locale.revents & POLLIN) && settings_changed(Locale.fd))
			Manager.notify(update_intl);

		if ((Supply.revents & (POLLIN | POLLERR)) && power_changed(Supply.fd) && m_PowerNotifyRefCount)
			Manager.notify(update_power);

		for (auto& Source: Sources)
		{
			if (Source.revents & (POLLNVAL | POLLHUP))
				Source.fd = -1;
		}
	}
}
#endif
