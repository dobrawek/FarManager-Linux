#include "testing.hpp"
#include "namelist.hpp"
#include "platform.fs.hpp"
#include "processname.hpp"
#include "common/utility.hpp"
#include "common/2d/matrix.hpp"
#include "common/2d/rectangle.hpp"

TEST_CASE("Screen geometry")
{
	const rectangle Screen{ 0, 0, 79, 24 };
	matrix<wchar_t> Buffer(Screen.height(), Screen.width());
	REQUIRE(Buffer.size() == 2000);
	REQUIRE(Screen.contains({ 79, 24 }));
	REQUIRE_FALSE(Screen.contains({ 80, 24 }));
	Buffer[24][79] = L'┘';
	REQUIRE(Buffer.data()[1999] == L'┘');
}

TEST_CASE("POSIX names and masks")
{
	REQUIRE(CmpName(L"Ż*.TXT", L"/tmp/żółć.txt"));
	REQUIRE(CmpName(L"a\\b", L"/tmp/a\\b"));
	REQUIRE_FALSE(CmpName(L"*.*", L"README", false, false));
	REQUIRE(ConvertWildcards(L"/tmp/plik.txt", L"*.bak") == L"/tmp/plik.bak");
}

TEST_CASE("NamesList navigation")
{
	NamesList List;
	List.AddName(L"żółć");
	List.AddName(L"drugi");
	REQUIRE(List.SetCurName(L"żółć"));
	REQUIRE_FALSE(List.GetPrevName());
	REQUIRE(List.GetNextName() == L"drugi"sv);
	REQUIRE_FALSE(List.GetNextName());
	REQUIRE(List.GetPrevName() == L"żółć"sv);
}


TEST_CASE("POSIX directory enumeration")
{
	const os::fs::enum_files Files(L"bin/src/processname.cpp");
	for (int Pass = 0; Pass < 2; ++Pass)
	{
		auto Item = Files.begin();
		REQUIRE(Item != Files.end());
		REQUIRE(Item->FileName == L"processname.cpp");
		REQUIRE(Item->FileSize > 0);
		REQUIRE(Item->Attributes == FILE_ATTRIBUTE_REPARSE_POINT);
		REQUIRE(++Item == Files.end());
	}
	const os::fs::enum_files Directories(L"bin/src");
	REQUIRE_FALSE(Directories.empty());
	REQUIRE(Directories.begin()->Attributes & FILE_ATTRIBUTE_DIRECTORY);
	const os::fs::enum_files Links(L"bin/src/processname.cpp", false);
	REQUIRE_FALSE(Links.empty());
	REQUIRE(Links.begin()->FileSize == 0);
}
