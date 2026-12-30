#pragma once

#include <stdexcept>

// Preview objects have no owning Far window.
struct preview_context
{
	struct refresh_target
	{
		void RefreshWindow(const window_ptr&) const
		{
			throw std::logic_error("Window manager is unavailable in preview");
		}
	};
	const refresh_target Target;
	const refresh_target* WindowManager = &Target;
};
inline constexpr preview_context Context{};
inline constexpr auto Global = &Context;
