#ifndef PLATFORM_TERMINAL_HPP_6B0C4E0F_3D0E_4B52_9E1B_6C1B2E6B7D43
#define PLATFORM_TERMINAL_HPP_6B0C4E0F_3D0E_4B52_9E1B_6C1B2E6B7D43
#pragma once

/*
platform.terminal.hpp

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

// Internal:

// Platform:
#include "platform.hpp"

// Common:
#include "common/2d/point.hpp"
#include "common/function_ref.hpp"

// External:
#include <deque>
#include <mutex>

#include <termios.h>

//----------------------------------------------------------------------------

namespace os::terminal
{
	using clock = std::chrono::steady_clock;

	// A descriptor in the form of HANDLE. 0 is a valid descriptor, but not a valid HANDLE, hence the offset.
	[[nodiscard]]
	HANDLE to_handle(int Descriptor);

	[[nodiscard]]
	int to_descriptor(HANDLE Handle);

	// A non-blocking eventfd. Never 0, 1 or 2, even if they are free. Returns -1 on failure.
	[[nodiscard]]
	int make_event();

	// Replaces a standard descriptor with the terminal of the process, e.g. if it is redirected.
	// What was there before is still available as Original, -1 if it was closed. If it fails, nothing changes.
	bool open_terminal(int Descriptor, int& Original);

	// Terminals do not expose the keyboard layout, so the input is decoded with the US one.
	// These are for the code that needs the same mapping. 0 means that there is no such key or character.

	// The scan code on the standard PC keyboard
	[[nodiscard]]
	WORD key_to_scan_code(int Key);

	[[nodiscard]]
	wchar_t key_to_character(int Key, bool Shift);

	// The key and the state: SHIFT_PRESSED, LEFT_CTRL_PRESSED or 0
	[[nodiscard]]
	std::pair<WORD, DWORD> character_to_key(wchar_t Char);

	// Control sequences are written as is. Whatever cannot be represented in UTF-8 is replaced with U+FFFD.
	bool write(int Descriptor, string_view Str);

	// How many cells the character takes: 1 or 2. 0 if it is not visible on its own: control, combining, formatting etc.
	// This is what glibc thinks. Terminals can have a different opinion, especially on new emojis.
	[[nodiscard]]
	size_t character_width(wchar_t Char);

	// file://host/path with everything unsafe percent-encoded. Empty if the path is not absolute.
	[[nodiscard]]
	string file_uri(string_view Path);

	// Converts the byte stream into records. Does no I/O and never looks at the clock, so can be tested separately.
	class input_decoder
	{
	public:
		// Esc, Alt+[, Alt+O etc. are also the beginnings of longer sequences, the only difference is the pause after them
		static constexpr auto ambiguous_timeout = 100ms;
		// Anything else that never ends is garbage
		static constexpr auto incomplete_timeout = 1000ms;

		// Backspace can be either 0x7F or 0x08
		void set_erase_character(char Char);

		void feed(std::string_view Data, clock::time_point Now);
		void expire(clock::time_point Now);

		// When to call expire if there is no more data
		[[nodiscard]]
		std::optional<clock::time_point> deadline() const;

		// Forget everything except the records
		void reset();

		// The position of the cursor, CSI <row> ; <column> R. Recognized only if expected.
		void expect_cursor_report();
		[[nodiscard]]
		std::optional<point> take_cursor_report();

		// OSC strings and DECRPM, one after another, up to the response to DA. Recognized only if expected.
		// BEL at the end of a string is replaced with ST.
		void expect_reports();
		[[nodiscard]]
		std::optional<std::string> take_reports();

		// The kitty protocol is on, so the numeric keypad has its own codes
		[[nodiscard]]
		bool are_releases_reported() const;

		std::deque<INPUT_RECORD> Records;

	private:
		size_t parse(std::string_view Data);
		size_t parse_escape(std::string_view Data);
		size_t parse_csi(std::string_view Data, size_t Offset, DWORD State);
		size_t parse_ss3(std::string_view Data, size_t Offset, DWORD State);
		size_t parse_character(std::string_view Data, size_t Offset, DWORD State);

		void csi(std::string_view Parameters, char Final, DWORD State);
		void csi_u(std::string_view Parameters, DWORD State);
		void mouse(unsigned Code, unsigned X, unsigned Y, bool Released, bool AnyButton);
		void character(wchar_t Char, DWORD State);

		void key(bool Down, WORD Key, wchar_t Char, DWORD State);
		// The terminal does not report the release
		void key_press(WORD Key, wchar_t Char, DWORD State);
		// The terminal might report the release
		void key_event(WORD Key, wchar_t Char, DWORD State, std::optional<unsigned> Event);

		[[nodiscard]]
		DWORD control_state(unsigned Modifiers) const;

		std::string m_Data;
		std::optional<clock::time_point> m_Since;
		clock::time_point m_Now;
		bool m_DiscardCsi{};
		bool m_ReleasesReported{};
		bool m_CursorReportExpected{};
		std::optional<point> m_CursorReport;
		bool m_ReportsExpected{};
		std::string m_PartialReports;
		std::optional<std::string> m_Reports;
		char m_EraseCharacter{ '\x7F' };

		bool m_LeftCtrl{}, m_RightCtrl{}, m_LeftAlt{}, m_RightAlt{};

		DWORD m_Buttons{};

		struct
		{
			DWORD Button{};
			COORD Position{};
			clock::time_point Time;
		}
		m_LastClick;
	};

	// Restores the terminal when the process is about to die. Async-signal-safe.
	// For those who handle fatal signals on their own: the existing handlers are not replaced, so nobody else will do it.
	void leave_on_crash();

	// The terminal behind the standard descriptors. The errors are in errno.
	class device
	{
	public:
		NONCOPYABLE(device);

		device();
		~device();

		[[nodiscard]]
		static bool is_vt_supported();

		// The modes are the same ENABLE_* as in console_mode
		[[nodiscard]]
		bool get_input_mode(DWORD& Mode) const;
		// Without ENABLE_LINE_INPUT it is the raw mode: keys, mouse and focus changes are reported as they happen.
		// It also switches to the alternate screen, so whatever was in the terminal before us stays there.
		// With the mode that was there initially everything is restored exactly as it was.
		bool set_input_mode(DWORD Mode);
		bool restore_input_mode(DWORD Mode);

		[[nodiscard]]
		bool get_output_mode(int Descriptor, DWORD& Mode) const;
		bool set_output_mode(int Descriptor, DWORD Mode);

		[[nodiscard]]
		static bool get_size(point& Size);

		// A new one each time the alternate screen is entered or reset. Initially it is empty and the cursor is at the top left.
		// 0: we are not there, so nothing is known about the screen.
		[[nodiscard]]
		static int screen_id();

		[[nodiscard]]
		static bool is_cursor_shape_supported();

		// Asks the terminal. The input that comes before the answer is not lost.
		[[nodiscard]]
		bool query_cursor(point& Position);

		// The same for anything that is answered with OSC or DECRPM.
		// An empty response means that the terminal is alive, but does not support the query.
		[[nodiscard]]
		bool query(string_view Command, string& Response);

		// The window belongs to the terminal, we can only ask. There is no answer, so the result is what has really happened.
		bool resize(point Size);
		// Returns true if the request has been sent. If it works, there will be a size event.
		bool request_maximized(bool Maximized);

		// The palette belongs to the terminal too and would remain changed after us.
		// The first call in a session needs the sequence that returns everything back,
		// it is sent wherever the terminal is restored. The new one is sent again after a suspend.
		[[nodiscard]]
		static bool is_palette_changed();
		static bool set_palette(string_view Sequence, string_view RestoreSequence);

		// Never blocks
		[[nodiscard]]
		bool peek(INPUT_RECORD& Record);
		// Blocks until there is a record
		[[nodiscard]]
		bool read(INPUT_RECORD& Record);
		bool write(std::span<INPUT_RECORD const> Records);
		bool flush();
		[[nodiscard]]
		bool count(size_t& Count);
		[[nodiscard]]
		bool are_releases_reported();
		[[nodiscard]]
		std::vector<INPUT_RECORD> snapshot();

		enum class wait_result
		{
			record,  // A complete one, not just some bytes
			event,
			timeout,
			error,   // See errno. EIO: the terminal does not exist anymore.
		};

		// The event is optional. If there are both a record and the event, it is the record, and the event stays signaled.
		[[nodiscard]]
		wait_result wait(std::optional<std::chrono::milliseconds> Timeout, HANDLE Event = {});

		// Plain text, not records. Blocks until there is something, 0 is the end of the input.
		[[nodiscard]]
		bool read_text(std::span<wchar_t> Buffer, size_t& Size);

	private:
		[[nodiscard]]
		bool pump();
		bool request(string_view Command, bool& IsUnanswered, function_ref<void()> Expect, function_ref<bool()> Take);
		void queue_size_event();
		void leave();

		std::mutex m_QueryLock;
		std::mutex m_Lock;
		input_decoder m_Decoder;
		DWORD m_InputMode{};
		std::array<std::optional<DWORD>, 3> m_OutputModes;
		// Has a value while the mode differs from the initial one
		std::optional<termios> m_Initial;
		point m_Size;
		bool m_HungUp{};
		bool m_NoCursorReports{};
		bool m_NoReports{};

		std::string m_TextBytes;
		string m_Text;
	};
}

#endif // PLATFORM_TERMINAL_HPP_6B0C4E0F_3D0E_4B52_9E1B_6C1B2E6B7D43
