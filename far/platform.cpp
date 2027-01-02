/*
platform.cpp

Враперы вокруг некоторых WinAPI функций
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
#include "platform.hpp"

// Internal:
#include "pathmix.hpp"
#include "string_utils.hpp"
#include "exception.hpp"
#ifdef _WIN32
#include "log.hpp"
#else
#include "plugin.hpp" // CP_UTF16LE
#endif
#include "encoding.hpp"

// Platform:
#include "platform.fs.hpp"
#include "platform.imports.hpp"
#include "platform.memory.hpp"
#ifdef _WIN32
#include "platform.reg.hpp"
#include "platform.version.hpp"
#else
#include "platform.terminal.hpp"
#endif

// Common:
#include "common/algorithm.hpp"
#include "common/from_string.hpp"
#include "common/scope_exit.hpp"
#include "common/string_utils.hpp"

// External:
#include "format.hpp"

#ifndef _WIN32
#include <dlfcn.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>

#ifdef __APPLE__
// Otherwise AssertMacros.h can define macros like "check" and "verify"
#ifndef __ASSERT_MACROS_DEFINE_VERSIONS_WITHOUT_UNDERSCORES
#define __ASSERT_MACROS_DEFINE_VERSIONS_WITHOUT_UNDERSCORES 0
#endif

#include <CoreFoundation/CFString.h>
#include <IOKit/pwr_mgt/IOPMLib.h>
#include <mach-o/fat.h>
#include <mach-o/ldsyms.h> // _mh_execute_header, our own Mach-O header in the memory, provided by the linker
#include <mach-o/loader.h>
#include <sys/event.h>
#else
#include <gelf.h>
#include <link.h>
#include <sys/random.h>
#include <systemd/sd-bus.h>

// Our own ELF header in the memory, provided by the linker
extern "C" const ElfW(Ehdr) __ehdr_start __attribute__((visibility("hidden")));
#endif
#endif

//----------------------------------------------------------------------------

// In POSIX what is under _WIN32 only is not ported yet. Any attempt to use it is a linker error.

namespace os
{
	namespace detail
	{
#ifdef _WIN32
		UNICODE_STRING make_readonly_unicode_string(string_view const Str)
		{
			const auto Size = static_cast<USHORT>(Str.size() * sizeof(wchar_t));

			return
			{
				Size,
				Size,
				const_cast<wchar_t*>(Str.data())
			};
		}

		string_view make_string_view(UNICODE_STRING const Str)
		{
			return { Str.Buffer, Str.Length / sizeof(wchar_t) };
		}

		bool is_buffer_too_small(NTSTATUS const Status)
		{
			return any_of(Status, STATUS_INFO_LENGTH_MISMATCH, STATUS_BUFFER_OVERFLOW, STATUS_BUFFER_TOO_SMALL);
		}
#endif

		static bool ApiDynamicStringReceiverImpl(
			string& Destination,
			function_ref<size_t(std::span<wchar_t> WritableBuffer)> const Callable,
			function_ref<bool(size_t ReturnedSize, size_t AllocatedSize)> const Condition
		)
		{
			return ApiDynamicReceiver(
				buffer<wchar_t>(),
				Callable,
				Condition,
				[&](std::span<wchar_t const> const Buffer)
				{
					Destination.assign(Buffer.data(), Buffer.size());
				}
			);
		}

		bool ApiDynamicStringReceiver(
			string& Destination,
			function_ref<size_t(std::span<wchar_t> WritableBuffer)> const Callable
		)
		{
			return ApiDynamicStringReceiverImpl(
				Destination,
				Callable,
				[](size_t const ReturnedSize, size_t const AllocatedSize)
				{
					// Why such a condition?
					// Usually API functions return string length (without \0) on success and
					// required buffer size (i.e. string length + \0) on failure.
					// Some of them, however, always return buffer size.
					// It's Callable's responsibility to handle and fix that.
					return ReturnedSize >= AllocatedSize;
				}
			);
		}

#ifdef _WIN32
		bool ApiDynamicErrorBasedStringReceiver(
			DWORD const ExpectedErrorCode,
			string& Destination,
			function_ref<size_t(std::span<wchar_t> WritableBuffer)> const Callable)
		{
			return ApiDynamicStringReceiverImpl(
				Destination,
				Callable,
				[&](size_t const ReturnedSize, size_t /*const AllocatedSize*/)
				{
					return !ReturnedSize && GetLastError() == ExpectedErrorCode;
				}
			);
		}

		[[nodiscard]]
		static bool single_wait(HANDLE const Handle, std::optional<std::chrono::milliseconds> const Timeout = {})
		{
			switch (WaitForSingleObject(Handle, Timeout? *Timeout / 1ms : INFINITE))
			{
			case WAIT_ABANDONED:
				LOGWARNING(L"WaitForSingleObject({}): WAIT_ABANDONED"sv, Handle);
				[[fallthrough]];
			case WAIT_OBJECT_0:
				return true;

			case WAIT_TIMEOUT:
				return false;

			case WAIT_FAILED:
				throw far_fatal_exception(far::format(L"WaitForSingleobject({})"sv, Handle));

			default:
				std::unreachable();
			}
		}

		[[nodiscard]]
		static std::optional<size_t> multi_wait(std::span<HANDLE const> const Handles, bool const WaitAll, std::optional<std::chrono::milliseconds> Timeout = {})
		{
			assert(!Handles.empty());
			assert(Handles.size() <= MAXIMUM_WAIT_OBJECTS);

			const auto Result = WaitForMultipleObjects(static_cast<DWORD>(Handles.size()), Handles.data(), WaitAll, Timeout? *Timeout / 1ms : INFINITE);

			if (in_closed_range<size_t>(WAIT_OBJECT_0, Result, WAIT_OBJECT_0 + Handles.size() - 1))
				return Result - WAIT_OBJECT_0;

			if (Result == WAIT_TIMEOUT)
				return {};

			if (in_closed_range<size_t>(WAIT_ABANDONED, Result, WAIT_ABANDONED + Handles.size() - 1))
			{
				const auto HandleIndex = Result - WAIT_ABANDONED;
				LOGWARNING(L"WaitForMultipleObjects({}): WAIT_ABANDONED ({}/{})"sv, Handles[HandleIndex], HandleIndex, Handles.size());
				return HandleIndex;
			}

			if (Result == WAIT_FAILED)
				throw far_fatal_exception(far::format(L"WaitForMultipleObjects({})"sv, Handles.size()));

			std::unreachable();
		}
#else
		[[noreturn]]
		static void throw_errno(char const* const Function)
		{
			throw std::system_error(errno, std::generic_category(), Function);
		}

#ifdef __APPLE__
		// There is no eventfd. An event is a kqueue with a single EVFILT_USER filter, see create_event in platform.concurrency.cpp:
		// it is also one descriptor that can be duplicated and polled, and taking the event from the queue atomically resets it.
		// These two are also used in platform.concurrency.cpp.
		void set_event(int Descriptor);
		bool take_event(int Descriptor);

		void set_event(int const Descriptor)
		{
			struct kevent Change;
			EV_SET(&Change, 0, EVFILT_USER, 0, NOTE_TRIGGER, 0, nullptr);

			while (::kevent(Descriptor, &Change, 1, nullptr, 0, nullptr) < 0)
			{
				if (errno != EINTR)
					throw_errno("kevent");
			}
		}

		// False if it is not set
		bool take_event(int const Descriptor)
		{
			for (;;)
			{
				struct kevent Event;
				timespec const Timeout{};
				const auto Result = ::kevent(Descriptor, nullptr, 0, &Event, 1, &Timeout);

				if (Result >= 0)
					return Result > 0;

				if (errno != EINTR)
					throw_errno("kevent");
			}
		}
#endif

		// If it is an automatic event, a ready descriptor is not enough: another thread could have been faster
		static bool acquire(HANDLE const Handle)
		{
			if (!is_automatic(Handle))
				return true;

#ifdef __APPLE__
			return take_event(terminal::to_descriptor(Handle));
#else
			for (;;)
			{
				uint64_t Value;
				if (::read(terminal::to_descriptor(Handle), &Value, sizeof(Value)) == sizeof(Value))
					return true;

				if (errno == EAGAIN)
					return false;

				if (errno != EINTR)
					throw_errno("read");
			}
#endif
		}

		// All or nothing
		static bool acquire_all(std::span<HANDLE const> const Handles)
		{
			// Otherwise two threads could endlessly take the events from each other
			static std::mutex Mutex;
			SCOPED_ACTION(std::scoped_lock)(Mutex);

			for (const auto i: std::views::iota(0uz, Handles.size()))
			{
				if (acquire(Handles[i]))
					continue;

				// Someone who waits for only one of them was faster. Return what we have already taken.
				for (const auto Handle: Handles.first(i))
				{
					if (!is_automatic(Handle))
						continue;

#ifdef __APPLE__
					set_event(terminal::to_descriptor(Handle));
#else
					const uint64_t Value = 1;
					while (::write(terminal::to_descriptor(Handle), &Value, sizeof(Value)) < 0)
					{
						// An overflow, i.e. it is already set
						if (errno == EAGAIN)
							break;

						if (errno != EINTR)
							throw_errno("write");
					}
#endif
				}

				return false;
			}

			return true;
		}

		using wait_clock = std::chrono::steady_clock;

		static std::optional<wait_clock::time_point> get_wait_end(std::optional<std::chrono::milliseconds> const Timeout)
		{
			return Timeout? std::optional(wait_clock::now() + *Timeout) : std::nullopt;
		}

		static int get_poll_timeout(std::optional<wait_clock::time_point> const End)
		{
			return End?
				static_cast<int>(std::clamp<long long>(std::chrono::ceil<std::chrono::milliseconds>(*End - wait_clock::now()).count(), 0, std::numeric_limits<int>::max())) :
				-1;
		}

		static std::vector<pollfd> make_poll(std::span<HANDLE const> const Handles)
		{
			std::vector<pollfd> Poll;
			Poll.reserve(Handles.size());
			std::ranges::transform(Handles, std::back_inserter(Poll), [](HANDLE const Handle)
			{
				return pollfd{ terminal::to_descriptor(Handle), POLLIN, 0 };
			});
			return Poll;
		}

		[[nodiscard]]
		static bool multi_wait_all(std::span<HANDLE const> const Handles, std::optional<std::chrono::milliseconds> const Timeout = {})
		{
			assert(!Handles.empty());

			// Same as in Windows. Besides, an automatic event cannot be acquired twice.
			for (const auto i: std::views::iota(0uz, Handles.size()))
			{
				if (std::ranges::count(Handles.first(i), Handles[i]))
				{
					errno = EINVAL;
					throw_errno("wait_all");
				}
			}

			const auto End = get_wait_end(Timeout);
			auto Poll = make_poll(Handles);

			for (;;)
			{
				// It is not enough that each of them was signaled at some point, they should be signaled at the same time
				if (::poll(Poll.data(), Poll.size(), 0) < 0)
				{
					if (errno == EINTR)
						continue;

					throw_errno("poll");
				}

				if (std::ranges::any_of(Poll, [](pollfd const& i){ return (i.revents & POLLNVAL) != 0; }))
				{
					errno = EBADF;
					throw_errno("poll");
				}

				const auto AllReady = std::ranges::all_of(Poll, [](pollfd const& i){ return i.revents != 0; });
				if (AllReady && acquire_all(Handles))
					return true;

				if (End && wait_clock::now() >= *End)
					return false;

				// Another thread was faster, there is nothing to wait for until we know what it has taken
				if (AllReady)
					continue;

				// Wait only for the rest, the ready ones would wake us up immediately. Negative descriptors are ignored.
				auto Pending = Poll;
				for (auto& i: Pending)
				{
					if (i.revents)
						i.fd = -1;
				}

				if (::poll(Pending.data(), Pending.size(), get_poll_timeout(End)) < 0 && errno != EINTR)
					throw_errno("poll");
			}
		}

		// Not for the console input: if there are some bytes, it does not mean that there is a record. See console::WaitForInput.
		[[nodiscard]]
		static std::optional<size_t> multi_wait(std::span<HANDLE const> const Handles, std::optional<std::chrono::milliseconds> const Timeout = {})
		{
			assert(!Handles.empty());

			const auto End = get_wait_end(Timeout);
			auto Poll = make_poll(Handles);

			for (;;)
			{
				const auto Result = ::poll(Poll.data(), Poll.size(), get_poll_timeout(End));

				if (Result < 0 && errno != EINTR)
					throw_errno("poll");

				if (Result > 0)
				{
					for (const auto i: std::views::iota(0uz, Poll.size()))
					{
						if (Poll[i].revents & POLLNVAL)
						{
							errno = EBADF;
							throw_errno("poll");
						}

						if (Poll[i].revents && acquire(Handles[i]))
							return i;
					}
				}

				if (End && wait_clock::now() >= *End)
					return {};
			}
		}

		static bool single_wait(HANDLE const Handle, std::optional<std::chrono::milliseconds> const Timeout = {})
		{
			return multi_wait({ &Handle, 1 }, Timeout).has_value();
		}
