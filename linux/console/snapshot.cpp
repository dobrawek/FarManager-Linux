#include "screen/console.hpp"

#include <cwchar>
#include <stdexcept>

terminal_buffer console;
int ScrX{}, ScrY{};

namespace
{
	point Cursor;
	bool Visible{};
	size_t CursorSize{ 25 };
}

void terminal_buffer::reset(point Size)
{
	if (Size.x <= 0 || Size.y <= 0 || static_cast<size_t>(Size.x) * Size.y > 4194304)
		throw std::length_error("Unsupported terminal dimensions");

	if (Cells.width() != static_cast<size_t>(Size.x) || Cells.height() != static_cast<size_t>(Size.y))
		Cells.allocate(Size.y, Size.x);
	else
		std::ranges::fill(Cells.vector(), FAR_CHAR_INFO{});
	ScrX = Size.x - 1;
	ScrY = Size.y - 1;
	MoveCursor({});
}

void terminal_buffer::line(point Start, int Width, string_view Text, FarColor Style)
{
	if (Start.y < 0 || Start.y > ScrY || Start.x < 0 || Start.x > ScrX || Width <= 0)
		return;
	const int End = Start.x + std::min(Width, ScrX - Start.x + 1);
	auto Row = Cells[Start.y];
	auto X = Start.x;
	std::fill_n(Row.data() + X, End - X, FAR_CHAR_INFO{ L' ', {}, {}, Style });
	for (auto Ch: Text)
	{
		auto Count = wcwidth(Ch);
		if (Count <= 0)
		{
			Ch = L'?';
			Count = 1;
		}
		if (X + Count > End)
			break;
		Row[X++].Char = Ch;
		if (Count == 2)
			Row[X++].Char = 0;
	}
}

bool terminal_buffer::GetWindowRect(rectangle& Area) const
{
	Area = { 0, 0, ScrX, ScrY };
	return !Cells.empty();
}

bool terminal_buffer::ReadOutput(matrix<FAR_CHAR_INFO>& Buffer, rectangle Area) const
{
	if (Area.left < 0 || Area.top < 0 || Area.right > ScrX || Area.bottom > ScrY ||
		Area.left > Area.right || Area.top > Area.bottom || Cells.empty() ||
		Buffer.width() < static_cast<size_t>(Area.width()) || Buffer.height() < static_cast<size_t>(Area.height()))
		return false;
	for (int Y = 0; Y < Area.height(); ++Y)
		std::copy_n(Cells[Area.top + Y].data() + Area.left, Area.width(), Buffer[Y].data());
	return true;
}

void GetText(rectangle Where, matrix<FAR_CHAR_INFO>& Dest)
{
	if (!console.ReadOutput(Dest, Where))
		throw std::out_of_range("Invalid screen capture");
}

void PutText(rectangle Where, const FAR_CHAR_INFO* Src)
{
	console.restore(Where, Src, Where.width());
}

void terminal_buffer::restore(rectangle Where, const FAR_CHAR_INFO* Src, size_t Stride)
{
	// A saved region can outlive a terminal resize. Preserve its original stride.
	const auto Left = std::max(Where.left, 0);
	const auto Right = std::min(Where.right, ScrX);
	if (Left > Right)
		return;
	for (int Y = std::max(Where.top, 0); Y <= std::min(Where.bottom, ScrY); ++Y)
	{
		const auto Offset = (Y - Where.top) * Stride + Left - Where.left;
		std::copy_n(Src + Offset, Right - Left + 1, Cells[Y].data() + Left);
	}
}

bool terminal_buffer::WriteOutput(const matrix<FAR_CHAR_INFO>& Buffer, rectangle Area)
{
	if (Area.left > Area.right || Area.top > Area.bottom ||
		Buffer.width() < static_cast<size_t>(Area.width()) || Buffer.height() < static_cast<size_t>(Area.height()))
		return false;
	restore(Area, Buffer.data(), Buffer.width());
	return true;
}

void fix_coordinates(rectangle& Where)
{
	Where.left = std::clamp(Where.left, 0, ScrX);
	Where.top = std::clamp(Where.top, 0, ScrY);
	Where.right = std::clamp(Where.right, Where.left, ScrX);
	Where.bottom = std::clamp(Where.bottom, Where.top, ScrY);
}

void terminal_buffer::shadow(rectangle Area)
{
	for (int Y = std::max(0, Area.top); Y <= std::min(ScrY, Area.bottom); ++Y)
		for (int X = std::max(0, Area.left); X <= std::min(ScrX, Area.right); ++X)
			Cells[Y][X].Attributes = FarColor::shadow;
}

void MakeShadow(rectangle Where) { console.shadow(Where); }

void DropShadow(rectangle Where)
{
	MakeShadow({ Where.right + 1, Where.top + 1, Where.right + 2, Where.bottom });
	MakeShadow({ Where.left + 2, Where.bottom + 1, Where.right + 2, Where.bottom + 1 });
}

void GetCursorType(bool& Show, size_t& Size) { Show = Visible; Size = CursorSize; }
void SetCursorType(bool Show, size_t Size) { Visible = Show; CursorSize = Size; }
point GetCursorPos() { return Cursor; }
void MoveCursor(point Position)
{
	Cursor = { std::clamp(Position.x, 0, ScrX), std::clamp(Position.y, 0, ScrY) };
}
