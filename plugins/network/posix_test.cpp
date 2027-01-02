/*
Functional tests of Network.so through the Far plugin API.

All network mounts are entries of a fixture table that point to local temporary directories.
The mount table of the system is only read, nothing that is really mounted is touched, and nothing is connected.
*/

#include <posix/plugin_test_host.hpp>
#include "NetLng.hpp"
#include "network_posix.hpp"

#include <cstdarg>
#include <utility>

using namespace std::string_literals;
namespace fs = std::filesystem;

// The host

struct item
{
	std::wstring Name, Path, Comment;
	uintptr_t Attributes;
};

struct settings_key
{
	size_t Parent;
	std::wstring Name;
	std::map<std::wstring, unsigned long long> Numbers;
	std::map<std::wstring, std::wstring> Strings;
	bool Deleted{};
};

static const host::plugin* Plugin;
static std::wstring Root;

static HANDLE Panel; // Reset by FCTL_CLOSEPANEL, as in Far
static std::vector<item> Items;
static std::vector<size_t> Selected;
static size_t Current;
static bool ShowHidden;
static bool FindResult;
static std::wstring ClosedTo, InsertedText, Clipboard;
static bool CommandLineCleared;

static std::vector<settings_key> Keys(1);
static std::vector<FarDialogItem> Dialog;
static int Dialogs, DialogAnswer = 1;
static std::map<intptr_t, intptr_t> DialogChanges;
static std::wstring DialogText;

static int Warnings, WarningError, MessageAnswer;
static std::wstring MessageText;
static std::vector<std::wstring> MenuItems;
static intptr_t MenuAnswer;
static int Menus;

static const wchar_t* WINAPI get_msg(const UUID* Id, intptr_t const Message)
{
	switch (Message)
	{
	case MFavorites:                 return L"Favorites";
	case MConfirmDisconnectQuestion: return L"Disconnect %s?";
	case MNetCannotDisconnect:       return L"Cannot disconnect %s";
	case MRemoveFavItem:             return L"Remove %s";
	case MRemoveFavItems:            return L"Remove %d items";
	default:                         return host::get_msg(Id, Message);
	}
}

static void close_panel()
{
	const auto Handle = std::exchange(Panel, nullptr);
	if (!Handle)
		return;

	const ProcessPanelEventInfo Event{ sizeof(Event), FE_CLOSE, nullptr, Handle };
	PLUGIN_FUNCTION(*Plugin, ProcessPanelEventW)(&Event);
	const ClosePanelInfo Info{ sizeof(Info), Handle };
	PLUGIN_FUNCTION(*Plugin, ClosePanelW)(&Info);
}

static void update(HANDLE Handle)
{
	GetFindDataInfo Info{ sizeof(Info), Handle };
	FindResult = PLUGIN_FUNCTION(*Plugin, GetFindDataW)(&Info) != 0;
	if (!FindResult)
		return;

	Items.clear();
	Selected.clear();
	Current = 0;
	for (size_t i = 0; i != Info.ItemsNumber; ++i)
	{
		const auto& Item = Info.PanelItem[i];
		CHECK(Item.CustomColumnNumber == 2);
		Items.push_back({ Item.FileName, Item.CustomColumnData[0], Item.CustomColumnData[1], Item.FileAttributes });
	}

	const FreeFindDataInfo Free{ sizeof(Free), Handle, Info.PanelItem, Info.ItemsNumber };
	PLUGIN_FUNCTION(*Plugin, FreeFindDataW)(&Free);
}

static intptr_t WINAPI panel_control(HANDLE Handle, FILE_CONTROL_COMMANDS Command, intptr_t Index, void* Data)
{
	switch (Command)
	{
	case FCTL_GETPANELINFO:
		{
			auto& Info = *static_cast<PanelInfo*>(Data);
			Info.ItemsNumber = Items.size();
			Info.SelectedItemsNumber = Items.empty()? 0 : std::max(Selected.size(), size_t{ 1 });
			Info.CurrentItem = Current;
			Info.ViewMode = 3;
			if (ShowHidden)
				Info.Flags |= PFLAGS_SHOWHIDDEN;
			return TRUE;
		}

	case FCTL_GETPANELITEM:
	case FCTL_GETSELECTEDPANELITEM:
		if (Data)
		{
			auto& Item = *static_cast<FarGetPluginPanelItem*>(Data)->Item;
			Item = {};
			const size_t Real = Command == FCTL_GETPANELITEM? Index : Selected.empty()? Current : Selected.at(Index);
			Item.FileName = Items.at(Real).Name.c_str();
		}
		return sizeof(PluginPanelItem);

	case FCTL_UPDATEPANEL:
		update(Handle);
		return TRUE;

	case FCTL_REDRAWPANEL:
		if (Data)
			Current = static_cast<const PanelRedrawInfo*>(Data)->CurrentItem;
		return TRUE;

	case FCTL_SETCMDLINE:
		CommandLineCleared = !*static_cast<const wchar_t*>(Data);
		return TRUE;

	case FCTL_INSERTCMDLINE:
		InsertedText = static_cast<const wchar_t*>(Data);
		return TRUE;

	case FCTL_CLOSEPANEL:
		ClosedTo = static_cast<const wchar_t*>(Data);
		CHECK(Handle == Panel);
		close_panel();
		return TRUE;

	default:
		CHECK(false);
		return FALSE;
	}
}