#endif

		void handle_implementation::wait(HANDLE const Handle)
		{
			(void)single_wait(Handle);
		}

		bool handle_implementation::is_signaled(HANDLE const Handle, std::chrono::milliseconds const Timeout)
		{
			return single_wait(Handle, Timeout);
		}

		size_t handle_implementation::wait_any(span<HANDLE const> const Handles)
		{
#ifdef _WIN32
			return *multi_wait(Handles, false);
#else
			return *multi_wait(Handles);
#endif
		}

		std::optional<size_t> handle_implementation::wait_any(std::chrono::milliseconds const Timeout, span<HANDLE const> const Handles)
		{
#ifdef _WIN32
			return multi_wait(Handles, false, Timeout);
#else
			return multi_wait(Handles, Timeout);
#endif
		}

		bool handle_implementation::wait_all(std::chrono::milliseconds const Timeout, span<HANDLE const> const Handles)
		{
#ifdef _WIN32
			return multi_wait(Handles, true, Timeout).has_value();
#else
			return multi_wait_all(Handles, Timeout);
#endif
		}

		void handle_implementation::wait_all(span<HANDLE const> const Handles)
		{
#ifdef _WIN32
			(void)multi_wait(Handles, true);
#else
			(void)multi_wait_all(Handles);
#endif
		}

		HANDLE handle_implementation::normalise(HANDLE const Handle)
		{
			return Handle == INVALID_HANDLE_VALUE? nullptr : Handle;
		}

#ifdef __APPLE__
		// A power assertion is not a descriptor, but it needs the same ownership, see inhibit_sleep.
		// Its id takes the lower 32 bits. The next bit is automatic_flag.
		static constexpr auto power_assertion_flag = automatic_flag << 1;
		static_assert(sizeof(IOPMAssertionID) == 4);

		static HANDLE make_power_assertion(IOPMAssertionID const Id)
		{
			return std::bit_cast<HANDLE>(power_assertion_flag | static_cast<intptr_t>(Id));
		}

		static bool is_power_assertion(HANDLE const Handle)
		{
			return (std::bit_cast<intptr_t>(Handle) & power_assertion_flag) != 0;
		}

		static IOPMAssertionID to_power_assertion(HANDLE const Handle)
		{
			return static_cast<IOPMAssertionID>(std::bit_cast<uintptr_t>(Handle));
		}
#endif

		void handle_closer::operator()(HANDLE Handle) const noexcept
		{
#ifdef _WIN32
			if (!CloseHandle(Handle))
				LOGERROR(L"CloseHandle(): {}"sv, last_error());
#else
#ifdef __APPLE__
			if (is_power_assertion(Handle))
			{
				IOPMAssertionRelease(to_power_assertion(Handle));
				return;
			}
#endif
			::close(terminal::to_descriptor(Handle));
#endif
		}

#ifdef _WIN32
		void nt_handle_closer::operator()(HANDLE Handle) const noexcept
		{
			if (const auto Status = os::imports.NtClose(Handle); !NT_SUCCESS(Status))
				LOGERROR(L"NtClose(): {}"sv, Status);
		}

		void printer_handle_closer::operator()(HANDLE Handle) const noexcept
		{
			if (!ClosePrinter(Handle))
				LOGERROR(L"ClosePrinter(): {}"sv, last_error());
		}
#endif
	}

#ifdef _WIN32
	void set_error_mode(unsigned Mask)
	{
		// TODO: Use GetErrorMode
		SetErrorMode(SetErrorMode(Mask) | Mask);
	}

	void unset_error_mode(unsigned Mask)
	{
		// TODO: Use GetErrorMode
		SetErrorMode(SetErrorMode(0) & ~Mask);
	}

	void set_preferred_error_mode()
	{
		set_error_mode(
			SEM_FAILCRITICALERRORS |
			SEM_NOOPENFILEERRORBOX |
			SEM_NOALIGNMENTFAULTEXCEPT |
			SEM_NOGPFAULTERRORBOX
		);
	}

constexpr struct
{
	size_t
		LastError,
		LastStatus;
}
teb_offsets
{
#ifdef _WIN64
	0x68,
	0x1250,
#else
	0x34,
	0x0BF4,
#endif
};

NTSTATUS get_last_nt_status(void const* Teb)
{
	return view_as<NTSTATUS>(Teb, teb_offsets.LastStatus);
}

DWORD get_last_error(void const* const Teb)
{
	return view_as<DWORD>(Teb, teb_offsets.LastError);
}

NTSTATUS get_last_nt_status()
{
	if (imports.RtlGetLastNtStatus)
		return imports.RtlGetLastNtStatus();

WARNING_PUSH()
WARNING_DISABLE_GCC("-Warray-bounds")
	const auto Teb = NtCurrentTeb();
WARNING_POP()

	return get_last_nt_status(Teb);
}

void set_last_nt_status(NTSTATUS const Status)
{
	if (imports.RtlNtStatusToDosError)
		imports.RtlNtStatusToDosError(Status);
}

void set_last_error_from_ntstatus(NTSTATUS const Status)
{
	if (imports.RtlNtStatusToDosError)
		SetLastError(imports.RtlNtStatusToDosError(Status));
}
#endif

static string postprocess_error_string(unsigned const ErrorCode, string&& Str)
{
	std::ranges::replace_if(Str, IsEol, L' ');
	inplace::trim_right(Str);
	return far::format(L"0x{:0>8X} - {}"sv, ErrorCode, Str.empty() ? L"Unknown error"sv : Str);
}

#ifdef _WIN32
struct format_message_error_context
{
	bool Nt;
	unsigned ErrorCode;
};

static string errors_to_string_impl(DWORD const Win32Error, NTSTATUS const NtError, format_message_error_context const* Context = {})
{
	const auto ErrWin32Str = Context && !Context->Nt && static_cast<DWORD>(Context->ErrorCode)    == Win32Error;
	const auto ErrNtStr    = Context &&  Context->Nt && static_cast<NTSTATUS>(Context->ErrorCode) == NtError;

	const auto StrWin32Error = Win32Error? far::format(L"LastError: {}"sv, ErrWin32Str? postprocess_error_string(Win32Error, L"Unknown error"s) : format_error(Win32Error)) : L""s;
	const auto StrNtError    = NtError?    far::format(L"NTSTATUS: {}"sv,  ErrNtStr?    postprocess_error_string(NtError,    L"Unknown error"s) : format_ntstatus(NtError)) : L""s;

	string_view const Errors[]
	{
		StrWin32Error,
		StrNtError,
	};

	return join(L", "sv, Errors | std::views::filter([](string_view const Str) { return !Str.empty(); }));
}

static string format_error_impl(unsigned const ErrorCode, bool const Nt)
{
	SCOPED_ACTION(os::last_error_guard);

	memory::local::ptr<wchar_t> Buffer;
	const size_t Size = FormatMessage(
			(Nt? FORMAT_MESSAGE_FROM_HMODULE : FORMAT_MESSAGE_FROM_SYSTEM) |
			FORMAT_MESSAGE_ALLOCATE_BUFFER |
			FORMAT_MESSAGE_IGNORE_INSERTS |
			FORMAT_MESSAGE_MAX_WIDTH_MASK,
		(Nt? GetModuleHandle(L"ntdll.dll") : nullptr),
		ErrorCode,
		0,
		std::bit_cast<wchar_t*>(&std::out_ptr(Buffer)),
		0,
		nullptr);

	if (!Size)
	{
		// MS f-d it up: a bunch of errors are defined in SetupAPI.h as 0xE000XXXX with the usual ERROR_ prefix, but FormatMessage knows nothing about them.
		// The same errors are also defined as HRESULT in winerror.h as 0x800FXXXX and FormatMessage knows about those.
		// The code below basically turns errors like ERROR_INVALID_REG_PROPERTY into SPAPI_E_INVALID_REG_PROPERTY.
		if (const auto SPAPI_E_Mask = APPLICATION_ERROR_MASK | ERROR_SEVERITY_ERROR; !Nt && flags::check_all(ErrorCode, SPAPI_E_Mask))
			if (const auto Code = ErrorCode & ~SPAPI_E_Mask; Code <= 0xFFFF)
				return format_error_impl(MAKE_HRESULT(SEVERITY_ERROR, FACILITY_SETUPAPI, Code), false);

		// Do not use error_state::to_string here, it will call this function again and might cause a recursion
		const auto LastError = last_error();
		format_message_error_context const Context{ Nt, ErrorCode };
		const auto ErrorStr = errors_to_string_impl(LastError.Win32Error, LastError.NtError, &Context);

		LOGERROR(L"FormatMessage<{}>(0x{:08X}): Error: {{{}}} ({})"sv, Nt? L"NT"sv : L"Win32"sv, ErrorCode, ErrorStr, source_location_to_string(LastError.Location));
		return {};
	}

	string Result(Buffer.get(), Size);
	std::ranges::replace_if(Result, IsEol, L' ');
	inplace::trim_right(Result);

	return Result;
}
#endif

[[nodiscard]]
string format_errno(int const ErrorCode)
{
#ifdef _WIN32
	return postprocess_error_string(ErrorCode, _wcserror(ErrorCode));
#else
	return postprocess_error_string(ErrorCode, fs::from_native(strerror(ErrorCode)));
#endif
}

string format_error(DWORD const ErrorCode)
{
#ifndef _WIN32
	// See last_error
	return format_errno(static_cast<int>(ErrorCode));
#else
	return postprocess_error_string(
		ErrorCode,
		ErrorCode & FACILITY_NT_BIT? // HRESULT_FROM_NT
			format_ntstatus(ErrorCode & ~FACILITY_NT_BIT) :
			format_error_impl(ErrorCode, false)
	);
#endif
}

#ifdef _WIN32
string format_ntstatus(NTSTATUS const Status)
{
	return postprocess_error_string(
		Status,
		(Status & 0x0FFF0000) >> 16 == FACILITY_WIN32? // NTSTATUS_FROM_WIN32
		format_error(Status & 0xFFFF) :
		format_error_impl(Status, true)
	);
}
#endif

last_error_guard::last_error_guard():
	m_Error(last_error())
{
}

last_error_guard::~last_error_guard()
{
	if (!m_Restore)
		return;

#ifdef _WIN32
	SetLastError(m_Error.Win32Error);
	set_last_nt_status(m_Error.NtError);
#else
	errno = static_cast<int>(m_Error.Win32Error);
#endif
}

error_state const& last_error_guard::get() const
{
	return m_Error;
}

void last_error_guard::dismiss()
{
	m_Restore = false;
}

string error_state::Win32ErrorStr() const
{
	return format_error(Win32Error);
}

#ifdef _WIN32
string error_state::NtErrorStr() const
{
	return format_ntstatus(NtError);
}
#endif

string error_state::to_string_base() const
{
#ifdef _WIN32
	return errors_to_string_impl(Win32Error, NtError);
#else
	return Win32Error? far::format(L"errno: {}"sv, Win32ErrorStr()) : L""s;
#endif
}

string error_state::to_string() const
{
	return Location.file_name()?
		far::format(L"Error: {{{}}} ({})"sv, to_string_base(), source_location_to_string(Location)) :
		far::format(L"Error: {{{}}}"sv, to_string_base());
}

error_state last_error(source_location const& Location)
{
#ifdef _WIN32
	return
	{
		GetLastError(),
		get_last_nt_status(),
		Location
	};
#else
	// The system has only one error code, and this is where the system error code is expected
	return
	{
		.Win32Error = static_cast<DWORD>(errno),
		.Location = Location
	};
#endif
}

#ifndef _WIN32
#ifdef __APPLE__
handle inhibit_sleep()
{
	SCOPED_ACTION(last_error_guard);

	// Only the automatic sleep: an application cannot block the explicit one.
	// The display is still allowed to sleep. The system releases the assertion if the process dies.
	IOPMAssertionID Id = kIOPMNullAssertionID;
	const auto Result = IOPMAssertionCreateWithName(
		kIOPMAssertPreventUserIdleSystemSleep,
		kIOPMAssertionLevelOn,
		CFSTR("Far Manager: an operation is in progress"),
		&Id
	);

	if (Result != kIOReturnSuccess || Id == kIOPMNullAssertionID)
		return {};

	return handle(detail::make_power_assertion(Id));
}
#else
namespace
{
	struct bus_closer
	{
		void operator()(sd_bus* const Bus) const noexcept
		{
			sd_bus_close_unref(Bus);
		}
	};

	struct bus_message_closer
	{
		void operator()(sd_bus_message* const Message) const noexcept
		{
			sd_bus_message_unref(Message);
		}
	};

	using bus_ptr = std::unique_ptr<sd_bus, bus_closer>;
	using bus_message_ptr = std::unique_ptr<sd_bus_message, bus_message_closer>;
}

