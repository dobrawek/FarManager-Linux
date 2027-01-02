/*
Functional tests of arclite.so through the Far plugin API. Not for Windows.

All the files are in a new directory inside of the given one.
Malicious and damaged archives are made here byte by byte, no archiver would create them.
*/

#include <posix/plugin_test_host.hpp>

#include "guids.hpp"
#include "msg.hpp"

#include <array>
#include <cstring>
#include <deque>
#include <functional>
#include <set>
#include <span>
#include <stdexcept>
#include <thread>

#include <fcntl.h>
#include <fnmatch.h>
#include <sys/stat.h>
#include <sys/wait.h>

using namespace std::string_literals;
namespace fs = std::filesystem;

// The host

static std::wstring Directory;
static int Screens;
static int Dialogs;
static std::wstring LastMessage;

// Messages and dialogs are expected by the tests in advance, anything else is an error

struct expected_message
{
	UUID Id;
	intptr_t Answer;
};

static std::deque<expected_message> Messages;

static std::wstring text(intptr_t const Id)
{
	return host::get_msg({}, Id);
}

struct dialog_item
{
	FARDIALOGITEMTYPES Type;
	FARDIALOGITEMFLAGS Flags;
	std::wstring Text;
	intptr_t Selected;
	std::vector<std::pair<std::wstring, LISTITEMFLAGS>> List;
	intptr_t ListPos;
};

class dialog
{
public:
	dialog(const UUID& Id, std::span<const FarDialogItem> const Source, FARWINDOWPROC const Proc, void* const Data):
		Id(Id),
		m_Proc(Proc),
		m_Data(Data)
	{
		for (const auto& i: Source)
		{
			auto& Item = Items.emplace_back(dialog_item{ i.Type, i.Flags, i.Data? i.Data : L"", i.Selected, {}, 0 });
			if (i.Type != DI_COMBOBOX)
				continue;

			Item.Selected = 0;
			for (const auto& Line: std::span(i.ListItems->Items, i.ListItems->ItemsNumber))
			{
				if (Line.Flags & LIF_SELECTED)
					Item.ListPos = static_cast<intptr_t>(Item.List.size());
				Item.List.emplace_back(Line.Text, Line.Flags & ~LIF_SELECTED);
			}
		}
	}

	// Id of the first control with this text
	intptr_t find(intptr_t const MessageId) const
	{
		const auto Iterator = std::ranges::find(Items, text(MessageId), &dialog_item::Text);
		CHECK(Iterator != Items.cend());
		if (Iterator == Items.cend())
			return 0;
		return Iterator - Items.cbegin();
	}

	intptr_t find(FARDIALOGITEMTYPES const Type) const
	{
		const auto Iterator = std::ranges::find(Items, Type, &dialog_item::Type);
		CHECK(Iterator != Items.cend());
		if (Iterator == Items.cend())
			return 0;
		return Iterator - Items.cbegin();
	}

	// What the user does

	void click(intptr_t const MessageId, bool const Value = true)
	{
		const auto Item = find(MessageId);
		CHECK(!(Items[Item].Flags & DIF_DISABLE));
		set_check(Item, Value? BSTATE_CHECKED : BSTATE_UNCHECKED);
		call(DN_BTNCLICK, Item, reinterpret_cast<void*>(Items[Item].Selected));
	}

	void type(intptr_t const Item, const std::wstring& Text)
	{
		CHECK(!(Items[Item].Flags & DIF_DISABLE));
		Items[Item].Text = Text;
		call(DN_EDITCHANGE, Item, {});
	}

	void select(intptr_t const Item, const std::wstring& Text)
	{
		auto& List = Items[Item].List;
		const auto Iterator = std::ranges::find(List, Text, &std::pair<std::wstring, LISTITEMFLAGS>::first);
		CHECK(Iterator != List.cend());
		if (Iterator == List.cend())
			return;
		Items[Item].ListPos = Iterator - List.cbegin();
		call(DN_EDITCHANGE, Item, {});
	}

	intptr_t run()
	{
		call(DN_INITDIALOG, 0, {});
		const auto Result = User(*this);
		call(DN_CLOSE, Result, {});
		return Result;
	}

	intptr_t send(intptr_t const Message, intptr_t const Item, void* const Param)
	{
		if (Message == DM_GETDLGDATA)
			return reinterpret_cast<intptr_t>(m_Data);

		if (Message == DM_ENABLEREDRAW)
			return 0;

		auto& Data = Items.at(Item);

		switch (Message)
		{
		case DM_GETTEXT:
			if (Param)
			{
				auto& Dest = *static_cast<FarDialogItemData*>(Param);
				Dest.PtrLength = std::min(Dest.PtrLength, Data.Text.size());
				std::wmemcpy(Dest.PtrData, Data.Text.c_str(), Dest.PtrLength + 1);
			}
			return static_cast<intptr_t>(Data.Text.size());

		case DM_SETTEXTPTR:
			Data.Text = static_cast<const wchar_t*>(Param);
			return static_cast<intptr_t>(Data.Text.size());

		case DM_GETCHECK:
			return Data.Selected;

		case DM_SETCHECK:
			set_check(Item, reinterpret_cast<intptr_t>(Param));
			return TRUE;

		case DM_ENABLE:
			{
				const auto Old = !(Data.Flags & DIF_DISABLE);
				Data.Flags = Param? Data.Flags & ~DIF_DISABLE : Data.Flags | DIF_DISABLE;
				return Old;
			}

		case DM_SHOWITEM:
		case DM_SETFOCUS:
			return TRUE;

		case DM_LISTGETCURPOS:
			return Data.ListPos;

		case DM_LISTSETCURPOS:
			Data.ListPos = static_cast<const FarListPos*>(Param)->SelectPos;
			return Data.ListPos;

		case DM_LISTGETITEM:
			{
				auto& Dest = *static_cast<FarListGetItem*>(Param);
				if (Dest.ItemIndex < 0 || Dest.ItemIndex >= static_cast<intptr_t>(Data.List.size()))
					return FALSE;
				Dest.Item.Text = Data.List[Dest.ItemIndex].first.c_str();
				Dest.Item.Flags = Data.List[Dest.ItemIndex].second;
				return TRUE;
			}

		case DM_LISTUPDATE:
			{
				const auto& Source = *static_cast<const FarListUpdate*>(Param);
				Data.List.at(Source.Index) = { Source.Item.Text, Source.Item.Flags };
				return TRUE;
			}

		default:
			CHECK(false);
			return FALSE;
		}
	}

	UUID Id;
	std::vector<dialog_item> Items;

	// Returns the id of the button
	static inline std::function<intptr_t(dialog&)> User;

private:
	intptr_t call(intptr_t const Message, intptr_t const Param1, void* const Param2)
	{
		return m_Proc(this, Message, Param1, Param2);
	}

	void set_check(intptr_t const Item, intptr_t const Value)
	{
		if (Items[Item].Type == DI_RADIOBUTTON && Value)
		{
			auto First = Item, Last = Item + 1;
			while (First && !(Items[First].Flags & DIF_GROUP))
				--First;
			while (Last != static_cast<intptr_t>(Items.size()) && !(Items[Last].Flags & DIF_GROUP))
				++Last;
			for (; First != Last; ++First)
			{
				if (Items[First].Type == DI_RADIOBUTTON)
					Items[First].Selected = BSTATE_UNCHECKED;
			}
		}
		Items[Item].Selected = Value;
	}

	FARWINDOWPROC m_Proc;
	void* m_Data;
};

static intptr_t WINAPI message(const UUID*, const UUID* const Id, FARMESSAGEFLAGS const Flags, const wchar_t*, const wchar_t* const* const Items, size_t, intptr_t)
{
	CHECK(Flags & FMSG_ALLINONE);
	if (*Id == c_progress_dialog_guid)
		return 0;

	LastMessage = reinterpret_cast<const wchar_t*>(Items);
	if (Messages.empty() || Messages.front().Id != *Id)
	{
		std::fprintf(stderr, "Unexpected message: %s\n", posix::to_native(LastMessage).c_str());
		CHECK(false);
		return -1;
	}

	const auto Answer = Messages.front().Answer;
	Messages.pop_front();
	return Answer;
}

