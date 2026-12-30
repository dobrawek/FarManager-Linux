#include "terminal.hpp"
#include "screen/console.hpp"

#include <ncursesw/curses.h>
#include <stdexcept>
#include <unistd.h>

bool terminal_buffer::Commit() const
{
	if (!stdscr || Cells.empty())
		return false;
	for (int Y = 0; Y < LINES && Y <= ScrY; ++Y)
	{
		const auto Row = Cells[Y];
		for (int X = 0; X < COLS && X <= ScrX; ++X)
		{
			const auto& Cell = Row[X];
			const auto Style = Cell.Attributes;
			attrset(has_colors()? COLOR_PAIR(static_cast<int>(Style)) :
				Style == FarColor::selected? A_REVERSE : Style == FarColor::shadow? A_DIM : A_NORMAL);
			const bool Wide = wcwidth(Cell.Char) == 2;
			const bool Fits = Wide && X < ScrX && X + 1 < COLS && !Row[X + 1].Char;
			const wchar_t Glyph[]{ !Cell.Char || (Wide && !Fits)? L' ' : Cell.Char, 0 };
			mvaddnwstr(Y, X, Glyph, 1);
			if (Fits)
				++X;
		}
	}
	bool Show;
	size_t Size;
	GetCursorType(Show, Size);
	curs_set(Show? (Size >= 75? 2 : 1) : 0);
	const auto Pos = GetCursorPos();
	move(Pos.y, Pos.x);
	return refresh() != ERR;
}

namespace terminal
{
	session::session()
	{
		if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO))
			throw std::runtime_error("Interactive terminal required");
		initscr();
		if (raw() == ERR || noecho() == ERR || keypad(stdscr, true) == ERR)
		{
			endwin();
			throw std::runtime_error("Cannot configure terminal");
		}
		curs_set(0);
		set_escdelay(50);
		define_key("\033[A", KEY_UP);
		define_key("\033[B", KEY_DOWN);
		define_key("\033[H", KEY_HOME);
		define_key("\033[F", KEY_END);
		if (has_colors())
		{
			start_color();
			init_pair(1, COLOR_WHITE, COLOR_BLUE);
			init_pair(2, COLOR_BLACK, COLOR_CYAN);
			init_pair(3, COLOR_YELLOW, COLOR_BLUE);
			init_pair(4, COLOR_BLACK, COLOR_BLACK);
		}
	}

	session::~session()
	{
		endwin();
	}

	point session::begin_frame() const
	{
		console.reset({ COLS, LINES });
		return { COLS, LINES };
	}

	void session::line(point Start, int Width, string_view Text, color Style) const
	{
		console.line(Start, Width, Text, Style);
	}

	key session::read() const
	{
		if (!console.Commit())
			throw std::runtime_error("Terminal refresh failed");
		switch (getch())
		{
		case KEY_F(1): case '?': return key::help;
		case KEY_UP: return key::up;
		case KEY_DOWN: return key::down;
		case KEY_HOME: return key::home;
		case KEY_END: return key::end;
		case KEY_PPAGE: return key::page_up;
		case KEY_NPAGE: return key::page_down;
		case KEY_ENTER: case '\n': case '\r': return key::enter;
		case KEY_BACKSPACE: case 127: case 8: return key::parent;
		case '\t': return key::toggle;
		case 18: case 'r': return key::refresh;
		case ERR: case 3: case 27: case 'q': case KEY_F(10): return key::quit;
		default: return key::other;
		}
	}
}
