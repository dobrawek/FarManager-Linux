#pragma once

#include "plugin.hpp"
#include "common/utility.hpp"
#include "common/2d/matrix.hpp"
#include "common/2d/rectangle.hpp"

extern int ScrX, ScrY;
void fix_coordinates(rectangle& Where);
void MakeShadow(rectangle Where);
void DropShadow(rectangle Where);
void GetText(rectangle Where, matrix<FAR_CHAR_INFO>& Dest);
void PutText(rectangle Where, const FAR_CHAR_INFO* Src);
void GetCursorType(bool& Visible, size_t& Size);
void SetCursorType(bool Visible, size_t Size);
point GetCursorPos();
void MoveCursor(point Position);
