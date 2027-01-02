/*
platform.terminal.cpp

POSIX terminal: the system side of console.cpp. Not used in Windows.
*/
/*
Copyright © 2027 Far Group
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
#include "platform.terminal.hpp"

// Internal:
#include "keyboard.hpp"

// Platform:
#include "platform.fs.hpp"

// Common:
#include "common/algorithm.hpp"
#include "common/scope_exit.hpp"
#include "common/string_utils.hpp"

// External:
#include "format.hpp"

#ifdef __APPLE__
#include "menu.macos.hpp"
#endif

#include <fcntl.h>
#include <langinfo.h>
#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>

#ifdef __APPLE__
#include <stdlib.h>
#include <sys/select.h>
#include <xlocale.h>
#else
#include <sys/eventfd.h>
#endif

//----------------------------------------------------------------------------

namespace os::terminal
{
	HANDLE to_handle(int const Descriptor)
	{
		return std::bit_cast<HANDLE>(static_cast<intptr_t>(Descriptor) + 1);
	}

	int to_descriptor(HANDLE const Handle)
	{
		return static_cast<int>(std::bit_cast<intptr_t>(Handle) - 1);
	}

	static void close_descriptor(int const Descriptor)
	{
		const auto Errno = errno;
		close(Descriptor);
		errno = Errno;
	}

	// If any of the standard descriptors are closed, the system would happily reuse their numbers
	static int avoid_standard_descriptors(int const Descriptor)
	{
		if (Descriptor < 0 || Descriptor > STDERR_FILENO)
			return Descriptor;

		const auto Result = fcntl(Descriptor, F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
		close_descriptor(Descriptor);
		return Result;
	}

#ifdef __APPLE__
	// There is no eventfd. An event is a single descriptor that is read, written, polled, duplicated and inherited on fork.
	// A pipe has two descriptors and kqueue can be neither written nor inherited, so it is a nameless FIFO, open for both.
	// Unlike eventfd, it does not merge the values: to reset it, read until EAGAIN.
	static int open_event()
	{
		// Only we can access the directory, so nobody can replace anything there
		char Directory[] = "/tmp/far-event-XXXXXX";
		if (!mkdtemp(Directory))
			return -1;

		const auto Path = std::string(Directory) + "/event";

		const auto Result = mkfifo(Path.c_str(), 0600)? -1 : open(Path.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);

		const auto Errno = errno;
		unlink(Path.c_str());
		rmdir(Directory);
		errno = Errno;

		return Result;
	}
#else
	static int open_event()
	{
		return eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
	}
#endif

	int make_event()
	{
		return avoid_standard_descriptors(open_event());
	}

	// Used in signal handlers
	static int poll_descriptors(std::span<pollfd> const Poll, int const Timeout)
	{
		const auto Result = ::poll(Poll.data(), static_cast<nfds_t>(Poll.size()), Timeout);

#ifdef __APPLE__
		// poll does not support /dev/tty and immediately returns POLLNVAL, but select does
		if (Result <= 0 || std::ranges::none_of(Poll, [](pollfd const& i){ return i.revents & POLLNVAL && fcntl(i.fd, F_GETFD) >= 0; }))
			return Result;

		fd_set Read, Write;
		FD_ZERO(&Read);
		FD_ZERO(&Write);
		int Max = -1;

		for (auto& i: Poll)
		{
			i.revents = 0;

			if (i.fd < 0)
				continue;

			if (i.fd >= FD_SETSIZE)
			{
				errno = EINVAL;
				return -1;
			}

			if (i.events & POLLIN)
				FD_SET(i.fd, &Read);

			if (i.events & POLLOUT)
				FD_SET(i.fd, &Write);

			Max = std::max(Max, i.fd);
		}

		timeval Time{};
		if (Timeout > 0)
		{
			Time.tv_sec = Timeout / 1000;
			Time.tv_usec = Timeout % 1000 * 1000;
		}

		const auto SelectResult = select(Max + 1, &Read, &Write, {}, Timeout < 0? nullptr : &Time);
		if (SelectResult <= 0)
			return SelectResult;

		int Count = 0;

		for (auto& i: Poll)
		{
			if (i.fd < 0)
				continue;

			if (FD_ISSET(i.fd, &Read))
				i.revents |= POLLIN;

			if (FD_ISSET(i.fd, &Write))
				i.revents |= POLLOUT;

			if (i.revents)
				++Count;
		}

		return Count;
#else
		return Result;
#endif
	}

	bool open_terminal(int const Descriptor, int& Original)
	{
		const auto Terminal = avoid_standard_descriptors(open("/dev/tty", O_RDWR | O_CLOEXEC));
		if (Terminal < 0)
			return false;

		SCOPE_EXIT{ close_descriptor(Terminal); };

		const auto Saved = fcntl(Descriptor, F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
		if (Saved < 0 && errno != EBADF)
			return false;

		if (dup2(Terminal, Descriptor) < 0)
		{
			if (Saved >= 0)
				close_descriptor(Saved);

			return false;
		}

		Original = Saved;
		return true;
	}

	static constexpr auto replacement_character = L'\uFFFD';

	static bool write_bytes(int const Descriptor, std::string_view Data)
	{
		while (!Data.empty())
		{
			const auto Written = ::write(Descriptor, Data.data(), Data.size());

			if (Written > 0)
			{
				Data.remove_prefix(Written);
				continue;
			}

			// No progress and no error, e.g. a broken driver. Do not try forever.
			if (!Written)
			{
				errno = EIO;
				return false;
			}

			if (errno == EINTR)
				continue;

			// Another process that uses the same terminal can make it non-blocking
			if (errno == EAGAIN)
			{
				pollfd Poll{ Descriptor, POLLOUT, 0 };
				if (poll_descriptors({ &Poll, 1 }, -1) >= 0 || errno == EINTR)
					continue;
			}

			return false;
		}

		return true;
	}

	static std::string to_utf8(string_view const Str)
	{
		std::string Result;
		Result.reserve(Str.size());

		const auto push = [&](uint32_t const Byte)
		{
			Result.push_back(static_cast<char>(Byte));
		};

		for (const auto Char: Str)
		{
			auto Code = static_cast<uint32_t>(Char);

			if (in_closed_range(0xD800u, Code, 0xDFFFu) || Code > 0x10FFFF)
				Code = replacement_character;

			if (Code < 0x80)
			{
				push(Code);
			}
			else if (Code < 0x800)
			{
				push(0xC0 | Code >> 6);
				push(0x80 | (Code & 0x3F));
			}
			else if (Code < 0x10000)
			{
				push(0xE0 | Code >> 12);
				push(0x80 | (Code >> 6 & 0x3F));
				push(0x80 | (Code & 0x3F));
			}
			else
			{
				push(0xF0 | Code >> 18);
				push(0x80 | (Code >> 12 & 0x3F));
				push(0x80 | (Code >> 6 & 0x3F));
				push(0x80 | (Code & 0x3F));
			}
		}

		return Result;
	}

	// Returns the number of consumed bytes or 0 if there is not enough data.
	// Every invalid part is U+FFFD and never swallows the valid character after it.
	static size_t decode_utf8(std::string_view const Str, wchar_t& Char)
	{
		const auto byte = [&](size_t const Index){ return static_cast<uint32_t>(static_cast<unsigned char>(Str[Index])); };

		const auto First = byte(0);

		const size_t Size =
			First < 0x80? 1 :
			in_closed_range(0xC2u, First, 0xDFu)? 2 :
			in_closed_range(0xE0u, First, 0xEFu)? 3 :
			in_closed_range(0xF0u, First, 0xF4u)? 4 :
			0;

		if (Size == 1)
		{
			Char = static_cast<wchar_t>(First);
			return 1;
		}

		Char = replacement_character;

		if (!Size)
			return 1;

		auto Code = First & (0x7Fu >> Size);

		for (size_t i = 1; i != Size; ++i)
		{
			if (i == Str.size())
				return 0;

			const auto Next = byte(i);
			if ((Next & 0xC0) != 0x80)
				return i;

			Code = Code << 6 | (Next & 0x3F);

			// Overlong forms, surrogates and everything above U+10FFFF are visible right from the second byte
			if (i == 1 && (
				(Size == 3 && (Code < 0x20 || in_closed_range(0x360u, Code, 0x37Fu))) ||
				(Size == 4 && !in_closed_range(0x10u, Code, 0x10Fu))
			))
				return 1;
		}

		Char = static_cast<wchar_t>(Code);
		return Size;
	}

	namespace
	{
		// If we are stopped in the middle of a sequence, the rest of it becomes visible garbage when we are back.
		// So SIGTSTP has to wait until everything is written. Blocking the signal would not help: another thread would get it.
		std::atomic<int> s_Writing;
		std::atomic<bool> s_StopPending;
		static_assert(std::atomic<int>::is_always_lock_free && std::atomic<bool>::is_always_lock_free);

		class uninterrupted_write
		{
		public:
			NONCOPYABLE(uninterrupted_write);

			uninterrupted_write()
			{
				++s_Writing;
			}

			~uninterrupted_write()
			{
				const auto Errno = errno;

				if (!--s_Writing && s_StopPending.exchange(false))
					raise(SIGTSTP);

				errno = Errno;
			}
		};
	}

	bool write(int const Descriptor, string_view const Str)
	{
		const auto Bytes = to_utf8(Str);
		SCOPED_ACTION(uninterrupted_write);
		return write_bytes(Descriptor, Bytes);
	}

	size_t character_width(wchar_t const Char)
	{
		if (in_closed_range(L' ', Char, L'~'))
			return 1;

		// The soft hyphen. glibc considers it visible, some terminals do not.
		if (Char == L'\xAD')
			return 0;

		static const auto Locale = []
		{
#ifdef __APPLE__
			// C.UTF-8 does not exist in older versions
			for (const auto& Name: { "C.UTF-8", "UTF-8", "en_US.UTF-8", "" })
#else
			for (const auto& Name: { "C.UTF-8", "" })
#endif
			{
				const auto Result = newlocale(LC_CTYPE_MASK, Name, {});
				if (!Result)
					continue;

				if (nl_langinfo_l(CODESET, Result) == "UTF-8"sv)
					return Result;

				freelocale(Result);
			}

			return locale_t{};
		}();

		// Nobody to ask. Everything that is not a character for sure is still excluded.
		if (!Locale)
			return Char < L'\xA0' || in_closed_range(L'\xD800', Char, L'\xDFFF') || Char > L'\x10FFFF'? 0 : 1;

		const auto Previous = uselocale(Locale);
		SCOPE_EXIT{ uselocale(Previous); };
		return static_cast<size_t>(std::max(wcwidth(Char), 0));
	}

	string file_uri(string_view const Path)
	{
		if (!Path.starts_with(L'/'))
			return {};

		// Unlike a plain text, a URI can represent any name, even if it is not valid UTF-8
		const auto NativePath = fs::to_native(Path);
		if (NativePath.empty())
			return {};

		char Host[256]{};
		if (gethostname(Host, std::size(Host) - 1))
			*Host = {};

		auto Result = L"file://"s;

		const auto append_encoded = [&](std::string_view const Str)
		{
			for (const auto Char: Str)
			{
				if (
					in_closed_range('a', Char, 'z') ||
					in_closed_range('A', Char, 'Z') ||
					in_closed_range('0', Char, '9') ||
					"/-._~"sv.contains(Char)
				)
					Result += static_cast<wchar_t>(Char);
				else
					far::format_to(Result, L"%{:02X}"sv, static_cast<unsigned>(static_cast<unsigned char>(Char)));
			}
		};

		append_encoded(Host);
		append_encoded(NativePath);

		return Result;
	}

	//------------------------------------------------------------------------

	namespace
	{
		// The values in the control sequences are greater by 1
		constexpr unsigned
			mod_shift = 1 << 0,
			mod_alt   = 1 << 1,
			mod_ctrl  = 1 << 2,
			mod_super = 1 << 3,
			mod_hyper = 1 << 4,
			mod_meta  = 1 << 5,
			mod_caps  = 1 << 6,
			mod_num   = 1 << 7,

			// These belong to the desktop environment, and dwControlKeyState has nothing to represent them.
			mod_unsupported = mod_super | mod_hyper;

		enum key_event_type: unsigned
		{
			event_press   = 1,
			event_repeat  = 2,
			event_release = 3,
		};

		constexpr DWORD
			ctrl_state = LEFT_CTRL_PRESSED | RIGHT_CTRL_PRESSED,
			alt_state  = LEFT_ALT_PRESSED | RIGHT_ALT_PRESSED;

		// Real sequences are much shorter. The limits are to survive garbage.
		constexpr size_t
			max_csi_size = 256,
			max_string_size = 4096;

		struct key_info
		{
			WORD Key;
			DWORD State;
			wchar_t Char;
		};

		// Terminals do not expose the keyboard layout. The keys are from the US one, same as in GetMappedCharacter.
		key_info get_ascii_key(unsigned const Code)
		{
			const auto Char = static_cast<wchar_t>(Code);

			const auto plain   = [&](int const Key){ return key_info{ static_cast<WORD>(Key), 0, Char }; };
			const auto shifted = [&](int const Key){ return key_info{ static_cast<WORD>(Key), SHIFT_PRESSED, Char }; };

			if (in_closed_range(L'a', Char, L'z'))
				return plain(Char - L'a' + L'A');

			if (in_closed_range(L'A', Char, L'Z'))
				return shifted(Char);

			if (in_closed_range(L'0', Char, L'9'))
				return plain(Char);

			switch (Char)
			{
			case L' ':  return plain(VK_SPACE);
			case L')':  return shifted(L'0');
			case L'!':  return shifted(L'1');
			case L'@':  return shifted(L'2');
			case L'#':  return shifted(L'3');
			case L'$':  return shifted(L'4');
			case L'%':  return shifted(L'5');
			case L'^':  return shifted(L'6');
			case L'&':  return shifted(L'7');
			case L'*':  return shifted(L'8');
			case L'(':  return shifted(L'9');
			case L';':  return plain(VK_OEM_1);
			case L':':  return shifted(VK_OEM_1);
			case L'=':  return plain(VK_OEM_PLUS);
			case L'+':  return shifted(VK_OEM_PLUS);
			case L',':  return plain(VK_OEM_COMMA);
			case L'<':  return shifted(VK_OEM_COMMA);
			case L'-':  return plain(VK_OEM_MINUS);
			case L'_':  return shifted(VK_OEM_MINUS);
			case L'.':  return plain(VK_OEM_PERIOD);
			case L'>':  return shifted(VK_OEM_PERIOD);
			case L'/':  return plain(VK_OEM_2);
			case L'?':  return shifted(VK_OEM_2);
			case L'`':  return plain(VK_OEM_3);
			case L'~':  return shifted(VK_OEM_3);
			case L'[':  return plain(VK_OEM_4);
			case L'{':  return shifted(VK_OEM_4);
			case L'\\': return plain(VK_OEM_5);
			case L'|':  return shifted(VK_OEM_5);
			case L']':  return plain(VK_OEM_6);
			case L'}':  return shifted(VK_OEM_6);
			case L'\'': return plain(VK_OEM_7);
			case L'"':  return shifted(VK_OEM_7);
			default:    return { 0, 0, Char };
			}
		}

		// keyboard.cpp relies on the scan codes of the standard PC keyboard, e.g. for VK_OEM_* and Alt+Numpad
		WORD get_scan_code(int const Key)
		{
			if (in_closed_range(static_cast<int>(L'1'), Key, static_cast<int>(L'9')))
				return Key - L'1' + 2;

			if (in_closed_range(static_cast<int>(L'A'), Key, static_cast<int>(L'Z')))
			{
				static constexpr uint8_t Letters[]
				{
					// A B   C   D   E   F   G   H   I   J   K   L   M
					30, 48, 46, 32, 18, 33, 34, 35, 23, 36, 37, 38, 50,
					// N O   P   Q   R   S   T   U   V   W   X   Y   Z
					49, 24, 25, 16, 19, 31, 20, 22, 47, 17, 45, 21, 44,
				};
				return Letters[Key - L'A'];
			}

			if (in_closed_range(VK_F1, Key, VK_F10))
				return Key - VK_F1 + 59;

			switch (Key)
			{
			case VK_ESCAPE:     return 1;
			case L'0':          return 11;
			case VK_OEM_MINUS:  return 12;
			case VK_OEM_PLUS:   return 13;
			case VK_BACK:       return 14;
			case VK_TAB:        return 15;
			case VK_OEM_4:      return 26;
			case VK_OEM_6:      return 27;
			case VK_RETURN:     return 28;
			case VK_CONTROL:
			case VK_RCONTROL:   return 29;
			case VK_OEM_1:      return 39;
			case VK_OEM_7:      return 40;
			case VK_OEM_3:      return 41;
			case VK_SHIFT:      return 42;
			case VK_OEM_5:      return 43;
			case VK_OEM_COMMA:  return 51;
			case VK_OEM_PERIOD: return 52;
			case VK_OEM_2:
			case VK_DIVIDE:     return 53;
			case VK_RSHIFT:     return 54;
			case VK_MULTIPLY:
			case VK_SNAPSHOT:   return 55;
			case VK_MENU:
			case VK_RMENU:      return 56;
			case VK_SPACE:      return 57;
			case VK_CAPITAL:    return 58;
			case VK_NUMLOCK:
			case VK_PAUSE:      return 69;
			case VK_CANCEL:
			case VK_SCROLL:     return 70;
			case VK_HOME:
			case VK_NUMPAD7:    return 71;
			case VK_UP:
			case VK_NUMPAD8:    return 72;
			case VK_PRIOR:
			case VK_NUMPAD9:    return 73;
			case VK_SUBTRACT:   return 74;
			case VK_LEFT:
			case VK_NUMPAD4:    return 75;
			case VK_CLEAR:
			case VK_NUMPAD5:    return 76;
			case VK_RIGHT:
			case VK_NUMPAD6:    return 77;
			case VK_ADD:        return 78;
			case VK_END:
			case VK_NUMPAD1:    return 79;
			case VK_DOWN:
			case VK_NUMPAD2:    return 80;
			case VK_NEXT:
			case VK_NUMPAD3:    return 81;
			case VK_INSERT:
			case VK_NUMPAD0:    return 82;
			case VK_DELETE:
			case VK_DECIMAL:    return 83;
			case VK_F11:        return 87;
			case VK_F12:        return 88;
			case VK_LWIN:       return 91;
			case VK_RWIN:       return 92;
			case VK_APPS:       return 93;
			default:            return 0;
			}
		}

		// CSI <code> ; <modifiers> ~
		key_info get_tilde_key(unsigned const Code)
		{
			switch (Code)
			{
			case 1:
			case 7:     return { VK_HOME,   ENHANCED_KEY };
			case 2:     return { VK_INSERT, ENHANCED_KEY };
			case 3:     return { VK_DELETE, ENHANCED_KEY };
			case 4:
			case 8:     return { VK_END,    ENHANCED_KEY };
			case 5:     return { VK_PRIOR,  ENHANCED_KEY };
			case 6:     return { VK_NEXT,   ENHANCED_KEY };
			case 11:    return { VK_F1 };
			case 12:    return { VK_F2 };
			case 13:    return { VK_F3 };
			case 14:    return { VK_F4 };
			case 15:    return { VK_F5 };
			case 17:    return { VK_F6 };
			case 18:    return { VK_F7 };
			case 19:    return { VK_F8 };
			case 20:    return { VK_F9 };
			case 21:    return { VK_F10 };
			case 23:    return { VK_F11 };
			case 24:    return { VK_F12 };
			case 25:    return { VK_F13 };
			case 26:    return { VK_F14 };
			case 28:    return { VK_F15 };
			case 29:    return { VK_F16 };
			case 31:    return { VK_F17 };
			case 32:    return { VK_F18 };
			case 33:    return { VK_F19 };
			case 34:    return { VK_F20 };
			case 57427: return { VK_CLEAR };
			default:    return {};
			}
		}

		// CSI <letter>, CSI 1 ; <modifiers> <letter>, SS3 <letter>
		key_info get_letter_key(char const Letter)
		{
			switch (Letter)
			{
			case 'A': return { VK_UP,    ENHANCED_KEY };
			case 'B': return { VK_DOWN,  ENHANCED_KEY };
			case 'C': return { VK_RIGHT, ENHANCED_KEY };
			case 'D': return { VK_LEFT,  ENHANCED_KEY };
			case 'E': return { VK_CLEAR };
			case 'F': return { VK_END,   ENHANCED_KEY };
			case 'H': return { VK_HOME,  ENHANCED_KEY };
			case 'P': return { VK_F1 };
			case 'Q': return { VK_F2 };
			case 'R': return { VK_F3 };
			case 'S': return { VK_F4 };
			default:  return {};
			}
		}

		// The numeric keypad in the application mode: SS3 <letter>
		key_info get_keypad_key(char const Letter)
		{
			if (in_closed_range('p', Letter, 'y'))
				return { static_cast<WORD>(VK_NUMPAD0 + (Letter - 'p')), 0, static_cast<wchar_t>(L'0' + (Letter - 'p')) };

			switch (Letter)
			{
			case 'M': return { VK_RETURN,   ENHANCED_KEY, L'\r' };
			case 'j': return { VK_MULTIPLY, 0,            L'*' };
			case 'k': return { VK_ADD,      0,            L'+' };
			case 'm': return { VK_SUBTRACT, 0,            L'-' };
			case 'n': return { VK_DECIMAL,  0,            L'.' };
			case 'o': return { VK_DIVIDE,   ENHANCED_KEY, L'/' };
			default:  return {};
			}
		}

		// https://sw.kovidgoyal.net/kitty/keyboard-protocol/#functional-key-definitions
		key_info get_functional_key(unsigned const Code)
		{
			if (in_closed_range(57376u, Code, 57387u))
				return { static_cast<WORD>(VK_F13 + (Code - 57376)) };

			if (in_closed_range(57399u, Code, 57408u))
				return { static_cast<WORD>(VK_NUMPAD0 + (Code - 57399)), 0, static_cast<wchar_t>(L'0' + (Code - 57399)) };

			switch (Code)
			{
			case 9:     return { VK_TAB,              0,            L'\t' };
			case 13:    return { VK_RETURN,           0,            L'\r' };
			case 27:    return { VK_ESCAPE,           0,            L'\x1B' };
			case 8:
			case 127:   return { VK_BACK,             0,            L'\b' };
			case 57358: return { VK_CAPITAL };
			case 57359: return { VK_SCROLL };
			case 57360: return { VK_NUMLOCK,          ENHANCED_KEY };
			case 57361: return { VK_SNAPSHOT,         ENHANCED_KEY };
			case 57362: return { VK_PAUSE };
			case 57363: return { VK_APPS,             ENHANCED_KEY };
			case 57409: return { VK_DECIMAL,          0,            L'.' };
			case 57410: return { VK_DIVIDE,           ENHANCED_KEY, L'/' };
			case 57411: return { VK_MULTIPLY,         0,            L'*' };
			case 57412: return { VK_SUBTRACT,         0,            L'-' };
			case 57413: return { VK_ADD,              0,            L'+' };
			case 57414: return { VK_RETURN,           ENHANCED_KEY, L'\r' };
			// The numeric keypad without NumLock. Same keys as the dedicated ones, but not enhanced.
			case 57417: return { VK_LEFT };
			case 57418: return { VK_RIGHT };
			case 57419: return { VK_UP };
			case 57420: return { VK_DOWN };
			case 57421: return { VK_PRIOR };
			case 57422: return { VK_NEXT };
			case 57423: return { VK_HOME };
			case 57424: return { VK_END };
			case 57425: return { VK_INSERT };
			case 57426: return { VK_DELETE };
			case 57427: return { VK_CLEAR };
			case 57428:
			case 57429:
			case 57430: return { VK_MEDIA_PLAY_PAUSE, ENHANCED_KEY };
			case 57432: return { VK_MEDIA_STOP,       ENHANCED_KEY };
			case 57435: return { VK_MEDIA_NEXT_TRACK, ENHANCED_KEY };
			case 57436: return { VK_MEDIA_PREV_TRACK, ENHANCED_KEY };
			case 57438: return { VK_VOLUME_DOWN,      ENHANCED_KEY };
			case 57439: return { VK_VOLUME_UP,        ENHANCED_KEY };
			case 57440: return { VK_VOLUME_MUTE,      ENHANCED_KEY };
			// Right Shift is not enhanced in Windows either
			case 57441:
			case 57447: return { VK_SHIFT };
			case 57442: return { VK_CONTROL };
			case 57448: return { VK_CONTROL,          ENHANCED_KEY };
			case 57443: return { VK_MENU };
			case 57449: return { VK_MENU,             ENHANCED_KEY };
			case 57444: return { VK_LWIN,             ENHANCED_KEY };
			case 57450: return { VK_RWIN,             ENHANCED_KEY };
			default:    return {};
			}
		}

		// What Windows puts into UnicodeChar if Ctrl is pressed
		wchar_t get_char(WORD const Key, wchar_t const Char, DWORD const State)
		{
			if (!(State & ctrl_state) || !Key)
				return Char;

			if (State & alt_state)
				return {};

			if (in_closed_range(static_cast<WORD>(L'A'), Key, static_cast<WORD>(L'Z')))
				return Key - L'A' + 1;

			switch (Key)
			{
			case VK_RETURN: return L'\n';
			case VK_BACK:   return L'\x7F';
			case VK_ESCAPE:
			case VK_OEM_4:  return L'\x1B';
			case VK_OEM_5:  return L'\x1C';
			case VK_OEM_6:  return L'\x1D';
			case VK_SPACE:  return L' ';
			default:        return {};
			}
		}

		bool is_character(unsigned const Code)
		{
			return
				Code >= L' ' &&
				!in_closed_range(0x7Fu, Code, 0x9Fu) &&
				!in_closed_range(0xD800u, Code, 0xDFFFu) &&
				// The protocol uses it for functional keys
				!in_closed_range(0xE000u, Code, 0xF8FFu) &&
				Code <= 0x10FFFF;
		}

		// "1:2;3;:4" -> { { 1, 2 }, { 3 }, { default, 4 } }
		class csi_parameters
		{
		public:
			explicit csi_parameters(std::string_view const Str):
				m_Values(1, std::vector<std::optional<unsigned>>(1))
			{
				for (const auto Char: Str)
				{
					if (Char == ';')
						m_Values.emplace_back(1);
					else if (Char == ':')
						m_Values.back().emplace_back();
					else if (in_closed_range('0', Char, '9'))
					{
						auto& Value = m_Values.back().back();
						Value = std::min(Value.value_or(0) * 10 + (Char - '0'), 99'999'999u);
					}
					else
						m_IsValid = false;
				}
			}

			[[nodiscard]]
			bool is_valid() const { return m_IsValid; }

			[[nodiscard]]
			size_t size() const { return m_Values.size(); }

			[[nodiscard]]
			size_t size(size_t const Index) const
			{
				return Index < size()? m_Values[Index].size() : 0;
			}

			[[nodiscard]]
			std::optional<unsigned> find(size_t const Index, size_t const SubIndex) const
			{
				return SubIndex < size(Index)? m_Values[Index][SubIndex] : std::nullopt;
			}

			[[nodiscard]]
			unsigned get(size_t const Index, unsigned const Default = 0) const
			{
				return find(Index, 0).value_or(Default);
			}

			[[nodiscard]]
			unsigned modifiers() const
			{
				return std::max(get(1, 1), 1u) - 1;
			}

		private:
			std::vector<std::vector<std::optional<unsigned>>> m_Values;
			bool m_IsValid{ true };
		};
	}

	WORD key_to_scan_code(int const Key)
	{
		return get_scan_code(Key);
	}

	wchar_t key_to_character(int const Key, bool const Shift)
	{
		if (!Key)
			return {};

		for (unsigned i = L' '; i != 0x7F; ++i)
		{
			if (const auto Info = get_ascii_key(i); Info.Key == Key && (Info.State == SHIFT_PRESSED) == Shift)
				return Info.Char;
		}

		if (Shift)
			return {};

		for (const unsigned i: { '\b', '\t', '\r', '\x1B' })
		{
			if (const auto Info = get_functional_key(i); Info.Key == Key)
				return Info.Char;
		}

		// The numeric keypad
		for (unsigned i = 57399; i != 57414; ++i)
		{
			if (const auto Info = get_functional_key(i); Info.Key == Key)
				return Info.Char;
		}

		return {};
	}

	std::pair<WORD, DWORD> character_to_key(wchar_t const Char)
	{
		if (any_of(Char, L'\b', L'\t', L'\r', L'\x1B'))
			return { get_functional_key(Char).Key, 0 };

		if (in_closed_range(L'\x01', Char, L'\x1A'))
			return { static_cast<WORD>(L'A' + Char - 1), LEFT_CTRL_PRESSED };

		const auto Info = get_ascii_key(Char);
		return { Info.Key, Info.State };
	}

	void input_decoder::set_erase_character(char const Char)
	{
		m_EraseCharacter = Char;
	}

	void input_decoder::reset()
	{
		input_decoder New;
		New.m_EraseCharacter = m_EraseCharacter;
		New.Records = std::move(Records);
		*this = std::move(New);
	}

	void input_decoder::expect_cursor_report()
	{
		m_CursorReportExpected = true;
		m_CursorReport.reset();
	}

	std::optional<point> input_decoder::take_cursor_report()
	{
		return std::exchange(m_CursorReport, {});
	}

	void input_decoder::expect_reports()
	{
		m_ReportsExpected = true;
		m_PartialReports.clear();
		m_Reports.reset();
	}

	std::optional<std::string> input_decoder::take_reports()
	{
		return std::exchange(m_Reports, {});
	}

	bool input_decoder::are_releases_reported() const
	{
		return m_ReleasesReported;
	}

	static bool is_ambiguous(std::string_view const Data)
	{
		return any_of(Data, "\x1B"sv, "\x1B["sv, "\x1BO"sv, "\x1B]"sv, "\x1BP"sv, "\x1B\x1B"sv, "\x1B\x1B["sv, "\x1B\x1BO"sv);
	}

	std::optional<clock::time_point> input_decoder::deadline() const
	{
		if (!m_Since)
			return {};

		// In the ambiguous case m_Now is the time of the last byte
		return !m_DiscardCsi && is_ambiguous(m_Data)?
			m_Now + ambiguous_timeout :
			*m_Since + incomplete_timeout;
	}

	void input_decoder::feed(std::string_view const Data, clock::time_point const Now)
	{
		if (Data.empty())
			return;

		// If we are late, the rest of a sequence is still the rest of that sequence, but anything else is a separate key
		if (m_Data == "\x1B"sv && none_of(Data.front(), '[', 'O'))
			expire(Now);

		m_Now = Now;
		m_Data += Data;

		size_t Consumed = 0;

		while (Consumed != m_Data.size())
		{
			const auto Size = parse(std::string_view(m_Data).substr(Consumed));
			if (!Size)
				break;

			Consumed += Size;
		}

		if (Consumed)
			m_Since.reset();

		m_Data.erase(0, Consumed);

		if (m_Data.empty() && !m_DiscardCsi)
			m_Since.reset();
		else if (!m_Since)
			m_Since = Now;
	}

	void input_decoder::expire(clock::time_point const Now)
	{
		if (const auto Deadline = deadline(); !Deadline || Now < *Deadline)
			return;

		m_Since.reset();
		m_DiscardCsi = false;

		auto Data = std::exchange(m_Data, {});

		if (is_ambiguous(Data))
		{
			if (Data.starts_with("\x1B\x1B"sv))
			{
				character(L'\x1B', 0);
				Data.erase(0, 1);
			}

			if (Data.size() == 1)
				character(L'\x1B', 0);
			else
				character(static_cast<wchar_t>(Data[1]), LEFT_ALT_PRESSED);
		}
		else if (!Data.empty() && Data.front() != '\x1B')
		{
			// A part of a character
			character(replacement_character, 0);
		}

		// Otherwise it is a part of a sequence. The user did not type that.
	}

	// All parse* functions return the number of consumed bytes or 0 if there is not enough data
	size_t input_decoder::parse(std::string_view const Data)
	{
		if (m_DiscardCsi)
		{
			if (in_closed_range('\x20', Data.front(), '\x3F'))
				return 1;

			m_DiscardCsi = false;

			if (in_closed_range('\x40', Data.front(), '\x7E'))
				return 1;
		}

		return Data.front() == '\x1B'?
			parse_escape(Data) :
			parse_character(Data, 0, 0);
	}

	// A response: OSC or DCS, up to BEL or ST
	static size_t skip_string(std::string_view const Data)
	{
		for (size_t i = 2; i != Data.size(); ++i)
		{
			if (Data[i] == '\a')
				return i + 1;

			if (Data[i] == '\x1B')
			{
				if (i + 1 == Data.size())
					return 0;

				return Data[i + 1] == '\\'? i + 2 : i;
			}

			if (Data[i] < ' ' || i == max_string_size)
				return i;
		}

		return 0;
	}

	size_t input_decoder::parse_escape(std::string_view const Data)
	{
		if (Data.size() == 1)
			return 0;

		switch (Data[1])
		{
		case '[':
			return parse_csi(Data, 2, 0);

		case 'O':
			return parse_ss3(Data, 2, 0);

		case ']':
		case 'P':
			if (Data.size() == 2)
				return 0;

			if (in_closed_range('0', Data[2], '9') || (Data[1] == 'P' && ">+$!"sv.contains(Data[2])))
			{
				const auto Size = skip_string(Data);

				// Without the terminator it is either incomplete or interrupted
				if (auto Str = Data.substr(0, Size); m_ReportsExpected && Data[1] == ']' && (Str.ends_with('\a') || Str.ends_with("\x1B\\"sv)))
				{
					Str.remove_suffix(Str.back() == '\a'? 1 : 2);
					m_PartialReports.append(Str).append("\x1B\\"sv);
				}

				return Size;
			}

			break;

		case '\x1B':
			if (Data.size() == 2)
				return 0;

			// Some terminals prepend ESC to the whole sequence if Alt is pressed
			if (Data[2] == '[')
				return parse_csi(Data, 3, LEFT_ALT_PRESSED);

			if (Data[2] == 'O')
				return parse_ss3(Data, 3, LEFT_ALT_PRESSED);

			character(L'\x1B', 0);
			return 1;
		}

		return parse_character(Data, 1, LEFT_ALT_PRESSED);
	}

	size_t input_decoder::parse_csi(std::string_view const Data, size_t const Offset, DWORD const State)
	{
		const auto Body = Data.substr(Offset);

		if (Body.empty())
			return 0;

		// Linux console: CSI [ A - CSI [ E are F1 - F5
		if (Body.front() == '[')
		{
			if (Body.size() == 1)
				return 0;

			if (!in_closed_range('A', Body[1], 'E'))
				return Offset + 1;

			key_press(VK_F1 + (Body[1] - 'A'), {}, State);
			return Offset + 2;
		}

		// The old mouse protocol, in case the new one is not supported: CSI M <button + 32> <x + 32> <y + 32>
		if (Body.front() == 'M')
		{
			for (size_t i = 1; i != 4; ++i)
			{
				if (i == Body.size())
					return 0;

				// Something else started
				if (Body[i] < ' ')
					return Offset + i;
			}

			const unsigned
				Code = static_cast<unsigned char>(Body[1]) - ' ',
				X = static_cast<unsigned char>(Body[2]) - ' ',
				Y = static_cast<unsigned char>(Body[3]) - ' ';

			const auto IsRelease = (Code & 0b11100011) == 3;
			mouse(Code, X, Y, IsRelease, IsRelease);
			return Offset + 4;
		}

		for (size_t i = 0; i != Body.size(); ++i)
		{
			if (in_closed_range('\x40', Body[i], '\x7E'))
			{
				csi(Body.substr(0, i), Body[i], State);
				return Offset + i + 1;
			}

			// Something else started, this one will never end
			if (!in_closed_range('\x20', Body[i], '\x3F'))
				return Offset + i;

			if (i == max_csi_size)
			{
				m_DiscardCsi = true;
				return Offset + i;
			}
		}

		return 0;
	}

	size_t input_decoder::parse_ss3(std::string_view const Data, size_t const Offset, DWORD const State)
	{
		if (Data.size() == Offset)
			return 0;

		for (const auto& Key: { get_letter_key(Data[Offset]), get_keypad_key(Data[Offset]) })
		{
			if (!Key.Key)
				continue;

			key_press(Key.Key, Key.Char, State | Key.State);
			return Offset + 1;
		}

		// Alt+O and then something else
		return parse_character(Data, Offset - 1, LEFT_ALT_PRESSED);
	}

	size_t input_decoder::parse_character(std::string_view const Data, size_t const Offset, DWORD const State)
	{
		wchar_t Char;
		const auto Size = decode_utf8(Data.substr(Offset), Char);
		if (!Size)
			return 0;

		character(Char, State);
		return Offset + Size;
	}

	void input_decoder::character(wchar_t const Char, DWORD const State)
	{
		const auto ctrl = [&](int const Key)
		{
			const auto FullState = State | LEFT_CTRL_PRESSED;
			key_press(Key, get_char(Key, {}, FullState), FullState);
		};

		switch (Char)
		{
		case L'\0':   return ctrl(VK_SPACE);
		case L'\t':   return key_press(VK_TAB, Char, State);
		case L'\r':   return key_press(VK_RETURN, Char, State);
		case L'\x1B': return key_press(VK_ESCAPE, Char, State);
		case L'\x1C': return ctrl(VK_OEM_5);
		case L'\x1D': return ctrl(VK_OEM_6);
		case L'\x1E': return ctrl(L'6');
		case L'\x1F': return ctrl(VK_OEM_2);
		case L'\x7F': return key_press(VK_BACK, L'\b', State);

		case L'\b':
			if (m_EraseCharacter == '\b')
				return key_press(VK_BACK, L'\b', State);
			break;
		}

		if (Char < L' ')
			return ctrl(L'A' + Char - 1);

		// C1. They make no sense in the input.
		if (in_closed_range(L'\u0080', Char, L'\u009F'))
			return;

		const auto Key = get_ascii_key(Char);
		key_press(Key.Key, Char, State | Key.State);
	}

	void input_decoder::key(bool const Down, WORD const Key, wchar_t const Char, DWORD const State)
	{
		INPUT_RECORD Record{};
		Record.EventType = KEY_EVENT;
		auto& KeyEvent = Record.Event.KeyEvent;
		KeyEvent.bKeyDown = Down;
		KeyEvent.wRepeatCount = 1;
		KeyEvent.wVirtualKeyCode = Key;
		KeyEvent.wVirtualScanCode = get_scan_code(Key);
		KeyEvent.uChar.UnicodeChar = Char;
		KeyEvent.dwControlKeyState = State;
		Records.emplace_back(Record);
	}

	void input_decoder::key_press(WORD const Key, wchar_t const Char, DWORD const State)
	{
		key(true, Key, Char, State);
		// Nobody will tell us when the modifiers are released.
		// If they were still here, Far would consider them pressed until the next event.
		key(false, Key, Char, State & ENHANCED_KEY);
	}

	void input_decoder::key_event(WORD const Key, wchar_t const Char, DWORD const State, std::optional<unsigned> const Event)
	{
		if (Event)
			m_ReleasesReported = true;

		if (!m_ReleasesReported)
			return key_press(Key, Char, State);

		switch (Event.value_or(event_press))
		{
		case event_press:
		case event_repeat:
			return key(true, Key, Char, State);

		case event_release:
			return key(false, Key, Char, State);
		}
	}

	DWORD input_decoder::control_state(unsigned const Modifiers) const
	{
		DWORD State = 0;

		if (Modifiers & mod_shift)
			State |= SHIFT_PRESSED;

		// Here left and right are the same, but the events of the modifiers themselves can tell them apart
		if (Modifiers & mod_ctrl)
			State |= (m_RightCtrl? RIGHT_CTRL_PRESSED : 0) | (m_LeftCtrl || !m_RightCtrl? LEFT_CTRL_PRESSED : 0);

		if (Modifiers & (mod_alt | mod_meta))
			State |= (m_RightAlt? RIGHT_ALT_PRESSED : 0) | (m_LeftAlt || !m_RightAlt? LEFT_ALT_PRESSED : 0);

		if (Modifiers & mod_caps)
			State |= CAPSLOCK_ON;

		if (Modifiers & mod_num)
			State |= NUMLOCK_ON;

		return State;
	}

	void input_decoder::csi(std::string_view const Parameters, char const Final, DWORD const State)
	{
		if (Parameters.starts_with('<') && any_of(Final, 'M', 'm'))
		{
			const csi_parameters Values(Parameters.substr(1));
			if (Values.is_valid() && Values.size() == 3)
				mouse(Values.get(0), Values.get(1), Values.get(2), Final == 'm', false);

			return;
		}

		// The response to our query
		if (Parameters.starts_with('?') && Final == 'u')
		{
			if (const csi_parameters Values(Parameters.substr(1)); Values.is_valid())
				m_ReleasesReported = (Values.get(0) & 0b10) != 0;

			return;
		}

		if (m_ReportsExpected && Parameters.starts_with('?'))
		{
			if (Final == 'c')
			{
				m_ReportsExpected = false;
				m_Reports = std::exchange(m_PartialReports, {});
				return;
			}

			if (Final == 'y' && Parameters.ends_with('$'))
			{
				m_PartialReports.append("\x1B["sv).append(Parameters).push_back(Final);
				return;
			}
		}

		const csi_parameters Values(Parameters);
		if (!Values.is_valid())
			return;

		// In the first row it looks exactly like F3 with modifiers, so the only way to tell is to know that we are waiting for it
		if (Final == 'R' && m_CursorReportExpected && Values.size() == 2 && Values.get(0) && Values.get(1))
		{
			m_CursorReportExpected = false;
			m_CursorReport = point{ static_cast<int>(Values.get(1)) - 1, static_cast<int>(Values.get(0)) - 1 };
			return;
		}

		const auto Modifiers = Values.modifiers();

		switch (Final)
		{
		case 'I':
		case 'O':
			if (Parameters.empty())
			{
				// Whatever happens to them when we are not in focus will not be reported
				m_LeftCtrl = m_RightCtrl = m_LeftAlt = m_RightAlt = false;
				m_Buttons = 0;

				INPUT_RECORD Record{};
				Record.EventType = FOCUS_EVENT;
				Record.Event.FocusEvent.bSetFocus = Final == 'I';
				Records.emplace_back(Record);
			}
			return;

		case 'Z':
			return key_press(VK_TAB, L'\t', State | SHIFT_PRESSED | control_state(Modifiers));

		case 'u':
			return csi_u(Parameters, State);

		case '~':
			// modifyOtherKeys: CSI 27 ; <modifiers> ; <code> ~
			if (Values.get(0) == 27 && Values.size() == 3)
			{
				const auto Code = Values.get(2);
				if (Modifiers & mod_unsupported)
					return;

				const auto FunctionalKey = Code < 0x80? get_functional_key(Code) : key_info{};
				if (!FunctionalKey.Key && !is_character(Code))
					return;

				const auto Key = FunctionalKey.Key? FunctionalKey : get_ascii_key(Code);
				const auto FullState = State | Key.State | control_state(Modifiers);
				return key_press(Key.Key, get_char(Key.Key, Key.Char, FullState), FullState);
			}
			break;
		}

		const auto Key =
			Final == '~'? get_tilde_key(Values.get(0)) :
			// Otherwise it is something else, e.g. the cursor position
			Values.get(0, 1) == 1? get_letter_key(Final) :
			key_info{};

		if (Key.Key && !(Modifiers & mod_unsupported))
			key_event(Key.Key, {}, State | Key.State | control_state(Modifiers), Values.find(1, 1));
	}

	// CSI <code>:<shifted>:<base> ; <modifiers>:<event> ; <text>:<text>... u
	void input_decoder::csi_u(std::string_view const Parameters, DWORD const State)
	{
		const csi_parameters Values(Parameters);

		const auto Code = Values.get(0);
		auto Modifiers = Values.modifiers();
		const auto Event = Values.find(1, 1);
		const auto IsDown = Event != event_release;

		if (const auto Key = get_functional_key(Code); Key.Key)
		{
			const auto IsRight = (Key.State & ENHANCED_KEY) != 0;

			// Not all terminals include the key that has just been pressed or exclude the one that has just been released
			const auto set = [&](unsigned const Modifier, bool const IsSet)
			{
				Modifiers = (Modifiers & ~Modifier) | (IsSet? Modifier : 0);
			};

			switch (Key.Key)
			{
			case VK_SHIFT:
				set(mod_shift, IsDown);
				break;

			case VK_CONTROL:
				(IsRight? m_RightCtrl : m_LeftCtrl) = IsDown;
				set(mod_ctrl, m_LeftCtrl || m_RightCtrl);
				break;

			case VK_MENU:
				(IsRight? m_RightAlt : m_LeftAlt) = IsDown;
				set(mod_alt | mod_meta, m_LeftAlt || m_RightAlt);
				break;

			case VK_LWIN:
			case VK_RWIN:
				Modifiers &= ~mod_super;
				break;
			}

			if (Modifiers & mod_unsupported && none_of(Key.Key, VK_SHIFT, VK_CONTROL, VK_MENU))
				return;

			const auto FullState = State | Key.State | control_state(Modifiers);
			key_event(Key.Key, get_char(Key.Key, Key.Char, FullState), FullState, Event);
			return;
		}

		const auto text = [&](size_t const From)
		{
			if (!IsDown)
				return;

			for (size_t i = From; i < Values.size(2); ++i)
			{
				if (const auto Char = Values.find(2, i).value_or(0); is_character(Char))
					key_press(0, static_cast<wchar_t>(Char), 0);
			}
		};

		// Only the text, e.g. from an input method
		if (!Code)
			return text(0);

		if (!is_character(Code) || Modifiers & mod_unsupported)
			return;

		// The code is the character without Shift in the current layout, the base is the same key in the US one
		const auto Key = get_ascii_key(Code < 0x80? Code : Values.find(0, 2).value_or(0)).Key;

		const auto Char = [&]
		{
			if (const auto Text = Values.get(2); is_character(Text))
				return static_cast<wchar_t>(Text);

			if (const auto Shifted = Values.find(0, 1).value_or(0); Modifiers & mod_shift && is_character(Shifted))
				return static_cast<wchar_t>(Shifted);

			return static_cast<wchar_t>(Code);
		}();

		const auto FullState = State | control_state(Modifiers);
		key_event(Key, get_char(Key, Char, FullState), FullState, Event);
		text(1);
	}

	void input_decoder::mouse(unsigned const Code, unsigned const X, unsigned const Y, bool const Released, bool const AnyButton)
	{
		enum: unsigned
		{
			flag_shift  = 1 << 2,
			flag_alt    = 1 << 3,
			flag_ctrl   = 1 << 4,
			flag_motion = 1 << 5,
			flag_wheel  = 1 << 6,
			flag_extra  = 1 << 7,
		};

		// The coordinates start from 1
		if (!X || !Y || Code > 0xFF)
			return;

		const auto to_coordinate = [](unsigned const Value)
		{
			return static_cast<SHORT>(std::min(Value - 1, static_cast<unsigned>(std::numeric_limits<SHORT>::max())));
		};

		INPUT_RECORD Record{};
		Record.EventType = MOUSE_EVENT;
		auto& Event = Record.Event.MouseEvent;
		Event.dwMousePosition = { to_coordinate(X), to_coordinate(Y) };
		Event.dwControlKeyState = control_state(
			(Code & flag_shift? mod_shift : 0) |
			(Code & flag_alt? mod_alt : 0) |
			(Code & flag_ctrl? mod_ctrl : 0)
		);

		const auto Index = Code & 0b11;

		if (Code & flag_wheel)
		{
			if (Released || Code & flag_extra)
				return;

			// Up, down, left, right. In Windows up and right are positive.
			const auto Delta = any_of(Index, 0u, 3u)? WHEEL_DELTA : -WHEEL_DELTA;
			Event.dwButtonState = static_cast<DWORD>(static_cast<WORD>(Delta)) << 16 | m_Buttons;
			Event.dwEventFlags = Index < 2? MOUSE_WHEELED : MOUSE_HWHEELED;
			Records.emplace_back(Record);
			return;
		}

		static constexpr DWORD
			Buttons[]{ FROM_LEFT_1ST_BUTTON_PRESSED, FROM_LEFT_2ND_BUTTON_PRESSED, RIGHTMOST_BUTTON_PRESSED, 0 },
			ExtraButtons[]{ FROM_LEFT_3RD_BUTTON_PRESSED, FROM_LEFT_4TH_BUTTON_PRESSED, 0, 0 };

		const auto Button = (Code & flag_extra? ExtraButtons : Buttons)[Index];

		if (Code & flag_motion)
		{
			// The press or the release could have happened outside of the window
			m_Buttons = Button? m_Buttons | Button : 0;
			m_LastClick = {};
			Event.dwEventFlags = MOUSE_MOVED;
		}
		else if (Released)
		{
			m_Buttons = AnyButton? 0 : m_Buttons & ~Button;
		}
		else
		{
			if (!Button)
				return;

			m_Buttons |= Button;

			if (
				m_LastClick.Button == Button &&
				m_LastClick.Position.X == Event.dwMousePosition.X &&
				m_LastClick.Position.Y == Event.dwMousePosition.Y &&
				m_Now - m_LastClick.Time <= get_double_click_time()
			)
			{
				Event.dwEventFlags = DOUBLE_CLICK;
				m_LastClick = {};
			}
			else
			{
				m_LastClick.Button = Button;
				m_LastClick.Position = Event.dwMousePosition;
				m_LastClick.Time = m_Now;
			}
		}

		Event.dwButtonState = m_Buttons;
		Records.emplace_back(Record);
	}

	//------------------------------------------------------------------------

	namespace
	{
		constexpr DWORD
			termios_modes = ENABLE_PROCESSED_INPUT | ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT,
			// The last ones have no effect
			input_modes = termios_modes | ENABLE_WINDOW_INPUT | ENABLE_MOUSE_INPUT | ENABLE_EXTENDED_FLAGS | ENABLE_QUICK_EDIT_MODE | ENABLE_INSERT_MODE | ENABLE_AUTO_POSITION,
			output_modes = ENABLE_PROCESSED_OUTPUT | ENABLE_WRAP_AT_EOL_OUTPUT;

		constexpr auto
			// Save the title, report focus changes
			enter_basic = "\x1B[22;2t\x1B[?1004h"sv,
			leave_basic = "\x1B[?1004l\x1B[23;2t"sv,
			// The contents and the cursor of the main screen stay as they are
			enter_alternate_screen = "\x1B[?1049h"sv,
			leave_alternate_screen = "\x1B[?1049l"sv,
			// A known state: no attributes, no margins, nothing on the screen, the cursor is at the top left
			reset_screen = "\x1B[m\x1B[r\x1B[2J\x1B[H"sv,
			// We can be killed in the middle of anything: cancel the incomplete sequence and the synchronized update,
			// enable the wrapping and show the cursor
			cancel_output = "\x18\x1B[?2026l\x1B[?7h\x1B[?25h"sv,
			reset_cursor_shape = "\x1B[0 q"sv,
			// xterm: distinguish Ctrl+Enter etc. kitty: report everything, including releases and modifiers; tell if it worked.
			enter_keyboard = "\x1B[>4;1m\x1B[>31u\x1B[?u"sv,
			leave_keyboard = "\x1B[<u\x1B[>4m"sv,
			// Buttons, drag, all the moves, decimal coordinates
			enter_mouse = "\x1B[?1000h\x1B[?1002h\x1B[?1003h\x1B[?1006h"sv,
			leave_mouse = "\x1B[?1006l\x1B[?1003l\x1B[?1002l\x1B[?1000l"sv;

		// The terminal must be restored even if the process is being killed, so all of this is used in signal handlers:
		// no locks, no allocations, nothing but async-signal-safe functions.
		struct
		{
			// The terminal is in our mode
			volatile sig_atomic_t Active;
			// It was until we were stopped
			volatile sig_atomic_t Suspended;
			volatile sig_atomic_t Resized;
			// Whatever was on the screen is not there anymore
			volatile sig_atomic_t Redraw;
			volatile sig_atomic_t ScreenId;
			volatile sig_atomic_t Vt;
			volatile sig_atomic_t Keyboard;
			volatile sig_atomic_t Mouse;
			// A forked child inherits the state, but the terminal is not its responsibility
			pid_t Owner;
			termios Initial;
			termios Raw;
			// Wakes up everyone who is waiting for the input
			int Event;
		}
		s_Session{ .Event = -1 };

		// A sequence that has to be available in signal handlers
		class stored_sequence
		{
		public:
			bool set(std::string_view const Str)
			{
				if (Str.size() > m_Data.size())
				{
					errno = ENOBUFS;
					return false;
				}

				// An interrupted update must not look like a complete sequence
				m_Size = 0;
				std::ranges::copy(Str, m_Data.begin());
				m_Size = Str.size();
				return true;
			}

			void clear() { m_Size = 0; }

			std::string_view get() const { return { m_Data.data(), m_Size }; }

		private:
			// OSC 4 ; 255 ; rgb:ffff/ffff/ffff ST for every color and some spare room
			std::array<char, 256 * 32> m_Data;
			std::atomic<size_t> m_Size;
			static_assert(std::atomic<size_t>::is_always_lock_free);
		}
		s_Palette, s_OriginalPalette;

		bool ensure_event()
		{
			if (s_Session.Event < 0)
				s_Session.Event = make_event();

			return s_Session.Event >= 0;
		}

		void set_event()
		{
			const uint64_t Value = 1;
			// The only possible error is an overflow, i.e. it is already set
			[[maybe_unused]] const auto Result = ::write(s_Session.Event, &Value, sizeof(Value));
		}

		void reset_event()
		{
#ifdef __APPLE__
			// See open_event
			for (;;)
			{
				uint64_t Values[64];
				const auto Result = ::read(s_Session.Event, Values, sizeof(Values));
				if (!Result || (Result < 0 && errno != EINTR))
					return;
			}
#else
			uint64_t Value;
			// The only possible error is that it is not set
			[[maybe_unused]] const auto Result = ::read(s_Session.Event, &Value, sizeof(Value));
#endif
		}

		int set_attributes(int const Action, termios const& Attributes)
		{
			int Result;
			do
				Result = tcsetattr(STDIN_FILENO, Action, &Attributes);
			while (Result < 0 && errno == EINTR);
			return Result;
		}

		void write_mouse_sequence(bool const Enable)
		{
			if (s_Session.Vt)
				write_bytes(STDOUT_FILENO, Enable? enter_mouse : leave_mouse);
		}

		void write_reset_screen()
		{
			write_bytes(STDOUT_FILENO, reset_screen);
			s_Session.ScreenId = s_Session.ScreenId == std::numeric_limits<sig_atomic_t>::max()? 1 : s_Session.ScreenId + 1;
		}

		void write_enter_sequences()
		{
			if (!s_Session.Vt)
				return;

			write_bytes(STDOUT_FILENO, enter_basic);

			// Before the keyboard: kitty keeps its mode separately for each screen
			write_bytes(STDOUT_FILENO, enter_alternate_screen);
			write_reset_screen();

			if (s_Session.Keyboard)
				write_bytes(STDOUT_FILENO, enter_keyboard);

			// Empty in a new session
			write_bytes(STDOUT_FILENO, s_Palette.get());

			if (s_Session.Mouse)
				write_mouse_sequence(true);
		}

		void leave_session()
		{
			if (!s_Session.Active || s_Session.Owner != getpid())
				return;

			s_Session.Active = false;

			if (s_Session.Vt)
			{
				write_bytes(STDOUT_FILENO, cancel_output);
				write_mouse_sequence(false);
				write_bytes(STDOUT_FILENO, s_OriginalPalette.get());

				if (s_Session.Keyboard)
				{
					write_bytes(STDOUT_FILENO, leave_keyboard);
					write_bytes(STDOUT_FILENO, reset_cursor_shape);
				}

				// If the terminal has no alternate screen, at least do not leave a mess
				write_bytes(STDOUT_FILENO, reset_screen);
				write_bytes(STDOUT_FILENO, leave_alternate_screen);
				write_bytes(STDOUT_FILENO, leave_basic);
			}

			// Flush: the reports that have already been sent would become garbage in the command line
			set_attributes(TCSAFLUSH, s_Session.Initial);
		}

		void resume_session()
		{
			// "fg" sends SIGCONT again, so if we are in the background there will be another chance
			if (s_Session.Owner != getpid() || tcgetpgrp(STDIN_FILENO) != getpgrp())
				return;

			if (s_Session.Suspended)
			{
				s_Session.Suspended = false;
				s_Session.Active = true;
				set_attributes(TCSANOW, s_Session.Raw);
				write_enter_sequences();
			}
			else if (s_Session.Active)
			{
				// It was SIGSTOP. Nobody could prepare for that, but the shell could have changed the mode and written something.
				set_attributes(TCSANOW, s_Session.Raw);

				// If it was in the middle of a sequence, that one has to be finished first
				if (s_Session.Vt && !s_Writing)
					write_reset_screen();
			}

			s_Session.Redraw = true;
			s_Session.Resized = true;
			set_event();
		}

		void on_resize(int)
		{
			const auto Errno = errno;
			s_Session.Resized = true;
			set_event();
			errno = Errno;
		}

		void on_continue(int)
		{
			const auto Errno = errno;
			resume_session();
			errno = Errno;
		}

		void on_stop(int const Signal)
		{
			if (s_Writing)
			{
				s_StopPending = true;
				return;
			}

			const auto Errno = errno;

			if (s_Session.Active && s_Session.Owner == getpid())
			{
				leave_session();
				s_Session.Suspended = true;
			}

			// Now stop for real
			struct sigaction Default{}, Ours;
			Default.sa_handler = SIG_DFL;
			sigaction(Signal, &Default, &Ours);

			raise(Signal);

			sigset_t Signals, Saved;
			sigemptyset(&Signals);
			sigaddset(&Signals, Signal);
			pthread_sigmask(SIG_UNBLOCK, &Signals, &Saved);
			// Zzz...
			pthread_sigmask(SIG_SETMASK, &Saved, {});

			sigaction(Signal, &Ours, {});

			// The system does not stop orphaned process groups, so SIGCONT might never come
			resume_session();

			errno = Errno;
		}

		void on_fatal(int const Signal, siginfo_t* const Info, void*)
		{
			leave_session();

			// We handle only what was not handled by anyone else, so there is nobody to forward it to
			struct sigaction Default{};
			Default.sa_handler = SIG_DFL;
			sigaction(Signal, &Default, {});

			// A real fault will happen again as soon as we return
#ifdef __APPLE__
			// Here SI_USER & co are positive, but still greater than the codes of real faults
			if (Info->si_code <= 0 || Info->si_code >= SI_USER || none_of(Signal, SIGBUS, SIGFPE, SIGILL, SIGSEGV, SIGTRAP))
#else
			if (Info->si_code <= 0 || none_of(Signal, SIGBUS, SIGFPE, SIGILL, SIGSEGV))
#endif
				raise(Signal);
		}

		struct
		{
			int Signal;
			bool Installed;
			struct sigaction Previous;
		}
		s_Signals[]
		{
			{ SIGWINCH }, { SIGCONT }, { SIGTSTP },
			{ SIGHUP }, { SIGINT }, { SIGQUIT }, { SIGTERM },
			{ SIGABRT }, { SIGBUS }, { SIGFPE }, { SIGILL }, { SIGSEGV },
#ifdef __APPLE__
			// __builtin_trap, including the assertions in libc++
			{ SIGTRAP },
#endif
		};

		void install_handlers()
		{
			for (auto& i: s_Signals)
			{
				if (i.Installed || sigaction(i.Signal, {}, &i.Previous))
					continue;

				// E.g. nohup or a crash handler
				if (i.Signal != SIGWINCH && (i.Previous.sa_flags & SA_SIGINFO || i.Previous.sa_handler != SIG_DFL))
					continue;

				struct sigaction Action{};
				sigfillset(&Action.sa_mask);
				Action.sa_flags = SA_RESTART;

				switch (i.Signal)
				{
				case SIGWINCH:
					Action.sa_handler = on_resize;
					break;

				case SIGCONT:
					Action.sa_handler = on_continue;
					break;

				case SIGTSTP:
					Action.sa_handler = on_stop;
					break;

				default:
					Action.sa_flags |= SA_SIGINFO;
					Action.sa_sigaction = on_fatal;
					break;
				}

				i.Installed = !sigaction(i.Signal, &Action, {});
			}
		}

		void uninstall_handlers()
		{
			for (auto& i: s_Signals)
			{
				if (i.Installed)
					sigaction(i.Signal, &i.Previous, {});

				i.Installed = false;
			}
		}

		class block_signals
		{
		public:
			NONCOPYABLE(block_signals);

			// By default a background process is stopped if it tries to change the mode. If SIGTTOU is blocked, it succeeds.
			explicit block_signals(bool const AllowInBackground)
			{
				sigset_t Signals;
				sigfillset(&Signals);

				if (!AllowInBackground)
					sigdelset(&Signals, SIGTTOU);

				pthread_sigmask(SIG_BLOCK, &Signals, &m_Saved);
			}

			~block_signals()
			{
				pthread_sigmask(SIG_SETMASK, &m_Saved, {});
			}

		private:
			sigset_t m_Saved;
		};

		enum class read_result
		{
			data,
			nothing,
			end,
			error,
		};

		read_result read_available(std::span<char> const Buffer, size_t& Size, int const Timeout)
		{
			for (;;)
			{
				pollfd Poll{ STDIN_FILENO, POLLIN, 0 };
				const auto PollResult = poll_descriptors({ &Poll, 1 }, Timeout);

				if (!PollResult)
					return read_result::nothing;

				if (PollResult > 0)
				{
					const auto BytesRead = ::read(STDIN_FILENO, Buffer.data(), Buffer.size());

					if (BytesRead > 0)
					{
						Size = BytesRead;
						return read_result::data;
					}

					if (!BytesRead)
						return read_result::end;

					if (errno == EAGAIN)
						return read_result::nothing;
				}

				if (errno != EINTR)
					return read_result::error;
			}
		}

		// The terminal does not exist anymore
		bool is_disconnected()
		{
			pollfd Poll{ STDIN_FILENO, POLLIN, 0 };
			return poll_descriptors({ &Poll, 1 }, 0) > 0 && Poll.revents & (POLLHUP | POLLERR | POLLNVAL);
		}

		DWORD termios_to_mode(termios const& Attributes)
		{
			return
				(Attributes.c_lflag & ISIG? ENABLE_PROCESSED_INPUT : 0) |
				(Attributes.c_lflag & ICANON? ENABLE_LINE_INPUT : 0) |
				(Attributes.c_lflag & ECHO? ENABLE_ECHO_INPUT : 0);
		}

		termios mode_to_termios(DWORD const Mode, termios const& Initial)
		{
			auto Result = Initial;

			const auto set = [&](tcflag_t const Flag, DWORD const ModeFlag)
			{
				Mode & ModeFlag? Result.c_lflag |= Flag : Result.c_lflag &= ~Flag;
			};

			set(ISIG, ENABLE_PROCESSED_INPUT);
			set(ICANON, ENABLE_LINE_INPUT);
			set(ECHO, ENABLE_ECHO_INPUT);

			if (!(Mode & ENABLE_LINE_INPUT))
			{
				// c_oflag stays as is: this is only about the input
				Result.c_iflag &= ~(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR | ICRNL | IXON);
				Result.c_lflag &= ~(ECHONL | IEXTEN);
				Result.c_cflag = (Result.c_cflag & ~(CSIZE | PARENB)) | CS8;
				// Read never blocks, no matter what
				Result.c_cc[VMIN] = 0;
				Result.c_cc[VTIME] = 0;
			}

			return Result;
		}
	}

	void leave_on_crash()
	{
		leave_session();
	}

	device::device()
	{
		// There is nobody to report the error to. Whoever needs it will try again.
		(void)ensure_event();
	}

	device::~device()
	{
		leave();
	}

	void device::leave()
	{
		if (!m_Initial)
			return;

		if (s_Session.Owner == getpid())
		{
			SCOPED_ACTION(block_signals)(true);

			if (s_Session.Active)
				leave_session();
			else if (!s_Session.Suspended)
				set_attributes(TCSADRAIN, *m_Initial);

			s_Session.Suspended = false;
			uninstall_handlers();
		}

		m_Initial.reset();
	}

	bool device::is_vt_supported()
	{
		const auto Term = getenv("TERM");
		return !Term || Term != "dumb"sv;
	}

	bool device::get_input_mode(DWORD& Mode) const
	{
		termios Attributes;
		if (tcgetattr(STDIN_FILENO, &Attributes))
			return false;

		Mode = m_Initial? m_InputMode : (m_InputMode & ~termios_modes) | termios_to_mode(Attributes);
		return true;
	}

	bool device::restore_input_mode(DWORD Mode)
	{
		SCOPED_ACTION(std::scoped_lock)(m_Lock);
		leave();
		m_InputMode = Mode;
		DWORD Current;
		if (!get_input_mode(Current))
			return false;
		if (Current == Mode)
			return true;
		errno = EIO;
		return false;
	}

	bool device::set_input_mode(DWORD const Mode)
	{
		if (Mode & ~input_modes)
		{
			errno = ENOTSUP;
			return false;
		}

		termios Current;
		if (tcgetattr(STDIN_FILENO, &Current))
			return false;

		const auto IsRaw = !(Mode & ENABLE_LINE_INPUT);

		// The control sequences go there
		if (IsRaw && !isatty(STDOUT_FILENO))
			return false;

		SCOPED_ACTION(std::scoped_lock)(m_Lock);

		// Without it nobody would know about resizing and written records
		if (IsRaw && !ensure_event())
			return false;

		const auto Initial = m_Initial.value_or(Current);

		if (!IsRaw && (Mode & termios_modes) == termios_to_mode(Initial))
		{
			leave();
			m_InputMode = Mode;
			return true;
		}

		const auto New = mode_to_termios(Mode, Initial);

		// If the selection is enabled, the mouse belongs to the terminal
		const auto IsMouse = IsRaw && Mode & ENABLE_MOUSE_INPUT && (Mode & (ENABLE_EXTENDED_FLAGS | ENABLE_QUICK_EDIT_MODE)) != (ENABLE_EXTENDED_FLAGS | ENABLE_QUICK_EDIT_MODE);

		SCOPED_ACTION(block_signals)(false);

		const auto IsOwner = m_Initial && s_Session.Owner == getpid();

		if (IsRaw && IsOwner && s_Session.Suspended)
		{
			// We are in the background, the terminal belongs to someone else. The rest will be done when we are back.
			s_Session.Raw = New;
			s_Session.Mouse = IsMouse;
			m_InputMode = Mode;
			return true;
		}

		if (!IsRaw)
			leave_session();

		if (set_attributes(TCSADRAIN, New))
			return false;

		// It succeeds even if only a part of the changes has been made
		constexpr auto Flags = ICANON | ECHO | ISIG;
		if (termios Actual; tcgetattr(STDIN_FILENO, &Actual) || (Actual.c_lflag & Flags) != (New.c_lflag & Flags))
		{
			set_attributes(TCSADRAIN, Current);
			errno = EINVAL;
			return false;
		}

		const auto IsNewSession = IsRaw && !(IsOwner && s_Session.Active);

		m_Initial = Initial;
		m_InputMode = Mode;
		s_Session.Initial = Initial;
		s_Session.Raw = New;
		s_Session.Owner = getpid();
		s_Session.Suspended = false;

		if (!IsRaw)
		{
			uninstall_handlers();
			return true;
		}

		if (IsNewSession)
		{
			const auto Term = getenv("TERM");
			s_Session.Vt = is_vt_supported();
			// Old versions of the Linux console print unknown sequences like these
			s_Session.Keyboard = !Term || Term != "linux"sv;
			s_Session.Mouse = IsMouse;
			s_Session.Active = true;

			m_Decoder.reset();
			m_Decoder.set_erase_character(static_cast<char>(Initial.c_cc[VERASE]));
			m_HungUp = false;
			m_NoCursorReports = false;
			m_NoReports = false;
			s_Palette.clear();
			s_OriginalPalette.clear();
			m_Size = {};
			(void)get_size(m_Size);

			write_enter_sequences();
			install_handlers();
		}
		else if (IsMouse != (s_Session.Mouse != 0))
		{
			s_Session.Mouse = IsMouse;
			write_mouse_sequence(IsMouse);
		}

		return true;
	}

	bool device::get_output_mode(int const Descriptor, DWORD& Mode) const
	{
		if (!isatty(Descriptor))
			return false;

		Mode = m_OutputModes[Descriptor].value_or(output_modes | (is_vt_supported()? ENABLE_VIRTUAL_TERMINAL_PROCESSING : 0));
		return true;
	}

	bool device::set_output_mode(int const Descriptor, DWORD const Mode)
	{
		if (!isatty(Descriptor))
			return false;

		// Terminals always work this way, it is not possible to turn any of this on or off
		const auto SupportedMode = output_modes | (is_vt_supported()? ENABLE_VIRTUAL_TERMINAL_PROCESSING : 0);

		if ((Mode & ~ENABLE_LVB_GRID_WORLDWIDE) != SupportedMode)
		{
			errno = ENOTSUP;
			return false;
		}

		m_OutputModes[Descriptor] = Mode;
		return true;
	}

	bool device::get_size(point& Size)
	{
		winsize WindowSize;
		if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &WindowSize) && ioctl(STDIN_FILENO, TIOCGWINSZ, &WindowSize))
			return false;

		Size = { WindowSize.ws_col, WindowSize.ws_row };
		return true;
	}

	int device::screen_id()
	{
		return s_Session.Active && s_Session.Vt && s_Session.Owner == getpid()? s_Session.ScreenId : 0;
	}

	bool device::is_cursor_shape_supported()
	{
		return s_Session.Keyboard;
	}

	bool device::request(string_view const Command, bool& IsUnanswered, function_ref<void()> const Expect, function_ref<bool()> const Take)
	{
		SCOPED_ACTION(std::scoped_lock)(m_QueryLock);

		if (!screen_id())
		{
			errno = ENXIO;
			return false;
		}

		// Do not wait in vain every time
		if (IsUnanswered)
		{
			errno = ETIMEDOUT;
			return false;
		}

		{
			SCOPED_ACTION(std::scoped_lock)(m_Lock);

			// Whatever is already there is not the answer
			if (!pump())
				return false;

			Expect();
		}

		if (!terminal::write(STDOUT_FILENO, Command))
			return false;

		const auto End = clock::now() + 1s;

		for (;;)
		{
			{
				SCOPED_ACTION(std::scoped_lock)(m_Lock);

				if (!pump())
					return false;

				if (Take())
					return true;

				if (m_HungUp)
				{
					errno = EIO;
					return false;
				}
			}

			const auto Now = clock::now();
			if (Now >= End)
				break;

			// In small steps: another thread can read the answer first
			const auto Step = std::min(std::chrono::ceil<std::chrono::milliseconds>(End - Now), std::chrono::milliseconds{ 50 });
			pollfd Poll{ STDIN_FILENO, POLLIN, 0 };
			if (poll_descriptors({ &Poll, 1 }, static_cast<int>(Step.count())) < 0 && errno != EINTR)
				return false;
		}

		IsUnanswered = true;
		errno = ETIMEDOUT;
		return false;
	}

	bool device::query_cursor(point& Position)
	{
		return request(L"\x1B[6n"sv, m_NoCursorReports, [&]
		{
			m_Decoder.expect_cursor_report();
		},
		[&]
		{
			const auto Report = m_Decoder.take_cursor_report();
			if (Report)
				Position = *Report;

			return Report.has_value();
		});
	}

	// Old versions of the Linux console print unknown sequences, and it does not support any of these anyway
	static bool check_extensions()
	{
		if (!device::screen_id())
		{
			errno = ENXIO;
			return false;
		}

		if (!s_Session.Keyboard)
		{
			errno = ENOTSUP;
			return false;
		}

		return true;
	}

	bool device::query(string_view const Command, string& Response)
	{
		if (!check_extensions())
			return false;

		// Unknown queries are silently ignored. DA is known to everyone, and the responses are in the same order,
		// so once it is answered, there will be nothing else.
		return request(concat(Command, L"\x1B[c"sv), m_NoReports, [&]
		{
			m_Decoder.expect_reports();
		},
		[&]
		{
			const auto Reports = m_Decoder.take_reports();
			if (Reports)
			{
				// Everything we are interested in is ASCII, and nobody will recognize anything else
				Response.clear();
				std::ranges::transform(*Reports, std::back_inserter(Response), [](char const Char){ return static_cast<wchar_t>(static_cast<unsigned char>(Char)); });
			}

			return Reports.has_value();
		});
	}

	bool device::resize(point const Size)
	{
		if (!check_extensions())
			return false;

		if (!terminal::write(STDOUT_FILENO, far::format(L"\x1B[8;{};{}t"sv, Size.y, Size.x)))
			return false;

		const auto End = clock::now() + 500ms;

		for (;;)
		{
			point Current;
			if (!get_size(Current))
				return false;

			if (Current == Size)
				return true;

			if (clock::now() >= End)
				break;

			poll({}, 0, 10);
		}

		// Not supported, not allowed or does not fit
		errno = ENOTSUP;
		return false;
	}

	bool device::request_maximized(bool const Maximized)
	{
		return check_extensions() && terminal::write(STDOUT_FILENO, Maximized? L"\x1B[9;1t"sv : L"\x1B[9;0t"sv);
	}

	bool device::is_palette_changed()
	{
		return !s_OriginalPalette.get().empty();
	}

	bool device::set_palette(string_view const Sequence, string_view const RestoreSequence)
	{
		const auto Bytes = to_utf8(Sequence);

		// The suspend must see either everything or nothing
		SCOPED_ACTION(uninterrupted_write);

		if (!check_extensions())
			return false;

		// Before anything is changed
		if (!is_palette_changed() && !s_OriginalPalette.set(to_utf8(RestoreSequence)))
			return false;

		return s_Palette.set(Bytes) && write_bytes(STDOUT_FILENO, Bytes);
	}

	void device::queue_size_event()
	{
		if (!s_Session.Resized)
			return;

		s_Session.Resized = false;

		const auto Redraw = s_Session.Redraw != 0;
		s_Session.Redraw = false;

		point Size;
		if (!get_size(Size))
			return;

		const auto IsChanged = Size != m_Size;
		if (!IsChanged && !Redraw)
			return;

		m_Size = Size;

		if (!(m_InputMode & ENABLE_WINDOW_INPUT))
			return;

		const auto to_short = [](int const Value)
		{
			return static_cast<SHORT>(std::min(Value, static_cast<int>(std::numeric_limits<SHORT>::max())));
		};

		INPUT_RECORD Record{};
		Record.EventType = WINDOW_BUFFER_SIZE_EVENT;
		// Empty: the same as in GenerateWINDOW_BUFFER_SIZE_EVENT, i.e. everything must be redrawn even though the size is the same
		if (IsChanged)
			Record.Event.WindowBufferSizeEvent.dwSize = { to_short(Size.x), to_short(Size.y) };
		m_Decoder.Records.emplace_back(Record);
	}

	// Takes everything that is already there, but does not wait for more.
	// Returns false if there is no terminal and never was.
	bool device::pump()
	{
		if (!m_HungUp && !isatty(STDIN_FILENO))
		{
			// A disconnected terminal is not a terminal anymore
			if (!m_Initial)
				return false;

			m_HungUp = true;
		}

		// Before checking anything, so that nothing is lost in between
		reset_event();
		queue_size_event();

		const auto Now = clock::now();

		// The limit is for the case when someone writes faster than we read
		for (size_t i = 0; i != 16 && !m_HungUp; ++i)
		{
			char Buffer[4096];
			size_t Size;
			const auto Result = read_available(Buffer, Size, 0);

			if (Result == read_result::data)
			{
				const auto OldCount = m_Decoder.Records.size();
				m_Decoder.feed({ Buffer, Size }, Now);

				// The reports can still be on their way after they have been disabled
				if (!s_Session.Mouse)
				{
					const auto Removed = std::ranges::remove(m_Decoder.Records.begin() + OldCount, m_Decoder.Records.end(), MOUSE_EVENT, &INPUT_RECORD::EventType);
					m_Decoder.Records.erase(Removed.begin(), Removed.end());
				}

				continue;
			}

			// Zero bytes are also Ctrl+D in the line mode or a sign that another process was faster in the raw one
			if (Result == read_result::error || (Result == read_result::end && is_disconnected()))
				m_HungUp = true;

			break;
		}

		m_Decoder.expire(Now);
		return true;
	}

	bool device::peek(INPUT_RECORD& Record)
	{
		SCOPED_ACTION(std::scoped_lock)(m_Lock);

		if (!pump())
			return false;

		if (m_Decoder.Records.empty())
		{
			errno = m_HungUp? EIO : 0;
			return false;
		}

		Record = m_Decoder.Records.front();
		return true;
	}

	bool device::read(INPUT_RECORD& Record)
	{
		for (;;)
		{
			if (wait({}) != wait_result::record)
				return false;

			SCOPED_ACTION(std::scoped_lock)(m_Lock);

			// Another thread could have been faster
			if (m_Decoder.Records.empty())
				continue;

			Record = m_Decoder.Records.front();
			m_Decoder.Records.pop_front();
			return true;
		}
	}

	bool device::write(std::span<INPUT_RECORD const> const Records)
	{
		if (!isatty(STDIN_FILENO))
			return false;

		{
			SCOPED_ACTION(std::scoped_lock)(m_Lock);

			if (!ensure_event())
				return false;

			m_Decoder.Records.insert(m_Decoder.Records.end(), ALL_CONST_RANGE(Records));
		}

		set_event();
		return true;
	}

	bool device::flush()
	{
		SCOPED_ACTION(std::scoped_lock)(m_Lock);

		if (!pump())
			return false;

		// A part of a sequence is not a record yet. If we dropped it, the rest would look like typed text.
		m_Decoder.Records.clear();
		return true;
	}

	bool device::count(size_t& Count)
	{
		SCOPED_ACTION(std::scoped_lock)(m_Lock);

		if (!pump())
			return false;

		Count = m_Decoder.Records.size();
		return true;
	}

	bool device::are_releases_reported()
	{
		SCOPED_ACTION(std::scoped_lock)(m_Lock);
		return m_Decoder.are_releases_reported();
	}

	std::vector<INPUT_RECORD> device::snapshot()
	{
		SCOPED_ACTION(std::scoped_lock)(m_Lock);

		if (!pump())
			return {};

		return { ALL_CONST_RANGE(m_Decoder.Records) };
	}

	device::wait_result device::wait(std::optional<std::chrono::milliseconds> const Timeout, HANDLE const Event)
	{
		const auto End = Timeout? std::optional(clock::now() + *Timeout) : std::nullopt;

		for (;;)
		{
			auto WakeUp = End;

			{
				SCOPED_ACTION(std::scoped_lock)(m_Lock);

				if (!pump())
					return wait_result::error;

				if (!m_Decoder.Records.empty())
					return wait_result::record;

				if (m_HungUp)
				{
					errno = EIO;
					return wait_result::error;
				}

				if (const auto Deadline = m_Decoder.deadline(); Deadline && (!WakeUp || *Deadline < *WakeUp))
					WakeUp = Deadline;
			}

			// It stays signaled until someone waits for it, so if it happens right after this, poll returns immediately
			if (Event && handle::is_signaled(Event))
				return wait_result::event;

			const auto Now = clock::now();

			if (End && Now >= *End)
				return wait_result::timeout;

			const auto PollTimeout = WakeUp?
				static_cast<int>(std::clamp<long long>(std::chrono::ceil<std::chrono::milliseconds>(*WakeUp - Now).count(), 0, std::numeric_limits<int>::max())) :
				-1;

			pollfd Poll[]
			{
				{ STDIN_FILENO, POLLIN, 0 },
				{ s_Session.Event, POLLIN, 0 },
				// Negative descriptors are ignored
				{ Event? to_descriptor(Event) : -1, POLLIN, 0 },
#ifdef __APPLE__
				{ Event? macos_menu::input : -1, POLLIN, 0 },
#endif
			};

			if (poll_descriptors(Poll, PollTimeout) < 0 && errno != EINTR)
				return wait_result::error;
#ifdef __APPLE__
			if (Poll[3].revents & POLLIN)
			{
				INPUT_RECORD Record{};
				Record.EventType = MENU_EVENT;
				auto& Command = Record.Event.MenuEvent.dwCommandId;
				if (::read(Poll[3].fd, &Command, sizeof Command) == sizeof Command)
				{
					SCOPED_ACTION(std::scoped_lock)(m_Lock);
					m_Decoder.Records.emplace_back(Record);
				}
			}
#endif
		}
	}

	bool device::read_text(std::span<wchar_t> const Buffer, size_t& Size)
	{
		Size = 0;

		if (Buffer.empty())
			return true;

		while (m_Text.empty())
		{
			char Bytes[4096];
			size_t BytesRead;

			switch (read_available(Bytes, BytesRead, -1))
			{
			case read_result::data:
				m_TextBytes.append(Bytes, BytesRead);
				break;

			case read_result::nothing:
				continue;

			case read_result::end:
				if (m_TextBytes.empty())
					return true;

				m_TextBytes.clear();
				m_Text = replacement_character;
				continue;

			case read_result::error:
				return false;
			}

			size_t Consumed = 0;

			while (Consumed != m_TextBytes.size())
			{
				wchar_t Char;
				const auto CharSize = decode_utf8(std::string_view(m_TextBytes).substr(Consumed), Char);
				if (!CharSize)
					break;

				m_Text += Char;
				Consumed += CharSize;
			}

			m_TextBytes.erase(0, Consumed);
		}

		Size = m_Text.copy(Buffer.data(), Buffer.size());
		m_Text.erase(0, Size);
		return true;
	}
}

#ifdef ENABLE_TESTS

#include "testing.hpp"

#include "char_width.hpp"
#include "colormix.hpp"
#include "console.hpp"
#include "farcolor.hpp"
#include "interf.hpp"
#include "palette.hpp"
#include "scrbuf.hpp"

#include <source_location>

#ifdef __APPLE__
#include <util.h>
#else
#include <pty.h>
#endif
#include <sys/resource.h>
#include <sys/wait.h>

namespace
{
	int make_pipe(int (&Pipe)[2])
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

	std::string describe(INPUT_RECORD const& Record)
	{
		switch (Record.EventType)
		{
		case KEY_EVENT:
			{
				const auto& Key = Record.Event.KeyEvent;
				return std::format("{}{:X}/{:X}/{:X} ", Key.bKeyDown? '+' : '-', Key.wVirtualKeyCode, static_cast<unsigned>(Key.uChar.UnicodeChar), Key.dwControlKeyState);
			}

		case MOUSE_EVENT:
			{
				const auto& Mouse = Record.Event.MouseEvent;
				return std::format("M{:X}/{:X}/{:X}@{},{} ", Mouse.dwEventFlags, Mouse.dwButtonState, Mouse.dwControlKeyState, Mouse.dwMousePosition.X, Mouse.dwMousePosition.Y);
			}

		case FOCUS_EVENT:
			return Record.Event.FocusEvent.bSetFocus? "F+ " : "F- ";

		case WINDOW_BUFFER_SIZE_EVENT:
			return std::format("S{}x{} ", Record.Event.WindowBufferSizeEvent.dwSize.X, Record.Event.WindowBufferSizeEvent.dwSize.Y);

		default:
			return "? ";
		}
	}

	INPUT_RECORD key_record(bool const Down, int const Key, wchar_t const Char, DWORD const State)
	{
		INPUT_RECORD Record{};
		Record.EventType = KEY_EVENT;
		Record.Event.KeyEvent.bKeyDown = Down;
		Record.Event.KeyEvent.wRepeatCount = 1;
		Record.Event.KeyEvent.wVirtualKeyCode = static_cast<WORD>(Key);
		Record.Event.KeyEvent.uChar.UnicodeChar = Char;
		Record.Event.KeyEvent.dwControlKeyState = State;
		return Record;
	}

	std::string key_down(int const Key, wchar_t const Char = {}, DWORD const State = 0)
	{
		return describe(key_record(true, Key, Char, State));
	}

	std::string key_up(int const Key, wchar_t const Char = {}, DWORD const State = 0)
	{
		return describe(key_record(false, Key, Char, State));
	}

	// The terminal reports only the press
	std::string press(int const Key, wchar_t const Char = {}, DWORD const State = 0)
	{
		return key_down(Key, Char, State) + key_up(Key, Char, State & ENHANCED_KEY);
	}

	std::string mouse(DWORD const Flags, DWORD const Buttons, int const X, int const Y, DWORD const State = 0)
	{
		return std::format("M{:X}/{:X}/{:X}@{},{} ", Flags, Buttons, State, X, Y);
	}

	std::string take(os::terminal::input_decoder& Decoder)
	{
		std::string Result;
		for (const auto& i: Decoder.Records)
			Result += describe(i);

		Decoder.Records.clear();
		return Result;
	}

	constexpr DWORD
		Alt = LEFT_ALT_PRESSED,
		Ctrl = LEFT_CTRL_PRESSED,
		Shift = SHIFT_PRESSED,
		Enhanced = ENHANCED_KEY;

	struct input_test
	{
		std::string Input, Expected;
	};

	// Each one is complete, i.e. does not depend on timeouts
	std::vector<input_test> const& input_tests()
	{
		static const std::vector<input_test> Tests
		{
			// Text
			{ "a", press('A', L'a') },
			{ "Z", press('Z', L'Z', Shift) },
			{ "7", press('7', L'7') },
			{ " ", press(VK_SPACE, L' ') },
			{ "?", press(VK_OEM_2, L'?', Shift) },
			{ "\xC4\x85", press(0, L'\x105') },
			{ "\xF0\x9F\x98\x80", press(0, L'\x1F600') },

			// Alt
			{ "\x1B" "f", press('F', L'f', Alt) },
			{ "\x1B" "F", press('F', L'F', Alt | Shift) },
			{ "\x1B" "\xC4\x85", press(0, L'\x105', Alt) },
			{ "\x1B" "\xC5\xBB", press(0, L'\x17B', Alt) },
			{ "\x1B\r", press(VK_RETURN, L'\r', Alt) },
			{ "\x1B\x7F", press(VK_BACK, L'\b', Alt) },

			// Control characters
			{ "\x01", press('A', L'\x01', Ctrl) },
			{ "\x0F", press('O', L'\x0F', Ctrl) },
			{ "\x1A", press('Z', L'\x1A', Ctrl) },
			{ "\b", press('H', L'\b', Ctrl) },
			{ "\n", press('J', L'\n', Ctrl) },
			{ "\t", press(VK_TAB, L'\t') },
			{ "\r", press(VK_RETURN, L'\r') },
			{ "\x7F", press(VK_BACK, L'\b') },
			{ "\x1C", press(VK_OEM_5, L'\x1C', Ctrl) },
			{ "\x1D", press(VK_OEM_6, L'\x1D', Ctrl) },
			{ std::string(1, '\0'), press(VK_SPACE, L' ', Ctrl) },

			// F1 - F12
			{ "\x1BOP", press(VK_F1) },
			{ "\x1BOQ", press(VK_F2) },
			{ "\x1BOR", press(VK_F3) },
			{ "\x1BOS", press(VK_F4) },
			{ "\x1B[11~", press(VK_F1) },
			{ "\x1B[[B", press(VK_F2) },
			{ "\x1B[15~", press(VK_F5) },
			{ "\x1B[17~", press(VK_F6) },
			{ "\x1B[18~", press(VK_F7) },
			{ "\x1B[19~", press(VK_F8) },
			{ "\x1B[20~", press(VK_F9) },
			{ "\x1B[21~", press(VK_F10) },
			{ "\x1B[23~", press(VK_F11) },
			{ "\x1B[24~", press(VK_F12) },
			{ "\x1B[1;3P", press(VK_F1, {}, Alt) },
			{ "\x1B[1;3Q", press(VK_F2, {}, Alt) },
			{ "\x1B\x1BOP", press(VK_F1, {}, Alt) },
			{ "\x1B\x1B[12~", press(VK_F2, {}, Alt) },
			{ "\x1B[1;2R", press(VK_F3, {}, Shift) },
			{ "\x1B[15;5~", press(VK_F5, {}, Ctrl) },

			// Navigation
			{ "\x1B[A", press(VK_UP, {}, Enhanced) },
			{ "\x1B[B", press(VK_DOWN, {}, Enhanced) },
			{ "\x1B[C", press(VK_RIGHT, {}, Enhanced) },
			{ "\x1B[D", press(VK_LEFT, {}, Enhanced) },
			{ "\x1BOA", press(VK_UP, {}, Enhanced) },
			{ "\x1B[H", press(VK_HOME, {}, Enhanced) },
			{ "\x1B[F", press(VK_END, {}, Enhanced) },
			{ "\x1B[1~", press(VK_HOME, {}, Enhanced) },
			{ "\x1B[4~", press(VK_END, {}, Enhanced) },
			{ "\x1B[2~", press(VK_INSERT, {}, Enhanced) },
			{ "\x1B[3~", press(VK_DELETE, {}, Enhanced) },
			{ "\x1B[5~", press(VK_PRIOR, {}, Enhanced) },
			{ "\x1B[6~", press(VK_NEXT, {}, Enhanced) },
			{ "\x1B[5;5~", press(VK_PRIOR, {}, Enhanced | Ctrl) },
			{ "\x1B[1;2D", press(VK_LEFT, {}, Enhanced | Shift) },
			{ "\x1B[1;8A", press(VK_UP, {}, Enhanced | Shift | Alt | Ctrl) },
			{ "\x1B[Z", press(VK_TAB, L'\t', Shift) },

			// modifyOtherKeys
			{ "\x1B[27;5;13~", press(VK_RETURN, L'\n', Ctrl) },
			{ "\x1B[27;2;13~", press(VK_RETURN, L'\r', Shift) },
			{ "\x1B[27;5;9~", press(VK_TAB, {}, Ctrl) },

			// CSI u without releases
			{ "\x1B[13;5u", press(VK_RETURN, L'\n', Ctrl) },

			// Focus
			{ "\x1B[I", "F+ " },
			{ "\x1B[O", "F- " },

			// SGR mouse: click, drag, wheel
			{ "\x1B[<0;10;5M", mouse(0, FROM_LEFT_1ST_BUTTON_PRESSED, 9, 4) },
			{ "\x1B[<32;300;5M", mouse(MOUSE_MOVED, FROM_LEFT_1ST_BUTTON_PRESSED, 299, 4) },
			{ "\x1B[<0;300;5m", mouse(0, 0, 299, 4) },
			{ "\x1B[<35;1;1M", mouse(MOUSE_MOVED, 0, 0, 0) },
			{ "\x1B[<2;1;2M", mouse(0, RIGHTMOST_BUTTON_PRESSED, 0, 1) },
			{ "\x1B[<1;1;2M", mouse(0, RIGHTMOST_BUTTON_PRESSED | FROM_LEFT_2ND_BUTTON_PRESSED, 0, 1) },
			{ "\x1B[<2;1;2m", mouse(0, FROM_LEFT_2ND_BUTTON_PRESSED, 0, 1) },
			{ "\x1B[<1;1;2m", mouse(0, 0, 0, 1) },
			{ "\x1B[<16;3;3M", mouse(0, FROM_LEFT_1ST_BUTTON_PRESSED, 2, 2, Ctrl) },
			{ "\x1B[<16;3;3m", mouse(0, 0, 2, 2, Ctrl) },
			{ "\x1B[<64;3;4M", mouse(MOUSE_WHEELED, 120u << 16, 2, 3) },
			{ "\x1B[<65;3;4M", mouse(MOUSE_WHEELED, 0xFF88u << 16, 2, 3) },
			{ "\x1B[<68;3;4M", mouse(MOUSE_WHEELED, 120u << 16, 2, 3, Shift) },

			// X10 mouse
			{ "\x1B[M !!", mouse(0, FROM_LEFT_1ST_BUTTON_PRESSED, 0, 0) },
			{ "\x1B[M#!!", mouse(0, 0, 0, 0) },

			// Garbage must not affect anything after it
			{ "\xFF" "a", press(0, L'\xFFFD') + press('A', L'a') },
			{ "\xC4" "a", press(0, L'\xFFFD') + press('A', L'a') },
			{ "\x1B[<0;1Ma", press('A', L'a') },
			{ "\x1B[<0;0;0Ma", press('A', L'a') },
			{ "\x1B[99999999999999999999;5~a", press('A', L'a') },
			{ "\x1B[1;5", {} },
			{ "\x1B[A", press(VK_UP, {}, Enhanced) },
			{ "\x1B[" + std::string(1000, '1') + "~a", press('A', L'a') },
			{ "\x1B]11;rgb:0000/0000/0000\x07" "a", press('A', L'a') },
			{ "\x1BP1+r\x1B\\a", press('A', L'a') },
			{ "\xC2\x9B" "a", press('A', L'a') },
			{ "\x1B[24;80Ra", press('A', L'a') },
		};

		return Tests;
	}
}

TEST_CASE("terminal.decoder")
{
	using os::terminal::input_decoder;

	const auto Now = os::terminal::clock::now();

	std::string All, AllExpected;
	input_decoder ByOne;

	for (const auto& i: input_tests())
	{
		CAPTURE(i.Input);

		// The same decoder for all of them: mouse events depend on the buttons that are already pressed
		All += i.Input;
		AllExpected += i.Expected;

		for (const auto& Char: i.Input)
			ByOne.feed({ &Char, 1 }, Now);

		REQUIRE(take(ByOne) == i.Expected);
	}

	input_decoder Batch;
	Batch.feed(All, Now);
	REQUIRE(take(Batch) == AllExpected);
	REQUIRE(!Batch.deadline());
}

TEST_CASE("terminal.decoder.timeout")
{
	using os::terminal::input_decoder;

	const auto Now = os::terminal::clock::now();
	const auto Escape = press(VK_ESCAPE, L'\x1B');
	constexpr auto Ambiguous = input_decoder::ambiguous_timeout;

	input_decoder Decoder;

	const auto expire = [&](auto const After)
	{
		Decoder.expire(Now + After);
		return take(Decoder);
	};

	Decoder.feed("\x1B"sv, Now);
	REQUIRE(Decoder.deadline() == Now + Ambiguous);
	REQUIRE(expire(Ambiguous - 1ms).empty());
	REQUIRE(expire(Ambiguous) == Escape);
	REQUIRE(!Decoder.deadline());

	// Too late to be Alt+a
	Decoder.feed("\x1B"sv, Now);
	Decoder.feed("a"sv, Now + Ambiguous);
	REQUIRE(take(Decoder) == Escape + press('A', L'a'));

	// Slow, but still a sequence
	Decoder.feed("\x1B"sv, Now);
	Decoder.feed("["sv, Now + 80ms);
	Decoder.feed("A"sv, Now + 160ms);
	REQUIRE(take(Decoder) == press(VK_UP, {}, Enhanced));

	static const input_test Tests[]
	{
		{ "\x1B\x1B", press(VK_ESCAPE, L'\x1B') + press(VK_ESCAPE, L'\x1B') },
		{ "\x1B[",    press(VK_OEM_4, L'[', Alt) },
		{ "\x1BO",    press('O', L'O', Alt | Shift) },
		{ "\x1B]",    press(VK_OEM_6, L']', Alt) },
	};

	for (const auto& i: Tests)
	{
		CAPTURE(i.Input);
		Decoder.feed(i.Input, Now);
		REQUIRE(take(Decoder).empty());
		REQUIRE(expire(Ambiguous) == i.Expected);
	}

	// Nobody can type that
	Decoder.feed("\x1B[12;"sv, Now);
	REQUIRE(expire(input_decoder::incomplete_timeout - 1ms).empty());
	REQUIRE(Decoder.deadline());
	REQUIRE(expire(input_decoder::incomplete_timeout).empty());
	REQUIRE(!Decoder.deadline());

	Decoder.feed("\xC4"sv, Now);
	REQUIRE(expire(input_decoder::incomplete_timeout) == press(0, L'\xFFFD'));

	// The setting of the terminal tells which key is Backspace
	Decoder.set_erase_character('\b');
	Decoder.feed("\b"sv, Now);
	REQUIRE(take(Decoder) == press(VK_BACK, L'\b'));
}

TEST_CASE("terminal.decoder.double_click")
{
	const auto Now = os::terminal::clock::now();
	constexpr auto Click = "\x1B[<0;5;5M\x1B[<0;5;5m"sv;
	constexpr auto Left = FROM_LEFT_1ST_BUTTON_PRESSED;
	const auto Single = mouse(0, Left, 4, 4) + mouse(0, 0, 4, 4);

	os::terminal::input_decoder Decoder;

	Decoder.feed(Click, Now);
	REQUIRE(take(Decoder) == Single);
	Decoder.feed(Click, Now + 200ms);
	REQUIRE(take(Decoder) == mouse(DOUBLE_CLICK, Left, 4, 4) + mouse(0, 0, 4, 4));
	// The third one is not double
	Decoder.feed(Click, Now + 400ms);
	REQUIRE(take(Decoder) == Single);
	// Too late
	Decoder.feed(Click, Now + 2s);
	REQUIRE(take(Decoder) == Single);
	// Another position
	Decoder.feed("\x1B[<0;6;5M"sv, Now + 2s);
	REQUIRE(take(Decoder) == mouse(0, Left, 5, 4));
}

TEST_CASE("terminal.decoder.kitty")
{
	const auto Now = os::terminal::clock::now();

	static const input_test Tests[]
	{
		// The response to the query: from now on the releases are real
		{ "\x1B[?31u", {} },

		// The modifiers themselves, this is what makes the key bar respond immediately
		{ "\x1B[57443;3u",   key_down(VK_MENU, {}, Alt) },
		{ "\x1B[57443;1:3u", key_up(VK_MENU) },
		{ "\x1B[57442;5u",   key_down(VK_CONTROL, {}, Ctrl) },
		// Some terminals still include the key that has just been released
		{ "\x1B[57442;5:3u", key_up(VK_CONTROL) },
		{ "\x1B[57441;2u",   key_down(VK_SHIFT, {}, Shift) },
		{ "\x1B[57441;1:3u", key_up(VK_SHIFT) },

		// Left and right
		{ "\x1B[57448;5u",   key_down(VK_CONTROL, {}, Enhanced | RIGHT_CTRL_PRESSED) },
		{ "\x1B[13;5u",      key_down(VK_RETURN, L'\n', RIGHT_CTRL_PRESSED) },
		{ "\x1B[13;5:3u",    key_up(VK_RETURN, L'\n', RIGHT_CTRL_PRESSED) },
		{ "\x1B[57448;1:3u", key_up(VK_CONTROL, {}, Enhanced) },

		// Alt+F1
		{ "\x1B[57443;3u",   key_down(VK_MENU, {}, Alt) },
		{ "\x1B[1;3P",       key_down(VK_F1, {}, Alt) },
		{ "\x1B[1;3:3P",     key_up(VK_F1, {}, Alt) },
		{ "\x1B[57443;1:3u", key_up(VK_MENU) },

		// Press, repeat, release
		{ "\x1B[97;;97u",    key_down('A', L'a') },
		{ "\x1B[97;1:2;97u", key_down('A', L'a') },
		{ "\x1B[97;1:3u",    key_up('A', L'a') },
		{ "\x1B[97:65;2;65u", key_down('A', L'A', Shift) },

		// Polish: AltGr+a, Alt+AltGr+a
		{ "\x1B[97;;261u",   key_down('A', L'\x105') },
		{ "\x1B[261;3u",     key_down(0, L'\x105', Alt) },

		// Ctrl+letter in a Cyrillic layout: the base key
		{ "\x1B[1092::97;5u", key_down('A', L'\x01', Ctrl) },

		// The numeric keypad, NumLock is on
		{ "\x1B[57400;129;49u", key_down(VK_NUMPAD1, L'1', NUMLOCK_ON) },
		{ "\x1B[27u",         key_down(VK_ESCAPE, L'\x1B') },

		// Win+a is not for us
		{ "\x1B[97;9u", {} },

		// Focus: nobody knows what happened to the modifiers in the meantime
		{ "\x1B[57449;3u", key_down(VK_MENU, {}, Enhanced | RIGHT_ALT_PRESSED) },
		{ "\x1B[O", "F- " },
		{ "\x1B[97;3u", key_down('A', L'a', Alt) },

		// Garbage
		{ "\x1B[u", {} },
		{ "\x1B[;;;;::;:u", {} },
		{ "\x1B[57999;3u", {} },
		{ "\x1B[55296u", {} },
	};

	os::terminal::input_decoder Decoder;
	REQUIRE(!Decoder.are_releases_reported());

	for (const auto& i: Tests)
	{
		CAPTURE(i.Input);
		Decoder.feed(i.Input, Now);
		REQUIRE(take(Decoder) == i.Expected);
		REQUIRE(Decoder.are_releases_reported());
	}

	Decoder.feed("\x1B[?0u", Now);
	REQUIRE(!Decoder.are_releases_reported());
}

TEST_CASE("terminal.decoder.reports")
{
	const auto Now = os::terminal::clock::now();
	static constexpr auto Responses = "a\x1B]4;1;rgb:0000/1111/2222\x07" "b\x1B[?2027;2$y\x1B]4;2;rgb:3333/4444/5555\x1B\\\x1B[A\x1B[?62;4c" "c"sv;
	const auto Keys = press('A', L'a') + press('B', L'b') + press(VK_UP, {}, Enhanced) + press('C', L'c');

	os::terminal::input_decoder Decoder;

	// Nobody asked
	Decoder.feed(Responses, Now);
	REQUIRE(take(Decoder) == Keys);
	REQUIRE(!Decoder.take_reports());

	for (const auto Step: { 1uz, 3uz, Responses.size() })
	{
		CAPTURE(Step);
		Decoder.expect_reports();

		for (auto Rest = Responses; !Rest.empty(); Rest.remove_prefix(std::min(Step, Rest.size())))
			Decoder.feed(Rest.substr(0, Step), Now);

		REQUIRE(take(Decoder) == Keys);
		REQUIRE(Decoder.take_reports() == "\x1B]4;1;rgb:0000/1111/2222\x1B\\\x1B[?2027;2$y\x1B]4;2;rgb:3333/4444/5555\x1B\\");
		REQUIRE(!Decoder.take_reports());
	}

	// The query is not supported
	Decoder.expect_reports();
	REQUIRE(!Decoder.take_reports());
	Decoder.feed("\x1B[?1c"sv, Now);
	REQUIRE(Decoder.take_reports() == "");

	// An interrupted string is not a report
	Decoder.expect_reports();
	Decoder.feed("\x1B]4;1;rgb:00\x1B[A\x1B[?1c"sv, Now);
	REQUIRE(Decoder.take_reports() == "");
	REQUIRE(take(Decoder) == press(VK_UP, {}, Enhanced));
}

TEST_CASE("terminal.decoder.garbage")
{
	const auto Now = os::terminal::clock::now();
	static constexpr auto Alphabet = "\x1B\x1B\x1B[[O]P<?M;:0159~uAmI \x07\x08\r\\a\xC4\x85\xF0\x9F\xED\xFF"sv;

	std::mt19937 Random(42); // NOLINT: must be reproducible

	for (size_t i = 0; i != 2000; ++i)
	{
		std::string Data(1 + Random() % 200, '\0');
		for (auto& Char: Data)
			Char = Alphabet[Random() % Alphabet.size()];

		CAPTURE(Data);

		os::terminal::input_decoder Whole, Split;
		Whole.feed(Data, Now);

		for (std::string_view Rest = Data; !Rest.empty(); )
		{
			const auto Size = std::min<size_t>(1 + Random() % 5, Rest.size());
			Split.feed(Rest.substr(0, Size), Now);
			Rest.remove_prefix(Size);
		}

		// The result must not depend on how the data was delivered
		REQUIRE(take(Whole) == take(Split));

		// And there is always a way out
		Whole.expire(Now + 1min);
		Whole.Records.clear();
		REQUIRE(!Whole.deadline());
		Whole.feed("a"sv, Now + 1min);
		REQUIRE(take(Whole) == press('A', L'a'));
	}
}

namespace
{
	constexpr auto pty_timeout = 10s;

	// A process with a real terminal. The code there uses the same global console as Far does.
	class terminal_process
	{
	public:
		NONCOPYABLE(terminal_process);

		template<typename callable>
		explicit terminal_process(callable const& Code, char const* const Term = "xterm-256color")
		{
			// Not const in all systems
			winsize Size{ 25, 80, 0, 0 };
			REQUIRE(!openpty(&m_Master, &m_Slave, {}, {}, &Size));
			REQUIRE(!tcgetattr(m_Slave, &m_Initial));

			int Pipe[2];
			REQUIRE(!make_pipe(Pipe));
			m_Report = Pipe[0];

			m_Pid = fork();

			if (!m_Pid)
			{
				// The test framework has its own handlers
				for (int i = 1; i != NSIG; ++i)
					signal(i, SIG_DFL);

				alarm(30);

				// If the standard descriptors are closed in the parent, ours can take their places
				s_ChildReport = fcntl(Pipe[1], F_DUPFD_CLOEXEC, 3);
				const auto Terminal = fcntl(m_Slave, F_DUPFD_CLOEXEC, 3);

				for (const auto i: { Pipe[0], Pipe[1], m_Master, m_Slave })
					close(i);

				setsid();
				ioctl(Terminal, TIOCSCTTY, 0);
				for (const auto i: { STDIN_FILENO, STDOUT_FILENO, STDERR_FILENO })
					dup2(Terminal, i);

				close(Terminal);
				setenv("TERM", Term, 1);

				Code();
				_exit(0);
			}

			close(Pipe[1]);
			REQUIRE(m_Pid > 0);
		}

		~terminal_process()
		{
			if (m_Pid > 0)
			{
				kill(m_Pid, SIGKILL);
#ifdef __APPLE__
				// Otherwise the system waits until someone reads the output
				hang_up();
#endif
				waitpid(m_Pid, {}, 0);
			}

			hang_up();
			close(m_Report);
		}

		void hang_up()
		{
			for (const auto i: { &m_Master, &m_Slave })
			{
				if (*i >= 0)
					close(std::exchange(*i, -1));
			}
		}

		void send(std::string_view const Data) const
		{
			REQUIRE(::write(m_Master, Data.data(), Data.size()) == static_cast<ssize_t>(Data.size()));
		}

		void resize(unsigned short const Width, unsigned short const Height) const
		{
			winsize const Size{ Height, Width, 0, 0 };
			REQUIRE(!ioctl(m_Master, TIOCSWINSZ, &Size));
		}

		// Wait until the process writes this. Returns everything up to the end of it.
		std::string expect(std::string_view const Str)
		{
			const auto End = os::terminal::clock::now() + pty_timeout;

			for (;;)
			{
				if (const auto Pos = m_Output.find(Str); Pos != m_Output.npos)
				{
					auto Result = m_Output.substr(0, Pos + Str.size());
					m_Output.erase(0, Result.size());
					return Result;
				}

				if (read_some(m_Master, m_Output, End))
					continue;

				// The process could have told what is wrong
				read_some(m_Report, m_Reported, os::terminal::clock::now());
				FAIL("Expected: " << Catch::Detail::stringify(Str) << ", output: " << Catch::Detail::stringify(m_Output) << ", report: " << m_Reported);
			}
		}

		// Everything that is already there
		std::string output()
		{
			while (read_some(m_Master, m_Output, os::terminal::clock::now() + 50ms))
				;

			return std::exchange(m_Output, {});
		}

		// Wait until the process reports that many characters
		std::string report(size_t const Size)
		{
			const auto End = os::terminal::clock::now() + pty_timeout;
#ifdef __APPLE__
			// TCSADRAIN and TCSAFLUSH really wait until the output is read, so the process can report nothing before that
			while (m_Reported.size() < Size && os::terminal::clock::now() < End)
			{
				if (!read_some(m_Report, m_Reported, os::terminal::clock::now() + 5ms))
				{
					if (is_closed(m_Report))
						break;

					pump_output();
				}
			}
#else
			while (m_Reported.size() < Size && read_some(m_Report, m_Reported, End))
				;
#endif

			auto Result = m_Reported.substr(0, Size);
			m_Reported.erase(0, Result.size());
			return Result;
		}

		// Everything until the process reports something. It can be writing all the time before that.
		std::string output_until_report()
		{
			const auto End = os::terminal::clock::now() + pty_timeout;

			while (m_Reported.empty() && !read_some(m_Report, m_Reported, os::terminal::clock::now()))
			{
				REQUIRE(os::terminal::clock::now() < End);
				read_some(m_Master, m_Output, os::terminal::clock::now() + 10ms);
			}

			return output();
		}

		int wait()
		{
			const auto End = os::terminal::clock::now() + pty_timeout;
			int Status = -1;

			for (;;)
			{
				const auto Result = waitpid(m_Pid, &Status, WNOHANG);
				if (Result == m_Pid)
					break;

				REQUIRE(!Result);
				REQUIRE(os::terminal::clock::now() < End);
#ifdef __APPLE__
				// It cannot exit until someone reads everything
				pump_output();
#endif
				usleep(1000);
			}

			m_Pid = -1;
			return Status;
		}

		// Everything in the process was as expected
		void wait_success()
		{
			const auto Status = wait();
			// The pipe is closed on the other side
			INFO("Report: " << report(4096));
			REQUIRE(Status == 0);
		}

		void signal_process(int const Signal) const
		{
			// 0, -1 and 1 are not what we want to kill
			REQUIRE(m_Pid > 1);
			REQUIRE(!kill(m_Pid, Signal));
		}

		pid_t foreground_process() const
		{
			pid_t Result = -1;
			REQUIRE(!ioctl(m_Master, TIOCGPGRP, &Result));
			// It can be 0 if there is no foreground group. The result is used in kill, where 0, -1 and 1 are very special.
			REQUIRE(Result > 1);
			return Result;
		}

		bool is_raw() const
		{
			termios Attributes;
			REQUIRE(!tcgetattr(attributes_descriptor(), &Attributes));
			return !(Attributes.c_lflag & (ICANON | ECHO | ISIG));
		}

		bool is_restored() const
		{
			termios Attributes;
			REQUIRE(!tcgetattr(attributes_descriptor(), &Attributes));
#ifdef __APPLE__
			// The state of the driver rather than a setting: the pending input will be processed again in the new mode
			Attributes.c_lflag = (Attributes.c_lflag & ~static_cast<tcflag_t>(PENDIN)) | (m_Initial.c_lflag & PENDIN);
#endif
			return
				Attributes.c_iflag == m_Initial.c_iflag &&
				Attributes.c_oflag == m_Initial.c_oflag &&
				Attributes.c_cflag == m_Initial.c_cflag &&
				Attributes.c_lflag == m_Initial.c_lflag &&
				std::ranges::equal(Attributes.c_cc, m_Initial.c_cc);
		}

		// These are for the code in the process. REQUIRE makes no sense there.

		static void child_report(std::string_view const Str)
		{
			if (::write(s_ChildReport, Str.data(), Str.size()) != static_cast<ssize_t>(Str.size()))
				_exit(3);
		}

		static void child_require(bool const Condition, std::source_location const Location = std::source_location::current())
		{
			if (Condition)
				return;

			const auto Errno = errno;
			child_report(std::format("line {}, errno {}", Location.line(), Errno));
			_exit(1);
		}

	private:
		int attributes_descriptor() const
		{
#ifdef __APPLE__
			// The slave is revoked when the session leader exits
			return m_Master;
#else
			return m_Slave;
#endif
		}

#ifdef __APPLE__
		void pump_output()
		{
			if (m_Master >= 0)
				read_some(m_Master, m_Output, os::terminal::clock::now());
		}

		static bool is_closed(int const Descriptor)
		{
			pollfd Poll{ Descriptor, POLLIN, 0 };
			int Available;
			return poll(&Poll, 1, 0) > 0 && Poll.revents & POLLHUP && !ioctl(Descriptor, FIONREAD, &Available) && !Available;
		}
#endif

		static bool read_some(int const Descriptor, std::string& Str, os::terminal::clock::time_point const End)
		{
			for (;;)
			{
				const auto Timeout = std::chrono::ceil<std::chrono::milliseconds>(End - os::terminal::clock::now()).count();
				pollfd Poll{ Descriptor, POLLIN, 0 };
				const auto Result = poll(&Poll, 1, static_cast<int>(std::max<long long>(Timeout, 0)));

				if (Result < 0 && errno == EINTR)
					continue;

				if (Result <= 0)
					return false;

				char Buffer[4096];
				const auto Size = ::read(Descriptor, Buffer, std::size(Buffer));
				if (Size <= 0)
					return false;

				Str.append(Buffer, Size);
				return true;
			}
		}

		static inline int s_ChildReport{ -1 };

		int m_Master{ -1 };
		int m_Slave{ -1 };
		int m_Report{ -1 };
		pid_t m_Pid{ -1 };
		termios m_Initial{};
		std::string m_Output;
		std::string m_Reported;
	};

	void verify(bool const Condition, std::source_location const Location = std::source_location::current())
	{
		terminal_process::child_require(Condition, Location);
	}

	// This is how Far does it, see InitConsole & SetFarConsoleMode
	DWORD enter_terminal()
	{
		DWORD Mode;
		verify(console.GetMode(console.GetInputHandle(), Mode));
		verify((Mode & (ENABLE_PROCESSED_INPUT | ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT)) == (ENABLE_PROCESSED_INPUT | ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT));
		verify(console.SetMode(console.GetInputHandle(), ENABLE_WINDOW_INPUT | ENABLE_MOUSE_INPUT | ENABLE_EXTENDED_FLAGS));
		return Mode;
	}

	void leave_terminal(DWORD const Mode)
	{
		verify(console.SetMode(console.GetInputHandle(), Mode));
	}

	// Reports everything until the terminal is closed
	void report_input()
	{
		enter_terminal();

		INPUT_RECORD Record;
		while (console.ReadOneInput(Record))
			terminal_process::child_report(describe(Record));

		verify(errno == EIO);
	}

	constexpr auto
		// The last sequences sent on enter and leave
		entered = "\x1B[?1006h"sv,
		left = "\x1B[23;2t"sv;
}

TEST_CASE("terminal.pty.input")
{
	terminal_process Process(report_input);
	Process.expect(entered);
	REQUIRE(Process.is_raw());

	std::string All, AllExpected;

	for (const auto& i: input_tests())
	{
		// Incomplete ones depend on timing here
		if (i.Expected.empty())
			continue;

		CAPTURE(i.Input);

		// In two parts. The pause is much shorter than the timeout.
		const auto Half = i.Input.size() / 2;
		if (Half)
		{
			Process.send(std::string_view(i.Input).substr(0, Half));
			usleep(2000);
		}
		Process.send(std::string_view(i.Input).substr(Half));
		REQUIRE(Process.report(i.Expected.size()) == i.Expected);

		All += i.Input;
		AllExpected += i.Expected;
	}

	Process.send(All);
	REQUIRE(Process.report(AllExpected.size()) == AllExpected);

	// Esc alone is reported without any further input
	const auto Escape = press(VK_ESCAPE, L'\x1B');
	const auto Start = os::terminal::clock::now();
	Process.send("\x1B"sv);
	REQUIRE(Process.report(Escape.size()) == Escape);
	REQUIRE(os::terminal::clock::now() - Start >= os::terminal::input_decoder::ambiguous_timeout);

	Process.resize(100, 30);
	REQUIRE(Process.report(8) == "S100x30 ");

	// Real modifier events
	const auto AltPress = key_down(VK_MENU, {}, Alt), AltRelease = key_up(VK_MENU);
	Process.send("\x1B[?31u\x1B[57443;3u"sv);
	REQUIRE(Process.report(AltPress.size()) == AltPress);
	Process.send("\x1B[57443;1:3u"sv);
	REQUIRE(Process.report(AltRelease.size()) == AltRelease);
}

TEST_CASE("terminal.pty.queue")
{
	terminal_process Process([]
	{
		INPUT_RECORD Record;
		size_t Count;

		enter_terminal();

		// There is nothing, and nobody waits
		const auto Start = os::terminal::clock::now();
		verify(!console.PeekOneInput(Record));
		verify(console.GetNumberOfInputEvents(Count) && !Count);
		verify(os::terminal::clock::now() - Start < 1s);

		// The order is preserved, the repeats are separate
		INPUT_RECORD Written[]{ key_record(true, 'A', L'a', 0), key_record(true, 'B', L'b', 0) };
		Written[0].Event.KeyEvent.wRepeatCount = 3;
		verify(console.WriteInput(Written, Count) && Count == 2);
		verify(console.GetNumberOfInputEvents(Count) && Count == 2);

		for (size_t i = 0; i != 3; ++i)
		{
			verify(console.PeekOneInput(Record) && Record.Event.KeyEvent.wVirtualKeyCode == 'A' && (i == 0 || Record.Event.KeyEvent.wRepeatCount == 1));
			verify(console.ReadOneInput(Record) && describe(Record) == key_down('A', L'a') && Record.Event.KeyEvent.wRepeatCount == 1);
			verify(console.GetNumberOfInputEvents(Count) && Count == 3 - i);
		}

		verify(console.ReadOneInput(Record) && describe(Record) == key_down('B', L'b'));
		verify(!console.PeekOneInput(Record));

		// Flush drops everything, including the repeats
		verify(console.WriteInput(Written, Count));
		verify(console.ReadOneInput(Record));
		verify(console.FlushInputBuffer());
		verify(console.GetNumberOfInputEvents(Count) && !Count);
		verify(!console.PeekOneInput(Record));

		// A sequence that is being received survives the flush
		terminal_process::child_report("1"sv);
		verify(console.ReadOneInput(Record) && describe(Record) == key_down('X', L'x'));
		verify(console.FlushInputBuffer());
		terminal_process::child_report("2"sv);
		verify(console.ReadOneInput(Record) && describe(Record) == key_down(VK_UP, {}, Enhanced));
	});

	Process.expect(entered);
	REQUIRE(Process.report(1) == "1");
	Process.send("x\x1B[1;"sv);
	REQUIRE(Process.report(1) == "2");
	Process.send("1A"sv);
	Process.wait_success();
}

TEST_CASE("terminal.pty.restore")
{
	const auto check_left = [](terminal_process& Process)
	{
		REQUIRE(Process.is_restored());
		const auto Output = Process.output();
		CAPTURE(Output);
		// Every mode that has been turned on
		for (const auto& i: { "\x1B[?1006l"sv, "\x1B[?1003l"sv, "\x1B[?1002l"sv, "\x1B[?1000l"sv, "\x1B[<u"sv, "\x1B[>4m"sv, "\x1B[?1004l"sv })
			REQUIRE(Output.contains(i));
		REQUIRE(Output.ends_with(left));
	};

	SECTION("explicit")
	{
		terminal_process Process([]
		{
			INPUT_RECORD Record;

			// More than once
			for (size_t i = 0; i != 2; ++i)
			{
				const auto Mode = enter_terminal();
				terminal_process::child_report("1"sv);
				verify(console.ReadOneInput(Record) && describe(Record) == key_down('X', L'x'));
				leave_terminal(Mode);

				// The records that have already been received do not depend on the mode
				size_t Count;
				verify(console.GetNumberOfInputEvents(Count) && Count == 1);
				verify(console.FlushInputBuffer());

				DWORD NewMode;
				verify(console.GetMode(console.GetInputHandle(), NewMode) && NewMode == Mode);
				terminal_process::child_report("2"sv);

				// An ordinary text input again
				wchar_t Buffer[16];
				size_t Size;
				verify(console.Read(Buffer, Size));
				verify(string_view(Buffer, Size) == L"z\xF3\x142w\n"sv);
			}
		});

		for (size_t i = 0; i != 2; ++i)
		{
			REQUIRE(Process.report(1) == "1");
			REQUIRE(Process.is_raw());
			Process.expect(entered);
			Process.send("x"sv);
			REQUIRE(Process.report(1) == "2");
			check_left(Process);
			Process.send("z\xC3\xB3\xC5\x82w\n"sv);
		}

		Process.wait_success();
	}

	SECTION("exit")
	{
		terminal_process Process([]
		{
			enter_terminal();
			exit(0);
		});

		Process.wait_success();
		check_left(Process);
	}

	for (const auto Signal: { SIGTERM, SIGHUP, SIGINT, SIGSEGV, SIGABRT })
	{
		DYNAMIC_SECTION("signal " << Signal)
		{
			terminal_process Process(report_input);
			Process.expect(entered);
			// Make sure that the handlers are already there
			Process.send("x"sv);
			REQUIRE(Process.report(1) == "+");
			Process.signal_process(Signal);

			const auto Status = Process.wait();
			REQUIRE(WIFSIGNALED(Status));
			REQUIRE(WTERMSIG(Status) == Signal);
			check_left(Process);
		}
	}
}

TEST_CASE("terminal.pty.suspend")
{
	terminal_process Process([]
	{
		// A tiny shell
		verify(signal(SIGTTOU, SIG_IGN) != SIG_ERR);

		const auto Job = fork();
		verify(Job >= 0);

		if (!Job)
		{
			verify(!setpgid(0, 0));
			verify(!tcsetpgrp(STDIN_FILENO, getpid()));
			verify(signal(SIGTTOU, SIG_DFL) != SIG_ERR);
			report_input();
			_exit(0);
		}

		// Both do it, so that it does not matter who is the first. There is no exec, so it must succeed for both.
		verify(Job > 1);
		verify(!setpgid(Job, Job));

		int Status;
		verify(waitpid(Job, &Status, WUNTRACED) == Job && WIFSTOPPED(Status));
		verify(!tcsetpgrp(STDIN_FILENO, getpid()));
		terminal_process::child_report("stopped"sv);

		char Char;
		verify(::read(STDIN_FILENO, &Char, 1) == 1);

		verify(!tcsetpgrp(STDIN_FILENO, Job));
		// The group exists: setpgid succeeded and the leader has not been reaped yet
		verify(!kill(-Job, SIGCONT));
		verify(waitpid(Job, &Status, 0) == Job);
		verify(WIFSIGNALED(Status) && WTERMSIG(Status) == SIGTERM);
	});

	const auto Press = press('X', L'x');

	Process.expect(entered);
	Process.send("x"sv);
	REQUIRE(Process.report(Press.size()) == Press);

	const auto Job = Process.foreground_process();
	REQUIRE(!kill(Job, SIGTSTP));
	REQUIRE(Process.report(7) == "stopped");
	REQUIRE(Process.is_restored());
	Process.expect(left);

	// While it was sleeping
	Process.resize(90, 20);
	Process.send("\n"sv);
	Process.expect(entered);
	REQUIRE(Process.report(7) == "S90x20 ");
	REQUIRE(Process.is_raw());
	Process.send("x"sv);
	REQUIRE(Process.report(Press.size()) == Press);

	REQUIRE(!kill(Job, SIGTERM));
	Process.wait_success();
	REQUIRE(Process.is_restored());
}

TEST_CASE("terminal.pty.event")
{
	SECTION("closed standard descriptors")
	{
		// Every combination of closed ones
		for (unsigned Mask = 1; Mask != 8; ++Mask)
		{
			CAPTURE(Mask);

			terminal_process Process([&]
			{
				for (const auto i: { STDIN_FILENO, STDOUT_FILENO, STDERR_FILENO })
				{
					if (Mask & 1 << i)
						verify(!close(i));
				}

				const auto verify_closed = [&]
				{
					for (const auto i: { STDIN_FILENO, STDOUT_FILENO, STDERR_FILENO })
						verify((fcntl(i, F_GETFD) == -1) == ((Mask & 1 << i) != 0));
				};

				const auto Event = os::terminal::make_event();
				verify(Event > STDERR_FILENO);
				verify((fcntl(Event, F_GETFD) & FD_CLOEXEC) != 0);
				verify((fcntl(Event, F_GETFL) & O_NONBLOCK) != 0);
				verify_closed();

				// There is a free descriptor, but only a standard one
				rlimit Limit;
				verify(!getrlimit(RLIMIT_NOFILE, &Limit));
				Limit.rlim_cur = STDERR_FILENO + 1;
				verify(!setrlimit(RLIMIT_NOFILE, &Limit));

				verify(os::terminal::make_event() == -1);
				verify_closed();
			});

			Process.wait_success();
		}
	}

	SECTION("failure")
	{
		terminal_process Process([]
		{
			// As if it had failed in the constructor
			auto& Event = os::terminal::s_Session.Event;
			verify(Event > STDERR_FILENO);
			verify(!close(std::exchange(Event, -1)));

			rlimit Limit;
			verify(!getrlimit(RLIMIT_NOFILE, &Limit));
			auto NewLimit = Limit;
			NewLimit.rlim_cur = STDERR_FILENO + 1;
			verify(!setrlimit(RLIMIT_NOFILE, &NewLimit));

			const auto Input = console.GetInputHandle();
			DWORD Mode, NewMode;
			verify(console.GetMode(Input, Mode));

			// An error, and nothing has changed
			verify(!console.SetMode(Input, ENABLE_WINDOW_INPUT) && errno == EMFILE);
			verify(console.GetMode(Input, NewMode) && NewMode == Mode);

			INPUT_RECORD Records[]{ key_record(true, 'A', L'a', 0) };
			size_t Count;
			verify(!console.WriteInput(Records, Count) && errno == EMFILE && !Count);
			verify(console.GetNumberOfInputEvents(Count) && !Count);

			// Not forever
			verify(!setrlimit(RLIMIT_NOFILE, &Limit));
			verify(enter_terminal() == Mode);
			verify(Event > STDERR_FILENO);
			verify(console.WriteInput(Records, Count) && Count == 1);
			leave_terminal(Mode);
		});

		Process.wait_success();
		REQUIRE(Process.is_restored());
	}
}

TEST_CASE("terminal.pty.hangup")
{
	terminal_process Process([]
	{
		signal(SIGHUP, SIG_IGN);
		report_input();
	});

	Process.expect(entered);
	Process.hang_up();
	// An error, neither a hang nor an endless stream of events
	Process.wait_success();
}

TEST_CASE("terminal.pty.output")
{
	terminal_process Process([]
	{
		point Size;
		verify(console.GetSize(Size) && Size == point{ 80, 25 });
		verify(console.IsVtSupported());

		DWORD Mode;
		verify(console.GetMode(console.GetOutputHandle(), Mode));
		verify((Mode & ENABLE_VIRTUAL_TERMINAL_PROCESSING) != 0);

		// Not possible here, so must not succeed
		errno = 0;
		verify(!console.SetMode(console.GetOutputHandle(), 0) && errno == ENOTSUP);

		verify(console.SetTitle(L"za\x17C\xF3\x142\x107 \x1B]0;evil\x07\x9C\r\n|"sv));
		verify(console.GetTitle() == L"za\x17C\xF3\x142\x107 \x1B]0;evil\x07\x9C\r\n|"sv);
		console.propagate_cd(L"/tmp/a b\x1B\x07%\x105"sv);
		console.propagate_cd({});
		std::wcout << L"\x105|" << std::flush;
		verify(!!std::wcout);
	});

	Process.wait_success();

	const auto Title = Process.expect("|\x1B\\"sv);
	CAPTURE(Title);
	REQUIRE(Title.starts_with("\x1B]2;za\xC5\xBC\xC3\xB3\xC5\x82\xC4\x87 "sv));

	// Nothing in between can terminate the command
	const auto Text = std::string_view(Title).substr(4, Title.size() - 4 - 2);
	REQUIRE(std::ranges::none_of(Text, [](char const Char){ return static_cast<unsigned char>(Char) < ' ' || Char == '\x7F'; }));
	REQUIRE(!Text.contains("\xC2\x9C"sv));

	const auto Directory = Process.expect("\x1B\\"sv);
	CAPTURE(Directory);
	REQUIRE(Directory.starts_with("\x1B]7;file://"sv));
	REQUIRE(Directory.ends_with("/tmp/a%20b%1B%07%25%C4%85\x1B\\"sv));

	REQUIRE(Process.output() == "\xC4\x85|");
}

namespace
{
	// Just enough of a terminal to see what the user would see. Anything unexpected is an error.
	class test_screen
	{
	public:
		struct cell
		{
			// 0: the second half of a wide character
			wchar_t Char{ L' ' };
			std::string Attributes;
		};

		explicit test_screen(point const Size = { 80, 25 })
		{
			resize(Size);
		}

		void resize(point const Size)
		{
			m_Size = Size;
			m_Cells.assign(Size.y, std::vector<cell>(Size.x));
			m_Cursor = m_Saved = {};
			IsWrapPending = false;
		}

		void feed(std::string_view const Data)
		{
			m_Data += Data;
			std::string_view Rest = m_Data;

			while (!Rest.empty())
			{
				if (Rest.front() == '\x1B')
				{
					if (!escape(Rest))
						break;
					continue;
				}

				wchar_t Char;
				const auto Size = os::terminal::decode_utf8(Rest, Char);
				if (!Size)
					break;

				Rest.remove_prefix(Size);

				// Cancel
				if (Char == L'\x18')
					continue;

				put(Char);
			}

			m_Data.erase(0, m_Data.size() - Rest.size());
		}

		std::wstring line(int const Row) const
		{
			std::wstring Result;
			for (const auto& i: m_Cells[Row])
			{
				if (i.Char)
					Result += i.Char;
			}
			return Result;
		}

		cell const& at(int const X, int const Y) const { return m_Cells[Y][X]; }

		bool is_empty() const
		{
			return std::ranges::all_of(m_Cells, [](auto const& Row)
			{
				return std::ranges::all_of(Row, [](cell const& i){ return i.Char == L' ' && i.Attributes.empty(); });
			});
		}

		point m_Cursor;
		std::string Shape;
		size_t Scrolls{}, Enters{}, Leaves{};
		bool IsAlternate{}, IsCursorVisible{ true }, IsWrapping{ true }, IsSynchronized{}, IsWrapPending{};

	private:
		void next_line()
		{
			if (m_Cursor.y == m_Size.y - 1)
				++Scrolls;
			else
				++m_Cursor.y;
		}

		void put(wchar_t const Char)
		{
			if (Char == L'\r')
			{
				m_Cursor.x = 0;
				IsWrapPending = false;
				return;
			}

			if (Char == L'\n')
			{
				next_line();
				IsWrapPending = false;
				return;
			}

			const auto Width = static_cast<int>(os::terminal::character_width(Char));
			if (!Width)
				FAIL("Unexpected character " << static_cast<unsigned>(Char));

			if (IsWrapPending || m_Cursor.x + Width > m_Size.x)
			{
				if (IsWrapping)
				{
					m_Cursor.x = 0;
					next_line();
				}
				else
					m_Cursor.x = m_Size.x - Width;

				IsWrapPending = false;
			}

			auto& Row = m_Cells[m_Cursor.y];

			if (!Row[m_Cursor.x].Char)
				Row[m_Cursor.x - 1].Char = L' ';

			if (const auto End = m_Cursor.x + Width; End != m_Size.x && !Row[End].Char)
				Row[End].Char = L' ';

			Row[m_Cursor.x] = { Char, m_Attributes };
			if (Width == 2)
				Row[m_Cursor.x + 1] = { L'\0', m_Attributes };

			m_Cursor.x += Width;

			if (m_Cursor.x == m_Size.x)
			{
				--m_Cursor.x;
				IsWrapPending = true;
			}
		}

		bool escape(std::string_view& Data)
		{
			if (Data.size() < 3)
				return false;

			if (Data.starts_with("\x1B#5"sv))
			{
				Data.remove_prefix(3);
				return true;
			}

			if (Data[1] != '[')
				FAIL("Unexpected sequence " << Catch::Detail::stringify(std::string(Data.substr(0, 32))));

			const auto End = std::ranges::find_if(Data.begin() + 2, Data.end(), [](char const Char){ return !in_closed_range(' ', Char, '?'); });
			if (End == Data.end())
				return false;

			const std::string Parameters(Data.begin() + 2, End);
			const auto Final = *End;
			Data.remove_prefix(End + 1 - Data.begin());

			// Cancelled
			if (Final == '\x18')
				return true;

			csi(Parameters, Final);
			return true;
		}

		void csi(std::string const& Parameters, char const Final)
		{
			if (Parameters.starts_with('?') && (Final == 'h' || Final == 'l'))
			{
				const auto Mode = Parameters.substr(1);
				const auto IsOn = Final == 'h';

				if (Mode == "1049"sv)
				{
					REQUIRE(IsAlternate != IsOn);
					IsAlternate = IsOn;
					++(IsOn? Enters : Leaves);
				}
				else if (Mode == "25"sv)
					IsCursorVisible = IsOn;
				else if (Mode == "7"sv)
					IsWrapping = IsOn;
				else if (Mode == "2026"sv)
					IsSynchronized = IsOn;
				else
					REQUIRE(std::ranges::contains(std::array{ "1000"sv, "1002"sv, "1003"sv, "1004"sv, "1006"sv }, Mode));

				return;
			}

			switch (Final)
			{
			case 'H':
				{
					int X = 1, Y = 1;
					if (!Parameters.empty())
						REQUIRE(sscanf(Parameters.c_str(), "%d;%d", &Y, &X) == 2);
					m_Cursor = { std::min(X, m_Size.x) - 1, std::min(Y, m_Size.y) - 1 };
					IsWrapPending = false;
				}
				return;

			case 'B':
				REQUIRE(Parameters == "1"sv);
				m_Cursor.y = std::min(m_Cursor.y + 1, m_Size.y - 1);
				IsWrapPending = false;
				return;

			case 's':
				REQUIRE(Parameters.empty());
				m_Saved = m_Cursor;
				return;

			case 'u':
				if (Parameters.empty())
				{
					m_Cursor = m_Saved;
					IsWrapPending = false;
				}
				else
					REQUIRE(std::ranges::contains(std::array{ ">31"sv, "?"sv, "<"sv }, Parameters));
				return;

			case 'J':
				REQUIRE(Parameters == "2"sv);
				m_Cells.assign(m_Size.y, std::vector<cell>(m_Size.x));
				return;

			case 'r':
				REQUIRE(Parameters.empty());
				m_Cursor = {};
				return;

			case 'm':
				if (Parameters.starts_with('>'))
					return;
				if (Parameters.empty())
					m_Attributes.clear();
				else
					m_Attributes += '[' + Parameters + ']';
				return;

			case 'q':
				REQUIRE(Parameters.ends_with(' '));
				Shape = Parameters;
				return;

			case 'n':
				REQUIRE(Parameters == "6"sv);
				return;

			case 't':
				return;

			default:
				FAIL("Unexpected sequence " << Catch::Detail::stringify(Parameters + Final));
			}
		}

		point m_Size, m_Saved;
		std::vector<std::vector<cell>> m_Cells;
		std::string m_Data, m_Attributes;
	};

	FAR_CHAR_INFO make_cell(wchar_t const Char, FarColor const& Color = colors::default_color())
	{
		return { Char, {}, {}, Color };
	}

	matrix<FAR_CHAR_INFO> make_cells(size_t const Width, size_t const Height, wchar_t const Char)
	{
		matrix<FAR_CHAR_INFO> Result(Height, Width);
		std::ranges::fill(Result.vector(), make_cell(Char));
		return Result;
	}

	void wait_key()
	{
		INPUT_RECORD Record;
		do
			verify(console.ReadOneInput(Record));
		while (Record.EventType != KEY_EVENT || !Record.Event.KeyEvent.bKeyDown);
	}

	void wait_size_event(point const Size)
	{
		INPUT_RECORD Record;
		do
			verify(console.ReadOneInput(Record));
		while (Record.EventType != WINDOW_BUFFER_SIZE_EVENT);

		const auto EventSize = Record.Event.WindowBufferSizeEvent.dwSize;
		verify(point{ EventSize.X, EventSize.Y } == Size);
	}

	// Tell that everything is drawn and wait until it is checked
	void checkpoint()
	{
		terminal_process::child_report("."sv);
		wait_key();
	}

	void reach_checkpoint(terminal_process& Process, test_screen& Screen)
	{
		const auto Report = Process.report(1);
		INFO("Report: " << Report << Process.report(Report == "."? 0 : 100));
		REQUIRE(Report == ".");
		Screen.feed(Process.output());
		REQUIRE(!Screen.Scrolls);
		REQUIRE(!Screen.IsSynchronized);
		REQUIRE(Screen.IsWrapping);
	}
}

TEST_CASE("terminal.width")
{
	static const struct
	{
		wchar_t Char;
		size_t Width;
	}
	Tests[]
	{
		{ L' ',       1 },
		{ L'~',       1 },
		{ L'\x105',   1 },
		{ L'\x2551',  1 },
		{ L'\xFFFD',  1 },
		{ L'\x6F22',  2 },
		{ L'\x1F600', 2 },
		// Control, soft hyphen, combining, zero width joiner, RTL override, byte order mark
		{ L'\0',      0 },
		{ L'\x1B',    0 },
		{ L'\x7F',    0 },
		{ L'\x9B',    0 },
		{ L'\xAD',    0 },
		{ L'\x301',   0 },
		{ L'\x200D',  0 },
		{ L'\x202E',  0 },
		{ L'\xFEFF',  0 },
		// A byte that is not UTF-8, see os::fs
		{ L'\xDC80',  0 },
	};

	for (const auto& i: Tests)
	{
		CAPTURE(static_cast<unsigned>(i.Char));
		REQUIRE(os::terminal::character_width(i.Char) == i.Width);
	}
}

TEST_CASE("terminal.pty.screen.write")
{
	terminal_process Process([]
	{
		point Position;
		verify(!console.GetCursorPosition(Position) && errno == ENXIO);
		auto Cells = make_cells(80, 25, L'#');
		verify(!console.WriteOutput(Cells, { 0, 0, 79, 24 }) && errno == ENXIO);

		const auto Mode = enter_terminal();

		// The initial state is known
		verify(console.GetCursorPosition(Position) && Position == point{});
		matrix<FAR_CHAR_INFO> Read(25, 80);
		verify(console.ReadOutput(Read, { 0, 0, 79, 24 }));
		verify(Read.vector() == make_cells(80, 25, L' ').vector());

		// Everything, including the bottom right corner. The cursor stays where it is.
		verify(console.SetCursorPosition({ 7, 5 }));
		verify(console.WriteOutput(Cells, { 0, 0, 79, 24 }));
		verify(console.Commit());
		verify(console.GetCursorPosition(Position) && Position == point{ 7, 5 });
		verify(console.ReadOutput(Read, { 0, 0, 79, 24 }) && Read.vector() == Cells.vector());

		// Extreme coordinates
		{
			constexpr auto Min = std::numeric_limits<int>::min(), Max = std::numeric_limits<int>::max();
			rectangle const Screen{ 0, 0, 79, 24 }, Everything{ Min, Min, Max, Max };

			struct
			{
				point BufferCoord;
				rectangle Region;
			}
			const Invalid[]
			{
				{ {}, Everything },
				{ {}, { Min, 0, 79, 24 } },
				{ {}, { 0, Min, 79, 24 } },
				{ {}, { Min, Min, Min, Min } },
				{ {}, { Max, Max, Max, Max } },
				{ {}, { 0, 0, Min, Min } },
				{ { Min, 0 }, Screen },
				{ { 0, Min }, Screen },
				{ { Max, 0 }, Screen },
				{ { 0, Max }, Screen },
				{ { Max, Max }, Everything },
				{ { Min, Min }, { Max, Max, Max, Max } },
			};

			for (const auto& i: Invalid)
			{
				errno = 0;
				verify(!console.WriteOutput(Cells, i.BufferCoord, i.Region) && errno == EINVAL);
				errno = 0;
				verify(!console.ReadOutput(Read, i.BufferCoord, i.Region) && errno == EINVAL);
			}

			// These are fine: what is left is exactly the whole screen
			Read = make_cells(80, 25, L'?');
			verify(console.WriteOutput(Cells, { Min, Min }, Everything));
			verify(console.ReadOutput(Read, { Min, Min }, Everything) && Read.vector() == Cells.vector());
			Read = make_cells(80, 25, L'?');
			verify(console.WriteOutput(Cells, {}, { 0, 0, Max, Max }));
			verify(console.ReadOutput(Read, {}, { 0, 0, Max, Max }) && Read.vector() == Cells.vector());
		}

		checkpoint();

		// A file name that wants to be a command
		const auto Evil = L"\x1B[2J\x1B]0;x\x07\r\n\x9B" L"31m\x7F\x85\xDC9B"sv;
		for (size_t i = 0; i != Evil.size(); ++i)
			Cells[0, i] = make_cell(Evil[i]);
		verify(console.WriteOutput(Cells, { 0, 0 }, { 3, 2, static_cast<int>(3 + Evil.size() - 1), 2 }));
		verify(console.ReadOutput(Read, { 3, 2, 4, 2 }) && Read[0, 0].Char == L'\x2190' && Read[0, 1].Char == L'[');

		// Partially or completely outside
		Cells = make_cells(10, 4, L'@');
		verify(console.WriteOutput(Cells, { -6, -2, 3, 1 }));
		verify(console.WriteOutput(Cells, { 76, 22, 85, 25 }));
		errno = 0;
		verify(!console.WriteOutput(Cells, { 80, 0, 89, 3 }) && errno == EINVAL);
		verify(!console.WriteOutput(Cells, { 0, -4, 9, -1 }));
		// The buffer is smaller than the region
		verify(console.WriteOutput(Cells, { 8, 3 }, { 20, 10, 40, 20 }));

		// The part that is not on the screen is not touched
		Read = make_cells(4, 1, L'?');
		verify(console.ReadOutput(Read, { -2, 0, 1, 0 }));
		verify(Read[0, 0].Char == L'?' && Read[0, 1].Char == L'?' && Read[0, 2].Char == L'@' && Read[0, 3].Char == L'@');

		verify(!console.SetCursorPosition({ 80, 0 }) && errno == EINVAL);
		verify(console.GetCursorPosition(Position) && Position == point{ 7, 5 });
		checkpoint();

		CONSOLE_CURSOR_INFO Initial, Info;
		verify(console.GetCursorInfo(Initial) && Initial.bVisible);
		verify(console.SetCursorInfo({ 99, FALSE }));
		verify(console.GetCursorInfo(Info) && Info.dwSize == 99 && !Info.bVisible);
		verify(!console.SetCursorInfo({ 0, TRUE }) && errno == EINVAL);
		// It was hidden before, so must be hidden after
		verify(console.WriteOutput(Cells, { 0, 24, 9, 24 }));
		checkpoint();
		verify(console.SetCursorInfo(Initial));
		checkpoint();

		rectangle Window;
		verify(console.GetWindowRect(Window) && Window == rectangle{ 0, 0, 79, 24 });
		verify(console.IsPositionVisible({ 79, 24 }) && !console.IsPositionVisible({ 79, 25 }));

		CONSOLE_SCREEN_BUFFER_INFO csbi;
		verify(get_console_screen_buffer_info(console.GetOutputHandle(), &csbi));
		verify(csbi.dwSize.X == 80 && csbi.dwSize.Y == 25 && csbi.dwCursorPosition.X == 7 && csbi.dwCursorPosition.Y == 5);

		FarColor Color = colors::NtColorToFarColor(F_YELLOW | B_BLUE);
		verify(console.Clear(Color));
		verify(console.ReadOutput(Read, { 0, 24, 3, 24 }) && Read[0, 3] == make_cell(L' ', Color));
		checkpoint();

		leave_terminal(Mode);
		verify(!console.ReadOutput(Read, { 0, 0, 3, 0 }) && errno == ENXIO);
	});

	test_screen Screen;

	reach_checkpoint(Process, Screen);
	REQUIRE(Screen.IsAlternate);
	for (const auto i: std::views::iota(0, 25))
		REQUIRE(Screen.line(i) == std::wstring(80, L'#'));
	REQUIRE(Screen.m_Cursor == point{ 7, 5 });
	REQUIRE(Screen.IsCursorVisible);
	Process.send("x"sv);

	reach_checkpoint(Process, Screen);
	REQUIRE(Screen.line(2).substr(0, 30) == L"###\x2190[2J\x2190]0;x\x2022\x266A\x25D9\xFFFD" L"31m\x2302\xFFFD\xFFFD########"sv);
	REQUIRE(Screen.line(0).starts_with(L"@@@@#"));
	REQUIRE(Screen.line(1).starts_with(L"@@@@#"));
	REQUIRE(Screen.line(21).ends_with(L"#"));
	REQUIRE(Screen.line(22).ends_with(L"#@@@@"));
	REQUIRE(Screen.line(24).ends_with(L"#@@@@"));
	REQUIRE(Screen.line(10).substr(19, 4) == L"#@@#");
	REQUIRE(Screen.line(11).substr(19, 4) == L"####");
	REQUIRE(Screen.m_Cursor == point{ 7, 5 });
	Process.send("x"sv);

	reach_checkpoint(Process, Screen);
	REQUIRE(!Screen.IsCursorVisible);
	REQUIRE(Screen.Shape == "1 ");
	REQUIRE(Screen.line(24).starts_with(L"@@@@@@@@@@#"));
	Process.send("x"sv);

	reach_checkpoint(Process, Screen);
	REQUIRE(Screen.IsCursorVisible);
	REQUIRE(Screen.Shape == "0 ");
	Process.send("x"sv);

	reach_checkpoint(Process, Screen);
	REQUIRE(Screen.at(79, 24).Char == L' ');
	REQUIRE(Screen.at(79, 24).Attributes == "[93;44]");
	Process.send("x"sv);

	Process.wait_success();
	REQUIRE(Process.is_restored());
	Screen.feed(Process.output());
	REQUIRE(!Screen.IsAlternate);
	REQUIRE(Screen.Enters == 1);
	REQUIRE(Screen.Leaves == 1);
	REQUIRE(Screen.is_empty());
}

TEST_CASE("terminal.pty.screen.wide")
{
	terminal_process Process([]
	{
		enter_terminal();

		// e + acute accent, RTL override
		const auto Str = L"a\x6F22\x1F600" L"e\x301\x202E|"sv;
		matrix<FAR_CHAR_INFO> Buffer(1, 16), Read(1, 16);

		const auto write = [&](int const Row)
		{
			const auto Cells = text_to_char_info(Str, Buffer.width());
			std::ranges::fill(Buffer.vector(), make_cell(L'.'));
			for (size_t i = 0; i != Cells.size(); ++i)
				Buffer[0, i] = make_cell(Cells[i].Char), Buffer[0, i].Attributes.Flags |= Cells[i].Attributes.Flags & (COMMON_LVB_LEADING_BYTE | COMMON_LVB_TRAILING_BYTE);

			verify(console.WriteOutput(Buffer, { 0, Row, 15, Row }));
			verify(console.ReadOutput(Read, { 0, Row, 15, Row }));
			return Cells.size();
		};

		// Wide characters have only one cell, so there is no place for them
		verify(write(0) == 7);
		verify(Read[0, 1].Char == L'\xFFFD' && Read[0, 2].Char == L'\xFFFD' && Read[0, 3].Char == L'e' && Read[0, 7].Char == L'.');

		char_width::enable(true);
		verify(write(1) == 9);
		verify(Read[0, 1].Char == L'\x6F22' && Read[0, 2].Char == L'\x6F22' && Read[0, 3].Char == L'\x1F600' && Read[0, 5].Char == L'e');
		verify((Read[0, 1].Attributes.Flags & COMMON_LVB_LEADING_BYTE) && (Read[0, 2].Attributes.Flags & COMMON_LVB_TRAILING_BYTE));

		// Writing back what has been read changes nothing
		verify(console.WriteOutput(Read, { 0, 2, 15, 2 }));

		// A half of each
		verify(write(3) == 9);
		auto Char = make_cells(1, 1, L'!');
		verify(console.WriteOutput(Char, { 2, 3, 2, 3 }) && console.WriteOutput(Char, { 3, 3, 3, 3 }));
		verify(console.ReadOutput(Read, { 0, 3, 15, 3 }));
		verify(Read[0, 1] == make_cell(L' ') && Read[0, 2] == make_cell(L'!') && Read[0, 3] == make_cell(L'!') && Read[0, 4] == make_cell(L' '));

		// It does not fit at the right edge
		verify(console.WriteOutput(Buffer, { 78, 4, 93, 4 }));
		checkpoint();
	});

	test_screen Screen;
	reach_checkpoint(Process, Screen);
	REQUIRE(Screen.line(0).starts_with(L"a\xFFFD\xFFFD" L"e\xFFFD\xFFFD|........."));
	REQUIRE(Screen.line(1).starts_with(L"a\x6F22\x1F600" L"e\xFFFD\xFFFD|......."));
	REQUIRE(Screen.line(2) == Screen.line(1));
	REQUIRE(Screen.line(3).starts_with(L"a !! e\xFFFD\xFFFD|......."));
	REQUIRE(Screen.line(4) == std::wstring(78, L' ') + L"a ");
}

TEST_CASE("terminal.pty.screen.buffer")
{
	terminal_process Process([]
	{
		enter_terminal();
		ScrX = 79;
		ScrY = 24;

		const auto
			Color = colors::NtColorToFarColor(F_WHITE | B_RED),
			TrueColor = FarColor{ FCF_FG_BOLD, { 0xFF030201 }, { 0xFF060504 }, {} };

		// The original buffer and the original console
		ScreenBuf Source;
		Source.AllocBuf(25, 80);
		Source.FillRect({ 0, 0, 79, 24 }, make_cell(L'-', Color));
		Source.FillRect({ 10, 10, 200, 11 }, make_cell(L'+', TrueColor));

		matrix<FAR_CHAR_INFO> Cells(25, 80), Read(25, 80);
		Source.Read({ 0, 0, 79, 24 }, Cells);
		rectangle const Regions[]{ { 0, 0, 79, 9 }, { 0, 10, 79, 24 } };
		verify(console.WriteOutputGather(Cells, Regions));
		verify(console.SetCursorPosition({ 1, 2 }));

		ScreenBuf Destination;
		Destination.AllocBuf(25, 80);
		Destination.FillBuf();
		verify(Destination.GetCursorPos() == point{ 1, 2 });
		Destination.Read({ 0, 0, 79, 24 }, Read);

		for (size_t i = 0; i != Cells.size(); ++i)
		{
			auto Expected = Cells.vector()[i], Actual = Read.vector()[i];
			verify(Actual.Char == Expected.Char && Actual.Attributes.Flags == (Expected.Attributes.Flags | FCF_FOREIGN));
			verify(colors::opaque(Actual.Attributes.ForegroundColor) == Expected.Attributes.ForegroundColor);
		}
		checkpoint();

		// It looks the same when drawn from there
		verify(console.Clear(colors::default_color()));
		verify(console.WriteOutput(Read, { 0, 0, 79, 24 }));
		checkpoint();
	});

	test_screen Screen;

	for (size_t i = 0; i != 2; ++i)
	{
		reach_checkpoint(Process, Screen);
		REQUIRE(Screen.at(0, 0).Char == L'-');
		REQUIRE(Screen.at(0, 0).Attributes == "[97;41]");
		REQUIRE(Screen.at(79, 11).Char == L'+');
		REQUIRE(Screen.at(79, 11).Attributes == "[97;41][38;2;1;2;3;48;2;4;5;6;1]");
		REQUIRE(Screen.at(79, 24).Char == L'-');
		REQUIRE(Screen.m_Cursor == point{ 1, 2 });
		Process.send("x"sv);
	}

	Process.wait_success();
}

TEST_CASE("terminal.pty.screen.text")
{
	terminal_process Process([]
	{
		const auto Mode = enter_terminal();

		FarColor Color, Current;
		verify(console.GetTextAttributes(Color));
		auto Bold = colors::NtColorToFarColor(F_LIGHTGREEN | B_BLACK);
		Bold.Flags |= FCF_FG_BOLD;
		verify(console.SetTextAttributes(Bold) && console.GetTextAttributes(Current) && Current == Bold);
		verify(console.Write(L"text\r\n"sv));
		verify(console.SetTextAttributes(Color));
		std::wcout << L"more" << std::flush;

		// We know neither what nor where it is, but the terminal knows where
		matrix<FAR_CHAR_INFO> Cells(1, 1);
		verify(!console.ReadOutput(Cells, { 0, 0, 0, 0 }) && errno == ENODATA);
		point Position;
		verify(console.GetCursorPosition(Position) && Position == point{ 4, 1 });
		verify(console.GetCursorPosition(Position) && Position == point{ 4, 1 });

		// The key that came first is still there
		INPUT_RECORD Record;
		verify(console.PeekOneInput(Record) && describe(Record) == key_down('Q', L'q'));
		wait_key();

		// What has been written after that is known
		Cells = make_cells(1, 1, L'!');
		verify(console.WriteOutput(Cells, { 5, 5, 5, 5 }) && console.ReadOutput(Cells, { 5, 5, 5, 5 }));
		verify(!console.ReadOutput(Cells, { 6, 5, 6, 5 }) && errno == ENODATA);
		checkpoint();

		// No answer
		verify(console.Write(L"z"sv));
		const auto Start = os::terminal::clock::now();
		verify(!console.GetCursorPosition(Position) && errno == ETIMEDOUT);
		verify(os::terminal::clock::now() - Start >= 1s);
		for (size_t i = 0; i != 100; ++i)
			verify(!console.GetCursorPosition(Position) && errno == ETIMEDOUT);
		verify(os::terminal::clock::now() - Start < 2s);

		// It is still possible to draw, and then the position is known
		verify(console.WriteOutput(Cells, { 7, 7, 7, 7 }));
		verify(console.GetCursorPosition(Position));

		// The attributes do not leak to the shell
		verify(console.SetTextAttributes(Bold));
		leave_terminal(Mode);
		verify(console.GetTextAttributes(Current) && Current == Color);
	});

	test_screen Screen;
	Screen.feed(Process.expect("\x1B[6n"sv));
	REQUIRE(Screen.m_Cursor == point{ 4, 1 });
	REQUIRE(Screen.line(0).starts_with(L"text "));
	REQUIRE(Screen.at(0, 0).Attributes.ends_with(";1]"));
	// Not bold anymore
	REQUIRE(Screen.at(0, 1).Char == L'm');
	REQUIRE(!Screen.at(0, 1).Attributes.contains("1]"));
	Process.send("q\x1B[2;5R"sv);

	reach_checkpoint(Process, Screen);
	REQUIRE(Screen.at(5, 5).Char == L'!');
	REQUIRE(Screen.m_Cursor == point{ 4, 1 });
	Process.send("x"sv);

	Process.wait_success();
	Screen.feed(Process.output());
	REQUIRE(!Screen.IsAlternate);
	REQUIRE(Screen.IsCursorVisible);
}

TEST_CASE("terminal.pty.screen.resize")
{
	terminal_process Process([]
	{
		enter_terminal();
		auto Cells = make_cells(80, 25, L'#');
		verify(console.WriteOutput(Cells, { 0, 0, 79, 24 }));
		verify(console.SetCursorPosition({ 70, 20 }));
		terminal_process::child_report("."sv);

		wait_size_event({ 40, 10 });

		// Nobody knows what is there now, but the cursor cannot be outside
		verify(!console.ReadOutput(Cells, { 0, 0, 0, 0 }) && errno == ENODATA);
		point Position;
		verify(console.GetCursorPosition(Position) && Position == point{ 39, 9 });

		// The old size
		verify(console.WriteOutput(Cells, { 0, 0, 79, 24 }));
		verify(console.ReadOutput(Cells, { 0, 0, 39, 9 }));
		checkpoint();

		// Too large, nothing must be allocated
		point Invalid;
		verify(!console.GetSize(Invalid) && errno == ERANGE);
		for (size_t i = 0; i != 2; ++i)
		{
			errno = 0;
			verify(!console.WriteOutput(Cells, { 0, 0, 79, 24 }) && errno == ERANGE);
			errno = 0;
			verify(!console.ReadOutput(Cells, { 0, 0, 0, 0 }) && errno == ERANGE);
			errno = 0;
			verify(!console.GetCursorPosition(Position) && errno == ERANGE);
		}
		checkpoint();

#ifndef __APPLE__ // RLIMIT_DATA does not affect malloc there
		// Acceptable, but there is no memory
		rlimit Limit;
		verify(!getrlimit(RLIMIT_DATA, &Limit));
		auto SmallLimit = Limit;
		SmallLimit.rlim_cur = 32 * 1024 * 1024;
		verify(!setrlimit(RLIMIT_DATA, &SmallLimit));
		for (size_t i = 0; i != 2; ++i)
		{
			errno = 0;
			verify(!console.ReadOutput(Cells, { 0, 0, 0, 0 }) && errno == ENOMEM);
		}
		verify(!setrlimit(RLIMIT_DATA, &Limit));
#endif
		checkpoint();

		// The size is the same as before all that, but the contents are not known anymore
		errno = 0;
		verify(!console.ReadOutput(Cells, { 0, 0, 0, 0 }) && errno == ENODATA);
		verify(console.SetCursorPosition({ 1, 2 }));
		Cells = make_cells(40, 10, L'@');
		verify(console.WriteOutput(Cells, { 0, 0, 39, 9 }));
		auto Read = make_cells(40, 10, L'?');
		verify(console.ReadOutput(Read, { 0, 0, 39, 9 }) && Read.vector() == Cells.vector());
		checkpoint();
	});

	test_screen Screen;
	reach_checkpoint(Process, Screen);
	REQUIRE(Screen.m_Cursor == point{ 70, 20 });

	Process.resize(40, 10);
	Screen.resize({ 40, 10 });

	reach_checkpoint(Process, Screen);
	for (const auto i: std::views::iota(0, 10))
		REQUIRE(Screen.line(i) == std::wstring(40, L'#'));
	REQUIRE(Screen.m_Cursor == point{ 39, 9 });

	Process.resize(65535, 65535);
	Process.send("x"sv);
	reach_checkpoint(Process, Screen);

	Process.resize(1500, 1500);
	Process.send("x"sv);
	reach_checkpoint(Process, Screen);

	Process.resize(40, 10);
	Process.send("x"sv);
	reach_checkpoint(Process, Screen);
	for (const auto i: std::views::iota(0, 10))
		REQUIRE(Screen.line(i) == std::wstring(40, L'@'));
	REQUIRE(Screen.m_Cursor == point{ 1, 2 });
	Process.send("x"sv);
	Process.wait_success();

	// The terminal is smaller than the process thinks
	terminal_process Late([]
	{
		enter_terminal();
		auto Cells = make_cells(80, 25, L'#');
		verify(console.WriteOutput(Cells, { 0, 0, 79, 24 }));
		checkpoint();
	});

	test_screen SmallScreen({ 40, 10 });
	reach_checkpoint(Late, SmallScreen);
}

TEST_CASE("terminal.pty.screen.term")
{
	terminal_process Dumb([]
	{
		const auto Mode = enter_terminal();
		auto Cells = make_cells(80, 25, L'#');
		rectangle const Regions[]{ { 0, 0, 79, 24 } };
		FarColor Color;

		const auto verify_unsupported = [](bool const Result)
		{
			verify(!Result && std::exchange(errno, 0) == ENOTSUP);
		};

		verify_unsupported(console.WriteOutput(Cells, Regions[0]));
		verify_unsupported(console.GetTextAttributes(Color));
		verify_unsupported(console.SetTextAttributes(colors::default_color()));
		verify_unsupported(console.SetCursorInfo({ 99, FALSE }));
		leave_terminal(Mode);
	}, "dumb");

	Dumb.wait_success();
	REQUIRE(Dumb.output().empty());

	// The Linux console has its own sequence for the shape of the cursor
	terminal_process Linux([]
	{
		const auto Mode = enter_terminal();
		auto Cells = make_cells(80, 25, L'#');
		verify(console.SetCursorInfo({ 99, FALSE }));
		verify(console.WriteOutput(Cells, { 0, 0, 79, 24 }));
		checkpoint();
		leave_terminal(Mode);
	}, "linux");

	test_screen Screen;
	reach_checkpoint(Linux, Screen);
	REQUIRE(Screen.line(24) == std::wstring(80, L'#'));
	REQUIRE(!Screen.IsCursorVisible);
	Linux.send("x"sv);
	Linux.wait_success();
	Screen.feed(Linux.output());
	REQUIRE(!Screen.IsAlternate);
	REQUIRE(Screen.IsCursorVisible);
	REQUIRE(Screen.Shape.empty());
}

TEST_CASE("terminal.pty.screen.lifecycle")
{
	SECTION("lost contents")
	{
		terminal_process Process([]
		{
			const auto Mode = enter_terminal();
			auto Cells = make_cells(80, 25, L'#');

			for (size_t i = 0; i != 3; ++i)
			{
				verify(console.WriteOutput(Cells, { 0, 0, 79, 24 }));
				verify(console.SetCursorInfo({ 10, FALSE }));
				terminal_process::child_report("."sv);

				// The size is the same, but everything must be redrawn
				wait_size_event({});
				CONSOLE_CURSOR_INFO Info;
				verify(console.GetCursorInfo(Info) && Info.bVisible);
			}

			leave_terminal(Mode);
		});

		test_screen Screen;

		// There is no shell, so SIGTSTP does not stop it, but everything else is the same
		for (const auto Signal: { SIGTSTP, SIGSTOP, SIGTSTP })
		{
			CAPTURE(Signal);
			reach_checkpoint(Process, Screen);
			REQUIRE(Screen.IsAlternate);
			REQUIRE(Screen.line(24) == std::wstring(80, L'#'));
			REQUIRE(!Screen.IsCursorVisible);

			Process.signal_process(Signal);
			if (Signal == SIGSTOP)
				Process.signal_process(SIGCONT);
		}

		Process.wait_success();
		Screen.feed(Process.output());
		REQUIRE(!Screen.IsAlternate);
		REQUIRE(Screen.Enters == 3);
		REQUIRE(Screen.Leaves == 3);
	}

	SECTION("stopped while writing")
	{
		terminal_process Process([]
		{
			enter_terminal();
			auto Cells = make_cells(80, 25, L'#');
			for (size_t i = 0; i != Cells.size(); i += 2)
				Cells.vector()[i].Attributes = colors::NtColorToFarColor(F_YELLOW | B_BLUE);

			for (INPUT_RECORD Record{}; !console.PeekOneInput(Record) || Record.EventType != KEY_EVENT;)
			{
				if (Record.EventType == WINDOW_BUFFER_SIZE_EVENT)
					(void)console.ReadOneInput(Record);

				Record = {};
				(void)console.WriteOutput(Cells, { 0, 0, 79, 24 });
			}

			wait_key();
			verify(console.WriteOutput(Cells, { 0, 0, 79, 24 }));
			checkpoint();
		});

		test_screen Screen;

		// The emulator complains if a sequence is broken
		for (size_t i = 0; i != 30; ++i)
		{
			Screen.feed(Process.expect("\x1B[?25h"sv));
			Process.signal_process(SIGTSTP);
			// It is back. The input that came before that is discarded.
			Screen.feed(Process.expect("\x1B[?1006h"sv));
		}

		Process.send("x"sv);
		Screen.feed(Process.output_until_report());

		reach_checkpoint(Process, Screen);
		REQUIRE(Screen.IsAlternate);
		REQUIRE(Screen.Enters > 1);
		REQUIRE(Screen.line(24) == std::wstring(80, L'#'));
	}

	SECTION("killed while writing")
	{
		for (const auto Signal: { SIGTERM, SIGINT, SIGSEGV })
		{
			CAPTURE(Signal);

			terminal_process Process([]
			{
				enter_terminal();
				auto Cells = make_cells(80, 25, L'#');
				verify(console.SetCursorInfo({ 99, FALSE }));
				for (;;)
				{
					rectangle const Regions[]{ { 0, 0, 79, 24 } };
					(void)console.WriteOutputGather(Cells, Regions);
				}
			});

			test_screen Screen;
			Screen.feed(Process.expect("####"sv));
			Process.signal_process(Signal);

			// It cannot exit until someone reads everything
			auto Rest = Process.expect("\x1B[?1049l"sv);
			Rest += Process.output();
			const auto Status = Process.wait();
			REQUIRE(WIFSIGNALED(Status));
			REQUIRE(WTERMSIG(Status) == Signal);
			REQUIRE(Process.is_restored());

			Screen.feed(Rest);
			REQUIRE(!Screen.IsAlternate);
			REQUIRE(Screen.IsCursorVisible);
			REQUIRE(Screen.IsWrapping);
			REQUIRE(!Screen.IsSynchronized);
			REQUIRE(Screen.Shape == "0 ");
			REQUIRE(!Screen.Scrolls);
			REQUIRE(Screen.is_empty());
		}
	}
}

namespace
{
	// The colors that the "user" has in the terminal
	COLORREF user_color(size_t const Index)
	{
		if (Index == 1)
			return RGB(0x12, 0x56, 0x9a);

		const auto Value = static_cast<unsigned>(Index);
		return RGB(Value, 255 - Value, Value ^ 0x55);
	}

	// NT is RGB, VT is BGR
	size_t vt_index(size_t const Index)
	{
		return Index < 16? (Index & 0b1010) | (Index & 1) << 2 | (Index & 4) >> 2 : Index;
	}

	std::string palette_query()
	{
		std::string Result = "\x1B]4";
		for (size_t i = 0; i != 256; ++i)
			Result += std::format(";{};?", vt_index(i));

		return Result + "\x1B\\\x1B[c";
	}

	std::string palette_sequence(function_ref<COLORREF(size_t)> const Color, bool const IsResponse)
	{
		std::string Result;
		for (size_t i = 0; i != 256; ++i)
		{
			if (IsResponse && i == 1)
			{
				// Not representable by COLORREF. NT index 1 is VT index 4.
				Result += "\x1B]4;4;rgb:1234/5678/9abc\x1B\\";
				continue;
			}

			const auto Value = Color(i);
			const auto R = Value & 0xFF, G = Value >> 8 & 0xFF, B = Value >> 16 & 0xFF;
			Result += IsResponse?
				std::format("\x1B]4;{};rgb:{:04x}/{:04x}/{:04x}\x1B\\", vt_index(i), R * 0x0101, G * 0x0101, B * 0x0101) :
				std::format("\x1B]4;{};rgb:{:02x}/{:02x}/{:02x}\x1B\\", vt_index(i), R, G, B);
		}

		return Result;
	}

	COLORREF far_color(size_t const Index)
	{
		return colors::default_palette()[Index];
	}

	constexpr auto device_attributes = "\x1B[?62;22c"sv;
}

TEST_CASE("terminal.pty.palette")
{
	const auto SetUser = palette_sequence(user_color, true), SetFar = palette_sequence(far_color, false);
	auto UserResponse = SetUser + std::string(device_attributes);
	UserResponse.replace(UserResponse.find("9abc"), 4, "9ABC");

	SECTION("lifecycle")
	{
		terminal_process Process([]
		{
			std::array<COLORREF, 256> Palette;
			verify(!console.GetPalette(Palette) && errno == ENXIO);
			verify(!console.SetPalette(colors::default_palette()) && errno == ENXIO);

			for (size_t Session = 0; Session != 2; ++Session)
			{
				const auto Mode = enter_terminal();

				verify(console.GetPalette(Palette));
				for (size_t i = 0; i != Palette.size(); ++i)
					verify(Palette[i] == user_color(i));

				// The key that came with the response
				INPUT_RECORD Record;
				verify(console.ReadOneInput(Record) && describe(Record) == key_down('Q', L'q'));
				verify(console.FlushInputBuffer());

				// Nothing to do
				verify(console.SetPalette(Palette));

				verify(console.SetPalette(colors::default_palette()));
				// The original one is already known
				Palette[7] = RGB(1, 2, 3);
				verify(console.SetPalette(Palette));
				verify(console.SetPalette(colors::default_palette()));
				checkpoint();
				// The unread input outlives the session, and the release of that key is still there
				verify(console.FlushInputBuffer());

				leave_terminal(Mode);
				terminal_process::child_report("!"sv);
			}
		});

		for (size_t Session = 0; Session != 2; ++Session)
		{
			CAPTURE(Session);

			Process.expect(palette_query());
			Process.send("q" + UserResponse);

			for (size_t i = 0; i != 2; ++i)
			{
				const auto Before = Process.expect(palette_query());
				REQUIRE(!Before.contains(";rgb:"));
				Process.send(UserResponse);
			}

			Process.expect(SetFar);
			REQUIRE(!Process.expect(SetFar).contains("?"));
			REQUIRE(Process.report(1) == ".");

			// The shell must not see our colors, and we must not see the original ones after that
			Process.signal_process(SIGTSTP);
			REQUIRE(Process.expect(left).contains(SetUser));
			const auto Entered = Process.expect(entered);
			REQUIRE(Entered.contains(SetFar));
			REQUIRE(!Entered.contains(SetUser));

			Process.send("x"sv);
			REQUIRE(Process.report(1) == "!");
			REQUIRE(Process.expect(left).contains(SetUser));
		}

		Process.wait_success();
		REQUIRE(!Process.output().contains("\x1B]4"));
	}

	SECTION("killed")
	{
		for (const auto Signal: { SIGTERM, SIGSEGV })
		{
			CAPTURE(Signal);

			terminal_process Process([]
			{
				enter_terminal();
				verify(console.SetPalette(colors::default_palette()));
				checkpoint();
			});

			Process.expect(palette_query());
			Process.send(UserResponse);
			Process.expect(SetFar);
			REQUIRE(Process.report(1) == ".");
			Process.signal_process(Signal);
			REQUIRE(Process.expect(left).contains(SetUser));
			REQUIRE(WTERMSIG(Process.wait()) == Signal);
		}
	}

	SECTION("unknown original")
	{
		static constexpr std::string_view Invalid[]
		{
			"4;0;rgb:zzzz/0000/0000"sv,
			"4;0;rgb:123z/0000/0000"sv,
			"4;0;rgb:1234:5678/9abc"sv,
			"4;0;rgb:1234/5678/9abc;extra"sv,
			"4;0x;rgb:1234/5678/9abc"sv,
			"4;0"sv,
		};

		// If we cannot restore it, we must not touch it
		terminal_process Process([]
		{
			const auto Mode = enter_terminal();

			verify(!console.SetPalette(colors::default_palette()) && errno == ENOTSUP);
			for (size_t i = 0; i != std::size(Invalid); ++i)
				verify(!console.SetPalette(colors::default_palette()) && errno == EPROTO);

			const auto Start = os::terminal::clock::now();
			verify(!console.SetPalette(colors::default_palette()) && errno == ETIMEDOUT);
			verify(os::terminal::clock::now() - Start >= 1s);
			for (size_t i = 0; i != 100; ++i)
				verify(!console.SetPalette(colors::default_palette()) && errno == ETIMEDOUT);
			verify(os::terminal::clock::now() - Start < 2s);

			leave_terminal(Mode);
		});

		Process.expect(palette_query());
		Process.send(device_attributes);
		for (const auto Response: Invalid)
		{
			Process.expect(palette_query());
			Process.send(std::format("\x1B]{}\x1B\\{}", Response, device_attributes));
		}
		Process.expect(palette_query());

		Process.wait_success();
		REQUIRE(!Process.output().contains("\x1B]4"));
	}

	SECTION("unsupported")
	{
		for (const auto Term: { "linux", "dumb" })
		{
			CAPTURE(Term);

			terminal_process Process([]
			{
				const auto Mode = enter_terminal();
				std::array<COLORREF, 256> Palette;
				verify(!console.GetPalette(Palette) && errno == ENOTSUP);
				verify(!console.SetPalette(colors::default_palette()) && errno == ENOTSUP);
				leave_terminal(Mode);
			}, Term);

			Process.wait_success();
			REQUIRE(!Process.output().contains("\x1B]4"));
		}
	}
}

TEST_CASE("terminal.pty.grapheme_clusters")
{
	static const struct
	{
		std::string_view Response;
		std::optional<bool> Result;
		int Errno;
	}
	Tests[]
	{
		{ "\x1B[?2027;1$y"sv, true },
		{ "\x1B[?2027;2$y"sv, false },
		{ "\x1B[?2027;3$y"sv, true },
		{ "\x1B[?2027;4$y"sv, false },
		{ "\x1B[?2027;0$y"sv, {}, ENOTSUP },
		{ {}, {}, ENOTSUP },
		{ "\x1B[?2026;1$y"sv, {}, EPROTO },
	};

	terminal_process Process([]
	{
		// It must not be remembered
		verify(!console.is_grapheme_clusters_on() && errno == ENXIO);
		verify(!char_width::is_grapheme_clusters_on());

		enter_terminal();

		for (const auto& i: Tests)
		{
			errno = 0;
			const auto Result = console.is_grapheme_clusters_on();
			verify(Result == i.Result && (Result || errno == i.Errno));
			verify(char_width::is_grapheme_clusters_on() == i.Result.value_or(false));
		}
	});

	for (const auto& i: Tests)
	{
		for (size_t n = 0; n != 2; ++n)
		{
			Process.expect("\x1B[?2027$p\x1B[c"sv);
			Process.send(std::string(i.Response) + std::string(device_attributes));
		}
	}

	Process.wait_success();
}

TEST_CASE("terminal.pty.initial_raw")
{
	terminal_process Process([]
	{
		termios Raw;
		verify(!tcgetattr(STDIN_FILENO, &Raw));
		cfmakeraw(&Raw);
		verify(!tcsetattr(STDIN_FILENO, TCSANOW, &Raw));
		DWORD Mode;
		verify(console.GetMode(console.GetInputHandle(), Mode));
		verify(console.SetMode(console.GetInputHandle(), ENABLE_WINDOW_INPUT));
		verify(console.RestoreInputMode(Mode));
		verify(!os::terminal::device::screen_id());
		termios Restored;
		verify(!tcgetattr(STDIN_FILENO, &Restored));
		verify(Restored.c_lflag == Raw.c_lflag && Restored.c_iflag == Raw.c_iflag);
	});
	Process.expect("\x1B[?1049h"sv);
	Process.expect("\x1B[?1049l"sv);
	Process.wait_success();
}

TEST_CASE("terminal.pty.size")
{
	terminal_process Process([]
	{
		// Already there
		verify(console.SetScreenBufferSize({ 80, 25 }) && console.SetSize({ 80, 25 }));
		verify(!console.SetSize({ 100, 30 }) && errno == ENXIO);
		verify(!console.RequestMaximized(true) && errno == ENXIO);

		const auto Mode = enter_terminal();
		verify(console.SetSize({ 80, 25 }));

		// It agrees
		verify(console.SetScreenBufferSize({ 100, 30 }));
		point Size;
		verify(console.GetSize(Size) && Size == point{ 100, 30 });
		wait_size_event({ 100, 30 });

		// It does not
		const auto Start = os::terminal::clock::now();
		verify(!console.SetSize({ 1, -1 }) && errno == ENOTSUP);
		verify(os::terminal::clock::now() - Start < 2s);
		verify(console.GetSize(Size) && Size == point{ 100, 30 });
		verify(!console.SetSize({ 100, 100'000 }) && errno == ERANGE);
		verify(!console.SetSize({ 2049, 2048 }) && errno == ERANGE);

		verify(console.RequestMaximized(true) && console.RequestMaximized(false));
		leave_terminal(Mode);
	});

	// Nothing before that
	REQUIRE(!Process.expect("\x1B[8;30;100t"sv).contains("\x1B[9;"));
	Process.resize(100, 30);
	// Nobody can use less
	Process.expect("\x1B[8;10;20t"sv);
	REQUIRE(!Process.expect("\x1B[9;1t\x1B[9;0t"sv).contains("\x1B[8;"));
	Process.wait_success();
}

TEST_CASE("terminal.pty.properties")
{
	terminal_process Process([]
	{
		verify(!console.GetWindow());

		verify(console.GetInputCodepage() == CP_UTF8 && console.GetOutputCodepage() == CP_UTF8);
		verify(console.SetInputCodepage(CP_UTF8) && console.SetOutputCodepage(CP_UTF8));
		errno = 0;
		verify(!console.SetInputCodepage(1250) && std::exchange(errno, 0) == ENOTSUP);
		verify(!console.SetOutputCodepage(852) && std::exchange(errno, 0) == ENOTSUP);
		verify(console.GetInputCodepage() == CP_UTF8 && console.GetOutputCodepage() == CP_UTF8);

		verify(!console.GetActiveScreenBuffer());
		verify(!console.SetActiveScreenBuffer({}) && errno == EBADF);
		verify(!console.SetActiveScreenBuffer(console.GetInputHandle()) && errno == ENOTSUP);
		verify(!console.GetActiveScreenBuffer());
		verify(console.SetActiveScreenBuffer(console.GetOutputHandle()));
		verify(console.GetActiveScreenBuffer() == console.GetOutputHandle());

		// Not a terminal
		verify(!close(STDOUT_FILENO));
		verify(!console.SetActiveScreenBuffer(console.GetOutputHandle()) && errno == EBADF);
	});

	Process.wait_success();
	REQUIRE(Process.output().empty());
}

TEST_CASE("terminal.pty.redirected")
{
	SECTION("both")
	{
		terminal_process Process([]
		{
			int Input[2], Output[2];
			verify(!make_pipe(Input) && !make_pipe(Output));
			verify(::write(Input[1], "data", 4) == 4 && !close(Input[1]));
			verify(dup2(Input[0], STDIN_FILENO) == STDIN_FILENO && dup2(Output[1], STDOUT_FILENO) == STDOUT_FILENO);
			verify(!close(Input[0]) && !close(Output[1]));

			DWORD Mode;
			verify(!console.GetMode(console.GetInputHandle(), Mode) && !console.GetMode(console.GetOutputHandle(), Mode));

			verify(console.OpenInput());
			verify(console.OpenOutput());

			// far -v -
			const auto Original = os::terminal::to_descriptor(console.GetOriginalInputHandle());
			verify(Original > STDERR_FILENO && (fcntl(Original, F_GETFD) & FD_CLOEXEC) != 0);
			char Buffer[16];
			verify(::read(Original, Buffer, std::size(Buffer)) == 4 && std::string_view(Buffer, 4) == "data"sv);
			verify(!::read(Original, Buffer, std::size(Buffer)));

			const auto InitialMode = enter_terminal();
			auto Cells = make_cells(80, 25, L'#');
			verify(console.WriteOutput(Cells, { 0, 0, 79, 24 }));

			// The one who redirected it expects it there
			std::wcout << L"one" << std::flush;
			console.OriginalOutputStream() << L"two" << std::flush;
			verify(::read(Output[0], Buffer, std::size(Buffer)) == 6 && std::string_view(Buffer, 6) == "onetwo"sv);

			checkpoint();
			leave_terminal(InitialMode);
		});

		test_screen Screen;
		reach_checkpoint(Process, Screen);
		for (const auto i: std::views::iota(0, 25))
			REQUIRE(Screen.line(i) == std::wstring(80, L'#'));

		Process.send("x"sv);
		Process.wait_success();
		REQUIRE(Process.is_restored());
	}

	SECTION("closed")
	{
		terminal_process Process([]
		{
			verify(!close(STDIN_FILENO) && !close(STDOUT_FILENO));
			verify(console.OpenInput() && console.OpenOutput());
			verify(!console.GetOriginalInputHandle());
			// Children need them
			verify(!fcntl(STDIN_FILENO, F_GETFD) && !fcntl(STDOUT_FILENO, F_GETFD));
			leave_terminal(enter_terminal());
		});

		Process.wait_success();
		REQUIRE(Process.is_restored());
	}

	SECTION("no terminal")
	{
		terminal_process Process([]
		{
			verify(signal(SIGHUP, SIG_IGN) != SIG_ERR);
#ifdef __APPLE__
			// The session leader cannot give up its terminal, but another session does not have it
			const auto Pid = fork();
			verify(Pid >= 0);
			if (Pid)
			{
				int Status;
				verify(waitpid(Pid, &Status, 0) == Pid && !Status);
				return;
			}
			verify(setsid() > 0);
#else
			verify(!ioctl(STDIN_FILENO, TIOCNOTTY));
#endif

			const auto OriginalInput = console.GetOriginalInputHandle();
			const auto Null = open("/dev/null", O_RDWR | O_CLOEXEC);
			verify(dup2(Null, STDIN_FILENO) == STDIN_FILENO);

			struct stat Before, After;
			verify(!fstat(STDIN_FILENO, &Before));
			verify(!console.OpenInput() && errno == ENXIO);
			verify(!console.OpenOutput() && errno == ENXIO);
			verify(!fstat(STDIN_FILENO, &After) && Before.st_rdev == After.st_rdev);
			verify(console.GetOriginalInputHandle() == OriginalInput);
		});

		Process.wait_success();
	}
}

TEST_CASE("terminal.pty.basic")
{
	// No sequences at all, but the input still works
	terminal_process Process([]
	{
		const auto Mode = enter_terminal();
		terminal_process::child_report("1"sv);
		INPUT_RECORD Record;
		verify(console.ReadOneInput(Record) && describe(Record) == key_down('X', L'x'));
		leave_terminal(Mode);
	}, "dumb");

	REQUIRE(Process.report(1) == "1");
	REQUIRE(Process.is_raw());
	Process.send("x"sv);
	Process.wait_success();
	REQUIRE(Process.is_restored());
	REQUIRE(Process.output().empty());
}

#endif