static size_t find_key(size_t const Parent, std::wstring_view const Name)
{
	for (size_t i = 1; i != Keys.size(); ++i)
	{
		if (!Keys[i].Deleted && Keys[i].Parent == Parent && Keys[i].Name == Name)
			return i;
	}
	return 0;
}

static intptr_t WINAPI settings_control(HANDLE, FAR_SETTINGS_CONTROL_COMMANDS const Command, intptr_t, void* const Data)
{
	static int Handle;
	static std::vector<FarSettingsName> Names;

	switch (Command)
	{
	case SCTL_CREATE:
		++host::OpenSettings;
		static_cast<FarSettingsCreate*>(Data)->Handle = &Handle;
		return TRUE;

	case SCTL_FREE:
		--host::OpenSettings;
		return TRUE;

	case SCTL_GET:
		{
			auto& Item = *static_cast<FarSettingsItem*>(Data);
			if (Item.Type == FST_UNKNOWN)
			{
				CHECK(Item.Root == FSSF_CONFIRMATIONS && Item.Name == L"RemoveConnection"s);
				Item.Type = FST_QWORD;
				Item.Number = 1;
				return TRUE;
			}

			const auto& Key = Keys.at(Item.Root);
			if (Item.Type == FST_QWORD)
			{
				const auto Value = Key.Numbers.find(Item.Name);
				if (Value == Key.Numbers.cend())
					return FALSE;
				Item.Number = Value->second;
				return TRUE;
			}

			const auto Value = Key.Strings.find(Item.Name);
			if (Value == Key.Strings.cend())
				return FALSE;
			Item.String = Value->second.c_str();
			return TRUE;
		}

	case SCTL_SET:
		{
			const auto& Item = *static_cast<const FarSettingsItem*>(Data);
			if (Item.Type == FST_QWORD)
				Keys.at(Item.Root).Numbers[Item.Name] = Item.Number;
			else
				Keys.at(Item.Root).Strings[Item.Name] = Item.String;
			return TRUE;
		}

	case SCTL_ENUM:
		{
			auto& Enum = *static_cast<FarSettingsEnum*>(Data);
			Names.clear();
			for (size_t i = 1; i != Keys.size(); ++i)
			{
				if (!Keys[i].Deleted && Keys[i].Parent == Enum.Root)
					Names.push_back({ Keys[i].Name.c_str(), FST_SUBKEY });
			}
			Enum.Count = Names.size();
			Enum.Items = Names.data();
			return TRUE;
		}

	case SCTL_CREATESUBKEY:
	case SCTL_OPENSUBKEY:
		{
			const auto& Value = *static_cast<const FarSettingsValue*>(Data);
			if (const auto Key = find_key(Value.Root, Value.Value))
				return Key;
			if (Command == SCTL_OPENSUBKEY)
				return 0;
			Keys.push_back({ Value.Root, Value.Value });
			return Keys.size() - 1;
		}

	case SCTL_DELETE:
		{
			const auto& Value = *static_cast<const FarSettingsValue*>(Data);
			CHECK(Value.Root && !Value.Value);
			Keys.at(Value.Root).Deleted = true;
			return TRUE;
		}

	default:
		CHECK(false);
		return FALSE;
	}
}

// The format is the same as in Far: %s is a wide string
static int WINAPIV format(wchar_t* Dest, const wchar_t* Format, ...)
{
	std::wstring Native = Format;
	for (size_t i = 0; (i = Native.find(L"%s", i)) != Native.npos; i += 3)
		Native.replace(i, 2, L"%ls");

	va_list Args;
	va_start(Args, Format);
	const auto Result = std::vswprintf(Dest, 32000, Native.c_str(), Args);
	va_end(Args);
	return Result;
}

