#pragma once

#include <posix/mac_stat.hpp>

// The same time base and attributes as in far/platform.fs.cpp.
#ifdef __APPLE__
static FILETIME file_time(timespec const& Time)
#else
static FILETIME file_time(statx_timestamp const& Time)
#endif
{
	constexpr int64_t Epoch = 11644473600;
	if (Time.tv_sec < -Epoch)
		return {};

	const auto Value = (static_cast<uint64_t>(Time.tv_sec) + Epoch) * 10000000 + Time.tv_nsec / 100;
	return { static_cast<DWORD>(Value), static_cast<DWORD>(Value >> 32) };
}

struct directory_list: OwnPanelInfo
{
	directory_list(): OwnPanelInfo{} {}

	bool read_directory(const wchar_t* const Directory)
	{
		Path = Directory;
		CurDir = Path.data();
		const auto Descriptor = open(posix::to_native(Path).c_str(), O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW);
		if (Descriptor < 0)
			return false;

		const auto Close = [](DIR* const Stream){ closedir(Stream); };
		const std::unique_ptr<DIR, decltype(Close)> Stream(fdopendir(Descriptor), Close);
		if (!Stream)
		{
			close(Descriptor);
			return false;
		}

		for (;;)
		{
			errno = 0;
			const auto Entry = readdir(Stream.get());
			if (!Entry)
			{
				if (errno)
					return false;
				break;
			}

			const std::string_view Name = Entry->d_name;
			if (Name == "." || Name == ".." || (Name.front() == '.' && !Opt.ProcessHidden))
				continue;

			bool Shown = false;
			if (CheckForEsc(Shown))
				return false;

#ifdef __APPLE__
			posix::mac_file_status Status;
			if (posix::mac_read_status(Descriptor, Entry->d_name, Status))
#else
			struct statx Status;
			if (statx(Descriptor, Entry->d_name, AT_SYMLINK_NOFOLLOW, STATX_BASIC_STATS | STATX_BTIME, &Status))
#endif
				return false;

			auto& Item = Items.emplace_back();
			Item.FileName = Names.emplace_back(posix::from_native(Name)).c_str();
			Item.AlternateFileName = L"";
#ifndef __APPLE__
			if (Status.stx_mask & STATX_BTIME)
#endif
				Item.CreationTime = file_time(Status.stx_btime);
			Item.LastWriteTime = file_time(Status.stx_mtime);
			Item.LastAccessTime = file_time(Status.stx_atime);
			Item.ChangeTime = file_time(Status.stx_ctime);
			if (S_ISDIR(Status.stx_mode))
				Item.FileAttributes |= FILE_ATTRIBUTE_DIRECTORY;
			else if (S_ISREG(Status.stx_mode))
			{
				Item.FileSize = Status.stx_size;
				Item.AllocationSize = Status.stx_blocks * 512;
			}
			else if (S_ISLNK(Status.stx_mode))
			{
				Item.FileAttributes |= FILE_ATTRIBUTE_REPARSE_POINT;
				struct stat Target;
				if (!fstatat(Descriptor, Entry->d_name, &Target, 0) && S_ISDIR(Target.st_mode))
					Item.FileAttributes |= FILE_ATTRIBUTE_DIRECTORY;
			}
			else
				Item.FileAttributes |= FILE_ATTRIBUTE_DEVICE;

			if (Name.front() == '.')
				Item.FileAttributes |= FILE_ATTRIBUTE_HIDDEN;
			if (!S_ISLNK(Status.stx_mode) && !(Status.stx_mode & (S_IWUSR | S_IWGRP | S_IWOTH)))
				Item.FileAttributes |= FILE_ATTRIBUTE_READONLY;
			if (!Item.FileAttributes)
				Item.FileAttributes = FILE_ATTRIBUTE_NORMAL;
		}

		PanelItems = Items.data();
		ItemsNumber = Items.size();
		return true;
	}

private:
	std::wstring Path;
	std::deque<std::wstring> Names;
	std::vector<PluginPanelItem> Items;
};

static bool compare_link_targets(const wchar_t* const Left, const wchar_t* const Right)
{
	const auto read_target = [](const wchar_t* const Name)
	{
		const auto Path = posix::to_native(Name);
		for (std::string Buffer(256, '\0');; Buffer.resize(Buffer.size() * 2))
		{
			const auto Size = readlink(Path.c_str(), Buffer.data(), Buffer.size());
			if (Size < 0)
			{
				bOpenFail = true;
				return std::string{};
			}
			if (static_cast<size_t>(Size) < Buffer.size())
			{
				Buffer.resize(Size);
				return Buffer;
			}
		}
	};

	const auto Target = read_target(Left);
	return !Target.empty() && Target == read_target(Right);
}
