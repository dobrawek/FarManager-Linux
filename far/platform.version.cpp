/*
platform.version.cpp

*/
/*
Copyright © 2020 Far Group
All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions
are met:
1. Redistributions of source code must retain the above copyright
   notice, this list of conditions and the following disclaimer.
2. Redistributions in binary form must reproduce the above copyright
   notice, this list of conditions and the following disclaimer in the
   documentation and/or other materials provided with the distribution.
3. The name of the authors may not be used to endorse or promote products
   derived from this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS OR
IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY DIRECT, INDIRECT,
INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT
NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF
THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
*/

// BUGBUG
#include "platform.headers.hpp"

// Self:
#include "platform.version.hpp"

// Internal:
#ifdef _WIN32
#include "log.hpp"
#endif

// Platform:
#ifdef _WIN32
#include "platform.imports.hpp"
#include "platform.reg.hpp"
#else
#include "platform.hpp"
#include "platform.fs.hpp"
#endif

// Common:
#include "common.hpp"
#include "common/string_utils.hpp"

// External:
#include "format.hpp"

#ifndef _WIN32
#include <fstream>

#include <sys/utsname.h>
#ifdef __APPLE__
#include <sys/sysctl.h>
#endif
#endif

//----------------------------------------------------------------------------

namespace os::version
{
#ifdef _WIN32
	template<class T>
	static auto get_value(std::vector<std::byte> const& Data, const string_view SubBlock)
	{
		unsigned Length;
		T* Result;
		return VerQueryValue(Data.data(), null_terminated(SubBlock).c_str(), std::bit_cast<void**>(&Result), &Length) && Length? Result : nullptr;
	}

	bool file_version::read(string_view const Filename)
	{
		null_terminated const c_Name(Filename);

		const auto Size = GetFileVersionInfoSize(c_Name.c_str(), nullptr);
		if (!Size)
			return false;

		m_Buffer.resize(Size);

		if (!GetFileVersionInfo(c_Name.c_str(), 0, Size, m_Buffer.data()))
			return false;

		const auto Translation = get_value<DWORD>(m_Buffer, L"\\VarFileInfo\\Translation"sv);
		if (!Translation)
			return false;

		m_BlockPath = far::format(
			L"\\StringFileInfo\\{:04X}{:04X}\\"sv,
			extract_integer<WORD, 0>(*Translation),
			extract_integer<WORD, 1>(*Translation)
		);

		return true;
	}

	wchar_t const* file_version::get_string(string_view const Value) const
	{
		return get_value<wchar_t>(m_Buffer, m_BlockPath + Value);
	}

	VS_FIXEDFILEINFO const* file_version::get_fixed_info() const
	{
		return get_value<VS_FIXEDFILEINFO>(m_Buffer, L"\\"sv);
	}

	string file_version::version() const
	{
		if (const auto Str = get_string(L"FileVersion"sv))
			return string(Str);

		const auto FixedInfo = get_fixed_info();
		if (!FixedInfo)
			return {};

		return far::format(L"{}.{}.{}.{}"sv,
			extract_integer<WORD, 1>(FixedInfo->dwFileVersionMS),
			extract_integer<WORD, 0>(FixedInfo->dwFileVersionMS),
			extract_integer<WORD, 1>(FixedInfo->dwFileVersionLS),
			extract_integer<WORD, 0>(FixedInfo->dwFileVersionLS)
		);
	}

	string_view file_version::description() const
	{
		return NullToEmpty(get_string(L"FileDescription"sv));
	}


	template<DWORD... Components>
	static unsigned long long condition_mask(DWORD const Operation)
	{
		return (... | VerSetConditionMask(0, Components, Operation));
	}

	bool is_win10_build_or_later(DWORD const Build)
	{
		OSVERSIONINFOEXW osvi
		{
			sizeof(osvi),
			extract_integer<BYTE, 1>(_WIN32_WINNT_WIN10),
			extract_integer<BYTE, 0>(_WIN32_WINNT_WIN10),
			Build
		};

		const auto ConditionMask = condition_mask<
			VER_MAJORVERSION,
			VER_MINORVERSION,
			VER_BUILDNUMBER
		>(VER_GREATER_EQUAL);

		return VerifyVersionInfo(
			&osvi,
			VER_MAJORVERSION |
			VER_MINORVERSION |
			VER_BUILDNUMBER,
			ConditionMask) != FALSE;
	}

	bool is_win10_1607_or_later()
	{
		static const auto Result = is_win10_build_or_later(14393);
		return Result;
	}

	bool is_win10_1703_or_later()
	{
		static const auto Result = is_win10_build_or_later(15063);
		return Result;
	}

	string get_file_version(string_view const Name)
	{
		file_version Version;
		if (!Version.read(Name))
			return last_error().Win32ErrorStr();

		if (auto Str = Version.version(); !Str.empty())
			return Str;

		return last_error().Win32ErrorStr();
	}

