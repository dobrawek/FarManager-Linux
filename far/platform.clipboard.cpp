/*
platform.clipboard.cpp

*/
/*
Copyright © 2022 Far Group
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
#include "platform.clipboard.hpp"

// Internal:
#include "encoding.hpp"
#include "eol.hpp"
#ifdef _WIN32
#include "console.hpp"
#include "log.hpp"
#include "wm_listener.hpp"
#endif

// Platform:
#ifdef _WIN32
#include "platform.chrono.hpp"
#include "platform.process.hpp"
#elif defined __APPLE__
#include "platform.fs.hpp"
#else
#include "platform.concurrency.hpp"
#include "platform.fs.hpp"
#endif

// Common:
#include "common/enum_substrings.hpp"
#include "common/scope_exit.hpp"
#include "common/string_utils.hpp"

// External:
#ifdef _WIN32
#elif defined __APPLE__
#include <mutex>

#include <limits.h>

// No unprefixed check, verify, require etc.
#undef __ASSERT_MACROS_DEFINE_VERSIONS_WITHOUT_UNDERSCORES
#define __ASSERT_MACROS_DEFINE_VERSIONS_WITHOUT_UNDERSCORES 0
#include <ApplicationServices/ApplicationServices.h>
#else
#include <condition_variable>
#include <mutex>

#include <signal.h>
#include <sys/eventfd.h>
#include <sys/socket.h>

#include <glib-unix.h>
#include <gtk/gtk.h>
#include <gdk/gdkx.h>

// These X11 macros are too generic
#undef Always
#undef Bool
#undef False
#undef None
#undef Status
#undef Success
#undef True
#endif

//----------------------------------------------------------------------------

#ifdef _WIN32
// Moved from platform.memory. It is only used with clipboard, no point to share it.
namespace os::memory::global
{
	namespace detail
	{
		struct deleter
		{
			void operator()(HGLOBAL const MemoryBlock) const noexcept
			{
				GlobalFree(MemoryBlock);
			}
		};

		struct unlocker
		{
			void operator()(const void* const MemoryBlock) const noexcept
			{
				GlobalUnlock(const_cast<HGLOBAL>(MemoryBlock));
			}
		};
	}

	using ptr = std::unique_ptr<std::remove_pointer_t<HGLOBAL>, detail::deleter>;

	static ptr alloc(unsigned const Flags, size_t const Size)
	{
		return ptr(GlobalAlloc(Flags, Size));
	}

	template<class T>
	using lock_t = std::unique_ptr<std::remove_pointer_t<T>, detail::unlocker>;

	template<class T>
	[[nodiscard]]
	auto lock(HGLOBAL const Ptr) noexcept
	{
		return lock_t<T>(static_cast<T>(GlobalLock(Ptr)));
	}

	template<class T>
	[[nodiscard]]
	auto lock(const ptr& Ptr) noexcept
	{
		return lock<T>(Ptr.get());
	}

#ifdef ENABLE_TESTS
	static ptr copy(HGLOBAL const Ptr)
	{
		const auto Size = GlobalSize(Ptr);
		auto Memory = alloc(GMEM_MOVEABLE, Size);
		if (!Memory)
			return nullptr;

		const auto From = lock<std::byte const*>(Ptr);
		const auto To = lock<std::byte*>(Memory);
		std::copy_n(From.get(), Size, To.get());

		return Memory;
	}
#else
	static ptr copy(HGLOBAL) = delete;
#endif

	template<class T>
	[[nodiscard]]
	ptr copy(T const& Object)
	{
		static_assert(std::is_trivially_copyable_v<T>);

		auto Memory = alloc(GMEM_MOVEABLE, sizeof(Object));
		if (!Memory)
			return nullptr;

		const auto Copy = lock<T*>(Memory);
		if (!Copy)
			return nullptr;

		*Copy = Object;
		return Memory;
	}

	[[nodiscard]]
	static ptr copy(string_view const Str)
	{
		auto Memory = alloc(GMEM_MOVEABLE, (Str.size() + 1) * sizeof(wchar_t));
		if (!Memory)
			return nullptr;

		const auto Copy = lock<wchar_t*>(Memory);
		if (!Copy)
			return nullptr;

		*copy_string(Str, Copy.get()) = {};
		return Memory;
	}
}

namespace os::clipboard
{
	static bool s_AnsiToUnicodeConversionWorkaround = false;

	void enable_ansi_to_unicode_conversion_workaround(bool const Enable)
	{
		s_AnsiToUnicodeConversionWorkaround = Enable;
	}

	bool open()
	{
		// Clipboard is a shared resource
		const auto Attempts = 5uz;
		const auto Delay = 100ms;

		const auto ServiceWindow = wm_listener::service_window();
		const auto NewOwner = ServiceWindow? ServiceWindow : console.GetWindow();

		error_state Error;

		for (const auto i: std::views::iota(0uz, Attempts))
		{
			if (OpenClipboard(NewOwner))
				return true;

			Error = last_error();

			LOGDEBUG(L"OpenClipboard(): {}"sv, Error);

			if (Error.Win32Error == ERROR_ACCESS_DENIED)
			{
				if (const auto Window = GetOpenClipboardWindow())
				{
					DWORD Pid;
					if (const auto ThreadId = GetWindowThreadProcessId(Window, &Pid))
					{
						LOGWARNING(L"Clipboard is locked by {} (PID {}, TID {})"sv, process::get_process_name(Pid), Pid, ThreadId);
					}
				}
			}

			chrono::sleep_for((i + 1) * Delay);
		}

		LOGERROR(L"OpenClipboard(): {}"sv, Error);
		return false;
	}

	bool close()
	{
		if (CloseClipboard())
			return true;

		LOGERROR(L"CloseClipboard(): {}"sv, last_error());
		return false;
	}

	bool clear()
	{
		if (EmptyClipboard())
			return true;

		LOGERROR(L"EmptyClipboard(): {}"sv, last_error());
		return false;
	}

	static bool set_data(unsigned const Format, memory::global::ptr&& Data)
	{
		if (!SetClipboardData(Format, Data.get()))
		{
			LOGWARNING(L"SetClipboardData(): {}"sv, last_error());
			return false;
		}

		// Owned by the OS now
		(void)Data.release();

		return true;
	}

	enum class clipboard_format
	{
		vertical_block_oem,
		vertical_block_unicode,
		text_length,
		preferred_drop_effect,
		ms_dev_column_select,
		borland_ide_dev_block,

		count
	};

	static unsigned RegisterFormat(clipboard_format Format)
	{
		static std::pair<const wchar_t*, unsigned> FormatNames[]
		{
			{ L"FAR_VerticalBlock", 0 },
			{ L"FAR_VerticalBlock_Unicode", 0 },
			{ L"FAR_Text_Length", 0 },
			{ CFSTR_PREFERREDDROPEFFECT, 0 },
			{ L"MSDEVColumnSelect", 0 },
			{ L"Borland IDE Block Type", 0 },
		};

		static_assert(std::size(FormatNames) == static_cast<size_t>(clipboard_format::count));
		assert(Format < clipboard_format::count);
		auto& [FormatName, FormatId] = FormatNames[static_cast<unsigned>(Format)];
		if (!FormatId)
		{
			FormatId = RegisterClipboardFormat(FormatName);
			if (!FormatId)
			{
				LOGWARNING(L"RegisterClipboardFormat(): {}"sv, last_error());
			}
		}
		return FormatId;
	}

	bool set_text(string_view const Str)
	{
		if (!clear())
			return false;

		auto hData = memory::global::copy(Str);
		if (!hData)
		{
			LOGERROR(L"global::copy(): {}"sv, last_error());
			return false;
		}

		if (!set_data(CF_UNICODETEXT, std::move(hData)))
			return false;

		// Our own text length
		// return value is ignored - non-critical feature
		if (const auto Format = RegisterFormat(clipboard_format::text_length))
		{
			if (auto Size = memory::global::copy((static_cast<uint64_t>(Str.size()))))
				set_data(Format, std::move(Size));
			else
				LOGWARNING(L"global::copy(): {}"sv, last_error());
		}

		// return value is ignored - non-critical feature
		if (auto Locale = memory::global::copy(GetUserDefaultLCID()))
			set_data(CF_LOCALE, std::move(Locale));
		else
			LOGWARNING(L"global::copy(): {}"sv, last_error());

		return true;
	}

	bool set_vtext(string_view const Str)
	{
		if (!set_text(Str))
			return false;

		const auto FarVerticalBlock = RegisterFormat(clipboard_format::vertical_block_unicode);
		if (!FarVerticalBlock)
			return false;

		if (!set_data(FarVerticalBlock, memory::global::copy(0)))
			return false;

		// 'Borland IDE Block Type'
		// return value is ignored - non-critical feature
		if (const auto Format = RegisterFormat(clipboard_format::borland_ide_dev_block))
			set_data(Format, memory::global::copy('\2'));

		// 'MSDEVColumnSelect'
		// return value is ignored - non-critical feature
		if (const auto Format = RegisterFormat(clipboard_format::ms_dev_column_select))
			set_data(Format, memory::global::copy(0));

		return true;
	}

	bool set_files(string_view const NamesData, bool const Move)
	{
		if (NamesData.empty())
			return false;

		auto Memory = memory::global::alloc(GMEM_MOVEABLE, sizeof(DROPFILES) + (NamesData.size() + 1) * sizeof(wchar_t));
		if (!Memory)
		{
			LOGERROR(L"global::alloc(): {}"sv, last_error());
			return false;
		}

		const auto Drop = memory::global::lock<LPDROPFILES>(Memory);
		if (!Drop)
		{
			LOGERROR(L"global::lock(): {}"sv, last_error());
			return false;
		}

		Drop->pFiles = static_cast<DWORD>(aligned_sizeof<DROPFILES, sizeof(wchar_t)>);
		Drop->pt.x = 0;
		Drop->pt.y = 0;
		Drop->fNC = TRUE;
		Drop->fWide = TRUE;
		const auto NamesPtr = edit_as<wchar_t*>(Drop.get(), Drop->pFiles);
		assert(is_aligned(*NamesPtr));
		*copy_string(NamesData, NamesPtr) = {};

		if (!clear() || !set_data(CF_HDROP, std::move(Memory)))
			return false;

		auto DropEffect = memory::global::copy<DWORD>(Move? DROPEFFECT_MOVE : DROPEFFECT_COPY);
		if (!DropEffect)
		{
			LOGERROR(L"global::copy(): {}"sv, last_error());
			return false;
		}

		const auto Format = RegisterFormat(clipboard_format::preferred_drop_effect);
		if (!Format)
			return false;

		return set_data(Format, std::move(DropEffect));
	}

	static bool IsFormatAvailable(unsigned const Format)
	{
		return Format && IsClipboardFormatAvailable(Format);
	}

	template<typename T>
	struct clip_ptr: public memory::global::lock_t<T const*>
	{
		size_t size{};
	};

	template<typename T>
	static clip_ptr<T> get_as(unsigned const Format)
	{
		if (!IsFormatAvailable(Format))
			return {};

		const auto DataHandle = GetClipboardData(Format);
		if (!DataHandle)
		{
			LOGWARNING(L"GetClipboardData(): {}"sv, last_error());
			return {};
		}

		auto DataPtr = memory::global::lock<T const*>(DataHandle);
		if (!DataPtr)
		{
			LOGWARNING(L"global::lock(): {}"sv, last_error());
			return {};
		}

		const auto DataSize = GlobalSize(DataHandle);

		if (DataSize < sizeof(T))
		{
			LOGWARNING(L"Insufficient data"sv);
			return {};
		}

		return { std::move(DataPtr), DataSize };
	}

	static unsigned find_first_supported_text_format()
	{
		for (auto Format = EnumClipboardFormats(0); Format; Format = EnumClipboardFormats(Format))
		{
			if (any_of(as_signed(Format), CF_UNICODETEXT, CF_TEXT))
				return Format;
		}

		return 0;
	}

	static bool get_ansi_text(std::string& Data)
	{
		const auto FirstFormat = find_first_supported_text_format();
		/*
		If CF_UNICODETEXT comes first, then it's definitely not generated. Our job here is done.
		If CF_TEXT comes first, it means nothing. See the comment below.
		*/
		if (FirstFormat != CF_TEXT)
			return false;

		const auto ClipData = get_as<char>(CF_TEXT);
		if (!ClipData)
			return false;

		const std::string_view DataView(ClipData.get(), ClipData.size / sizeof(*ClipData));
		if (DataView.empty())
			return false;

		const auto DataSize = static_cast<size_t>(std::ranges::find(DataView, '\0') - DataView.cbegin());

		Data = DataView.substr(0, DataSize);

		return true;
	}

	static LCID get_locale()
	{
		const auto ClipData = get_as<LCID>(CF_LOCALE);
		if (!ClipData)
			return 0;

		return *ClipData;
	}

	static unsigned get_locale_codepage(LCID const Locale)
	{
		int Acp;

		if (!get_locale_value(Locale, LOCALE_IDEFAULTANSICODEPAGE, Acp))
		{
			LOGWARNING(L"get_locale_value(LOCALE_IDEFAULTANSICODEPAGE): {}"sv, last_error());
			return 0;
		}

		return Acp;
	}

	static void try_to_fix_incorrect_ansi_to_unicode_conversion(string& Data)
	{
		/*
		https://learn.microsoft.com/en-us/windows/win32/dataxchg/standard-clipboard-formats#CF_LOCALE
		When you close the clipboard, if it contains CF_TEXT data but no CF_LOCALE data,
		the system automatically sets the CF_LOCALE format to the current input language.
		The system uses the code page associated with CF_LOCALE to implicitly convert from CF_TEXT to CF_UNICODETEXT.

		If you are pasting information from the clipboard, retrieve the first clipboard format that you can handle.
		That will be the most descriptive clipboard format that you can handle.
		The system provides automatic type conversions for certain clipboard formats.
		In the case of such a format, this function enumerates the specified format,
		then enumerates the formats to which it can be converted.


		In other words, if the user copies a localized text from a non-Unicode application
		when their input language is not the same as the language of the aforementioned text,
		CF_UNICODETEXT will be garbled.

		Surprisingly, sometimes it is not a bug, but a feature.
		E.g. when the ACP is incompatible with the text, the user can switch to a compatible input language
		to guide the conversion to CF_UNICODETEXT and get sensible results... if the user knows about this feature in the first place.
		If they don't, it's rather "WTF why the text is broken?".
		And most users don't know and don't expect this street magic at all.

		So it's a double-edged sword and there is no win-win scenario.
		~15 years of observation show that users generally expect the pasted text to be the same as copied, but...
		there is no way to even properly choose between CF_TEXT and CF_UNICODETEXT.

		The MSDN verse above claims that clipboard formats are ordered by their descriptiveness, but that's wishful thinking:
		yes, if an app, say, only adds CF_UNICODETEXT, Windows generates the rest and it works, but nothing in this Universe can stop an app from
		being annoyingly smart and adding multiple formats itself in any unholy order.
		And guess what, they do exactly that. At least these:
		- Visual Studio
		- Windows Terminal
		- WordPad
		- The whole "modern Windows UI"
		and who knows how many more add CF_TEXT manually *before* CF_UNICODETEXT. 🤦
		*/

		/*
		The situation is annoying enough to have a workaround,
		but probably isn't widespread enough to have it enabled by default:
		extra conversions below aren't free and pure ANSI apps are too rare these days
		to make everyone pay the price.
		 */
		if (!s_AnsiToUnicodeConversionWorkaround)
			return;

		// If it's pure ASCII, our job here is done.
		if (std::ranges::all_of(Data, [](wchar_t const Char){ return Char < 128; }))
			return;

		const auto ClipboardLocale = get_locale();
		if (!ClipboardLocale)
			return;

		const auto ClipboardLocaleCodepage = get_locale_codepage(ClipboardLocale);
		if (!ClipboardLocaleCodepage)
			return;

		std::string AnsiData;
		if (!get_ansi_text(AnsiData) || AnsiData.empty())
			return;

		/*
		As explained above, we cannot trust the order of formats if CF_TEXT comes before CF_UNICODETEXT,
		so we check that CF_TEXT, converted to Unicode using the code page of the declared CF_LOCALE,
		is the same as CF_UNICODETEXT:
		- If it is, the conversion is lossless, either because it was CF_TEXT in the first place
		  and CF_UNICODETEXT was generated from it, or because it's pure ASCII.
		  Either way, it means that we won't make it worse and can proceed.
		- If it is not, it must be one of them smartasses who put it there manually in a wrong order and our job here is done.

		We use starts_with instead of == here because our encoding method, unlike the OS, tries to yield as many
		Unicode characters as possible, even if they're invalid. For these purposes such a conversion is still lossless.
		*/
		if (const auto UnicodeData = encoding::get_chars(ClipboardLocaleCodepage, AnsiData); !UnicodeData.starts_with(Data))
			return;

		// Here it comes
		encoding::diagnostics Diagnostics;
		auto RecodedData = encoding::ansi::get_chars(AnsiData, &Diagnostics);

		if (Diagnostics.ErrorPosition)
			return;

		if (RecodedData == Data)
			return;

		LOGINFO(L"Potentially incorrect CF_UNICODETEXT detected, using CF_TEXT instead"sv);

		Data = std::move(RecodedData);
	}

	static size_t GetTextLength(clip_ptr<wchar_t> const& TextPtr)
	{
		if (const auto SizeFormat = RegisterFormat(clipboard_format::text_length))
		{
			if (const auto ClipData = get_as<uint64_t>(SizeFormat))
				return static_cast<size_t>(*ClipData);
		}

		const string_view DataView(TextPtr.get(), TextPtr.size / sizeof(*TextPtr));
		return static_cast<size_t>(std::ranges::find(DataView, L'\0') - DataView.cbegin());
	}

	template<typename char_type>
	static bool copy_strings(string& To, const DROPFILES* Drop, size_t Size)
	{
		const auto Names = std::basic_string_view(view_as<const char_type*>(Drop, Drop->pFiles), (Size - Drop->pFiles) / sizeof(char_type));
		if (Names.empty())
			return false;

		const auto Eol = eol::system.str();
		string Buffer;

		for (const auto& i: enum_substrings(Names))
		{
			if constexpr (std::same_as<char_type, wchar_t>)
			{
				append(To, i, Eol);
			}
			else
			{
				Buffer.clear();
				encoding::ansi::get_chars(i, Buffer);
				append(To, Buffer, Eol);
			}
		}

		return true;
	}

	static bool GetHDROPAsText(string& data)
	{
		const auto ClipData = get_as<DROPFILES>(CF_HDROP);
		if (!ClipData)
			return false;

		const auto Copy = ClipData->fWide? copy_strings<wchar_t> : copy_strings<char>;

		return Copy(data, ClipData.get(), ClipData.size);
	}

	bool get_text(string& Data)
	{
		const auto ClipData = get_as<wchar_t>(CF_UNICODETEXT);
		if (!ClipData)
			return GetHDROPAsText(Data);

		Data.assign(ClipData.get(), GetTextLength(ClipData));

		try_to_fix_incorrect_ansi_to_unicode_conversion(Data);

		return true;
	}

	bool get_vtext(string& Data)
	{
		const auto IsBorlandVerticalBlock = []
		{
			const auto BlockFormat = RegisterFormat(clipboard_format::borland_ide_dev_block);
			if (!BlockFormat)
				return false;

			const auto ClipData = get_as<char>(BlockFormat);
			if (!ClipData)
				return false;

			return *ClipData == '\2';
		};

		if (IsFormatAvailable(RegisterFormat(clipboard_format::vertical_block_unicode)) ||
			IsFormatAvailable(RegisterFormat(clipboard_format::ms_dev_column_select)) ||
			IsBorlandVerticalBlock())
		{
			return get_text(Data);
		}

		const auto OemDataFormat = RegisterFormat(clipboard_format::vertical_block_oem);
		if (!OemDataFormat)
			return false;

		const auto ClipData = get_as<char>(OemDataFormat);
		if (!ClipData)
			return false;

		const std::string_view OemDataView(ClipData.get(), ClipData.size / sizeof(*ClipData));

		const auto OemDataSize = static_cast<size_t>(std::ranges::find(OemDataView, '\0') - OemDataView.cbegin());
		encoding::oem::get_chars(OemDataView.substr(0, OemDataSize), Data);
		return true;
	}

