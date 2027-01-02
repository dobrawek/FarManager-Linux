/*
Functional tests of FileCase.so, see "check" in makefile_gcc_linux. Linux only.

Usage: posix_test <library> <directory for temporary files>
*/

#include <posix/plugin_test_host.hpp>

#include <memory>
#include <set>

#include "FileCase.hpp"

using namespace std::string_literals;
namespace fs = std::filesystem;

static std::wstring PanelDirectory;
static std::vector<std::wstring> SelectedNames;
static std::vector<FarDialogItem> DialogItems;

static uintptr_t get_attributes(fs::path const& Name)
{
	return
		(fs::is_directory(Name)? FILE_ATTRIBUTE_DIRECTORY : 0) |
		(fs::is_symlink(Name)? FILE_ATTRIBUTE_REPARSE_POINT : 0);
}

// Directories

struct dir_list
{
	std::vector<std::wstring> Names;
	std::vector<PluginPanelItem> Items;
};

static std::map<PluginPanelItem*, std::unique_ptr<dir_list>> DirLists;
static std::vector<std::wstring> ScannedDirectories;
static bool FailGetDirList;
static int BadFrees;

// The same order as in ScanTree, symbolic links are followed too, see the ScanJunction option
static void scan(fs::path const& Directory, dir_list& List, int const Depth)
{
	std::set<fs::path> Names;
	for (const auto& i: fs::directory_iterator(Directory))
		Names.emplace(i.path());

	for (const auto& i: Names)
	{
		PluginPanelItem Item{};
		Item.FileAttributes = get_attributes(i);
		List.Items.emplace_back(Item);
		List.Names.emplace_back(posix::from_native(i.native()));

		if (Item.FileAttributes & FILE_ATTRIBUTE_DIRECTORY && Depth < 10)
			scan(i, List, Depth + 1);
	}
}

static intptr_t WINAPI get_dir_list(const wchar_t* const Dir, PluginPanelItem** const Items, size_t* const Size)
{
	ScannedDirectories.emplace_back(Dir);

	// The output parameters are not touched
	if (FailGetDirList)
		return FALSE;

	const fs::path Directory = posix::to_native(Dir);
	auto List = std::make_unique<dir_list>();
	// There is no error for a missing directory, only an empty list
	if (fs::is_directory(Directory))
		scan(Directory, *List, 0);

	for (size_t i = 0; i != List->Items.size(); ++i)
		List->Items[i].FileName = List->Names[i].c_str();

	*Size = List->Items.size();
	// So the pointer is never null
	List->Items.emplace_back();
	*Items = List->Items.data();
	DirLists.emplace(*Items, std::move(List));
	return TRUE;
}

static void WINAPI free_dir_list(PluginPanelItem* const Items, size_t const Size)
{
	const auto Iterator = DirLists.find(Items);
	if (Iterator == DirLists.end() || Iterator->second->Items.size() != Size + 1)
		++BadFrees;
	else
		DirLists.erase(Iterator);
}

// The panel

static intptr_t WINAPI panel_control(HANDLE, FILE_CONTROL_COMMANDS const Command, intptr_t const Param1, void* const Param2)
{
	switch (Command)
	{
	case FCTL_GETPANELINFO:
		static_cast<PanelInfo*>(Param2)->SelectedItemsNumber = SelectedNames.size();
		return TRUE;

	case FCTL_GETPANELDIRECTORY:
		if (Param2)
		{
			const auto Directory = static_cast<FarPanelDirectory*>(Param2);
			const auto Name = reinterpret_cast<wchar_t*>(Directory + 1);
			Directory->Name = std::wcscpy(Name, PanelDirectory.c_str());
		}
		return sizeof(FarPanelDirectory) + (PanelDirectory.size() + 1) * sizeof(wchar_t);

	case FCTL_GETSELECTEDPANELITEM:
		{
			const auto& ItemName = SelectedNames[Param1];
			if (Param2)
			{
				const auto Item = static_cast<FarGetPluginPanelItem*>(Param2)->Item;
				const auto Name = reinterpret_cast<wchar_t*>(Item + 1);
				*Item = {};
				Item->FileName = std::wcscpy(Name, ItemName.c_str());
				Item->FileAttributes = get_attributes(posix::to_native(PanelDirectory + L'/' + ItemName));
			}
			return sizeof(PluginPanelItem) + (ItemName.size() + 1) * sizeof(wchar_t);
		}

	default:
		return TRUE;
	}
}