	static auto get_os_version(bool const ResistCompatibility)
	{
		OSVERSIONINFOEX Info{ sizeof(Info) };

		const auto InfoPtr = std::bit_cast<OSVERSIONINFO*>(&Info);

		// Reliable method
		if (imports.RtlGetVersion && NT_SUCCESS(imports.RtlGetVersion(InfoPtr)))
		{
			if (!ResistCompatibility)
				return Info;
		}

WARNING_PUSH()
WARNING_DISABLE_MSC(4996) // 'GetVersionExW': was declared deprecated. So helpful. :(
WARNING_DISABLE_CLANG("-Wdeprecated-declarations")
		// Unreliable unless the executable is manifested for this or newer OS version.
		// But at least it fills in the missing wSuiteMask and wProductType fields, not available from the PEB.
		(void)GetVersionEx(InfoPtr);
		// Continue to PEB to correctly fill Major, Minor etc.
WARNING_POP()

		struct peb_version
		{
			ULONG OSMajorVersion;
			ULONG OSMinorVersion;
			USHORT OSBuildNumber;
			USHORT OSCSDVersion;
			ULONG OSPlatformId;
		};

		const auto VersionOffset =
#ifdef _WIN64
			0x0118
#else
			0xA4
#endif
		;

WARNING_PUSH()
WARNING_DISABLE_GCC("-Warray-bounds")
		const auto Teb = NtCurrentTeb();
WARNING_POP()

		const auto& PebVersion = view_as<peb_version>(Teb->ProcessEnvironmentBlock, VersionOffset);

		Info.dwMajorVersion = PebVersion.OSMajorVersion;
		Info.dwMinorVersion = PebVersion.OSMinorVersion;
		Info.dwBuildNumber = PebVersion.OSBuildNumber;
		Info.dwPlatformId = PebVersion.OSPlatformId;
		Info.wServicePackMajor = extract_integer<uint8_t, 1>(PebVersion.OSCSDVersion);
		Info.wServicePackMinor = extract_integer<uint8_t, 0>(PebVersion.OSCSDVersion);

		return Info;
	}

	static auto windows_platform(int const PlatformId)
	{
		switch (PlatformId)
		{
		case VER_PLATFORM_WIN32_NT:
			return L"Windows NT"s;
		default:
			return far::format(L"Unknown ({})"sv, PlatformId);
		}
	}

	static auto windows_product_type(int const ProductType)
	{
		switch (ProductType)
		{
		case VER_NT_WORKSTATION:
			return L"Workstation"s;
		case VER_NT_DOMAIN_CONTROLLER:
			return L"Domain Controller"s;
		case VER_NT_SERVER:
			return L"Server"s;
		default:
			return far::format(L"Unknown ({})"sv, ProductType);
		}
	}

	static auto windows_service_pack(OSVERSIONINFOEX const& Info)
	{
		if (*Info.szCSDVersion)
			return far::format(L" {} ({}.{})"sv, Info.szCSDVersion, Info.wServicePackMajor, Info.wServicePackMinor);

		if (Info.wServicePackMajor)
			return far::format(L" Service Pack {0} ({0}.{1})"sv, Info.wServicePackMajor, Info.wServicePackMinor);

		return L""s;
	}

	static string os_version_from_api(bool const ResistCompatibility)
	{
		const auto Info = get_os_version(ResistCompatibility);

		DWORD ProductType;
		if (!imports.GetProductInfo || !imports.GetProductInfo(-1, -1, -1, -1, &ProductType))
			ProductType = 0;

		return far::format(L"{} {} {}.{}.{}{}, 0x{:X}/0x{:X}"sv,
			windows_platform(Info.dwPlatformId),
			windows_product_type(Info.wProductType),
			Info.dwMajorVersion,
			Info.dwMinorVersion,
			Info.dwBuildNumber,
			windows_service_pack(Info),
			Info.wSuiteMask,
			ProductType
		);
	}

	// Mental OS - mental methods *facepalm*
	static string os_version_from_registry(bool const ResistCompatibility)
	{
		static const auto NativeKeyFlag = []
		{
			return
#ifndef _WIN64
				IsWow64Process()? KEY_WOW64_64KEY :
#endif
				0;
		}();

		try
		{
			// Extra '\' is to fool the compatibility mode
			const auto Key = reg::key::local_machine.open(far::format(L"SOFTWARE\\Microsoft\\Windows NT\\{}CurrentVersion"sv, ResistCompatibility ? L"\\" : L""), KEY_QUERY_VALUE | NativeKeyFlag);

			const auto ProductName = Key->get_string(L"ProductName"sv);
			const auto CurrentVersion = Key->get_string(L"CurrentVersion"sv);
			const auto DisplayVersion = Key->get_string(L"DisplayVersion"sv);
			const auto ReleaseId = Key->get_string(L"ReleaseId"sv);
			const auto CurrentBuild = Key->get_string(L"CurrentBuildNumber"sv);
			const auto CSDVersion = Key->get_string(L"CSDVersion"sv);
			const auto UBR = Key->get_dword(L"UBR"sv);

			return far::format(L" ({}, version {}, OS build {}{}{})"sv,
				ProductName? *ProductName : L"Unknown"sv,
				DisplayVersion? *DisplayVersion : ReleaseId? *ReleaseId : CurrentVersion? *CurrentVersion : L"Unknown"sv,
				CurrentBuild? *CurrentBuild : L"Unknown"sv,
				UBR? L"."sv : L": "sv,
				UBR? str(*UBR) : CSDVersion? *CSDVersion : L"Unknown"sv
			);

		}
		catch (std::exception const& e)
		{
			LOGERROR(L"{}"sv, e);
			return {};
		}
	}

