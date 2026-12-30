#include "testing.hpp"
#include "../console/input.hpp"
#include "screen/console.hpp"
#include "savescr.hpp"

namespace
{
	class probe final: public ScreenObject
	{
	public:
		probe(): ScreenObject(nullptr) {}
		int Frames{};
	private:
		void DisplayObject() override { ++Frames; }
	};
}

TEST_CASE("Far ScreenObject position and visibility")
{
	probe View;
	View.Show();
	REQUIRE_FALSE(View.IsVisible());
	REQUIRE(View.Frames == 0);
	View.SetPosition({ 2, 1, 21, 10 });
	REQUIRE(View.ObjWidth() == 20);
	REQUIRE(View.ObjHeight() == 10);
	View.Show();
	REQUIRE(View.IsVisible());
	REQUIRE(View.Frames == 1);
	View.Redraw();
	REQUIRE(View.Frames == 2);
	View.Hide();
	View.Redraw();
	REQUIRE_FALSE(View.IsVisible());
	REQUIRE(View.Frames == 2);
}

TEST_CASE("Terminal keys carry Far codes and key press records")
{
	const auto Up = far_key(terminal::key::up);
	REQUIRE(Up() == KEY_UP);
	REQUIRE(Up.IsEvent());
	REQUIRE(Up.Event().EventType == KEY_EVENT);
	REQUIRE(Up.Event().Event.KeyEvent.bKeyDown);
	REQUIRE(Up.Event().Event.KeyEvent.wVirtualKeyCode == VK_UP);
	REQUIRE(far_key(terminal::key::page_down)() == KEY_PGDN);
	REQUIRE(far_key(terminal::key::refresh)() == KEY_CTRLR);
	REQUIRE_FALSE(far_key(terminal::key::other).IsEvent());
}

TEST_CASE("Far saves and restores a panel region and its cursor")
{
	console.reset({ 12, 4 });
	console.line({ 0, 1 }, 12, L"original", FarColor::selected);
	MoveCursor({ 3, 1 });
	SetCursorType(true, 75);
	{
		SaveScreen Saved({ 1, 1, 7, 2 });
		console.line({ 0, 1 }, 12, L"temporary", FarColor::shadow);
		MoveCursor({});
		SetCursorType(false, 10);
	}
	const auto Row = console.cells()[1];
	REQUIRE(Row[0].Char == L't');
	REQUIRE(Row[1].Char == L'r');
	REQUIRE(Row[7].Char == L'l');
	REQUIRE(Row[7].Attributes == FarColor::selected);
	REQUIRE(Row[8].Attributes == FarColor::shadow);
	REQUIRE(GetCursorPos() == point{ 3, 1 });
	bool Visible;
	size_t Size;
	GetCursorType(Visible, Size);
	REQUIRE(Visible);
	REQUIRE(Size == 75);
}

TEST_CASE("Far snapshot clips rows after resize and can be discarded")
{
	console.reset({ 10, 4 });
	console.line({ 0, 1 }, 10, L"abcdefghij", FarColor::title);
	console.line({ 0, 2 }, 10, L"0123456789", FarColor::selected);
	{
		SaveScreen Saved({ 2, 1, 9, 3 });
		console.reset({ 5, 3 });
	}
	REQUIRE(console.cells()[1][4].Char == L'e');
	REQUIRE(console.cells()[2][4].Char == L'4');
	REQUIRE(console.cells()[2][4].Attributes == FarColor::selected);
	{
		SaveScreen Saved;
		Saved.Discard();
		console.reset({ 5, 3 });
	}
	REQUIRE(console.cells()[2][4].Char == L' ');
}

TEST_CASE("Far restores the full area behind a shadowed screen object")
{
	class overlay final: public ScreenObjectWithShadow
	{
	public:
		overlay(): ScreenObjectWithShadow(nullptr) { SetRestoreScreenMode(true); }
	private:
		void DisplayObject() override
		{
			console.line({ 1, 1 }, 4, L"help", FarColor::title);
			Shadow();
		}
	};

	console.reset({ 12, 6 });
	console.line({ 0, 1 }, 12, L"abcdef", FarColor::selected);
	const auto Original = console.cells().vector();
	overlay Box;
	Box.SetPosition({ 1, 1, 4, 3 });
	Box.Show();
	REQUIRE(console.cells()[1][1].Char == L'h');
	REQUIRE(console.cells()[2][5].Attributes == FarColor::shadow);
	REQUIRE(console.cells()[4][3].Attributes == FarColor::shadow);
	Box.Hide();
	REQUIRE(console.cells().vector() == Original);
}

TEST_CASE("Console writes a clipped region with the source matrix stride")
{
	console.reset({ 5, 3 });
	matrix<FAR_CHAR_INFO> Source(2, 6);
	Source[0][1].Char = L'A';
	Source[1][1].Char = L'B';
	REQUIRE(console.WriteOutput(Source, { -1, 0, 2, 1 }));
	REQUIRE(console.cells()[0][0].Char == L'A');
	REQUIRE(console.cells()[1][0].Char == L'B');
	REQUIRE_FALSE(console.WriteOutput(Source, { 0, 0, 6, 1 }));
}