static void start()
{
	FarStandardFunctions Functions{ sizeof(Functions) };
	Functions.sprintf = format;
	Functions.PointToName = host::point_to_name;
	Functions.Trim = host::trim;
	Functions.Unquote = [](wchar_t* Str)
	{
		std::wstring Value = Str;
		std::erase(Value, L'"');
		std::wcscpy(Str, Value.c_str());
	};
	Functions.QuoteSpaceOnly = [](wchar_t* Str)
	{
		const std::wstring Value = Str;
		return Value.contains(L' ')? std::wcscpy(Str, (L'"' + Value + L'"').c_str()) : Str;
	};
	Functions.CopyToClipboard = [](FARCLIPBOARD_TYPE Type, const wchar_t* Data) -> BOOL
	{
		CHECK(Type == FCT_STREAM);
		Clipboard = Data;
		return TRUE;
	};

	PluginStartupInfo Info{ sizeof(Info) };
	Info.FSF = &Functions;
	Info.GetMsg = get_msg;
	Info.SettingsControl = settings_control;
	Info.PanelControl = panel_control;
	Info.Message = [](const UUID*, const UUID*, FARMESSAGEFLAGS Flags, const wchar_t*, const wchar_t* const* Text, size_t Count, intptr_t) -> intptr_t
	{
		WarningError = errno;
		if (Flags & FMSG_WARNING)
			++Warnings;
		if (Flags & FMSG_ALLINONE)
			MessageText = static_cast<const wchar_t*>(static_cast<const void*>(Text));
		else
			MessageText = Count > 1? Text[1] : L"";
		return MessageAnswer;
	};
	Info.Menu = [](const UUID*, const UUID*, intptr_t, intptr_t, intptr_t, FARMENUFLAGS, const wchar_t*, const wchar_t*, const wchar_t*, const FarKey*, intptr_t*, const FarMenuItem* Data, size_t Count) -> intptr_t
	{
		++Menus;
		MenuItems.clear();
		for (size_t i = 0; i != Count; ++i)
			MenuItems.emplace_back(Data[i].Text);
		return MenuAnswer;
	};
	Info.DialogInit = [](const UUID*, const UUID*, intptr_t, intptr_t, intptr_t, intptr_t, const wchar_t*, const FarDialogItem* Data, size_t Count, intptr_t, FARDIALOGFLAGS, FARWINDOWPROC, void*) -> HANDLE
	{
		Dialog.assign(Data, Data + Count);
		return &Dialog;
	};
	Info.DialogRun = [](HANDLE) -> intptr_t
	{
		++Dialogs;
		DialogText.clear();
		for (auto& Item: Dialog)
		{
			if (Item.Data)
				DialogText += Item.Data + L"\n"s;

			for (const auto& [Message, Value]: DialogChanges)
			{
				if (Item.Data && !std::wcscmp(Item.Data, get_msg({}, Message)))
				{
					CHECK(Item.Type == DI_CHECKBOX || Item.Type == DI_RADIOBUTTON);
					Item.Selected = Value;
				}
			}
		}
		if (!DialogAnswer)
			return -1;
		return std::ranges::find_if(Dialog, [](auto& Item){ return Item.Flags & DIF_DEFAULTBUTTON; }) - Dialog.begin();
	};
	Info.DialogFree = [](HANDLE){ Dialog.clear(); };
	Info.SendDlgMessage = [](HANDLE, intptr_t Msg, intptr_t Index, void*) -> intptr_t
	{
		CHECK(Msg == DM_GETCHECK);
		return Dialog.at(Index).Selected;
	};
	PLUGIN_FUNCTION(*Plugin, SetStartupInfoW)(&Info);
}

// Actions

static bool open_command(std::wstring Line)
{
	close_panel();
	const OpenCommandLineInfo Command{ sizeof(Command), Line.c_str() };
	const OpenInfo Info{ sizeof(Info), OPEN_COMMANDLINE, {}, reinterpret_cast<intptr_t>(&Command) };
	Panel = PLUGIN_FUNCTION(*Plugin, OpenW)(&Info);
	if (Panel)
	{
		const auto Saved = Current;
		update(Panel);
		Current = Saved;
	}
	return Panel != nullptr;
}

static bool set_directory(std::wstring const& Name, OPERATION_MODES const Mode = OPM_NONE)
{
	if (!Panel)
	{
		CHECK(!"The panel is closed");
		return false;
	}

	const SetDirectoryInfo Info{ sizeof(Info), Panel, Name.c_str(), {}, Mode };
	const auto Result = PLUGIN_FUNCTION(*Plugin, SetDirectoryW)(&Info) != 0;
	if (Panel)
		update(Panel);
	return Result;
}

static OpenPanelInfo panel_info()
{
	OpenPanelInfo Info{ sizeof(Info), Panel };
	PLUGIN_FUNCTION(*Plugin, GetOpenPanelInfoW)(&Info);
	return Info;
}

static std::wstring directory()
{
	return panel_info().CurDir;
}

static std::wstring key_title(WORD const Key)
{
	const auto Info = panel_info();
	for (size_t i = 0; i != Info.KeyBar->CountLabels; ++i)
	{
		const auto& Label = Info.KeyBar->Labels[i];
		if (Label.Key.VirtualKeyCode == Key && !Label.Key.ControlKeyState)
			return Label.Text;
	}
	return L"?";
}

static bool press(WORD const Key, DWORD const State = 0)
{
	ProcessPanelInputInfo Info{ sizeof(Info), Panel };
	Info.Rec.EventType = KEY_EVENT;
	Info.Rec.Event.KeyEvent.bKeyDown = TRUE;
	Info.Rec.Event.KeyEvent.wVirtualKeyCode = Key;
	Info.Rec.Event.KeyEvent.dwControlKeyState = State;
	return PLUGIN_FUNCTION(*Plugin, ProcessPanelInputW)(&Info) != 0;
}