static size_t WINAPI convert_path(CONVERTPATHMODES const Mode, const wchar_t* const Name, wchar_t* const Buffer, size_t const Size)
{
	CHECK(Mode == CPM_FULL);
	const auto Path = fs::path(posix::to_native(Directory)) / posix::to_native(Name);
	auto Result = Path.lexically_normal().native();
	if (Result.size() > 1 && Result.back() == '/')
		Result.pop_back();
	return host::copy_string(posix::from_native(Result), Buffer, Size);
}

static size_t WINAPI process_name(const wchar_t* const Masks, wchar_t* const Name, size_t, PROCESSNAME_FLAGS const Flags)
{
	CHECK(Flags == PN_CMPNAMELIST);
	const auto NativeName = posix::to_native(Name);
	auto Rest = posix::to_native(Masks);
	for (;;)
	{
		const auto Comma = Rest.find(',');
		if (!fnmatch(Rest.substr(0, Comma).c_str(), NativeName.c_str(), FNM_NOESCAPE))
			return TRUE;
		if (Comma == Rest.npos)
			return FALSE;
		Rest.erase(0, Comma + 1);
	}
}

static intptr_t WINAPI panel_control(HANDLE const Panel, FILE_CONTROL_COMMANDS const Command, intptr_t const Size, void* const Data)
{
	const auto IsFilePanel = Panel == PANEL_ACTIVE || Panel == PANEL_PASSIVE;

	switch (Command)
	{
	case FCTL_GETPANELINFO:
		if (!IsFilePanel)
			return FALSE;
		{
			auto& Info = *static_cast<PanelInfo*>(Data);
			Info = {};
			Info.StructSize = sizeof(Info);
			Info.PanelType = PTYPE_FILEPANEL;
			Info.Flags = PFLAGS_REALNAMES | PFLAGS_VISIBLE;
			return TRUE;
		}

	case FCTL_GETPANELDIRECTORY:
		{
			const auto Required = static_cast<intptr_t>(sizeof(FarPanelDirectory) + sizeof(wchar_t) * (Directory.size() + 1));
			if (Data && Size >= Required)
			{
				auto& Info = *static_cast<FarPanelDirectory*>(Data);
				Info.Name = std::wcscpy(reinterpret_cast<wchar_t*>(&Info + 1), Directory.c_str());
			}
			return Required;
		}

	case FCTL_UPDATEPANEL:
	case FCTL_REDRAWPANEL:
	case FCTL_SETPANELDIRECTORY:
		CHECK(IsFilePanel);
		return TRUE;

	default:
		CHECK(false);
		return FALSE;
	}
}

static void start(const host::plugin& Plugin)
{
	static FarStandardFunctions Functions{};
	Functions.StructSize = sizeof(Functions);
	Functions.PointToName = host::point_to_name;
	Functions.ConvertPath = convert_path;
	Functions.ProcessName = process_name;

	PluginStartupInfo Info{};
	Info.StructSize = sizeof(Info);
	Info.ModuleName = L"/plugins/arclite.so";
	Info.FSF = &Functions;
	Info.GetMsg = host::get_msg;
	Info.SettingsControl = host::settings_control;
	Info.PanelControl = panel_control;
	Info.Message = message;
	Info.AdvControl = [](const UUID*, ADVANCED_CONTROL_COMMANDS, intptr_t, void*) -> intptr_t
	{
		return 0;
	};
	Info.SaveScreen = [](intptr_t, intptr_t, intptr_t, intptr_t) -> HANDLE
	{
		++Screens;
		return &Screens;
	};
	Info.RestoreScreen = [](HANDLE const Screen)
	{
		CHECK(Screen == &Screens);
		--Screens;
	};
	Info.Menu = [](const UUID*, const UUID* const Id, intptr_t, intptr_t, intptr_t, FARMENUFLAGS, const wchar_t*, const wchar_t*, const wchar_t*, const FarKey*, intptr_t*, const FarMenuItem*, size_t const Count) -> intptr_t
	{
		CHECK(*Id == c_arccmd_menu_guid);
		CHECK(Count == 1);
		return 0;
	};
	Info.ShowHelp = [](const wchar_t*, const wchar_t* const Topic, FARHELPFLAGS) -> BOOL
	{
		LastMessage = Topic;
		return TRUE;
	};
	Info.DialogInit = [](const UUID*, const UUID* const Id, intptr_t, intptr_t, intptr_t, intptr_t, const wchar_t*, const FarDialogItem* const Items, size_t const Count, intptr_t, FARDIALOGFLAGS, FARWINDOWPROC const Proc, void* const Data) -> HANDLE
	{
		++Dialogs;
		return new dialog(*Id, { Items, Count }, Proc, Data);
	};
	Info.DialogRun = [](HANDLE const Dialog) -> intptr_t
	{
		CHECK(dialog::User);
		return dialog::User? static_cast<dialog*>(Dialog)->run() : -1;
	};
	Info.DialogFree = [](HANDLE const Dialog)
	{
		delete static_cast<dialog*>(Dialog);
	};
	Info.SendDlgMessage = [](HANDLE const Dialog, intptr_t const Message, intptr_t const Param1, void* const Param2) -> intptr_t
	{
		return static_cast<dialog*>(Dialog)->send(Message, Param1, Param2);
	};
	Info.DefDlgProc = [](HANDLE, intptr_t, intptr_t, void*) -> intptr_t
	{
		return TRUE;
	};

	host::Numbers[L"Esc"] = 0;
	host::Numbers[L"CopyOpened"] = 1;
	PLUGIN_FUNCTION(Plugin, SetStartupInfoW)(&Info);
}

// Calls of the plugin

static const host::plugin* PluginPtr;
static std::string Root;

// Checks that all the expected messages have been shown
static void finish(int const Line)
{
	if (!Messages.empty())
		std::fprintf(stderr, "The message expected at line %d is not shown\n", Line);
	CHECK(Messages.empty());
	Messages.clear();
	dialog::User = {};
}

static HANDLE run(const std::string& Command, int const Line)
{
	const auto Text = posix::from_native(Command);
	const OpenCommandLineInfo Data{ sizeof(Data), Text.c_str() };
	const OpenInfo Info{ sizeof(Info), OPEN_COMMANDLINE, {}, reinterpret_cast<intptr_t>(&Data) };
	LastMessage.clear();
	const auto Result = PLUGIN_FUNCTION(*PluginPtr, OpenW)(&Info);
	finish(Line);
	return Result;
}

// Without any messages
#define RUN(...) CHECK(!run(__VA_ARGS__, __LINE__))

// The error is shown
#define RUN_ERROR(...) \
	do \
	{ \
		Messages.push_back({ c_error_dialog_guid, 0 }); \
		RUN(__VA_ARGS__); \
	} \
	while (false)

// The errors are in the log
#define RUN_LOG(...) \
	do \
	{ \
		Messages.push_back({ c_error_log_dialog_guid, 0 }); \
		RUN(__VA_ARGS__); \
	} \
	while (false)

class panel
{
public:
	panel(HANDLE const Handle, int const Line):
		m_Handle(Handle)
	{
		if (!Handle || Handle == PANEL_STOP)
		{
			throw std::runtime_error("line " + std::to_string(Line) + ": the panel is not open: " + posix::to_native(LastMessage));
		}
	}

	~panel()
	{
		free();
		const ClosePanelInfo Info{ sizeof(Info), m_Handle };
		PLUGIN_FUNCTION(*PluginPtr, ClosePanelW)(&Info);
	}

	panel(const panel&) = delete;
	panel& operator=(const panel&) = delete;

	HANDLE handle() const
	{
		return m_Handle;
	}

	std::span<PluginPanelItem> list()
	{
		free();
		m_Data = { sizeof(m_Data), m_Handle };
		CHECK(PLUGIN_FUNCTION(*PluginPtr, GetFindDataW)(&m_Data));
		return { m_Data.PanelItem, m_Data.ItemsNumber };
	}

