#include "platform.fs.hpp"
#include "processname.hpp"

#include <algorithm>
#include <cstring>
#include <cwchar>
#include <sys/stat.h>

namespace os::fs
{
	std::optional<string> decode(const char* Text)
	{
		std::mbstate_t State{};
		string Result(std::strlen(Text) + 1, L'\0');
		const auto Size = std::mbsrtowcs(Result.data(), &Text, Result.size(), &State);
		if (Size == static_cast<size_t>(-1))
			return {};
		Result.resize(Size);
		return Result;
	}

	std::filesystem::path native_path(string_view Text)
	{
		return std::filesystem::path(std::u32string(Text.begin(), Text.end()));
	}

	std::chrono::sys_time<std::chrono::nanoseconds> to_sys_time(const timespec& Time)
	{
		using std::chrono::nanoseconds;
		const auto Count = std::clamp<__int128>(
			static_cast<__int128>(Time.tv_sec) * 1'000'000'000 + Time.tv_nsec,
			nanoseconds::min().count(),
			nanoseconds::max().count());
		return std::chrono::sys_time<nanoseconds>(nanoseconds(static_cast<nanoseconds::rep>(Count)));
	}

	enum_files::enum_files(string_view Object, bool ScanSymlink):
		Follow(ScanSymlink)
	{
		const auto Slash = Object.rfind(L'/');
		Directory = Slash == Object.npos? "." : native_path(Object.substr(0, Slash + 1));
		Mask = Slash == Object.npos? Object : Object.substr(Slash + 1);
	}

	bool enum_files::get(bool Reset, find_data& Value) const
	{
		if (Reset)
		{
			Current = std::filesystem::directory_iterator(Directory);
			Skipped = 0;
		}

		while (Current != std::filesystem::directory_iterator{})
		{
			const auto Path = Current->path();
			++Current;
			const auto Name = decode(Path.filename().c_str());
			if (!Name)
			{
				++Skipped;
				continue;
			}
			if (!CmpName(Mask, *Name, false, false))
				continue;

			struct stat Info{};
			if (lstat(Path.c_str(), &Info))
			{
				++Skipped;
				continue;
			}
			const bool Link = S_ISLNK(Info.st_mode);
			if (Link && Follow)
			{
				struct stat Target{};
				if (!stat(Path.c_str(), &Target))
					Info = Target;
			}

			Value.FileName = *Name;
			Value.Attributes = Link? FILE_ATTRIBUTE_REPARSE_POINT : 0;
			if (S_ISDIR(Info.st_mode))
				Value.Attributes |= FILE_ATTRIBUTE_DIRECTORY;
			Value.FileSize = S_ISREG(Info.st_mode)? Info.st_size : 0;
			// st_blocks is in 512-byte units, regardless of st_blksize.
			Value.AllocationSizeRaw = static_cast<unsigned long long>(Info.st_blocks) * 512;
			Value.FileId = Info.st_ino;
			Value.LastWriteTime = to_sys_time(Info.st_mtim);
			return true;
		}
		return false;
	}
}