static HANDLE WINAPI save_screen(intptr_t, intptr_t, intptr_t, intptr_t) { return {}; }
static void WINAPI restore_screen(HANDLE) {}

static intptr_t WINAPI message(const UUID*, const UUID*, FARMESSAGEFLAGS, const wchar_t*, const wchar_t* const*, size_t, intptr_t)
{
	return 0;
}

// The dialog: everything is left as it is, then OK

static HANDLE WINAPI dialog_init(const UUID*, const UUID*, intptr_t, intptr_t, intptr_t, intptr_t, const wchar_t*, const FarDialogItem* const Items, size_t const Size, intptr_t, FARDIALOGFLAGS, FARWINDOWPROC, void*)
{
	DialogItems.assign(Items, Items + Size);
	return &DialogItems;
}

static intptr_t WINAPI dialog_run(HANDLE)
{
	return std::ranges::find_if(DialogItems, [](FarDialogItem const& i){ return (i.Flags & DIF_DEFAULTBUTTON) != 0; }) - DialogItems.begin();
}

static void WINAPI dialog_free(HANDLE) {}

static intptr_t WINAPI send_dlg_message(HANDLE, intptr_t const Msg, intptr_t const Id, void*)
{
	switch (Msg)
	{
	case DM_GETCHECK:
		return DialogItems[Id].Selected;

	case DM_GETCONSTTEXTPTR:
		return reinterpret_cast<intptr_t>(DialogItems[Id].Data);

	default:
		return 0;
	}
}

static intptr_t WINAPI def_dlg_proc(HANDLE, intptr_t, intptr_t, void*) { return 0; }

// Tests

struct options
{
	int Mode{ MODE_LOWER };
	int ModeExt{ MODE_LOWER };
	bool SkipMixedCase{};
	bool ProcessSubDir{};
	bool ProcessDir{};
};

static void run(host::plugin const& Plugin, std::string const& Directory, options const& Options, std::vector<std::string> const& Names)
{
	host::Numbers =
	{
		{ L"ConvertMode", Options.Mode },
		{ L"ConvertModeExt", Options.ModeExt },
		{ L"SkipMixedCase", Options.SkipMixedCase },
		{ L"ProcessSubDir", Options.ProcessSubDir },
		{ L"ProcessDir", Options.ProcessDir },
	};

	PanelDirectory = posix::from_native(Directory);
	SelectedNames.clear();
	for (const auto& i: Names)
		SelectedNames.emplace_back(posix::from_native(i));

	ScannedDirectories.clear();

	FarStandardFunctions Functions{ sizeof(Functions) };
	Functions.LIsLower = host::is_lower;
	Functions.LIsUpper = host::is_upper;
	Functions.LIsAlpha = host::is_alpha;
	Functions.LUpper = host::upper;
	Functions.LLower = host::lower;
	Functions.LStrupr = host::str_upper;
	Functions.LStrlwr = host::str_lower;
	Functions.PointToName = host::point_to_name;
	Functions.AddEndSlash = host::add_end_slash;

	PluginStartupInfo Info{ sizeof(Info) };
	Info.FSF = &Functions;
	Info.GetMsg = host::get_msg;
	Info.Message = message;
	Info.SettingsControl = host::settings_control;
	Info.PanelControl = panel_control;
	Info.SaveScreen = save_screen;
	Info.RestoreScreen = restore_screen;
	Info.GetDirList = get_dir_list;
	Info.FreeDirList = free_dir_list;
	Info.DialogInit = dialog_init;
	Info.DialogRun = dialog_run;
	Info.DialogFree = dialog_free;
	Info.SendDlgMessage = send_dlg_message;
	Info.DefDlgProc = def_dlg_proc;

	PLUGIN_FUNCTION(Plugin, SetStartupInfoW)(&Info);

	const OpenInfo Open{ sizeof(Open), OPEN_PLUGINSMENU };
	PLUGIN_FUNCTION(Plugin, OpenW)(&Open);

	CHECK(DirLists.empty());
	CHECK(!BadFrees);
	CHECK(!host::OpenSettings);
}

// All the names in the directory and its subdirectories, links are not followed
static std::set<std::string> list(std::string const& Directory)
{
	std::set<std::string> Result;
	for (const auto& i: fs::recursive_directory_iterator(Directory))
		Result.emplace(i.path().native().substr(Directory.size() + 1));
	return Result;
}