static const item* find(std::wstring_view const Name)
{
	const auto Iterator = std::ranges::find(Items, Name, &item::Name);
	return Iterator == Items.cend()? nullptr : &*Iterator;
}

static bool select(std::initializer_list<std::wstring_view> const Names)
{
	Selected.clear();
	for (const auto& Name: Names)
	{
		const auto Item = find(Name);
		if (!Item)
			return false;
		Selected.emplace_back(Item - Items.data());
	}
	Current = Selected.front();
	return true;
}

static void delete_selected()
{
	std::vector<std::vector<const wchar_t*>> Columns;
	std::vector<PluginPanelItem> Data;
	for (const auto i: Selected)
		Columns.push_back({ Items[i].Path.c_str(), Items[i].Comment.c_str() });
	for (size_t i = 0; i != Selected.size(); ++i)
	{
		auto& Item = Data.emplace_back();
		Item.FileName = Items[Selected[i]].Name.c_str();
		Item.CustomColumnData = Columns[i].data();
		Item.CustomColumnNumber = 2;
	}
	const DeleteFilesInfo Info{ sizeof(Info), Panel, Data.data(), Data.size() };
	CHECK(PLUGIN_FUNCTION(*Plugin, DeleteFilesW)(&Info));
	update(Panel);
}

static int take_warnings()
{
	return std::exchange(Warnings, 0);
}

// The fixture

class table
{
public:
	explicit table(std::string Name): m_Name(std::move(Name)) {}

	void add(std::string_view const Source, std::string_view const Path, std::string_view const Type, std::string_view const Options = "rw")
	{
		m_Data += escape(Source) + ' ' + escape(Path) + ' ' + std::string(Type) + ' ' + std::string(Options) + " 0 0\n";
	}

	void write()
	{
		fs::remove(m_Name);
		host::write_file(m_Name, std::exchange(m_Data, {}));
	}

private:
	static std::string escape(std::string_view const Str)
	{
		std::string Result;
		for (const auto i: Str)
		{
			if (i == ' ')
				Result += "\\040";
			else if (i == '\\')
				Result += "\\134";
			else
				Result += i;
		}
		return Result;
	}

	std::string m_Name, m_Data;
};

static void write_table(std::string const& Path, bool const WithFiles = true)
{
	table Table(Path + "/table");
	Table.add("/dev/disk", "/", "ext4");
	Table.add("tmpfs", Path + "/tmp", "tmpfs");
	Table.add("systemd-1", Path + "/auto", "autofs");
	Table.add("nas:/export/data", Path + "/mnt/data", "nfs4");
	Table.add("NAS:/export/my docs", Path + "/mnt/my docs", "nfs", "ro,relatime");
	Table.add("nas:/export/data", Path + "/mnt/data2", "nfs4");
	Table.add("nas:/hidden", Path + "/mnt/below", "nfs");
	Table.add("/dev/other", Path + "/mnt/below", "ext4");
	Table.add("//nas/Backup$", Path + "/mnt/backup", "cifs");
	if (WithFiles)
		Table.add("//DOMAIN;user:secret@Files/Public", Path + "/mnt/public", "cifs");
	Table.add("user@build:", Path + "/mnt/home", "fuse.sshfs");
	Table.add("user@build:/", Path + "/mnt/root", "fuse.sshfs");
	Table.add("[fe80::1]:/v6", Path + "/mnt/v6", "nfs");
	Table.add("https://user:secret@dav.example:8443/remote.php/my%20files?token=secret", Path + "/mnt/dav", "fuse");
	Table.add("//user:sec/ret@strange/share", Path + "/mnt/strange", "cifs");
	Table.add("//user@mac/My%20Share", Path + "/mnt/mac", "smbfs");
	Table.add("C:\\", Path + "/mnt/vm", "9p");
	Table.add("nas:/gone", Path + "/mnt/gone", "nfs");
	Table.write();
}

