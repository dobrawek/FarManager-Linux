#include "platform.headers.hpp"
#include "pathmix.hpp"
#include "string_utils.hpp"

#include <locale>

string_view PointToName(string_view Path)
{
	const auto Slash = Path.rfind(L'/');
	return Slash == Path.npos? Path : Path.substr(Slash + 1);
}

wchar_t upper(wchar_t Char)
{
	static const std::locale Locale("C.UTF-8");
	return std::toupper(Char, Locale);
}

bool equal_icase(wchar_t First, wchar_t Second)
{
	return First == Second || upper(First) == upper(Second);
}
