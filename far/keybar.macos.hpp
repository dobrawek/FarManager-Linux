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

namespace macos_keybar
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

inline string caption(const string& Title, size_t Width)
{
	// Same pipe-part selection as DisplayObject; own the parts because the
	// quote-removing enumerator can reuse its storage between iterations.
	string Beginning, Ending;
	bool First = true;
	for (const auto Part: enum_tokens_with_quotes(Title, L"|"sv))
	{
		if (First) { Beginning = Part; First = false; continue; }
		if (Beginning.size() + Part.size() > Width) break;
		if (Part.size() > Ending.size()) Ending = Part;
	}
	auto Label = Beginning.empty()? Title : Beginning + Ending;
	for (auto& Ch: Label)
		if (Ch < 0x20 || (Ch >= 0x7f && Ch <= 0x9f) || Ch == 0x2028 || Ch == 0x2029) Ch = L' ';
	const auto Start = Label.find_first_not_of(L' ');
	if (Start == Label.npos) return {};
	Label = Label.substr(Start, Label.find_last_not_of(L' ') - Start + 1);
	return Label;
}

class publisher
{
public:
	publisher() noexcept
	{
		try
		{
			const auto File = std::getenv("FAR_TOUCHBAR_FILE");
			if (!File || !*File) return;
			dir.value = destination(File);
			if (dir.value < 0) return;
			widths.fill(12);
			// Optional common caption width for pipe-part selection, default 12.
			if (const auto Value = std::getenv("FAR_TOUCHBAR_WIDTH"))
			{
				char* End{};
				const auto Parsed = std::strtoul(Value, &End, 10);
				if (End != Value && !*End && Parsed >= 1 && Parsed <= 256) widths.fill(Parsed);
			}
			// Optional F1..F12 overrides: exactly 12 comma-separated widths.
			if (auto Value = std::getenv("FAR_TOUCHBAR_WIDTHS"))
			{
				auto ParsedWidths = widths;
				bool Valid = true;
				for (size_t Key = 0; Key != KEY_COUNT; ++Key)
				{
					char* End{};
					const auto Parsed = std::strtoul(Value, &End, 10);
					if (End == Value || Parsed < 1 || Parsed > 256 || *End != (Key + 1 == KEY_COUNT? '\0' : ','))
					{ Valid = false; break; }
					ParsedWidths[Key] = Parsed;
					if (Key + 1 != KEY_COUNT) Value = End + 1;
				}
				if (Valid) widths = ParsedWidths;
			}
		}
		catch (...) { /* Optional IPC must never affect Far's UI. */ }
	}

	void update(const KeyBar::keybar_item (&Items)[KBL_GROUP_COUNT][KEY_COUNT]) noexcept
	{
		if (dir.value < 0) return;
		try
		{
			constexpr keybar_group Rows[] = { KBL_MAIN, KBL_SHIFT, KBL_ALT, KBL_ALTSHIFT,
				KBL_CTRL, KBL_CTRLSHIFT, KBL_CTRLALT, KBL_CTRLALTSHIFT };
			static_assert(KBL_GROUP_COUNT == 8 && KEY_COUNT == 12);
			std::string Data;
			for (const auto Row: Rows)
				for (size_t Key = 0; Key != KEY_COUNT; ++Key)
				{
					Data += encoding::utf8::get_bytes(caption(Items[Row][Key].first, widths[Key]));
					Data += Key + 1 == KEY_COUNT? '\n' : '\t';
				}
			if (Data == previous || !private_directory(dir.value)) return;
			struct stat Info{};
			if (!::fstatat(dir.value, "labels.tsv", &Info, AT_SYMLINK_NOFOLLOW))
			{
				if (!S_ISREG(Info.st_mode) || Info.st_uid != ::getuid() || Info.st_nlink != 1 || (Info.st_mode & 0077)) return;
			}
			else if (errno != ENOENT) return;
			char Name[64];
			std::snprintf(Name, sizeof Name, ".labels.%08x%08x.tmp", ::arc4random(), ::arc4random());
			descriptor Tmp(::openat(dir.value, Name, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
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
			if (Ok && private_directory(dir.value) && !::renameat(dir.value, Name, dir.value, "labels.tsv"))
				previous.swap(Data); // Deduplicate only successfully published bytes.
			else
				::unlinkat(dir.value, Name, 0);
		}
		catch (...) { /* Includes allocation and encoding failures. */ }
	}

private:
	descriptor dir;
	std::array<size_t, KEY_COUNT> widths{};
	std::string previous;
};

inline void publish(const KeyBar::keybar_item (&Items)[KBL_GROUP_COUNT][KEY_COUNT]) noexcept
{
	// The unset-env CLI path does no allocation, serialization, or filesystem I/O.
	static publisher Publisher;
	Publisher.update(Items);
}
}
