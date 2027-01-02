#pragma once

// Optional, best-effort IPC to the parent Far.app. Never creates directories.
#include "encoding.hpp"
#include <cerrno>
#include <cstdlib>
#include <cstdio>
#include <fcntl.h>
#include <limits.h>
#include <sys/stat.h>
#include <unistd.h>

namespace macos_session
{
class descriptor
{
public:
	explicit descriptor(int Value = -1) noexcept: value(Value) {}
	~descriptor() { if (value >= 0) ::close(value); }
	descriptor(const descriptor&) = delete;
	descriptor& operator=(const descriptor&) = delete;
	int value;
};

inline bool private_directory(int Fd) noexcept
{
	struct stat Info{};
	return !::fstat(Fd, &Info) && S_ISDIR(Info.st_mode) &&
		Info.st_uid == ::getuid() && !(Info.st_mode & 0077);
}

// Walk every component, including ancestors, without following symlinks.
inline int open_directory(std::string_view Path)
{
	if (Path.empty() || Path.front() != '/') return -1;
	descriptor Dir(::open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
	Path.remove_prefix(1);
	while (!Path.empty() && Dir.value >= 0)
	{
		const auto Slash = Path.find('/');
		const auto Component = Path.substr(0, Slash);
		if (Component.empty() || Component == "." || Component == "..") return -1;
		const std::string Name(Component);
		const auto Next = ::openat(Dir.value, Name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		::close(Dir.value);
		Dir.value = Next;
		if (Slash == Path.npos) break;
		Path.remove_prefix(Slash + 1);
	}
	const auto Result = Dir.value;
	Dir.value = -1;
	return Result;
}

inline int destination(const char* File)
{
	std::string Path(File);
	constexpr std::string_view Suffix = "/labels.tsv";
	if (Path.size() >= PATH_MAX || !Path.ends_with(Suffix)) return -1;
	Path.resize(Path.size() - Suffix.size());
	// These are system temp roots, not arbitrary directories supplied in TMPDIR.
	char UserTemp[PATH_MAX]{};
	const auto Length = ::confstr(_CS_DARWIN_USER_TEMP_DIR, UserTemp, sizeof UserTemp);
	if (!Length || Length > sizeof UserTemp) UserTemp[0] = 0;
	const char* Roots[] = { "/tmp", "/private/tmp", UserTemp };
	for (const char* Root: Roots)
	{
		std::string Prefix(Root);
		while (!Prefix.empty() && Prefix.back() == '/') Prefix.pop_back();
		if (Prefix.empty()) continue;
		char Canonical[PATH_MAX]{};
		if (!::realpath(Prefix.c_str(), Canonical)) continue;
		// Resolve only the OS temp root (e.g. /tmp -> /private/tmp).
		// The parent-created directory and its descendants must not be links.
		for (const std::string_view Base: { std::string_view(Prefix), std::string_view(Canonical) })
		{
			if (Path.size() <= Base.size() || !Path.starts_with(Base) || Path[Base.size()] != '/') continue;
			descriptor Dir(open_directory(std::string(Canonical) + Path.substr(Base.size())));
			if (Dir.value < 0 || !private_directory(Dir.value)) return -1;
			const auto Result = Dir.value;
			Dir.value = -1;
			return Result;
		}
	}
	return -1;
}

inline void store(int Dir, const char* File, std::string Data, std::string& previous)
{
	if (Data == previous || !private_directory(Dir)) return;
	struct stat Info{};
	if (!::fstatat(Dir, File, &Info, AT_SYMLINK_NOFOLLOW))
	{
		if (!S_ISREG(Info.st_mode) || Info.st_uid != ::getuid() || Info.st_nlink != 1 || (Info.st_mode & 0077)) return;
	}
	else if (errno != ENOENT) return;
	char Name[64];
	std::snprintf(Name, sizeof Name, ".snapshot.%08x%08x.tmp", ::arc4random(), ::arc4random());
	descriptor Tmp(::openat(Dir, Name, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
	if (Tmp.value < 0) return;
	bool Ok = true;
	for (size_t Offset = 0; Offset < Data.size();)
	{
		const auto Count = ::write(Tmp.value, Data.data() + Offset, Data.size() - Offset);
		if (Count < 0 && errno == EINTR) continue;
		if (Count <= 0) { Ok = false; break; }
		Offset += static_cast<size_t>(Count);
	}
	if (::close(Tmp.value)) Ok = false;
	Tmp.value = -1;
	if (Ok && private_directory(Dir) && !::renameat(Dir, Name, Dir, File))
		previous.swap(Data); // Deduplicate only successfully published bytes.
	else
		::unlinkat(Dir, Name, 0);
}
}