#ifdef ENABLE_TESTS
	namespace testing
	{
		class state
		{
		public:
			NONCOPYABLE(state);

			state()
			{
				m_Data.reserve(CountClipboardFormats());

				for (auto i = EnumClipboardFormats(0); i; i = EnumClipboardFormats(i))
				{
					if (i == CF_BITMAP || i == CF_ENHMETAFILE)
						continue;

					m_Data.emplace_back(i, memory::global::copy(GetClipboardData(i)));
				}
			}

			~state()
			{
				if (m_Data.empty())
					return;

				for (auto& [Format, Data] : m_Data)
				{
					SetClipboardData(Format, Data.release());
				}
			}

		private:
			std::vector<std::pair<unsigned, memory::global::ptr>> m_Data;
		};

		state* capture()
		{
			return std::make_unique<state>().release();
		}

		void restore(state* State)
		{
			std::unique_ptr<state>{State};
		}
	}
#endif
}
#else

// Common for all POSIX systems
namespace os::clipboard
{
	namespace
	{
		bool is_surrogate(wchar_t const Char)
		{
			return encoding::utf16::is_high_surrogate(Char) || encoding::utf16::is_low_surrogate(Char);
		}

		struct utf8_text
		{
			std::string Data;
			// If false, the original string cannot be restored from Data
			bool IsExact;
		};