	string os_version()
	{
		static const auto Version = []
		{
			const auto NaiveVersion = os_version_from_api(false) + os_version_from_registry(false);
			const auto ActualVersion = os_version_from_api(true) + os_version_from_registry(true);
			if (NaiveVersion == ActualVersion)
				return NaiveVersion;

			LOGWARNING(L"Compatibility mode detected"sv);

			return far::format(L"{} (compatibility mode, actual version is {})"sv, NaiveVersion, ActualVersion);
		}();

		return Version;
	}
#else
	// https://www.freedesktop.org/software/systemd/man/latest/os-release.html
	static std::string parse_pretty_name(std::istream& Stream)
	{
		constexpr auto Key = "PRETTY_NAME="sv;

		std::string Result;

		for (std::string Line; std::getline(Stream, Line); )
		{
			if (!Line.starts_with(Key))
				continue;

			// The last one wins, as in the shell
			Result.clear();

			std::string_view Value = Line;
			Value.remove_prefix(Key.size());

			const auto Quote = Value.starts_with('"') || Value.starts_with('\'')? Value.front() : '\0';
			if (Quote)
				Value.remove_prefix(1);

			for (size_t i = 0; i != Value.size() && Value[i] != Quote; ++i)
			{
				if (Value[i] == '\\' && Quote != '\'' && i + 1 != Value.size())
					++i;

				Result += Value[i];
			}
		}

		return Result;
	}

	static std::string distribution_name()
	{
#ifdef __APPLE__
		size_t Size{};
		if (sysctlbyname("kern.osproductversion", nullptr, &Size, nullptr, 0) || !Size)
			return "macOS";
		std::string Version(Size, '\0');
		if (sysctlbyname("kern.osproductversion", Version.data(), &Size, nullptr, 0))
			return "macOS";
		Version.resize(Size);
		if (Version.ends_with('\0')) Version.pop_back();
		return "macOS " + Version;
#else
		for (const auto i: { "/etc/os-release", "/usr/lib/os-release" })
		{
			if (std::ifstream Stream(i); Stream)
				return parse_pretty_name(Stream);
		}

		return {};
#endif
	}

	string os_version()
	{
		static const auto Version = []
		{
			utsname Info;
			if (uname(&Info) < 0)
				return last_error().to_string();

			// Without the host name
			auto Result = far::format(L"{} {} {} {}"sv,
				fs::from_native(Info.sysname),
				fs::from_native(Info.release),
				fs::from_native(Info.version),
				fs::from_native(Info.machine)
			);

			if (const auto Name = distribution_name(); !Name.empty())
				append(Result, L" ("sv, fs::from_native(Name), L')');

			return Result;
		}();

		return Version;
	}
#endif
}

#if defined ENABLE_TESTS && !defined _WIN32

#include "testing.hpp"

TEST_CASE("platform.version.posix")
{
	static const struct
	{
		std::string_view Src, Result;
	}
	Tests[]
	{
		{ ""sv, ""sv },
		{ "NAME=a\nVERSION=b"sv, ""sv },
		{ "PRETTY_NAME="sv, ""sv },
		{ "PRETTY_NAME=Arch\n"sv, "Arch"sv },
		{ "NAME=a\nPRETTY_NAME=\"Debian GNU/Linux\"\nID=b\n"sv, "Debian GNU/Linux"sv },
		{ "PRETTY_NAME='a\\b'"sv, "a\\b"sv },
		{ "PRETTY_NAME=\"a \\\"b\\\" \\$c\""sv, "a \"b\" $c"sv },
		{ "PRETTY_NAME=a\nPRETTY_NAME=b"sv, "b"sv },
		{ "PRETTY_NAME=\"unfinished\\"sv, "unfinished\\"sv },
	};

	for (const auto& i: Tests)
	{
		std::istringstream Stream{ std::string(i.Src) };
		REQUIRE(os::version::parse_pretty_name(Stream) == i.Result);
	}

	REQUIRE(os::version::os_version().starts_with(L"Linux "sv));
}

#endif
