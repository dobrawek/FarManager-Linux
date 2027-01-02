#ifndef PLUGIN_TEST_HOST_HPP_0C2C5B0E_6C0E_4B51_9C0B_6A5B0E0C7D34
#define PLUGIN_TEST_HOST_HPP_0C2C5B0E_6C0E_4B51_9C0B_6A5B0E0C7D34
#pragma once

/*
A minimal host for the functional tests of natively built plugins, see posix_test.cpp in their directories.

It loads the real library and provides only those API functions that the tested plugins use, so any other call crashes the test.
This is a test double, not a part of Far: everything here follows the behaviour of far/plugapi.cpp on Linux, but it is not that code.
*/

#include <plugin.hpp>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#include <dlfcn.h>
#include <unistd.h>
#include <locale.h>
#include <wctype.h>

#include "native_name.hpp"

namespace host
{
	inline int Failures;

	inline void check(bool const Condition, const char* const Expression, int const Line)
	{
		if (Condition)
			return;

		std::fprintf(stderr, "line %d: %s\n", Line, Expression);
		++Failures;
	}

	#define CHECK(...) host::check(static_cast<bool>(__VA_ARGS__), #__VA_ARGS__, __LINE__)

	// Files

	// A new directory in the given one, removed at the end
	class temp_directory
	{
	public:
		explicit temp_directory(const char* const Parent)
		{
			auto Template = std::filesystem::absolute(Parent).lexically_normal().native() + "/test_XXXXXX";
			if (!mkdtemp(Template.data()))
			{
				std::perror(Template.c_str());
				std::exit(1);
			}
			Path = Template;
		}

		~temp_directory()
		{
			std::error_code Error;
			std::filesystem::remove_all(Path, Error);
		}

		temp_directory(const temp_directory&) = delete;
		temp_directory& operator=(const temp_directory&) = delete;

		std::string Path;
	};

	// Returns false if the file system rejects the name because it is not UTF-8, e.g. ZFS with utf8only=on.
	// All other errors are fatal.
	inline bool write_file(std::string const& Name, std::string const& Data)
	{
		const auto File = std::fopen(Name.c_str(), "wbxe");
		#ifdef __APPLE__
		// APFS reports EPERM for names containing invalid UTF-8 bytes.
		if (!File && errno == EPERM && std::ranges::any_of(posix::from_native(Name),
			[](wchar_t Code){ return Code >= 0xdc80 && Code <= 0xdcff; }))
			return false;
#endif
		if (!File && errno == EILSEQ)
			return false;

		if (!File || std::fwrite(Data.data(), 1, Data.size(), File) != Data.size() || std::fclose(File))
		{
			std::perror(Name.c_str());
			std::exit(1);
		}

		return true;
	}

	inline std::string read_file(std::string const& Name)
	{
		std::ifstream Stream(Name, std::ios::binary);
		return { std::istreambuf_iterator(Stream), {} };
	}

	// Strings

	inline locale_t ctype()
	{
		static const auto Locale = newlocale(LC_CTYPE_MASK, "C.UTF-8", {});
		if (!Locale)
		{
			std::perror("C.UTF-8");
			std::exit(1);
		}
		return Locale;
	}

	inline wchar_t WINAPI upper(wchar_t const Ch) { return towupper_l(Ch, ctype()); }
	inline wchar_t WINAPI lower(wchar_t const Ch) { return towlower_l(Ch, ctype()); }
	inline int WINAPI is_upper(wchar_t const Ch) { return iswupper_l(Ch, ctype()) != 0; }
	inline int WINAPI is_lower(wchar_t const Ch) { return iswlower_l(Ch, ctype()) != 0; }
	inline int WINAPI is_alpha(wchar_t const Ch) { return iswalpha_l(Ch, ctype()) != 0; }

	inline void WINAPI str_upper(wchar_t* Str) { for (; *Str; ++Str) *Str = upper(*Str); }
	inline void WINAPI str_lower(wchar_t* Str) { for (; *Str; ++Str) *Str = lower(*Str); }

