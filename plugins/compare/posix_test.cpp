// Functional tests of Compare.so using both panels and real directories.
#include <posix/plugin_test_host.hpp>
#include "CompareLng.hpp"

#include <set>
#include <utility>
#include <sys/stat.h>

namespace fs = std::filesystem;
using names = std::set<std::string>;

struct panel
{
	std::wstring Path;
	std::vector<std::wstring> Items;
	names Selected;

	void load(std::string const& Directory)
	{
		Path = posix::from_native(Directory);
		Selected.clear();
		Items.clear();
		for (const auto& Entry: fs::directory_iterator(Directory))
			Items.emplace_back(posix::from_native(Entry.path().filename().native()));
	}
};

static panel Active, Passive;
static std::vector<FarDialogItem> Dialog;
static bool Escape, Hidden, Reorder, SelectData;
static int Warnings, Selections, Filters, Screens;

static intptr_t panel_control(HANDLE Handle, FILE_CONTROL_COMMANDS Command, intptr_t Index, void* Data)
{
	auto& Panel = Handle == PANEL_ACTIVE? Active : Passive;
	switch (Command)
	{
	case FCTL_GETPANELINFO:
		{
			auto& Info = *static_cast<PanelInfo*>(Data);
			Info.PanelType = PTYPE_FILEPANEL;
			Info.ItemsNumber = Panel.Items.size();
			Info.SelectedItemsNumber = Panel.Selected.size();
			return TRUE;
		}
	case FCTL_GETPANELDIRECTORY:
		if (Data)
		{
			auto& Directory = *static_cast<FarPanelDirectory*>(Data);
			Directory.Name = Panel.Path.c_str();
		}
		return sizeof(FarPanelDirectory);
	case FCTL_GETPANELITEM:
	case FCTL_GETSELECTEDPANELITEM:
		if (Data)
		{
			auto& Item = *static_cast<FarGetPluginPanelItem*>(Data)->Item;
			Item = {};
			const auto& Name = Command == FCTL_GETPANELITEM? Panel.Items.at(Index) :
				*std::ranges::find(Panel.Items, posix::from_native(*std::next(Panel.Selected.begin(), Index)));
			Item.FileName = Name.c_str();
			if (Panel.Selected.contains(posix::to_native(Name)))
				Item.Flags |= PPIF_SELECTED;
			const auto Path = posix::to_native(Panel.Path + L"/" + Name);
			if (fs::is_directory(Path))
				Item.FileAttributes |= FILE_ATTRIBUTE_DIRECTORY;
			else if (fs::is_regular_file(Path))
				Item.FileSize = fs::file_size(Path);
			if (fs::is_symlink(Path))
				Item.FileAttributes |= FILE_ATTRIBUTE_REPARSE_POINT;
			if (fs::is_fifo(Path))
				Item.FileAttributes |= FILE_ATTRIBUTE_DEVICE;
		}
		return sizeof(PluginPanelItem);
	case FCTL_SETSELECTION:
		{
			const auto Name = posix::to_native(Panel.Items.at(Index));
			if (Data)
				Panel.Selected.insert(Name);
			else
				Panel.Selected.erase(Name);
			++Selections;
			return TRUE;
		}
	case FCTL_BEGINSELECTION:
	case FCTL_ENDSELECTION:
	case FCTL_REDRAWPANEL:
		return TRUE;
	default:
		CHECK(false);
		return FALSE;
	}
}

static intptr_t filter(HANDLE Handle, FAR_FILE_FILTER_CONTROL_COMMANDS Command, intptr_t, void* Data)
{
	switch (Command)
	{
	case FFCTL_CREATEFILEFILTER:
		*static_cast<HANDLE*>(Data) = Handle == PANEL_ACTIVE? &Active : &Passive;
		++Filters;
		return TRUE;
	case FFCTL_FREEFILEFILTER:
		--Filters;
		return TRUE;
	case FFCTL_STARTINGTOFILTER:
		return TRUE;
	case FFCTL_ISFILEINFILTER:
		return std::wcscmp(static_cast<PluginPanelItem*>(Data)->FileName, L"filtered") != 0;
	default:
		CHECK(false);
		return FALSE;
	}
}

