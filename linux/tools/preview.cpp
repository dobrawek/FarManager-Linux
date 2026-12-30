#include "platform.fs.hpp"
#include "../console/input.hpp"
#include "screen/console.hpp"

#include <clocale>
#include <iostream>

namespace fs = std::filesystem;
using terminal::color;


static bool directory(const os::fs::find_data& Entry)
{
	return Entry.Attributes & FILE_ATTRIBUTE_DIRECTORY;
}

struct listing final: ScreenObject
{
	explicit listing(const terminal::session& Output): ScreenObject(nullptr), Screen(Output) {}

	const terminal::session& Screen;
	bool Active{};
	fs::path Path;
	std::vector<os::fs::find_data> Entries;
	size_t Index{};
	string Status;

	// Selects the entry called Name or, if there is none, the one nearest to Fallback.
	void load(const fs::path& Target, const string& Name = {}, size_t Fallback = 0)
	{
		try
		{
			const auto Next = fs::canonical(Target);
			const auto Wide = os::fs::decode(Next.c_str());
			if (!Wide)
			{
				Status = L"Invalid UTF-8 path";
				return;
			}
			const os::fs::enum_files Files(*Wide + L"/*");
			std::vector<os::fs::find_data> Items;
			for (const auto& Entry: Files)
				Items.push_back(Entry);
			std::ranges::sort(Items, [](const auto& A, const auto& B)
			{
				if (directory(A) != directory(B))
					return directory(A);
				return A.FileName < B.FileName;
			});
			// Name may refer to the current Entries, so look it up before replacing them.
			const auto Found = std::ranges::find(Items, Name, &os::fs::find_data::FileName);
			Index = Found != Items.end()?
				static_cast<size_t>(Found - Items.begin()) :
				std::min(Fallback, Items.empty()? 0 : Items.size() - 1);
			Path = Next;
			Entries = std::move(Items);
			Status = Files.skipped()? L"Skipped entries: " + std::to_wstring(Files.skipped()) : L"";
		}
		catch (const fs::filesystem_error& Error)
		{
			Status = os::fs::decode(Error.code().message().c_str()).value_or(L"Cannot read directory");
		}
	}

	void reload()
	{
		load(Path, Entries.empty()? string{} : Entries[Index].FileName, Index);
	}

	bool ProcessKey(const Manager::Key& Key) override
	{
		const auto Last = Entries.empty()? 0 : Entries.size() - 1;
		const auto Page = static_cast<size_t>(std::max(1, ObjHeight() - 2));
		switch (Key())
		{
		case KEY_UP: if (Index) --Index; break;
		case KEY_DOWN: if (Index < Last) ++Index; break;
		case KEY_HOME: Index = 0; break;
		case KEY_END: Index = Last; break;
		case KEY_PGUP: Index -= std::min(Index, Page); break;
		case KEY_PGDN: Index += std::min(Last - Index, Page); break;
		case KEY_ENTER:
			if (!Entries.empty() && directory(Entries[Index]))
				load(Path / os::fs::native_path(Entries[Index].FileName));
			break;
		case KEY_BS:
			if (Path.has_relative_path())
				load(Path.parent_path(), os::fs::decode(Path.filename().c_str()).value_or(L""));
			else
				reload();
			break;
		case KEY_CTRLR: reload(); break;
		default: return false;
		}
		return true;
	}

	void present(rectangle Area, bool Focused)
	{
		Active = Focused;
		if (GetPosition() != Area)
			SetPosition(Area);
		if (IsVisible())
			Redraw();
		else
			Show();
	}

private:
	void DisplayObject() override
	{
		const auto X = GetPosition().left;
		const auto Width = ObjWidth();
		const auto Rows = ObjHeight() - 2;
		Screen.line({ X, 0 }, Width, (Active? L"> " : L"  ") + os::fs::decode(Path.c_str()).value(),
			Active? color::selected : color::title);
		const auto First = Index / Rows * Rows;
		for (int Y = 0; Y < Rows; ++Y)
		{
			const auto I = First + Y;
			string Label;
			if (I < Entries.size())
				Label = (directory(Entries[I])? L"/ " : L"  ") + Entries[I].FileName;
			Screen.line({ X, Y + 1 }, Width, Label, Active && I == Index && !Label.empty()? color::selected : color::normal);
		}
		Screen.line({ X, Rows + 1 }, Width, footer(), color::title);
	}

