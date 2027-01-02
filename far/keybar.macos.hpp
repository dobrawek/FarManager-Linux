#pragma once

#include "session.macos.hpp"

namespace macos_keybar
{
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
			dir.value = macos_session::destination(File);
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
			macos_session::store(dir.value, "labels.tsv", std::move(Data), previous);
		}
		catch (...) { /* Includes allocation and encoding failures. */ }
	}

private:
	macos_session::descriptor dir;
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
