/*
Functional tests of Proclist.so through the Far plugin API.

The plugin shows all the processes, but the tests inspect, change and kill only the children started here:
copies of this executable that wait until the other end of their stdin is closed.
*/

#include <posix/plugin_test_host.hpp>

#include "Proclng.hpp"

#include <initguid.h>
#include "guid.hpp"

#include <atomic>
#include <chrono>
#include <span>
#include <string_view>
#include <thread>

#include <csignal>

#include <fcntl.h>
#include <pwd.h>
#include <spawn.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>

using namespace std::string_literals;
using namespace std::string_view_literals;
namespace fs = std::filesystem;

// Longer than what the system keeps as a name
static constexpr auto FixtureName = "plist_fixture_process";
static constexpr auto ChildVariable = "PLIST_TEST_CHILD";
static constexpr auto Secret = "S3CRET";

static int child_main(const char* const Directory)
{
	if (chdir(Directory) || open("opened file", O_RDONLY) < 0)
		return 1;

	for (int i = 0; i != 2; ++i)
		std::thread([]{ for (;;) pause(); }).detach();

	char Byte = 'R';
	if (write(STDOUT_FILENO, &Byte, 1) != 1)
		return 1;

	while (read(STDIN_FILENO, &Byte, 1) > 0)
		;

	_exit(0);
}

class fixture
{
public:
	explicit fixture(std::string const& Directory)
	{
		int Input[2], Output[2];
		if (pipe(Input) || pipe(Output))
			fail("pipe");

		for (const auto i: { Input[0], Input[1], Output[0], Output[1] })
			fcntl(i, F_SETFD, FD_CLOEXEC);

		posix_spawn_file_actions_t Actions;
		posix_spawn_file_actions_init(&Actions);
		posix_spawn_file_actions_adddup2(&Actions, Input[0], STDIN_FILENO);
		posix_spawn_file_actions_adddup2(&Actions, Output[1], STDOUT_FILENO);

		std::string Arguments[]
		{
			Directory + '/' + FixtureName,
			"--password="s + Secret + "1",
			"--api-key",
			Secret + "2"s,
			"https://user:"s + Secret + "3@example.invalid/path",
			"sh -c 'TOKEN=\""s + Secret + " 4\" run'",
			"visible argument",
		};

		std::string Environment[]
		{
			ChildVariable + "="s + Directory,
			"PLIST_TEST_VARIABLE="s + Secret + "5",
		};

		const auto pointers = [](std::span<std::string> const Strings)
		{
			std::vector<char*> Result;
			for (auto& i: Strings)
				Result.emplace_back(i.data());
			Result.emplace_back(nullptr);
			return Result;
		};

		errno = posix_spawn(&Pid, Arguments[0].c_str(), &Actions, {}, pointers(Arguments).data(), pointers(Environment).data());
		if (errno)
			fail("posix_spawn");

		posix_spawn_file_actions_destroy(&Actions);
		close(Input[0]);
		close(Output[1]);
		m_Input = Input[1];

		char Byte{};
		if (read(Output[0], &Byte, 1) != 1 || Byte != 'R')
			fail("fixture");
		close(Output[0]);
	}

	~fixture()
	{
		finish();
	}

	fixture(const fixture&) = delete;
	fixture& operator=(const fixture&) = delete;

	bool is_running() const
	{
		siginfo_t Info{};
		return !waitid(P_PID, static_cast<id_t>(Pid), &Info, WEXITED | WNOHANG | WNOWAIT) && !Info.si_pid;
	}

	int finish()
	{
		if (m_Input < 0)
			return m_Status;

		close(m_Input);
		m_Input = -1;
		while (waitpid(Pid, &m_Status, 0) < 0 && errno == EINTR)
			;
		return m_Status;
	}

	pid_t Pid{};

private:
	[[noreturn]] static void fail(const char* const Message)
	{
		std::perror(Message);
		std::exit(1);
	}

	int m_Input{-1};
	int m_Status{};
};

// The panel, as Far sees it