	std::set<std::string> names()
	{
		std::set<std::string> Result;
		for (const auto& i: list())
			Result.emplace(posix::to_native(i.FileName));
		return Result;
	}

	// The pointer is valid until the next list()
	PluginPanelItem* find(const std::string& Name)
	{
		for (auto& i: list())
		{
			if (posix::to_native(i.FileName) == Name)
				return &i;
		}
		return {};
	}

	bool go(const std::wstring& Name) const
	{
		SetDirectoryInfo Info{};
		Info.StructSize = sizeof(Info);
		Info.hPanel = m_Handle;
		Info.Dir = Name.c_str();
		Info.OpMode = OPM_SILENT;
		return PLUGIN_FUNCTION(*PluginPtr, SetDirectoryW)(&Info) != 0;
	}

	OpenPanelInfo info() const
	{
		OpenPanelInfo Info{};
		Info.StructSize = sizeof(Info);
		Info.hPanel = m_Handle;
		PLUGIN_FUNCTION(*PluginPtr, GetOpenPanelInfoW)(&Info);
		return Info;
	}

	intptr_t get(const std::string& Name, const std::string& Dest, bool const Move = false)
	{
		const auto Item = find(Name);
		CHECK(Item);
		if (!Item)
			return 0;
		const auto Path = posix::from_native(Dest);
		GetFilesInfo Info{};
		Info.StructSize = sizeof(Info);
		Info.hPanel = m_Handle;
		Info.PanelItem = Item;
		Info.ItemsNumber = 1;
		Info.Move = Move;
		Info.DestPath = Path.c_str();
		Info.OpMode = OPM_SILENT;
		return PLUGIN_FUNCTION(*PluginPtr, GetFilesW)(&Info);
	}

	intptr_t put(const std::vector<std::wstring>& Names, const std::string& Source) const
	{
		std::vector<PluginPanelItem> Items;
		for (const auto& i: Names)
		{
			auto& Item = Items.emplace_back();
			Item.FileName = i.c_str();
			if (fs::is_directory(Source + '/' + posix::to_native(i)))
				Item.FileAttributes = FILE_ATTRIBUTE_DIRECTORY;
		}
		const auto Path = posix::from_native(Source);
		const PutFilesInfo Info{ sizeof(Info), m_Handle, Items.data(), Items.size(), FALSE, Path.c_str() };
		return PLUGIN_FUNCTION(*PluginPtr, PutFilesW)(&Info);
	}

	bool make_directory(const std::wstring& Name) const
	{
		MakeDirectoryInfo Info{};
		Info.StructSize = sizeof(Info);
		Info.hPanel = m_Handle;
		Info.Name = Name.c_str();
		Info.OpMode = OPM_SILENT;
		return PLUGIN_FUNCTION(*PluginPtr, MakeDirectoryW)(&Info) == 1;
	}

	bool remove(const std::string& Name)
	{
		const auto Item = find(Name);
		CHECK(Item);
		if (!Item)
			return false;
		DeleteFilesInfo Info{};
		Info.StructSize = sizeof(Info);
		Info.hPanel = m_Handle;
		Info.PanelItem = Item;
		Info.ItemsNumber = 1;
		Info.OpMode = OPM_SILENT;
		return PLUGIN_FUNCTION(*PluginPtr, DeleteFilesW)(&Info) != 0;
	}

	void test()
	{
		const auto Items = list();
		ProcessHostFileInfo Info{};
		Info.StructSize = sizeof(Info);
		Info.hPanel = m_Handle;
		Info.PanelItem = Items.data();
		Info.ItemsNumber = Items.size();
		Messages.push_back({ c_test_ok_dialog_guid, 0 });
		PLUGIN_FUNCTION(*PluginPtr, ProcessHostFileW)(&Info);
		finish(__LINE__);
	}

private:
	void free()
	{
		if (!m_Data.PanelItem)
			return;
		const FreeFindDataInfo Info{ sizeof(Info), m_Handle, m_Data.PanelItem, m_Data.ItemsNumber };
		PLUGIN_FUNCTION(*PluginPtr, FreeFindDataW)(&Info);
		m_Data = {};
	}

	HANDLE m_Handle;
	GetFindDataInfo m_Data{};
};

// The same way as Far does on Enter
static HANDLE analyse(const std::string& Path)
{
	const auto Name = posix::from_native(Path);
	AnalyseInfo Info{};
	Info.StructSize = sizeof(Info);
	Info.FileName = Path.empty()? nullptr : Name.c_str();
	const auto Handle = PLUGIN_FUNCTION(*PluginPtr, AnalyseW)(&Info);
	if (!Handle)
		return {};

	const OpenAnalyseInfo Data{ sizeof(Data), &Info, Handle };
	const OpenInfo Open{ sizeof(Open), OPEN_ANALYSE, {}, reinterpret_cast<intptr_t>(&Data) };
	return PLUGIN_FUNCTION(*PluginPtr, OpenW)(&Open);
}

// Files

static void write(const std::string& Name, const std::string& Data)
{
	CHECK(host::write_file(Name, Data));
}

static void rewrite(const std::string& Name, const std::string& Data)
{
	fs::remove(Name);
	write(Name, Data);
}

static std::string noise(size_t const Size, uint32_t Seed = 1)
{
	std::string Result(Size, '\0');
	for (auto& i: Result)
	{
		Seed = Seed * 1664525 + 1013904223;
		i = static_cast<char>(Seed >> 24);
	}
	return Result;
}

static time_t const TestTime = 1234567890;

static void set_time(const std::string& Name, time_t const Time = TestTime)
{
	const timespec Times[]{ { Time, 0 }, { Time, 0 } };
	CHECK(!utimensat(AT_FDCWD, Name.c_str(), Times, AT_SYMLINK_NOFOLLOW));
}

static struct stat get_stat(const std::string& Name)
{
	struct stat Result{};
	if (lstat(Name.c_str(), &Result))
		Result = {};
	return Result;
}

static bool exists(const std::string& Name)
{
	return get_stat(Name).st_mode != 0;
}

// The only name with a character that can be decomposed
static const auto UnicodeName = "back\\slash-😀 ż"s;

// libarchive decomposes names on macOS, so there both spellings of this character are the same. Nothing else is changed.
static std::string canonical(std::string Name)
{
#ifdef __APPLE__
	const auto Decomposed = "z\xCC\x87"s, Composed = "ż"s;
	for (size_t Pos = 0; (Pos = Name.find(Decomposed, Pos)) != Name.npos; Pos += Composed.size())
		Name.replace(Pos, Decomposed.size(), Composed);
#endif
	return Name;
}

// Name, type, permissions, time and contents of everything in the directory
static std::map<std::string, std::string> snapshot(const std::string& Path)
{
	std::map<std::string, std::string> Result;
	for (const auto& i: fs::recursive_directory_iterator(Path))
	{
		const auto& Name = i.path().native();
		const auto Stat = get_stat(Name);
		auto Value = std::to_string(Stat.st_mode) + ' ';
		if (i.is_symlink())
			Value += fs::read_symlink(i.path()).native();
		else if (i.is_directory())
			Value += std::to_string(Stat.st_mtime);
		else if (i.is_regular_file())
			Value += std::to_string(Stat.st_mtime) + ' ' + host::read_file(Name);
		// Two spellings of the same name are not merged silently
		CHECK(Result.emplace(canonical(Name.substr(Path.size())), std::move(Value)).second);
	}
	return Result;
}

static bool same(const std::string& Path1, const std::string& Path2)
{
	const auto Left = snapshot(Path1), Right = snapshot(Path2);
	if (Left == Right)
		return true;

	for (const auto& [Name, Value]: Left)
	{
		const auto Iterator = Right.find(Name);
		if (Iterator == Right.cend())
			std::fprintf(stderr, "only in %s: %s\n", Path1.c_str(), Name.c_str());
		else if (Iterator->second != Value)
			std::fprintf(stderr, "different: %s: %.40s - %.40s\n", Name.c_str(), Value.c_str(), Iterator->second.c_str());
	}
	for (const auto& [Name, Value]: Right)
	{
		if (!Left.contains(Name))
			std::fprintf(stderr, "only in %s: %s\n", Path2.c_str(), Name.c_str());
	}
	return false;
}

