#include "testing.hpp"
#include "namelist.hpp"
#include "platform.fs.hpp"
#include "processname.hpp"
#include "common/utility.hpp"
#include "common/2d/matrix.hpp"
#include "common/2d/rectangle.hpp"

#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <string>
#include <system_error>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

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

namespace
{
	void check_metadata(const os::fs::find_data& Item, const struct stat& Info)
	{
		REQUIRE(Item.FileId == Info.st_ino);
		REQUIRE(Item.AllocationSizeRaw == static_cast<unsigned long long>(Info.st_blocks) * 512);
		const auto Time = Item.LastWriteTime.time_since_epoch();
		const auto Seconds = std::chrono::floor<std::chrono::seconds>(Time);
		REQUIRE(Seconds.count() == Info.st_mtim.tv_sec);
		REQUIRE((Time - Seconds).count() == Info.st_mtim.tv_nsec);
	}
}

TEST_CASE("POSIX time conversion")
{
	using std::chrono::nanoseconds;
	using seconds_limits = std::numeric_limits<time_t>;
	const auto Convert = [](time_t Seconds, long Nanoseconds)
	{
		return os::fs::to_sys_time({ Seconds, Nanoseconds }).time_since_epoch().count();
	};

	REQUIRE(Convert(0, 0) == 0);
	REQUIRE(Convert(1700000000, 123456789) == 1700000000123456789);
	REQUIRE(Convert(-2, 987654321) == -1012345679);
	// The exact bounds and one past them
	REQUIRE(Convert(9223372036, 854775807) == nanoseconds::max().count());
	REQUIRE(Convert(9223372036, 854775808) == nanoseconds::max().count());
	REQUIRE(Convert(-9223372037, 145224192) == nanoseconds::min().count());
	REQUIRE(Convert(-9223372037, 145224191) == nanoseconds::min().count());
	REQUIRE(Convert(seconds_limits::max(), 999999999) == nanoseconds::max().count());
	REQUIRE(Convert(seconds_limits::min(), 0) == nanoseconds::min().count());
}

TEST_CASE("POSIX file metadata")
{
	struct temp_directory
	{
		std::filesystem::path Path;

		temp_directory()
		{
			std::string Template = "bin/metadata-test.XXXXXX";
			if (!mkdtemp(Template.data()))
				throw std::system_error(errno, std::generic_category(), "mkdtemp");
			Path = Template;
		}

		~temp_directory()
		{
			std::error_code Error;
			std::filesystem::remove_all(Path, Error);
		}
	}
	const Directory;

	const auto File = Directory.Path / "file";
	const auto Link = Directory.Path / "link";
	const auto Broken = Directory.Path / "broken";

	const auto Handle = open(File.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
	REQUIRE(Handle != -1);
	const std::string Data(10000, 'x');
	const auto Written = write(Handle, Data.data(), Data.size());
	// Flush, so that delayed allocation doesn't change st_blocks under us.
	const auto Synced = fsync(Handle);
	close(Handle);
	REQUIRE(Written == 10000);
	REQUIRE(Synced == 0);

	std::filesystem::create_symlink("file", Link);
	std::filesystem::create_symlink("missing", Broken);

	// Distinct times, including one before the epoch.
	const timespec FileTimes[]{ { 1700000000, 123456789 }, { 1700000000, 123456789 } };
	const timespec LinkTimes[]{ { -2, 987654321 }, { -2, 987654321 } };
	REQUIRE(utimensat(AT_FDCWD, File.c_str(), FileTimes, 0) == 0);
	REQUIRE(utimensat(AT_FDCWD, Link.c_str(), LinkTimes, AT_SYMLINK_NOFOLLOW) == 0);

	struct stat FileInfo{}, LinkInfo{}, BrokenInfo{};
	REQUIRE(stat(File.c_str(), &FileInfo) == 0);
	REQUIRE(lstat(Link.c_str(), &LinkInfo) == 0);
	REQUIRE(lstat(Broken.c_str(), &BrokenInfo) == 0);
	REQUIRE(FileInfo.st_ino != LinkInfo.st_ino);

	const auto Find = [](const std::filesystem::path& Path, bool ScanSymlink)
	{
		const os::fs::enum_files Files(os::fs::decode(Path.c_str()).value(), ScanSymlink);
		const auto Item = Files.begin();
		REQUIRE(Item != Files.end());
		return *Item;
	};

	check_metadata(Find(File, true), FileInfo);
	check_metadata(Find(File, false), FileInfo);
	check_metadata(Find(Link, true), FileInfo);
	check_metadata(Find(Link, false), LinkInfo);
	// A broken link falls back to its own metadata.
	check_metadata(Find(Broken, true), BrokenInfo);
}