static std::vector<PluginPanelItem> Items;
static size_t CurrentItem;
static intptr_t ViewMode = 1;
static OPENPANELINFO_SORTMODES SortMode = SM_UNSORTED;
static bool ReverseOrder;
static int Updates;
static std::wstring CommandLine;

// Everything else
static std::wstring TempDirectory;
static std::wstring MenuChoice;
static std::vector<std::wstring> MenuItems;
static std::vector<FarDialogItem> Dialog;
static std::vector<intptr_t> DialogChecks;
static std::string ViewedText;
static intptr_t MessageResult;
static int Messages, Warnings;
static std::atomic<int> Synchro;
static std::atomic<void*> SynchroParam;

static size_t item_size(size_t const Index, void* const Data)
{
	if (Index >= Items.size())
		return 0;
	if (Data)
		*static_cast<FarGetPluginPanelItem*>(Data)->Item = Items[Index];
	return sizeof(PluginPanelItem);
}

static intptr_t WINAPI panel_control(HANDLE, FILE_CONTROL_COMMANDS Command, intptr_t Param, void* Data)
{
	switch (Command)
	{
	case FCTL_GETPANELINFO:
		{
			auto& Info = *static_cast<PanelInfo*>(Data);
			Info.PanelType = PTYPE_FILEPANEL;
			Info.ViewMode = ViewMode;
			Info.SortMode = SortMode;
			Info.Flags = ReverseOrder? PFLAGS_REVERSESORTORDER : PFLAGS_NONE;
			Info.ItemsNumber = Items.size();
			Info.SelectedItemsNumber = Items.empty()? 0 : 1;
			Info.CurrentItem = CurrentItem;
			return TRUE;
		}

	case FCTL_GETCOLUMNWIDTHS:
		return static_cast<intptr_t>(host::copy_string(L"20,20,20,20,20,20,20,20,20", static_cast<wchar_t*>(Data), static_cast<size_t>(Param)));

	case FCTL_GETPANELITEM:
		return static_cast<intptr_t>(item_size(static_cast<size_t>(Param), Data));

	case FCTL_GETSELECTEDPANELITEM:
		return static_cast<intptr_t>(Param? 0 : item_size(CurrentItem, Data));

	case FCTL_SETSORTMODE:
		SortMode = static_cast<OPENPANELINFO_SORTMODES>(Param);
		return TRUE;

	case FCTL_SETSORTORDER:
		ReverseOrder = Param != 0;
		return TRUE;

	case FCTL_GETCMDLINE:
		return 1;

	case FCTL_INSERTCMDLINE:
		CommandLine += static_cast<const wchar_t*>(Data);
		return TRUE;

	case FCTL_UPDATEPANEL:
		++Updates;
		return TRUE;

	case FCTL_REDRAWPANEL:
		return TRUE;

	default:
		CHECK(false);
		return FALSE;
	}
}

