#include "testing.hpp"
#include "../console/input.hpp"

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
