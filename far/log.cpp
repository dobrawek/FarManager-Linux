/*
log.cpp
*/
/*
Copyright © 2021 Far Group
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
#include "log.hpp"

// Internal:
#ifndef _WIN32
#include "char_width.hpp"
#endif
#include "colormix.hpp"
#include "console.hpp"
#include "datetime.hpp"
#include "encoding.hpp"
#include "eol.hpp"
#include "exception.hpp"
#include "exception_handler.hpp"
#include "farversion.hpp"
#include "interf.hpp"
#include "keyboard.hpp"
#include "main.hpp"
#include "palette.hpp"
#include "pathmix.hpp"
#ifdef _WIN32
#include "pipe.hpp"
#endif
#include "strmix.hpp"
#include "tracer.hpp"
#include "res.hpp"

// Platform:
#include "platform.hpp"
#include "platform.concurrency.hpp"
#include "platform.debug.hpp"
#include "platform.env.hpp"
#include "platform.fs.hpp"
#ifdef _WIN32
#include "platform.imports.hpp"
#endif
#include "platform.version.hpp"

// Common:
#include "common/from_string.hpp"
#ifndef _WIN32
#include "common/io.hpp"
#endif
#include "common/scope_exit.hpp"

// External:
#include "format.hpp"

//----------------------------------------------------------------------------

namespace
{
	const auto log_argument = L"/service:log_viewer"sv;

	auto get(string_view const Name)
	{
		return os::env::get(Name);
	}

	auto parameter(string_view const Name)
	{
		return L"far.log."sv + Name;
	}

	auto get_parameter(string_view const Name)
	{
		return get(parameter(Name));
	}

	auto sink_parameter(string_view const SinkName, string_view const Name)
	{
		return parameter(far::format(L"sink.{}.{}"sv, SinkName, Name));
	}

	auto get_sink_parameter(string_view const SinkName, string_view const Name)
	{
		return get(sink_parameter(SinkName, Name));
	}

	auto parse_level(string_view const Str, logging::level const Default)
	{
		if (Str.empty())
			return Default;

		using level = logging::level;

		static std::unordered_map<string_view, level, string_comparer_icase, string_comparer_icase> LevelMap
		{
#define STRLEVEL(x) { WIDE_SV_LITERAL(x), level::x }
			STRLEVEL(off),
			STRLEVEL(fatal),
			STRLEVEL(error),
			STRLEVEL(warning),
			STRLEVEL(notice),
			STRLEVEL(info),
			STRLEVEL(debug),
			STRLEVEL(trace),
			STRLEVEL(all),
#undef STRLEVEL
		};

		const auto ItemIterator = LevelMap.find(Str);
		return ItemIterator == LevelMap.cend()? Default : ItemIterator->second;
	}

	auto level_to_string(logging::level const Level)
	{
		using level = logging::level;

		switch (Level)
		{
#define LEVELTOSTR(x) case level::x: return WIDE_SV_LITERAL(x)
		LEVELTOSTR(off);
		LEVELTOSTR(fatal);
		LEVELTOSTR(error);
		LEVELTOSTR(warning);
		LEVELTOSTR(notice);
		LEVELTOSTR(info);
		LEVELTOSTR(debug);
		LEVELTOSTR(trace);
		LEVELTOSTR(all);
#undef LEVELTOSTR
		default:
			return L"???"sv;
		}
	}

	WORD level_to_color(logging::level const Level)
	{
		static constexpr WORD Colors[]
		{
			F_BLACK,
			F_WHITE | B_LIGHTRED,
			F_LIGHTRED,
			F_YELLOW,
			F_LIGHTCYAN,
			F_LIGHTGRAY,
			F_CYAN,
			F_DARKGRAY,
		};

		return Colors[std::to_underlying(Level) / logging::detail::step];
	}

	auto run_mode_to_string()
	{
		switch (get_run_mode())
		{
#define STRMODE(x) case run_mode::x: return WIDE_SV_LITERAL(x)
			STRMODE(unknown);
			STRMODE(interactive);
			STRMODE(elevation);
			STRMODE(config_import);
			STRMODE(config_export);
			STRMODE(clear_cache);
			STRMODE(logger);
			STRMODE(help);
#ifdef ENABLE_TESTS
			STRMODE(tests);
#endif
#undef STRMODE
		default:
			std::unreachable();
		}
	}

	auto get_thread_id()
	{
#ifdef _WIN32
		const auto ThreadName = os::debug::get_thread_name(GetCurrentThread());
#else
		const auto ThreadName = os::debug::get_thread_name();
#endif
		if (!ThreadName.empty())
			return far::format(L"{}|{}"sv, os::get_current_thread_id(), ThreadName);

		return str(os::get_current_thread_id());
	}

	struct message
	{
		message(string&& Str, logging::level const Level, source_location const& Location, size_t const TraceDepth, bool const IsDebugMessage):
			m_ThreadId(get_thread_id()),
			m_LevelString(level_to_string(Level)),
			m_Data(std::move(Str)),
			m_Location(source_location_to_string(Location)),
			m_Level(Level),
			m_IsDebugMessage(IsDebugMessage)
		{
			std::tie(m_Date, m_Time) = format_datetime(os::chrono::now_utc());

			if (TraceDepth)
			{
				m_Data += L"\nLog stack:\n"sv;

				const auto FramesToSkip = 3; // [log] -> engine::log -> this ctor
				tracer.current_stacktrace({}, [&](string_view const TraceLine)
				{
					append(m_Data, TraceLine, L'\n');
				},
				FramesToSkip, TraceDepth);
			}
		}

		message() = default;

		string m_Date;
		string m_Time;
		string m_ThreadId;
		string m_LevelString;
		string m_Data;
		string m_Location;
		logging::level m_Level{ logging::level::off };
		bool m_IsDebugMessage;
	};

	class sink
	{
	public:
		NONCOPYABLE(sink);

		sink() = default;
		virtual ~sink() = default;
		virtual void configure(string_view Parameters) = 0;
		virtual void handle(message const& Message) = 0;
	};

	template<typename sink_type>
	class sink_boilerplate: public sink, public sink_type
	{
	public:
		void configure(string_view const Parameters) override
		{
			this->configure_impl(Parameters);
		}
	};

	struct no_config
	{
		static void configure_impl(string_view)
		{
		}
	};

	class sink_null: public no_config
	{
	public:
		static void handle_impl(message const&)
		{
		}

		static constexpr auto name = L"null"sv;
	};

	class sink_debug: public no_config
	{
	public:
		void handle_impl(message const& Message) const
		{
			if (Message.m_IsDebugMessage)
				return;

			os::debug::print(far::format(
				L"[{}][{}][{}] {} [{}]\n"sv,
				Message.m_Time,
				Message.m_ThreadId,
				Message.m_LevelString,
				Message.m_Data,
				Message.m_Location
			));
		}

		static constexpr auto name = L"debug"sv;
	};

#ifdef _WIN32
	class sink_console
	{
	public:
		sink_console()
		{
			initialize_ui();
		}

		~sink_console()
		{
			if (m_UsingDefaultBuffer)
			{
				// Borrowed handle, can't close it
				m_Buffer.release();
			}
		}

		static void process(HANDLE Buffer, message const& Message)
		{
			class console_color
			{
				NONCOPYABLE(console_color);

			public:
				explicit console_color(HANDLE Buffer, WORD const Color):
					m_Buffer(Buffer)
				{
					CONSOLE_SCREEN_BUFFER_INFO csbi;
					if (!get_console_screen_buffer_info(Buffer, &csbi))
						throw far_exception(L"get_console_screen_buffer_info"sv);

					if (csbi.wAttributes == Color)
						return;

					if (!SetConsoleTextAttribute(Buffer, Color))
						throw far_exception(L"SetConsoleTextAttributes"sv);

					m_SavedAttributes = csbi.wAttributes;
				}

				~console_color()
				{
					if (m_SavedAttributes)
						SetConsoleTextAttribute(m_Buffer, *m_SavedAttributes);
				}

			private:
				std::optional<WORD> m_SavedAttributes;
				HANDLE m_Buffer;
			};

			const auto write_console = [Buffer](string_view Str)
			{
				DWORD Written;
				if (!WriteConsole(Buffer, Str.data(), static_cast<DWORD>(Str.size()), &Written, {}))
					throw far_exception(L"WriteConsole"sv);
			};

			const auto write = [&](string_view const Borders, WORD const Color, string_view const Str)
			{
				SCOPED_ACTION(console_color)(Buffer, Color);

				write_console(Borders.substr(0, 1));
				write_console(Str);
				write_console(Borders.substr(1, 1));
			};

			write(L"[]"sv, F_DARKGRAY, Message.m_Time);
			write(L"[]"sv, F_DARKGRAY, Message.m_ThreadId);

			const auto Color = level_to_color(Message.m_Level);
			write(L"[]"sv, Color, Message.m_LevelString);
			write(L"  "sv, Color, Message.m_Data);

			write(L"[]"sv, F_DARKGRAY, Message.m_Location);

			write_console(L"\n");
		}

		void handle_impl(message const& Message)
		{
			if (!m_Buffer)
				return;

			try
			{
				process(m_Buffer.native_handle(), Message);
			}
			catch (std::exception const& e)
			{
				m_Buffer.close();

				LOGERROR(L"{}"sv, e);
			}
		}

		void configure_impl(string_view const Parameters)
		{
			if (Parameters.empty())
			{
				while (!console.SetActiveScreenBuffer(m_Buffer.native_handle()))
				{
					if (GetLastError() != ERROR_INVALID_HANDLE)
						return;

					LOGINFO(L"Reinitializing");
					initialize_ui();
				}

				for (;;)
				{
					os::handle::wait(console.GetInputHandle());

					if (CheckForEscSilent())
					{
						console.SetActiveScreenBuffer(console.GetOutputHandle());
						return;
					}
				}
			}
		}

		static constexpr auto name = L"console"sv;

	private:
		void initialize_ui()
		{
			if (using_default_buffer())
			{
				// No UI, we can use stdout
				m_Buffer.reset(console.GetOutputHandle());
				m_UsingDefaultBuffer = true;
				return;
			}

			m_Buffer.reset(CreateConsoleScreenBuffer(GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, {}, CONSOLE_TEXTMODE_BUFFER, {}));
			if (!m_Buffer)
				return;

			SHORT Width = console.GetLargestWindowSize(m_Buffer.native_handle()).x;
			if (!Width)
				Width = 80;

			SetConsoleScreenBufferSize(m_Buffer.native_handle(), { Width, 9999 });
		}

		static bool using_default_buffer()
		{
			switch (get_run_mode())
			{
			case run_mode::interactive:
				return false;

			case run_mode::elevation:
				return true;

			default:
				throw far_known_exception(far::format(L"{} sink is not supported in this mode"sv, name));
			}
		}

		os::handle m_Buffer;
		bool m_UsingDefaultBuffer{};
	};
#else
	// There is only one screen here, and only the UI thread can draw on it.
	// So the messages are kept in memory until the user wants to see them.
	class log_view
	{
	public:
		NONCOPYABLE(log_view);

		log_view() = default;

		// Can be called from any thread, including while the log is on the screen
		void add(message const& Message)
		{
			auto Lines = make_lines(Message);

			{
				SCOPED_ACTION(std::scoped_lock)(m_CS);

				for (auto& i: Lines)
					m_Lines.emplace_back(std::move(i));

				while (m_Lines.size() > MaxLines)
				{
					m_Lines.pop_front();
					++m_FirstLine;
				}
			}

			m_Updated.set();
		}

		// UI thread only. Returns when the user presses Esc or if there is no terminal.
		void show() const
		{
			point Size;
			if (!console.GetSize(Size, false) || Size.x <= 0 || Size.y <= 0)
				return;

			matrix<FAR_CHAR_INFO> Screen(Size.y, Size.x);
			auto IsScreenKnown = console.ReadOutput(Screen, { 0, 0, Size.x - 1, Size.y - 1 });

			position Position;
			if (!draw(Size, Position))
				return;

			CONSOLE_CURSOR_INFO CursorInfo;
			const auto IsCursorChanged = console.GetCursorInfo(CursorInfo) && console.SetCursorInfo({ CursorInfo.dwSize, false });

			SCOPE_EXIT
			{
				if (IsCursorChanged)
					console.SetCursorInfo(CursorInfo);

				if (IsScreenKnown && console.WriteOutput(Screen, { 0, 0, Size.x - 1, Size.y - 1 }))
					return;

				// The same event as after a suspend: everything has to be redrawn
				INPUT_RECORD Record{};
				Record.EventType = WINDOW_BUFFER_SIZE_EVENT;
				size_t Written;
				console.WriteInput({ &Record, 1 }, Written);
			};

			auto CurrentSize = Size;

			for (;;)
			{
				if (console.WaitForInput(m_Updated.native_handle(), {}) == 0uz)
				{
					INPUT_RECORD Record;
					if (!console.ReadOneInput(Record))
						return;

					if (Record.EventType == WINDOW_BUFFER_SIZE_EVENT)
					{
						IsScreenKnown = false;

						if (!console.GetSize(CurrentSize, false) || CurrentSize.x <= 0 || CurrentSize.y <= 0)
							return;
					}
					else if (is_exit(Record))
						return;
					else if (!move(Record, CurrentSize, Position))
						continue;
				}

				// It can fail if the size has just changed again, but then there is another event in the queue
				(void)draw(CurrentSize, Position);
			}
		}

	private:
		// The same as the height of the screen buffer in Windows
		static constexpr size_t MaxLines = 9999;

		struct fragment
		{
			string Text;
			WORD Color;
		};

		using line = std::vector<fragment>;

		struct position
		{
			// Empty: follow the new messages
			std::optional<size_t> Top;
			size_t Left{};
		};

		static std::vector<line> make_lines(message const& Message)
		{
			std::vector<line> Lines(1);

			const auto write = [&](string_view const Borders, WORD const Color, string_view const Str)
			{
				const auto Text = concat(Borders.substr(0, 1), Str, Borders.substr(1, 1));

				for (string_view Rest = Text;;)
				{
					const auto End = Rest.find(L'\n');

					auto Part = Rest.substr(0, End);
					if (End != Rest.npos && Part.ends_with(L'\r'))
						Part.remove_suffix(1);

					auto& Fragment = Lines.back().emplace_back(string(Part), Color);
					std::ranges::replace(Fragment.Text, L'\t', L' ');

					if (End == Rest.npos)
						break;

					Rest.remove_prefix(End + 1);
					Lines.emplace_back();
				}
			};

			write(L"[]"sv, F_DARKGRAY, Message.m_Time);
			write(L"[]"sv, F_DARKGRAY, Message.m_ThreadId);

			const auto Color = level_to_color(Message.m_Level);
			write(L"[]"sv, Color, Message.m_LevelString);
			write(L"  "sv, Color, Message.m_Data);

			write(L"[]"sv, F_DARKGRAY, Message.m_Location);

			return Lines;
		}

		// The last row is the status
		static size_t page_size(point const Size)
		{
			return std::max(Size.y - 1, 1);
		}

		// The topmost position when the last line is visible
		size_t last_top(point const Size) const
		{
			return m_FirstLine + m_Lines.size() - std::min(m_Lines.size(), page_size(Size));
		}

		static bool is_exit(INPUT_RECORD const& Record)
		{
			return Record.EventType == KEY_EVENT && Record.Event.KeyEvent.bKeyDown && Record.Event.KeyEvent.wVirtualKeyCode == VK_ESCAPE;
		}

		// Returns false if there is nothing to redraw
		bool move(INPUT_RECORD const& Record, point const Size, position& Position) const
		{
			SCOPED_ACTION(std::scoped_lock)(m_CS);

			const auto LastTop = last_top(Size);
			const auto Top = Position.Top? std::clamp(*Position.Top, m_FirstLine, LastTop) : LastTop;

			const auto up = [&](size_t const Count)
			{
				Position.Top = Top - std::min(Count, Top - m_FirstLine);
			};

			const auto down = [&](size_t const Count)
			{
				if (Count < LastTop - Top)
					Position.Top = Top + Count;
				else
					Position.Top.reset();
			};

			constexpr size_t WheelStep = 3, HorizontalStep = 8;

			if (Record.EventType == MOUSE_EVENT && Record.Event.MouseEvent.dwEventFlags == MOUSE_WHEELED)
			{
				if (static_cast<short>(extract_integer<WORD, 1>(Record.Event.MouseEvent.dwButtonState)) > 0)
					up(WheelStep);
				else
					down(WheelStep);

				return true;
			}

			if (Record.EventType != KEY_EVENT || !Record.Event.KeyEvent.bKeyDown)
				return false;

			switch (Record.Event.KeyEvent.wVirtualKeyCode)
			{
			case VK_UP:    up(1); break;
			case VK_DOWN:  down(1); break;
			case VK_PRIOR: up(page_size(Size)); break;
			case VK_NEXT:  down(page_size(Size)); break;
			case VK_HOME:  Position = { m_FirstLine }; break;
			case VK_END:   Position = {}; break;
			case VK_LEFT:  Position.Left -= std::min(Position.Left, HorizontalStep); break;
			case VK_RIGHT: Position.Left += HorizontalStep; break;
			default:
				return false;
			}

			return true;
		}

		bool draw(point const Size, position const& Position) const
		{
			matrix<FAR_CHAR_INFO> Buffer(Size.y, Size.x);
			std::ranges::fill(Buffer.vector(), FAR_CHAR_INFO{ L' ', {}, {}, colors::NtColorToFarColor(F_LIGHTGRAY | B_BLACK) });

			const auto draw_line = [&](size_t const Row, std::span<fragment const> const Line, size_t const Left)
			{
				const auto Right = Left + Size.x;
				size_t Column = 0;

				for (const auto& [Text, Color]: Line)
				{
					const auto Attributes = colors::NtColorToFarColor(Color);

					for (const auto Char: Text)
					{
						const size_t Width = char_width::is_wide(Char)? 2 : 1;
						if (Column + Width > Right)
							return;

						if (Column >= Left)
						{
							const auto X = Column - Left;
							Buffer[Row, X] = { Char, {}, {}, Attributes };

							if (Width == 2)
							{
								Buffer[Row, X + 1] = Buffer[Row, X];
								Buffer[Row, X].Attributes.Flags |= COMMON_LVB_LEADING_BYTE;
								Buffer[Row, X + 1].Attributes.Flags |= COMMON_LVB_TRAILING_BYTE;
							}
						}

						Column += Width;
					}
				}
			};

			{
				SCOPED_ACTION(std::scoped_lock)(m_CS);

				const auto LastTop = last_top(Size);
				const auto Top = (Position.Top? std::clamp(*Position.Top, m_FirstLine, LastTop) : LastTop) - m_FirstLine;
				const auto Count = std::min(m_Lines.size() - Top, page_size(Size));

				for (const auto i: std::views::iota(0uz, Count))
					draw_line(i, m_Lines[Top + i], Position.Left);

				if (Size.y > 1)
				{
					fragment Status
					{
						far::format(L" Log: {}-{}/{}  Esc \x2191 \x2193 \x2190 \x2192 PgUp PgDn Home End"sv, Count? Top + 1 : 0, Top + Count, m_Lines.size()),
						F_BLACK | B_LIGHTGRAY
					};

					Status.Text.resize(Size.x, L' ');
					draw_line(Size.y - 1, { &Status, 1 }, 0);
				}
			}

			return console.WriteOutput(Buffer, { 0, 0, Size.x - 1, Size.y - 1 });
		}

		mutable os::critical_section m_CS;
		std::deque<line> m_Lines;
		// How many lines have already been dropped, so that the position on the screen stays the same when it happens
		size_t m_FirstLine{};
		os::event m_Updated{ os::event::type::automatic, os::event::state::nonsignaled };
	};

	class sink_console
	{
	public:
		sink_console()
		{
			if (get_run_mode() != run_mode::interactive)
				throw far_known_exception(far::format(L"{} sink is not supported in this mode"sv, name));
		}

		void handle_impl(message const& Message)
		{
			m_View.add(Message);
		}

		void configure_impl(string_view const Parameters) const
		{
			if (Parameters.empty())
				m_View.show();
		}

		static constexpr auto name = L"console"sv;

	private:
		log_view m_View;
	};
#endif

	class sink_stdout: public no_config
	{
	public:
#ifndef _WIN32
		sink_stdout()
		{
			// It is the same screen: the messages would end up in the middle of the panels, and other threads cannot write there safely.
			if (get_run_mode() == run_mode::interactive && !console.IsOriginalOutputRedirected())
				throw far_known_exception(far::format(L"{} sink requires redirected output in this mode"sv, name));
		}

#endif
		void handle_impl(message const& Message)
		{
			try
			{
				console.OriginalOutputStream() << far::format(L"[{}][{}][{}] {} [{}]"sv, Message.m_Time, Message.m_ThreadId, Message.m_LevelString, Message.m_Data, Message.m_Location) << std::endl;
			}
			catch (std::exception const& e)
			{
				LOGERROR(L"{}"sv, e);
			}
		}

		static constexpr auto name = L"stdout"sv;
	};

#ifndef _WIN32
	// The same as encoding::writer, but only for UTF-8, where there are no encoding errors: invalid bytes of file names are written as is.
	// encoding::writer needs the language files and the UI to report such errors, and the log must work before they are available.
	class utf8_writer
	{
	public:
		NONCOPYABLE(utf8_writer);

		explicit utf8_writer(std::ostream& Stream):
			m_Stream(&Stream)
		{
		}

		void write(auto const&... Args)
		{
			(..., write_impl(Args));
		}

	private:
		void write_impl(string_view const Str)
		{
			if (m_AddSignature)
			{
				io::write(*m_Stream, encoding::get_signature_bytes(CP_UTF8));
				m_AddSignature = false;
			}

			encoding::utf8::get_bytes(Str, m_Buffer);
			io::write(*m_Stream, m_Buffer);
		}

		std::string m_Buffer;
		std::ostream* m_Stream;
		bool m_AddSignature{ true };
	};

	// BaseName.txt, or BaseName-1.txt, BaseName-2.txt etc. if it already exists: the time in the name is not always enough to make it unique.
	// Always a new file: an existing one is never opened, and neither is the target of a symlink, even a broken one.
	os::fs::file create_log_file(string_view const BaseName, size_t const MaxAttempts = 1000)
	{
		for (size_t i = 0; ; ++i)
		{
			const auto FileName = i? far::format(L"{}-{}.txt"sv, BaseName, i) : BaseName + L".txt"sv;

			os::fs::file File(FileName, GENERIC_WRITE, os::fs::file_share_read, nullptr, CREATE_NEW);
			if (File)
				return File;

			if (errno != EEXIST || i + 1 >= MaxAttempts)
				throw far_exception(L"Can't create a log file"sv);
		}
	}
#endif

	class sink_file: public no_config
	{
	public:
		explicit sink_file():
			m_File(open_file()),
			m_StreamBuffer(m_File, std::ios::out),
			m_Stream(&m_StreamBuffer),
#ifdef _WIN32
			m_Writer(m_Stream, CP_UTF8)
#else
			m_Writer(m_Stream)
#endif
		{
			m_Stream.exceptions(m_Stream.badbit | m_Stream.failbit);
		}

		void handle_impl(message const& Message)
		{
			if (!m_File)
				return;

			try
			{
				m_Writer.write(
					L"["sv,
					Message.m_Date,
					L" "sv,
					Message.m_Time,
					L"]["sv,
					Message.m_ThreadId,
					L"]["sv,
					Message.m_LevelString,
					L"] "sv,
					Message.m_Data,
					L" "sv,
					L"["sv,
					Message.m_Location,
					L"]"sv,
					m_Eol
				);

				m_Stream.flush();
			}
			catch (std::exception const& e)
			{
				m_File.Close();

				LOGERROR(L"{}"sv, e);
			}
		}

		static constexpr auto name = L"file"sv;

	private:
#ifdef _WIN32
		static string make_filename()
		{
			return path::join
			(
				get_sink_parameter(name, L"path"sv),
				unique_name() + L".txt"sv
			);
		}
#endif

		static os::fs::file open_file()
		{
#ifdef _WIN32
			os::fs::file File(make_filename(), GENERIC_WRITE, os::fs::file_share_read, nullptr, OPEN_ALWAYS);
			if (!File)
				throw far_exception(L"Can't create a log file"sv);
#else
			auto File = create_log_file(path::join(get_sink_parameter(name, L"path"sv), unique_name()));
#endif

			LOGINFO(L"Logging to {}"sv, File.GetName());

#ifdef _WIN32
			File.SetPointer(0, {}, FILE_END);
#endif
			return File;
		}

		os::fs::file m_File;
		os::fs::filebuf m_StreamBuffer;
		std::ostream m_Stream;
#ifdef _WIN32
		encoding::writer m_Writer;
#else
		utf8_writer m_Writer;
#endif
		string_view m_Eol{ eol::system.str() };
	};

#ifdef _WIN32
	// The viewer is another process in a new console window.
	// Other systems do not have a standard way to open one, so this sink is Windows only.
	class sink_pipe: public no_config
	{
	public:
		void handle_impl(message const& Message)
		{
			try
			{
				connect();

				pipe::write(
					m_Pipe,
					Message.m_Level,
					Message.m_Time,
					Message.m_ThreadId,
					Message.m_LevelString,
					Message.m_Data,
					Message.m_Location
				);
			}
			catch (std::exception const& e)
			{
				disconnect();

				LOGERROR(L"{}"sv, e);
			}
		}

		static constexpr auto name = L"pipe"sv;

	private:
		void connect()
		{
			if (m_Pipe)
			{
				if (PeekNamedPipe(m_Pipe.native_handle(), {}, 0, {}, {}, {}))
					return;

				LOGWARNING(L"PeekNamedPipe({}): {}"sv, m_PipeName, os::last_error());
				disconnect();
			}

			m_Pipe.reset(CreateNamedPipe(m_PipeName.c_str(), PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1, 0, 0, 0, {}));
			if (!m_Pipe)
				throw far_exception(far::format(L"CreateNamedPipe({})"sv, m_PipeName));

			STARTUPINFO si{ sizeof(si) };
			PROCESS_INFORMATION pi{};

			if (!CreateProcess(m_ThisModule.c_str(), UNSAFE_CSTR(far::format(L"\"{}\" {} {}"sv, m_ThisModule, log_argument, m_PipeName)), {}, {}, false, CREATE_NEW_CONSOLE, {}, {}, &si, &pi))
				throw far_exception(L"CreateProcess()"sv);

			os::handle(pi.hThread);
			os::handle(pi.hProcess);

			if (!ConnectNamedPipe(m_Pipe.native_handle(), {}))
			{
				const auto Error = os::last_error();
				if (Error.Win32Error != ERROR_PIPE_CONNECTED)
					throw far_exception(error_state_ex{ Error, far::format(L"ConnectNamedPipe({})"sv, m_PipeName) });
			}
		}

		void disconnect()
		{
			if (!m_Pipe)
				return;

			if (!DisconnectNamedPipe(m_Pipe.native_handle()))
				LOGWARNING(L"DisconnectNamedPipe({}): {}"sv, m_PipeName, os::last_error());

			m_Pipe = {};
		}

		string m_PipeName{ far::format(L"\\\\.\\pipe\\far_{}.log"sv, GetCurrentProcessId()) };
		os::handle m_Pipe;
		string m_ThisModule{ os::fs::get_current_process_file_name() };
	};
#endif

	template<typename impl>
	class synchronized_impl: public impl
	{
	protected:
		explicit synchronized_impl(auto&&... Args):
			impl(FWD(Args)...)
		{}

		void handle_impl_synchronized(message const& Message)
		{
			SCOPED_ACTION(std::scoped_lock)(m_CS);
			impl::handle_impl(Message);
		}

	private:
		os::critical_section m_CS;
	};

	class async_impl
	{
	protected:
		explicit async_impl(std::function<void(message const&)> Out, string_view const Name):
			m_Out(std::move(Out)),
			m_Thread(&async_impl::poll, this, Name)
		{
		}

		virtual ~async_impl()
		{
			m_FinishEvent.set();
		}

		void handle_impl(message const& Message)
		{
			// The receiver takes all available messages in one go so this shouldn't happen.
			// However, should it fail to do so, this will prevent us from eating all the RAM:
			if (m_Messages.size() > QueueBufferSize * 2)
			{
				m_Messages.clear();
				LOGERROR(L"Queue overflow"sv);
			}

			m_Messages.emplace(Message);
			m_MessageEvent.set();
		}

	private:
		const size_t QueueBufferSize = 8192;

		void poll(string_view const Name)
		{
			os::debug::set_thread_name(far::format(L"Log sink ({})"sv, Name));

#ifdef _WIN32
			return seh_try_no_ui(
				[&]
#else
				// There is no SEH here, only C++ exceptions. In Windows seh_try_no_ui catches them too.
				try
#endif
				{
					message Message;

					for (;;)
					{
						if (os::handle::wait_any(m_MessageEvent, m_FinishEvent) != 0)
							return;

						for (auto Messages = m_Messages.pop_all(); !Messages.empty(); Messages.pop())
							m_Out(Messages.front());
					}
				}
#ifdef _WIN32
				,
				[](DWORD const ExceptionCode)
				{
					LOGERROR(L"SEH Exception {}"sv, ExceptionCode);
				});
#else
				catch (std::exception const& e)
				{
					LOGERROR(L"{}"sv, e);
				}
				catch (...)
				{
					LOGERROR(L"Unknown exception"sv);
				}
#endif
		}

		os::synced_queue<message> m_Messages;
		os::event m_MessageEvent { os::event::type::automatic, os::event::state::nonsignaled };
		os::event m_FinishEvent { os::event::type::manual, os::event::state::nonsignaled };
		std::function<void(message const&)> m_Out;
		os::thread m_Thread;
	};

	enum class sink_mode
	{
		sync,
		async,
	};

	template<typename sink_type>
	class async final: public sink_boilerplate<sink_type>, private synchronized_impl<async_impl>
	{
	public:
		static constexpr auto mode = sink_mode::async;

		explicit async():
			synchronized_impl([this](message const& Message){ this->sink_boilerplate<sink_type>::handle_impl(Message); }, sink_type::name)
		{
		}

		// sink
		void handle(message const& Message) override
		{
			this->handle_impl_synchronized(Message);
		}
	};

	template<typename sink_type>
	class sync final: public synchronized_impl<sink_boilerplate<sink_type>>
	{
	public:
		static constexpr auto mode = sink_mode::sync;

		// sink
		void handle(message const& Message) override
		{
			this->handle_impl_synchronized(Message);
		}
	};

	auto parse_sink_mode(string_view const Mode)
	{
		return Mode == L"sync"sv? sink_mode::sync : sink_mode::async;
	}

	std::unique_ptr<sink> create_sink(string_view SinkName, sink_mode Mode);

	class sink_composite
	{
	public:
		sink_composite()
		{
			unordered_string_set SeenSinks;

			for (const auto& i: enum_tokens(get_sink_parameter(name, L"sinks"sv), L",;"sv))
			{
				// No funny stuff
				if (equal_icase(i, name) || SeenSinks.contains(i))
					continue;

				const auto SinkMode = parse_sink_mode(get_sink_parameter(i, L"mode"sv));

				try
				{
					if (auto Sink = create_sink(i, SinkMode))
					{
						m_Sinks.emplace_back(std::move(Sink));
						SeenSinks.emplace(i);
					}
					else
						LOGWARNING(L"Unknown sink {}"sv, i);
				}
				catch (far_known_exception const& e)
				{
					LOGWARNING(L"{}"sv, e.message());
				}
				catch (std::exception const& e)
				{
					LOGERROR(L"{}"sv, e);
				}
			}
		}

		void handle_impl(message const& Message) const
		{
			for (const auto& i: m_Sinks)
				i->handle(Message);
		}

		void configure_impl(string_view const Parameters) const
		{
			for (const auto& i: m_Sinks)
				i->configure(Parameters);
		}

		static constexpr auto name = L"composite"sv;

	private:
		std::vector<std::unique_ptr<sink>> m_Sinks;
	};

	void log_sink(string_view const SinkName, sink_mode const Mode)
	{
		LOGINFO(L"Sink: {} ({})"sv, SinkName, Mode == sink_mode::sync? L"sync"sv : L"async"sv);
	}

	template<typename T>
	std::unique_ptr<sink> create_sink(sink_mode const Mode)
	{
		log_sink(T::name, Mode);

		if (Mode == sink_mode::sync)
			return std::make_unique<sync<T>>();
		else
			return std::make_unique<async<T>>();
	}

	template<typename... args>
	std::unique_ptr<sink> create_sink(string_view const SinkName, sink_mode const Mode)
	{
		if (std::unique_ptr<sink> Result; (... || (SinkName == args::name && ((Result = create_sink<args>(Mode))))))
			return Result;

		return nullptr;
	}

	std::unique_ptr<sink> create_sink(string_view const SinkName, sink_mode const Mode)
	{
		return create_sink<
			sink_composite,
			sink_console,
			sink_stdout,
#ifdef _WIN32
			sink_pipe,
#endif
			sink_debug,
			sink_file,
			sink_null>
		(SinkName, Mode);
	}
}

namespace logging
{
	class engine
	{
	public:
		enum class engine_status
		{
			incomplete,
			in_progress,
			complete,
		};

		NONCOPYABLE(engine);

		engine() = default;

		~engine()
		{
			// If it's still incomplete, we haven't logged anything in this session,
			// so no need to construct the whole thing now just to log the exit.
			if (m_Status != engine_status::incomplete)
				LOGINFO(L"Logger exit"sv);

#ifdef _WIN32
			if (m_VectoredHandler && os::imports.RemoveVectoredExceptionHandler)
				os::imports.RemoveVectoredExceptionHandler(m_VectoredHandler);
#endif

			s_Destroyed = true;
		}

		void configure(string_view const Parameters)
		{
			// The first initialisation reads the same settings, doing that again would only create the sinks (and their files) twice
			const auto AlreadyConfigured = initialise();

			if (!AlreadyConfigured && equal_icase(Parameters, L"reconfigure"))
			{
				const auto Status = m_Status.exchange(engine_status::in_progress);
				SCOPE_EXIT{ m_Status = Status; flush_queue(); };

				configure_env();
			}

			if (m_Sink)
				m_Sink->configure(Parameters);
		}

		[[nodiscard]]
		bool filter(level const Level)
		{
			if (s_Destroyed)
				return false;

			if (s_Suppressed)
				return false;

			switch (m_Status)
			{
			case engine_status::incomplete:
				initialise();
				[[fallthrough]];
			case engine_status::complete:
				return m_Level >= Level;

			case engine_status::in_progress:
				// We don't know yet, so let it pass and be queued
				return true;

			default:
				std::unreachable();
			}
		}

		void flush_queue()
		{
			if (m_Status != engine_status::complete)
				return;

			for (auto Messages = m_QueuedMessages.pop_all(); !Messages.empty(); Messages.pop())
			{
				const auto& Message = Messages.front();
				if (Message.m_Level <= m_Level)
					submit(Message);
			}
		}

		void log(string&& Str, level const Level, bool const IsDebugMessage, source_location const& Location)
		{
			thread_local size_t RecursionGuard{};
			// Log can potentially log itself, directly or through other parts of the code.
			// Allow one level of recursion for diagnostics
			if (RecursionGuard > 1)
				return;

			++RecursionGuard;
			SCOPE_EXIT{ --RecursionGuard; };

			const auto TraceDepth = Level <= m_TraceLevel? m_TraceDepth : 0;

			SCOPED_ACTION(os::last_error_guard);

			if (m_Status == engine_status::in_progress)
			{
#ifdef _WIN32
				if (TraceDepth)
					m_WithSymbols.emplace(L""sv);
#endif

				m_QueuedMessages.push({ std::move(Str), Level, Location, TraceDepth, IsDebugMessage });
				return;
			}

			if (!filter(Level))
				return;

#ifdef _WIN32
			if (TraceDepth)
				m_WithSymbols.emplace(L""sv);
#endif

			submit({ std::move(Str), Level, Location, TraceDepth, IsDebugMessage });
		}

		static void suppress()
		{
			++s_Suppressed;
		}

		static void restore()
		{
			assert(s_Suppressed);

			--s_Suppressed;
		}

	private:
		void configure_env()
		{
			m_Level = parse_level(get_parameter(L"level"sv), m_Level);

			m_TraceLevel = parse_level(get_parameter(L"trace.level"sv), m_TraceLevel);

			if (size_t Depth; from_string(get_parameter(L"trace.depth"sv), Depth))
				m_TraceDepth = Depth;

			auto SinkName = get_parameter(L"sink"sv);
			if (SinkName.find_first_of(L",;") != SinkName.npos)
			{
				// far.log.sink=foo;bar
				// is the same as
				// far.log.sink=composite
				// far.log.sink.composite.sinks=foo;bar
				os::env::set(parameter(L"sink"sv), sink_composite::name);
				os::env::set(sink_parameter(sink_composite::name, L"sinks"sv), SinkName);
				SinkName = sink_composite::name;
			}

			const auto SinkMode = parse_sink_mode(get_sink_parameter(SinkName, L"mode"sv));

			// The old one must be closed before creating a new one
			m_Sink.reset();

			try
			{
				m_Sink = create_sink(SinkName, SinkMode);
			}
			catch (std::exception const&)
			{
				// In space no one can hear your scream
			}

			if (!m_Sink)
				m_Level = level::off;
			else
				LOGINFO(L"Logging level: {}"sv, level_to_string(m_Level));
		}

		// Returns true if this very call has configured the engine
		bool initialise()
		{
			SCOPED_ACTION(std::scoped_lock)(m_CS);

			if (m_Status != engine_status::incomplete)
				return false;

			m_Status = engine_status::in_progress;
			SCOPE_EXIT{ m_Status = engine_status::complete; flush_queue(); };

#ifdef _WIN32
			m_VectoredHandler = os::imports.AddVectoredExceptionHandler?
				os::imports.AddVectoredExceptionHandler(false, debug_log) :
				nullptr;
#endif

			SCOPED_ACTION(os::last_error_guard);

#ifdef _WIN32
			// No recursion if it's the helper process
			if (string_view{ GetCommandLine() }.contains(log_argument))
				return false;
#endif

			LOGINFO(L"{}"sv, build::version_string());
			LOGINFO(L"{}"sv, os::version::os_version());
			LOGINFO(L"Run mode: {}"sv, run_mode_to_string());

			configure_env();
			return true;
		}

		void submit(message const& Message) const
		{
			m_Sink->handle(Message);
		}

#ifdef _WIN32
		// OutputDebugString raises an exception, so its messages can be intercepted. Other systems do not have anything like that.
		static void debug_log(string&& Str, level const Level)
		{
			log_engine.log(
				std::move(Str),
				Level,
				true,
				source_location::current()
			);
		}

		template<typename T>
		[[nodiscard]]
		static auto debug_message(void const* Ptr, size_t const Size)
		{
			std::basic_string_view<T> Str{ static_cast<T const*>(Ptr), Size };
			while (!Str.empty() && IsEol(Str.back()))
				Str.remove_suffix(1);

			return Str;
		}

		static void debug_log(void const* Ptr, size_t const Size, bool const IsUnicode) noexcept
		{
			const auto Level = level::debug;
			if (!logging::filter(Level))
				return;

			try
			{
				debug_log(IsUnicode? string(debug_message<wchar_t>(Ptr, Size)) : encoding::ansi::get_chars(debug_message<char>(Ptr, Size)), Level);
			}
			catch (...)
			{
			}
		}

		static void debug_log_seh(void const* Ptr, size_t const Size, bool const IsUnicode) noexcept
		{
			return seh_try_no_ui(
			[&]
			{
				return debug_log(Ptr, Size, IsUnicode);
			},
			[](DWORD)
			{
			});
		}

		static LONG NTAPI debug_log(EXCEPTION_POINTERS* const Pointers)
		{
			const auto& Record = *Pointers->ExceptionRecord;

			switch (const auto Code = static_cast<NTSTATUS>(Record.ExceptionCode))
			{
			case DBG_PRINTEXCEPTION_WIDE_C:
			case DBG_PRINTEXCEPTION_C:
				{
					if (Record.NumberParameters < 2 || !Record.ExceptionInformation[0] || !Record.ExceptionInformation[1])
						break;

					const auto IsUnicode = Code == DBG_PRINTEXCEPTION_WIDE_C;

					if (thread_local bool IgnoreNextAnsiMessage; IgnoreNextAnsiMessage)
					{
						IgnoreNextAnsiMessage = false;
						break;
					}
					else
						IgnoreNextAnsiMessage = IsUnicode;

					const auto Ptr = view_as<void const*>(Record.ExceptionInformation[1]);
					const auto Size = static_cast<size_t>(Record.ExceptionInformation[0] - 1);

					debug_log_seh(Ptr, Size, IsUnicode);
				}
				break;
			}

			return EXCEPTION_CONTINUE_SEARCH;
		}

		os::imports_nifty_objects::initialiser m_ImportsReference;
#endif
		tracer_nifty_objects::initialiser m_TracerReference;
		os::concurrency::critical_section m_CS;
		os::concurrency::synced_queue<message> m_QueuedMessages;
		std::atomic<level> m_Level{ level::off };
		level m_TraceLevel{ level::fatal };
		size_t m_TraceDepth{ std::numeric_limits<size_t>::max() };
		std::atomic<engine_status> m_Status{ engine_status::incomplete };
		std::unique_ptr<sink> m_Sink;
#ifdef _WIN32
		void* m_VectoredHandler{};
		std::optional<tracer_detail::tracer::with_symbols> m_WithSymbols;
#endif
		static inline bool s_Destroyed;
		static inline std::atomic_size_t s_Suppressed;
	};

	bool filter(level const Level)
	{
		return log_engine.filter(Level);
	}

	void log(string&& Str, level const Level, source_location const& Location)
	{
		log_engine.log(std::move(Str), Level, false, Location);
	}

	void show()
	{
		log_engine.configure({});
	}

	void configure(string_view const Parameters)
	{
		log_engine.configure(Parameters);
	}

	bool is_log_argument(const wchar_t* const Argument)
	{
		return Argument == log_argument;
	}

#ifdef _WIN32
	int main(string_view const PipeName)
	{
		console.UpdateMode(console.GetInputHandle(), ENABLE_EXTENDED_FLAGS | ENABLE_QUICK_EDIT_MODE, ENABLE_ECHO_INPUT | ENABLE_LINE_INPUT);

		consoleicons::instance().set_icon(FAR_ICON_LOG);

		console.SetTitle(L"Far Log Viewer: "sv + PipeName);
		console.SetTextAttributes(colors::NtColorToFarColor(F_LIGHTGRAY | B_BLACK));


		os::fs::file PipeFile;

		while (!PipeFile.Open(PipeName, GENERIC_READ, 0, {}, OPEN_EXISTING))
		{
			const auto ErrorState = os::last_error();

			if (!ConsoleYesNo(L"Retry"sv, false, [&]{ std::wcerr << far::format(L"Can't open pipe {}: {}"sv, PipeName, ErrorState) << std::endl; }))
				return EXIT_FAILURE;
		}

		for (message Message; ;)
		{
			try
			{
				pipe::read(
					PipeFile.get(),
					Message.m_Level,
					Message.m_Time,
					Message.m_ThreadId,
					Message.m_LevelString,
					Message.m_Data,
					Message.m_Location
				);
			}
			catch (far_exception const& e)
			{
				const auto pause = []
				{
					if (!os::is_interactive_user_session())
						return;

					// Q: Why not just system("pause") or cin.get() or whatever?
					// A: We want to keep the log window open, but we don't want to do it ourselves,
					//    because otherwise this log process stays alive, lingers in the background
					//    and prevents you from recompiling the binary during development, which is annoying.
					//    With this approach we basically transfer the console to cmd, so it's someone else's problem.

					STARTUPINFO si{ sizeof(si) };
					PROCESS_INFORMATION pi{};
					if (CreateProcess({}, UNSAFE_CSTR(L"cmd.exe /c pause"s), {}, {}, false, 0, {}, {}, &si, &pi))
					{
						os::handle(pi.hThread);
						os::handle(pi.hProcess);
					}
				};

				if (e.Win32Error == ERROR_BROKEN_PIPE)
				{
					// If the last logged message was a warning or worse, the user probably wants to see it
					if (Message.m_Level < level::info)
						pause();

					return EXIT_SUCCESS;
				}

				std::wcerr << far::format(L"Error reading pipe {}: {}"sv, PipeName, e) << std::endl;
				pause();
				return EXIT_FAILURE;
			}

			try
			{
				sink_console::process(GetStdHandle(STD_OUTPUT_HANDLE), Message);
			}
			catch (std::exception const& e)
			{
				std::wcerr << far::format(L"sink_console::process(): {}"sv, e) << std::endl;
			}
		}
	}
#endif

	suppressor::suppressor()
	{
		engine::suppress();
	}

	suppressor::~suppressor()
	{
		engine::restore();
	}

#if 0
	static const thread_local struct thread_monitor
	{
		thread_monitor()
		{
			LOGTRACE(L"Thread started"sv);
		}

		~thread_monitor()
		{
			LOGTRACE(L"Thread ended"sv);
		}
	}
	ThreadMonitor;
#endif
}

NIFTY_DEFINE(logging::engine, log_engine);


#ifdef ENABLE_TESTS

#include "testing.hpp"

TEST_CASE("log.level")
{
	using logging::level;

	const auto UnmappedLevel = level{ std::to_underlying(level::off) + 1 };

	static const struct
	{
		string_view StrLevel;
		level Level;
		WORD Color;
	}
	Tests[]
	{
		{ {},           UnmappedLevel,  F_BLACK,              },
		{ L"lalala"sv,  UnmappedLevel,  F_BLACK,              },

		{ L"off"sv,     level::off,     F_BLACK,              },
		{ L"fatal"sv,   level::fatal,   F_WHITE | B_LIGHTRED, },
		{ L"error"sv,   level::error,   F_LIGHTRED,           },
		{ L"warning"sv, level::warning, F_YELLOW,             },
		{ L"notice"sv,  level::notice,  F_LIGHTCYAN,          },
		{ L"info"sv,    level::info,    F_LIGHTGRAY,          },
		{ L"debug"sv,   level::debug,   F_CYAN,               },
		{ L"trace"sv,   level::trace,   F_DARKGRAY,           },
		{ L"all"sv,     level::all,     F_DARKGRAY,           },
	};

	{
		const auto ExpectedLevels = (std::to_underlying(level::all) + 1ull) / logging::detail::step + 1;
		REQUIRE(std::size(Tests) >= ExpectedLevels);
	}

	for (const auto& i: Tests)
	{
		REQUIRE(parse_level(i.StrLevel, UnmappedLevel) == i.Level);
		REQUIRE(level_to_string(i.Level) == (i.Level == UnmappedLevel? L"???"sv : i.StrLevel));
		REQUIRE(level_to_color(i.Level) == i.Color);
	}
}

TEST_CASE("log.misc")
{
	REQUIRE(parameter(L"banana"sv) == L"far.log.banana"sv);
	REQUIRE(sink_parameter(L"ham"sv, L"eggs"sv) == L"far.log.sink.ham.eggs"sv);
	REQUIRE(parse_sink_mode(L"sync"sv) == sink_mode::sync);
	REQUIRE(parse_sink_mode(L"async"sv) == sink_mode::async);
	REQUIRE(parse_sink_mode(L"whatever"sv) == sink_mode::async);
	REQUIRE(logging::is_log_argument(log_argument.data()));
}

#ifndef _WIN32

#include "common/enum_substrings.hpp"

#include <filesystem>
#include <fstream>
#include <thread>

#include <poll.h>
#include <pty.h>
#include <sys/wait.h>

namespace
{
	using log_variables = std::vector<std::pair<string, string>>;

	// All the far.log.* environment variables, including the empty ones
	log_variables get_log_variables()
	{
		log_variables Result;

		const os::env::provider::strings Environment;
		for (const auto& i: enum_substrings(Environment.data()))
		{
			if (const auto Pos = i.find(L'='); Pos != i.npos && i.starts_with(parameter({})))
				Result.emplace_back(i.substr(0, Pos), i.substr(Pos + 1));
		}

		std::ranges::sort(Result);
		return Result;
	}

	void set_log_variables(log_variables const& Variables)
	{
		for (const auto& [Name, Value]: get_log_variables())
			os::env::del(Name);

		for (const auto& [Name, Value]: Variables)
			os::env::set(Name, Value);
	}

	// The settings of the log for the duration of a test. The log is off if there are none.
	// The settings of the caller do not affect the test and are restored after it.
	class log_settings
	{
	public:
		NONCOPYABLE(log_settings);

		explicit log_settings(std::initializer_list<std::pair<string_view, string_view>> const Settings):
			m_Saved(get_log_variables())
		{
			// The engine remembers the previous trace level if there is no new one
			log_variables Variables{ { parameter(L"trace.level"sv), L"fatal"s } };

			for (const auto& [Name, Value]: Settings)
				Variables.emplace_back(parameter(Name), Value);

			set_log_variables(Variables);
			logging::configure(L"reconfigure"sv);
		}

		// Everything that has already been logged is written when it returns
		~log_settings()
		{
			set_log_variables({});
			logging::configure(L"reconfigure"sv);

			if (m_Saved.empty())
				return;

			set_log_variables(m_Saved);
			logging::configure(L"reconfigure"sv);
			// Several sinks are configured through the environment, so the engine could have changed it
			set_log_variables(m_Saved);
		}

	private:
		log_variables m_Saved;
	};

	class log_directory
	{
	public:
		NONCOPYABLE(log_directory);

		log_directory():
			m_Path((std::filesystem::temp_directory_path() / "far-log-XXXXXX").string())
		{
			REQUIRE(mkdtemp(m_Path.data()));
		}

		~log_directory()
		{
			std::error_code Error;
			std::filesystem::remove_all(m_Path, Error);
		}

		string path() const
		{
			return os::fs::from_native(m_Path);
		}

		std::vector<std::string> read_all() const
		{
			std::vector<std::string> Result;
			for (const auto& i: std::filesystem::directory_iterator(m_Path))
			{
				REQUIRE(i.path().extension() == ".txt");

				std::ifstream Stream(i.path(), std::ios::binary);
				Result.emplace_back(std::istreambuf_iterator(Stream), std::istreambuf_iterator<char>{});
			}

			return Result;
		}

		std::string read() const
		{
			const auto Files = read_all();
			REQUIRE(Files.size() == 1uz);
			return Files.front();
		}

	private:
		std::string m_Path;
	};
}

TEST_CASE("log.posix.environment")
{
	// Everything set below is temporary too
	log_settings const Caller({});

	os::env::set(parameter(L"sink"sv), L"null,whatever"sv);
	os::env::set(parameter(L"level"sv), L"info"sv);
	// Empty is not the same as missing
	os::env::set(sink_parameter(L"null"sv, L"mode"sv), {});
	os::env::del(parameter(L"trace.level"sv));

	const auto Before = get_log_variables();
	REQUIRE(Before.size() == 3uz);

	{
		log_settings const Settings
		{
			{ L"sink"sv, L"null,null"sv },
			{ L"level"sv, L"error"sv },
		};

		REQUIRE(os::env::get(parameter(L"sink"sv)) == sink_composite::name);
		REQUIRE(os::env::get(parameter(L"level"sv)) == L"error"sv);
		REQUIRE(logging::filter(logging::level::error));
		REQUIRE(!logging::filter(logging::level::info));
	}

	REQUIRE((get_log_variables() == Before));
	// The log of the caller works again
	REQUIRE(logging::filter(logging::level::info));
}

// The global engine could have already been used by other tests, so it needs its own one
TEST_CASE("log.posix.first_use")
{
	// The global engine must not create anything here
	log_settings const Off({});

	log_directory const Directory;

	// The destructor of the engine turns off the logging in the whole process
	const auto Pid = fork();
	if (!Pid)
	{
		alarm(10);

		set_log_variables(
		{
			{ parameter(L"sink"sv), L"file"s },
			{ parameter(L"sink.file.mode"sv), L"sync"s },
			{ parameter(L"sink.file.path"sv), Directory.path() },
			{ parameter(L"level"sv), L"info"s },
		});

		logging::engine Engine;
		Engine.configure(L"reconfigure"sv);
		Engine.log(L"First"s, logging::level::info, false, source_location::current());
		_exit(0);
	}

	REQUIRE(Pid > 0);
	int Status;
	REQUIRE(waitpid(Pid, &Status, 0) == Pid);
	REQUIRE(Status == 0);

	// Exactly one file
	REQUIRE(Directory.read().contains("[info] First ["sv));
}

TEST_CASE("log.posix.file")
{
	const auto Mode = GENERATE(L"sync"sv, L"async"sv);

	log_directory const Directory;

	{
		log_settings const Settings
		{
			{ L"sink"sv, L"file"sv },
			{ L"sink.file.mode"sv, Mode },
			{ L"sink.file.path"sv, Directory.path() },
			{ L"level"sv, L"info"sv },
		};

		LOGWARNING(L"Za\x017C\x00F3\x0142\x0107 \x4E2D {}"sv, L"\x1F600"sv);
		LOGINFO(L"The same level"sv);
		LOGINFO(L"Invalid {} name"sv, os::fs::from_native("\xFF\x80"sv));
		LOGDEBUG(L"Too verbose"sv);

		errno = EXDEV;
		LOGERROR(L"Error"sv);
		REQUIRE(errno == EXDEV);
	}

	LOGERROR(L"Already closed"sv);

	const auto Data = Directory.read();
	REQUIRE(Data.starts_with("\xEF\xBB\xBF["sv));
	REQUIRE(Data.ends_with("]\n"sv));
	REQUIRE(!Data.contains('\r'));
	REQUIRE(Data.contains("[warning] Za\u017C\u00F3\u0142\u0107 \u4E2D \U0001F600 ["sv));
	// Only once
	REQUIRE(Data.rfind("\xEF\xBB\xBF"sv) == 0);
	REQUIRE(Data.contains("[info] The same level ["sv));
	REQUIRE(Data.contains("[info] Invalid \xFF\x80 name ["sv));
	REQUIRE(Data.contains("[error] Error ["sv));
	REQUIRE(!Data.contains("Too verbose"sv));
	REQUIRE(!Data.contains("Already closed"sv));
}

TEST_CASE("log.posix.file.collision")
{
	log_directory const Directory;

	const auto Base = path::join(Directory.path(), L"log"sv);
	const auto native = [&](string_view const Suffix){ return std::filesystem::path(os::fs::to_native(Base + Suffix)); };

	const auto read = [&](string_view const Suffix)
	{
		std::ifstream Stream(native(Suffix), std::ios::binary);
		return std::string{ std::istreambuf_iterator(Stream), std::istreambuf_iterator<char>{} };
	};

	const auto get_errno = [](string_view const Name, size_t const MaxAttempts)
	{
		try
		{
			(void)create_log_file(Name, MaxAttempts);
			return 0;
		}
		catch (far_exception const& e)
		{
			return e.Errno;
		}
	};

	std::ofstream(native(L".txt"sv)) << "Old";
	std::filesystem::create_symlink(native(L".target"sv), native(L"-1.txt"sv));
	std::filesystem::create_symlink(native(L".txt"sv), native(L"-2.txt"sv));

	// The number of attempts is limited
	REQUIRE(get_errno(Base, 3) == EEXIST);

	for (const auto Suffix: { L"-3.txt"sv, L"-4.txt"sv })
	{
		const auto File = create_log_file(Base);
		REQUIRE(File.GetName() == Base + Suffix);
		REQUIRE(File.Write("New", 3));
		REQUIRE(read(Suffix) == "New"sv);
	}

	// Nothing is followed, truncated or appended
	REQUIRE(read(L".txt"sv) == "Old"sv);
	REQUIRE(!std::filesystem::exists(native(L".target"sv)));
	REQUIRE(std::filesystem::is_symlink(native(L"-1.txt"sv)));
	REQUIRE(std::filesystem::is_symlink(native(L"-2.txt"sv)));

	// Other errors are reported as is
	REQUIRE(get_errno(path::join(Directory.path(), L"missing"sv, L"log"sv), 1000) == ENOENT);
}

TEST_CASE("log.posix.file.reconfigure")
{
	const auto Mode = GENERATE(L"sync"sv, L"async"sv);

	static constexpr auto Count = 10uz;

	log_directory const Directory;

	{
		log_settings const Settings
		{
			{ L"sink"sv, L"file"sv },
			{ L"sink.file.mode"sv, Mode },
			{ L"sink.file.path"sv, Directory.path() },
			{ L"level"sv, L"info"sv },
		};

		for (const auto i: std::views::iota(0uz, Count))
		{
			if (i)
				logging::configure(L"reconfigure"sv);

			LOGINFO(L"Message={};"sv, i);
		}
	}

	const auto Files = Directory.read_all();
	REQUIRE(Files.size() == Count);

	for (const auto& i: Files)
	{
		REQUIRE(i.starts_with("\xEF\xBB\xBF["sv));
		// Only once
		REQUIRE(i.rfind("\xEF\xBB\xBF"sv) == 0);
		REQUIRE(i.contains("Message="sv));
		REQUIRE(i.find("Message="sv) == i.rfind("Message="sv));
	}

	// Nothing is lost
	for (const auto i: std::views::iota(0uz, Count))
	{
		REQUIRE(std::ranges::count_if(Files, [&](std::string const& Data){ return Data.contains(std::format("Message={};", i)); }) == 1);
	}
}

TEST_CASE("log.posix.threads")
{
	const auto Mode = GENERATE(L"sync"sv, L"async"sv);

	static constexpr auto Threads = 4, Messages = 250;

	log_directory const Directory;

	{
		// It becomes a composite one
		log_settings const Settings
		{
			{ L"sink"sv, L"file,null,pipe,whatever"sv },
			{ L"sink.file.mode"sv, Mode },
			{ L"sink.file.path"sv, Directory.path() },
			{ L"level"sv, L"info"sv },
		};

		std::vector<std::jthread> Writers;
		for (const auto Thread: std::views::iota(0, Threads))
		{
			Writers.emplace_back([Thread]
			{
				for (const auto i: std::views::iota(0, Messages))
					LOGINFO(L"Thread={} Message={};"sv, Thread, i);
			});
		}
	}

	const auto Data = Directory.read();

	// Nothing is lost, and the order is preserved
	for (const auto Thread: std::views::iota(0, Threads))
	{
		size_t Pos = 0;
		for (const auto i: std::views::iota(0, Messages))
		{
			Pos = Data.find(std::format("Thread={} Message={};", Thread, i), Pos);
			REQUIRE(Pos != Data.npos);
		}
	}

	// There is no pipe sink here, and it is not a secret
	REQUIRE(Data.contains("Unknown sink pipe"sv));
	REQUIRE(Data.contains("Unknown sink whatever"sv));
}

TEST_CASE("log.posix.stdout")
{
	// The child must not inherit the sinks of the caller: their threads do not exist there
	log_settings const Off({});

	int Pipe[2];
	REQUIRE(!pipe2(Pipe, O_CLOEXEC));

	const auto Pid = fork();
	if (!Pid)
	{
		alarm(10);

		if (dup2(Pipe[1], STDOUT_FILENO) < 0)
			_exit(1);

		{
			log_settings const Settings
			{
				{ L"sink"sv, L"stdout"sv },
				{ L"level"sv, L"info"sv },
			};

			LOGWARNING(L"Za\x017C\x00F3\x0142\x0107"sv);
		}

		_exit(0);
	}

	close(Pipe[1]);

	std::string Data;
	char Buffer[4096];
	for (ssize_t Size; (Size = ::read(Pipe[0], Buffer, std::size(Buffer))) > 0; )
		Data.append(Buffer, Size);

	close(Pipe[0]);

	REQUIRE(Pid > 0);
	int Status;
	REQUIRE(waitpid(Pid, &Status, 0) == Pid);
	REQUIRE(Status == 0);
	REQUIRE(Data.contains("[warning] Za\u017C\u00F3\u0142\u0107 ["sv));
}

TEST_CASE("log.posix.console")
{
	// Only for the UI
	REQUIRE_THROWS_AS(sink_console(), far_known_exception);

	int Trigger[2];
	REQUIRE(!pipe2(Trigger, O_CLOEXEC));

	int Terminal;
	winsize const WindowSize{ 25, 80, 0, 0 };
	const auto Pid = forkpty(&Terminal, {}, {}, &WindowSize);

	if (!Pid)
	{
		// The test framework has its own handlers
		for (int i = 1; i != NSIG; ++i)
			signal(i, SIG_DFL);

		alarm(30);
		setenv("TERM", "xterm-256color", 1);

		const auto verify = [](bool const Condition, int const Code)
		{
			if (!Condition)
				_exit(Code);
		};

		const auto make_message = [](string_view const Str)
		{
			return message(string(Str), logging::level::info, source_location::current(), 0, false);
		};

		verify(console.SetMode(console.GetInputHandle(), ENABLE_WINDOW_INPUT | ENABLE_MOUSE_INPUT | ENABLE_EXTENDED_FLAGS), 1);

		matrix<FAR_CHAR_INFO> Before(25, 80), After(25, 80);
		std::ranges::fill(Before.vector(), FAR_CHAR_INFO{ L'#', {}, {}, colors::default_color() });
		verify(console.WriteOutput(Before, { 0, 0, 79, 24 }), 2);

		log_view View;
		// More than it can keep
		for (const auto i: std::views::iota(0, 10100))
			View.add(make_message(far::format(L"<{}>"sv, i)));

		View.add(make_message(L"two\nlines"sv));

		std::thread Writer([&]
		{
			char Byte;
			verify(::read(Trigger[0], &Byte, 1) == 1, 3);
			View.add(make_message(L"live \x0105"sv));
		});

		View.show();
		Writer.join();

		verify(console.ReadOutput(After, { 0, 0, 79, 24 }), 4);
		verify(std::ranges::equal(Before.vector(), After.vector()), 5);
		_exit(0);
	}

	REQUIRE(Pid > 0);

	auto IsRunning = true;

	SCOPE_EXIT
	{
		if (IsRunning)
		{
			kill(Pid, SIGKILL);
			waitpid(Pid, {}, 0);
		}

		for (const auto i: { Terminal, Trigger[0], Trigger[1] })
			close(i);
	};

	std::string Output;

	const auto expect = [&](std::string_view const Str)
	{
		for (const auto End = std::chrono::steady_clock::now() + 10s; !Output.contains(Str); )
		{
			pollfd Poll{ Terminal, POLLIN, 0 };
			char Buffer[4096];
			ssize_t Size = 0;

			if (poll(&Poll, 1, 100) > 0)
				Size = ::read(Terminal, Buffer, std::size(Buffer));

			if (Size > 0)
				Output.append(Buffer, Size);
			else if (Size < 0 || std::chrono::steady_clock::now() > End)
				FAIL("Expected: " << Str << ", output: " << Catch::Detail::stringify(Output));
		}

		Output.clear();
	};

	const auto send = [&](std::string_view const Str)
	{
		REQUIRE(::write(Terminal, Str.data(), Str.size()) == static_cast<ssize_t>(Str.size()));
	};

	// The end of the log
	expect("/9999 "sv);

	REQUIRE(::write(Trigger[1], "!", 1) == 1);
	expect(" live \u0105 "sv);

	// 10103 lines in total, so the first 104 are gone
	send("\x1B[H"sv);
	expect(" <104> "sv);

	send("\x1B[6~"sv);
	expect(" <128> "sv);

	send("\x1B[F"sv);
	expect(" live \u0105 "sv);

	send("\x1B"sv);
	expect("####"sv);

	int Status;
	REQUIRE(waitpid(Pid, &Status, 0) == Pid);
	IsRunning = false;
	REQUIRE(Status == 0);
}

#endif

#endif