	inline int WINAPI compare_n(const wchar_t* const Str1, const wchar_t* const Str2, intptr_t const Size)
	{
		return wcsncasecmp_l(Str1, Str2, Size, ctype());
	}

	inline wchar_t* WINAPI trim(wchar_t* const Str)
	{
		std::wstring Value = Str;
		Value.erase(0, std::min(Value.find_first_not_of(L" \t"), Value.size()));
		Value.erase(Value.find_last_not_of(L" \t") + 1);
		return std::wcscpy(Str, Value.c_str());
	}

	inline const wchar_t* WINAPI point_to_name(const wchar_t* const Path)
	{
		const auto Slash = std::wcsrchr(Path, L'/');
		return Slash? Slash + 1 : Path;
	}

	inline BOOL WINAPI add_end_slash(wchar_t* const Path)
	{
		const auto Size = std::wcslen(Path);
		if (!Size || Path[Size - 1] != L'/')
			std::wcscpy(Path + Size, L"/");
		return TRUE;
	}

	inline size_t copy_string(std::wstring const& Str, wchar_t* const Dest, size_t const Size)
	{
		if (Dest && Size)
			lstrcpynW(Dest, Str.c_str(), static_cast<int>(Size));
		return Str.size() + 1;
	}

	// Settings

	inline std::map<std::wstring, unsigned long long> Numbers;
	inline std::map<std::wstring, std::wstring> Strings;
	inline int OpenSettings;

	inline intptr_t WINAPI settings_control(HANDLE, FAR_SETTINGS_CONTROL_COMMANDS const Command, intptr_t, void* const Param)
	{
		switch (Command)
		{
		case SCTL_CREATE:
			++OpenSettings;
			static_cast<FarSettingsCreate*>(Param)->Handle = &OpenSettings;
			return TRUE;

		case SCTL_FREE:
			--OpenSettings;
			return TRUE;

		case SCTL_GET:
			{
				auto& Item = *static_cast<FarSettingsItem*>(Param);
				if (Item.Type == FST_QWORD)
				{
					const auto Iterator = Numbers.find(Item.Name);
					if (Iterator == Numbers.cend())
						return FALSE;
					Item.Number = Iterator->second;
					return TRUE;
				}

				const auto Iterator = Strings.find(Item.Name);
				if (Iterator == Strings.cend())
					return FALSE;
				Item.String = Iterator->second.c_str();
				return TRUE;
			}

		case SCTL_SET:
			{
				const auto& Item = *static_cast<const FarSettingsItem*>(Param);
				if (Item.Type == FST_QWORD)
					Numbers[Item.Name] = Item.Number;
				else
					Strings[Item.Name] = Item.String;
				return TRUE;
			}

		default:
			return FALSE;
		}
	}

	// Messages

	inline const wchar_t* WINAPI get_msg(const UUID*, intptr_t const Id)
	{
		static std::map<intptr_t, std::wstring> Messages;
		return Messages.try_emplace(Id, L"Message" + std::to_wstring(Id)).first->second.c_str();
	}

	// The plugin

	class plugin
	{
	public:
		explicit plugin(const char* const Name):
			m_Module(dlopen(Name, RTLD_NOW | RTLD_LOCAL))
		{
			if (!m_Module)
			{
				std::fprintf(stderr, "%s\n", dlerror());
				std::exit(1);
			}
		}

		~plugin()
		{
			dlclose(m_Module);
		}

		plugin(const plugin&) = delete;
		plugin& operator=(const plugin&) = delete;

		template<typename function_type>
		function_type* get(function_type*, const char* const Name) const
		{
			const auto Function = dlsym(m_Module, Name);
			if (!Function)
			{
				std::fprintf(stderr, "%s\n", dlerror());
				std::exit(1);
			}
			return reinterpret_cast<function_type*>(Function);
		}

		#define PLUGIN_FUNCTION(Plugin, Name) (Plugin).get(static_cast<decltype(&Name)>(nullptr), #Name)

	private:
		void* m_Module;
	};
}

#endif // PLUGIN_TEST_HOST_HPP_0C2C5B0E_6C0E_4B51_9C0B_6A5B0E0C7D34