using names = std::set<std::string>;

static std::string new_directory(host::temp_directory const& Temp, const char* const Name)
{
	auto Result = Temp.Path + '/' + Name;
	fs::create_directory(Result);
	return Result;
}

// The same data as in fs.posix.names in far/platform.fs.cpp: the rules must be the same
static void test_conversion()
{
	static const struct
	{
		std::string Native;
		std::wstring Name;
	}
	Tests[]
	{
		{ "a",                 L"a" },
		{ "\\:",               L"\\:" },
		{ "\xCE\xBB",          L"\x3BB" },
		{ "\xE2\x82\xAC",      L"\x20AC" },
		{ "\xF0\x9F\x98\x80",  L"\x1F600" },
		{ "\xFF",              L"\xDCFF" },                   // Invalid
		{ "\xCE",              L"\xDCCE" },                   // Truncated
		{ "\xC0\xAF",          L"\xDCC0\xDCAF" },             // Overlong
		{ "\xED\xA0\x80",      L"\xDCED\xDCA0\xDC80" },       // Surrogate
		{ "\xF4\x90\x80\x80",  L"\xDCF4\xDC90\xDC80\xDC80" }, // Out of range
	};

	for (const auto& i: Tests)
	{
		CHECK(posix::from_native(i.Native) == i.Name);
		CHECK(posix::to_native(i.Name) == i.Native);
	}

	CHECK(posix::to_native(L"a\0b"s).empty());
	CHECK(posix::to_native(L"\xD800").empty());
}

static void test_names(host::plugin const& Plugin, host::temp_directory const& Temp)
{
	static const struct
	{
		int Mode, ModeExt;
		bool SkipMixedCase;
		std::string Source, Result;
	}
	Tests[]
	{
		{ MODE_LOWER,   MODE_LOWER,  false, "FILE.TXT",              "file.txt" },
		{ MODE_LOWER,   MODE_NONE,   false, "FILE.TXT",              "file.TXT" },
		{ MODE_NONE,    MODE_LOWER,  false, "FILE.TXT",              "FILE.txt" },
		{ MODE_UPPER,   MODE_UPPER,  false, "file.tar.gz",           "FILE.TAR.GZ" },
		{ MODE_N_WORD,  MODE_LOWER,  false, "FIRST WORD.TXT",        "First word.txt" },
		{ MODE_LN_WORD, MODE_LOWER,  false, "EACH WORD_HERE.TXT",    "Each Word_Here.txt" },
		{ MODE_LOWER,   MODE_LOWER,  true,  "Mixed.TXT",             "Mixed.txt" },
		// UTF-8, including what does not fit in 16 bits
		{ MODE_LOWER,   MODE_LOWER,  false, "ZAŻÓŁĆ.ŁÓDŹ",           "zażółć.łódź" },
		{ MODE_UPPER,   MODE_UPPER,  false, "привет.\U00010428",     "ПРИВЕТ.\U00010400" },
		{ MODE_LOWER,   MODE_LOWER,  false, "\U0001F600A.TXT",       "\U0001F600a.txt" },
		// Not UTF-8
		{ MODE_LOWER,   MODE_LOWER,  false, "\xFF\xC3.A\xB3",        "\xFF\xC3.a\xB3" },
		// Ordinary characters
		{ MODE_LOWER,   MODE_LOWER,  false, "DIR\\FILE.TXT",         "dir\\file.txt" },
		{ MODE_N_WORD,  MODE_LOWER,  false, "DIR\\FILE.TXT",         "Dir\\file.txt" },
		{ MODE_LOWER,   MODE_LOWER,  false, "C:\\A.B",               "c:\\a.b" },
		// Dots
		{ MODE_LOWER,   MODE_LOWER,  false, "TRAILING.",             "trailing." },
		{ MODE_LOWER,   MODE_LOWER,  false, "TWO..",                 "two.." },
		{ MODE_LOWER,   MODE_LOWER,  false, ".HIDDEN",               ".hidden" },
		{ MODE_LOWER,   MODE_LOWER,  false, "NOEXT",                 "noext" },
		{ MODE_LOWER,   MODE_LOWER,  false, "...",                   "..." },
		{ MODE_LOWER,   MODE_LOWER,  false, " SPACES .TXT ",         " spaces .txt " },
		// Nothing to do
		{ MODE_LOWER,   MODE_LOWER,  false, "done.txt",              "done.txt" },
	};

	for (const auto& i: Tests)
	{
		const auto Directory = new_directory(Temp, "names");

		if (!host::write_file(Directory + '/' + i.Source, "data"))
		{
			CHECK(std::ranges::any_of(posix::from_native(i.Source), [](wchar_t const Ch){ return Ch >= 0xDC80 && Ch <= 0xDCFF; }));
			std::fprintf(stderr, "The file system does not support invalid UTF-8 in names, skipping test %td\n", &i - Tests);
			continue;
		}

		run(Plugin, Directory, { .Mode = i.Mode, .ModeExt = i.ModeExt, .SkipMixedCase = i.SkipMixedCase }, { i.Source });

		if (list(Directory) != names{ i.Result } || host::read_file(Directory + '/' + i.Result) != "data")
		{
			std::fprintf(stderr, "%s: expected %s, got %s\n", i.Source.c_str(), i.Result.c_str(), list(Directory).begin()->c_str());
			++host::Failures;
		}

		fs::remove_all(Directory);
	}
}