static void start(const host::plugin& Plugin)
{
	static FarStandardFunctions Functions{ sizeof(Functions) };
	Functions.atoi = [](const wchar_t* Str){ return static_cast<int>(std::wcstol(Str, nullptr, 10)); };
	Functions.itoa = [](int Value, wchar_t* Str, int) { return std::wcscpy(Str, std::to_wstring(Value).c_str()); };
	Functions.FormatFileSize = [](unsigned long long Size, intptr_t, FARFORMATFILESIZEFLAGS, wchar_t* Dest, size_t DestSize)
	{
		return host::copy_string(std::to_wstring(Size), Dest, DestSize);
	};
	Functions.MkTemp = [](wchar_t* Dest, size_t Size, const wchar_t* Prefix)
	{
		return host::copy_string(TempDirectory + L'/' + Prefix + L"1.tmp", Dest, Size);
	};

	PluginStartupInfo Info{ sizeof(Info) };
	Info.FSF = &Functions;
	Info.GetMsg = host::get_msg;
	Info.SettingsControl = host::settings_control;
	Info.PanelControl = panel_control;
	Info.Message = [](const UUID*, const UUID*, FARMESSAGEFLAGS Flags, const wchar_t*, const wchar_t* const*, size_t, intptr_t) -> intptr_t
	{
		++(Flags & FMSG_WARNING? Warnings : Messages);
		return MessageResult;
	};
	Info.Menu = [](const UUID*, const UUID*, intptr_t, intptr_t, intptr_t, FARMENUFLAGS, const wchar_t*, const wchar_t*, const wchar_t*, const FarKey*, intptr_t*, const FarMenuItem* Data, size_t Count) -> intptr_t
	{
		MenuItems.clear();
		for (const auto& i: std::span(Data, Count))
			MenuItems.emplace_back(i.Text? i.Text : L"");
		const auto Iterator = std::ranges::find(MenuItems, MenuChoice);
		return Iterator == MenuItems.cend()? -1 : Iterator - MenuItems.cbegin();
	};
	// Called from another thread
	Info.AdvControl = [](const UUID*, ADVANCED_CONTROL_COMMANDS Command, intptr_t, void* Param) -> intptr_t
	{
		if (Command == ACTL_SYNCHRO)
		{
			SynchroParam = Param;
			++Synchro;
		}
		return 0;
	};
	Info.Viewer = [](const wchar_t* Name, const wchar_t*, intptr_t, intptr_t, intptr_t, intptr_t, VIEWER_FLAGS Flags, uintptr_t) -> intptr_t
	{
		CHECK(Flags & VF_DELETEONCLOSE);
		const auto Path = posix::to_native(Name);
		ViewedText = host::read_file(Path);
		fs::remove(Path);
		return TRUE;
	};
	Info.DialogInit = [](const UUID*, const UUID*, intptr_t, intptr_t, intptr_t, intptr_t, const wchar_t*, const FarDialogItem* Data, size_t Count, intptr_t, FARDIALOGFLAGS, FARWINDOWPROC, void*) -> HANDLE
	{
		Dialog.assign(Data, Data + Count);
		return &Dialog;
	};
	Info.DialogRun = [](HANDLE) -> intptr_t
	{
		// Select only what is requested
		for (auto& i: Dialog)
		{
			if (i.Type == DI_CHECKBOX)
				i.Selected = std::ranges::any_of(DialogChecks, [&](intptr_t const Id){ return std::wstring_view(i.Data) == host::get_msg({}, Id); });
		}
		return std::ranges::find_if(Dialog, [](auto& i){ return i.Flags & DIF_DEFAULTBUTTON; }) - Dialog.begin();
	};
	Info.DialogFree = [](HANDLE){ Dialog.clear(); };
	Info.SendDlgMessage = [](HANDLE, intptr_t Msg, intptr_t Index, void*) -> intptr_t
	{
		const auto& Item = Dialog.at(static_cast<size_t>(Index));
		switch (Msg)
		{
		case DM_GETCHECK: return Item.Selected;
		case DM_GETCONSTTEXTPTR: return reinterpret_cast<intptr_t>(Item.Data);
		case DM_ENABLE: return !(Item.Flags & DIF_DISABLE);
		default: CHECK(false); return 0;
		}
	};

	PLUGIN_FUNCTION(Plugin, SetStartupInfoW)(&Info);
}

class panel
{
public:
	explicit panel(const host::plugin& Plugin):
		m_Plugin(Plugin)
	{
		const OpenInfo Info{ sizeof(Info), OPEN_PLUGINSMENU, &MenuGuid };
		Handle = PLUGIN_FUNCTION(Plugin, OpenW)(&Info);
		if (!Handle)
		{
			std::fputs("OpenW failed\n", stderr);
			std::exit(1);
		}
		read();
	}

	~panel()
	{
		free();
		const ClosePanelInfo Info{ sizeof(Info), Handle };
		PLUGIN_FUNCTION(m_Plugin, ClosePanelW)(&Info);
	}

	panel(const panel&) = delete;
	panel& operator=(const panel&) = delete;

	void read()
	{
		free();
		m_Data = { sizeof(m_Data), Handle };
		CHECK(PLUGIN_FUNCTION(m_Plugin, GetFindDataW)(&m_Data));
		Items.assign(m_Data.PanelItem, m_Data.PanelItem + m_Data.ItemsNumber);
		CurrentItem = 0;
	}