// A new directory for a test
static std::string enter(const std::string& Name)
{
	const auto Path = Root + '/' + Name;
	fs::create_directory(Path);
	Directory = posix::from_native(Path);
	return Path;
}

// Returns the path of the tree
static std::string make_tree(const std::string& Parent)
{
	const auto Tree = Parent + "/tree";
	fs::create_directories(Tree + "/sub/deep");
	fs::create_directory(Tree + "/empty dir");
	write(Tree + "/file", "content");
	write(Tree + "/empty", {});
	write(Tree + "/big", noise(3'000'000) + std::string(3'000'000, 'x'));
	write(Tree + "/sub/deep/" + UnicodeName, "unicode");
	write(Tree + "/sub/script", "#!/bin/sh\n");
	write(Tree + "/sub/A", "upper");
	if (!exists(Tree + "/sub/a"))
		write(Tree + "/sub/a", "lower");
	fs::create_symlink("sub/script", Tree + "/link");
	fs::create_symlink("../file", Tree + "/sub/up");
	CHECK(!chmod((Tree + "/sub/script").c_str(), 0755));
	CHECK(!chmod((Tree + "/file").c_str(), 0640));
	CHECK(!chmod((Tree + "/sub/deep").c_str(), 0700));

	std::vector<std::string> Names{ Tree };
	for (const auto& i: fs::recursive_directory_iterator(Tree))
		Names.push_back(i.path().native());
	// The contents first
	std::ranges::sort(Names, std::greater());
	for (const auto& i: Names)
		set_time(i);

	return Tree;
}

// Archives

static std::string octal(size_t const Value, int const Size)
{
	char Buffer[32];
	std::snprintf(Buffer, sizeof(Buffer), "%0*zo", Size - 1, Value);
	return Buffer;
}

static std::string tar_item(const std::string& Name, char const Type, const std::string& Data = {}, const std::string& Link = {}, unsigned const Mode = 0644)
{
	// The field is too short for an absolute path in a deep directory: a pax record is used then
	if (Link.size() >= 100)
	{
		const auto Record = " linkpath=" + Link + '\n';
		// The length includes its own digits
		auto Size = Record.size();
		while (Size != Record.size() + std::to_string(Size).size())
			Size = Record.size() + std::to_string(Size).size();
		return tar_item("PaxHeader", 'x', std::to_string(Size) + Record) + tar_item(Name, Type, Data, Link.substr(0, 99), Mode);
	}

	std::string Header(512, '\0');
	const auto Put = [&](size_t const Offset, const std::string& Value)
	{
		Header.replace(Offset, Value.size(), Value);
	};
	CHECK(Name.size() < 100);
	Put(0, Name);
	Put(100, octal(Mode, 8));
	Put(108, octal(0, 8));
	Put(116, octal(0, 8));
	Put(124, octal(Data.size(), 12));
	Put(136, octal(TestTime, 12));
	Put(148, std::string(8, ' '));
	Put(156, std::string(1, Type));
	Put(157, Link);
	Put(257, "ustar\0"s "00");
	Put(329, octal(1, 8));
	Put(337, octal(3, 8));
	size_t Sum = 0;
	for (const auto i: Header)
		Sum += static_cast<unsigned char>(i);
	Put(148, octal(Sum, 7) + "\0 "s);
	return Header + Data + std::string((512 - Data.size() % 512) % 512, '\0');
}

static std::string tar_end()
{
	return std::string(1024, '\0');
}

static uint32_t crc32(const std::string& Data)
{
	uint32_t Crc = ~0u;
	for (const auto i: Data)
	{
		Crc ^= static_cast<unsigned char>(i);
		for (int Bit = 0; Bit != 8; ++Bit)
			Crc = Crc >> 1 ^ (Crc & 1? 0xEDB88320u : 0);
	}
	return ~Crc;
}

static std::string little(size_t Value, int Size)
{
	std::string Result;
	for (; Size; --Size, Value >>= 8)
		Result += static_cast<char>(Value & 0xFF);
	return Result;
}

struct zip_item
{
	std::string Name;
	std::string Data;
	bool Damaged{};
};

static std::string make_zip(std::span<const zip_item> const Items, const std::string& Comment = {})
{
	std::string Result, Central;
	for (const auto& i: Items)
	{
		const auto Common = little(0x800, 2) + little(0, 2) + little(0, 2) + little(0x21, 2) +
			little(crc32(i.Data) ^ i.Damaged, 4) + little(i.Data.size(), 4) + little(i.Data.size(), 4) + little(i.Name.size(), 2) + little(0, 2);
		Central += "PK\1\2"s + little(0x0314, 2) + little(20, 2) + Common + little(0, 2) + little(0, 2) + little(0, 2) +
			little(0100644u << 16, 4) + little(Result.size(), 4) + i.Name;
		Result += "PK\3\4"s + little(20, 2) + Common + i.Name + i.Data;
	}
	const auto Offset = Result.size();
	return Result + Central + "PK\5\6"s + little(0, 4) + little(Items.size(), 2) + little(Items.size(), 2) +
		little(Central.size(), 4) + little(Offset, 4) + little(Comment.size(), 2) + Comment;
}

static bool is_ok(const std::string& Archive)
{
	Messages.push_back({ c_test_ok_dialog_guid, 0 });
	RUN("t \"" + Archive + '"');
	return LastMessage == text(MSG_PLUGIN_NAME) + L'\n' + text(MSG_TEST_OK);
}

// Tests

static void test_formats()
{
	const auto Path = enter("formats");
	const auto Tree = make_tree(Path);

	static const struct
	{
		std::string Name, Signature, Options;
	}
	Formats[]
	{
		{ "a.zip",     "PK\3\4",              {} },
		{ "a.7z",      "7z\xBC\xAF\x27\x1C",  {} },
		{ "a.tar",     {},                    {} },
		{ "a.tar.gz",  "\x1F\x8B",            {} },
		{ "a.tar.xz",  "\xFD" "7zXZ",         {} },
		{ "a.tar.bz2", "BZh",                 {} },
		{ "store.zip", "PK\3\4",              "-l:0 " },
		{ "max.7z",    "7z\xBC\xAF\x27\x1C",  "-l:9 -m:lzma " },
	};

	for (const auto& i: Formats)
	{
		RUN("c " + i.Options + i.Name + " tree");
		const auto Bytes = host::read_file(Path + '/' + i.Name);
		CHECK(i.Signature.empty()? Bytes.substr(257, 5) == "ustar" : Bytes.starts_with(i.Signature));
		if (i.Name != "store.zip" && i.Name != "a.tar")
			CHECK(Bytes.size() < 4'000'000);
		CHECK(is_ok(i.Name));

		const auto Out = Path + "/out-" + i.Name;
		RUN("x " + i.Name + " \"" + Out + '"');
		CHECK(same(Tree, Out + "/tree"));
		CHECK(get_stat(Out + "/tree").st_mtime == TestTime);
		CHECK(host::read_file(Path + '/' + i.Name) == Bytes);
	}

	// Only one file
	for (const std::string Name: { "file.gz", "file.xz", "file.bz2" })
	{
		RUN("c " + Name + " tree/file");
		CHECK(is_ok(Name));
		RUN("x " + Name + " out-" + Name);
		CHECK(host::read_file(Path + "/out-" + Name + "/file") == "content");
	}
	RUN_ERROR("c two.gz tree/file tree/empty");
	CHECK(!exists(Path + "/two.gz"));

	// Wrong syntax
	RUN("c -unknown a.zip tree");
	CHECK(LastMessage == L"Prefix");
	// Not an archive
	RUN_LOG("x tree/file out");
	CHECK(!analyse(Path + "/tree/file"));
	// The source does not exist
	Messages.push_back({ c_retry_ignore_dialog_guid, -1 });
	RUN("c missing.zip missing");
	CHECK(!exists(Path + "/missing.zip"));
	// It is not possible here
	RUN_ERROR("c -sfx sfx.7z tree");
	CHECK(!exists(Path + "/sfx.7z"));
}

