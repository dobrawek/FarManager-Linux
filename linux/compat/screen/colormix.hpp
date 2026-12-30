#pragma once

#include "plugin.hpp"
#include "farcolor.hpp"

namespace colors
{
	constexpr FarColor PaletteColorToFarColor(PaletteColors)
	{
		return FarColor::normal;
	}
}