	PluginPanelItem* find(std::wstring_view const Pid)
	{
		const auto Iterator = std::ranges::find_if(Items, [&](auto& i){ return i.AlternateFileName == Pid; });
		if (Iterator == Items.end())
			return nullptr;
		CurrentItem = static_cast<size_t>(Iterator - Items.begin());
		return &*Iterator;
	}

	PluginPanelItem* find(pid_t const Pid)
	{
		return find(std::to_wstring(Pid));
	}

	intptr_t key(WORD const Key, DWORD const State = 0) const
	{
		ProcessPanelInputInfo Info{ sizeof(Info), Handle };
		Info.Rec.EventType = KEY_EVENT;
		Info.Rec.Event.KeyEvent.bKeyDown = TRUE;
		Info.Rec.Event.KeyEvent.wVirtualKeyCode = Key;
		Info.Rec.Event.KeyEvent.dwControlKeyState = State;
		return PLUGIN_FUNCTION(m_Plugin, ProcessPanelInputW)(&Info);
	}

	void refresh()
	{
		key(L'R', LEFT_CTRL_PRESSED);
		read();
	}

	intptr_t compare(const PluginPanelItem& Item1, const PluginPanelItem& Item2) const
	{
		const CompareInfo Info{ sizeof(Info), Handle, &Item1, &Item2, SortMode };
		return PLUGIN_FUNCTION(m_Plugin, CompareW)(&Info);
	}

	intptr_t get_files(PluginPanelItem& Item, std::wstring const& Directory) const
	{
		GetFilesInfo Info{ sizeof(Info), Handle, &Item, 1, FALSE, Directory.c_str(), OPM_SILENT };
		return PLUGIN_FUNCTION(m_Plugin, GetFilesW)(&Info);
	}

	intptr_t delete_files(PluginPanelItem& Item) const
	{
		const DeleteFilesInfo Info{ sizeof(Info), Handle, &Item, 1 };
		return PLUGIN_FUNCTION(m_Plugin, DeleteFilesW)(&Info);
	}

	intptr_t event(intptr_t const Event, void* const Param) const
	{
		const ProcessPanelEventInfo Info{ sizeof(Info), Event, Param, Handle };
		return PLUGIN_FUNCTION(m_Plugin, ProcessPanelEventW)(&Info);
	}

	HANDLE Handle;

private:
	void free()
	{
		if (!m_Data.PanelItem)
			return;

		// Far does the same
		for (const auto& i: std::span(m_Data.PanelItem, m_Data.ItemsNumber))
		{
			const FarPanelItemFreeInfo Info{ sizeof(Info), Handle };
			if (i.UserData.FreeData)
				i.UserData.FreeData(i.UserData.Data, &Info);
		}

		const FreeFindDataInfo Info{ sizeof(Info), Handle, m_Data.PanelItem, m_Data.ItemsNumber };
		PLUGIN_FUNCTION(m_Plugin, FreeFindDataW)(&Info);
		m_Data = {};
		Items.clear();
	}

	const host::plugin& m_Plugin;
	GetFindDataInfo m_Data{};
};

static std::wstring_view trim(std::wstring_view Str)
{
	Str.remove_prefix(std::min(Str.find_first_not_of(L' '), Str.size()));
	return Str;
}

static std::string message(intptr_t const Id)
{
	return posix::to_native(host::get_msg({}, Id));
}

static void test_info(const host::plugin& Plugin, panel const& Panel)
{
	PluginInfo Info{ sizeof(Info) };
	PLUGIN_FUNCTION(Plugin, GetPluginInfoW)(&Info);
	CHECK(Info.CommandPrefix == L"plist"sv);
	CHECK(Info.PluginMenu.Count == 1 && Info.PluginMenu.Guids[0] == MenuGuid);
	CHECK(Info.DiskMenu.Count == 1);
	CHECK(Info.PluginConfig.Count == 1);

	OpenPanelInfo PanelData{ sizeof(PanelData), Panel.Handle };
	PLUGIN_FUNCTION(Plugin, GetOpenPanelInfoW)(&PanelData);
	CHECK(PanelData.PanelModesNumber == 10);
	CHECK(PanelData.PanelModesArray[1].ColumnTypes == L"N,C0,C1,C2,C3,C4"sv);
	CHECK(PanelData.PanelModesArray[6].ColumnTypes == L"N,Z"sv);
	CHECK(PanelData.StartPanelMode == L'1');
	CHECK(PanelData.KeyBar && PanelData.KeyBar->CountLabels);
	CHECK(!(PanelData.Flags & OPIF_SHOWNAMESONLY));
}

