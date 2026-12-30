#pragma once

#include <filesystem>
#include <utility>
#include "common/enumerator.hpp"
#include "platform.headers.hpp"

inline constexpr DWORD FILE_ATTRIBUTE_DIRECTORY = 0x10;
inline constexpr DWORD FILE_ATTRIBUTE_REPARSE_POINT = 0x400;

namespace os::fs
{
	struct find_data
	{
		string FileName;
		unsigned long long FileSize{};
		DWORD Attributes{};
	};

	class enum_files: public enumerator<enum_files, find_data>
	{
		IMPLEMENTS_ENUMERATOR(enum_files);

	public:
		explicit enum_files(string_view Object, bool ScanSymlink = true);
		size_t skipped() const { return Skipped; }

	private:
		bool get(bool Reset, find_data& Value) const;

		std::filesystem::path Directory;
		string Mask;
		bool Follow;
		mutable std::filesystem::directory_iterator Current;
		mutable size_t Skipped{};
	};

	std::optional<string> decode(const char* Text);
	std::filesystem::path native_path(string_view Text);
}
