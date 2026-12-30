#pragma once

#include "common/2d/point.hpp"

namespace terminal
{
	enum class key { up, down, home, end, page_up, page_down, enter, parent, toggle, quit, refresh, other };
	enum class color { normal = 1, selected, title };

	class session
	{
	public:
		session();
		~session();
		session(const session&) = delete;
		session& operator=(const session&) = delete;

		point begin_frame() const;
		void line(point Start, int Width, string_view Text, color Style = color::normal) const;
		key read() const;
	};
}