static void test_list(panel& Panel, fixture const& Fixture)
{
	CHECK(Panel.find(getpid()));

	const auto Total = Panel.find(L"-1"sv);
	CHECK(Total && Total->FileName == L"_Total"sv);
	CHECK(Total && Total->FileAttributes & FILE_ATTRIBUTE_HIDDEN);

	const auto Item = Panel.find(Fixture.Pid);
	CHECK(Item);
	if (!Item)
		return;

	CHECK(posix::to_native(Item->FileName) == FixtureName);
	CHECK(Item->NumberOfLinks == 3); // Threads
	CHECK(Item->FileSize > 0);
	CHECK(!(Item->FileAttributes & FILE_ATTRIBUTE_VIRTUAL)); // The same bitness

	const auto User = getpwuid(geteuid());
	CHECK(Item->Owner && Item->Owner == (User? posix::from_native(User->pw_name) : std::to_wstring(geteuid())));

	const auto Created = static_cast<int64_t>((static_cast<uint64_t>(Item->CreationTime.dwHighDateTime) << 32 | Item->CreationTime.dwLowDateTime) / 10'000'000) - 11'644'473'600;
	CHECK(std::abs(static_cast<int64_t>(time({})) - Created) < 60);

	// General info: XI,XB,XP,X0S,X6F
	CHECK(Item->CustomColumnNumber == 5);
	if (Item->CustomColumnNumber == 5)
	{
		CHECK(trim(Item->CustomColumnData[0]) == std::to_wstring(Fixture.Pid));
		CHECK(trim(Item->CustomColumnData[1]) == L"64"sv);
		CHECK(trim(Item->CustomColumnData[2]) == std::to_wstring(20 - getpriority(PRIO_PROCESS, static_cast<id_t>(Fixture.Pid))));
		CHECK(std::wcstoull(Item->CustomColumnData[4], {}, 10) > 0);
	}

	// Command lines
	ViewMode = 6;
	Panel.read();
	const auto Described = Panel.find(Fixture.Pid);
	CHECK(Described && Described->Description);
	if (Described && Described->Description)
	{
		const std::wstring_view Description = Described->Description;
		CHECK(Description.contains(L"\"visible argument\""sv));
		CHECK(Description.contains(L"--password=***"sv));
		CHECK(Description.contains(L"--api-key ***"sv));
		CHECK(Description.contains(L"https://user:***@example.invalid/path"sv));
		CHECK(Description.contains(L"TOKEN=*** run"sv));
		CHECK(!Description.contains(posix::from_native(Secret)));
	}
	ViewMode = 1;
	Panel.read();
}

static void check_export(std::string const& Text, std::string const& Directory, fixture const& Fixture)
{
	CHECK(Text.starts_with("\xef\xbb\xbf"));
	CHECK(Text.contains(Directory + '/' + FixtureName + '\n')); // Full path
	CHECK(Text.contains(message(MTitlePID)));
	CHECK(Text.contains(' ' + std::to_string(Fixture.Pid) + '\n'));
	CHECK(Text.contains(' ' + std::to_string(getpid()) + " (")); // The parent, with its name
	CHECK(Text.contains(message(MTitleUptime)));
	CHECK(Text.contains(message(MCommandLine) + ":\n"));
	CHECK(Text.contains(message(MCurDir) + ":\n" + Directory + '\n'));
	// Regardless of options
	CHECK(!Text.contains(Secret));
}

