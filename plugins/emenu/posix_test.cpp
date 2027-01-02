/*
Functional tests of EMenu.so using real files, menus, settings and processes.

PATH contains only the directory with fake desktop tools, which write down their arguments.
The plugin looks for programs only there, so nothing real can be started.
*/
#ifndef _WIN32 // The Visual Studio project includes all the .cpp files
#include <posix/plugin_test_host.hpp>

#include <initguid.h>
#include "guid.hpp"

#include <cctype>
#include <chrono>
#include <cstring>
#include <functional>
#include <utility>
#include <sys/stat.h>

namespace fs = std::filesystem;
using strings = std::vector<std::string>;

static std::string Root, Log;

// Messages: the real language file

static std::vector<std::wstring> Messages;

static std::vector<std::wstring> load_language(fs::path const& Name)
{
	std::vector<std::wstring> Result;
	std::ifstream Stream(Name);
	for (std::string Line; std::getline(Stream, Line);)
		if (Line.starts_with('"'))
			Result.emplace_back(posix::from_native(Line.substr(1, Line.rfind('"') - 1)));
	return Result;
}

static std::wstring plain(std::wstring Str)
{
	std::erase(Str, L'&');
	return Str;
}

// The panel

static struct
{
	std::wstring Directory;
	std::vector<std::wstring> Items;
	std::vector<size_t> Selected;
	size_t Current;
	unsigned long long Flags;
	int Updates;
}
Panel;

static intptr_t WINAPI panel_control(HANDLE const Handle, FILE_CONTROL_COMMANDS const Command, intptr_t const Index, void* const Data)
{
	CHECK(Handle == PANEL_ACTIVE);
	switch (Command)
	{
	case FCTL_GETPANELINFO:
		{
			auto& Info = *static_cast<PanelInfo*>(Data);
			Info.Flags = Panel.Flags;
			Info.ItemsNumber = Panel.Items.size();
			Info.SelectedItemsNumber = Panel.Selected.size();
			Info.CurrentItem = Panel.Current;
			return TRUE;
		}
	case FCTL_GETPANELDIRECTORY:
		if (Data)
			static_cast<FarPanelDirectory*>(Data)->Name = Panel.Directory.c_str();
		return sizeof(FarPanelDirectory);
	case FCTL_GETPANELITEM:
	case FCTL_GETSELECTEDPANELITEM:
		if (Data)
		{
			auto& Item = *static_cast<FarGetPluginPanelItem*>(Data)->Item;
			Item = {};
			const auto& Name = Panel.Items.at(Command == FCTL_GETPANELITEM? Index : Panel.Selected.at(Index));
			Item.FileName = Name.c_str();
			if (fs::is_directory(posix::to_native(Name.starts_with(L'/')? Name : Panel.Directory + L'/' + Name)))
				Item.FileAttributes = FILE_ATTRIBUTE_DIRECTORY;
		}
		return sizeof(PluginPanelItem);
	case FCTL_UPDATEPANEL:
		++Panel.Updates;
		return TRUE;
	default:
		CHECK(false);
		return FALSE;
	}
}

static void select(std::vector<std::wstring> Items, std::vector<size_t> Selected, size_t const Current = 0)
{
	Panel = { posix::from_native(Root + "/files"), std::move(Items), std::move(Selected), Current, PFLAGS_REALNAMES, 0 };
}

// The user

struct shown_menu
{
	std::wstring Title;
	std::vector<std::wstring> Items;
	std::vector<unsigned long long> Flags;
	intptr_t X;
};

static std::vector<shown_menu> Menus;
static std::vector<std::vector<std::wstring>> Shown;
static std::vector<std::wstring> Macros;
static std::wstring Clipboard;
// Returns the index of the item
static std::function<intptr_t(shown_menu const&, intptr_t& BreakCode)> Answer;
static std::function<void()> EditDialog;
static std::vector<FarDialogItem> Dialog;