static void test_panel()
{
	const auto Path = enter("panel");
	const auto Tree = make_tree(Path);

	for (const std::string Name: { "p.zip", "p.7z", "p.tar.gz" })
	{
		RUN("c " + Name + " tree");
		{
			panel Panel(analyse(Path + '/' + Name), __LINE__);
			const auto Info = Panel.info();
			CHECK(posix::to_native(Info.HostFile) == Path + '/' + Name);
			CHECK(*Info.CurDir == 0);
			CHECK(Panel.names() == (std::set{ "tree"s }));
			CHECK(!Panel.go(L"missing"));
			CHECK(Panel.go(L"tree"));
			CHECK(Panel.names() == (std::set{ "sub"s, "empty dir"s, "file"s, "empty"s, "big"s, "link"s }));

			const auto File = Panel.find("file");
			CHECK(File && File->FileSize == 7);
			CHECK(File && (uint64_t{ File->LastWriteTime.dwHighDateTime } << 32 | File->LastWriteTime.dwLowDateTime) == (TestTime + 11644473600ull) * 10000000);
			const auto Sub = Panel.find("sub");
			CHECK(Sub && Sub->FileAttributes & FILE_ATTRIBUTE_DIRECTORY);

			CHECK(Panel.go(L"sub"));
			CHECK(Panel.go(L"deep"));
			CHECK(Panel.info().CurDir == L"/tree/sub/deep"s);
			const auto DeepNames = Panel.names();
			CHECK(DeepNames.size() == 1 && canonical(*DeepNames.cbegin()) == UnicodeName);
			CHECK(Panel.go(L".."));
			CHECK(Panel.info().CurDir == L"/tree/sub"s);

			// Only a part of the archive
			const auto Out = Path + "/out-" + Name;
			CHECK(Panel.get("deep", Out) == 1);
			CHECK(same(Tree + "/sub/deep", Out + "/deep"));
			CHECK(fs::directory_iterator(Out) != fs::directory_iterator{});
			CHECK(!exists(Out + "/tree"));

			// Changes
			CHECK(Panel.make_directory(L"new dir"));
			CHECK(Panel.names().contains("new dir"));
			CHECK(Panel.remove("deep"));
			CHECK(!Panel.names().contains("deep"));
			CHECK(Panel.names().contains("script"));

			// Move
			CHECK(Panel.get("script", Out, true) == 1);
			CHECK(host::read_file(Out + "/script") == "#!/bin/sh\n");
			CHECK(!Panel.names().contains("script"));

			// Nothing is lost if the destination already exists and is not overwritten
			rewrite(Out + "/A", "mine");
			dialog::User = [](const dialog& Dialog)
			{
				CHECK(Dialog.Id == c_overwrite_dialog_guid);
				return Dialog.find(MSG_OVERWRITE_DLG_SKIP);
			};
			CHECK(Panel.get("A", Out, true) == 1);
			dialog::User = {};
			CHECK(host::read_file(Out + "/A") == "mine");
			CHECK(Panel.names().contains("A"));

			CHECK(Panel.go(L"/"));
			Panel.test();
		}

		// The rest is the same
		const auto Out = Path + "/rest-" + Name;
		RUN("x " + Name + ' ' + Out);
		CHECK(same(Tree + "/empty dir", Out + "/tree/empty dir"));
		CHECK(host::read_file(Out + "/tree/big") == host::read_file(Tree + "/big"));
		CHECK(fs::read_symlink(Out + "/tree/link") == "sub/script");
		CHECK(fs::is_directory(Out + "/tree/sub/new dir"));
		CHECK(!exists(Out + "/tree/sub/deep"));
		CHECK(!exists(Out + "/tree/sub/script"));
		CHECK(get_stat(Out + "/tree/file").st_mtime == TestTime);
		CHECK((get_stat(Out + "/tree/file").st_mode & 0777) == 0640);
	}
}

static void test_dialogs()
{
	const auto Path = enter("dialogs");
	make_tree(Path);

	// A new archive
	{
		const panel Panel(analyse({}), __LINE__);
		dialog::User = [](dialog& Dialog)
		{
			CHECK(Dialog.Id == c_update_dialog_guid);
			CHECK(Dialog.Items[Dialog.find(MSG_UPDATE_DLG_CREATE_SFX)].Flags & DIF_DISABLE);
			Dialog.click(MSG_COMPRESSION_ARCHIVE_ZIP);
			Dialog.type(Dialog.find(DI_EDIT), L"new.zip");
			return Dialog.find(MSG_BUTTON_OK);
		};
		CHECK(Panel.put({ L"file", L"sub" }, Path + "/tree") == 2);
		finish(__LINE__);
	}
	CHECK(host::read_file(Path + "/new.zip").starts_with("PK"));
	const auto Bytes = host::read_file(Path + "/new.zip");

	// It is not overwritten silently
	{
		const panel Panel(analyse({}), __LINE__);
		dialog::User = [](dialog& Dialog)
		{
			Dialog.click(MSG_COMPRESSION_ARCHIVE_7Z);
			Dialog.type(Dialog.find(DI_EDIT), L"new.zip");
			Dialog.click(MSG_UPDATE_DLG_APPEND_EXT, false);
			return Dialog.find(MSG_BUTTON_OK);
		};
		Messages.push_back({ c_overwrite_archive_dialog_guid, 1 });
		CHECK(Panel.put({ L"file" }, Path + "/tree") == -1);
		finish(__LINE__);
	}
	CHECK(host::read_file(Path + "/new.zip") == Bytes);

	// The other formats
	{
		const panel Panel(analyse({}), __LINE__);
		dialog::User = [](dialog& Dialog)
		{
			const auto Other = Dialog.find(MSG_UPDATE_DLG_ARC_TYPE_OTHER);
			Dialog.click(MSG_UPDATE_DLG_ARC_TYPE_OTHER);
			Dialog.select(Other + 1, L"tar");
			Dialog.type(Dialog.find(DI_EDIT), L"new.tar.gz");
			return Dialog.find(MSG_BUTTON_OK);
		};
		CHECK(Panel.put({ L"file", L"sub" }, Path + "/tree") == 2);
		finish(__LINE__);
	}
	CHECK(host::read_file(Path + "/new.tar.gz").starts_with("\x1F\x8B"));

	// An existing archive
	{
		rewrite(Path + "/tree/file", "changed");
		panel Panel(analyse(Path + "/new.zip"), __LINE__);
		CHECK(Panel.go(L"sub"));
		dialog::User = [](dialog& Dialog)
		{
			CHECK(Dialog.Id == c_update_dialog_guid);
			return Dialog.find(MSG_BUTTON_OK);
		};
		CHECK(Panel.put({ L"file" }, Path + "/tree") == 2);
		CHECK(Panel.names().contains("file"));
		CHECK(Panel.go(L"deep"));
		// Cancelled
		const auto Before = host::read_file(Path + "/new.zip");
		dialog::User = [](const dialog& Dialog){ return Dialog.find(MSG_BUTTON_CANCEL); };
		CHECK(Panel.put({ L"file" }, Path + "/tree") == -1);
		CHECK(host::read_file(Path + "/new.zip") == Before);
		finish(__LINE__);
	}

	// Extraction
	{
		panel Panel(analyse(Path + "/new.zip"), __LINE__);
		const auto Items = Panel.list();
		dialog::User = [](dialog& Dialog)
		{
			CHECK(Dialog.Id == c_extract_dialog_guid);
			Dialog.type(Dialog.find(DI_EDIT), L"relative/dir");
			return Dialog.find(MSG_BUTTON_OK);
		};
		GetFilesInfo Info{};
		Info.StructSize = sizeof(Info);
		const auto Dest = posix::from_native(Path);
		Info.hPanel = Panel.handle();
		Info.PanelItem = Items.data();
		Info.ItemsNumber = Items.size();
		Info.DestPath = Dest.c_str();
		CHECK(PLUGIN_FUNCTION(*PluginPtr, GetFilesW)(&Info) == 1);
		finish(__LINE__);
	}
	CHECK(host::read_file(Path + "/relative/dir/file") == "content");
	CHECK(host::read_file(Path + "/relative/dir/sub/file") == "changed");
}