static void test_export(panel& Panel, std::string const& Directory, fixture const& Fixture)
{
	const auto Item = Panel.find(Fixture.Pid);
	CHECK(Item);
	if (!Item)
		return;

	const auto Destination = Directory + "/export";
	fs::create_directory(Destination);
	const auto File = Destination + '/' + FixtureName + ".txt";

	// Default options
	CHECK(Panel.get_files(*Item, posix::from_native(Destination)));
	const auto Text = host::read_file(File);
	check_export(Text, Directory, Fixture);
	CHECK(Text.contains(message(MProcessorTime)));
	CHECK(Text.contains(message(MWorkingSet)));
	CHECK(Text.contains(message(MTitleModules)));
	CHECK(!Text.contains(message(MHandles) + ":\n"));
	CHECK(!Text.contains("PLIST_TEST_VARIABLE"));

	struct stat Status{};
	CHECK(!stat(File.c_str(), &Status) && (Status.st_mode & 0777) == 0600);

	// An existing file is replaced, not appended
	CHECK(Panel.get_files(*Item, posix::from_native(Destination)));
	CHECK(host::read_file(File).size() < Text.size() * 2);

	// But a link is not followed
	fs::remove(File);
	host::write_file(Directory + "/target", "intact");
	fs::create_symlink(Directory + "/target", File);
	CHECK(!Panel.get_files(*Item, posix::from_native(Destination)));
	CHECK(host::read_file(Directory + "/target") == "intact");

	// Everything, except for performance
	DialogChecks = { MInclEnvironment, MInclModuleInfo, MInclHandles };
	CHECK(Panel.key(VK_F3, SHIFT_PRESSED));
	check_export(ViewedText, Directory, Fixture);
	CHECK(ViewedText.contains("PLIST_TEST_VARIABLE=***\n"));
	CHECK(ViewedText.contains(message(MHandles) + ":\n"));
	CHECK(ViewedText.contains(Directory + "/opened file\n"));
	CHECK(!ViewedText.contains("Pipe")); // Unnamed
	CHECK(!ViewedText.contains(message(MProcessorTime)));

	DialogChecks = { MInclHandles, MInclHandlesUnnamed };
	CHECK(Panel.key(VK_F3, SHIFT_PRESSED));
	CHECK(ViewedText.contains("Pipe"));
	CHECK(!ViewedText.contains(message(MTitleModules)));

	// The aggregate does not have any details
	const auto Total = Panel.find(L"-1"sv);
	CHECK(Total && Panel.get_files(*Total, posix::from_native(Destination)));
	CHECK(!host::read_file(Destination + "/_Total.txt").contains(message(MTitlePID) + ':'));
}

static void test_sort(panel& Panel, fixture const& Fixture)
{
	CHECK(Panel.key(VK_F3, LEFT_CTRL_PRESSED));
	CHECK(SortMode == SM_NAME && !ReverseOrder);
	CHECK(Panel.key(VK_F3, LEFT_CTRL_PRESSED));
	CHECK(SortMode == SM_NAME && ReverseOrder);
	CHECK(Panel.key(VK_F6, LEFT_CTRL_PRESSED));
	CHECK(SortMode == SM_SIZE && ReverseOrder);

	const auto Self = Panel.find(getpid()), Child = Panel.find(Fixture.Pid), Total = Panel.find(L"-1"sv);
	if (!Self || !Child || !Total)
		return;

	// Far does it itself
	CHECK(Panel.compare(*Self, *Child) == -2);

	MenuChoice = host::get_msg({}, MTitlePID);
	CHECK(Panel.key(VK_F12, LEFT_CTRL_PRESSED));
	CHECK(SortMode == SM_CHTIME && !ReverseOrder);
	CHECK(Panel.compare(*Self, *Child) == (getpid() < Fixture.Pid? -1 : 1));
	CHECK(Panel.compare(*Child, *Self) == (getpid() < Fixture.Pid? 1 : -1));
	CHECK(Panel.compare(*Child, *Child) == 0);
	CHECK(Panel.compare(*Child, *Total) == 1);

	CHECK(!std::ranges::contains(MenuItems, host::get_msg({}, MPoolPagedBytes))); // Not supported

	// Both are the same executable, but this one has the plugin and 1 thread more or less. Only the consistency matters.
	MenuChoice = host::get_msg({}, MVirtualBytes);
	CHECK(Panel.key(VK_F12, LEFT_CTRL_PRESSED));
	CHECK(SortMode == SM_CHTIME && ReverseOrder);
	CHECK(Panel.compare(*Self, *Child) == -Panel.compare(*Child, *Self));
}

