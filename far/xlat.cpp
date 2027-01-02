/*
xlat.cpp

XLat - перекодировка

*/
/*
Copyright © 1996 Eugene Roshal
Copyright © 2000 Far Group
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
#include "xlat.hpp"

// Internal:
#include "config.hpp"
#include "global.hpp"
#ifdef _WIN32
#include "console.hpp"
#include "configdb.hpp"
#include "log.hpp"
#endif

// Platform:

// Common:
#include "common/enum_tokens.hpp"

// External:

//----------------------------------------------------------------------------

// Only Windows provides layout handles and a way to switch them.
#ifdef _WIN32
void xlat_initialize()
{
	auto& XLat = Global->Opt->XLat;

	if (XLat.strLayouts.empty())
		return;

	size_t I = 0;
	for (const auto& i: enum_tokens(XLat.strLayouts.Get(), L";"sv))
	{
		if (i.empty())
			continue;

		if (const auto Hkl = os::make_hkl(i); Hkl)
		{
			XLat.Layouts[I] = Hkl;
			++I;

			if (I >= std::size(XLat.Layouts))
				break;
		}
		else
		{
			LOGWARNING(L"Unsupported layout: {}"sv, i);
		}
	}

	if (I < 2) // если указано меньше двух - "отключаем" эту
		XLat.Layouts[0] = nullptr;
}
#endif

static void convert_text(std::span<wchar_t> Data, const std::array<string_view, 2>& Tables, const std::array<string_view, 3>& Rules, string_view NamedRules)
{
	// Use the last matched table, or the third set of rules before any match.
	size_t Language = 2;
	const auto Length = std::min(Tables[0].size(), Tables[1].size());
	for (auto& Char: Data)
	{
		bool Matched = false;
		for (size_t i = 0; i != Length; ++i)
		{
			if (Char == Tables[1][i])
				Language = 1;
			else if (Char == Tables[0][i])
				Language = 0;
			else
				continue;

			Char = Tables[1 - Language][i];
			Matched = true;
			break;
		}

		if (Matched)
			continue;

		const auto Pairs = NamedRules.empty()? Rules[Language] : NamedRules;
		for (size_t i = 0; i + 1 < Pairs.size(); i += 2)
		{
			if (Char == Pairs[i])
			{
				Char = Pairs[i + 1];
				break;
			}
		}
	}
}

void Xlat(std::span<wchar_t> const Data, unsigned long long const Flags)
{
	const auto& XLat = Global->Opt->XLat;

	if (Data.empty())
		return;

	if (XLat.Table[0].empty() || XLat.Table[1].empty())
		return;

	string RulesNamed;
#ifdef _WIN32
	if ((Flags & XLAT_USEKEYBLAYOUTNAME))
	{
		/*
			Уточнение по поводу этого куска, чтобы потом не вспоминать ;-)
			Было сделано в 1.7 build 1585

		    Делаем именно то, что заказывали!

		    Т.е. если сейчас раскладка стоит английская, а мы шпарим по русски, то
		    если раньше 'б' и 'ю' (в результате малой статистики) конвертировались
		    как бог на душу положит... то теперь так, как должно быть.

		    Для проверки нужно у HKEY_CURRENT_USER\Software\Far2\XLat\Flags выставить
		    второй бит (считаем от нуля; 0x4) и дописать две переменных:

		    ; набирали по русски в английской раскладке
		    ; `ё~Ё[х{Х]ъ}Ъ;Ж:Ж'э"Э,б<Б.ю>Ю/.?,
		    XLat::"00000409"="`ё~Ё[х{Х]ъ}Ъ;Ж:Ж'э\"Э,б<Б.ю>Ю/.?,"

		    ; набирали по английски в русской раскладке
		    ; ё`Ё~х[Х{ъ]Ъ}Ж;Ж:э'Э"б,Б<ю.Ю>./,?
		    XLat::"00000419"="ё`Ё~х[Х{ъ]Ъ}Ж;Ж:э'Э\"б,Б<ю.Ю>./,?"

		    Здесь есть бага (хотя, багой и не назовешь...) -
		      конвертнули,
		      переключилась раскладка,
		      руками переключили раскладку,
		      снова конвертим и...
		*/

		if (const auto Hkl = console.GetKeyboardLayout())
		{
			RulesNamed = ConfigProvider().GeneralCfg()->GetValue<string>(L"XLat"sv, far::format(L"{:08X}"sv, static_cast<int32_t>(std::bit_cast<intptr_t>(Hkl))));
		}
	}
#else
	// A terminal cannot report the layout or switch it.
	(void)Flags;
#endif

	convert_text(Data, { XLat.Table[0].Get(), XLat.Table[1].Get() },
		{ XLat.Rules[0].Get(), XLat.Rules[1].Get(), XLat.Rules[2].Get() }, RulesNamed);

#ifdef _WIN32
	// переключаем раскладку клавиатуры?
	if (Flags & XLAT_SWITCHKEYBLAYOUT)
	{
		if (const auto hWnd = console.GetWindow())
		{
			HKL Next = nullptr;

			if (XLat.Layouts[0])
			{
				if (++XLat.CurrentLayout >= static_cast<int>(std::size(XLat.Layouts)) || !XLat.Layouts[XLat.CurrentLayout])
					XLat.CurrentLayout = 0;

				if (XLat.Layouts[XLat.CurrentLayout])
					Next = XLat.Layouts[XLat.CurrentLayout];
			}

			PostMessage(hWnd, WM_INPUTLANGCHANGEREQUEST, Next? 0 : INPUTLANGCHANGE_FORWARD, std::bit_cast<LPARAM>(Next));

			if (Flags & XLAT_SWITCHKEYBBEEP)
				MessageBeep(0);
		}
	}
#endif
}

void xlat_observe_tables(function_ref<void(wchar_t, wchar_t)> const Observer)
{
	const auto& XLat = Global->Opt->XLat;

	for (const auto& [Local, English]: std::views::zip(XLat.Table[0].Get(), XLat.Table[1].Get()))
	{
		Observer(Local, English);
	}
}

#ifdef ENABLE_TESTS

#include "testing.hpp"

TEST_CASE("xlat.tables")
{
	const std::array Tables{ L"ąćż"sv, L"acz"sv };
	const std::array Rules{ L".!"sv, L".?"sv, L".:"sv };

	auto Text = L".a.c.ż.ą."s;
	convert_text(Text, Tables, Rules, {});
	REQUIRE(Text == L":ą?ć?z!a!");

	Text = L".a.ż."s;
	convert_text(Text, Tables, Rules, L".;"sv);
	REQUIRE(Text == L";ą;z;");
}

TEST_CASE("xlat.incomplete_pairs")
{
	auto Text = L"a.b.ć.ż"s;
	convert_text(Text, { L"ąćż"sv, L"ab"sv }, { L"."sv, L"."sv, {} }, {});
	REQUIRE(Text == L"ą.ć.b.ż");

	Text = L"ąa"s;
	convert_text(Text, { L"ą"sv, L"aa"sv }, {}, {});
	REQUIRE(Text == L"aą");
}
#endif
