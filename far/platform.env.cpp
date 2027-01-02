/*
platform.env.cpp

*/
/*
Copyright © 2017 Far Group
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
#include "platform.env.hpp"

// Internal:
#include "pathmix.hpp"
#include "strmix.hpp"

// Platform:
#include "platform.hpp"
#include "platform.fs.hpp"
#include "platform.security.hpp"

// Common:
#include "common/string_utils.hpp"

// External:
#ifdef __APPLE__
#include <crt_externs.h>
#endif

#ifndef _WIN32
#include <pwd.h>
#endif

//----------------------------------------------------------------------------

namespace os::env
{
#ifdef _WIN32
	provider::strings::strings():
		m_Data(GetEnvironmentStrings())
	{
	}

	provider::strings::~strings()
	{
		if (m_Data)
		{
			FreeEnvironmentStrings(m_Data);
		}
	}

	const wchar_t* provider::strings::data() const
	{
		return m_Data;
	}

	//-------------------------------------------------------------------------

	provider::block::block()
	{
		if (const auto TokenHandle = security::open_current_process_token(TOKEN_QUERY))
		{
			CreateEnvironmentBlock(std::bit_cast<void**>(&m_Data), TokenHandle.native_handle(), TRUE);
		}
	}

	provider::block::~block()
	{
		if (m_Data)
		{
			DestroyEnvironmentBlock(m_Data);
		}
	}

	const wchar_t* provider::block::data() const
	{
		return m_Data;
	}

	//-------------------------------------------------------------------------

	bool get(const string_view Name, string& Value)
	{
		last_error_guard ErrorGuard;
		const null_terminated C_Name(Name);

		// GetEnvironmentVariable might return 0 not only in case of failure, but also when the variable is empty.
		// To recognise this, we set LastError to ERROR_SUCCESS manually and check it after the call,
		// which doesn't change it upon success.
		SetLastError(ERROR_SUCCESS);

		if (detail::ApiDynamicStringReceiver(Value, [&](std::span<wchar_t> Buffer)
		{
			return ::GetEnvironmentVariable(C_Name.c_str(), Buffer.data(), static_cast<DWORD>(Buffer.size()));
		}))
		{
			return true;
		}

		if (GetLastError() == ERROR_SUCCESS)
		{
			Value.clear();
			return true;
		}

		// Something went wrong, it's better to leave the last error as is
		ErrorGuard.dismiss();
		return false;
	}
#else
	// setenv is not synchronised with getenv and environ.
	// This does not cover the C library itself, but at least our own threads are safe, same as in Windows.
	static std::mutex s_EnvironmentLock;

	provider::strings::strings()
	{
		// A double null-terminated list, same as in Windows
		string Data;

		{
			SCOPED_ACTION(std::scoped_lock)(s_EnvironmentLock);

#ifdef __APPLE__
			const auto Environment = *_NSGetEnviron();
#else
			const auto Environment = environ;
#endif
			for (auto i = Environment; i && *i; ++i)
			{
				Data += fs::from_native(*i);
				Data += L'\0';
			}
		}

		if (Data.empty())
			Data += L'\0';

		const auto Size = Data.size() + 1;
		m_Data = new wchar_t[Size];
		std::copy_n(Data.c_str(), Size, m_Data);
	}

	provider::strings::~strings()
	{
		delete[] m_Data;
	}

	const wchar_t* provider::strings::data() const
	{
		return m_Data;
	}

	//-------------------------------------------------------------------------

	bool get(const string_view Name, string& Value)
	{
		const auto NativeName = fs::to_native(Name);

		SCOPED_ACTION(std::scoped_lock)(s_EnvironmentLock);

		const auto NativeValue = getenv(NativeName.c_str());
		if (!NativeValue)
			return false;

		Value = fs::from_native(NativeValue);
		return true;
	}
#endif

	string get(const string_view Name)
	{
		string Result;
		get(Name, Result);
		return Result;
	}

#ifdef _WIN32
	bool set(const string_view Name, const string_view Value)
	{
		return ::SetEnvironmentVariable(null_terminated(Name).c_str(), null_terminated(Value).c_str()) != FALSE;
	}

	bool del(const string_view Name)
	{
		return ::SetEnvironmentVariable(null_terminated(Name).c_str(), nullptr) != FALSE;
	}

	string expand(const string_view Str)
	{
		const null_terminated C_Str(Str);

		bool Failure = false;

		string Result;
		if (!detail::ApiDynamicStringReceiver(Result, [&](std::span<wchar_t> Buffer)
		{
			// ExpandEnvironmentStrings return value always includes the terminating null character.
			// ApiDynamicStringReceiver expects a string length upon success (e.g. without the \0),
			// but we cannot simply subtract 1 from the returned value - the function can also return 1
			// when the result exists, but empty, so if we do that, it will be treated as error.
			switch (const auto ReturnedSize = ::ExpandEnvironmentStrings(C_Str.c_str(), Buffer.data(), static_cast<DWORD>(Buffer.size())))
			{
			case 0:
				// Failure
				Failure = true;
				return 0ul;

			case 1:
				// Empty result
				return 0ul;

			default:
				// Non-empty result
				return ReturnedSize > Buffer.size()? ReturnedSize : ReturnedSize - 1;
			}
		}))
		{
			if (Failure)
				Result = Str;
		}

		replace_icase(Result, L"%CD%"sv, fs::get_current_directory());

		return Result;
	}

	string get_pathext()
	{
		const auto PathExt = get(L"PATHEXT"sv);
		return !PathExt.empty()? PathExt : L".COM;.EXE;.BAT;.CMD;.VBS;.VBE;.JS;.JSE;.WSF;.WSH;.MSC"s;
	}
#else
	bool set(const string_view Name, const string_view Value)
	{
		const auto NativeValue = fs::to_native(Value);
		if (NativeValue.empty() && !Value.empty())
		{
			errno = EINVAL;
			return false;
		}

		const auto NativeName = fs::to_native(Name);

		SCOPED_ACTION(std::scoped_lock)(s_EnvironmentLock);
		return setenv(NativeName.c_str(), NativeValue.c_str(), true) == 0;
	}

	bool del(const string_view Name)
	{
		const auto NativeName = fs::to_native(Name);

		SCOPED_ACTION(std::scoped_lock)(s_EnvironmentLock);
		return unsetenv(NativeName.c_str()) == 0;
	}

	// Relative paths must be ignored
	static bool is_valid_directory(string_view const Path)
	{
		return Path.starts_with(L'/');
	}

	string get_home_directory()
	{
		if (auto Home = get(L"HOME"sv); is_valid_directory(Home))
			return Home;

		if (const auto User = getpwuid(geteuid()); User && User->pw_dir)
		{
			if (auto Home = fs::from_native(User->pw_dir); is_valid_directory(Home))
				return Home;
		}

		return {};
	}

	string get_xdg_directory(string_view const Variable, string_view const HomeSubdirectory)
	{
		if (auto Directory = get(Variable); is_valid_directory(Directory))
			return Directory;

		const auto Home = get_home_directory();
		return Home.empty()? L""s : path::join(Home, HomeSubdirectory);
	}

	// The syntax is %NAME%, same as in Windows: Far uses it in its own settings. The names are case-sensitive.
	string expand(const string_view Str)
	{
		string Result;

		for (size_t Pos = 0;;)
		{
			const auto Begin = Str.find(L'%', Pos);
			const auto End = Begin == Str.npos? Str.npos : Str.find(L'%', Begin + 1);

			if (End == Str.npos)
			{
				Result += Str.substr(Pos);
				return Result;
			}

			Result += Str.substr(Pos, Begin - Pos);

			const auto Name = Str.substr(Begin + 1, End - Begin - 1);

			if (string Value; get(Name, Value))
			{
				Result += Value;
				Pos = End + 1;
			}
			else if (Name == L"CD"sv)
			{
				Result += fs::get_current_directory();
				Pos = End + 1;
			}
			else
			{
				// Unknown names are left as is, and the second % can be the beginning of the next name
				Result += Str.substr(Begin, End - Begin);
				Pos = End;
			}
		}
	}
#endif
}

#ifdef ENABLE_TESTS

#include "testing.hpp"

TEST_CASE("platform.env")
{
	const auto Name = L"FAR_TEST_ENV_NAME"sv;
	const auto Value = L"VALUE"sv;

	string Str;

	REQUIRE(os::env::set(Name, Value));
	REQUIRE(os::env::get(Name, Str));
	REQUIRE(Str == Value);

	REQUIRE(os::env::expand(concat(L"PRE_%"sv, Name, L"%_POST"sv)) == concat(L"PRE_"sv, Value, L"_POST"sv));

	REQUIRE(os::env::set(Name, {}));
	REQUIRE(os::env::get(Name, Str));
	REQUIRE(Str.empty());

	REQUIRE(os::env::del(Name));
	REQUIRE(!os::env::get(Name, Str));

#ifdef _WIN32
	REQUIRE(!os::env::get_pathext().empty());
#endif
}

#ifndef _WIN32
TEST_CASE("platform.env.posix")
{
	const auto Name = L"FAR_TEST_ENV_NAME"sv;

	string Str;

	// Not valid UTF-8
	REQUIRE(setenv("FAR_TEST_ENV_NAME", "a\xFF\xC4\x85", true) == 0);
	REQUIRE(os::env::get(Name, Str));
	REQUIRE((Str == L"a\xDCFF\x105"sv));
	REQUIRE(os::env::set(Name, Str));
	REQUIRE(getenv("FAR_TEST_ENV_NAME") == "a\xFF\xC4\x85"sv);

	REQUIRE(!os::env::set(Name, L"a\0b"sv));
	REQUIRE(!os::env::set(L""sv, L"a"sv));
	REQUIRE(!os::env::set(L"a=b"sv, L"a"sv));

	REQUIRE(os::env::set(Name, L"%VALUE%"sv));

	static const struct
	{
		string_view Src, Expected;
	}
	Tests[]
	{
		{ {},                                 {} },
		{ L"%"sv,                             L"%"sv },
		{ L"%%"sv,                            L"%%"sv },
		{ L"100%"sv,                          L"100%"sv },
		{ L"%FAR_TEST_ENV_NAME"sv,            L"%FAR_TEST_ENV_NAME"sv },
		{ L"%FAR_TEST_ENV_NAME%"sv,           L"%VALUE%"sv },
		{ L"%far_test_env_name%"sv,           L"%far_test_env_name%"sv },
		{ L"50%FAR_TEST_ENV_NAME%%"sv,        L"50%VALUE%%"sv },
		{ L"%FAR_TEST_?%FAR_TEST_ENV_NAME%"sv, L"%FAR_TEST_?%VALUE%"sv },
	};

	for (const auto& i: Tests)
	{
		REQUIRE((os::env::expand(i.Src) == i.Expected));
	}

	const auto find = [&]
	{
		const os::env::provider::strings Strings;
		for (auto Ptr = Strings.data(); *Ptr; Ptr += string_view(Ptr).size() + 1)
		{
			if (string_view(Ptr) == L"FAR_TEST_ENV_NAME=%VALUE%"sv)
				return true;
		}
		return false;
	};

	REQUIRE(find());
	REQUIRE(os::env::del(Name));
	REQUIRE(!find());
}
#endif
#endif