	string footer() const
	{
		if (!Status.empty())
			return Status;
		if (Entries.empty() || directory(Entries[Index]))
			return std::to_wstring(Entries.size()) + (Entries.size() == 1? L" entry" : L" entries");

		const auto& File = Entries[Index];
		return std::to_wstring(File.FileSize) + L" B | " +
			std::to_wstring(File.AllocationSizeRaw) + L" B on disk";
	}
};

class help_box final: public ScreenObjectWithShadow
{
public:
	explicit help_box(const terminal::session& Output): ScreenObjectWithShadow(nullptr), Screen(Output)
	{
		SetRestoreScreenMode(true);
	}

private:
	void DisplayObject() override
	{
		const auto Area = GetPosition();
		const string_view Lines[]{
			L" Far Manager Linux preview",
			L" Arrows    Select entry",
			L" Enter     Open directory",
			L" Backspace Parent directory",
			L" Tab       Switch panel",
			L" Ctrl+R    Reload",
			L" Any key to close"
		};
		for (int I = 0; I < ObjHeight(); ++I)
			Screen.line({ Area.left, Area.top + I }, ObjWidth(), Lines[I],
				I == 0 || I == ObjHeight() - 1? color::selected : color::normal);
		Shadow();
	}

	const terminal::session& Screen;
};

int main(int argc, char** argv)
{
	if (argc > 3 || !std::setlocale(LC_CTYPE, "C.UTF-8"))
		return 2;
	try
	{
		terminal::session Screen;
		listing Lists[]{ listing(Screen), listing(Screen) };
		for (int I = 0; I < 2; ++I)
		{
			Lists[I].load(argc > I + 1? argv[I + 1] : ".");
			if (Lists[I].Path.empty())
				throw std::runtime_error("Cannot open initial directory");
		}
		int Active = 0;
		for (;;)
		{
			const auto Size = Screen.begin_frame();
			if (Size.x < 32 || Size.y < 5 || Size.x > 32767 || Size.y > 32767)
			{
				for (auto& List: Lists)
					List.Hide();
				Screen.line({ 0, 0 }, Size.x, L"Resize terminal");
			}
			else
			{
				const int Half = Size.x / 2;
				Lists[0].present({ 0, 0, Half - 2, Size.y - 2 }, Active == 0);
				Lists[1].present({ Half, 0, Size.x - 1, Size.y - 2 }, Active == 1);
				Screen.line({ 0, Size.y - 1 }, Size.x, L"F1 Help   Tab switch   ↑↓ move   Enter open   Backspace up   r reload   F10/q exit", color::selected);
			}
			const auto Key = far_key(Screen.read());
			if (Key() == KEY_F10)
				break;
			if (Key() == KEY_F1 && Lists[Active].IsVisible() && Size.y >= 8)
			{
				help_box Help(Screen);
				const auto X = (Size.x - 30) / 2;
				const auto Y = (Size.y - 8) / 2;
				Help.SetPosition({ X, Y, X + 27, Y + 6 });
				Help.Show();
				Screen.read();
				Help.Hide();
				console.Commit();
			}
			else if (Key() == KEY_TAB)
				Active ^= 1;
			else if (Lists[Active].IsVisible())
				Lists[Active].ProcessKey(Key);
		}
	}
	catch (const std::exception& Error)
	{
		std::cerr << Error.what() << '\n';
		return 1;
	}
}
