/*
string_sort.cpp

*/
/*
Copyright © 2018 Far Group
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
#include "string_sort.hpp"

// Internal:
#include "string_utils.hpp"

// Platform:
#include "platform.imports.hpp"

// Common:

// External:
#ifndef _WIN32
#include <unicode/ucol.h>
#include <unicode/uchar.h>
#endif

//----------------------------------------------------------------------------

static std::strong_ordering per_char_compare(const string_view Str1, const string_view Str2, const auto Comparer)
{
	std::pair
		Iterator{ Str1.cbegin(), Str2.cbegin() },
		End{ Str1.cend(), Str2.cend() };

	while (Iterator.first != End.first && Iterator.second != End.second)
	{
		if (const auto Result = Comparer(Iterator.first, End.first, Iterator.second, End.second); !std::is_eq(Result))
			return Result;
	}

	if (Iterator == End)
	{
		const auto Size1 = Iterator.first - Str1.cbegin();
		const auto Size2 = Iterator.second - Str2.cbegin();

		return Size1 <=> Size2;
	}

	return Iterator.first == End.first? std::strong_ordering::less : std::strong_ordering::greater;
}

struct numeric_comparer
{
	auto operator()(string_view::const_iterator& It1, string_view::const_iterator const End1, string_view::const_iterator& It2, string_view::const_iterator const End2) const
	{
		const auto IsZero = [](wchar_t Char) { return Char == L'0'; };

		const auto Begin1 = It1;
		const auto Begin2 = It2;

		It1 = std::find_if_not(It1, End1, IsZero);
		It2 = std::find_if_not(It2, End2, IsZero);

		// 00 is less than 0 in Windows numeric sort implementation
		const auto ZerosResult = It2 - Begin2 <=> It1 - Begin1;

		if (It1 == End1 && It2 == End2)
			return ZerosResult;

		auto Result = std::strong_ordering::equal;
		while (It1 != End1 && It2 != End2 && std::iswdigit(*It1) && std::iswdigit(*It2))
		{
			if (std::is_eq(Result) && *It1 != *It2)
				Result = *It1 <=> *It2;

			++It1;
			++It2;
		}

		const auto EndOrNonDigit1 = It1 == End1 || !std::iswdigit(*It1);
		const auto EndOrNonDigit2 = It2 == End2 || !std::iswdigit(*It2);

		if (EndOrNonDigit1 && EndOrNonDigit2)
			return std::is_eq(Result)? ZerosResult : Result;

		return EndOrNonDigit1? std::strong_ordering::less : std::strong_ordering::greater;
	}
};

struct ordinal_comparer
{
	auto operator()(wchar_t const Char1, wchar_t const Char2) const
	{
		return Char1 <=> Char2;
	}

	static constexpr bool ignore_case = false;
};

struct ordinal_comparer_icase
{
	auto operator()(wchar_t const Char1, wchar_t const Char2) const
	{
		if (Char1 == Char2)
			return std::strong_ordering::equal;

		wchar_t Buffer[]{ Char1, Char2 };
		inplace::upper(Buffer);

		return ordinal_comparer{}(Buffer[0], Buffer[1]);
	}

	static constexpr bool ignore_case = true;
};

#ifdef _WIN32
static auto windows_to_std(int const Value)
{
	switch (Value)
	{
	case CSTR_LESS_THAN:     return std::strong_ordering::less;
	case CSTR_EQUAL:         return std::strong_ordering::equal;
	case CSTR_GREATER_THAN:  return std::strong_ordering::greater;
	default:
		std::unreachable();
	}
}
#endif

template<typename Comparer>
static auto compare_ordinal_t(const string_view Str1, const string_view Str2)
{
#ifdef _WIN32
	if (os::imports.CompareStringOrdinal)
	{
		if (const auto Result = os::imports.CompareStringOrdinal(Str1.data(), static_cast<int>(Str1.size()), Str2.data(), static_cast<int>(Str2.size()), Comparer::ignore_case))
			return windows_to_std(Result);
	}
#endif

	return std::lexicographical_compare_three_way(ALL_CONST_RANGE(Str1), ALL_CONST_RANGE(Str2), Comparer{});
}

static auto compare_ordinal(const string_view Str1, const string_view Str2)
{
	return compare_ordinal_t<ordinal_comparer>(Str1, Str2);
}

static auto compare_ordinal_icase(const string_view Str1, const string_view Str2)
{
	return compare_ordinal_t<ordinal_comparer_icase>(Str1, Str2);
}

template<typename Comparer>
static auto compare_numeric_t(const string_view Str1, const string_view Str2)
{
	return per_char_compare(Str1, Str2, [](string_view::const_iterator& It1, string_view::const_iterator const End1, string_view::const_iterator& It2, string_view::const_iterator const End2)
	{
		return std::iswdigit(*It1) && std::iswdigit(*It2)?
			numeric_comparer{}(It1, End1, It2, End2) :
			Comparer{}(*It1++, *It2++);
	});
}

static auto compare_ordinal_numeric(const string_view Str1, const string_view Str2)
{
	return compare_numeric_t<ordinal_comparer>(Str1, Str2);
}

static auto compare_ordinal_numeric_icase(const string_view Str1, const string_view Str2)
{
	return compare_numeric_t<ordinal_comparer_icase>(Str1, Str2);
}

#ifdef _WIN32
static const auto& create_alt_sort_table()
{
	static_assert(sizeof(wchar_t) == 2, "4 GB for a sort table is too much, rewrite it.");
	static const auto TableSize = std::numeric_limits<wchar_t>::max() + 1;
	static wchar_t alt_sort_table[TableSize];

	const auto Iota = std::views::iota(0, TableSize);
	std::vector<wchar_t> chars(ALL_CONST_RANGE(Iota));
	std::ranges::sort(chars | std::views::drop(1), [](wchar_t a, wchar_t b)
	{
		if (const auto Result = CompareString(LOCALE_INVARIANT, 0, &a, 1, &b, 1))
			return std::is_lt(windows_to_std(Result));

		return a < b;
	});

	int
		u_beg = std::numeric_limits<wchar_t>::min(),
		u_end = std::numeric_limits<wchar_t>::max();

	for (const auto ic: std::views::iota(0, TableSize))
	{
		if (chars[ic] == L'a')
		{
			u_beg = ic;
			break;
		}
		alt_sort_table[chars[ic]] = static_cast<wchar_t>(ic);
	}

	for (int ic = u_end; ic > u_beg; --ic)
	{
		if (is_upper(chars[ic]))
		{
			u_end = ic;
			break;
		}
		alt_sort_table[chars[ic]] = static_cast<wchar_t>(ic);
	}
	assert(u_beg > std::numeric_limits<wchar_t>::min() && u_beg < u_end && u_end < std::numeric_limits<wchar_t>::max());

	int cc = u_beg;
	for (const auto ic: std::views::iota(u_beg, u_end + 1)) // uppercase first
	{
		if (is_upper(chars[ic]))
			alt_sort_table[chars[ic]] = static_cast<wchar_t>(cc++);
	}

	for (const auto ic: std::views::iota(u_beg, u_end + 1)) // then not uppercase
	{
		if (!is_upper(chars[ic]))
			alt_sort_table[chars[ic]] = static_cast<wchar_t>(cc++);
	}
	assert(cc == u_end+1);
	return alt_sort_table;
}

struct invariant_comparer
{
	auto operator()(wchar_t const Char1, wchar_t const Char2) const
	{
		if (Char1 == Char2)
			return std::strong_ordering::equal;

		static const auto& SortTable = create_alt_sort_table();
		return SortTable[Char1] <=> SortTable[Char2];
	}
};

struct invariant_comparer_icase
{
	auto operator()(wchar_t const Char1, wchar_t const Char2) const
	{
		if (Char1 == Char2)
			return std::strong_ordering::equal;

		wchar_t Buffer[]{ Char1, Char2 };
		inplace::upper(Buffer);

		return invariant_comparer{}(Buffer[0], Buffer[1]);
	}
};

#else

using collator_ptr = std::unique_ptr<UCollator, decltype(&ucol_close)>;

static collator_ptr make_collator(const char* Locale, bool CaseSensitive, bool Numeric)
{
	UErrorCode Error = U_ZERO_ERROR;
	collator_ptr Result(ucol_open(Locale, &Error), &ucol_close);
	if (U_FAILURE(Error))
		throw std::runtime_error(u_errorName(Error));

	ucol_setAttribute(Result.get(), UCOL_STRENGTH, CaseSensitive? UCOL_TERTIARY : UCOL_SECONDARY, &Error);
	ucol_setAttribute(Result.get(), UCOL_NUMERIC_COLLATION, Numeric? UCOL_ON : UCOL_OFF, &Error);
	ucol_setAttribute(Result.get(), UCOL_NORMALIZATION_MODE, UCOL_ON, &Error);
	if (U_FAILURE(Error))
		throw std::runtime_error(u_errorName(Error));

	return Result;
}

static bool valid_character(wchar_t Char)
{
	const auto Code = static_cast<uint32_t>(Char);
	return Code <= 0x10ffff && (Code < 0xd800 || Code > 0xdfff);
}

static auto to_utf16(string_view Str)
{
	std::u16string Result;
	Result.reserve(Str.size());
	for (const auto Char: Str)
	{
		const auto Code = static_cast<uint32_t>(Char);
		if (Code <= 0xffff)
			Result += static_cast<char16_t>(Code);
		else
		{
			Result += static_cast<char16_t>(0xd800 + ((Code - 0x10000) >> 10));
			Result += static_cast<char16_t>(0xdc00 + (Code & 0x3ff));
		}
	}
	return Result;
}

static auto compare_icu(const UCollator* Collator, string_view Str1, string_view Str2)
{
	const auto Left = to_utf16(Str1);
	const auto Right = to_utf16(Str2);
	return ucol_strcoll(Collator, Left.data(), static_cast<int32_t>(Left.size()), Right.data(), static_cast<int32_t>(Right.size())) <=> UCOL_EQUAL;
}

struct invariant_comparer
{
	auto operator()(wchar_t Char1, wchar_t Char2) const
	{
		if (Char1 == Char2)
			return std::strong_ordering::equal;

		// Like the Windows invariant table, put uppercase letters before
		// lowercase letters, even when the letters themselves differ.
		const auto group = [](wchar_t Char)
		{
			if (!valid_character(Char))
				return 4;
			// A numeric run must have the same ordering against any other
			// character regardless of its first digit (e.g. 2, 1½, 10).
			if (std::iswdigit(Char))
				return 1;
			if (!is_alpha(Char))
				return 0;
			return is_upper(Char)? 2 : 3;
		};
		const auto Group = group(Char1);
		if (const auto Result = Group <=> group(Char2); !std::is_eq(Result))
			return Result;

		if (Group == 1 || Group == 4)
			return Char1 <=> Char2;

		static const auto Collator = make_collator("root", true, false);
		const auto Result = compare_icu(Collator.get(), { &Char1, 1 }, { &Char2, 1 });
		return std::is_eq(Result)? Char1 <=> Char2 : Result;
	}
};

struct invariant_comparer_icase
{
	auto operator()(wchar_t Char1, wchar_t Char2) const
	{
		return invariant_comparer{}(upper(Char1), upper(Char2));
	}
};
#endif

static auto compare_invariant(const string_view Str1, const string_view Str2)
{
	return std::lexicographical_compare_three_way(ALL_CONST_RANGE(Str1), ALL_CONST_RANGE(Str2), invariant_comparer{});
}

static auto compare_invariant_icase(const string_view Str1, const string_view Str2)
{
	return std::lexicographical_compare_three_way(ALL_CONST_RANGE(Str1), ALL_CONST_RANGE(Str2), invariant_comparer_icase{});
}

static auto compare_invariant_numeric(const string_view Str1, const string_view Str2)
{
	return compare_numeric_t<invariant_comparer>(Str1, Str2);
}

static auto compare_invariant_numeric_icase(const string_view Str1, const string_view Str2)
{
	return compare_numeric_t<invariant_comparer_icase>(Str1, Str2);
}

#ifdef _WIN32
static auto compare_natural_base(const string_view Str1, const string_view Str2, const bool Numeric, const bool CaseSensitive)
{
	static const auto Windows7OrGreater = IsWindows7OrGreater();
	static const auto WindowsVistaOrGreater = Windows7OrGreater || IsWindowsVistaOrGreater();

	static const DWORD CaseFlags[][2]
	{
		{ NORM_IGNORECASE,       0 },
		{ LINGUISTIC_IGNORECASE, NORM_LINGUISTIC_CASING }
	};

	auto Flags = SORT_STRINGSORT | CaseFlags[WindowsVistaOrGreater][CaseSensitive];

	if (Numeric)
	{
		if (Windows7OrGreater)
		{
			Flags |= SORT_DIGITSASNUMBERS;
		}
		else
		{
			// BUGBUG can we implement a linguistic numeric sort manually?
			return (CaseSensitive? compare_invariant_numeric : compare_invariant_numeric_icase)(Str1, Str2);
		}
	}

	if (const auto Result = CompareString(LOCALE_USER_DEFAULT, Flags, Str1.data(), static_cast<int>(Str1.size()), Str2.data(), static_cast<int>(Str2.size())))
		return windows_to_std(Result);

	static constexpr decltype(&string_sort::compare) FallbackComparers[2][2]
	{
		{ compare_invariant_icase,         compare_invariant },
		{ compare_invariant_numeric_icase, compare_invariant_numeric },
	};

	return FallbackComparers[Numeric][CaseSensitive](Str1, Str2);
}

#else

static const char* user_locale()
{
	for (const auto Variable: { "LC_ALL", "LC_COLLATE", "LANG" })
	{
		if (const auto Value = std::getenv(Variable); Value && *Value)
			return Value;
	}
	return "root";
}

// ICU considers different amounts of leading zeroes equal. Use a separate
// key for each string, so even ignorable characters cannot break transitivity.
static std::vector<size_t> zero_counts(string_view Str)
{
	std::vector<size_t> Counts;
	for (size_t Pos = 0; Pos != Str.size();)
	{
		if (!u_isdigit(Str[Pos]))
		{
			++Pos;
			continue;
		}

		const auto Start = Pos;
		while (Pos != Str.size() && u_charDigitValue(Str[Pos]) == 0)
			++Pos;

		Counts.emplace_back(Pos - Start);
		while (Pos != Str.size() && u_isdigit(Str[Pos]))
			++Pos;
	}
	return Counts;
}

template<bool Numeric, bool CaseSensitive>
static auto compare_natural_base(string_view Str1, string_view Str2)
{
	if (Str1 == Str2)
		return std::strong_ordering::equal;

	// Far represents undecodable bytes by lone surrogates. Give such names
	// their own range, rather than switching the ordering for individual pairs.
	const auto Valid1 = std::ranges::all_of(Str1, valid_character);
	const auto Valid2 = std::ranges::all_of(Str2, valid_character);
	if (Valid1 != Valid2)
		return Valid2 <=> Valid1;

	if (!Valid1)
	{
		if constexpr (Numeric)
			return (CaseSensitive? compare_ordinal_numeric : compare_ordinal_numeric_icase)(Str1, Str2);
		else
			return (CaseSensitive? compare_ordinal : compare_ordinal_icase)(Str1, Str2);
	}

	static const auto Collator = make_collator(user_locale(), CaseSensitive, Numeric);
	const auto Result = compare_icu(Collator.get(), Str1, Str2);
	if constexpr (Numeric)
	{
		if (std::is_eq(Result))
			return zero_counts(Str2) <=> zero_counts(Str1);
	}
	return Result;
}
#endif

#ifdef _WIN32
static auto compare_natural(const string_view Str1, const string_view Str2)
{
	return compare_natural_base(Str1, Str2, false, true);
}

static auto compare_natural_icase(const string_view Str1, const string_view Str2)
{
	return compare_natural_base(Str1, Str2, false, false);
}

static auto compare_natural_numeric(const string_view Str1, const string_view Str2)
{
	return compare_natural_base(Str1, Str2, true, true);
}

static auto compare_natural_numeric_icase(const string_view Str1, const string_view Str2)
{
	return compare_natural_base(Str1, Str2, true, false);
}

static auto DefaultComparer = IsWindows7OrGreater()? compare_natural_numeric_icase : compare_natural_icase;

#else
static auto DefaultComparer = compare_natural_base<true, false>;
#endif

std::strong_ordering string_sort::compare(const string_view Str1, const string_view Str2)
{
	return DefaultComparer(Str1, Str2);
}

void string_sort::adjust_comparer(size_t const Collation, bool const CaseSensitive, bool const DigitsAsNumbers)
{
	static const decltype(&compare) Comparers[][2][2]
	{
		{
			{ compare_ordinal_icase,           compare_ordinal },
			{ compare_ordinal_numeric_icase,   compare_ordinal_numeric },
		},
		{
			{ compare_invariant_icase,         compare_invariant },
			{ compare_invariant_numeric_icase, compare_invariant_numeric },
		},
		{
#ifdef _WIN32
			{ compare_natural_icase,           compare_natural },
			{ compare_natural_numeric_icase,   compare_natural_numeric },
#else
			{ compare_natural_base<false, false>, compare_natural_base<false, true> },
			{ compare_natural_base<true, false>,  compare_natural_base<true, true> },
#endif
		},
	};

	const auto CollationIndex = std::clamp(Collation, 0uz, std::size(Comparers) - 1uz);

	DefaultComparer = Comparers[CollationIndex][DigitsAsNumbers][CaseSensitive];
}

bool string_sort::ordinal::less_icase_t::operator()(string_view Str1, string_view Str2) const
{
	return std::is_lt(compare_ordinal_icase(Str1, Str2));
}

std::strong_ordering string_sort::ordinal::compare_icase(string_view const Str1, string_view const Str2)
{
	return compare_ordinal_icase(Str1, Str2);
}

std::strong_ordering string_sort::ordinal::compare_numeric(string_view const Str1, string_view const Str2)
{
	return compare_ordinal_numeric(Str1, Str2);
}

#ifdef ENABLE_TESTS

#include "testing.hpp"
#include "common/scope_exit.hpp"

TEST_CASE("strings.sorting")
{
	constexpr auto
		lt = std::strong_ordering::less,
		eq = std::strong_ordering::equal,
		gt = std::strong_ordering::greater;

	static const struct
	{
		string_view Str1, Str2;
		std::strong_ordering CaseResult, IcaseResult;
	}
	Tests[]
	{
		{ {},          {},                eq, eq, },
		{ {},          L"a"sv,            lt, lt, },
		{ L"a"sv,      L"a"sv,            eq, eq, },
		{ L"a"sv,      L"A"sv,            gt, eq, },

		{ L"0"sv,      L"1"sv,            lt, lt, },
		{ L"0"sv,      L"00"sv,           gt, gt, },
		{ L"1"sv,      L"00"sv,           gt, gt, },
		{ L"10"sv,     L"1"sv,            gt, gt, },
		{ L"10"sv,     L"2"sv,            gt, gt, },
		{ L"10"sv,     L"0100"sv,         lt, lt, },
		{ L"1"sv,      L"001"sv,          gt, gt, },

		{ L"10a"sv,    L"2b"sv,           gt, gt, },
		{ L"10a"sv,    L"0100b"sv,        lt, lt, },
		{ L"a1a"sv,    L"a001a"sv,        gt, gt, },
		{ L"a1b2c"sv,  L"a1b2c"sv,        eq, eq, },
		{ L"a01b2c"sv, L"a1b002c"sv,      lt, lt, },
		{ L"a01b3c"sv, L"a1b002"sv,       lt, lt, },

		{ L"10"sv,     L"01"sv,           gt, gt, },
		{ L"01"sv,     L"01"sv,           eq, eq, },

		{ L"A1"sv,     L"a2"sv,           lt, lt, },
		{ L"a1"sv,     L"A2"sv,           gt, lt, },
	};

	const auto invert = [&](std::strong_ordering const Result)
	{
		return Result == lt? gt : Result == gt? lt : eq;
	};

	for (const auto& i: Tests)
	{
		REQUIRE(compare_ordinal_numeric(i.Str1, i.Str2) == i.CaseResult);
		REQUIRE(compare_ordinal_numeric_icase(i.Str1, i.Str2) == i.IcaseResult);
		REQUIRE(invert(compare_ordinal_numeric(i.Str2, i.Str1)) == i.CaseResult);
		REQUIRE(invert(compare_ordinal_numeric_icase(i.Str2, i.Str1)) == i.IcaseResult);

		REQUIRE(compare_invariant_numeric(i.Str1, i.Str2) == i.CaseResult);
		REQUIRE(compare_invariant_numeric_icase(i.Str1, i.Str2) == i.IcaseResult);
		REQUIRE(invert(compare_invariant_numeric(i.Str2, i.Str1)) == i.CaseResult);
		REQUIRE(invert(compare_invariant_numeric_icase(i.Str2, i.Str1)) == i.IcaseResult);
	}
}

#ifndef _WIN32
TEST_CASE("strings.sorting.posix.options")
{
	const auto Previous = DefaultComparer;
	SCOPE_EXIT{ DefaultComparer = Previous; };

	for (size_t Collation: { 0uz, 1uz, 2uz, 99uz })
	{
		for (bool CaseSensitive: { false, true })
		{
			for (bool Numeric: { false, true })
			{
				string_sort::adjust_comparer(Collation, CaseSensitive, Numeric);
				REQUIRE(std::is_eq(string_sort::compare(L"Żółć"sv, L"żÓŁĆ"sv)) == !CaseSensitive);
				REQUIRE(std::is_lt(string_sort::compare(L"plik2.txt"sv, L"plik10.txt"sv)) == Numeric);
				REQUIRE(std::is_lt(string_sort::compare(L"plik001"sv, L"plik01"sv)));
				REQUIRE(std::is_lt(string_sort::compare(L"plik01"sv, L"plik1"sv)));
				REQUIRE(std::is_lt(string_sort::compare({}, L"plik1"sv)));
				REQUIRE(std::is_lt(string_sort::compare(L"plik1"sv, L"plik1a"sv)));
			}
		}
	}

	string_sort::adjust_comparer(0, true, false);
	REQUIRE(std::is_gt(string_sort::compare(L"ą"sv, L"b"sv)));
	string_sort::adjust_comparer(1, true, false);
	REQUIRE(std::is_lt(string_sort::compare(L"ą"sv, L"b"sv)));
	REQUIRE(std::is_lt(string_sort::compare(L"B"sv, L"a"sv)));
	string_sort::adjust_comparer(2, false, false);
	REQUIRE(std::is_eq(string_sort::compare(L"ą"sv, L"a\u0328"sv)));
	REQUIRE(!std::is_eq(string_sort::compare(L"ż"sv, L"😀"sv)));
}

TEST_CASE("strings.sorting.posix.polish")
{
	const auto Polish = make_collator("pl_PL.UTF-8", false, true);
	const auto Alphabet = L"aąbcćdeęfghijklłmnńoóprsśtuwyzźż"sv;
	for (size_t i = 1; i < Alphabet.size(); ++i)
		REQUIRE(std::is_lt(compare_icu(Polish.get(), Alphabet.substr(i - 1, 1), Alphabet.substr(i, 1))));

	REQUIRE(std::is_lt(compare_icu(Polish.get(), L"Żółć2"sv, L"żółć10"sv)));
	REQUIRE(std::is_eq(compare_icu(Polish.get(), L"Ą"sv, L"a\u0328"sv)));
}

TEST_CASE("strings.sorting.posix.order")
{
	const auto Previous = DefaultComparer;
	SCOPE_EXIT{ DefaultComparer = Previous; };

	const string Raw1{ L'a', static_cast<wchar_t>(0xdc80) };
	const string Raw2{ L'a', static_cast<wchar_t>(0xdcff) };
	const string_view Names[]
	{
		{}, L"0"sv, L"00"sv, L"012"sv, L"12"sv, L"2"sv, L"10"sv, L"2a"sv, L"2A"sv, L"½"sv, L"١"sv,
		L"a"sv, L"A"sv, L"ą"sv, L"a\u0328"sv, L"B"sv, L"z"sv, L"ź"sv, L"ż"sv,
		L"😀"sv, L"a\0b"sv, L"\u200b"sv, Raw1, Raw2, L"a�"sv,
	};
	for (size_t Collation: { 0uz, 1uz, 2uz })
	{
		for (bool CaseSensitive: { false, true })
		{
			for (bool Numeric: { false, true })
			{
				string_sort::adjust_comparer(Collation, CaseSensitive, Numeric);
				REQUIRE(std::is_lt(string_sort::compare(Raw1, Raw2)));
				REQUIRE(!std::is_eq(string_sort::compare(Raw1, L"a�"sv)));

				for (const auto A: Names)
				{
					for (const auto B: Names)
					{
						const auto AB = string_sort::compare(A, B);
						REQUIRE(string_sort::ordering_as_int(AB) == -string_sort::ordering_as_int(string_sort::compare(B, A)));
						for (const auto C: Names)
						{
							const auto BC = string_sort::compare(B, C);
							if (std::is_eq(AB))
								REQUIRE(string_sort::compare(A, C) == BC);
							else if (std::is_lt(AB) && std::is_lt(BC))
								REQUIRE(std::is_lt(string_sort::compare(A, C)));
						}
					}
				}
			}
		}
	}
}
#endif
#endif