// Returns a duplicate of the descriptor from logind: the original one belongs to the reply.
// The lock is released when both are closed.
static handle inhibit(sd_bus* const Bus, const char* const What, bool& IsDenied)
{
	sd_bus_error Error{};
	SCOPE_EXIT{ sd_bus_error_free(&Error); };

	sd_bus_message* ReplyPtr{};
	const auto Result = sd_bus_call_method(
		Bus,
		"org.freedesktop.login1",
		"/org/freedesktop/login1",
		"org.freedesktop.login1.Manager",
		"Inhibit",
		&Error,
		&ReplyPtr,
		"ssss",
		What,
		"Far Manager",
		"An operation is in progress",
		"block"
	);

	const bus_message_ptr Reply(ReplyPtr);

	if (Result < 0)
	{
		IsDenied =
			sd_bus_error_has_name(&Error, SD_BUS_ERROR_ACCESS_DENIED) ||
			sd_bus_error_has_name(&Error, SD_BUS_ERROR_INTERACTIVE_AUTHORIZATION_REQUIRED);

		return {};
	}

	// 0 means that there is nothing to read, and Descriptor is not set
	int Descriptor = -1;
	if (sd_bus_message_read(Reply.get(), "h", &Descriptor) <= 0)
		return {};

	// Not 0, 1 or 2, even if they are free
	const auto Duplicate = fcntl(Descriptor, F_DUPFD_CLOEXEC, 3);
	return Duplicate < 0? handle{} : handle(terminal::to_handle(Duplicate));
}

static handle inhibit_sleep(sd_bus* const Bus)
{
	// If logind does not respond, the operation itself is more important
	if (sd_bus_set_method_call_timeout(Bus, std::chrono::microseconds(1s).count()) < 0)
		return {};

	auto IsDenied = false;
	if (auto Result = inhibit(Bus, "sleep:idle", IsDenied); Result || !IsDenied)
		return Result;

	// By default remote users are not allowed to block the explicit sleep, but still can block the automatic one
	return inhibit(Bus, "idle", IsDenied);
}

handle inhibit_sleep()
{
	SCOPED_ACTION(last_error_guard);

	sd_bus* BusPtr{};
	if (sd_bus_open_system(&BusPtr) < 0)
		return {};

	const bus_ptr Bus(BusPtr);
	return inhibit_sleep(Bus.get());
}
#endif

static std::optional<string> read_profile(string_view const FileName)
{
	const auto Name = fs::to_native(FileName);
	if (Name.empty())
		return {};

	// O_NONBLOCK: do not wait for the other side if it is a FIFO
	const fs::detail::file_descriptor File(open(Name.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK));
	if (!File)
		return {};

	struct stat Status;
	if (fstat(File.native_handle(), &Status) == -1 || !S_ISREG(Status.st_mode))
		return {};

	std::string Data;

	for (;;)
	{
		char Buffer[4096];
		const auto Size = read(File.native_handle(), Buffer, std::size(Buffer));
		if (!Size)
			break;

		if (Size == -1)
		{
			if (errno == EINTR)
				continue;

			return {};
		}

		Data.append(Buffer, Size);
	}

	std::string_view View = Data;

	// The only Unicode format that Windows supports here
	if (View.starts_with("\xFF\xFE"sv))
		return encoding::get_chars(CP_UTF16LE, View.substr(2));

	if (View.starts_with("\xEF\xBB\xBF"sv))
		View.remove_prefix(3);

	// The values can be paths, which are not necessarily valid UTF-8
	return fs::from_native(View);
}

// The same rules as in Windows: the case is ignored, the first section and the first key win,
// spaces around the key and the value and one pair of quotes around the value are removed.
// A comment is a line that starts with ';'. If the file cannot be read, it is the default value.
string GetPrivateProfileString(string_view const AppName, string_view const KeyName, string_view const Default, string_view const FileName)
{
	SCOPED_ACTION(last_error_guard);

	const auto Data = read_profile(FileName);
	if (!Data)
		return string(Default);

	auto InSection = false;

	for (string_view Rest = *Data; !Rest.empty();)
	{
		const auto LineEnd = Rest.find(L'\n');
		const auto Line = trim(Rest.substr(0, LineEnd));
		Rest.remove_prefix(LineEnd == Rest.npos? Rest.size() : LineEnd + 1);

		if (Line.empty() || Line.front() == L';')
			continue;

		if (Line.front() == L'[')
		{
			if (const auto SectionEnd = Line.rfind(L']'); SectionEnd != Line.npos)
			{
				if (InSection)
					break;

				InSection = equal_icase(Line.substr(1, SectionEnd - 1), AppName);
				continue;
			}
		}

		if (!InSection)
			continue;

		const auto Separator = Line.find(L'=');
		if (Separator == Line.npos || !equal_icase(trim(Line.substr(0, Separator)), KeyName))
			continue;

		auto Value = trim(Line.substr(Separator + 1));
		if (Value.size() > 1 && Value.front() == Value.back() && any_of(Value.front(), L'"', L'\''))
			Value = Value.substr(1, Value.size() - 2);

		return string(Value);
	}

	return string(Default);
}

// The decimal number at the beginning. If the value is missing or empty, it is the default one, if it is not a number - 0.
int GetPrivateProfileInt(string_view const AppName, string_view const KeyName, int const Default, string_view const FileName)
{
	const auto Str = GetPrivateProfileString(AppName, KeyName, {}, FileName);
	if (Str.empty())
		return Default;

	auto Number = trim(string_view(Str));
	if (Number.starts_with(L'+'))
		Number.remove_prefix(1);

	int Value;
	return from_string(Number, Value)? Value : 0;
}
#endif

#ifdef _WIN32

bool WNetGetConnection(const string_view LocalName, string &RemoteName)
{
	auto Buffer = os::buffer<wchar_t>();
	// MSDN says that call can fail with ERROR_NOT_CONNECTED or ERROR_CONNECTION_UNAVAIL if calling application
	// is running in a different logon session than the application that made the connection.
	// However, it may fail with ERROR_NOT_CONNECTED for non-network too, in this case Buffer will not be initialised.
	// Deliberately initialised with an empty string to fix that.
	Buffer[0] = {};
	auto Size = static_cast<DWORD>(Buffer.size());
	const null_terminated C_LocalName(LocalName);
	auto Result = ::WNetGetConnection(C_LocalName.c_str(), Buffer.data(), &Size);

	while (Result == ERROR_MORE_DATA)
	{
		Buffer.reset(Size);
		Result = ::WNetGetConnection(C_LocalName.c_str(), Buffer.data(), &Size);
	}

	const auto IsReceived = [](int Code) { return Code == NO_ERROR || Code == ERROR_NOT_CONNECTED || Code == ERROR_CONNECTION_UNAVAIL; };

	if (IsReceived(Result) && *Buffer)
	{
		// Size isn't updated if the buffer is large enough
		RemoteName = Buffer.data();
		return true;
	}

	return false;
}

bool get_locale_value(LCID const LcId, LCTYPE const Id, string& Value)
{
	last_error_guard ErrorGuard;
	SetLastError(ERROR_SUCCESS);

	if (detail::ApiDynamicErrorBasedStringReceiver(ERROR_INSUFFICIENT_BUFFER, Value, [&](std::span<wchar_t> Buffer)
	{
		const auto ReturnedSize = GetLocaleInfo(LcId, Id, Buffer.data(), static_cast<int>(Buffer.size()));
		return ReturnedSize? ReturnedSize - 1 : 0;
	}))
	{
		return true;
	}

	// An empty string returned
	if (GetLastError() == ERROR_SUCCESS)
	{
		Value.clear();
		return true;
	}

	// Something went wrong, it's better to leave the last error as is
	ErrorGuard.dismiss();
	return false;
}

bool get_locale_value(LCID const LcId, LCTYPE const Id, int& Value)
{
	return GetLocaleInfo(LcId, Id | LOCALE_RETURN_NUMBER, std::bit_cast<wchar_t*>(&Value), sizeof(Value) / sizeof(wchar_t)) != 0;
}

string GetPrivateProfileString(string_view const AppName, string_view const KeyName, string_view const Default, string_view const FileName)
{
	string Value;

	if (!detail::ApiDynamicStringReceiver(Value, [&](std::span<wchar_t> const Buffer)
	{
		const auto Size = ::GetPrivateProfileString(null_terminated(AppName).c_str(), null_terminated(KeyName).c_str(), null_terminated(Default).c_str(), Buffer.data(), static_cast<DWORD>(Buffer.size()), null_terminated(FileName).c_str());
		return Size == Buffer.size() - 1? Buffer.size() * 2 : Size;
	}))
		return {};

	// If the system is in UTF-8 mode it's either already good or broken beyond repair
	if (encoding::codepage::is_system_utf8())
		return Value;

	// GetPrivateProfileStringW doesn't work with UTF-8 and interprets it as ANSI.
	// We try to re-convert if possible.

	const auto AnsiBytes = encoding::ansi::get_bytes(Value);

	if (encoding::ansi::get_chars(AnsiBytes) != Value)
		return Value;

	if (const auto IsUtf8 = encoding::is_valid_utf8(AnsiBytes, false); IsUtf8 != encoding::is_utf8::yes)
		return Value;

	return encoding::utf8::get_chars(AnsiBytes);
}

bool GetWindowText(HWND Hwnd, string& Text)
{
	// GetWindowText[Length] might return 0 not only in case of failure, but also when the window title is empty.
	// To recognise this, we set LastError to ERROR_SUCCESS manually and check it after the call,
	// which doesn't change it upon success.
	last_error_guard ErrorGuard;
	SetLastError(ERROR_SUCCESS);

	if (detail::ApiDynamicStringReceiver(Text, [&](std::span<wchar_t> Buffer)
	{
		const size_t Length = ::GetWindowTextLength(Hwnd);

		if (!Length)
			return Length;

		if (Length + 1 > Buffer.size())
			return Length + 1;

		return static_cast<size_t>(::GetWindowText(Hwnd, Buffer.data(), static_cast<int>(Buffer.size())));
	}))
	{
		return true;
	}

	if (GetLastError() == ERROR_SUCCESS)
	{
		Text.clear();
		return true;
	}

	// Something went wrong, it's better to leave the last error as is
	ErrorGuard.dismiss();
	return false;
}

#ifndef _WIN64
bool IsWow64Process()
{
	static const auto Wow64Process = []
	{
		if (!imports.IsWow64Process)
			return false;

		BOOL Value = FALSE;
		if (!imports.IsWow64Process(GetCurrentProcess(), &Value))
			return false;

		return Value != FALSE;
	}();
	return Wow64Process;
}
#endif

bool GetDefaultPrinter(string& Printer)
{
	return detail::ApiDynamicStringReceiver(Printer, [&](std::span<wchar_t> Buffer)
	{
		auto Size = static_cast<DWORD>(Buffer.size());
		if (::GetDefaultPrinter(Buffer.data(), &Size))
			return Size - 1;

		return GetLastError() == ERROR_INSUFFICIENT_BUFFER? Size : 0;
	});
}

bool GetComputerName(string& Name)
{
	wchar_t Buffer[MAX_COMPUTERNAME_LENGTH + 1];
	auto Size = static_cast<DWORD>(std::size(Buffer));
	if (!::GetComputerName(Buffer, &Size))
		return false;

	Name.assign(Buffer, Size);
	return true;
}

bool GetComputerNameEx(COMPUTER_NAME_FORMAT NameFormat, string& Name)
{
	return detail::ApiDynamicStringReceiver(Name, [&](std::span<wchar_t> Buffer)
	{
		auto Size = static_cast<DWORD>(Buffer.size());
		if (!::GetComputerNameEx(NameFormat, Buffer.data(), &Size) && GetLastError() != ERROR_MORE_DATA)
			return 0ul;
		return Size;
	});
}

bool GetUserName(string& Name)
{
	wchar_t Buffer[UNLEN + 1];
	auto Size = static_cast<DWORD>(std::size(Buffer));
	if (!::GetUserName(Buffer, &Size))
		return false;

	Name.assign(Buffer, Size - 1);
	return true;
}

bool GetUserNameEx(EXTENDED_NAME_FORMAT NameFormat, string& Name)
{
	return detail::ApiDynamicStringReceiver(Name, [&](std::span<wchar_t> Buffer)
	{
		auto Size = static_cast<DWORD>(Buffer.size());
		if (!::GetUserNameEx(NameFormat, Buffer.data(), &Size) && GetLastError() != ERROR_MORE_DATA)
			return 0ul;
		return Size;
	});
}

handle OpenCurrentThread()
{
	HANDLE Handle;
	return handle(DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &Handle, 0, FALSE, DUPLICATE_SAME_ACCESS)? Handle : nullptr);
}

