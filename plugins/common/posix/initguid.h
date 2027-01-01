// No include guards by design: as in Windows, this file turns DEFINE_GUID from a declaration into a definition.

#include <windows.h>

#undef DEFINE_GUID
#define DEFINE_GUID(Name, l, w1, w2, b1, b2, b3, b4, b5, b6, b7, b8) \
	extern "C" const GUID Name; \
	const GUID Name{ l, w1, w2, { b1, b2, b3, b4, b5, b6, b7, b8 } }
