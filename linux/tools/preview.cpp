#include "platform.fs.hpp"
#include "../console/terminal.hpp"

#include <clocale>
#include <iostream>

namespace fs = std::filesystem;
using terminal::color;
using terminal::key;

static bool directory(const os::fs::find_data& Entry)
{
	return Entry.Attributes & FILE_ATTRIBUTE_DIRECTORY;
}

struct listing
{
	fs::path Path;
	std::vector<os::fs::find_data> Entries;
	size_t Index{};
	string Status;

	void load(const fs::path& Target)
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
			Path = Next;
			Entries = std::move(Items);
			Index = 0;
			Status = Files.skipped()? L"Skipped entries: " + std::to_wstring(Files.skipped()) : L"";
		}
		catch (const fs::filesystem_error& Error)
		{
			Status = os::fs::decode(Error.code().message().c_str()).value_or(L"Cannot read directory");
		}
	}

	void handle(key Key)
	{
		if (Key == key::up && Index)
			--Index;
		if (Key == key::down && Index + 1 < Entries.size())
			++Index;
		if (Key == key::enter && !Entries.empty() && directory(Entries[Index]))
			load(Path / os::fs::native_path(Entries[Index].FileName));
		if (Key == key::parent)
			load(Path.parent_path());
		if (Key == key::refresh)
			load(Path);
	}

	void draw(const terminal::session& Screen, int X, int Width, int Rows, bool Active) const
	{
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
		Screen.line({ X, Rows + 1 }, Width, Status.empty()? std::to_wstring(Entries.size()) + L" entries" : Status, color::title);
	}
};

int main(int argc, char** argv)
{
	if (argc > 3 || !std::setlocale(LC_CTYPE, "C.UTF-8"))
		return 2;
	listing Lists[2];
	for (int I = 0; I < 2; ++I)
	{
		Lists[I].load(argc > I + 1? argv[I + 1] : ".");
		if (Lists[I].Path.empty())
		{
			std::cerr << "Cannot open initial directory\n";
			return 1;
		}
	}

	try
	{
		terminal::session Screen;
		int Active = 0;
		for (;;)
		{
			const auto Size = Screen.begin_frame();
			if (Size.x < 32 || Size.y < 5)
				Screen.line({ 0, 0 }, Size.x, L"Resize terminal");
			else
			{
				const int Half = Size.x / 2;
				Lists[0].draw(Screen, 0, Half - 1, Size.y - 3, Active == 0);
				Lists[1].draw(Screen, Half, Size.x - Half, Size.y - 3, Active == 1);
				Screen.line({ 0, Size.y - 1 }, Size.x, L"Tab switch   ↑↓ move   Enter open   Backspace up   r reload   F10/q exit", color::selected);
			}
			const auto Key = Screen.read();
			if (Key == key::quit)
				break;
			if (Key == key::toggle)
				Active ^= 1;
			else
				Lists[Active].handle(Key);
		}
	}
	catch (const std::exception& Error)
	{
		std::cerr << Error.what() << '\n';
		return 1;
	}
}