static void test_browse()
{
	CHECK(open_command(L"net:"));
	CHECK(FindResult);
	CHECK(directory().empty());

	std::vector<std::wstring> Names;
	for (const auto& i: Items)
	{
		Names.emplace_back(i.Name);
		CHECK(i.Path.empty());
		CHECK(i.Attributes == FILE_ATTRIBUTE_DIRECTORY);
	}
	CHECK(Names == std::vector<std::wstring>{ L"Favorites", L"//nas", L"//files", L"//build", L"//[fe80::1]", L"//dav.example:8443", L"//cifs", L"//mac", L"//9p" });
	CHECK(key_title(VK_F8).empty());

	CHECK(set_directory(L"//nas"));
	CHECK(directory() == L"//nas");
	CHECK(panel_info().Flags & OPIF_REALNAMES);
	CHECK(key_title(VK_F4) == L"Favorites");
	CHECK(key_title(VK_F5).empty() && key_title(VK_F6).empty());
	CHECK(key_title(VK_F8) == get_msg({}, MF8));
	CHECK(Items.size() == 3);
	const auto Data = find(L"//nas/export/data");
	CHECK(Data && Data->Path == Root + L"/mnt/data" && Data->Comment == L"nfs4");
	const auto Documents = find(L"//nas/export/my docs");
	CHECK(Documents && Documents->Path == Root + L"/mnt/my docs" && Documents->Comment == L"nfs, ro");
	// Something else is mounted there
	CHECK(!find(L"//nas/hidden"));
	// Hidden in Far too
	CHECK(!find(L"//nas/Backup$"));

	ShowHidden = true;
	update(Panel);
	const auto Backup = find(L"//nas/Backup$");
	CHECK(Items.size() == 4 && Backup && Backup->Attributes == (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_HIDDEN));
	ShowHidden = false;

	CHECK(set_directory(L".."));
	CHECK(directory().empty());
	CHECK(!set_directory(L".."));

	const std::pair<const wchar_t*, std::vector<std::wstring>> Shares[]
	{
		{ L"//files", { L"//files/Public" } },
		{ L"//build", { L"//build/~", L"//build/." } },
		{ L"//[fe80::1]", { L"//[fe80::1]/v6" } },
		{ L"//dav.example:8443", { L"//dav.example:8443/remote.php/my files" } },
		// Cannot be parsed reliably, so the source is not shown
		{ L"//cifs", { L"//cifs" + Root + L"/mnt/strange" } },
		{ L"//mac", { L"//mac/My Share" } },
		{ L"//9p", { L"//9p" + Root + L"/mnt/vm" } },
	};
	for (const auto& [Server, Expected]: Shares)
	{
		CHECK(set_directory(Server));
		std::vector<std::wstring> Actual;
		for (const auto& i: Items)
		{
			Actual.emplace_back(i.Name);
			CHECK(!(i.Name + i.Comment).contains(L"sec"));
		}
		CHECK(Actual == Expected);
		CHECK(set_directory(L"/"));
	}
	CHECK(!take_warnings());
}

static void check_open(std::wstring const& Name, std::wstring const& Path)
{
	if (!Panel)
		CHECK(open_command(L"net:"));
	ClosedTo.clear();
	CHECK(set_directory(Name));
	CHECK(!Panel);
	CHECK(ClosedTo == Root + Path);
}

static void test_open(std::string const& Path)
{
	// From the list
	CHECK(open_command(L"net:files"));
	check_open(L"//files/Public", L"/mnt/public");
	// The location is saved when the panel is closed
	CHECK(open_command(L"net:"));
	CHECK(directory() == L"//files");
	CHECK(set_directory(L"/"));

	// Directly, in any form
	check_open(L"//FILES/Public", L"/mnt/public");
	check_open(L"//files/public", L"/mnt/public");
	check_open(L"\\\\files\\Public\\", L"/mnt/public");
	check_open(L"//files/Public/sub dir", L"/mnt/public/sub dir");
	check_open(L"nas:/export/my docs", L"/mnt/my docs");
	check_open(L"//nas/Backup$", L"/mnt/backup");
	check_open(L"//build/sub", L"/mnt/root/sub");
	check_open(Root + L"/mnt/v6", L"/mnt/v6");
	CHECK(!take_warnings() && !Menus);

	// More than one mount point
	CHECK(open_command(L"net:nas"));
	MenuAnswer = -1;
	CHECK(!set_directory(L"//nas/export/data"));
	CHECK(Panel && Menus == 1 && !Warnings);
	CHECK(MenuItems == std::vector{ Root + L"/mnt/data", Root + L"/mnt/data2" });
	CHECK(Items.size() == 3 && directory() == L"//nas");
	MenuAnswer = 1;
	check_open(L"//nas/export/data", L"/mnt/data2");
	CHECK(open_command(L"net:nas"));
	CHECK(set_directory(L"//nas/export/data", OPM_SILENT));
	CHECK(ClosedTo == Root + L"/mnt/data" && Menus == 2);

	// The mount point is not accessible
	CHECK(open_command(L"net:nas"));
	fs::remove(Path + "/mnt/my docs");
	CHECK(!set_directory(L"//nas/export/my docs"));
	CHECK(Panel && take_warnings() == 1 && WarningError == ENOENT);
	CHECK(Items.size() == 3);
	fs::create_directory(Path + "/mnt/my docs");

	// Not mounted. Names are never resolved.
	CHECK(!set_directory(L"//unknown"));
	CHECK(take_warnings() == 1 && WarningError == ENOTCONN);
	CHECK(!set_directory(L"//nas/unknown"));
	CHECK(take_warnings() == 1 && WarningError == ENOTCONN);
	CHECK(!set_directory(L"unknown"));
	CHECK(!set_directory(L"/unknown"));
	CHECK(!take_warnings());
	CHECK(Panel && directory() == L"//nas");

	// Searching must not change anything
	CHECK(set_directory(L"//files", OPM_FIND));
	CHECK(directory() == L"//nas");
}