static intptr_t WINAPI menu(const UUID* const PluginId, const UUID*, intptr_t const X, intptr_t, intptr_t, FARMENUFLAGS, const wchar_t* const Title, const wchar_t*, const wchar_t*, const FarKey*, intptr_t* const BreakCode, const FarMenuItem* const Items, size_t const Count)
{
	CHECK(*PluginId == MainGuid);
	shown_menu Menu{ Title, {}, {}, X };
	for (size_t i = 0; i != Count; ++i)
	{
		CHECK(!Items[i].AccelKey.VirtualKeyCode && !Items[i].AccelKey.ControlKeyState);
		Menu.Items.emplace_back(plain(Items[i].Text));
		Menu.Flags.emplace_back(Items[i].Flags);
	}
	Menus.emplace_back(Menu);
	CHECK(Menus.size() < 10);
	*BreakCode = -1;
	return Answer && Menus.size() < 10? Answer(Menu, *BreakCode) : -1;
}

static size_t find(shown_menu const& Menu, std::wstring_view const Name)
{
	return std::ranges::find(Menu.Items, Name) - Menu.Items.begin();
}

static auto choose(std::wstring const& Name)
{
	return [Name](shown_menu const& Menu, intptr_t&) -> intptr_t
	{
		const auto Index = find(Menu, Name);
		CHECK(Index != Menu.Items.size());
		if (Index == Menu.Items.size())
			return -1;
		CHECK(!(Menu.Flags[Index] & MIF_DISABLE));
		return Index;
	};
}

// Running the plugin

// The commands of the fake tools with the base names of the programs
static std::vector<strings> commands()
{
	std::vector<strings> Result;
	const auto Data = host::read_file(Log);
	bool Start = true;
	for (size_t Begin = 0; Begin < Data.size();)
	{
		const auto End = Data.find('\0', Begin);
		const auto Part = Data.substr(Begin, End - Begin);
		if (Start)
			Result.emplace_back();
		Start = Part.empty();
		if (!Start)
			Result.back().emplace_back(Part.substr(1));
		Begin = End + 1;
	}
	return Result;
}

static void reset()
{
	Menus.clear();
	Shown.clear();
	Macros.clear();
	Clipboard.clear();
	Panel.Updates = 0;
	fs::remove(Log);
}

static void open(host::plugin const& Plugin, OPENFROM const From, intptr_t const Data)
{
	reset();
	const OpenInfo Info{ sizeof(Info), From, &MenuGuid, Data };
	CHECK(!PLUGIN_FUNCTION(Plugin, OpenW)(&Info));
	CHECK(!host::OpenSettings);
}

static void command_line(host::plugin const& Plugin, std::wstring const& Str)
{
	const OpenCommandLineInfo Info{ sizeof(Info), Str.c_str() };
	open(Plugin, OPEN_COMMANDLINE, reinterpret_cast<intptr_t>(&Info));
}

static bool error(size_t const Id)
{
	return Shown.size() == 1 && Shown[0].size() == 2 && Shown[0][1] == Messages[Id];
}

static const size_t ErrorFolders = 23, ErrorShow = 24, ErrorInvoke = 25;

static void add_tool(std::string const& Name, std::string const& Tail = {})
{
	const auto Path = Root + "/bin/" + Name;
	fs::remove(Path);
	host::write_file(Path, "#!/bin/sh\n{ printf '>%s\\0' \"${0##*/}\" \"$@\"; printf '\\0'; } >> \"$EMENU_TEST_LOG\"\n" + Tail + "\n");
	chmod(Path.c_str(), 0700);
}

static void remove_tool(std::string const& Name)
{
	fs::remove(Root + "/bin/" + Name);
}

static std::string file(std::string const& Name)
{
	return Root + "/files/" + Name;
}

