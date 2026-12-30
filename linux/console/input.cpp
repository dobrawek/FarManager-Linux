#include "input.hpp"

Manager::Key far_key(terminal::key Key)
{
	using terminal::key;
	const auto Event = [](far_key_code Code, WORD Virtual, wchar_t Char = 0, DWORD State = 0)
	{
		INPUT_RECORD Record{};
		Record.EventType = KEY_EVENT;
		auto& Press = Record.Event.KeyEvent;
		Press.bKeyDown = true;
		Press.wRepeatCount = 1;
		Press.wVirtualKeyCode = Virtual;
		Press.uChar.UnicodeChar = Char;
		Press.dwControlKeyState = State;
		return Manager::Key(Code, Record);
	};

	switch (Key)
	{
	case key::up: return Event(KEY_UP, VK_UP);
	case key::down: return Event(KEY_DOWN, VK_DOWN);
	case key::home: return Event(KEY_HOME, VK_HOME);
	case key::end: return Event(KEY_END, VK_END);
	case key::page_up: return Event(KEY_PGUP, VK_PRIOR);
	case key::page_down: return Event(KEY_PGDN, VK_NEXT);
	case key::enter: return Event(KEY_ENTER, VK_RETURN, L'\r');
	case key::parent: return Event(KEY_BS, VK_BACK, L'\b');
	case key::toggle: return Event(KEY_TAB, VK_TAB, L'\t');
	case key::refresh: return Event(KEY_CTRLR, 'R', 18, LEFT_CTRL_PRESSED);
	case key::help: return Event(KEY_F1, VK_F1);
	case key::quit: return Event(KEY_F10, VK_F10);
	case key::other: return {};
	}
	return {};
}