		utf8_text to_utf8_text(string_view const Str)
		{
			// Surrogates, i.e. invalid bytes in file names, are not valid in UTF-8, and a NUL at the end can be considered a terminator
			const auto IsInvalid = [](wchar_t const Char){ return is_surrogate(Char) || static_cast<uint32_t>(Char) > 0x10FFFF; };
			const auto HasInvalid = std::ranges::any_of(Str, IsInvalid);

			string ValidStr;
			if (HasInvalid)
			{
				ValidStr = Str;
				std::ranges::replace_if(ValidStr, IsInvalid, encoding::replace_char);
			}

			return { encoding::utf8::get_bytes(HasInvalid? ValidStr : Str), !HasInvalid && !Str.ends_with(L'\0') };
		}

		string from_utf8_text(std::string_view Data)
		{
			// Some applications include the terminator. Ours use the exact format if it is a part of the text.
			if (Data.ends_with('\0'))
				Data.remove_suffix(1);

			return encoding::utf8::get_chars(Data);
		}

		// Raw wchar_t, only for strings that UTF-8 cannot represent
		std::string to_exact_text(string_view const Str)
		{
			return { static_cast<char const*>(static_cast<void const*>(Str.data())), Str.size() * sizeof(wchar_t) };
		}

		std::optional<string> from_exact_text(std::string_view const Data)
		{
			if (Data.size() % sizeof(wchar_t))
				return {};

			string Result(Data.size() / sizeof(wchar_t), {});
			std::memcpy(Result.data(), Data.data(), Data.size());
			return Result;
		}
	}
}

#ifdef __APPLE__

/*
The system clipboard is the general pasteboard, accessed through Pasteboard Manager.

- It is the same pasteboard as NSPasteboard, but the API is plain C.
- The data is sent to the pasteboard server right away, so, unlike X11, there is nothing to serve and it outlives the process.
- There is no fallback to the internal clipboard: without the server it is an error. The reason is in errno.
*/
namespace os::clipboard
{
	namespace
	{
		namespace flavor
		{
			constexpr auto
				utf8 = "public.utf8-plain-text"sv,
				file_url = "public.file-url"sv,
				// Our own
				exact_text = "com.farmanager.utf32-text"sv,
				vertical_block = "com.farmanager.vertical-block"sv;
		}

		struct cf_deleter
		{
			void operator()(void const* const Ptr) const noexcept
			{
				CFRelease(Ptr);
			}
		};

		// T is one of CF*Ref
		template<typename T>
		using cf_ptr = std::unique_ptr<std::remove_pointer_t<T>, cf_deleter>;

		struct flavor_data
		{
			std::string Flavor;
			std::string Data;
		};

		using item = std::vector<flavor_data>;
		using items = std::vector<item>;

		std::mutex s_Lock;

		bool fail(int const Error)
		{
			errno = Error;
			return false;
		}

		cf_ptr<CFStringRef> to_cf_string(std::string_view const Str)
		{
			return cf_ptr<CFStringRef>(CFStringCreateWithBytes({}, static_cast<UInt8 const*>(static_cast<void const*>(Str.data())), static_cast<CFIndex>(Str.size()), kCFStringEncodingUTF8, false));
		}

		std::string to_string(CFDataRef const Data)
		{
			const auto Size = CFDataGetLength(Data);
			if (!Size)
				return {};

			return { static_cast<char const*>(static_cast<void const*>(CFDataGetBytePtr(Data))), static_cast<size_t>(Size) };
		}

		// Everything below must be called under the lock

		PasteboardRef get_pasteboard()
		{
			// Never released: it can be used by the destructors of static objects
			static PasteboardRef Pasteboard{};

			if (!Pasteboard)
			{
				auto Name = kPasteboardClipboard;

#ifdef ENABLE_TESTS
				cf_ptr<CFStringRef> TestName;
				if (testing::is_isolated())
				{
					TestName = to_cf_string(getenv("FAR_TEST_CLIPBOARD_DISPLAY"));
					Name = TestName.get();
				}
#endif

				if (PasteboardCreate(Name, &Pasteboard) != noErr)
				{
					Pasteboard = {};
					errno = ENXIO;
				}
			}

			return Pasteboard;
		}

		bool clear(PasteboardRef const Pasteboard)
		{
			if (PasteboardClear(Pasteboard) != noErr)
				return fail(EIO);

			// Someone else could have been faster
			if (!(PasteboardSynchronize(Pasteboard) & kPasteboardClientIsOwner))
				return fail(EBUSY);

			return true;
		}

		bool set_items(items const& Items)
		{
			SCOPED_ACTION(std::scoped_lock)(s_Lock);

			const auto Pasteboard = get_pasteboard();
			if (!Pasteboard || !clear(Pasteboard))
				return false;

			// The identifiers are arbitrary, but not 0
			uintptr_t Id = 0;

			for (const auto& Item: Items)
			{
				++Id;

				for (const auto& [Flavor, Data]: Item)
				{
					const auto FlavorName = to_cf_string(Flavor);
					const cf_ptr<CFDataRef> FlavorData(CFDataCreate({}, static_cast<UInt8 const*>(static_cast<void const*>(Data.data())), static_cast<CFIndex>(Data.size())));
					if (!FlavorName || !FlavorData)
						return fail(ENOMEM);

					if (PasteboardPutItemFlavor(Pasteboard, std::bit_cast<PasteboardItemID>(Id), FlavorName.get(), FlavorData.get(), kPasteboardFlavorNoFlags) != noErr)
					{
						// Something incomplete is worse than nothing
						PasteboardClear(Pasteboard);
						return fail(EIO);
					}
				}
			}

			return true;
		}

		std::optional<std::vector<PasteboardItemID>> get_item_ids(PasteboardRef const Pasteboard)
		{
			// Otherwise we will not see what the others have done
			PasteboardSynchronize(Pasteboard);

			ItemCount Count;
			if (PasteboardGetItemCount(Pasteboard, &Count) != noErr)
			{
				errno = EIO;
				return {};
			}

			std::vector<PasteboardItemID> Result;
			Result.reserve(Count);

			// The indices start from 1
			for (ItemCount i = 1; i <= Count; ++i)
			{
				if (PasteboardItemID Id; PasteboardGetItemIdentifier(Pasteboard, static_cast<CFIndex>(i), &Id) == noErr)
					Result.emplace_back(Id);
			}

			return Result;
		}

		std::optional<std::string> get_data(PasteboardRef const Pasteboard, PasteboardItemID const Id, CFStringRef const Flavor)
		{
			CFDataRef RawData{};
			if (PasteboardCopyItemFlavorData(Pasteboard, Id, Flavor, &RawData) != noErr || !RawData)
				return {};

			const cf_ptr<CFDataRef> Data(RawData);
			return to_string(Data.get());
		}

		std::optional<std::string> get_data(PasteboardRef const Pasteboard, PasteboardItemID const Id, std::string_view const Flavor)
		{
			const auto Name = to_cf_string(Flavor);
			return Name? get_data(Pasteboard, Id, Name.get()) : std::nullopt;
		}

		item make_text_item(string_view const Str)
		{
			auto [Data, IsExact] = to_utf8_text(Str);

			item Result;

			if (!IsExact)
				Result.push_back({ std::string(flavor::exact_text), to_exact_text(Str) });

			Result.push_back({ std::string(flavor::utf8), std::move(Data) });
			return Result;
		}

		std::optional<items> make_files_items(string_view const NamesData)
		{
			items Result;

			for (const auto& i: enum_substrings(NamesData))
			{
				const auto Name = os::fs::to_native(i);
				if (!Name.starts_with('/'))
				{
					errno = EINVAL;
					return {};
				}

				const cf_ptr<CFURLRef> Url(CFURLCreateFromFileSystemRepresentation({}, static_cast<UInt8 const*>(static_cast<void const*>(Name.data())), static_cast<CFIndex>(Name.size()), false));
				if (!Url)
				{
					errno = EINVAL;
					return {};
				}

				const cf_ptr<CFDataRef> Data(CFURLCreateData({}, Url.get(), kCFStringEncodingUTF8, true));
				if (!Data)
				{
					errno = EINVAL;
					return {};
				}

				Result.push_back(item{ flavor_data{ std::string(flavor::file_url), to_string(Data.get()) } });
			}

			if (Result.empty())
			{
				errno = EINVAL;
				return {};
			}

			return Result;
		}

		string url_to_text(std::string_view const Str)
		{
			if (const cf_ptr<CFURLRef> Url(CFURLCreateWithBytes({}, static_cast<UInt8 const*>(static_cast<void const*>(Str.data())), static_cast<CFIndex>(Str.size()), kCFStringEncodingUTF8, {})); Url)
			{
				// Finder provides references, file:///.file/id=...
				const cf_ptr<CFURLRef> PathUrl(CFURLCreateFilePathURL({}, Url.get(), {}));

				char Buffer[PATH_MAX * 4];
				if (CFURLGetFileSystemRepresentation(PathUrl? PathUrl.get() : Url.get(), true, static_cast<UInt8*>(static_cast<void*>(Buffer)), std::size(Buffer)))
					return os::fs::from_native(Buffer);
			}

			// Whatever it is, it is returned as is
			return encoding::utf8::get_chars(Str);
		}

		std::optional<string> read_text(PasteboardRef const Pasteboard, std::vector<PasteboardItemID> const& Ids)
		{
			for (const auto& Id: Ids)
			{
				if (const auto Data = get_data(Pasteboard, Id, flavor::exact_text))
				{
					if (auto Result = from_exact_text(*Data))
						return Result;
				}
			}

			// Before the text: Finder also provides that, but only the names without paths
			string Files;
			for (const auto& Id: Ids)
			{
				if (const auto Data = get_data(Pasteboard, Id, flavor::file_url))
					append(Files, url_to_text(*Data), eol::system.str());
			}

			if (!Files.empty())
				return Files;

			for (const auto& Id: Ids)
			{
				// If there is any other Unicode text, the system converts it
				if (const auto Data = get_data(Pasteboard, Id, flavor::utf8))
					return from_utf8_text(*Data);
			}

			return {};
		}

		bool get_text(string& Data, bool const Vertical)
		{
			SCOPED_ACTION(std::scoped_lock)(s_Lock);

			const auto Pasteboard = get_pasteboard();
			if (!Pasteboard)
				return false;

			const auto Ids = get_item_ids(Pasteboard);
			if (!Ids)
				return false;

			if (Vertical && std::ranges::none_of(*Ids, [&](PasteboardItemID const Id){ return get_data(Pasteboard, Id, flavor::vertical_block).has_value(); }))
				return fail(ENODATA);

			auto Result = read_text(Pasteboard, *Ids);
			if (!Result)
				return fail(ENODATA);

			Data = std::move(*Result);
			return true;
		}
	}

	bool open()
	{
		SCOPED_ACTION(std::scoped_lock)(s_Lock);
		return get_pasteboard() != nullptr;
	}

	// The pasteboard cannot be locked, so there is nothing to unlock
	bool close()
	{
		return true;
	}

	bool clear()
	{
		SCOPED_ACTION(std::scoped_lock)(s_Lock);

		const auto Pasteboard = get_pasteboard();
		return Pasteboard && clear(Pasteboard);
	}