static void test_refresh(const host::plugin& Plugin, panel& Panel, std::string const& Directory)
{
	pid_t Pid;
	{
		const fixture Another(Directory);
		Pid = Another.Pid;
		Panel.refresh();
		CHECK(Panel.find(Pid));
	}
	Panel.refresh();
	CHECK(!Panel.find(Pid));

	// Automatic updates
	const auto OldSynchro = Synchro.load();
	// Busy wait, to have something to measure
	for (const auto Start = std::chrono::steady_clock::now(); Synchro == OldSynchro && std::chrono::steady_clock::now() - Start < std::chrono::seconds(10);)
		;
	CHECK(Synchro != OldSynchro);
	CHECK(SynchroParam == Panel.Handle);

	// XI,XB,XP,X0S,X6F
	Panel.read();
	const auto Self = Panel.find(getpid());
	CHECK(Self && Self->CustomColumnNumber == 5);
	// The value is an integer percentage of all the processors
	if (const auto Processors = std::thread::hardware_concurrency(); Self && Self->CustomColumnNumber == 5 && Processors && Processors <= 16)
	{
		const auto Load = std::wcstoul(Self->CustomColumnData[3], {}, 10);
		CHECK(Load > 0 && Load <= 100);
	}

	// XI,X6F,X10F,X12F,X0,X1,X2
	ViewMode = 5;
	Panel.read();
	const auto Extended = Panel.find(getpid());
	CHECK(Extended && Extended->CustomColumnNumber == 7);
	if (Extended && Extended->CustomColumnNumber == 7)
	{
		CHECK(std::wcstoull(Extended->CustomColumnData[2], {}, 10) > 0);
		const auto Time = trim(Extended->CustomColumnData[4]);
		CHECK(Time.starts_with(L"00:0"sv) && Time.find_first_of(L"123456789"sv) != Time.npos);
	}
	ViewMode = 1;
	Panel.read();

	const auto OldUpdates = Updates;
	const ProcessSynchroEventInfo Event{ sizeof(Event), SE_COMMONSYNCHRO, SynchroParam };
	PLUGIN_FUNCTION(Plugin, ProcessSynchroEventW)(&Event);
	CHECK(Updates == OldUpdates + 1);

	// The event can arrive too late
	void* Closed;
	{
		const panel Other(Plugin);
		Closed = Other.Handle;
	}
	Panel.read();
	const ProcessSynchroEventInfo LateEvent{ sizeof(LateEvent), SE_COMMONSYNCHRO, Closed };
	PLUGIN_FUNCTION(Plugin, ProcessSynchroEventW)(&LateEvent);
	CHECK(Updates == OldUpdates + 1);
}

static void test_keys(const host::plugin& Plugin, panel& Panel, std::string const& Directory, fixture const& Fixture)
{
	CHECK(Panel.find(Fixture.Pid));
	CHECK(Panel.key(L'F', LEFT_CTRL_PRESSED));
	CHECK(CommandLine == posix::from_native(Directory + '/' + FixtureName + ' '));
	CHECK(Panel.key(VK_RETURN));

	// Remote processes are not supported, and it is not a secret
	Warnings = 0;
	CHECK(Panel.key(VK_F6));
	CHECK(Warnings == 1);

	const OpenCommandLineInfo Command{ sizeof(Command), L"\\\\host" };
	const OpenInfo Info{ sizeof(Info), OPEN_COMMANDLINE, {}, reinterpret_cast<intptr_t>(&Command) };
	CHECK(!PLUGIN_FUNCTION(Plugin, OpenW)(&Info));
	CHECK(Warnings == 2);
}