static void test_commands()
{
	const auto check_command = [](std::wstring const& Line, std::wstring_view const Directory, std::wstring_view const CurrentName = {})
	{
		CHECK(open_command(L"net:"));
		CHECK(set_directory(L"/"));
		CHECK(open_command(Line));
		CHECK(Panel && directory() == Directory);
		CHECK(CurrentName.empty() || (Current < Items.size() && Items[Current].Name == CurrentName));
	};

	check_command(L"net:NAS", L"//nas");
	check_command(L"netg: //nas ", L"//nas");
	check_command(L"NET:\\\\nas", L"//nas");
	check_command(L"net:\\nas", L"//nas");
	check_command(L"net:\"nas/export/my docs\"", L"//nas", L"//nas/export/my docs");
	check_command(L"net:nas:/export/my docs", L"//nas", L"//nas/export/my docs");
	check_command(L"net:smb://user@files/Public", L"//files", L"//files/Public");
	check_command(L"net:" + Root + L"/mnt/dav", L"//dav.example:8443");
	setenv("NETWORK_TEST_SERVER", "nas", 1);
	check_command(L"net:%NETWORK_TEST_SERVER%", L"//nas");
	unsetenv("NETWORK_TEST_SERVER");
	CHECK(!take_warnings());

	check_command(L"net:unknown", L"");
	CHECK(take_warnings() == 1 && WarningError == ENOTCONN);

	CHECK(!open_command(L"other:nas"));
	CHECK(!open_command(L"nas"));

	// On the panel
	CHECK(open_command(L"net:nas"));
	const auto command = [](std::wstring Line)
	{
		const ProcessPanelEventInfo Info{ sizeof(Info), FE_COMMAND, Line.data(), Panel };
		const auto Result = PLUGIN_FUNCTION(*Plugin, ProcessPanelEventW)(&Info) != 0;
		// It belongs to Far
		CHECK(Line == std::wstring(Line.c_str()));
		return Result;
	};
	CHECK(command(L"net:files"));
	CHECK(CommandLineCleared && directory() == L"//files");
	CHECK(!command(L"scp host:file ."));
	CHECK(directory() == L"//files");

	// From a file panel
	for (const auto Name: { L"//nas/export/my docs", L"nas:/export/my docs" })
	{
		close_panel();
		const OpenInfo Info{ sizeof(Info), OPEN_FILEPANEL, {}, reinterpret_cast<intptr_t>(Name) };
		Panel = PLUGIN_FUNCTION(*Plugin, OpenW)(&Info);
		CHECK(Panel);
		if (Panel)
		{
			update(Panel);
			const SetDirectoryInfo Directory{ sizeof(Directory), Panel, Name };
			CHECK(PLUGIN_FUNCTION(*Plugin, SetDirectoryW)(&Directory));
			CHECK(Panel && directory() == L"//nas" && Items.at(Current).Name == L"//nas/export/my docs");
		}
	}
	close_panel();
	const OpenInfo Unknown{ sizeof(Unknown), OPEN_FILEPANEL, {}, reinterpret_cast<intptr_t>(L"//unknown/share") };
	CHECK(!PLUGIN_FUNCTION(*Plugin, OpenW)(&Unknown));
}

static void test_names()
{
	CHECK(open_command(L"net:nas"));
	CHECK(select({ L"//nas/export/data", L"//nas/export/my docs" }));
	CHECK(press(VK_INSERT, LEFT_ALT_PRESSED | SHIFT_PRESSED));
	CHECK(Clipboard == L"//nas/export/data\n\"//nas/export/my docs\"");
	Current = 1;
	CHECK(press(L'F', LEFT_CTRL_PRESSED));
	CHECK(InsertedText == L"\"//nas/export/my docs\" ");
	// Not available, but the keys must not copy or move anything
	CHECK(press(VK_F5) && press(VK_F6));
	CHECK(!press(VK_F7));
}