	bool set_text(string_view const Str)
	{
		return set_items({ make_text_item(Str) });
	}

	bool set_vtext(string_view const Str)
	{
		auto Item = make_text_item(Str);
		// Only its presence matters, but empty data could be considered absent
		Item.push_back({ std::string(flavor::vertical_block), "1"s });
		return set_items({ std::move(Item) });
	}

	// There is no move here: in this system it is up to whoever pastes, e.g. Option+Command+V in Finder
	bool set_files(string_view const NamesData, bool)
	{
		const auto Items = make_files_items(NamesData);
		return Items && set_items(*Items);
	}

	bool get_text(string& Data)
	{
		return get_text(Data, false);
	}

	bool get_vtext(string& Data)
	{
		return get_text(Data, true);
	}

#ifdef ENABLE_TESTS
	namespace testing
	{
		class state
		{
		public:
			items Items;
		};

		state* capture()
		{
			SCOPED_ACTION(std::scoped_lock)(s_Lock);

			const auto Pasteboard = get_pasteboard();
			if (!Pasteboard)
				return {};

			const auto Ids = get_item_ids(Pasteboard);
			if (!Ids)
				return {};

			auto State = std::make_unique<state>();

			for (const auto& Id: *Ids)
			{
				CFArrayRef RawFlavors{};
				if (PasteboardCopyItemFlavors(Pasteboard, Id, &RawFlavors) != noErr || !RawFlavors)
					continue;

				const cf_ptr<CFArrayRef> Flavors(RawFlavors);
				item Item;

				for (CFIndex i = 0, Count = CFArrayGetCount(Flavors.get()); i != Count; ++i)
				{
					const auto Name = static_cast<CFStringRef>(CFArrayGetValueAtIndex(Flavors.get(), i));
					const cf_ptr<CFDataRef> NameData(CFStringCreateExternalRepresentation({}, Name, kCFStringEncodingUTF8, 0));
					auto Data = get_data(Pasteboard, Id, Name);

					if (NameData && Data)
						Item.push_back({ to_string(NameData.get()), std::move(*Data) });
				}

				if (!Item.empty())
					State->Items.push_back(std::move(Item));
			}

			return State.release();
		}

		void restore(state* const State)
		{
			if (const std::unique_ptr<state> Ptr{ State }; Ptr)
				set_items(Ptr->Items);
			else
				clipboard::clear();
		}

		// Here it is the name of a private pasteboard, which is used instead of the system one
		bool is_isolated()
		{
			const auto TestName = getenv("FAR_TEST_CLIPBOARD_DISPLAY");
			return TestName && *TestName;
		}
	}
#endif
}

#ifdef ENABLE_TESTS

#include "testing.hpp"

TEST_CASE("platform.clipboard.macos.formats")
{
	constexpr auto Files = L"/tmp/a b\0/tmp/\x017C%#\0"sv;

	const auto Items = os::clipboard::make_files_items(Files);
	REQUIRE(Items);
	REQUIRE(Items->size() == 2);
	REQUIRE((*Items)[0][0].Data == "file:///tmp/a%20b");
	REQUIRE(os::clipboard::url_to_text((*Items)[0][0].Data) == L"/tmp/a b"sv);
	REQUIRE(os::clipboard::url_to_text((*Items)[1][0].Data) == L"/tmp/\x017C%#"sv);

	for (const auto& i: { L""sv, L"\0"sv, L"relative\0"sv, L"/tmp/a\0relative\0"sv, L"/tmp/\xD800\0"sv })
	{
		errno = 0;
		REQUIRE(!os::clipboard::make_files_items(i));
		REQUIRE(errno == EINVAL);
	}
}

TEST_CASE("platform.clipboard.macos.pasteboard")
{
	// Never touch the clipboard of the user
	if (!os::clipboard::testing::is_isolated())
		SKIP("Requires the name of a private pasteboard in FAR_TEST_CLIPBOARD_DISPLAY");

	REQUIRE(os::clipboard::open());

	string Str;

	for (const auto& i: { L"a"sv, L"\0za\x017C\x00F3 \x1F600\0\r\n\tend"sv, L"/tmp/\xDCFF \xD800 name\0"sv })
	{
		REQUIRE(os::clipboard::set_text(i));
		REQUIRE(os::clipboard::get_text(Str));
		REQUIRE(Str == i);
		REQUIRE(!os::clipboard::get_vtext(Str));
		REQUIRE(errno == ENODATA);

		REQUIRE(os::clipboard::set_vtext(i));
		REQUIRE(os::clipboard::get_vtext(Str));
		REQUIRE(Str == i);
	}

	const auto Eol = eol::system.str();
	REQUIRE(os::clipboard::set_files(L"/tmp/a b\0/tmp/c\0"sv, false));
	REQUIRE(os::clipboard::get_text(Str));
	REQUIRE(Str == concat(L"/tmp/a b"sv, Eol, L"/tmp/c"sv, Eol));

	// An error does not change anything
	REQUIRE(!os::clipboard::set_files(L"relative\0"sv, false));
	REQUIRE(os::clipboard::get_text(Str));

	REQUIRE(os::clipboard::clear());
	REQUIRE(!os::clipboard::get_text(Str));
	REQUIRE(errno == ENODATA);
	REQUIRE(os::clipboard::close());
}
#endif

#else

/*
The system clipboard is the CLIPBOARD selection of the X server, accessed through GTK.

- In X11 the data stays in the process that owns the selection and is sent on request at any moment,
  so there is a thread with the GTK main loop. Everything related to GLib, GTK, GDK and Xlib happens only there:
  if the X server hangs or disappears, the thread can hold any of their locks, and nobody else is allowed to wait for them.
- It starts with the first use of the clipboard, and only if there is a display.
- In Wayland it is Xwayland: the native protocol gives the clipboard only to the client with a focused window,
  and our window belongs to the terminal. GDK would report success and do nothing.
- There is no fallback to the internal clipboard: without a display it is an error. The reason is in errno.
*/
namespace os::clipboard
{
	namespace
	{
		// A hung owner of the clipboard must not hang us
		constexpr auto RequestTimeout = 5s;
		constexpr auto StoreTimeout = 2s;
		constexpr auto ExitTimeout = 1s;

		namespace target
		{
			constexpr auto
				utf8 = "UTF8_STRING"sv,
				mime_utf8 = "text/plain;charset=utf-8"sv,
				mime_utf8_upper = "text/plain;charset=UTF-8"sv,
				mime_text = "text/plain"sv,
				compound_text = "COMPOUND_TEXT"sv,
				string = "STRING"sv,
				text = "TEXT"sv,
				// Our own, raw wchar_t. Only for strings that UTF-8 cannot represent.
				exact_text = "application/x-far-manager-utf32"sv,
				// The same names as in Windows
				vertical_block = "FAR_VerticalBlock_Unicode"sv,
				ms_dev_column_select = "MSDEVColumnSelect"sv,
				borland_ide_dev_block = "Borland IDE Block Type"sv,
				uri_list = "text/uri-list"sv,
				gnome_files = "x-special/gnome-copied-files"sv,
				kde_cut = "application/x-kde-cutselection"sv;
		}

		struct format
		{
			std::string Target;
			std::shared_ptr<std::string const> Data;
			// UTF-8, to be converted by GTK to whatever the target is
			bool Convert{};
			std::string Type{ Target };
			int UnitSize{ 8 };
		};

		using formats = std::vector<format>;

		template<auto Deleter>
		using c_ptr_deleter = decltype([](auto* const Ptr){ Deleter(Ptr); });

		template<typename T>
		using glib_ptr = std::unique_ptr<T, c_ptr_deleter<g_free>>;

		using selection_data_ptr = std::unique_ptr<GtkSelectionData, c_ptr_deleter<gtk_selection_data_free>>;

		bool has_target(std::vector<std::string> const& Targets, std::string_view const Target)
		{
			return std::ranges::find(Targets, Target) != Targets.cend();
		}

		GdkAtom to_atom(std::string_view const Name)
		{
			return gdk_atom_intern(std::string(Name).c_str(), false);
		}

		class service;

		class request
		{
		public:
			NONCOPYABLE(request);

			using work = std::function<bool(request&)>;

			request(service& Service, work&& Work):
				m_Service(Service),
				m_Work(std::move(Work))
			{
			}

			// Nobody waits for the result anymore
			[[nodiscard]]
			bool stopped() const;

			// Must be called right before changing the clipboard. After that the request cannot be abandoned.
			// If false, it has already been abandoned and the clipboard must not be changed.
			[[nodiscard]]
			bool commit()
			{
				auto Expected = state::pending;
				if (!stopped() && m_State.compare_exchange_strong(Expected, state::committed))
					return true;

				errno = ECANCELED;
				return false;
			}

		private:
			friend service;

			enum class state
			{
				pending,
				committed,
				abandoned
			};

			bool abandon()
			{
				auto Expected = state::pending;
				return m_State.compare_exchange_strong(Expected, state::abandoned);
			}

			service& m_Service;
			work m_Work;
			std::atomic<state> m_State{ state::pending };

			// Protected by the lock of the service
			std::exception_ptr m_Exception;
			int m_Error{};
			bool m_Result{};
			bool m_Done{};
		};

		class service
		{
		public:
			NONCOPYABLE(service);

			using work = request::work;

			static service& instance()
			{
				struct finaliser
				{
					service& Service;
					~finaliser() { Service.stop(); }
				};

				// Never destroyed: if the X server does not respond, the thread can outlive the static objects
				static auto& Instance = *new service;
				static finaliser const Finaliser{ Instance };
				return Instance;
			}

			bool run(work Work, std::chrono::milliseconds const Timeout = RequestTimeout)
			{
				const auto Request = std::make_shared<request>(*this, std::move(Work));

				std::unique_lock Lock(m_Lock);

				if (m_Lost || m_Stopped)
				{
					errno = ENOTCONN;
					return false;
				}

				if (!m_Thread.joinable())
					start();

				m_Queue.push_back(Request);
				wake();

				const auto wait = [&]
				{
					return m_Condition.wait_for(Lock, Timeout, [&]{ return Request->m_Done || m_Lost; });
				};

				// If the clipboard is already being changed, it is too late to say that it is not
				if (!wait() && !Request->abandon())
					wait();

				if (m_Lost || !Request->m_Done)
				{
					errno = m_Lost? ENOTCONN : ETIMEDOUT;
					// The thread can be waiting for somebody else's data
					wake();
					return false;
				}

				if (Request->m_Exception)
					std::rethrow_exception(Request->m_Exception);

				if (!Request->m_Result)
					errno = Request->m_Error;

				return Request->m_Result;
			}

			[[nodiscard]]
			bool is_lost() const
			{
				return m_Lost;
			}

		private:
			service() = default;

			// Never blocks, and does not need GLib
			void wake() const
			{
				const auto Errno = errno;
				const uint64_t Value = 1;
				// The only possible error is that it is already signaled more than enough
				[[maybe_unused]] const auto Result = write(m_Wake.native_handle(), &Value, sizeof(Value));
				errno = Errno;
			}