static void test_priority(panel& Panel, fixture const& Fixture)
{
	const auto Who = static_cast<id_t>(Fixture.Pid);
	const auto Nice = getpriority(PRIO_PROCESS, Who);
	if (Nice >= 19)
	{
		std::puts("The priority is already the lowest, skipped");
		return;
	}

	CHECK(Panel.find(Fixture.Pid));
	Warnings = 0;
	CHECK(Panel.key(VK_F1, SHIFT_PRESSED));
	CHECK(!Warnings);
	const auto NewNice = getpriority(PRIO_PROCESS, Who);
	CHECK(NewNice > Nice);

#ifdef __linux__
	for (const auto& i: fs::directory_iterator("/proc/" + std::to_string(Fixture.Pid) + "/task"))
		CHECK(getpriority(PRIO_PROCESS, static_cast<id_t>(std::stoi(i.path().filename().native()))) == NewNice);
#endif

	Panel.read();
	const auto Item = Panel.find(Fixture.Pid);
	CHECK(Item && Item->CustomColumnNumber == 5 && trim(Item->CustomColumnData[2]) == std::to_wstring(20 - NewNice));
}

static void test_kill(panel& Panel, std::string const& Directory)
{
	fixture Victim(Directory);
	Panel.refresh();
	const auto Item = Panel.find(Victim.Pid);
	CHECK(Item && posix::to_native(Item->FileName) == FixtureName);
	if (!Item || posix::to_native(Item->FileName) != FixtureName)
		return;

	// Cancel
	MessageResult = 1;
	Messages = Warnings = 0;
	CHECK(!Panel.delete_files(*Item));
	CHECK(Messages == 1);
	CHECK(Victim.is_running());

	MessageResult = 0;
	CHECK(Panel.delete_files(*Item));
	CHECK(!Warnings);
	const auto Status = Victim.finish();
	CHECK(WIFSIGNALED(Status) && WTERMSIG(Status) == SIGKILL);

	// It does not exist anymore
	CHECK(!Panel.delete_files(*Item));
	CHECK(Warnings == 1);
}

static void test_settings(const host::plugin& Plugin, panel const& Panel)
{
	SortMode = SM_CHTIME;
	ViewMode = 4;
	Panel.event(FE_CLOSE, {});
	CHECK(host::Numbers[L"StartPanelMode"] == 4);
	CHECK(host::Numbers[L"SortMode"] >= 64); // Ours, not SM_CHTIME

	DialogChecks = { MConfigAddToPluginMenu, MInclHandles };
	const ConfigureInfo Info{ sizeof(Info), &MenuGuid };
	CHECK(PLUGIN_FUNCTION(Plugin, ConfigureW)(&Info));
	CHECK(host::Numbers[L"AddToDisksMenu"] == 0);
	CHECK(host::Numbers[L"AddToPluginsMenu"] == 1);
	CHECK(host::Numbers[L"ExportHandles"] == 1);
	CHECK(host::Numbers[L"ExportEnvironment"] == 0);

	PluginInfo PluginData{ sizeof(PluginData) };
	PLUGIN_FUNCTION(Plugin, GetPluginInfoW)(&PluginData);
	CHECK(PluginData.PluginMenu.Count == 1 && !PluginData.DiskMenu.Count);
}

int main(int const Argc, char** const Argv)
{
	if (const auto Directory = std::getenv(ChildVariable))
		return child_main(Directory);

	if (Argc != 3)
		return 2;

	const host::plugin Plugin(Argv[1]);
	const host::temp_directory Temp(Argv[2]);
	// The system returns real paths
	const auto Directory = fs::canonical(Temp.Path).native();
	TempDirectory = posix::from_native(Directory);
	fs::copy_file(Argv[0], Directory + '/' + FixtureName);
	host::write_file(Directory + "/opened file", "data");

	start(Plugin);

	{
		const fixture Fixture(Directory);
		panel Panel(Plugin);
		test_info(Plugin, Panel);
		test_list(Panel, Fixture);
		test_export(Panel, Directory, Fixture);
		test_sort(Panel, Fixture);
		test_refresh(Plugin, Panel, Directory);
		test_keys(Plugin, Panel, Directory, Fixture);
		test_priority(Panel, Fixture);
		test_kill(Panel, Directory);
		test_settings(Plugin, Panel);
		CHECK(Fixture.is_running());
	}

	CHECK(!host::OpenSettings);
	return host::Failures? 1 : 0;
}