static void test_favorites(std::string const& Path)
{
	CHECK(open_command(L"net:"));
	CHECK(set_directory(L"/"));
	CHECK(set_directory(L"Favorites"));
	CHECK(directory() == L"Favorites" && Items.empty());
	CHECK(set_directory(L".."));
	CHECK(directory().empty());

	CHECK(select({ L"Favorites", L"//nas" }));
	CHECK(press(VK_F4));
	CHECK(find(L"//nas") && find(L"//nas")->Comment == L"Favorites");
	CHECK(find(L"//files") && find(L"//files")->Comment.empty());
	CHECK(set_directory(L"//files"));
	CHECK(select({ L"//files/Public" }));
	CHECK(press(VK_F4));
	CHECK(find(L"//files/Public") && find(L"//files/Public")->Comment == L"cifs, Favorites");

	// Up to favorites
	CHECK(set_directory(L".."));
	CHECK(directory() == L"Favorites");
	CHECK(key_title(VK_F8) == get_msg({}, MF8Fav));
	CHECK(Items.size() == 3 && find(L"//nas") && find(L"//files"));
	CHECK(find(L"//files/Public") && find(L"//files/Public")->Path == Root + L"/mnt/public");

	// No credentials
	for (const auto& Key: Keys)
		CHECK(!Key.Strings.contains(L"Password") && !Key.Strings.contains(L"UserName"));

	CHECK(set_directory(L"//nas"));
	CHECK(directory() == L"//nas" && Items.size() == 3);
	CHECK(set_directory(L".."));
	check_open(L"//files/Public", L"/mnt/public");

	// Favorites are still there when the server is not
	write_table(Path, false);
	CHECK(open_command(L"net:"));
	CHECK(directory() == L"Favorites" && Items.size() == 3);
	CHECK(find(L"//files/Public") && find(L"//files/Public")->Path.empty());
	CHECK(!set_directory(L"//files/Public"));
	CHECK(take_warnings() == 1 && WarningError == ENOTCONN);
	CHECK(!set_directory(L"//files"));
	CHECK(take_warnings() == 1 && WarningError == ENOTCONN);
	CHECK(directory() == L"Favorites" && Items.size() == 3);
	write_table(Path);

	MessageAnswer = 1;
	CHECK(select({ L"//files/Public" }));
	delete_selected();
	CHECK(MessageText == L"Remove //files/Public");
	CHECK(take_warnings() == 1 && Items.size() == 3);
	MessageAnswer = 0;
	CHECK(select({ L"//files/Public" }));
	delete_selected();
	CHECK(Items.size() == 2 && find(L"//files") && !find(L"//files/Public"));
	CHECK(select({ L"//files", L"//nas" }));
	delete_selected();
	CHECK(MessageText == L"Remove 2 items");
	CHECK(Items.empty());
	take_warnings();
	CHECK(set_directory(L"/"));
	CHECK(find(L"//nas") && find(L"//nas")->Comment.empty());
}

static void test_config(std::string const& Path)
{
	const auto configure = [](std::map<intptr_t, intptr_t> Changes)
	{
		DialogChanges = std::move(Changes);
		const ConfigureInfo Info{ sizeof(Info) };
		const auto Result = PLUGIN_FUNCTION(*Plugin, ConfigureW)(&Info) != 0;
		DialogChanges.clear();
		return Result;
	};

	DialogAnswer = 0;
	CHECK(!configure({ { MConfigSharesFullPath, 0 } }));
	CHECK(!Keys[0].Numbers.contains(L"FullPathShares"));
	DialogAnswer = 1;

	// Short names, hidden shares are always visible
	CHECK(configure({ { MConfigSharesFullPath, 0 }, { MConfigHiddenSharesMakeHidden, 0 }, { MConfigHiddenSharesAlwaysShow, 1 }, { MNoRootDoublePoint, 0 } }));
	CHECK(Keys[0].Numbers[L"FullPathShares"] == 0);
	CHECK(open_command(L"net:"));
	CHECK(set_directory(L"/"));
	CHECK(find(L"nas") && !(panel_info().Flags & OPIF_ADDDOTS));
	CHECK(set_directory(L"nas"));
	CHECK(directory() == L"//nas" && Items.size() == 4);
	CHECK(find(L"export/data") && find(L"export/my docs"));
	CHECK(find(L"Backup$") && find(L"Backup$")->Attributes == FILE_ATTRIBUTE_DIRECTORY);
	CHECK(select({ L"export/my docs" }));
	CHECK(press(VK_F4));
	check_open(L"export/my docs", L"/mnt/my docs");
	CHECK(open_command(L"net:nas/export/my docs"));
	CHECK(Items.at(Current).Name == L"export/my docs");
	CHECK(set_directory(L".."));
	CHECK(directory() == L"Favorites" && find(L"nas") && find(L"nas/export/my docs"));
	check_open(L"nas/export/my docs", L"/mnt/my docs");
	CHECK(open_command(L"net:"));
	CHECK(select({ L"nas/export/my docs" }));
	delete_selected();
	CHECK(Items.size() == 1);

	CHECK(configure({ { MConfigSharesFullPath, 1 }, { MConfigHiddenSharesAlwaysShow, 0 }, { MConfigHiddenSharesNeverShow, 1 } }));
	ShowHidden = true;
	CHECK(open_command(L"net:nas"));
	CHECK(Items.size() == 3);
	ShowHidden = false;
	take_warnings();

	// The temporary directory is not a mount point, so the system refuses to unmount it
	CHECK(select({ L"//nas/export/my docs" }));
	DialogAnswer = 0;
	Dialogs = 0;
	delete_selected();
	CHECK(Dialogs == 1 && !take_warnings());
	CHECK(DialogText.contains(L"Disconnect " + Root + L"/mnt/my docs?"));
	CHECK(DialogText.contains(L"//nas/export/my docs"));
	DialogAnswer = 1;
	CHECK(select({ L"//nas/export/my docs" }));
	delete_selected();
	CHECK(Dialogs == 2 && take_warnings() == 1);
	CHECK(WarningError == EPERM || WarningError == EINVAL);
	CHECK(MessageText == L"Cannot disconnect " + Root + L"/mnt/my docs");
	CHECK(fs::is_directory(Path + "/mnt/my docs"));
	CHECK(Items.size() == 3);
}