static void test_conflicts(host::plugin const& Plugin, host::temp_directory const& Temp)
{
	const auto Directory = new_directory(Temp, "conflicts");
	host::write_file(Directory + "/A.TXT", "upper");
#ifdef __APPLE__
	if (fs::exists(Directory + "/a.txt"))
	{
		// This volume cannot hold the distinct case-only names below.
		// Verify that an alias can be renamed without losing the contents.
		run(Plugin, Directory, {}, { "A.TXT" });
		CHECK(list(Directory) == names{ "a.txt" });
		CHECK(host::read_file(Directory + "/a.txt") == "upper");
		std::fprintf(stderr, "Case-insensitive volume: tested alias rename; distinct case-only conflicts unavailable\n");
		return;
	}
#endif
	host::write_file(Directory + "/a.txt", "lower");
	// Only the first one can be renamed
	host::write_file(Directory + "/B.TXT", "1");
	host::write_file(Directory + "/B.Txt", "2");
	// An ordinary rename would silently replace an empty directory and a broken link
	fs::create_directory(Directory + "/DIR");
	fs::create_directory(Directory + "/dir");
	host::write_file(Directory + "/DIR/FILE", "upper");
	host::write_file(Directory + "/LINK", "file");
	fs::create_symlink("missing", Directory + "/link");

	run(Plugin, Directory, { .ProcessSubDir = true, .ProcessDir = true }, { "A.TXT", "a.txt", "B.TXT", "B.Txt", "DIR", "dir", "LINK", "link" });

	CHECK(list(Directory) == names{ "A.TXT", "a.txt", "b.txt", "B.Txt", "DIR", "DIR/file", "dir", "LINK", "link" });
	CHECK(host::read_file(Directory + "/A.TXT") == "upper");
	CHECK(host::read_file(Directory + "/a.txt") == "lower");
	CHECK(host::read_file(Directory + "/b.txt") == "1");
	CHECK(host::read_file(Directory + "/B.Txt") == "2");
	CHECK(host::read_file(Directory + "/DIR/file") == "upper");
	CHECK(host::read_file(Directory + "/LINK") == "file");
	CHECK(fs::read_symlink(Directory + "/link") == "missing");
}

static void create_tree(std::string const& Directory)
{
	fs::create_directories(Directory + "/TOP/SUB/DEEP");
	fs::create_directories(Directory + "/TOP/EMPTY");
	fs::create_directories(Directory + "/TOP/...");
	host::write_file(Directory + "/TOP/A", "");
	host::write_file(Directory + "/TOP/.../B", "");
	host::write_file(Directory + "/TOP/SUB/C", "");
	host::write_file(Directory + "/TOP/SUB/DEEP/D", "");
	host::write_file(Directory + "/TOP/SUB/DEEP/BACK\\SLASH", "");
}