			void start()
			{
				// Signals are for the main thread. SIGPIPE, if the X server is gone, is for nobody.
				// The synchronous ones are still needed to restore the terminal after a crash.
				sigset_t Signals, Saved;
				sigfillset(&Signals);
				for (const auto i: { SIGABRT, SIGBUS, SIGFPE, SIGILL, SIGSEGV, SIGSYS, SIGTRAP })
					sigdelset(&Signals, i);

				pthread_sigmask(SIG_BLOCK, &Signals, &Saved);
				SCOPE_EXIT{ pthread_sigmask(SIG_SETMASK, &Saved, {}); };

				if (!m_Wake)
				{
					m_Wake = os::fs::detail::file_descriptor(eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK));
					if (!m_Wake)
						throw std::system_error(errno, std::generic_category(), "eventfd");
				}

				m_Thread = os::thread([this]{ loop(); });
			}

			void loop()
			{
				m_WorkerId = std::this_thread::get_id();

				// The locale belongs to Far
				gtk_disable_setlocale();
				gdk_set_allowed_backends("x11");

				g_unix_fd_add(m_Wake.native_handle(), G_IO_IN, [](gint const Descriptor, GIOCondition, gpointer) -> gboolean
				{
					uint64_t Value;
					[[maybe_unused]] const auto Result = read(Descriptor, &Value, sizeof(Value));
					return G_SOURCE_CONTINUE;
				}, {});

				// Our own loop, so nobody has to ask GLib to stop it
				while (!m_Lost)
				{
					std::shared_ptr<request> Request;

					{
						SCOPED_ACTION(std::scoped_lock)(m_Lock);

						if (!m_Queue.empty())
						{
							Request = std::move(m_Queue.front());
							m_Queue.pop_front();
						}
						else if (m_Stopped)
							break;
					}

					if (Request)
						process(*Request);
					else
						g_main_context_iteration({}, true);
				}
			}

			void process(request& Request)
			{
				if (Request.stopped())
					return;

				bool Result{};
				std::exception_ptr Exception;

				errno = 0;

				try
				{
					Result = connect() && !Request.stopped() && Request.m_Work(Request);
				}
				catch (...)
				{
					// Not through the C code of the main loop
					Exception = std::current_exception();
				}

				const auto Error = errno;

				{
					SCOPED_ACTION(std::scoped_lock)(m_Lock);
					Request.m_Result = Result;
					Request.m_Exception = Exception;
					Request.m_Error = Error;
					Request.m_Done = true;
				}

				m_Condition.notify_all();
			}

			bool connect()
			{
				if (m_Display)
					return true;

				// The handlers are common for all the connections in the process, and GDK replaces them.
				// So remember the original ones first: everything that is not ours goes there.
				if (!m_HandlersInstalled)
				{
					m_PreviousErrorHandler = XSetErrorHandler(on_error);
					m_PreviousIOErrorHandler = XSetIOErrorHandler(on_io_error);
					m_HandlersInstalled = true;
				}

				const auto IsInitialised = gtk_init_check({}, {});

				if (IsInitialised)
				{
					const auto XDisplay = gdk_x11_display_get_xdisplay(gdk_display_get_default());
					// By default Xlib ends the process after the handler. It also locks the display for this thread before that,
					// and if it remains locked, the process hangs on exit: the destructor of libGLX needs it.
					XSetIOErrorExitHandler(XDisplay, [](Display* const LostDisplay, void*){ XUnlockDisplay(LostDisplay); }, {});
					m_Socket = XConnectionNumber(XDisplay);
					m_Display = XDisplay;
				}

				XSetErrorHandler(on_error);
				XSetIOErrorHandler(on_io_error);

				if (!IsInitialised)
					errno = ENXIO;

				return IsInitialised;
			}

			bool is_ours(Display const* const XDisplay) const
			{
				return XDisplay == m_Display && std::this_thread::get_id() == m_WorkerId.load();
			}

			// Errors are possible at any moment, e.g. if whoever requests the data has just exited.
			// By default GDK ends the process, and the unsaved text with it.
			static int on_error(Display* const XDisplay, XErrorEvent* const Event)
			{
				const auto& Service = instance();
				if (Service.is_ours(XDisplay))
					return 0;

				const auto Previous = Service.m_PreviousErrorHandler.load();
				return Previous? Previous(XDisplay, Event) : 0;
			}

			// The X server can be closed while we are still running, e.g. in tmux.
			// After this all the functions of Xlib fail and return, and the loop ends.
			static int on_io_error(Display* const XDisplay)
			{
				auto& Service = instance();
				if (!Service.is_ours(XDisplay))
				{
					const auto Previous = Service.m_PreviousIOErrorHandler.load();
					return Previous? Previous(XDisplay) : 0;
				}

				{
					SCOPED_ACTION(std::scoped_lock)(Service.m_Lock);
					Service.m_Lost = true;
				}

				Service.m_Condition.notify_all();
				return 0;
			}

			void stop()
			{
				if (!m_Thread.joinable())
					return;

				// If there is a clipboard manager, it takes the data
				if (m_Display && !m_Lost)
				{
					run([](request&)
					{
						gtk_clipboard_store(gtk_clipboard_get(to_atom("CLIPBOARD"sv)));
						return true;
					}, StoreTimeout);
				}

				{
					SCOPED_ACTION(std::scoped_lock)(m_Lock);
					m_Stopped = true;
				}

				wake();

				auto IsFinished = m_Thread.is_signaled(ExitTimeout);

				if (!IsFinished && m_Display)
				{
					// The server does not respond. Turn it into a lost connection, so the thread releases whatever it holds.
					shutdown(m_Socket, SHUT_RDWR);
					IsFinished = m_Thread.is_signaled(ExitTimeout);
				}

				if (IsFinished)
					m_Thread.join();
				else
					m_Thread.detach();
			}

			std::mutex m_Lock;
			std::condition_variable m_Condition;
			std::deque<std::shared_ptr<request>> m_Queue;
			os::fs::detail::file_descriptor m_Wake;
			os::thread m_Thread;
			std::atomic<std::thread::id> m_WorkerId{};
			// Set before the display
			std::atomic<int> m_Socket{ -1 };
			std::atomic<Display*> m_Display{};
			std::atomic<XErrorHandler> m_PreviousErrorHandler{};
			std::atomic<XIOErrorHandler> m_PreviousIOErrorHandler{};
			bool m_HandlersInstalled{};
			// Changed only under the lock
			std::atomic<bool> m_Lost{};
			bool m_Stopped{};
		};

		bool request::stopped() const
		{
			return m_State == state::abandoned || m_Service.is_lost();
		}

		// Everything in this namespace must be called only from the thread of the service
		namespace gtk
		{
			GtkClipboard* get()
			{
				return gtk_clipboard_get(to_atom("CLIPBOARD"sv));
			}

			bool has_owner()
			{
				const auto Display = gdk_display_get_default();
				return XGetSelectionOwner(gdk_x11_display_get_xdisplay(Display), gdk_x11_get_xatom_by_name_for_display(Display, "CLIPBOARD")) != 0;
			}

			guint32 get_server_time()
			{
				static const auto Window = []
				{
					const auto Widget = gtk_invisible_new();
					gtk_widget_add_events(Widget, GDK_PROPERTY_CHANGE_MASK);
					gtk_widget_realize(Widget);
					return gtk_widget_get_window(Widget);
				}();

				return gdk_x11_get_server_time(Window);
			}

			bool clear(request& Request)
			{
				// Whoever takes the clipboard after this moment keeps it: the server ignores requests with an older time
				const auto Time = get_server_time();

				if (!has_owner())
					return true;

				if (!Request.commit())
					return false;

				// This one works only if the data is ours
				gtk_clipboard_clear(get());

				// And this one is for the others
				if (has_owner())
					gdk_selection_owner_set_for_display(gdk_display_get_default(), {}, to_atom("CLIPBOARD"sv), Time, false);

				if (!has_owner())
					return true;

				errno = EBUSY;
				return false;
			}

			bool set(request& Request, formats const& Formats)
			{
				std::vector<GtkTargetEntry> Targets;
				Targets.reserve(Formats.size());

				for (const auto& i: Formats)
				{
					// GTK uses int for the size
					if (i.Data->size() >= static_cast<size_t>(std::numeric_limits<int>::max()))
					{
						errno = EFBIG;
						return false;
					}

					Targets.push_back({ const_cast<char*>(i.Target.c_str()), 0, static_cast<guint>(Targets.size()) });
				}

				auto Data = std::make_unique<formats>(Formats);

				// If the server does not respond, it is better to find it out while it is still possible to give up
				get_server_time();

				if (!Request.commit())
					return false;

				if (!gtk_clipboard_set_with_data(
					get(),
					Targets.data(),
					static_cast<guint>(Targets.size()),
					[](GtkClipboard*, GtkSelectionData* const Selection, guint const Index, gpointer const UserData)
					{
						const auto& Format = (*static_cast<formats const*>(UserData))[Index];
						const auto Size = static_cast<int>(Format.Data->size());

						if (Format.Convert)
							gtk_selection_data_set_text(Selection, Format.Data->c_str(), Size);
						else
							gtk_selection_data_set(
								Selection,
								gdk_atom_intern(Format.Type.c_str(), false),
								Format.UnitSize,
								static_cast<guchar const*>(static_cast<void const*>(Format.Data->c_str())),
								Size
							);
					},
					[](GtkClipboard*, gpointer const UserData)
					{
						delete static_cast<formats*>(UserData);
					},
					Data.get()
				))
				{
					errno = EBUSY;
					return false;
				}

				// Owned by GTK now
				(void)Data.release();

				gtk_clipboard_set_can_store(get(), {}, 0);
				return true;
			}

			// gtk_clipboard_wait_for_* cannot be interrupted, so the wait is our own
			selection_data_ptr get_selection(request const& Request, std::string_view const Target)
			{
				struct reply
				{
					selection_data_ptr Selection;
					bool Done{};
				};

				// GTK always replies, but maybe when we are not here anymore
				const auto Reply = std::make_shared<reply>();

				gtk_clipboard_request_contents(
					get(),
					to_atom(Target),
					[](GtkClipboard*, GtkSelectionData* const Selection, gpointer const UserData)
					{
						const std::unique_ptr<std::shared_ptr<reply>> ReplyPtr(static_cast<std::shared_ptr<reply>*>(UserData));
						auto& Reply = **ReplyPtr;

						if (gtk_selection_data_get_length(Selection) >= 0)
							Reply.Selection.reset(gtk_selection_data_copy(Selection));

						Reply.Done = true;
					},
					new std::shared_ptr(Reply)
				);

				while (!Reply->Done)
				{
					if (Request.stopped())
						return {};

					g_main_context_iteration({}, true);
				}

				return std::move(Reply->Selection);
			}

