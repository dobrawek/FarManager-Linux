#pragma once

// Internal terminal cells only. These types do not implement a plugin ABI.
enum class FarColor { normal = 1, selected, title, shadow };

struct FAR_CHAR_INFO
{
	wchar_t Char{ L' ' };
	wchar_t Reserved0{};
	int Reserved1{};
	FarColor Attributes{ FarColor::normal };

	bool operator==(const FAR_CHAR_INFO&) const = default;
};

inline constexpr int TRUE = 1;
