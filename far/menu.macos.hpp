#pragma once

namespace macos_menu
{
	// A nonblocking per-session FIFO wakes the terminal's existing poll loop.
	inline int input = -1;
	inline constexpr unsigned publish = 0xffffffffu;
	void update(bool PanelsActive) noexcept;
}