handle OpenConsoleInputBuffer()
{
	return handle(fs::low::create_file(L"CONIN$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr));
}

handle OpenConsoleActiveScreenBuffer()
{
	return handle(fs::low::create_file(L"CONOUT$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr));
}

HKL make_hkl(int32_t const Layout)
{
	// For an unknown reason HKLs must be promoted as signed integers on x64:
	// 0x1NNNNNNN -> 0x000000001NNNNNNN
	// 0xFNNNNNNN -> 0xFFFFFFFFFNNNNNNN
	return std::bit_cast<HKL>(static_cast<intptr_t>(extract_integer<WORD, 1>(Layout)? Layout : make_integer<int32_t, uint16_t>(Layout, Layout)));
}

HKL make_hkl(string_view const LayoutStr)
{
	if (uint32_t Layout; from_string(LayoutStr, Layout, nullptr, 16) && Layout)
	{
		return make_hkl(Layout);
	}

	return {};
}

static auto get_keyboard_layout_list_registry_ctf()
{
	std::vector<HKL> Result;

	const auto CtfSortOrderPath = L"SOFTWARE\\Microsoft\\CTF\\SortOrder"sv;

	struct language_item
	{
		size_t Index;
		uint32_t Id;
		string IdStr;
	};

	std::vector<language_item> Languages;

	const auto LanguageKey = os::reg::key::current_user.open(far::format(L"{}\\Language"sv, CtfSortOrderPath), KEY_QUERY_VALUE);
	if (!LanguageKey)
		return Result;

	for (const auto& IndexStr: LanguageKey->enum_values())
	{
		try
		{
			const auto Index = from_string<size_t>(IndexStr.name());
			const auto LanguageIdStr = IndexStr.get_string();
			const auto LanguageId = from_string<uint32_t>(LanguageIdStr, {}, 16);
			Languages.emplace_back(Index, LanguageId, LanguageIdStr);
		}
		catch (std::exception const& e)
		{
			LOGWARNING(L"{}"sv, e);
		}
	}

	std::ranges::sort(Languages, {}, & language_item::Index);

	struct layout_item
	{
		size_t Index;
		uint32_t Id;
	};

	std::vector<layout_item> Layouts;

	for (const auto& Language: Languages)
	{
		Layouts.clear();

		// GUID_TFCAT_TIP_KEYBOARD
		const auto LayoutsKey = os::reg::key::current_user.open(far::format(L"{}\\AssemblyItem\\0x{:08X}\\{{34745C63-B2F0-4784-8B67-5E12C8701A31}}"sv, CtfSortOrderPath, Language.Id), KEY_ENUMERATE_SUB_KEYS);
		if (!LayoutsKey)
			continue;

		for (const auto& IndexStr: LayoutsKey->enum_keys())
		{
			try
			{
				const auto Index = from_string<size_t>(IndexStr);
				const auto Layout = LayoutsKey->get_dword(IndexStr, L"KeyboardLayout"sv);

				// Seems to be IME
				if (!*Layout && !extract_integer<uint16_t, 1>(Language.Id))
					Layouts.emplace_back(Index, make_integer<uint32_t, uint16_t>(Language.Id, Language.Id));
				else
					Layouts.emplace_back(Index, *Layout);
			}
			catch (std::exception const& e)
			{
				LOGWARNING(L"{}"sv, e);
			}
		}

		std::ranges::sort(Layouts, {}, &layout_item::Index);
		const auto [First, Last] = std::ranges::unique(Layouts, {}, &layout_item::Id);
		Layouts.erase(First, Last);
		std::ranges::transform(Layouts, std::back_inserter(Result), [](layout_item const& i){ return os::make_hkl(i.Id); });
	}

	return Result;
}

static auto get_keyboard_layout_list_api()
{
	std::vector<HKL> Result;

	if (const auto LayoutNumber = GetKeyboardLayoutList(0, nullptr))
	{
		Result.resize(LayoutNumber);
		Result.resize(GetKeyboardLayoutList(LayoutNumber, Result.data())); // if less than expected
	}
	else
	{
		LOGWARNING(L"GetKeyboardLayoutList(): {}"sv, os::last_error());
	}

	return Result;
}

static auto get_keyboard_layout_list_registry_base()
{
	std::vector<HKL> Result;

	const auto PreloadKey = reg::key::current_user.open(L"Keyboard Layout\\Preload"sv, KEY_QUERY_VALUE);
	if (!PreloadKey)
		return Result;

	const auto SubstitutesKey = reg::key::current_user.open(L"Keyboard Layout\\Substitutes"sv, KEY_QUERY_VALUE);

	Result.reserve(10);

	for (const auto& i: PreloadKey->enum_values())
	{
		try
		{
			// Just to make sure we're not trying to parse some rubbish
			[[maybe_unused]] const auto PreloadNumber = from_string<int>(i.name());

			const auto PreloadStr = i.get_string();
			const auto Preload = from_string<uint32_t>(PreloadStr, {}, 16);
			const auto PrimaryLanguageId = extract_integer<uint16_t, 0>(Preload);

			std::optional<string> LayoutStr;

			if (SubstitutesKey)
				if (auto SubstitutedValueStr = SubstitutesKey->get_string(PreloadStr))
					LayoutStr = std::move(*SubstitutedValueStr);

			const auto LayoutValue = LayoutStr? from_string<uint32_t>(*LayoutStr, {}, 16) : Preload;

			const auto SecondaryLanguageId = extract_integer<uint16_t, 0>(LayoutValue);

			const string_view LayoutView = LayoutValue == Preload? PreloadStr : *LayoutStr;

			const auto LayoutIdStr = reg::key::local_machine.get_string(concat(L"SYSTEM\\CurrentControlSet\\Control\\Keyboard Layouts\\"sv, LayoutView), L"Layout Id"sv);
			const auto LayoutId = LayoutIdStr? from_string<int>(*LayoutIdStr, {}, 16) : 0;

			const auto FinalLayout = make_integer<uint32_t, uint16_t>(PrimaryLanguageId, LayoutId? (LayoutId & 0xfff) | 0xf000 : SecondaryLanguageId);

			Result.emplace_back(os::make_hkl(FinalLayout));
		}
		catch (std::exception const& e)
		{
			LOGWARNING(L"{}"sv, e);
		}
	}

	return Result;
}

static auto default_keyboard_layout()
{
	if (HKL DefaultLayout; SystemParametersInfo(SPI_GETDEFAULTINPUTLANG, 0, &DefaultLayout, 0))
		return DefaultLayout;

	return GetKeyboardLayout(0);
}

static auto keyboard_layout_list_hr(std::span<HKL const> const List)
{
	string Result;

	const auto is_ime     = [](HKL const i){ return (std::bit_cast<intptr_t>(i) & 0xF000'0000) == 0xE000'0000; };
	const auto is_special = [](HKL const i){ return (std::bit_cast<intptr_t>(i) & 0xF000'0000) == 0xF000'0000; };

	const auto LayoutsPath = L"SYSTEM\\CurrentControlSet\\Control\\Keyboard Layouts"sv;

	std::unordered_map<short, string> SpecialLayouts;

	if (std::ranges::any_of(List, is_special))
	{
		if (const auto LayoutsKey = reg::key::local_machine.open(LayoutsPath, KEY_ENUMERATE_SUB_KEYS))
		{
			for (const auto& Key: LayoutsKey->enum_keys())
			{
				const auto LayoutIdStr = reg::key::local_machine.get_string(concat(LayoutsPath, L'\\', Key), L"Layout Id"sv);
				if (!LayoutIdStr)
					continue;

				short LayoutId;
				if (!from_string(*LayoutIdStr, LayoutId, {}, 16))
					continue;

				SpecialLayouts.try_emplace(LayoutId, Key);
			}
		}
	}

	for (const auto& Layout: List)
	{
		const auto LayoutValue = static_cast<uint32_t>(std::bit_cast<intptr_t>(Layout));

		// https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-getkeyboardlayout
		// The low word contains a Language Identifier for the input language
		// and the high word contains a device handle to the physical layout of the keyboard.
		const auto InputLangugeId = extract_integer<uint16_t, 0>(LayoutValue);
		const auto LayoutHandle = extract_integer<uint16_t, 1>(LayoutValue);

		const auto LayoutKey =
			is_special(Layout)? SpecialLayouts[LayoutHandle & 0xFFF] :
			far::format(L"{:08X}"sv, is_ime(Layout)? LayoutValue : LayoutHandle);

		const auto Locale = MAKELCID(InputLangugeId, SORT_DEFAULT);

		string LanguageName;

		if (!get_locale_value(Locale, LOCALE_SENGLISHDISPLAYNAME, LanguageName)) // >= Windows 7
			if (!get_locale_value(Locale, LOCALE_SLOCALIZEDDISPLAYNAME, LanguageName)) // < Windows 7
				LanguageName = far::format(L"{:08X}"sv, Locale);

		const auto LayoutName = reg::key::local_machine.get_string(concat(LayoutsPath, L'\\', LayoutKey), L"Layout Text"sv);

		far::format_to(Result, L"\n{:08X} {} / {}"sv, LayoutValue, LanguageName, LayoutName? *LayoutName : LayoutKey);
	}

	return Result;
}

static std::vector<HKL> try_get_keyboard_list(function_ref<std::vector<HKL>()> Callable)
{
	try
	{
		return Callable();
	}
	catch (std::exception const& e)
	{
		LOGWARNING(L"{}"sv, e);
		return {};
	}
}

std::vector<HKL> get_keyboard_layout_list()
{
	auto Result = try_get_keyboard_list(get_keyboard_layout_list_registry_ctf);

	for (const auto& i: try_get_keyboard_list(get_keyboard_layout_list_api))
	{
		if (std::ranges::find(Result, i) == Result.end())
			Result.push_back(i);
	}

	for (const auto& i: try_get_keyboard_list(get_keyboard_layout_list_registry_base))
	{
		if (std::ranges::find(Result, i) == Result.end())
			Result.push_back(i);
	}

	// Only the CTF method returns layouts in the correct order.
	// We want to prioritise the default layout, because InitKeysArray uses the first match strategy,
	// and this is likely what the user expects.
	const auto DefaultLayout = default_keyboard_layout();

	if (const auto Iterator = std::ranges::find(Result, DefaultLayout); Iterator != Result.end())
		std::ranges::rotate(Result.begin(), Iterator, Iterator + 1);
	else
		Result.insert(Result.begin(), DefaultLayout);

	LOGINFO(L"Detected keyboard layouts:{}\n"sv, keyboard_layout_list_hr(Result));

	return Result;
}

int to_unicode(
	unsigned const VirtKey,
	unsigned const ScanCode,
	BYTE const* const KeyState,
	span<wchar_t> const Buffer,
	unsigned const Flags,
	HKL const Hkl)
{
	const auto Call = [&](unsigned const ExtraFlags = 0)
	{
		return ToUnicodeEx(VirtKey, ScanCode, KeyState, Buffer.data(), static_cast<int>(Buffer.size()), Flags | ExtraFlags, Hkl);
	};

	// https://docs.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-tounicodeex
	// If bit 2 is set, keyboard state is not changed (Windows 10, version 1607 and newer)
	static const auto FastPath = version::is_win10_1607_or_later();
	if (FastPath)
		return Call(2_bit);

	// http://www.siao2.com/2005/01/19/355870.aspx
	// You can keep calling ToUnicode with the same info until it is cleared out
	// and then call it one more time to put the state back where it was if you had never typed anything
	if (const auto Count = Call(); Count != 2 || Buffer[0] != Buffer[1])
		return Count;

	return Call();
}

bool is_dead_key(KEY_EVENT_RECORD const& Key, HKL const Layout)
{
	BYTE KeyState[256]{};
	KeyState[VK_CONTROL] = Key.dwControlKeyState & (LEFT_CTRL_PRESSED | RIGHT_CTRL_PRESSED)? 0b10000000 : 0;
	KeyState[VK_MENU] = Key.dwControlKeyState & (LEFT_ALT_PRESSED | RIGHT_ALT_PRESSED)? 0b10000000 : 0;
	KeyState[VK_SHIFT] = Key.dwControlKeyState & SHIFT_PRESSED? 0b10000000 : 0;
	KeyState[VK_CAPITAL] = Key.dwControlKeyState & CAPSLOCK_ON? 0b00000001 : 0;

	wchar_t Buffer[2];
	return to_unicode(Key.wVirtualKeyCode, Key.wVirtualScanCode, KeyState, Buffer, 0, Layout) < 0;
}

bool is_interactive_user_session()
{
	const auto WindowStation = GetProcessWindowStation();
	if (!WindowStation)
	{
		LOGWARNING(L"GetProcessWindowStation(): {}"sv, last_error());
		return false; // assume the worst
	}

	USEROBJECTFLAGS Flags;
	if (!GetUserObjectInformation(WindowStation, UOI_FLAGS, &Flags, sizeof(Flags), {}))
	{
		LOGWARNING(L"GetUserObjectInformation(): {}"sv, last_error());
		return false; // assume the worst
	}

	// An invisible window station suggests that we aren't interactive.
	return flags::check_one(Flags.dwFlags, WSF_VISIBLE);
}
#endif

namespace rtdl
	{
		void module::module_deleter::operator()(HMODULE Module) const
		{
#ifdef _WIN32
			if (!FreeLibrary(Module))
				LOGWARNING(L"FreeLibrary({}): {}"sv, static_cast<void const*>(Module), os::last_error());
#else
			dlclose(Module);
#endif
		}

		module::module(string_view const Name, bool const AlternativeLoad):
			m_name(Name),
			m_AlternativeLoad(AlternativeLoad)
		{
		}

		module::operator bool() const noexcept
		{
			return get_module(false) != nullptr;
		}

		const string& module::name() const
		{
			assert(!m_name.empty());
			return m_name;
		}

		HMODULE module::get_module(bool const Mandatory) const
		{
			assert(!m_name.empty());

			if (!m_module)
			{
#ifdef _WIN32
				LOGDEBUG(L"LoadLibraryEx({})"sv, m_name);
				m_module.emplace(LoadLibraryEx(m_name.c_str(), nullptr, 0));

				if (!*m_module && m_AlternativeLoad && IsAbsolutePath(m_name))
				{
					LOGDEBUG(L"LoadLibraryEx({}): {}"sv, m_name, os::last_error());
					LOGDEBUG(L"LoadLibraryEx({}, altered)"sv, m_name);
					m_module->reset(LoadLibraryEx(m_name.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH));
				}

				if (!*m_module)
					LOGWARNING(L"LoadLibraryEx({}): {}"sv, m_name, os::last_error());
#else
				// RTLD_NOW: if something is missing, it must be an error here, not a crash later.
				// RTLD_LOCAL: modules must not see the symbols of each other.
				// There is no alternative load: where to look for the dependencies is up to the library itself (RUNPATH).
				const auto NativeName = fs::to_native(m_name);
#ifdef __APPLE__
				// RTLD_FIRST: dlsym must not look in the dependencies, see get_proc_address
				constexpr auto Flags = RTLD_NOW | RTLD_LOCAL | RTLD_FIRST;
#else
				constexpr auto Flags = RTLD_NOW | RTLD_LOCAL;
#endif
				// An empty name is not an error for dlopen, it is the program itself
				m_module.emplace(NativeName.empty()? nullptr : static_cast<HMODULE>(dlopen(NativeName.c_str(), Flags)));

				if (!*m_module)
					m_LoadError = NativeName.empty()? L"Invalid file name"s : fs::from_native(dlerror());
#endif
			}

			if (!*m_module && Mandatory)
			{
#ifdef _WIN32
				throw far_fatal_exception(far::format(L"Error loading {}"sv, m_name));
#else
				// exception.cpp is not ported yet
				throw std::runtime_error("Error loading " + fs::to_native(m_name) + ": " + fs::to_native(m_LoadError));
#endif
			}

			return m_module->get();
		}

		FARPROC module::get_proc_address(const char* const Name) const
		{
			const auto& Module = get_module(true);
#ifdef _WIN32
			return ::GetProcAddress(Module, Name);
#else
			const auto Symbol = dlsym(Module, Name);
			if (!Symbol)
				return nullptr;

			// dlsym also looks in the dependencies of the module, GetProcAddress does not.
			// A function with the same name in some other library is not an export of this one.
#ifndef __APPLE__ // RTLD_FIRST does the same. Besides, libraries can re-export each other there, so the address can legitimately be in another one.
			link_map* ModuleMap;
			if (dlinfo(Module, RTLD_DI_LINKMAP, &ModuleMap) != 0)
				return nullptr;

			Dl_info Info;
			void* SymbolMap;
			if (!dladdr1(Symbol, &Info, &SymbolMap, RTLD_DL_LINKMAP) || SymbolMap != ModuleMap)
				return nullptr;
#endif

			return std::bit_cast<FARPROC>(Symbol);
#endif
		}

		opaque_function_pointer::opaque_function_pointer(const module& Module, const char* Name):
			m_Module(&Module),
			m_Name(Name)
		{}

		opaque_function_pointer::operator bool() const noexcept
		{
			return get_pointer(false) != nullptr;
		}

		void* opaque_function_pointer::get_pointer(bool const Mandatory) const
		{
			if (!m_Pointer)
				m_Pointer = *m_Module? m_Module->GetProcAddress<void*>(m_Name) : nullptr;

			if (const auto Pointer = *m_Pointer; Pointer || !Mandatory)
				return Pointer;

#ifdef _WIN32
			throw far_fatal_exception(far::format(L"{}!{} is missing"sv, m_Module->name(), encoding::ascii::get_chars(m_Name)));
#else
			// exception.cpp is not ported yet
			throw std::runtime_error(fs::to_native(m_Module->name()) + '!' + m_Name + " is missing");
#endif
		}

#ifndef _WIN32
		namespace
		{
#ifdef __APPLE__
			class macho_error: public std::runtime_error
			{
			public:
				using std::runtime_error::runtime_error;
			};

			[[noreturn]]
			void throw_damaged()
			{
				throw macho_error("the file is damaged");
			}

			// A part of a file. Not a mapping: if somebody truncates the file, it must be an error, not SIGBUS
			class macho_slice
			{
			public:
				macho_slice(int const Descriptor, uint64_t const Offset, uint64_t const Size):
					m_Descriptor(Descriptor),
					m_Offset(Offset),
					m_Size(Size)
				{
				}

				[[nodiscard]]
				bool contains(uint64_t const Offset, uint64_t const Size) const
				{
					return Offset <= m_Size && Size <= m_Size - Offset;
				}

				[[nodiscard]]
				macho_slice slice(uint64_t const Offset, uint64_t const Size) const
				{
					if (!contains(Offset, Size))
						throw_damaged();

					return { m_Descriptor, m_Offset + Offset, Size };
				}

				void read_to(uint64_t Offset, std::span<std::byte> Buffer) const
				{
					if (!contains(Offset, Buffer.size()))
						throw_damaged();

					while (!Buffer.empty())
					{
						const auto Size = pread(m_Descriptor, Buffer.data(), Buffer.size(), static_cast<off_t>(m_Offset + Offset));

						if (Size < 0)
						{
							if (errno == EINTR)
								continue;

							throw macho_error(strerror(errno));
						}

						if (!Size)
							throw_damaged();

						Buffer = Buffer.subspan(static_cast<size_t>(Size));
						Offset += static_cast<uint64_t>(Size);
					}
				}

				template<typename type>
				[[nodiscard]]
				type read_as(uint64_t const Offset) const
				{
					type Value;
					read_to(Offset, std::as_writable_bytes(std::span(&Value, 1)));
					return Value;
				}

				[[nodiscard]]
				std::vector<std::byte> read(uint64_t const Offset, uint64_t const Size) const
				{
					// Before the allocation
					if (!contains(Offset, Size))
						throw_damaged();

					std::vector<std::byte> Data(Size);
					read_to(Offset, Data);
					return Data;
				}

			private:
				int m_Descriptor;
				uint64_t m_Offset;
				uint64_t m_Size;
			};

			// The load commands are not necessarily aligned
			template<typename type>
			type macho_copy_as(std::span<std::byte const> const Data, size_t const Offset = 0)
			{
				if (Offset > Data.size() || sizeof(type) > Data.size() - Offset)
					throw_damaged();

				type Value;
				std::memcpy(&Value, Data.data() + Offset, sizeof(Value));
				return Value;
			}

			bool is_compatible_cpu(cpu_type_t const Type, cpu_subtype_t const Subtype)
			{
				if (Type != _mh_execute_header.cputype)
					return false;

				if (Type != CPU_TYPE_ARM64)
					return true;

				// arm64e has a different ABI
				const auto is_arm64e = [](cpu_subtype_t const Value)
				{
					return (static_cast<uint32_t>(Value) & ~static_cast<uint32_t>(CPU_SUBTYPE_MASK)) == static_cast<uint32_t>(CPU_SUBTYPE_ARM64E);
				};

				return is_arm64e(Subtype) == is_arm64e(_mh_execute_header.cpusubtype);
			}

			template<typename arch_type>
			std::optional<macho_slice> find_macho_slice(macho_slice const& File, uint32_t const Count)
			{
				// Everything there is big-endian
				static_assert(std::endian::native == std::endian::little);

				for (const auto i: std::views::iota(uint32_t{}, Count))
				{
					const auto Arch = File.read_as<arch_type>(sizeof(fat_header) + uint64_t{ i } * sizeof(arch_type));
					if (is_compatible_cpu(std::byteswap(Arch.cputype), std::byteswap(Arch.cpusubtype)))
						return File.slice(std::byteswap(Arch.offset), std::byteswap(Arch.size));
				}

				return {};
			}

			struct macho_exports
			{
				struct range
				{
					uint64_t Begin, End;
				};

				std::vector<std::byte> Trie;
				// Relative to the header, same as the addresses in the trie
				std::vector<range> Code;
			};

			macho_exports read_macho_exports(macho_slice const& Object, mach_header_64 const& Header)
			{
				const auto Commands = Object.read(sizeof(Header), Header.sizeofcmds);
				std::span<std::byte const> Rest(Commands);

				macho_exports Result;
				uint64_t Base{};

				for (uint32_t i = 0; i != Header.ncmds; ++i)
				{
					const auto Info = macho_copy_as<load_command>(Rest);
					if (Info.cmdsize < sizeof(Info) || Info.cmdsize > Rest.size())
						throw_damaged();

					const auto Command = Rest.first(Info.cmdsize);
					Rest = Rest.subspan(Info.cmdsize);

					switch (Info.cmd)
					{
					case LC_SEGMENT_64:
						{
							const auto Segment = macho_copy_as<segment_command_64>(Command);

							// The last one ends where the file does, so this is also how we know that nothing is missing
							if (!Object.contains(Segment.fileoff, Segment.filesize))
								throw_damaged();

							// The one with the header
							if (!Segment.fileoff && Segment.filesize)
								Base = Segment.vmaddr;

							for (uint32_t Index = 0; Index != Segment.nsects; ++Index)
							{
								const auto Section = macho_copy_as<section_64>(Command, sizeof(Segment) + size_t{ Index } * sizeof(section_64));
								if (Section.flags & (S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS))
									Result.Code.push_back({ Section.addr, Section.addr + Section.size });
							}
						}
						break;

					case LC_DYLD_INFO:
					case LC_DYLD_INFO_ONLY:
						if (const auto DyldInfo = macho_copy_as<dyld_info_command>(Command); DyldInfo.export_size)
							Result.Trie = Object.read(DyldInfo.export_off, DyldInfo.export_size);
						break;

					case LC_DYLD_EXPORTS_TRIE:
						if (const auto TrieInfo = macho_copy_as<linkedit_data_command>(Command); TrieInfo.datasize)
							Result.Trie = Object.read(TrieInfo.dataoff, TrieInfo.datasize);
						break;

					default:
						break;
					}
				}

				for (auto& i: Result.Code)
				{
					i.Begin -= Base;
					i.End -= Base;
				}

				return Result;
			}

			class trie_reader
			{
			public:
				trie_reader(std::span<std::byte const> const Data, size_t const Position):
					m_Data(Data),
					m_Position(Position)
				{
				}

				void skip(uint64_t const Size)
				{
					if (Size > m_Data.size() - m_Position)
						throw_damaged();

					m_Position += Size;
				}

				uint8_t read_byte()
				{
					if (m_Position >= m_Data.size())
						throw_damaged();

					return std::to_integer<uint8_t>(m_Data[m_Position++]);
				}

				uint64_t read_uleb128()
				{
					uint64_t Value{};

					for (unsigned Shift = 0; Shift < 64; Shift += 7)
					{
						const auto Byte = read_byte();
						Value |= static_cast<uint64_t>(Byte & 0x7F) << Shift;
						if (!(Byte & 0x80))
							return Value;
					}

					throw_damaged();
				}

				std::string read_string()
				{
					std::string Value;
					while (const auto Byte = read_byte())
						Value += static_cast<char>(Byte);
					return Value;
				}

			private:
				std::span<std::byte const> m_Data;
				size_t m_Position;
			};

			// This is where dlsym looks. The ordinary symbol table can be stripped.
			bool enumerate_macho_exports(macho_exports const& Exports, function_ref<bool(std::string_view)> const Callback)
			{
				struct node
				{
					uint64_t Offset;
					std::string Name;
				};

				std::vector<node> Nodes;
				Nodes.push_back({});

				// It is supposed to be a tree. If it is not, do not walk in circles.
				std::vector<bool> Visited(Exports.Trie.size());

				while (!Nodes.empty())
				{
					const auto Node = std::move(Nodes.back());
					Nodes.pop_back();

					if (Node.Offset >= Visited.size() || Visited[Node.Offset])
						throw_damaged();

					Visited[Node.Offset] = true;

					trie_reader Reader(Exports.Trie, Node.Offset);

					if (const auto InfoSize = Reader.read_uleb128())
					{
						auto InfoReader = Reader;
						Reader.skip(InfoSize);

						const auto is_function = [&]
						{
							const auto Flags = InfoReader.read_uleb128();

							if ((Flags & EXPORT_SYMBOL_FLAGS_KIND_MASK) != EXPORT_SYMBOL_FLAGS_KIND_REGULAR)
								return false;

							// It is in another library, so there is no way to know what it is
							if (Flags & EXPORT_SYMBOL_FLAGS_REEXPORT)
								return true;

							const auto Address = InfoReader.read_uleb128();
							return std::ranges::any_of(Exports.Code, [&](macho_exports::range const& i)
							{
								return Address >= i.Begin && Address < i.End;
							});
						};

						// All C names start with an underscore, and dlsym adds it itself
						if (Node.Name.starts_with('_') && is_function() && Callback(std::string_view(Node.Name).substr(1)))
							return true;
					}

					for (auto Count = Reader.read_byte(); Count; --Count)
					{
						auto Name = Node.Name + Reader.read_string();
						const auto Offset = Reader.read_uleb128();
						Nodes.push_back({ Offset, std::move(Name) });
					}
				}

				return false;
			}
#else
			struct elf_closer
			{
				void operator()(Elf* const Object) const noexcept
				{
					elf_end(Object);
				}
			};
#endif
		}

		bool find_export(string_view const FileName, function_ref<bool(std::string_view)> const Callback, string& Reason)
		{
			const auto fail = [&](string_view const Str)
			{
				Reason = Str;
				return false;
			};

			const auto fail_errno = [&]
			{
				return fail(format_errno(errno));
			};

#ifndef __APPLE__
			const auto fail_elf = [&]
			{
				return fail(fs::from_native(elf_errmsg(-1)));
			};
#endif

			const auto NativeName = fs::to_native(FileName);
			if (NativeName.empty())
				return fail(L"invalid file name"sv);

			// O_NONBLOCK: do not wait for the other side if it is a FIFO
			const fs::detail::file_descriptor File(open(NativeName.c_str(), O_RDONLY | O_CLOEXEC | O_NOCTTY | O_NONBLOCK));
			if (!File)
				return fail_errno();

			struct stat Status;
			if (fstat(File.native_handle(), &Status) != 0)
				return fail_errno();

			if (!S_ISREG(Status.st_mode))
				return fail(L"not a regular file"sv);

#ifdef __APPLE__
			try
			{
				macho_slice const Whole(File.native_handle(), 0, static_cast<uint64_t>(Status.st_size));
				auto Object = Whole;

				if (!Whole.contains(0, sizeof(uint32_t)))
					return fail(L"not a Mach-O file"sv);

				// A universal binary, i.e. several files for different architectures in one
				if (const auto Magic = Whole.read_as<uint32_t>(0); Magic == FAT_CIGAM || Magic == FAT_CIGAM_64)
				{
					const auto Count = std::byteswap(Whole.read_as<fat_header>(0).nfat_arch);

					// Java classes have the same signature, followed by the version, which is at least 45
					if (Count >= 45)
						return fail(L"not a Mach-O file"sv);

					const auto Slice = Magic == FAT_CIGAM?
						find_macho_slice<fat_arch>(Whole, Count) :
						find_macho_slice<fat_arch_64>(Whole, Count);

					if (!Slice)
						return fail(far::format(L"no suitable machine type, expected {}"sv, _mh_execute_header.cputype));

					Object = *Slice;
				}

				if (Object.read_as<uint32_t>(0) != MH_MAGIC_64)
					return fail(L"not a Mach-O file"sv);

				const auto Header = Object.read_as<mach_header_64>(0);

				if (!is_compatible_cpu(Header.cputype, Header.cpusubtype))
					return fail(far::format(L"machine type is {} ({}), expected {} ({})"sv,
						Header.cputype,
						Header.cpusubtype,
						_mh_execute_header.cputype,
						_mh_execute_header.cpusubtype
					));

				if (Header.filetype == MH_EXECUTE)
					return fail(L"not a shared library, but an executable"sv);

				if (Header.filetype != MH_DYLIB && Header.filetype != MH_BUNDLE)
					return fail(far::format(L"not a shared library ({})"sv, Header.filetype));

				const auto Exports = read_macho_exports(Object, Header);
				if (Exports.Trie.empty())
					return fail(L"no dynamic symbols"sv);

				if (enumerate_macho_exports(Exports, Callback))
					return true;
			}
			catch (macho_error const& e)
			{
				return fail(fs::from_native(e.what()));
			}
#else
			if (elf_version(EV_CURRENT) == EV_NONE)
				return fail_elf();

			// Not ELF_C_READ_MMAP: if somebody truncates the file, it must be an error, not SIGBUS
			const std::unique_ptr<Elf, elf_closer> Object(elf_begin(File.native_handle(), ELF_C_READ, nullptr));
			if (!Object)
				return fail_elf();

			if (elf_kind(Object.get()) != ELF_K_ELF)
				return fail(L"not an ELF file"sv);

			GElf_Ehdr Header;
			if (!gelf_getehdr(Object.get(), &Header))
				return fail_elf();

			if (Header.e_type != ET_DYN)
				return fail(far::format(L"not a shared library ({})"sv, Header.e_type));

			if (
				Header.e_machine != __ehdr_start.e_machine ||
				Header.e_ident[EI_CLASS] != __ehdr_start.e_ident[EI_CLASS] ||
				Header.e_ident[EI_DATA] != __ehdr_start.e_ident[EI_DATA]
			)
				return fail(far::format(L"machine type is {}, expected {}"sv, Header.e_machine, __ehdr_start.e_machine));

			Elf_Data* Symbols{};
			size_t SymbolNames{};

			for (Elf_Scn* Section{}; (Section = elf_nextscn(Object.get(), Section)) != nullptr;)
			{
				GElf_Shdr SectionHeader;
				if (!gelf_getshdr(Section, &SectionHeader))
					return fail_elf();

				if (SectionHeader.sh_type != SHT_DYNSYM && SectionHeader.sh_type != SHT_DYNAMIC)
					continue;

				const auto Data = elf_getdata(Section, nullptr);
				if (!Data)
					return fail_elf();

				if (SectionHeader.sh_type == SHT_DYNSYM)
				{
					Symbols = Data;
					SymbolNames = SectionHeader.sh_link;
					continue;
				}

				// Position-independent executables have the same type as libraries, but cannot be loaded
				GElf_Dyn Entry;
				for (int i = 0; gelf_getdyn(Data, i, &Entry) && Entry.d_tag != DT_NULL; ++i)
				{
					if (Entry.d_tag == DT_FLAGS_1 && Entry.d_un.d_val & DF_1_PIE)
						return fail(L"not a shared library, but an executable"sv);
				}
			}

			if (!Symbols)
				return fail(L"no dynamic symbols"sv);

			GElf_Sym Symbol;
			for (int i = 0; gelf_getsym(Symbols, i, &Symbol); ++i)
			{
				const auto Type = GELF_ST_TYPE(Symbol.st_info);

				if (
					Symbol.st_shndx == SHN_UNDEF || // Import
					GELF_ST_BIND(Symbol.st_info) == STB_LOCAL ||
					(Type != STT_FUNC && Type != STT_GNU_IFUNC)
				)
					continue;

				const auto Name = elf_strptr(Object.get(), SymbolNames, Symbol.st_name);
				if (!Name)
					return fail_elf();

				if (Callback(Name))
					return true;
			}
#endif

			return fail(L"no known exports found"sv);
		}
#endif
	}

	namespace uuid
	{
		UUID generate()
		{
			UUID Uuid;
#ifdef _WIN32
			UuidCreate(&Uuid);
#else
#ifdef __APPLE__
			// Never fails
			arc4random_buf(&Uuid, sizeof(Uuid));
#else
			auto Bytes = std::as_writable_bytes(std::span(&Uuid, 1));
			while (!Bytes.empty())
			{
				const auto Size = getrandom(Bytes.data(), Bytes.size(), 0);
				if (Size < 0 && errno == EINTR)
					continue;
				if (Size <= 0)
					throw std::system_error(Size? errno : EIO, std::generic_category(), "getrandom");

				Bytes = Bytes.subspan(Size);
			}
#endif

			// RFC 9562 UUIDv4, in the native byte order of the GUID fields.
			Uuid.Data3 = (Uuid.Data3 & 0x0FFF) | 0x4000;
			Uuid.Data4[0] = (Uuid.Data4[0] & 0x3F) | 0x80;
#endif
			return Uuid;
		}
	}
}

#ifdef ENABLE_TESTS

#include "testing.hpp"

TEST_CASE("platform.string.receiver")
{
	const auto api_function = [](size_t const EmulatedSize, wchar_t* const Buffer, size_t const BufferSize)
	{
		if (BufferSize < EmulatedSize + 1)
			return EmulatedSize + 1;

		*std::ranges::transform(std::views::iota(0uz, EmulatedSize), Buffer, [](int const Value) { return static_cast<wchar_t>(Value + 1); }).out = {};
		return EmulatedSize;
	};

	const auto validate = [](string const& Data)
	{
		for (const auto i: std::views::iota(0uz, Data.size()))
		{
			if (static_cast<size_t>(Data[i]) != i + 1)
				return false;
		}

		return true;
	};

	static size_t const Tests[]
	{
		0,
		1,
		42,
		os::default_buffer_size - 1,
		os::default_buffer_size,
		os::default_buffer_size + 1,
		420,
	};

	for (const auto& i: Tests)
	{
		string Data;
		REQUIRE((i != 0) == os::detail::ApiDynamicStringReceiver(Data, [&](std::span<wchar_t> const Buffer)
		{
			return api_function(i, Buffer.data(), Buffer.size());
		}));

		REQUIRE(validate(Data));
	}
}

#ifdef _WIN32
TEST_CASE("platform.rtdl")
{
	{
		os::rtdl::module const Module(L"kernel32"sv);
		REQUIRE(Module);
		REQUIRE(Module.GetProcAddress<void*>("GetProcAddress"));
		REQUIRE(!Module.GetProcAddress<void*>("¡Dame tu mano"));

		{
			os::rtdl::function_pointer<decltype(GetLastError)> const Pointer(Module, "GetLastError");
			REQUIRE(Pointer);
			REQUIRE(Pointer());
		}

		{
			os::rtdl::function_pointer<void()> const Pointer(Module, "Y venga conmigo!");
			REQUIRE(!Pointer);
			REQUIRE_THROWS_AS(Pointer(), far_fatal_exception);
		}
	}

	{
		os::rtdl::module const Module(L"nul"sv);
		REQUIRE(!Module);

		REQUIRE_THROWS_AS(Module.GetProcAddress<void*>("¡Vámonos al viaje para buscar los sonidos mágicos"), far_fatal_exception);

		os::rtdl::function_pointer<void()> const Pointer(Module, "De Ecuador!");
		REQUIRE(!Pointer);
		REQUIRE_THROWS_AS(Pointer(), far_fatal_exception);
	}
}
#else
#ifdef __APPLE__
// These are not files, they exist only in the shared cache of the loader, but it knows them by their paths
#define TEST_LIBC L"/usr/lib/libSystem.B.dylib"
#define TEST_LIBCXX L"/usr/lib/libc++.1.dylib"
#else
#define TEST_LIBC L"libc.so.6"
#define TEST_LIBCXX L"libstdc++.so.6"
#endif

TEST_CASE("platform.rtdl.posix")
{
	{
		os::rtdl::module const Module(TEST_LIBC L""sv);
		REQUIRE(Module);
		REQUIRE(Module.load_error().empty());
		REQUIRE(Module.GetProcAddress<void*>("strlen"));
		REQUIRE(!Module.GetProcAddress<void*>("¡Dame tu mano"));

		{
			os::rtdl::function_pointer<int(int)> const Pointer(Module, "toupper");
			REQUIRE(Pointer);
			REQUIRE(Pointer('a') == 'A');
		}

		{
			os::rtdl::function_pointer<void()> const Pointer(Module, "Y venga conmigo!");
			REQUIRE(!Pointer);
			REQUIRE_THROWS_AS(Pointer(), std::runtime_error);
		}
	}

	{
		// It depends on libc and dlsym finds its functions too, but they are not exported from here
		os::rtdl::module const Module(TEST_LIBCXX L""sv);
		REQUIRE(Module);
		REQUIRE(Module.GetProcAddress<void*>("__cxa_throw"));
		REQUIRE(!Module.GetProcAddress<void*>("toupper"));
	}

	for (const auto& i: { L"/dev/null"sv, L"/nonexistent/module.so"sv, TEST_LIBC L"\0"sv })
	{
		os::rtdl::module const Module(i);
		REQUIRE(!Module);
		REQUIRE(!Module.load_error().empty());

		REQUIRE_THROWS_AS(Module.GetProcAddress<void*>("¡Vámonos al viaje para buscar los sonidos mágicos"), std::runtime_error);

		os::rtdl::function_pointer<void()> const Pointer(Module, "De Ecuador!");
		REQUIRE(!Pointer);
		REQUIRE_THROWS_AS(Pointer(), std::runtime_error);
	}
}

#undef TEST_LIBCXX
#undef TEST_LIBC

// native_plugin_factory cannot be linked until log.cpp and the user interface are ported.
// These tests cover what it consists of: find_export with the same condition and the original native_plugin_module.
#include "plclass.hpp"

static bool is_native_plugin(string_view const FileName, string& Reason)
{
	return os::rtdl::find_export(FileName, [](std::string_view const Name){ return Name == "GetGlobalInfoW"sv; }, Reason);
}

static bool is_loaded(string_view const FileName)
{
	const auto Module = dlopen(os::fs::to_native(FileName).c_str(), RTLD_LAZY | RTLD_NOLOAD);
	if (!Module)
		return false;

	dlclose(Module);
	return true;
}

#ifdef __APPLE__
#ifdef __aarch64__
#define TEST_PLUGIN_DIR L"Release.ARM64.macos.clang/"
#else
#define TEST_PLUGIN_DIR L"Release.64.macos.clang/"
#endif
#elif defined __aarch64__
#define TEST_PLUGIN_DIR L"Release.ARM64.linux.gcc/"
#else
#define TEST_PLUGIN_DIR L"Release.64.linux.gcc/"
#endif
// Built by the test_plugins target, the current directory is far
static constexpr struct
{
	string_view FileName, Title;
	// LuaMacro exports it on purpose, see luaplug.c
	bool HasMinFarVersion{};
}
TestPlugins[]
{
	{ L"../plugins/align/" TEST_PLUGIN_DIR L"Align.so"sv,           L"Align"sv },
	{ L"../plugins/arclite/" TEST_PLUGIN_DIR L"arclite.so"sv,       L"ArcLite"sv },
	{ L"../plugins/autowrap/" TEST_PLUGIN_DIR L"AutoWrap.so"sv,     L"AutoWrap"sv },
	{ L"../plugins/brackets/" TEST_PLUGIN_DIR L"Brackets.so"sv,     L"Brackets"sv },
	{ L"../plugins/compare/" TEST_PLUGIN_DIR L"Compare.so"sv,       L"Compare"sv },
	{ L"../plugins/drawline/" TEST_PLUGIN_DIR L"DrawLine.so"sv,     L"DrawLine"sv },
	{ L"../plugins/editcase/" TEST_PLUGIN_DIR L"EditCase.so"sv,     L"EditCase"sv },
	{ L"../plugins/emenu/" TEST_PLUGIN_DIR L"EMenu.so"sv,           L"EMenu"sv },
	{ L"../plugins/farcmds/" TEST_PLUGIN_DIR L"FARCmds.so"sv,       L"FARCmds"sv },
	{ L"../plugins/filecase/" TEST_PLUGIN_DIR L"FileCase.so"sv,     L"FileCase"sv },
	{ L"../plugins/hlfviewer/" TEST_PLUGIN_DIR L"HlfViewer.so"sv,   L"HlfViewer"sv },
	{ L"../plugins/luamacro/" TEST_PLUGIN_DIR L"luamacro.so"sv,     L"LuaMacro"sv, true },
	{ L"../plugins/network/" TEST_PLUGIN_DIR L"Network.so"sv,       L"Network"sv },
	{ L"../plugins/proclist/" TEST_PLUGIN_DIR L"Proclist.so"sv,     L"ProcList"sv },
	{ L"../plugins/samefolder/" TEST_PLUGIN_DIR L"SameFolder.so"sv, L"SameFolder"sv },
	{ L"../plugins/tmppanel/" TEST_PLUGIN_DIR L"TmpPanel.so"sv,     L"TmpPanel"sv },
};

#undef TEST_PLUGIN_DIR

TEST_CASE("platform.rtdl.posix.plugins")
{
	for (const auto& i: TestPlugins)
	{
		INFO(os::fs::to_native(i.FileName));

		string Reason;
		const auto IsPlugin = is_native_plugin(i.FileName, Reason);
		INFO(os::fs::to_native(Reason));
		REQUIRE(IsPlugin);

		std::vector<std::string> Exports;
		REQUIRE(!os::rtdl::find_export(i.FileName, [&](std::string_view const Name)
		{
			Exports.emplace_back(Name);
			return false;
		},
		Reason));

		// The search must not load anything
		REQUIRE(!is_loaded(i.FileName));

		{
			native_plugin_module const Module(i.FileName);
			const auto IsModuleLoaded = Module.operator bool();
			INFO(os::fs::to_native(Module.load_error()));
			REQUIRE(IsModuleLoaded);
			REQUIRE(is_loaded(i.FileName));

			for (const auto& Name: Exports)
			{
				INFO(Name);
				REQUIRE(Module.GetProcAddress<plugin_factory::function_address>(Name.c_str()));
			}

			REQUIRE(Module.GetProcAddress<plugin_factory::function_address>("SetStartupInfoW"));
			REQUIRE((Module.GetProcAddress<plugin_factory::function_address>("GetMinFarVersionW") != nullptr) == i.HasMinFarVersion);
			// Imported, not exported
			REQUIRE(!Module.GetProcAddress<plugin_factory::function_address>("malloc"));

			const auto GetInfo = Module.GetProcAddress<void(WINAPI*)(GlobalInfo*)>("GetGlobalInfoW");
			REQUIRE(GetInfo);
			GlobalInfo Info{ sizeof(Info) };
			GetInfo(&Info);
			REQUIRE(Info.StructSize == sizeof(Info));
			// LuaMacro leaves it empty if it cannot run _globalinfo.lua
			REQUIRE(Info.Title);
			REQUIRE(Info.Title == i.Title);
			REQUIRE(*Info.Description);
			REQUIRE(*Info.Author);
		}

#ifndef __APPLE__ // dyld never unloads libraries with thread-local variables or Objective-C code
		REQUIRE(!is_loaded(i.FileName));
#endif
	}
}

TEST_CASE("platform.rtdl.posix.not_plugins")
{
	string Reason;

	const auto check = [&](string_view const FileName)
	{
		INFO(os::fs::to_native(FileName));
		Reason.clear();
		REQUIRE(!is_native_plugin(FileName, Reason));
		REQUIRE(!Reason.empty());
	};

	check(L""sv);
	check(L"/nonexistent/plugin.so"sv);
	check(L"/dev/null"sv);
	check(L"/"sv);

#ifdef __APPLE__
	check(os::fs::get_current_process_file_name());
#else
	check(L"/proc/self/exe"sv);
#endif
	REQUIRE(Reason == L"not a shared library, but an executable"sv);

	// A library, but not a plugin
#ifdef __APPLE__
	// The system ones are not files, see above
	REQUIRE(!os::rtdl::find_export(TestPlugins[0].FileName, [](std::string_view){ return false; }, Reason));
	REQUIRE(Reason == L"no known exports found"sv);
#else
	{
		Dl_info Info;
		REQUIRE(dladdr(std::bit_cast<void*>(&dlopen), &Info));
		check(os::fs::from_native(Info.dli_fname));
		REQUIRE(Reason == L"no known exports found"sv);
	}
#endif

	const auto Root = std::getenv("TMPDIR");
	auto Directory = std::string(Root? Root : "/tmp") + "/far_rtdl_XXXXXX";
	REQUIRE(mkdtemp(Directory.data()));

	const auto NativeName = Directory + "/plugin.so";
	const auto FileName = os::fs::from_native(NativeName);

	SCOPE_EXIT
	{
		unlink(NativeName.c_str());
		rmdir(Directory.c_str());
	};

	// Must not wait for the other side
	REQUIRE(mkfifo(NativeName.c_str(), 0600) == 0);
	check(FileName);
	REQUIRE(Reason == L"not a regular file"sv);
	REQUIRE(unlink(NativeName.c_str()) == 0);

#ifdef __APPLE__
	using native_header = mach_header_64;
	constexpr auto NotNative = L"not a Mach-O file"sv;
#else
	using native_header = Elf64_Ehdr;
	constexpr auto NotNative = L"not an ELF file"sv;
#endif

	const auto write = [&](std::string_view const Data)
	{
#ifdef __APPLE__
		// The system remembers the code signatures of the files it has seen, so it has to be a new one every time
		unlink(NativeName.c_str());
#endif
		std::ofstream Stream(NativeName, std::ios::binary | std::ios::trunc);
		Stream.write(Data.data(), Data.size());
		Stream.close();
		REQUIRE(!Stream.fail());
	};

	write({});
	check(FileName);

	write("GetGlobalInfoW"sv);
	check(FileName);
	REQUIRE(Reason == NotNative);

	std::string Plugin;
	{
		std::ifstream Stream(os::fs::to_native(TestPlugins[0].FileName), std::ios::binary);
		Plugin.assign(std::istreambuf_iterator<char>(Stream), {});
		REQUIRE(Plugin.size() > sizeof(native_header));
	}

	write(Plugin);
	REQUIRE(is_native_plugin(FileName, Reason));

	// The section headers are at the end, so there is always something missing.
	// Only the search: nobody promises that the system can safely load a damaged library.
	for (size_t Size = 1; Size < Plugin.size(); Size += std::max(Size / 7, size_t{ 1 }))
	{
		write(std::string_view(Plugin).substr(0, Size));
		check(FileName);
	}

	const auto check_header = [&](size_t const Offset, auto const Value)
	{
		auto Copy = Plugin;
		std::memcpy(Copy.data() + Offset, &Value, sizeof(Value));
		write(Copy);
		check(FileName);

		// The system must agree
		native_plugin_module const Module(FileName);
		REQUIRE(!Module);
		REQUIRE(!Module.load_error().empty());
	};

#ifdef __APPLE__
	check_header(offsetof(native_header, cputype), static_cast<cpu_type_t>(_mh_execute_header.cputype == CPU_TYPE_ARM64? CPU_TYPE_X86_64 : CPU_TYPE_ARM64));
	check_header(offsetof(native_header, filetype), static_cast<uint32_t>(MH_OBJECT));

	// The same plugin in a universal binary
	const auto make_universal = [&](cpu_type_t const CpuType)
	{
		constexpr uint32_t Offset = 0x4000;

		fat_header Header{};
		Header.magic = FAT_CIGAM;
		Header.nfat_arch = std::byteswap(uint32_t{ 1 });

		fat_arch Arch{};
		Arch.cputype = std::byteswap(CpuType);
		Arch.cpusubtype = std::byteswap(_mh_execute_header.cpusubtype);
		Arch.offset = std::byteswap(Offset);
		Arch.size = std::byteswap(static_cast<uint32_t>(Plugin.size()));
		Arch.align = std::byteswap(uint32_t{ 14 });

		std::string Data(Offset, '\0');
		std::memcpy(Data.data(), &Header, sizeof(Header));
		std::memcpy(Data.data() + sizeof(Header), &Arch, sizeof(Arch));
		return Data + Plugin;
	};

	write(make_universal(_mh_execute_header.cputype));
	REQUIRE(is_native_plugin(FileName, Reason));

	write(make_universal(CPU_TYPE_POWERPC));
	check(FileName);
#else
	check_header(offsetof(native_header, e_machine), static_cast<Elf64_Half>(__ehdr_start.e_machine == EM_AARCH64? EM_X86_64 : EM_AARCH64));
	check_header(offsetof(native_header, e_type), static_cast<Elf64_Half>(ET_REL));
#endif
}
#endif

TEST_CASE("postprocess_error_string")
{
	static const struct
	{
		DWORD Error;
		string_view Str, Expected;
	}
	Tests[]
	{
		{ 0, L""sv,           L"0x00000000 - Unknown error"sv },
		{ 42, L"1\n2\n3  "sv, L"0x0000002A - 1 2 3"sv },
	};

	for (const auto& i: Tests)
	{
		REQUIRE(os::postprocess_error_string(i.Error, string(i.Str)) == i.Expected);
	}
}

#ifndef _WIN32
TEST_CASE("platform.posix.last_error")
{
	errno = ENOENT;
	const auto State = os::last_error();
	REQUIRE(State.any());
	REQUIRE(State.Win32Error == ENOENT);
	// The text depends on the locale
	const auto ErrorStr = L"0x00000002 - "s + os::fs::from_native(strerror(ENOENT));
	REQUIRE(State.Win32ErrorStr() == ErrorStr);
	REQUIRE(State.to_string_base() == L"errno: "sv + ErrorStr);
	REQUIRE(os::format_error(ENOENT) == os::format_errno(ENOENT));

	errno = 0;
	REQUIRE(!os::last_error().any());
	REQUIRE(os::last_error().to_string_base().empty());

	errno = EACCES;
	{
		SCOPED_ACTION(os::last_error_guard);
		errno = EIO;
	}
	REQUIRE(errno == EACCES);

	{
		os::last_error_guard Guard;
		REQUIRE(Guard.get().Win32Error == EACCES);
		errno = EIO;
		Guard.dismiss();
	}
	REQUIRE(errno == EIO);
}

TEST_CASE("platform.posix.private_profile")
{
	string Temp;
	REQUIRE(os::fs::GetTempPath(Temp));
	auto Directory = os::fs::to_native(Temp + L"far_ini_test_XXXXXX"sv);
	REQUIRE(mkdtemp(Directory.data()));
	SCOPE_EXIT{ rmdir(Directory.c_str()); };

	const auto File = Directory + "/far.ini";
	SCOPE_EXIT{ unlink(File.c_str()); };
	const auto FileName = os::fs::from_native(File);

	const auto write = [&](std::string_view const Data)
	{
		const os::fs::file Output(FileName, GENERIC_WRITE, os::fs::file_share_all, nullptr, CREATE_ALWAYS);
		REQUIRE(Output);
		REQUIRE(Output.Write(Data.data(), Data.size()));
	};

	const auto get = [&](string_view const Key, string_view const Section = L"General"sv)
	{
		return os::GetPrivateProfileString(Section, Key, L"default"sv, FileName);
	};

	const auto get_int = [&](string_view const Key)
	{
		return os::GetPrivateProfileInt(L"General"sv, Key, 42, FileName);
	};

	SECTION("no file")
	{
		errno = E2BIG;
		REQUIRE(get(L"Key"sv) == L"default"sv);
		REQUIRE(get_int(L"Key"sv) == 42);
		REQUIRE(errno == E2BIG);
	}

	SECTION("not a file")
	{
		REQUIRE(os::GetPrivateProfileString(L"General"sv, L"Key"sv, L"default"sv, os::fs::from_native(Directory)) == L"default"sv);
		REQUIRE(mkfifo(File.c_str(), 0600) == 0);
		REQUIRE(get(L"Key"sv) == L"default"sv);
	}

	SECTION("empty")
	{
		write({});
		REQUIRE(get(L"Key"sv) == L"default"sv);
	}

	SECTION("strings")
	{
		write(
			"Key=outside\n"
			"[Other]\r\n"
			"Key=other\r\n"
			"[general]\r\n"
			";Key=comment\r\n"
			"  ; Key=comment\r\n"
			"NoValue\r\n"
			" kEY \t= /home/a b;c=d \t\r\n"
			"Key=second\r\n"
			"Empty=\r\n"
			"Double=\" a \"\r\n"
			"Single=' b '\r\n"
			"Unpaired=\"c'\r\n"
			"Quote=\"\r\n"
			"Unicode=\xC5\xBC\xC3\xB3\xC5\x82\xC4\x87\r\n"
			"Bytes=/a\xFF\r\n"
			"[Last]\n"
			"Key=last\n"
			"[General]\n"
			"Duplicate=1\n"
			"[Tail]\n"
			"Key=tail"sv
		);

		REQUIRE(get(L"Key"sv) == L"/home/a b;c=d"sv);
		REQUIRE(get(L"KEY"sv, L"OTHER"sv) == L"other"sv);
		REQUIRE(get(L"Key"sv, L"Last"sv) == L"last"sv);
		REQUIRE(get(L"Key"sv, L"Tail"sv) == L"tail"sv);
		REQUIRE(get(L"Key"sv, L"Missing"sv) == L"default"sv);
		REQUIRE(get(L"Missing"sv) == L"default"sv);
		REQUIRE(get(L"NoValue"sv) == L"default"sv);
		REQUIRE(get(L"Duplicate"sv) == L"default"sv);
		REQUIRE(get(L"Empty"sv).empty());
		REQUIRE(get(L"Double"sv) == L" a "sv);
		REQUIRE(get(L"Single"sv) == L" b "sv);
		REQUIRE(get(L"Unpaired"sv) == L"\"c'"sv);
		REQUIRE(get(L"Quote"sv) == L"\""sv);
		REQUIRE(get(L"Unicode"sv) == L"żółć"sv);
		REQUIRE(os::fs::to_native(get(L"Bytes"sv)) == "/a\xFF"sv);
	}

	SECTION("integers")
	{
		write(
			"[General]\n"
			"Zero=0\n"
			"One=1\n"
			"Negative=-2\n"
			"Positive=+3\n"
			"Quoted=\"4\"\n"
			"Trailing=5 ; comment\n"
			"Empty=\n"
			"Text=yes\n"sv
		);

		REQUIRE(get_int(L"Zero"sv) == 0);
		REQUIRE(get_int(L"One"sv) == 1);
		REQUIRE(get_int(L"Negative"sv) == -2);
		REQUIRE(get_int(L"Positive"sv) == 3);
		REQUIRE(get_int(L"Quoted"sv) == 4);
		REQUIRE(get_int(L"Trailing"sv) == 5);
		REQUIRE(get_int(L"Empty"sv) == 42);
		REQUIRE(get_int(L"Text"sv) == 0);
		REQUIRE(get_int(L"Missing"sv) == 42);
	}

	SECTION("BOM")
	{
		write("\xEF\xBB\xBF[General]\nKey=utf8\n"sv);
		REQUIRE(get(L"Key"sv) == L"utf8"sv);

		write("\xFF\xFE"s + encoding::get_bytes(CP_UTF16LE, L"[General]\r\nKey=ł\r\n"sv));
		REQUIRE(get(L"Key"sv) == L"ł"sv);
	}
}

#ifdef __APPLE__
TEST_CASE("platform.posix.inhibit_sleep")
{
	const auto is_active = [](IOPMAssertionID const Id)
	{
		const auto Properties = IOPMAssertionCopyProperties(Id);
		if (!Properties)
			return false;

		CFRelease(Properties);
		return true;
	};

	errno = E2BIG;
	auto Lock = os::inhibit_sleep();
	REQUIRE(errno == E2BIG);
	REQUIRE(Lock);
	REQUIRE(os::detail::is_power_assertion(Lock.native_handle()));

	const auto Id = os::detail::to_power_assertion(Lock.native_handle());
	REQUIRE(is_active(Id));

	auto Other = std::move(Lock);
	REQUIRE(!Lock);
	REQUIRE(is_active(Id));

	Other.close();
	REQUIRE(!is_active(Id));
}
#else
#include <sys/socket.h>
#include <thread>

namespace
{
	// A private connection between two descriptors. Nobody else is involved, so nothing is really inhibited.
	class fake_logind
	{
	public:
		NONCOPYABLE(fake_logind);

		enum class mode
		{
			normal,
			silent,
			empty_reply,
			wrong_reply,
		};

		explicit fake_logind(std::set<std::string> Denied, mode const Mode = mode::normal):
			m_Denied(std::move(Denied)),
			m_Mode(Mode)
		{
			int Sockets[2];
			REQUIRE(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0, Sockets) == 0);
			REQUIRE(pipe2(m_Lock, O_CLOEXEC | O_NONBLOCK) == 0);

			const auto make = [](int const Descriptor)
			{
				sd_bus* Ptr{};
				REQUIRE(sd_bus_new(&Ptr) >= 0);
				os::bus_ptr Bus(Ptr);
				REQUIRE(sd_bus_set_fd(Ptr, Descriptor, Descriptor) >= 0);
				REQUIRE(sd_bus_negotiate_fds(Ptr, 1) >= 0);
				return Bus;
			};

			m_Server = make(Sockets[0]);
			m_Client = make(Sockets[1]);

			REQUIRE(sd_bus_set_server(m_Server.get(), 1, {}) >= 0);
			REQUIRE(sd_bus_add_object(m_Server.get(), {}, "/org/freedesktop/login1", on_call, this) >= 0);
			REQUIRE(sd_bus_start(m_Server.get()) >= 0);
			REQUIRE(sd_bus_start(m_Client.get()) >= 0);

			m_Thread = std::jthread([this](std::stop_token const& Stop)
			{
				while (!Stop.stop_requested())
				{
					const auto Result = sd_bus_process(m_Server.get(), {});
					if (Result < 0)
						break;

					if (!Result)
						sd_bus_wait(m_Server.get(), 10'000);
				}
			});
		}

		~fake_logind()
		{
			stop();
			for (const auto i: m_Lock)
				close(i);
		}

		// After that only the client can hold the lock
		void stop()
		{
			if (m_Thread.joinable())
			{
				m_Thread.request_stop();
				m_Thread.join();
			}
			m_Server.reset();
			m_Client.reset();
			close(std::exchange(m_Lock[1], -1));
		}

		bool is_locked() const
		{
			char Byte;
			return read(m_Lock[0], &Byte, 1) == -1 && errno == EAGAIN;
		}

		sd_bus* client() const { return m_Client.get(); }
		std::vector<std::string> const& calls() const { return m_Calls; }

	private:
		static int on_call(sd_bus_message* const Message, void* const Data, sd_bus_error*)
		{
			if (!sd_bus_message_is_method_call(Message, "org.freedesktop.login1.Manager", "Inhibit"))
				return 0;

			const auto Self = static_cast<fake_logind*>(Data);
			const char *What, *Who, *Why, *Mode;
			if (const auto Result = sd_bus_message_read(Message, "ssss", &What, &Who, &Why, &Mode); Result < 0)
				return Result;

			Self->m_Calls.emplace_back(std::string(What) + '|' + Who + '|' + Mode);

			switch (Self->m_Mode)
			{
			case mode::normal:
				break;

			case mode::silent:
				return 1;

			case mode::empty_reply:
				return sd_bus_reply_method_return(Message, "");

			case mode::wrong_reply:
				return sd_bus_reply_method_return(Message, "s", "1");
			}

			if (Self->m_Denied.contains(What))
				return sd_bus_reply_method_errorf(Message, SD_BUS_ERROR_ACCESS_DENIED, "Denied");

			return sd_bus_reply_method_return(Message, "h", Self->m_Lock[1]);
		}

		std::set<std::string> m_Denied;
		mode m_Mode;
		int m_Lock[2]{ -1, -1 };
		os::bus_ptr m_Server, m_Client;
		std::vector<std::string> m_Calls;
		std::jthread m_Thread;
	};
}

TEST_CASE("platform.posix.inhibit_sleep")
{
	SECTION("granted")
	{
		fake_logind Logind({});
		auto Lock = os::inhibit_sleep(Logind.client());
		REQUIRE(Lock);
		const auto Descriptor = os::terminal::to_descriptor(Lock.native_handle());
		REQUIRE(Descriptor > 2);
		REQUIRE((fcntl(Descriptor, F_GETFD) & FD_CLOEXEC));

		Logind.stop();
		REQUIRE((Logind.calls() == std::vector{ "sleep:idle|Far Manager|block"s }));
		REQUIRE(Logind.is_locked());
		Lock.close();
		REQUIRE(!Logind.is_locked());
	}

	SECTION("only idle")
	{
		fake_logind Logind({ "sleep:idle"s });
		auto Lock = os::inhibit_sleep(Logind.client());
		REQUIRE(Lock);

		Logind.stop();
		REQUIRE((Logind.calls() == std::vector{ "sleep:idle|Far Manager|block"s, "idle|Far Manager|block"s }));
		REQUIRE(Logind.is_locked());
		Lock.close();
		REQUIRE(!Logind.is_locked());
	}

	SECTION("denied")
	{
		fake_logind Logind({ "sleep:idle"s, "idle"s });
		REQUIRE(!os::inhibit_sleep(Logind.client()));
		Logind.stop();
		REQUIRE(Logind.calls().size() == 2);
		REQUIRE(!Logind.is_locked());
	}

	SECTION("no descriptor in the reply")
	{
		for (const auto Mode: { fake_logind::mode::empty_reply, fake_logind::mode::wrong_reply })
		{
			fake_logind Logind({}, Mode);
			REQUIRE(!os::inhibit_sleep(Logind.client()));
			Logind.stop();
			REQUIRE(Logind.calls().size() == 1);
			REQUIRE(!Logind.is_locked());
		}
	}

	SECTION("no response")
	{
		fake_logind Logind({}, fake_logind::mode::silent);
		const auto Start = std::chrono::steady_clock::now();
		REQUIRE(!os::inhibit_sleep(Logind.client()));
		REQUIRE(std::chrono::steady_clock::now() - Start < 10s);
		Logind.stop();
		REQUIRE(Logind.calls().size() == 1);
	}

	SECTION("no bus")
	{
		const auto Name = "DBUS_SYSTEM_BUS_ADDRESS";
		const auto Previous = getenv(Name);
		const auto PreviousValue = Previous? std::optional<std::string>(Previous) : std::nullopt;
		REQUIRE(setenv(Name, "unix:path=/dev/null/far", 1) == 0);
		SCOPE_EXIT{ PreviousValue? setenv(Name, PreviousValue->c_str(), 1) : unsetenv(Name); };

		errno = E2BIG;
		REQUIRE(!os::inhibit_sleep());
		REQUIRE(errno == E2BIG);
	}
}
#endif
#endif

#ifdef _WIN32
TEST_CASE("error_state")
{
	static const struct
	{
		DWORD Win32Error;
		NTSTATUS NtError;
		source_location Location;
	}
	Tests[]
	{
		{ ERROR_SUCCESS,          STATUS_SUCCESS,                 source_location::current() },
		{ ERROR_SUCCESS,          STATUS_GUARD_PAGE_VIOLATION,    {}                         },
		{ ERROR_ARENA_TRASHED,    STATUS_SUCCESS,                 source_location::current() },
		{ ERROR_ARENA_TRASHED,    STATUS_GUARD_PAGE_VIOLATION,    {}                         },
	};

	for (const auto& i: Tests)
	{
		const auto ErrorState = os::error_state(i.Win32Error, i.NtError, i.Location);

		const auto Any = i.Win32Error != ERROR_SUCCESS || i.NtError != STATUS_SUCCESS;

		REQUIRE(ErrorState.any() == Any);
		REQUIRE(ErrorState.Win32Error == i.Win32Error);
		REQUIRE(ErrorState.NtError == i.NtError);
		REQUIRE(ErrorState.Location.file_name() == i.Location.file_name());
		REQUIRE(ErrorState.Location.function_name() == i.Location.function_name());
		REQUIRE(ErrorState.Location.line() == i.Location.line());

		const auto Win32ErrorStr = os::format_error(i.Win32Error);
		REQUIRE(ErrorState.Win32ErrorStr() == Win32ErrorStr);

		const auto NtErrorStr = os::format_ntstatus(i.NtError);
		REQUIRE(ErrorState.NtErrorStr() == NtErrorStr);

		string const ErrorStrings[]
		{
			i.Win32Error? far::format(L"LastError: {}"sv, Win32ErrorStr) : L""s,
			i.NtError?    far::format(L"NTSTATUS: {}"sv, NtErrorStr) : L""s,
		};

		const auto FullStr = join(L", "sv, ErrorStrings | std::views::filter([](string const& Str) { return !Str.empty(); }));

		REQUIRE(far::format(L"{}"sv, ErrorState) == far::format(L"Error: {{{}}}{}"sv, FullStr, i.Location.file_name()? far::format(L" ({})"sv, source_location_to_string(i.Location)) : L""s));
	}
}
#endif
#endif