static intptr_t settings(HANDLE Handle, FAR_SETTINGS_CONTROL_COMMANDS Command, intptr_t Index, void* Data)
{
	if (Command == SCTL_GET)
	{
		auto& Item = *static_cast<FarSettingsItem*>(Data);
		if (Item.Type == FST_UNKNOWN)
		{
			Item.Type = FST_QWORD;
			Item.Number = std::wcscmp(Item.Name, L"ShowHidden") == 0 && Hidden;
			return TRUE;
		}
	}
	return host::settings_control(Handle, Command, Index, Data);
}

static void run(host::plugin const& Plugin, std::string const& Root, names const& Left, names const& Right)
{
	Active.load(Root + "/a");
	Passive.load(Root + "/b");
	if (SelectData)
	{
		Active.Selected.emplace("data");
		Passive.Selected.emplace("data");
	}
	Warnings = Selections = 0;
	const OpenInfo Open{ sizeof(Open), OPEN_PLUGINSMENU };
	PLUGIN_FUNCTION(Plugin, OpenW)(&Open);
	CHECK(Active.Selected == Left);
	CHECK(Passive.Selected == Right);
	CHECK(!host::OpenSettings);
	CHECK(!Filters);
	CHECK(!Screens);
}

int main(int, char** Argv)
{
	const host::plugin Plugin(Argv[1]);
	FarStandardFunctions Functions{ sizeof(Functions) };
	Functions.AddEndSlash = host::add_end_slash;
	Functions.atoi = [](const wchar_t* Str){ return static_cast<int>(std::wcstol(Str, nullptr, 10)); };
	Functions.itoa = [](int Value, wchar_t* Str, int Base)
	{
		CHECK(Base == 10);
		return std::wcscpy(Str, std::to_wstring(Value).c_str());
	};
	Functions.qsort = [](void* Data, size_t Count, size_t Size, int (*Compare)(const void*, const void*, void*), void* UserData)
	{
#ifdef __APPLE__
		struct context { decltype(Compare) Function; void* Data; } Context{ Compare, UserData };
		qsort_r(Data, Count, Size, &Context, [](void* Opaque, const void* Left, const void* Right)
		{
			const auto& Value = *static_cast<context*>(Opaque);
			return Value.Function(Left, Right, Value.Data);
		});
#else
		qsort_r(Data, Count, Size, Compare, UserData);
#endif
	};
	PluginStartupInfo Info{ sizeof(Info) };
	Info.FSF = &Functions;
	Info.GetMsg = host::get_msg;
	Info.SettingsControl = settings;
	Info.PanelControl = panel_control;
	Info.FileFilterControl = filter;
	Info.SaveScreen = [](intptr_t, intptr_t, intptr_t, intptr_t) -> HANDLE { ++Screens; return &Screens; };
	Info.RestoreScreen = [](HANDLE Handle){ CHECK(Handle == &Screens); --Screens; };
	Info.AdvControl = [](const UUID*, ADVANCED_CONTROL_COMMANDS Command, intptr_t, void*) -> intptr_t
	{
		if (Command == ACTL_CHECKESCAPE)
			return std::exchange(Escape, false);
		CHECK(Command == ACTL_GETFARRECT);
		return FALSE;
	};
	Info.Message = [](const UUID*, const UUID*, FARMESSAGEFLAGS Flags, const wchar_t*, const wchar_t* const* Items, size_t, intptr_t) -> intptr_t
	{
		if (Flags & FMSG_WARNING)
		{
			CHECK(Items[0] == host::get_msg(nullptr, MOpenErrorTitle));
			++Warnings;
		}
		return 0;
	};
	Info.DialogInit = [](const UUID*, const UUID*, intptr_t, intptr_t, intptr_t, intptr_t, const wchar_t*, const FarDialogItem* Items, size_t Count, intptr_t, FARDIALOGFLAGS, FARWINDOWPROC, void*) -> HANDLE
	{
		Dialog.assign(Items, Items + Count);
		return &Dialog;
	};
	Info.DialogRun = [](HANDLE) -> intptr_t
	{
		if (Reorder)
			std::ranges::reverse(Active.Items);
		return std::ranges::find_if(Dialog, [](auto& Item){ return Item.Flags & DIF_DEFAULTBUTTON; }) - Dialog.begin();
	};
	Info.DialogFree = [](HANDLE){ Dialog.clear(); };
	Info.SendDlgMessage = [](HANDLE, intptr_t Msg, intptr_t Index, void*) -> intptr_t
	{
		const auto& Item = Dialog.at(Index);
		switch (Msg)
		{
		case DM_GETCHECK: return Item.Selected;
		case DM_GETCONSTTEXTPTR: return reinterpret_cast<intptr_t>(Item.Data);
		case DM_ENABLE: return !(Item.Flags & DIF_DISABLE);
		default: CHECK(false); return 0;
		}
	};
	PLUGIN_FUNCTION(Plugin, SetStartupInfoW)(&Info);

	const host::temp_directory Temp(Argv[2]);
	const auto A = Temp.Path + "/a/", B = Temp.Path + "/b/";
	for (const auto& Dir: { A, B })
	{
		fs::create_directories(Dir + "tree/deeper");
		host::write_file(Dir + "equal", std::string("a\0b", 3));
		host::write_file(Dir + "tree/deeper/żółć\\.", Dir);
		fs::create_directory_symlink("..", Dir + "tree/parent");
	}
	host::write_file(A + "filtered", "ignored");
	host::write_file(A + "Case", "1");
	host::write_file(B + "case", "1");
	host::write_file(A + "data", std::string(32768, 'x') + "a");
	host::write_file(B + "data", std::string(32768, 'x') + "b");
	const auto Invalid = host::write_file(A + "raw\xff", "A");
	if (Invalid)
		host::write_file(B + "raw\xff", "A");
	host::Numbers = { { L"CompareContents", 1 }, { L"CompareTime", 0 }, { L"ProcessSubfolders", 1 } };
	Escape = true;
	run(Plugin, Temp.Path, {}, {});
	CHECK(!Escape && !Selections);
	Reorder = true;
	run(Plugin, Temp.Path, {}, {});
	CHECK(!Selections);
	Reorder = false;
	SelectData = true;
	host::Numbers[L"ProcessSelected"] = 1;
	run(Plugin, Temp.Path, { "data" }, { "data" });
	CHECK(Selections);
	SelectData = false;
	host::Numbers[L"ProcessSelected"] = 0;
	run(Plugin, Temp.Path, { "Case", "data", "tree" }, { "case", "data", "tree" });
	CHECK(!Warnings);
	host::Numbers[L"UseMaxScanDepth"] = 1;
	host::Numbers[L"MaxScanDepth"] = 1;
	run(Plugin, Temp.Path, { "Case", "data" }, { "case", "data" });
	host::write_file(A + "tree/.hidden", "hidden");
	Hidden = true;
	run(Plugin, Temp.Path, { "Case", "data", "tree" }, { "case", "data", "tree" });
	Hidden = false;

	fs::remove(A + "Case");
	fs::remove(B + "case");
	fs::remove(A + "data");
	fs::remove(B + "data");
	host::write_file(A + "text", std::string(32767, 'x') + "\r\nnext");
	host::write_file(B + "text", std::string(32767, 'x') + "\nnext");
	host::Numbers[L"CompareSize"] = 0;
	host::Numbers[L"CompareContentsIgnore"] = 1;
	run(Plugin, Temp.Path, {}, {});
	host::write_file(A + "spaces", "a\tb");
	host::write_file(B + "spaces", "a b");
	run(Plugin, Temp.Path, { "spaces" }, { "spaces" });
	host::Numbers[L"IgnoreWhitespace"] = 1;
	host::Numbers[L"IgnoreNewLines"] = 0;
	run(Plugin, Temp.Path, {}, {});
	fs::create_symlink("missing", A + "link");
	fs::create_symlink("other", B + "link");
	run(Plugin, Temp.Path, { "link" }, { "link" });
	CHECK(!Warnings);
	CHECK(!mkfifo((A + "fifo").c_str(), 0600));
	CHECK(!mkfifo((B + "fifo").c_str(), 0600));
	run(Plugin, Temp.Path, { "link", "fifo" }, { "link", "fifo" });
	CHECK(Warnings == 1);
	return host::Failures? 1 : 0;
}
