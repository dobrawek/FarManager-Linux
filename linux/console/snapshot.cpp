#include "screen/ui.hpp"
#include "screen/savescr.hpp"

#include <ncursesw/curses.h>
#include <stdexcept>

struct SaveScreen::snapshot
{
	rectangle Area;
	WINDOW* Buffer{};

	~snapshot()
	{
		if (Buffer)
			delwin(Buffer);
	}
};

SaveScreen::SaveScreen(rectangle Where):
	Data(std::make_unique<snapshot>())
{
	Where.left = std::max(0, Where.left);
	Where.top = std::max(0, Where.top);
	Where.right = std::min(COLS - 1, Where.right);
	Where.bottom = std::min(LINES - 1, Where.bottom);
	if (Where.left > Where.right || Where.top > Where.bottom)
	{
		Discard();
		return;
	}

	Data->Area = Where;
	Data->Buffer = newpad(Where.height(), Where.width());
	if (!Data->Buffer || copywin(stdscr, Data->Buffer, Where.top, Where.left, 0, 0,
		Where.height() - 1, Where.width() - 1, false) == ERR)
		throw std::runtime_error("Cannot save terminal region");
}

SaveScreen::~SaveScreen()
{
	if (!Data)
		return;
	const auto& Area = Data->Area;
	if (Area.top < LINES && Area.left < COLS)
		copywin(Data->Buffer, stdscr, 0, 0, Area.top, Area.left,
			std::min(Area.bottom, LINES - 1), std::min(Area.right, COLS - 1), false);
}

void SaveScreen::Discard()
{
	Data.reset();
}