static void test_tables()
{
	// The location is global, and the next session starts from the same place
	CHECK(set_directory(L"/"));
	close_panel();

	Keys[0].Strings[L"MountTable"] = Root + L"/missing";
	start();
	CHECK(open_command(L"net:"));
	CHECK(!FindResult);
	CHECK(take_warnings() == 1 && WarningError == ENOENT);
	close_panel();

	// The real one. What is there is unknown, but it must be readable.
	Keys[0].Strings.erase(L"MountTable");
	start();
	CHECK(open_command(L"net:"));
	CHECK(FindResult && !take_warnings());
	CHECK(!Items.empty() && Items.front().Name == L"Favorites");
	CHECK(std::ranges::all_of(Items, [](item const& Item){ return !Item.Name.empty(); }));
	close_panel();
}

// Both parsers must understand the table in the same way
static void test_parser(std::string const& Path)
{
	const auto Name = Path + "/parser";
	host::write_file(Name,
		"# comment\n"
		"nas:/a\\040b /mnt/a\\040b nfs4 rw,ro=x 0 0\n"
		"\n"
		"//s/b\t/mnt/c\\134d  cifs relatime,ro 0 0\n"
		"h: /mnt/z fuse.sshfs errors=ro");

	std::vector<network_posix::entry> Entries, Parsed;
	CHECK(network_posix::read_table(Name.c_str(), Entries));
	CHECK(network_posix::parse_table(Name.c_str(), Parsed));
	CHECK(Entries.size() == 3 && Parsed.size() == 3);
	for (size_t i = 0; i < std::min(Entries.size(), Parsed.size()); ++i)
	{
		CHECK(Entries[i].Source == Parsed[i].Source);
		CHECK(Entries[i].Path == Parsed[i].Path);
		CHECK(Entries[i].Type == Parsed[i].Type);
		CHECK(Entries[i].ReadOnly == Parsed[i].ReadOnly);
	}
	if (Parsed.size() == 3)
	{
		CHECK(Parsed[0].Source == "nas:/a b" && Parsed[0].Path == "/mnt/a b" && !Parsed[0].ReadOnly);
		CHECK(Parsed[1].Path == "/mnt/c\\d" && Parsed[1].ReadOnly);
		CHECK(Parsed[2].Type == "fuse.sshfs" && !Parsed[2].ReadOnly);
	}
}

static void test_locations()
{
	const auto parse = [](std::wstring_view const Source)
	{
		const auto Location = network_posix::parse_location(Source);
		return Location? Location->name() : L"";
	};

	CHECK(parse(L"server:/") == L"//server/.");
	CHECK(parse(L"server:dir/") == L"//server/~/dir");
	CHECK(parse(L"user@[::1]:/a:b") == L"//[::1]/a:b");
	CHECK(parse(L"//server") == L"//server");
	CHECK(parse(L"https://server/") == L"//server");
	CHECK(parse(L"https://server/%2e%2F%00%zz") == L"//server/.%2F%00%zz");

	for (const auto i: { L"", L"/", L"//", L"///share", L"//../share", L"none", L"s3fs", L"C:\\", L"/dev/sda1", L":/share", L"[:/share",
		L"user:secret@server:/share", L"//user:se/cret@server/share", L"//server:secret/share", L"//server/share?password=secret",
		L"10.0.0.1:6789,10.0.0.2:6789:/", L"server:/a\nb" })
		CHECK(parse(i).empty());
}

int main(int Argc, char** Argv)
{
	if (Argc != 3)
		return 2;

	const host::plugin Module(Argv[1]);
	Plugin = &Module;
	const host::temp_directory Temp(Argv[2]);
	Root = posix::from_native(Temp.Path);
	for (const auto Name: { "data", "data2", "my docs", "backup", "public/sub dir", "home", "root/sub", "v6", "dav", "strange", "mac", "vm" })
		fs::create_directories(Temp.Path + "/mnt/" + Name);

	write_table(Temp.Path);
	Keys[0].Strings[L"MountTable"] = Root + L"/table";
	start();

	PluginInfo Info{ sizeof(Info) };
	PLUGIN_FUNCTION(Module, GetPluginInfoW)(&Info);
	CHECK(Info.CommandPrefix == L"net:netg"s);
	CHECK(Info.DiskMenu.Count == 1 && Info.PluginMenu.Count == 1 && Info.PluginConfig.Count == 1);

	test_parser(Temp.Path);
	test_locations();
	test_browse();
	test_open(Temp.Path);
	test_commands();
	test_names();
	test_favorites(Temp.Path);
	test_config(Temp.Path);
	test_tables();

	const ExitInfo Exit{ sizeof(Exit) };
	PLUGIN_FUNCTION(Module, ExitFARW)(&Exit);
	CHECK(!host::OpenSettings);
	CHECK(!Panel);
	return host::Failures? 1 : 0;
}