static void test_update()
{
	const auto Path = enter("update");
	const auto Tree = make_tree(Path);

	for (const std::string Name: { "u.zip", "u.7z", "u.tar", "u.tar.xz" })
	{
		RUN("c " + Name + " tree");

		rewrite(Tree + "/file", "new content");
		write(Tree + "/added", "added");

		// Skip the existing
		RUN("u -o:s " + Name + " tree");
		RUN("x " + Name + " skip-" + Name);
		CHECK(host::read_file(Path + "/skip-" + Name + "/tree/file") == "content");
		CHECK(host::read_file(Path + "/skip-" + Name + "/tree/added") == "added");

		// Ask
		dialog::User = [](const dialog& Dialog)
		{
			CHECK(Dialog.Id == c_overwrite_dialog_guid);
			return Dialog.find(MSG_OVERWRITE_DLG_CANCEL);
		};
		auto Before = host::read_file(Path + '/' + Name);
		Dialogs = 0;
		RUN("u " + Name + " tree");
		CHECK(Dialogs == 1);
		CHECK(host::read_file(Path + '/' + Name) == Before);

		RUN("u -o:o " + Name + " tree");
		CHECK(is_ok(Name));
		RUN("x " + Name + " new-" + Name);
		CHECK(same(Tree, Path + "/new-" + Name + "/tree"));

		// Delete by mask
		RUN("d " + Name + " tree/sub/* tree/added");
		RUN("x " + Name + " deleted-" + Name);
		CHECK(!exists(Path + "/deleted-" + Name + "/tree/added"));
		CHECK(!exists(Path + "/deleted-" + Name + "/tree/sub/script"));
		CHECK(host::read_file(Path + "/deleted-" + Name + "/tree/file") == "new content");
		CHECK(exists(Path + "/deleted-" + Name + "/tree/empty dir"));

		// An error keeps the old archive
		Before = host::read_file(Path + '/' + Name);
		Messages.push_back({ c_retry_ignore_dialog_guid, -1 });
		RUN("u -o:o " + Name + " tree/file missing");
		CHECK(host::read_file(Path + '/' + Name) == Before);

		rewrite(Tree + "/file", "content");
		set_time(Tree + "/file");
		fs::remove(Tree + "/added");
	}

	// The permissions of the archive are not changed
	CHECK(!chmod((Path + "/u.zip").c_str(), 0600));
	RUN("u -o:o u.zip tree/file");
	CHECK((get_stat(Path + "/u.zip").st_mode & 0777) == 0600);

	// Creation over an existing archive
	const auto Before = host::read_file(Path + "/u.zip");
	Messages.push_back({ c_overwrite_archive_dialog_guid, 1 });
	RUN("c u.zip tree/file");
	CHECK(host::read_file(Path + "/u.zip") == Before);
	Messages.push_back({ c_overwrite_archive_dialog_guid, 0 });
	RUN("c u.zip tree/file");
	CHECK(host::read_file(Path + "/u.zip") != Before);

	// Move to the archive
	write(Path + "/moved", "moved");
	RUN("c -mf moved.zip moved");
	CHECK(!exists(Path + "/moved"));
	RUN("x moved.zip moved-out");
	CHECK(host::read_file(Path + "/moved-out/moved") == "moved");

	// A failed one deletes nothing
	write(Path + "/keep", "keep");
	Messages.push_back({ c_retry_ignore_dialog_guid, -1 });
	RUN("c -mf fail.zip keep missing");
	CHECK(host::read_file(Path + "/keep") == "keep");
	CHECK(!exists(Path + "/fail.zip"));

	// A list of files and a macro call
	write(Path + "/list", "keep\ntree/file\n");
	RUN("c list.zip @list");
	FarMacroValue Values[3]{};
	for (auto& i: Values)
		i.Type = FMVT_STRING;
	Values[0].String = L"x";
	Values[1].String = L"list.zip";
	Values[2].String = L"macro";
	const OpenMacroInfo Macro{ sizeof(Macro), std::size(Values), Values };
	const OpenInfo Info{ sizeof(Info), OPEN_FROMMACRO, {}, reinterpret_cast<intptr_t>(&Macro) };
	CHECK(PLUGIN_FUNCTION(*PluginPtr, OpenW)(&Info) == INVALID_HANDLE_VALUE);
	CHECK(host::read_file(Path + "/macro/keep") == "keep");
	CHECK(host::read_file(Path + "/macro/tree/file") == "content");
}

static void test_overwrite()
{
	const auto Path = enter("overwrite");
	const zip_item Items[]{ { "a", "archived" }, { "b", "archived" } };
	write(Path + "/o.zip", make_zip(Items));
	const auto Out = Path + "/out";
	fs::create_directory(Out);

	const auto Reset = [&]
	{
		for (const auto& i: fs::directory_iterator(Out))
			fs::remove(i);
		write(Out + "/a", "mine");
		write(Out + "/b", "mine");
	};

	static int Button;
	static bool All;
	const auto Extract = [&](int const ButtonId, bool const AllFiles)
	{
		Reset();
		Button = ButtonId;
		All = AllFiles;
		Dialogs = 0;
		dialog::User = [](dialog& Dialog)
		{
			CHECK(Dialog.Id == c_overwrite_dialog_guid);
			if (All)
				Dialog.click(MSG_OVERWRITE_DLG_ALL);
			return Dialog.find(Button);
		};
		RUN("x o.zip out");
	};

	Extract(MSG_OVERWRITE_DLG_CANCEL, false);
	CHECK(Dialogs == 1);
	CHECK(host::read_file(Out + "/a") == "mine");
	CHECK(host::read_file(Out + "/b") == "mine");

	Extract(MSG_OVERWRITE_DLG_SKIP, false);
	CHECK(Dialogs == 2);
	CHECK(host::read_file(Out + "/a") == "mine");

	Extract(MSG_OVERWRITE_DLG_OVERWRITE, true);
	CHECK(Dialogs == 1);
	CHECK(host::read_file(Out + "/a") == "archived");
	CHECK(host::read_file(Out + "/b") == "archived");

	Extract(MSG_OVERWRITE_DLG_RENAME, true);
	CHECK(host::read_file(Out + "/a") == "mine");
	CHECK(snapshot(Out).size() == 4);

	Extract(MSG_OVERWRITE_DLG_APPEND, true);
	CHECK(host::read_file(Out + "/a") == "minearchived");

	// Without questions
	Reset();
	RUN("x -o:s o.zip out");
	CHECK(host::read_file(Out + "/a") == "mine");
	RUN("x -o o.zip out");
	CHECK(host::read_file(Out + "/a") == "archived");

	// The archive is deleted only if everything is extracted
	Reset();
	RUN("x -da -o:s o.zip out");
	CHECK(exists(Path + "/o.zip"));
	RUN("x -da -o:o o.zip out");
	CHECK(!exists(Path + "/o.zip"));

	// A link is replaced, not followed
	write(Path + "/o.zip", make_zip(Items));
	Reset();
	write(Path + "/target", "target");
	fs::remove(Out + "/a");
	fs::create_symlink("../target", Out + "/a");
	RUN("x -o:o o.zip out");
	CHECK(host::read_file(Path + "/target") == "target");
	CHECK(!fs::is_symlink(Out + "/a"));
	CHECK(host::read_file(Out + "/a") == "archived");

	// A file does not replace a directory
	fs::remove(Out + "/a");
	fs::create_directory(Out + "/a");
	write(Out + "/a/mine", "mine");
	RUN_LOG("x -ie -o:o o.zip out");
	CHECK(host::read_file(Out + "/a/mine") == "mine");

	// Several items
	RUN("e -o:o -out:one o.zip b");
	CHECK(snapshot(Path + "/one").size() == 1);
}

