#include "terminal.hpp"

#include <ncursesw/curses.h>
#include <stdexcept>
#include <unistd.h>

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
		}
	}

	session::~session()
	{
		endwin();
	}

	point session::begin_frame() const
	{
		erase();
		return { COLS, LINES };
	}

	void session::line(point Start, int Width, string_view Text, color Style) const
	{
		if (Width <= 0)
			return;
		attrset(has_colors()? COLOR_PAIR(static_cast<int>(Style)) : Style == color::selected? A_REVERSE : A_NORMAL);
		mvhline(Start.y, Start.x, ' ', Width);
		move(Start.y, Start.x);
		for (auto Ch: Text)
		{
			auto Cells = wcwidth(Ch);
			if (Cells <= 0)
			{
				Ch = L'?';
				Cells = 1;
			}
			if (Cells > Width)
				break;
			const wchar_t Glyph[]{ Ch, 0 };
			addnwstr(Glyph, 1);
			Width -= Cells;
		}
	}

	key session::read() const
	{
		switch (getch())
		{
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