int main(int, char** Argv)
{
	const auto Library = fs::absolute(Argv[1]);

	// All the languages must have all the messages
	Messages = load_language(Library.parent_path() / "EMenuEng.lng");
	CHECK(Messages.size() == 48);
	size_t Languages = 0;
	for (const auto& i: fs::directory_iterator(Library.parent_path()))
	{
		if (i.path().extension() != ".lng")
			continue;
		++Languages;
		const auto Strings = load_language(i.path());
		CHECK(Strings.size() == Messages.size());
		CHECK(std::ranges::none_of(Strings, &std::wstring::empty));
	}
	CHECK(Languages == 9);

	const host::temp_directory Temp(Argv[2]);
	Root = fs::canonical(Temp.Path).native();
	Log = Root + "/log";
	fs::create_directories(Root + "/bin");
	fs::create_directories(Root + "/files/folder/sub");

	setenv("PATH", (Root + "/bin").c_str(), 1);
	setenv("EMENU_TEST_LOG", Log.c_str(), 1);
	setenv("TMPDIR", Root.c_str(), 1);
	setenv("EMENU_TEST_NAME", "folder", 1);
	for (const auto i: { "DISPLAY", "WAYLAND_DISPLAY", "XDG_CURRENT_DESKTOP", "DBUS_SESSION_BUS_ADDRESS" })
		unsetenv(i);

	const std::string Nasty = "-x $(touch pwned);`id`'\"&|*\\ żółć,%41";
	host::write_file(file("plain.txt"), "12345");
	host::write_file(file("with space"), "123");
	host::write_file(file(Nasty), "1");
	host::write_file(file("folder/inner"), "1");
	fs::create_symlink("plain.txt", file("link"));
	const auto Invalid = host::write_file(file("raw\xff"), "1");

	FarStandardFunctions Functions{ sizeof(Functions) };
	Functions.PointToName = host::point_to_name;
	Functions.AddEndSlash = host::add_end_slash;
	Functions.LStrnicmp = host::compare_n;
	Functions.CopyToClipboard = [](FARCLIPBOARD_TYPE const Type, const wchar_t* const Data) -> BOOL
	{
		CHECK(Type == FCT_STREAM);
		Clipboard = Data;
		return TRUE;
	};

	PluginStartupInfo Info{ sizeof(Info) };
	Info.FSF = &Functions;
	Info.GetMsg = [](const UUID* const Id, intptr_t const Index) -> const wchar_t*
	{
		CHECK(*Id == MainGuid);
		return Messages.at(Index).c_str();
	};
	Info.SettingsControl = host::settings_control;
	Info.PanelControl = panel_control;
	Info.Menu = menu;
	Info.Message = [](const UUID*, const UUID*, FARMESSAGEFLAGS, const wchar_t*, const wchar_t* const* const Items, size_t const Count, intptr_t) -> intptr_t
	{
		Shown.emplace_back(Items, Items + Count);
		return 0;
	};
	Info.MacroControl = [](const UUID*, FAR_MACRO_CONTROL_COMMANDS const Command, intptr_t const Param, void* const Data) -> intptr_t
	{
		CHECK(Command == MCTL_SENDSTRING && Param == MSSC_POST);
		Macros.emplace_back(static_cast<MacroSendMacroText*>(Data)->SequenceText);
		return TRUE;
	};
	Info.DialogInit = [](const UUID*, const UUID* const Id, intptr_t, intptr_t, intptr_t, intptr_t, const wchar_t*, const FarDialogItem* const Items, size_t const Count, intptr_t, FARDIALOGFLAGS, FARWINDOWPROC const Proc, void* const Param) -> HANDLE
	{
		CHECK(*Id == DialogGuid);
		Dialog.assign(Items, Items + Count);
		Proc(&Dialog, DN_INITDIALOG, 0, Param);
		return &Dialog;
	};
	Info.DialogRun = [](HANDLE) -> intptr_t
	{
		EditDialog();
		return std::ranges::find_if(Dialog, [](auto& Item){ return Item.Flags & DIF_DEFAULTBUTTON; }) - Dialog.begin();
	};
	Info.DialogFree = [](HANDLE){ Dialog.clear(); };
	Info.DefDlgProc = [](HANDLE, intptr_t, intptr_t, void*) -> intptr_t { return TRUE; };
	Info.SendDlgMessage = [](HANDLE, intptr_t const Msg, intptr_t const Index, void*) -> intptr_t
	{
		const auto& Item = Dialog.at(Index);
		switch (Msg)
		{
		case DM_GETCHECK: return Item.Selected;
		case DM_GETCONSTTEXTPTR: return reinterpret_cast<intptr_t>(Item.Data);
		case DM_ENABLE: return TRUE;
		default: CHECK(false); return 0;
		}
	};

#ifdef __APPLE__
	const std::string Opener = "open";
	const auto Trash = [](strings const& Paths){ strings Result{ "trash" }; Result.insert(Result.end(), Paths.begin(), Paths.end()); return Result; };
	for (const auto i: { "open", "osascript", "qlmanage", "trash", "diskutil" })
		add_tool(i);
#else
	const std::string Opener = "xdg-open";
	const auto Trash = [](strings const& Paths){ strings Result{ "gio", "trash" }; Result.insert(Result.end(), Paths.begin(), Paths.end()); return Result; };
	for (const auto i: { "xdg-open", "gio", "gdbus", "dbus-send" })
		add_tool(i);
#endif

	{
		const host::plugin Plugin(Library.c_str());
		PLUGIN_FUNCTION(Plugin, SetStartupInfoW)(&Info);

		PluginInfo Description{};
		PLUGIN_FUNCTION(Plugin, GetPluginInfoW)(&Description);
		CHECK(Description.Flags == PF_FULLCMDLINE);
		CHECK(Description.PluginMenu.Count == 1 && Description.PluginMenu.Guids[0] == MenuGuid);
		CHECK(Description.PluginMenu.Strings[0] == Messages[0]);
		CHECK(!std::wcscmp(Description.CommandPrefix, L"rclk:rclk_txt:rclk_gui:rclk_cmd:rclk_item"));

		// The names reach the program verbatim
		const auto NastyName = posix::from_native(Nasty);
		select({ L"..", L"plain.txt", L"with space", NastyName }, { 3 }, 3);
		Answer = choose(L"Open");
		open(Plugin, OPEN_FILEPANEL, 0);
		CHECK(Menus.size() == 1 && Menus[0].Title == NastyName);
		CHECK(commands() == std::vector<strings>{ { Opener, file(Nasty) } });
		CHECK(!fs::exists("pwned") && !fs::exists(file("pwned")));
		CHECK(Panel.Updates == 1);

		if (Invalid)
		{
			select({ posix::from_native("raw\xff") }, { 0 });
			open(Plugin, OPEN_FILEPANEL, 0);
			CHECK(commands() == std::vector<strings>{ { Opener, file("raw\xff") } });
		}

		// Several files, the current one is the first
		select({ L"..", L"plain.txt", L"with space", L"folder" }, { 1, 2, 3 }, 2);
		open(Plugin, OPEN_FILEPANEL, 0);
		CHECK(Menus.size() == 1 && Menus[0].Title == L"2 file(s), 1 folder(s)");
		CHECK(Menus[0].Flags[find(Menus[0], L"Rename")] & MIF_DISABLE);
#ifdef __APPLE__
		CHECK(commands() == std::vector<strings>{ { "open", file("with space"), file("plain.txt"), file("folder") } });
#else
		CHECK(commands() == std::vector<strings>{ { "xdg-open", file("with space") }, { "xdg-open", file("plain.txt") }, { "xdg-open", file("folder") } });
#endif

		// The current folder
		select({ L"..", L"plain.txt" }, { 0 });
		open(Plugin, OPEN_FILEPANEL, 0);
		CHECK(Menus.size() == 1 && Menus[0].Title == L"files/");
		CHECK(commands() == std::vector<strings>{ { Opener, Root + "/files" } });

		// Right click: at the position of the mouse
		select({ L"plain.txt" }, { 0 });
		const COORD Mouse{ 7, 5 };
		open(Plugin, OPEN_FILEPANEL, reinterpret_cast<intptr_t>(&Mouse));
		CHECK(Menus.size() == 1 && Menus[0].X == 7);

		// The main menu, back to it and the list of volumes
		int Step = 0;
		Answer = [&](shown_menu const& Menu, intptr_t& BreakCode) -> intptr_t
		{
			switch (Step++)
			{
			case 0:
				CHECK(Menu.Items[0].starts_with(L"Context menu") && Menu.Items[1].starts_with(L"My Computer"));
				return 1;
			case 1:
				CHECK(Menu.Title == L"My Computer" && Menu.Items.at(0) == L"/");
				return 0;
			case 2:
				CHECK(Menu.Title == L"/");
				CHECK(find(Menu, L"Move to Trash") == Menu.Items.size() && find(Menu, L"Rename") == Menu.Items.size());
				BreakCode = 1; // Left
				return 0;
			default:
				return -1;
			}
		};
		open(Plugin, OPEN_PLUGINSMENU, 0);
		CHECK(Step == 4 && commands().empty() && Shown.empty() && !Panel.Updates);

		// The drive menu of Far
		struct { const wchar_t* CmdLine; BOOL Apps; COORD MousePos; } Drive{};
		const auto DrivePath = posix::from_native(file("with space"));
		Drive.CmdLine = DrivePath.c_str();
		Drive.Apps = TRUE;
		Answer = choose(L"Open");
		open(Plugin, OPEN_LEFTDISKMENU, reinterpret_cast<intptr_t>(&Drive));
		CHECK(commands() == std::vector<strings>{ { Opener, file("with space") } });

		// Command line: quotes, variables, relative and absolute names
		select({ L"plain.txt" }, { 0 });
		Answer = {};
		command_line(Plugin, L"rclk_cmd:open \"with space\" ./%EMENU_TEST_NAME%/ " + posix::from_native(file("plain.txt")));
		CHECK(Shown.empty() && Menus.empty());
#ifdef __APPLE__
		CHECK(commands() == std::vector<strings>{ { "open", file("with space"), file("folder"), file("plain.txt") } });
#else
		CHECK(commands() == std::vector<strings>{ { "xdg-open", file("with space") }, { "xdg-open", file("folder") }, { "xdg-open", file("plain.txt") } });
#endif
		command_line(Plugin, L"rclk_item:\"copy path\" folder plain.txt");
		CHECK(Clipboard == posix::from_native(file("folder") + '\n' + file("plain.txt")));
		command_line(Plugin, L"rclk_cmd:copyaspath");
		CHECK(Clipboard == posix::from_native(file("plain.txt")));
		command_line(Plugin, L"rclk_txt:folder");
		CHECK(Menus.size() == 1 && Menus[0].Title == L"folder/" && Shown.empty());
		command_line(Plugin, L"rclk_cmd:copyaspath /");
		CHECK(Clipboard == L"/");

		// Errors
		command_line(Plugin, L"rclk_cmd:open plain.txt folder/inner");
		CHECK(error(ErrorFolders) && commands().empty());
		command_line(Plugin, L"rclk_cmd:open missing");
		CHECK(error(ErrorShow) && commands().empty());
		command_line(Plugin, L"rclk_cmd:nonsense plain.txt");
		CHECK(error(ErrorInvoke) && commands().empty());
		command_line(Plugin, L"rclk_gui:plain.txt");
		CHECK(error(ErrorShow) && Menus.empty());
		Panel.Flags = PFLAGS_PLUGIN;
		command_line(Plugin, L"rclk_cmd:open");
		CHECK(error(ErrorShow) && commands().empty());

		// The commands executed by Far work only for the panel
		select({ L"plain.txt", L"link" }, { 0 });
		command_line(Plugin, L"rclk_cmd:rename");
		CHECK(Macros == std::vector<std::wstring>{ L"Keys'ShiftF6'" } && !Panel.Updates);
		command_line(Plugin, L"rclk_cmd:rename link");
		CHECK(Macros.empty() && error(ErrorInvoke));
		Panel.Current = 1;
		command_line(Plugin, L"rclk_cmd:rename");
		CHECK(Macros.empty() && error(ErrorInvoke));

		// Trash, the link itself and not its target
		command_line(Plugin, L"rclk_cmd:delete link \"with space\"");
		CHECK(commands() == std::vector<strings>{ Trash({ file("link"), file("with space") }) });

		// Information
		command_line(Plugin, L"rclk_cmd:information plain.txt");
		CHECK(Shown.size() == 1 && !Panel.Updates);
		const auto contains = [](std::wstring const& Str){ return !Shown.empty() && std::ranges::find(Shown[0], Str) != Shown[0].end(); };
		chmod(file("plain.txt").c_str(), 0640);
		command_line(Plugin, L"rclk_cmd:information plain.txt");
		CHECK(contains(posix::from_native(file("plain.txt"))));
		CHECK(contains(L"Type: file") && contains(L"Size: 5") && contains(L"Permissions: rw-r----- (0640)"));
		command_line(Plugin, L"rclk_cmd:information link");
		CHECK(contains(L"Type: symbolic link") && contains(L"Link target: plain.txt"));
		command_line(Plugin, L"rclk_cmd:information plain.txt \"with space\" folder");
		CHECK(contains(L"Size: 8"));

		// The file manager
#ifdef __APPLE__
		command_line(Plugin, L"rclk_cmd:reveal plain.txt \"with space\"");
		CHECK(commands() == std::vector<strings>{ { "open", "-R", file("plain.txt"), file("with space") } });
		command_line(Plugin, L"rclk_cmd:quicklook plain.txt");
		CHECK(commands() == std::vector<strings>{ { "qlmanage", "-p", file("plain.txt") } });
		for (const auto i: { L"copy", L"properties" })
		{
			command_line(Plugin, std::wstring(L"rclk_cmd:") + i + L" \"with space\"");
			CHECK(commands().size() == 1 && commands()[0].front() == "osascript" && commands()[0].back() == file("with space"));
		}
		remove_tool("trash");
		command_line(Plugin, L"rclk_cmd:delete link");
		CHECK(commands().size() == 1 && commands()[0].front() == "osascript" && commands()[0].back() == file("link"));
		add_tool("trash");
#else
		const auto call = [&](std::string const& Method, std::string const& Uris)
		{
			return strings{ "gdbus", "call", "--session", "--timeout", "10", "--dest", "org.freedesktop.FileManager1", "--object-path", "/org/freedesktop/FileManager1",
				"--method", "org.freedesktop.FileManager1." + Method, Uris, "" };
		};
		// The path of the build directory can contain anything
		const auto encode = [](std::string const& Str)
		{
			std::string Result;
			for (const auto Char: Str)
			{
				const auto Byte = static_cast<unsigned char>(Char);
				char Buffer[4];
				std::snprintf(Buffer, sizeof(Buffer), "%%%02X", Byte);
				Result += Byte < 0x80 && (std::isalnum(Byte) || std::strchr("/-._~", Byte))? std::string(1, Char) : Buffer;
			}
			return Result;
		};
		const auto Uri = "file://" + encode(Root + "/files/");

		command_line(Plugin, L"rclk_cmd:properties plain.txt \"with space\"");
		CHECK(commands() == std::vector<strings>{ call("ShowItemProperties", "['" + Uri + "plain.txt','" + Uri + "with%20space']") });
		select({ NastyName }, { 0 });
		command_line(Plugin, L"rclk_cmd:reveal");
		CHECK(commands() == std::vector<strings>{ call("ShowItems", "['" + Uri +
			"-x%20%24%28touch%20pwned%29%3B%60id%60%27%22%26%7C%2A%5C%20%C5%BC%C3%B3%C5%82%C4%87%2C%2541']") });

		// No such interface: try everything else
		add_tool("gdbus", "exit 1");
		add_tool("dbus-send", "exit 1");
		command_line(Plugin, L"rclk_cmd:reveal plain.txt");
		CHECK(commands().size() == 3 && commands()[1].front() == "dbus-send" && commands()[1].at(6) == "array:string:" + Uri + "plain.txt");
		CHECK(commands().back() == strings{ "xdg-open", Root + "/files" } && Shown.empty());
		command_line(Plugin, L"rclk_cmd:properties plain.txt");
		CHECK(commands().size() == 2 && error(ErrorInvoke));

		// The clipboard: not available without a display
		command_line(Plugin, L"rclk_cmd:copy plain.txt");
		CHECK(error(ErrorInvoke));
		const auto Input = Root + "/input";
		setenv("EMENU_TEST_INPUT", Input.c_str(), 1);
		add_tool("xclip", "/bin/cat > \"$EMENU_TEST_INPUT\"");
		add_tool("wl-copy", "/bin/cat > \"$EMENU_TEST_INPUT\"");
		setenv("DISPLAY", ":test", 1);
		command_line(Plugin, L"rclk_cmd:cut plain.txt \"with space\"");
		CHECK(commands() == std::vector<strings>{ { "xclip", "-selection", "clipboard", "-t", "x-special/gnome-copied-files", "-i" } });
		CHECK(host::read_file(Input) == "cut\n" + Uri + "plain.txt\n" + Uri + "with%20space");
		setenv("WAYLAND_DISPLAY", "test", 1);
		setenv("XDG_CURRENT_DESKTOP", "KDE", 1);
		command_line(Plugin, L"rclk_cmd:copy plain.txt");
		CHECK(commands() == std::vector<strings>{ { "wl-copy", "--type", "text/uri-list" } });
		CHECK(host::read_file(Input) == Uri + "plain.txt\r\n");
		command_line(Plugin, L"rclk_cmd:cut plain.txt");
		CHECK(error(ErrorInvoke) && commands().empty());
#endif

		// A failed program, a slow program and no program at all
		add_tool(Opener, "exit 3");
		command_line(Plugin, L"rclk_cmd:open plain.txt");
		CHECK(commands().size() == 1 && error(ErrorInvoke) && !Panel.Updates);
		add_tool(Opener, "/bin/sleep 3");
		const auto Begin = std::chrono::steady_clock::now();
		command_line(Plugin, L"rclk_cmd:open plain.txt");
		CHECK(std::chrono::steady_clock::now() - Begin < std::chrono::milliseconds(2500));
		CHECK(Shown.empty() && Panel.Updates == 1);
		remove_tool(Opener);
#ifndef __APPLE__
		command_line(Plugin, L"rclk_cmd:open plain.txt");
		CHECK(commands() == std::vector<strings>{ { "gio", "open", file("plain.txt") } });
		remove_tool("gio");
#endif
		command_line(Plugin, L"rclk:plain.txt");
		CHECK(Menus.size() == 1 && Menus[0].Flags[find(Menus[0], L"Open")] & MIF_DISABLE);
		command_line(Plugin, L"rclk_cmd:open plain.txt");
		CHECK(error(ErrorInvoke));

		// Configuration
		EditDialog = []
		{
			const auto set = [](size_t const Id, intptr_t const Value)
			{
				const auto Item = std::ranges::find_if(Dialog, [&](auto& i){ return i.Data && Messages[Id] == i.Data; });
				CHECK(Item != Dialog.end());
				if (Item != Dialog.end())
					Item->Selected = Value;
			};
			CHECK(std::ranges::none_of(Dialog, [](auto& i){ return i.Data && Messages[2] == i.Data; }));
			set(3, 1); // Delete using Far
			set(4, 0); // Clear selection
			set(7, 0); // No additional information
			set(9, 1); // Commands
		};
		const ConfigureInfo Configure{ sizeof(Configure), &MenuGuid };
		CHECK(PLUGIN_FUNCTION(Plugin, ConfigureW)(&Configure));
		CHECK(!host::OpenSettings);
		CHECK(host::Numbers[L"DelUsingFar"] == 1 && host::Numbers[L"ClearSelection"] == 0 && host::Numbers[L"Helptext"] == 2);

		select({ L"plain.txt" }, { 0 });
		command_line(Plugin, L"rclk_cmd:delete");
		CHECK(Macros == std::vector<std::wstring>{ L"Keys'F8'" });
		// F8 would delete something else
		command_line(Plugin, L"rclk_cmd:delete link");
		CHECK(Macros.empty());
		Answer = choose(L"Copy path (copyaspath)");
		command_line(Plugin, L"rclk:");
		CHECK(Clipboard == posix::from_native(file("plain.txt")) && !Panel.Updates);

		const ExitInfo Exit{ sizeof(Exit) };
		PLUGIN_FUNCTION(Plugin, ExitFARW)(&Exit);
	}

	// The settings are loaded again
	{
		const host::plugin Plugin(Library.c_str());
		PLUGIN_FUNCTION(Plugin, SetStartupInfoW)(&Info);
		select({ L"plain.txt" }, { 0 });
		command_line(Plugin, L"rclk_cmd:delete");
		CHECK(Macros == std::vector<std::wstring>{ L"Keys'F8'" });
		const ExitInfo Exit{ sizeof(Exit) };
		PLUGIN_FUNCTION(Plugin, ExitFARW)(&Exit);
	}

	CHECK(host::read_file(file("plain.txt")) == "12345");
	return host::Failures? 1 : 0;
}
#endif