			std::vector<std::string> get_targets(request const& Request)
			{
				const auto Selection = get_selection(Request, "TARGETS"sv);

				GdkAtom* RawAtoms;
				int Count;
				if (!Selection || !gtk_selection_data_get_targets(Selection.get(), &RawAtoms, &Count))
					return {};

				const glib_ptr<GdkAtom> Atoms(RawAtoms);

				std::vector<std::string> Result;
				Result.reserve(Count);

				for (const auto& i: std::span(Atoms.get(), Count))
				{
					if (const glib_ptr<char> Name(gdk_atom_name(i)); Name)
						Result.emplace_back(Name.get());
				}

				return Result;
			}

			std::optional<std::string> get_data(request const& Request, std::string_view const Target)
			{
				const auto Selection = get_selection(Request, Target);
				if (!Selection)
					return {};

				const auto Size = gtk_selection_data_get_length(Selection.get());
				if (!Size)
					return ""s;

				return std::string(static_cast<char const*>(static_cast<void const*>(gtk_selection_data_get_data(Selection.get()))), Size);
			}
		}

		formats make_text_formats(string_view const Str)
		{
			auto Text = to_utf8_text(Str);
			const auto Utf8 = std::make_shared<std::string const>(std::move(Text.Data));

			formats Result;

			if (!Text.IsExact)
				Result.push_back({ .Target{ target::exact_text }, .Data = std::make_shared<std::string const>(to_exact_text(Str)) });

			for (const auto& i: { target::utf8, target::mime_utf8, target::mime_text })
				Result.push_back({ .Target{ i }, .Data = Utf8 });

			for (const auto& i: { target::compound_text, target::string, target::text })
				Result.push_back({ .Target{ i }, .Data = Utf8, .Convert = true });

			return Result;
		}

		formats make_vertical_text_formats(string_view const Str)
		{
			auto Result = make_text_formats(Str);

			const auto Zero = std::make_shared<std::string const>(sizeof(int), '\0');
			Result.push_back({ .Target{ target::vertical_block }, .Data = Zero });
			Result.push_back({ .Target{ target::borland_ide_dev_block }, .Data = std::make_shared<std::string const>("\2"s) });
			Result.push_back({ .Target{ target::ms_dev_column_select }, .Data = Zero });

			return Result;
		}

		std::optional<formats> make_files_formats(string_view const NamesData, bool const Move)
		{
			std::string UriList, GnomeFiles = Move? "cut"s : "copy"s;

			for (const auto& i: enum_substrings(NamesData))
			{
				const auto Name = os::fs::to_native(i);

				// Also fails if the path is not absolute
				const glib_ptr<char> Uri(g_filename_to_uri(Name.c_str(), {}, {}));
				if (!Uri)
				{
					errno = EINVAL;
					return {};
				}

				UriList.append(Uri.get()).append("\r\n"sv);
				GnomeFiles.append("\n"sv).append(Uri.get());
			}

			if (UriList.empty())
			{
				errno = EINVAL;
				return {};
			}

			return formats
			{
				{ .Target{ target::uri_list }, .Data = std::make_shared<std::string const>(std::move(UriList)) },
				{ .Target{ target::gnome_files }, .Data = std::make_shared<std::string const>(std::move(GnomeFiles)) },
				{ .Target{ target::kde_cut }, .Data = std::make_shared<std::string const>(Move? "1"s : "0"s) },
			};
		}

		string uris_to_text(std::string_view const Uris)
		{
			const auto Eol = eol::system.str();
			string Result;

			for (const auto& Part: std::views::split(Uris, '\n'))
			{
				std::string Uri(std::string_view{ Part });

				// \0 can be at the end of the list
				while (!Uri.empty() && (Uri.back() == '\r' || Uri.back() == '\0'))
					Uri.pop_back();

				if (Uri.empty() || Uri.starts_with('#'))
					continue;

				char* RawHost{};
				const glib_ptr<char> Name(g_filename_from_uri(Uri.c_str(), &RawHost, {}));
				const glib_ptr<char> Host(RawHost);

				const auto IsLocal = Name && (!Host || Host.get() == "localhost"sv || std::string_view(Host.get()) == g_get_host_name());

				// Whatever is not a local file, e.g. sftp://, is returned as is
				append(Result, IsLocal? os::fs::from_native(Name.get()) : encoding::utf8::get_chars(Uri), Eol);
			}

			return Result;
		}

		std::optional<string> read_text(request const& Request)
		{
			if (!gtk::has_owner())
				return {};

			const auto Targets = gtk::get_targets(Request);

			const auto get = [&](std::string_view const Target) -> std::optional<std::string>
			{
				if (Request.stopped() || !has_target(Targets, Target))
					return {};

				return gtk::get_data(Request, Target);
			};

			if (const auto Data = get(target::exact_text))
			{
				if (auto Result = from_exact_text(*Data))
					return Result;
			}

			for (const auto& i: { target::utf8, target::mime_utf8, target::mime_utf8_upper })
			{
				if (const auto Data = get(i))
					return from_utf8_text(*Data);
			}

			for (const auto& i: { target::compound_text, target::string, target::text })
			{
				if (Request.stopped() || !has_target(Targets, i))
					continue;

				const auto Selection = gtk::get_selection(Request, i);
				if (!Selection)
					continue;

				if (const glib_ptr<guchar> Text(gtk_selection_data_get_text(Selection.get())); Text)
					return encoding::utf8::get_chars(static_cast<char const*>(static_cast<void const*>(Text.get())));
			}

			if (const auto Data = get(target::mime_text))
				return from_utf8_text(*Data);

			if (const auto Data = get(target::uri_list))
				return uris_to_text(*Data);

			if (const auto Data = get(target::gnome_files))
			{
				// The first line is the operation
				if (const auto Pos = Data->find('\n'); Pos != Data->npos)
					return uris_to_text(std::string_view(*Data).substr(Pos + 1));
			}

			return {};
		}

		bool is_vertical_block(request const& Request)
		{
			const auto Targets = gtk::get_targets(Request);

			return
				has_target(Targets, target::vertical_block) ||
				has_target(Targets, target::ms_dev_column_select) ||
				(has_target(Targets,target::borland_ide_dev_block) && gtk::get_data(Request, target::borland_ide_dev_block).value_or(""s).starts_with('\2'));
		}

		bool set_formats(formats Formats)
		{
			return service::instance().run([Formats = std::move(Formats)](request& Request)
			{
				return gtk::set(Request, Formats);
			});
		}

		bool get_text(string& Data, bool const Vertical)
		{
			// Shared, because we might not wait for the end
			const auto Result = std::make_shared<std::optional<string>>();

			if (!service::instance().run([Result, Vertical](request const& Request)
			{
				if (!Vertical || is_vertical_block(Request))
					*Result = read_text(Request);

				if (*Result)
					return true;

				errno = ENODATA;
				return false;
			}))
				return false;

			Data = std::move(**Result);
			return true;
		}
	}

	bool open()
	{
		// Do not even start anything in a pure terminal
		if (const auto Name = getenv("DISPLAY"); !Name || !*Name)
		{
			errno = ENXIO;
			return false;
		}

		return service::instance().run([](request&){ return true; });
	}

	// The selection cannot be locked, so there is nothing to unlock
	bool close()
	{
		return true;
	}

	bool clear()
	{
		return service::instance().run([](request& Request){ return gtk::clear(Request); });
	}

	bool set_text(string_view const Str)
	{
		return set_formats(make_text_formats(Str));
	}

	bool set_vtext(string_view const Str)
	{
		return set_formats(make_vertical_text_formats(Str));
	}

	bool set_files(string_view const NamesData, bool const Move)
	{
		auto Formats = make_files_formats(NamesData, Move);
		return Formats && set_formats(std::move(*Formats));
	}

	bool get_text(string& Data)
	{
		return get_text(Data, false);
	}

	bool get_vtext(string& Data)
	{
		return get_text(Data, true);
	}

#ifdef ENABLE_TESTS
	namespace testing
	{
		class state
		{
		public:
			formats Formats;
		};

		state* capture()
		{
			const auto Result = std::make_shared<formats>();

			if (!service::instance().run([Result](request const& Request)
			{
				for (const auto& i: gtk::get_targets(Request))
				{
					// These are not data
					if (Request.stopped() || has_target({ "TARGETS"s, "MULTIPLE"s, "TIMESTAMP"s, "SAVE_TARGETS"s, "DELETE"s }, i))
						continue;

					const auto Selection = gtk::get_selection(Request, i);
					if (!Selection)
						continue;

					const auto Size = gtk_selection_data_get_length(Selection.get());
					const glib_ptr<char> Type(gdk_atom_name(gtk_selection_data_get_data_type(Selection.get())));
					if (Size < 0 || !Type)
						continue;

					Result->push_back(
					{
						.Target = i,
						.Data = std::make_shared<std::string const>(Size? std::string(static_cast<char const*>(static_cast<void const*>(gtk_selection_data_get_data(Selection.get()))), Size) : ""s),
						.Type = Type.get(),
						.UnitSize = gtk_selection_data_get_format(Selection.get())
					});
				}

				return true;
			}))
				return {};

			return std::make_unique<state>(*Result).release();
		}

		void restore(state* const State)
		{
			if (const std::unique_ptr<state> Ptr{ State }; Ptr && !Ptr->Formats.empty())
				set_formats(std::move(Ptr->Formats));
			else
				clear();
		}

		bool is_isolated()
		{
			const auto
				Name = getenv("DISPLAY"),
				TestName = getenv("FAR_TEST_CLIPBOARD_DISPLAY");

			return Name && *Name && TestName && Name == std::string_view(TestName);
		}
	}
#endif
}

#ifdef ENABLE_TESTS

#include "testing.hpp"

#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>

// Never touch the clipboard of the user
#define REQUIRE_ISOLATED_CLIPBOARD() \
	do \
	{ \
		if (!os::clipboard::testing::is_isolated()) \
			SKIP("Requires an isolated X server, see test_clipboard in makefile_gcc_linux"); \
	} \
	while (false)

namespace
{
	constexpr auto
		PeerReady = 100,
		PeerRelease = 101;

	// Nothing here waits forever
	constexpr auto PeerTimeout = 20s;

	bool read_byte(int const Descriptor, char& Byte)
	{
		pollfd Source{ Descriptor, POLLIN, 0 };
		return poll(&Source, 1, static_cast<int>(std::chrono::milliseconds(PeerTimeout).count())) == 1 && read(Descriptor, &Byte, 1) == 1;
	}

	// The process is always reaped. If it does not end by itself, it is killed.
	std::optional<int> reap(pid_t const Pid, std::chrono::milliseconds const Timeout)
	{
		int Status;

		for (const auto End = std::chrono::steady_clock::now() + Timeout; std::chrono::steady_clock::now() < End; std::this_thread::sleep_for(10ms))
		{
			if (const auto Result = waitpid(Pid, &Status, WNOHANG); Result == Pid)
				return Status;
			else if (Result < 0 && errno != EINTR)
				return {};
		}

		kill(Pid, SIGKILL);
		while (waitpid(Pid, &Status, 0) < 0 && errno == EINTR)
			;

		return {};
	}

	// One more X server, to do to it what the tests cannot do to the common one
	class x_server
	{
	public:
		NONCOPYABLE(x_server);

