#pragma once

#include "interf.hpp"

class terminal_buffer
{
public:
	void reset(point Size);
	const auto& cells() const { return Cells; }
	void line(point Start, int Width, string_view Text, FarColor Style);
	bool GetWindowRect(rectangle& Area) const;
	bool ReadOutput(matrix<FAR_CHAR_INFO>& Buffer, rectangle Area) const;
	bool WriteOutput(const matrix<FAR_CHAR_INFO>& Buffer, rectangle Area);
	bool Commit() const;
	void shadow(rectangle Area);

private:
	friend void PutText(rectangle, const FAR_CHAR_INFO*);
	void restore(rectangle Where, const FAR_CHAR_INFO* Src, size_t Stride);
	matrix<FAR_CHAR_INFO> Cells;
};

extern terminal_buffer console;