static void test_traversal()
{
	const auto Path = enter("traversal");
	const auto Outside = Path + "/outside";
	fs::create_directory(Outside);
	write(Outside + "/secret", "secret");
	const auto OutsideBefore = snapshot(Outside);

	const auto Check = [&](const std::string& Name, const std::string& Data, int const Line)
	{
		const auto Base = Path + '/' + Name;
		fs::create_directories(Base + "/out");
		write(Base + "/archive", Data);
		Directory = posix::from_native(Base);

		// The messages depend on the archive, so all of them are in the log
		const auto Before = host::Failures;
		const auto Text = L"x -ie -o:o archive out"s;
		const OpenCommandLineInfo Command{ sizeof(Command), Text.c_str() };
		const OpenInfo Info{ sizeof(Info), OPEN_COMMANDLINE, {}, reinterpret_cast<intptr_t>(&Command) };
		Messages.push_back({ c_error_log_dialog_guid, 0 });
		CHECK(!PLUGIN_FUNCTION(*PluginPtr, OpenW)(&Info));
		const auto HasErrors = Messages.empty();
		Messages.clear();

		CHECK(snapshot(Outside) == OutsideBefore);
		std::set<std::string> Names;
		for (const auto& i: fs::directory_iterator(Base))
			Names.emplace(i.path().filename());
		CHECK(Names == (std::set{ "archive"s, "out"s }));
		if (host::Failures != Before)
			std::fprintf(stderr, "%s, line %d\n", Name.c_str(), Line);
		return HasErrors;
	};

	CHECK(!exists("/arclite-test-evil"));
	Check("names", tar_item("../evil1", '0', "evil") + tar_item("../../outside/evil2", '0', "evil") +
		tar_item("dir/../../../outside/evil3", '0', "evil") + tar_item("/arclite-test-evil", '0', "evil") +
		tar_item("dir/..", '5') + tar_item("..", '5') + tar_item("./ok", '0', "ok") + tar_end(), __LINE__);
	CHECK(!exists("/arclite-test-evil"));
	CHECK(host::read_file(Path + "/names/out/ok") == "ok");

	// A symbolic link and then a file through it
	for (const auto& Target: { "../../outside"s, Outside, ".."s, "x/../../../outside"s })
	{
		const auto Name = "link" + std::to_string(Target.size());
		CHECK(Check(Name, tar_item("link", '2', {}, Target) + tar_item("link/evil", '0', "evil") + tar_end(), __LINE__));
		CHECK(!fs::is_symlink(Path + '/' + Name + "/out/link"));
	}

	// A chain of links, each of them is inside when it is checked alone
	Check("chain", tar_item("dir", '5', {}, {}, 0755) + tar_item("one", '2', {}, "dir") + tar_item("one/two", '2', {}, "../..") +
		tar_item("dir/two/evil", '0', "evil") + tar_item("one/two/evil", '0', "evil") + tar_end(), __LINE__);

	// The same name is a link first and a file or a directory then
	Check("replace", tar_item("x", '2', {}, "../../outside/secret") + tar_item("x", '0', "evil") +
		tar_item("y", '2', {}, "../../outside") + tar_item("y", '5', {}, {}, 0777) + tar_item("y/evil", '0', "evil") + tar_end(), __LINE__);

	// Hard links: nothing can be read from outside
	Check("hard", tar_item("hard1", '1', {}, "../../outside/secret") + tar_item("hard2", '1', {}, Outside + "/secret") + tar_end(), __LINE__);
	for (const auto& [Name, Value]: snapshot(Path + "/hard/out"))
		CHECK(!Value.contains("secret"));

	// Zip: a backslash is an ordinary character
	const zip_item Items[]{ { "../evil", "evil" }, { "..\\..\\outside\\evil", "evil" }, { "a/../../evil2", "evil" } };
	Check("zip", make_zip(Items), __LINE__);

	// Links inside of the destination and hard links work
	CHECK(!Check("good", tar_item("dir/file", '0', "data") + tar_item("dir/link", '2', {}, "../dir/file") +
		tar_item("hard", '1', {}, "dir/file") + tar_end(), __LINE__));
	CHECK(host::read_file(Path + "/good/out/dir/link") == "data");
	CHECK(host::read_file(Path + "/good/out/hard") == "data");
	CHECK(!fs::is_symlink(Path + "/good/out/hard"));

	// Devices are not created, set-user-ID is not restored
	Check("special", tar_item("fifo", '6') + tar_item("device", '3') + tar_item("suid", '0', "suid", {}, 06755) + tar_end(), __LINE__);
	CHECK(!S_ISFIFO(get_stat(Path + "/special/out/fifo").st_mode));
	CHECK(!S_ISCHR(get_stat(Path + "/special/out/device").st_mode));
	CHECK((get_stat(Path + "/special/out/suid").st_mode & 07777) == 0755);

	// A link that was in the destination before
	Directory = posix::from_native(Path);
	write(Path + "/before.tar", tar_item("dir/evil", '0', "evil") + tar_end());
	fs::create_directory(Path + "/before");
	fs::create_directory_symlink("../outside", Path + "/before/dir");
	RUN_LOG("x -ie -o:o before.tar before");
	CHECK(snapshot(Outside) == OutsideBefore);

	// But the destination itself can be a link
	fs::create_directory(Path + "/real");
	fs::create_directory_symlink("real", Path + "/alias");
	RUN("x before.tar alias");
	CHECK(host::read_file(Path + "/real/dir/evil") == "evil");
}

static void test_damaged()
{
	const auto Path = enter("damaged");

	// Wrong checksum: the old file is intact, the archive is not deleted
	const zip_item Items[]{ { "bad", "damaged", true }, { "good", "good" } };
	const auto Zip = make_zip(Items);
	write(Path + "/crc.zip", Zip);
	fs::create_directory(Path + "/out");
	write(Path + "/out/bad", "mine");
	RUN_LOG("x -ie -da -o:o crc.zip out");
	CHECK(host::read_file(Path + "/out/bad") == "mine");
	CHECK(host::read_file(Path + "/out/good") == "good");
	CHECK(host::read_file(Path + "/crc.zip") == Zip);
	RUN_LOG("t crc.zip");

	// Truncated
	write(Path + "/source", noise(100000));
	write(Path + "/other", "other");
	RUN("c full.tar.gz source other");
	RUN("c full.tar source other");
	for (const std::string Name: { "full.tar.gz", "full.tar" })
	{
		auto Data = host::read_file(Path + '/' + Name);
		Data.resize(Data.size() / 2);
		const auto Cut = "cut-" + Name;
		write(Path + '/' + Cut, Data);
		RUN_LOG("t " + Cut);
		RUN_ERROR("u -o:o " + Cut + " other");
		CHECK(host::read_file(Path + '/' + Cut) == Data);
		RUN_LOG("x -ie -o:o " + Cut + " out-" + Cut);
		CHECK(!exists(Path + "/out-" + Cut + "/source"));
	}

	// What cannot be kept is not lost silently
	const zip_item Good[]{ { "a", "a" }, { "b", "b" } };
	const auto Comment = make_zip(Good, "comment");
	write(Path + "/comment.zip", Comment);
	CHECK(is_ok("comment.zip"));
	RUN_ERROR("d comment.zip a");
	CHECK(host::read_file(Path + "/comment.zip") == Comment);

	const auto Tail = tar_item("a", '0', "a") + tar_item("b", '0', "b") + tar_end() + "something important";
	write(Path + "/tail.tar", Tail);
	RUN_ERROR("d tail.tar a");
	CHECK(host::read_file(Path + "/tail.tar") == Tail);

	// A hard link without its target
	const auto Hard = tar_item("a", '0', "data") + tar_item("b", '1', {}, "a") + tar_end();
	write(Path + "/hard.tar", Hard);
	RUN_ERROR("d hard.tar a");
	CHECK(host::read_file(Path + "/hard.tar") == Hard);

	// An archive that cannot be written
	write(Path + "/ar", "!<arch>\n" "a/              0           0     0     644     1         `\na\n");
	{
		panel Panel(run("ar", __LINE__), __LINE__);
		CHECK(Panel.names().contains("a"));
		CHECK(!Panel.remove("a"));
	}
}