		x_server()
		{
			int Pipe[2];
			REQUIRE(pipe2(Pipe, O_CLOEXEC) == 0);
			const os::fs::detail::file_descriptor Read(Pipe[0]);
			os::fs::detail::file_descriptor Write(Pipe[1]);

			posix_spawn_file_actions_t Actions;
			REQUIRE(posix_spawn_file_actions_init(&Actions) == 0);
			SCOPE_EXIT{ posix_spawn_file_actions_destroy(&Actions); };
			REQUIRE(posix_spawn_file_actions_adddup2(&Actions, Pipe[1], PeerReady) == 0);

			std::string Args[]{ "Xvfb"s, "-displayfd"s, std::to_string(PeerReady), "-nolisten"s, "tcp"s };
			char* ArgsPtrs[]{ Args[0].data(), Args[1].data(), Args[2].data(), Args[3].data(), Args[4].data(), {} };
			REQUIRE(posix_spawnp(&m_Pid, "Xvfb", &Actions, {}, ArgsPtrs, environ) == 0);
			Write = {};

			for (char Char; read_byte(Read.native_handle(), Char) && Char != '\n';)
				m_Name += Char;

			if (m_Name.size() > 1)
				return;

			stop();
			FAIL("Xvfb did not start");
		}

		~x_server()
		{
			stop();
		}

		void stop()
		{
			if (!m_Pid)
				return;

			kill(m_Pid, SIGTERM);
			kill(m_Pid, SIGCONT);
			reap(std::exchange(m_Pid, 0), 5s);
		}

		void freeze() const
		{
			REQUIRE(kill(m_Pid, SIGSTOP) == 0);
		}

		void unfreeze() const
		{
			REQUIRE(kill(m_Pid, SIGCONT) == 0);
		}

		std::string const& name() const
		{
			return m_Name;
		}

	private:
		pid_t m_Pid{};
		std::string m_Name{ ':' };
	};

	// Another process: GTK does not use the X server to get its own data
	class peer
	{
	public:
		NONCOPYABLE(peer);

		explicit peer(const char* const TestName, std::vector<std::string> Environment = {})
		{
			// The first one wins
			std::vector<char*> EnvironmentPtrs;
			for (auto& i: Environment)
				EnvironmentPtrs.push_back(i.data());
			for (auto i = environ; *i; ++i)
				EnvironmentPtrs.push_back(*i);
			EnvironmentPtrs.push_back({});

			int Ready[2], Release[2];
			REQUIRE(pipe2(Ready, O_CLOEXEC) == 0);
			m_Ready = os::fs::detail::file_descriptor(Ready[0]);
			const os::fs::detail::file_descriptor ReadyWrite(Ready[1]);

			REQUIRE(pipe2(Release, O_CLOEXEC) == 0);
			const os::fs::detail::file_descriptor ReleaseRead(Release[0]);
			m_Release = os::fs::detail::file_descriptor(Release[1]);

			posix_spawn_file_actions_t Actions;
			REQUIRE(posix_spawn_file_actions_init(&Actions) == 0);
			SCOPE_EXIT{ posix_spawn_file_actions_destroy(&Actions); };

			REQUIRE(posix_spawn_file_actions_adddup2(&Actions, Ready[1], PeerReady) == 0);
			REQUIRE(posix_spawn_file_actions_adddup2(&Actions, Release[0], PeerRelease) == 0);

			std::string Args[]{ "peer"s, TestName, "--reporter"s, "compact"s };
			char* ArgsPtrs[]{ Args[0].data(), Args[1].data(), Args[2].data(), Args[3].data(), {} };
			REQUIRE(posix_spawn(&m_Pid, "/proc/self/exe", &Actions, {}, ArgsPtrs, EnvironmentPtrs.data()) == 0);
		}

		~peer()
		{
			if (m_Pid)
				reap(m_Pid, 0ms);
		}

		bool wait_ready() const
		{
			char Byte;
			return read_byte(m_Ready.native_handle(), Byte);
		}

		// To the next serve()
		bool proceed() const
		{
			return write(m_Release.native_handle(), "", 1) == 1;
		}

		bool finish()
		{
			m_Release = {};
			// Empty if it hangs
			const auto Status = reap(std::exchange(m_Pid, 0), PeerTimeout);
			CAPTURE(Status);
			CHECK(Status == 0);
			return Status == 0;
		}

	private:
		pid_t m_Pid{};
		os::fs::detail::file_descriptor m_Ready, m_Release;
	};

	bool run_peer(const char* const TestName)
	{
		return peer(TestName).finish();
	}

	std::vector<std::string> use_server(x_server const& Server)
	{
		return { "DISPLAY=" + Server.name(), "FAR_TEST_CLIPBOARD_DISPLAY=" + Server.name() };
	}

	// For the peers: tell the test that we are ready and wait until it does its part
	void serve()
	{
		REQUIRE(write(PeerReady, "", 1) == 1);
		pollfd Source{ PeerRelease, POLLIN, 0 };
		REQUIRE(poll(&Source, 1, static_cast<int>(std::chrono::milliseconds(PeerTimeout).count())) == 1);
		char Byte;
		REQUIRE(read(PeerRelease, &Byte, 1) >= 0);
	}

	std::optional<std::string> get_raw(std::string_view const Target)
	{
		const auto Result = std::make_shared<std::optional<std::string>>();

		// Otherwise it can still be in use
		if (!os::clipboard::service::instance().run([Result, Target = std::string(Target)](os::clipboard::request const& Request)
		{
			*Result = os::clipboard::gtk::get_data(Request, Target);
			return true;
		}))
			return {};

		return *Result;
	}

	bool set_raw(std::initializer_list<std::pair<std::string_view, std::string_view>> const Data)
	{
		os::clipboard::formats Formats;
		for (const auto& [Target, Value]: Data)
			Formats.push_back({ .Target{ Target }, .Data = std::make_shared<std::string const>(Value) });

		return os::clipboard::set_formats(std::move(Formats));
	}

	constexpr auto
		TestText = L"\0za\x017C\x00F3\x0142\x0107 \x1F600\0\r\n\tend"sv,
		TestExactText = L"/tmp/\xDCFF \xD800 name\0"sv,
		TestFiles = L"/tmp/a b\0/tmp/\x017C%#\n\xDCFF\0"sv;

	constexpr auto TestTextUtf8 = "\0za\xC5\xBC\xC3\xB3\xC5\x82\xC4\x87 \xF0\x9F\x98\x80\0\r\n\tend"sv;