static void test_directories(host::plugin const& Plugin, host::temp_directory const& Temp)
{
	{
		const auto Directory = new_directory(Temp, "tree_all");
		create_tree(Directory);
		run(Plugin, Directory, { .ProcessSubDir = true, .ProcessDir = true }, { "TOP" });
		CHECK(list(Directory) == names{ "top", "top/a", "top/...", "top/.../b", "top/empty", "top/sub", "top/sub/c", "top/sub/deep", "top/sub/deep/d", "top/sub/deep/back\\slash" });
		// Each of them only once
		CHECK(ScannedDirectories.size() == 5);
	}

	{
		const auto Directory = new_directory(Temp, "tree_files");
		create_tree(Directory);
		run(Plugin, Directory, { .ProcessSubDir = true }, { "TOP" });
		CHECK(list(Directory) == names{ "TOP", "TOP/a", "TOP/...", "TOP/.../b", "TOP/EMPTY", "TOP/SUB", "TOP/SUB/c", "TOP/SUB/DEEP", "TOP/SUB/DEEP/d", "TOP/SUB/DEEP/back\\slash" });
	}

	{
		const auto Directory = new_directory(Temp, "tree_top");
		create_tree(Directory);
		auto Expected = list(Directory + "/TOP");
		run(Plugin, Directory, { .ProcessDir = true }, { "TOP" });
		CHECK(list(Directory + "/top") == Expected);
		CHECK(ScannedDirectories.empty());
	}

	{
		const auto Directory = new_directory(Temp, "dots");
		host::write_file(Directory + "/FILE", "");
		// ".." is a real item of the panel
		run(Plugin, Directory, { .ProcessSubDir = true, .ProcessDir = true }, { "..", "." });
		CHECK(list(Directory) == names{ "FILE" });
		CHECK(ScannedDirectories.empty());
	}
}

static void test_links(host::plugin const& Plugin, host::temp_directory const& Temp)
{
	const auto Directory = new_directory(Temp, "links");
	fs::create_directories(Directory + "/OUTSIDE/SUB");
	host::write_file(Directory + "/OUTSIDE/FILE", "");
	host::write_file(Directory + "/OUTSIDE/SUB/FILE", "");
	fs::create_directory(Directory + "/TOP");
	host::write_file(Directory + "/TOP/FILE", "");
	fs::create_symlink("../OUTSIDE", Directory + "/TOP/DIRLINK");
	fs::create_symlink("../OUTSIDE/FILE", Directory + "/TOP/FILELINK");
	fs::create_symlink(".", Directory + "/TOP/LOOP");
	fs::create_symlink("OUTSIDE", Directory + "/SELECTED");

	run(Plugin, Directory, { .ProcessSubDir = true, .ProcessDir = true }, { "TOP", "SELECTED" });

	// The links themselves are renamed, their targets are not touched
	CHECK(list(Directory) == names{ "OUTSIDE", "OUTSIDE/FILE", "OUTSIDE/SUB", "OUTSIDE/SUB/FILE", "top", "top/file", "top/dirlink", "top/filelink", "top/loop", "selected" });
	CHECK(fs::read_symlink(Directory + "/top/dirlink") == "../OUTSIDE");
	CHECK(fs::read_symlink(Directory + "/selected") == "OUTSIDE");
	CHECK(ScannedDirectories == std::vector{ posix::from_native(Directory) + L"/top" });
}

static void test_failed_list(host::plugin const& Plugin, host::temp_directory const& Temp)
{
	const auto Directory = new_directory(Temp, "failed_list");
	fs::create_directory(Directory + "/TOP");
	host::write_file(Directory + "/TOP/FILE", "");

	FailGetDirList = true;
	run(Plugin, Directory, { .ProcessSubDir = true, .ProcessDir = true }, { "TOP" });
	FailGetDirList = false;

	CHECK(list(Directory) == names{ "top", "top/FILE" });
}

int main(int const Argc, char** const Argv)
{
	if (Argc != 3)
	{
		std::fprintf(stderr, "Usage: %s <library> <directory for temporary files>\n", Argv[0]);
		return 2;
	}

	// The temporary directory must be removed in any case
	try
	{
		const host::plugin Plugin(Argv[1]);
		const host::temp_directory Temp(Argv[2]);

		test_conversion();
		test_names(Plugin, Temp);
		test_conflicts(Plugin, Temp);
		test_directories(Plugin, Temp);
		test_links(Plugin, Temp);
		test_failed_list(Plugin, Temp);
	}
	catch (std::exception const& e)
	{
		std::fprintf(stderr, "%s\n", e.what());
		return 1;
	}

	return host::Failures? 1 : 0;
}