static void test_names()
{
	const auto Path = enter("names");

	// Not UTF-8
	write(Path + "/raw.tar", tar_item("raw\xff\xfe", '0', "raw") + tar_item("other", '0', "other") + tar_end());
	{
		panel Panel(analyse(Path + "/raw.tar"), __LINE__);
		CHECK(Panel.names() == (std::set{ "raw\xff\xfe"s, "other"s }));
	}
	if (host::write_file(Path + "/probe\xff", {}))
	{
		RUN("x raw.tar raw");
		CHECK(host::read_file(Path + "/raw/raw\xff\xfe") == "raw");
		// The name survives an update
		RUN("d raw.tar other");
		panel Panel(analyse(Path + "/raw.tar"), __LINE__);
		CHECK(Panel.names() == (std::set{ "raw\xff\xfe"s }));
	}

	// Case is significant
	write(Path + "/case.tar", tar_item("A", '0', "upper") + tar_item("a", '0', "lower") + tar_end());
	RUN("d case.tar A");
	{
		panel Panel(analyse(Path + "/case.tar"), __LINE__);
		CHECK(Panel.names() == (std::set{ "a"s }));
	}

	// Longer than the fields of a tar header
	const auto Long = std::string(200, 'd') + '/' + std::string(200, 'f');
	fs::create_directory(Path + '/' + std::string(200, 'd'));
	write(Path + '/' + Long, "long");
	for (const std::string Name: { "long.tar", "long.zip", "long.7z" })
	{
		RUN("c " + Name + ' ' + std::string(200, 'd'));
		RUN("x " + Name + " out-" + Name);
		CHECK(host::read_file(Path + "/out-" + Name + '/' + Long) == "long");
	}

	// Names that look like parameters
	write(Path + "/-p", "dash");
	RUN("c dash.zip ./-p");
	RUN("x dash.zip dash");
	CHECK(host::read_file(Path + "/dash/-p") == "dash");

	// A pipe is not read
	CHECK(!mkfifo((Path + "/fifo").c_str(), 0600));
	Messages.push_back({ c_retry_ignore_dialog_guid, -1 });
	RUN("c fifo.zip fifo");
	CHECK(!exists(Path + "/fifo.zip"));
}

static void test_encryption()
{
	const auto Path = enter("encryption");
	write(Path + "/file", "plain text to be encrypted");

	// It is not a secret, only these files use it
	RUN("c -p:test e.zip file");
	CHECK(!host::read_file(Path + "/e.zip").contains("plain text"));
	RUN("x -p:test e.zip out");
	CHECK(host::read_file(Path + "/out/file") == "plain text to be encrypted");

	RUN_LOG("x -ie -p:wrong e.zip wrong");
	CHECK(!exists(Path + "/wrong/file"));

	// The dialog
	Dialogs = 0;
	dialog::User = [](dialog& Dialog)
	{
		CHECK(Dialog.Id == c_password_dialog_guid);
		Dialog.type(Dialog.find(DI_PSWEDIT), L"test");
		return Dialog.find(MSG_BUTTON_OK);
	};
	RUN("x e.zip asked");
	CHECK(Dialogs == 1);
	CHECK(host::read_file(Path + "/asked/file") == "plain text to be encrypted");

	// 7z: an error instead of an archive that is not encrypted
	RUN_ERROR("c -p:test e.7z file");
	CHECK(!exists(Path + "/e.7z"));
}

static void test_volumes()
{
	const auto Path = enter("volumes");
	const auto Data = noise(100'000);
	write(Path + "/file", Data);

	for (const std::string Name: { "v.zip", "v.7z" })
	{
		RUN("c -v:32768 " + Name + " file");
		// The name is the same as that of the original plugin
		const auto First = exists(Path + '/' + Name + ".001")? Name + ".001" : Name;
		CHECK(exists(Path + '/' + Name + ".002"));
		CHECK(get_stat(Path + '/' + Name + ".002").st_size == 32768);
		CHECK(is_ok(First));
		RUN("x " + First + " out-" + Name);
		CHECK(host::read_file(Path + "/out-" + Name + "/file") == Data);

		// A volume is missing
		fs::remove(Path + '/' + Name + ".003");
		if (Name == "v.zip")
			RUN_LOG("x -ie " + First + " missing-" + Name);
		else // It is not a 7z archive anymore, only a split file
			RUN("x -ie " + First + " missing-" + Name);
		CHECK(!exists(Path + "/missing-" + Name + "/file"));
	}

	// Volumes of others are not touched
	write(Path + "/w.zip.002", "mine");
	Messages.push_back({ c_retry_ignore_dialog_guid, -1 });
	RUN("c -v:32768 w.zip file");
	CHECK(host::read_file(Path + "/w.zip.002") == "mine");
	CHECK(!exists(Path + "/w.zip.001"));
}

static void run_test(const char* const Library, const char* const Parent, void (*const Test)())
{
	const host::plugin Plugin(Library);
	const host::temp_directory Temp(Parent);
	PluginPtr = &Plugin;
	Root = Temp.Path;
	Directory = posix::from_native(Root);
	start(Plugin);

	try
	{
		Test();
	}
	catch (const std::exception& e)
	{
		std::fprintf(stderr, "%s\n", e.what());
		++host::Failures;
	}

	// No temporary files are left
	for (const auto& i: fs::recursive_directory_iterator(Root))
	{
		const auto Name = i.path().filename().native();
		const auto IsTemporary = Name.starts_with(".arclite-") || Name.ends_with(".tmp");
		if (IsTemporary)
			std::fprintf(stderr, "%s\n", i.path().c_str());
		CHECK(!IsTemporary);
	}

	const ExitInfo Exit{ sizeof(Exit) };
	PLUGIN_FUNCTION(Plugin, ExitFARW)(&Exit);
	CHECK(Screens == 0);
	CHECK(host::OpenSettings == 0);
}

int main(int Argc, char** Argv)
{
	if (Argc != 3)
		return 2;

	umask(022);

	static const struct
	{
		const char* Name;
		void (*Function)();
	}
	Tests[]
	{
		{ "formats", test_formats },
		{ "panel", test_panel },
		{ "dialogs", test_dialogs },
		{ "update", test_update },
		{ "overwrite", test_overwrite },
		{ "traversal", test_traversal },
		{ "damaged", test_damaged },
		{ "names", test_names },
		{ "encryption", test_encryption },
		{ "volumes", test_volumes },
	};

	// They are independent: each one has its own process, plugin and directory
	std::map<pid_t, const char*> Running;
	bool Failed{};

	const auto Wait = [&]
	{
		int Status;
		const auto Id = wait(&Status);
		const auto Iterator = Running.find(Id);
		if (Iterator == Running.cend())
		{
			std::perror("wait");
			std::exit(1);
		}
		if (!WIFEXITED(Status) || WEXITSTATUS(Status))
		{
			std::fprintf(stderr, "Test failed: %s, status %d\n", Iterator->second, Status);
			Failed = true;
		}
		Running.erase(Iterator);
	};

	const size_t Limit = std::max(1u, std::thread::hardware_concurrency());
	for (const auto& i: Tests)
	{
		if (Running.size() == Limit)
			Wait();

		const auto Id = fork();
		if (Id == -1)
		{
			std::perror("fork");
			return 1;
		}
		if (!Id)
		{
			run_test(Argv[1], Argv[2], i.Function);
			return host::Failures? 1 : 0;
		}
		Running.emplace(Id, i.Name);
	}

	while (!Running.empty())
		Wait();

	return Failed? 1 : 0;
}