	// More than one X11 request can carry
	string large_text()
	{
		string Result;
		for (const auto i: std::views::iota(0, 500'000))
			Result += static_cast<wchar_t>(i % 7? L'a' + i % 26 : 0x0105);

		return Result;
	}
}

TEST_CASE("platform.clipboard.formats")
{
	const auto data = [](os::clipboard::formats const& Formats, std::string_view const Target) -> std::optional<std::string>
	{
		const auto Iterator = std::ranges::find(Formats, Target, &os::clipboard::format::Target);
		return Iterator == Formats.cend()? std::optional<std::string>{} : *Iterator->Data;
	};

	{
		const auto Formats = os::clipboard::make_text_formats(TestText);
		REQUIRE(data(Formats, "UTF8_STRING"sv) == TestTextUtf8);
		REQUIRE(data(Formats, "text/plain;charset=utf-8"sv) == TestTextUtf8);
		REQUIRE(!data(Formats, os::clipboard::target::exact_text));
		REQUIRE(!data(Formats, os::clipboard::target::vertical_block));
	}

	{
		const auto Formats = os::clipboard::make_text_formats(TestExactText);
		REQUIRE(data(Formats, "UTF8_STRING"sv) == "/tmp/\xEF\xBF\xBD \xEF\xBF\xBD name\0"sv);
		REQUIRE(data(Formats, os::clipboard::target::exact_text).value().size() == TestExactText.size() * sizeof(wchar_t));
	}

	for (const auto Move: { false, true })
	{
		const auto Formats = os::clipboard::make_files_formats(TestFiles, Move);
		REQUIRE(Formats);
		REQUIRE(data(*Formats, "text/uri-list"sv) == "file:///tmp/a%20b\r\nfile:///tmp/%C5%BC%25%23%0A%FF\r\n"sv);
		REQUIRE(data(*Formats, "x-special/gnome-copied-files"sv) == (Move? "cut"s : "copy"s) + "\nfile:///tmp/a%20b\nfile:///tmp/%C5%BC%25%23%0A%FF");
		REQUIRE(data(*Formats, "application/x-kde-cutselection"sv) == (Move? "1"sv : "0"sv));
	}

	for (const auto& i: { L""sv, L"\0"sv, L"relative\0"sv, L"/tmp/a\0relative\0"sv, L"/tmp/\xD800\0"sv })
	{
		errno = 0;
		REQUIRE(!os::clipboard::make_files_formats(i, false));
		REQUIRE(errno == EINVAL);
	}

	const auto Eol = eol::system.str();
	REQUIRE(os::clipboard::uris_to_text("# comment\r\nfile:///tmp/a%20b\r\nfile://localhost/%FF\r\nsftp://host/a%20b\r\n\0"sv) == concat(L"/tmp/a b"sv, Eol, L"/\xDCFF"sv, Eol, L"sftp://host/a%20b"sv, Eol));
	REQUIRE(os::clipboard::uris_to_text(""sv).empty());
}

TEST_CASE("platform.clipboard.headless")
{
	if (getenv("DISPLAY"))
		SKIP("There is a display");

	errno = 0;
	REQUIRE(!os::clipboard::open());
	REQUIRE(errno == ENXIO);
}

TEST_CASE("platform.clipboard.x11.text")
{
	REQUIRE_ISOLATED_CLIPBOARD();

	REQUIRE(os::clipboard::open());

	string Str;

	for (const auto& i: { L""sv, L"a"sv, TestText, TestExactText })
	{
		REQUIRE(os::clipboard::set_text(i));
		REQUIRE(os::clipboard::get_text(Str));
		REQUIRE(Str == i);
		REQUIRE(!os::clipboard::get_vtext(Str));
		REQUIRE(errno == ENODATA);
	}

	REQUIRE(os::clipboard::set_text(TestText));
	REQUIRE(run_peer("platform.clipboard.peer.read_text"));

	REQUIRE(os::clipboard::set_text(TestExactText));
	REQUIRE(run_peer("platform.clipboard.peer.read_exact_text"));

	REQUIRE(os::clipboard::set_text({}));
	REQUIRE(run_peer("platform.clipboard.peer.read_empty_text"));

	REQUIRE(os::clipboard::set_text(large_text()));
	REQUIRE(run_peer("platform.clipboard.peer.read_large_text"));

	REQUIRE(os::clipboard::set_vtext(TestText));
	REQUIRE(run_peer("platform.clipboard.peer.read_vertical_text"));

	REQUIRE(os::clipboard::clear());
	REQUIRE(!os::clipboard::get_text(Str));
	REQUIRE(os::clipboard::close());
}

TEST_CASE("platform.clipboard.x11.files")
{
	REQUIRE_ISOLATED_CLIPBOARD();

	REQUIRE(os::clipboard::open());

	REQUIRE(os::clipboard::set_files(TestFiles, true));
	REQUIRE(run_peer("platform.clipboard.peer.read_files"));

	// An error does not change anything
	REQUIRE(!os::clipboard::set_files(L"relative\0"sv, false));
	REQUIRE(run_peer("platform.clipboard.peer.read_files"));

	REQUIRE(os::clipboard::clear());
}

TEST_CASE("platform.clipboard.x11.foreign")
{
	REQUIRE_ISOLATED_CLIPBOARD();

	REQUIRE(os::clipboard::open());

	const auto Eol = eol::system.str();
	string Str;

	{
		peer Peer("platform.clipboard.peer.own_text");
		REQUIRE(Peer.wait_ready());
		REQUIRE(os::clipboard::get_text(Str));
		REQUIRE(Str == L"a\0\x017C"sv);
		REQUIRE(!os::clipboard::get_vtext(Str));

		// It is not ours
		REQUIRE(os::clipboard::clear());
		REQUIRE(!os::clipboard::get_text(Str));
		REQUIRE(errno == ENODATA);
		REQUIRE(Peer.finish());
	}

	{
		peer Peer("platform.clipboard.peer.own_latin1");
		REQUIRE(Peer.wait_ready());
		REQUIRE(os::clipboard::get_text(Str));
		REQUIRE(Str == L"\x00F3"sv);
		REQUIRE(Peer.finish());
	}

	{
		peer Peer("platform.clipboard.peer.own_column");
		REQUIRE(Peer.wait_ready());
		REQUIRE(os::clipboard::get_vtext(Str));
		REQUIRE(Str == L"1\n2"sv);
		REQUIRE(Peer.finish());
	}

	{
		peer Peer("platform.clipboard.peer.own_files");
		REQUIRE(Peer.wait_ready());
		REQUIRE(os::clipboard::get_text(Str));
		REQUIRE(Str == concat(L"/tmp/a b"sv, Eol, L"/tmp/c"sv, Eol));

		// The data is gone with its owner
		REQUIRE(Peer.finish());
		REQUIRE(!os::clipboard::get_text(Str));
	}
}

TEST_CASE("platform.clipboard.x11.connection_lost")
{
	REQUIRE_ISOLATED_CLIPBOARD();

	x_server Server;
	peer Peer("platform.clipboard.peer.connection_lost", use_server(Server));
	REQUIRE(Peer.wait_ready());
	Server.stop();
	REQUIRE(Peer.finish());
}

TEST_CASE("platform.clipboard.x11.other_connection_lost")
{
	REQUIRE_ISOLATED_CLIPBOARD();

	x_server Server;
	peer Peer("platform.clipboard.peer.other_connection_lost", { "FAR_TEST_OTHER_DISPLAY=" + Server.name() });
	REQUIRE(Peer.wait_ready());
	Server.stop();
	REQUIRE(Peer.finish());
}

TEST_CASE("platform.clipboard.x11.frozen_server")
{
	REQUIRE_ISOLATED_CLIPBOARD();

	x_server Server;
	peer Peer("platform.clipboard.peer.frozen_server", use_server(Server));
	REQUIRE(Peer.wait_ready());
	Server.freeze();
	REQUIRE(Peer.proceed());
	REQUIRE(Peer.wait_ready());
	Server.unfreeze();
	REQUIRE(Peer.finish());
}

TEST_CASE("platform.clipboard.x11.frozen_server_exit")
{
	REQUIRE_ISOLATED_CLIPBOARD();

	x_server Server;
	peer Peer("platform.clipboard.peer.own_text", use_server(Server));
	REQUIRE(Peer.wait_ready());
	Server.freeze();
	REQUIRE(Peer.finish());
}

// Hidden, these are run by the tests above in another process

TEST_CASE("platform.clipboard.peer.read_text", "[.]")
{
	REQUIRE_ISOLATED_CLIPBOARD();

	REQUIRE(os::clipboard::open());
	REQUIRE(get_raw("UTF8_STRING"sv) == TestTextUtf8);
	REQUIRE(get_raw("text/plain;charset=utf-8"sv) == TestTextUtf8);
	REQUIRE(!get_raw("text/uri-list"sv));

	string Str;
	REQUIRE(os::clipboard::get_text(Str));
	REQUIRE(Str == TestText);
	REQUIRE(!os::clipboard::get_vtext(Str));
}

TEST_CASE("platform.clipboard.peer.read_exact_text", "[.]")
{
	REQUIRE_ISOLATED_CLIPBOARD();

	string Str;
	REQUIRE(os::clipboard::open());
	REQUIRE(os::clipboard::get_text(Str));
	REQUIRE(Str == TestExactText);
}

TEST_CASE("platform.clipboard.peer.read_empty_text", "[.]")
{
	REQUIRE_ISOLATED_CLIPBOARD();

	auto Str = L"a"s;
	REQUIRE(os::clipboard::open());
	REQUIRE(os::clipboard::get_text(Str));
	REQUIRE(Str.empty());
}

TEST_CASE("platform.clipboard.peer.read_large_text", "[.]")
{
	REQUIRE_ISOLATED_CLIPBOARD();

	string Str;
	REQUIRE(os::clipboard::open());
	REQUIRE(os::clipboard::get_text(Str));
	const auto IsEqual = Str == large_text();
	REQUIRE(IsEqual);
}

TEST_CASE("platform.clipboard.peer.read_vertical_text", "[.]")
{
	REQUIRE_ISOLATED_CLIPBOARD();

	REQUIRE(os::clipboard::open());
	REQUIRE(get_raw("UTF8_STRING"sv) == TestTextUtf8);
	REQUIRE(get_raw("FAR_VerticalBlock_Unicode"sv) == "\0\0\0\0"sv);
	REQUIRE(get_raw("MSDEVColumnSelect"sv) == "\0\0\0\0"sv);
	REQUIRE(get_raw("Borland IDE Block Type"sv) == "\2"sv);

	string Str;
	REQUIRE(os::clipboard::get_vtext(Str));
	REQUIRE(Str == TestText);
	REQUIRE(os::clipboard::get_text(Str));
	REQUIRE(Str == TestText);
}

TEST_CASE("platform.clipboard.peer.read_files", "[.]")
{
	REQUIRE_ISOLATED_CLIPBOARD();

	REQUIRE(os::clipboard::open());
	REQUIRE(get_raw("text/uri-list"sv) == "file:///tmp/a%20b\r\nfile:///tmp/%C5%BC%25%23%0A%FF\r\n"sv);
	REQUIRE(get_raw("x-special/gnome-copied-files"sv) == "cut\nfile:///tmp/a%20b\nfile:///tmp/%C5%BC%25%23%0A%FF"sv);
	REQUIRE(get_raw("application/x-kde-cutselection"sv) == "1"sv);

	const auto Eol = eol::system.str();
	string Str;
	REQUIRE(os::clipboard::get_text(Str));
	REQUIRE(Str == concat(L"/tmp/a b"sv, Eol, L"/tmp/\x017C%#\n\xDCFF"sv, Eol));
}

TEST_CASE("platform.clipboard.peer.own_text", "[.]")
{
	REQUIRE_ISOLATED_CLIPBOARD();

	REQUIRE(os::clipboard::open());
	REQUIRE(set_raw({ { "UTF8_STRING"sv, "a\0\xC5\xBC\0"sv } }));
	serve();
}

TEST_CASE("platform.clipboard.peer.own_latin1", "[.]")
{
	REQUIRE_ISOLATED_CLIPBOARD();

	REQUIRE(os::clipboard::open());
	REQUIRE(set_raw({ { "STRING"sv, "\xF3"sv } }));
	serve();
}

TEST_CASE("platform.clipboard.peer.own_column", "[.]")
{
	REQUIRE_ISOLATED_CLIPBOARD();

	REQUIRE(os::clipboard::open());
	REQUIRE(set_raw({ { "UTF8_STRING"sv, "1\n2"sv }, { "Borland IDE Block Type"sv, "\2"sv } }));
	serve();
}

TEST_CASE("platform.clipboard.peer.own_files", "[.]")
{
	REQUIRE_ISOLATED_CLIPBOARD();

	REQUIRE(os::clipboard::open());
	REQUIRE(set_raw({ { "x-special/gnome-copied-files"sv, "copy\nfile:///tmp/a%20b\nfile:///tmp/c"sv } }));
	serve();
}

TEST_CASE("platform.clipboard.peer.connection_lost", "[.]")
{
	REQUIRE_ISOLATED_CLIPBOARD();

	string Str;
	REQUIRE(os::clipboard::open());
	REQUIRE(os::clipboard::set_text(L"a"sv));
	REQUIRE(os::clipboard::get_text(Str));

	serve();

	// We are still here, and nothing pretends to work
	REQUIRE(!os::clipboard::set_text(L"b"sv));
	REQUIRE(errno == ENOTCONN);
	REQUIRE(!os::clipboard::open());
	REQUIRE(errno == ENOTCONN);
}

TEST_CASE("platform.clipboard.peer.other_connection_lost", "[.]")
{
	REQUIRE_ISOLATED_CLIPBOARD();

	// As if it was in a plugin: its connection and handlers have nothing to do with ours
	static std::atomic<Display*> Lost;
	static std::atomic<int> Errors;
	XSetErrorHandler([](Display*, XErrorEvent*){ ++Errors; return 0; });
	XSetIOErrorHandler([](Display* const XDisplay){ Lost = XDisplay; return 0; });

	const auto Name = getenv("FAR_TEST_OTHER_DISPLAY");
	REQUIRE(Name);
	const auto Other = XOpenDisplay(Name);
	REQUIRE(Other);
	XSetIOErrorExitHandler(Other, [](Display*, void*){}, {});

	REQUIRE(os::clipboard::open());
	REQUIRE(os::clipboard::set_text(L"a"sv));

	// There is no such window
	XMapWindow(Other, 1);
	XSync(Other, false);
	REQUIRE(Errors == 1);

	serve();

	XSync(Other, false);
	REQUIRE(Lost == Other);

	string Str;
	REQUIRE(os::clipboard::get_text(Str));
	REQUIRE(Str == L"a"sv);
	REQUIRE(os::clipboard::set_text(L"b"sv));
}

TEST_CASE("platform.clipboard.peer.frozen_server", "[.]")
{
	REQUIRE_ISOLATED_CLIPBOARD();

	REQUIRE(os::clipboard::open());
	REQUIRE(os::clipboard::set_text(L"a"sv));

	serve();

	REQUIRE(!os::clipboard::set_text(L"b"sv));
	REQUIRE(errno == ETIMEDOUT);
	REQUIRE(!os::clipboard::clear());
	REQUIRE(errno == ETIMEDOUT);

	serve();

	// What has failed must not happen later
	string Str;
	REQUIRE(os::clipboard::get_text(Str));
	REQUIRE(Str == L"a"sv);
	REQUIRE(os::clipboard::set_text(L"c"sv));
}
#endif
#endif
#endif
