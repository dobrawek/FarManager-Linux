/*
Functional tests of TmpPanel.so through the Far plugin API. Linux only.
*/

#include <posix/plugin_test_host.hpp>
#include <span>

#include <sys/stat.h>

using namespace std::string_literals;
namespace fs = std::filesystem;

static std::wstring Directory;
static std::wstring SavedPath;
static std::wstring CommandLine;
static std::wstring MenuText;
static int Screens;
static const PluginPanelItem* CurrentItem;

static size_t WINAPI convert_path(CONVERTPATHMODES Mode, const wchar_t* Name, wchar_t* Buffer, size_t Size)
{
	CHECK(Mode == CPM_FULL);
	const auto Path = fs::path(posix::to_native(Directory)) / posix::to_native(Name);
	return host::copy_string(posix::from_native(Path.lexically_normal().native()), Buffer, Size);
}

static intptr_t WINAPI panel_control(HANDLE, FILE_CONTROL_COMMANDS Command, intptr_t Size, void* Data)
{
	switch (Command)
	{
	case FCTL_GETCOLUMNTYPES:
		return host::copy_string(L"N,S", static_cast<wchar_t*>(Data), Size);

	case FCTL_GETPANELDIRECTORY:
		if (Data)
		{
			auto& Info = *static_cast<FarPanelDirectory*>(Data);
			Info.Name = std::wcscpy(reinterpret_cast<wchar_t*>(&Info + 1), Directory.c_str());
		}
		return sizeof(FarPanelDirectory) + sizeof(wchar_t) * (Directory.size() + 1);

	case FCTL_GETCURRENTPANELITEM:
		if (!CurrentItem)
			return 0;
		if (Data)
			*static_cast<FarGetPluginPanelItem*>(Data)->Item = *CurrentItem;
		return sizeof(PluginPanelItem);

	case FCTL_SETCMDLINE:
		CommandLine = static_cast<const wchar_t*>(Data);
		return TRUE;

	case FCTL_UPDATEPANEL:
	case FCTL_REDRAWPANEL:
		return TRUE;

	default:
		CHECK(false);
		return FALSE;
	}
}

static void start(const host::plugin& Plugin)
{
	FarStandardFunctions Functions{};
	Functions.StructSize = sizeof(Functions);
	Functions.PointToName = host::point_to_name;
	Functions.ConvertPath = convert_path;
	PluginStartupInfo Info{};
	Info.StructSize = sizeof(Info);
	Info.ModuleName = L"/plugins/TmpPanel.so";
	Info.FSF = &Functions;
	Info.GetMsg = host::get_msg;
	Info.SettingsControl = host::settings_control;
	Info.PanelControl = panel_control;
	Info.SaveScreen = [](intptr_t, intptr_t, intptr_t, intptr_t) -> HANDLE
	{
		++Screens;
		return &Screens;
	};
	Info.RestoreScreen = [](HANDLE Screen)
	{
		CHECK(Screen == &Screens);
		--Screens;
	};
	Info.Message = [](const UUID*, const UUID*, FARMESSAGEFLAGS Flags, const wchar_t*, const wchar_t* const*, size_t, intptr_t) -> intptr_t
	{
		CHECK(!(Flags & FMSG_WARNING));
		return 0;
	};
	Info.InputBox = [](const UUID*, const UUID*, const wchar_t*, const wchar_t*, const wchar_t*, const wchar_t* Source, wchar_t* Dest, size_t Size, const wchar_t*, INPUTBOXFLAGS) -> intptr_t
	{
		CHECK(Source == Directory + L"/panel.temp");
		return host::copy_string(SavedPath, Dest, Size) <= Size;
	};
	Info.Menu = [](const UUID*, const UUID*, intptr_t, intptr_t, intptr_t, FARMENUFLAGS, const wchar_t*, const wchar_t*, const wchar_t*, const FarKey*, intptr_t* BreakCode, const FarMenuItem* Items, size_t Count) -> intptr_t
	{
		CHECK(Count == 2);
		if (Count != 2)
			return -1;
		CHECK(Items[0].Flags & MIF_SEPARATOR);
		MenuText = Items[1].Text;
		*BreakCode = -1;
		return 1;
	};

	host::Numbers[L"CommonPanel"] = 0;
	PLUGIN_FUNCTION(Plugin, SetStartupInfoW)(&Info);
}

static HANDLE open_panel(const host::plugin& Plugin, const std::wstring& Line)
{
	const OpenCommandLineInfo Command{ sizeof(Command), Line.c_str() };
	const OpenInfo Info{ sizeof(Info), OPEN_COMMANDLINE, {}, reinterpret_cast<intptr_t>(&Command) };
	return PLUGIN_FUNCTION(Plugin, OpenW)(&Info);
}

static std::span<PluginPanelItem> items(const host::plugin& Plugin, HANDLE Panel)
{
	GetFindDataInfo Info{ sizeof(Info), Panel };
	CHECK(PLUGIN_FUNCTION(Plugin, GetFindDataW)(&Info));
	return { Info.PanelItem, Info.ItemsNumber };
}

static void close_panel(const host::plugin& Plugin, HANDLE Panel)
{
	const ClosePanelInfo Info{ sizeof(Info), Panel };
	PLUGIN_FUNCTION(Plugin, ClosePanelW)(&Info);
}

static void save(const host::plugin& Plugin, HANDLE Panel, const std::wstring& Name)
{
	SavedPath = Directory + L'/' + Name;
	ProcessPanelInputInfo Info{ sizeof(Info), Panel };
	Info.Rec.EventType = KEY_EVENT;
	Info.Rec.Event.KeyEvent.wVirtualKeyCode = VK_F2;
	Info.Rec.Event.KeyEvent.dwControlKeyState = SHIFT_PRESSED | LEFT_ALT_PRESSED;
	CHECK(PLUGIN_FUNCTION(Plugin, ProcessPanelInputW)(&Info));
}

static void test_lists(const host::plugin& Plugin, const std::string& Path)
{
	const auto File = "back\\slash-😀"s;
	host::write_file(Path + "/" + File, "content");
	host::write_file(Path + "/.hidden", "X");
	fs::permissions(Path + "/.hidden", fs::perms::owner_read);
	fs::create_directory(Path + "/Dir");
	fs::create_directory_symlink("Dir", Path + "/link");
	host::write_file(Path + "/A", "A");
#ifdef __APPLE__
	// Still test both panel spellings when the volume aliases A and a.
	if (!fs::exists(Path + "/a"))
#endif
		host::write_file(Path + "/a", "a");
	const bool Raw = host::write_file(Path + "/raw\xff", "raw");
	const auto List = "\xef\xbb\xbf|caption| "s + File + "\r\n\n.hidden\rDir\nlink\nA\na\nA\nmissing\n" + (Raw? "raw\xff" : "");
	host::write_file(Path + "/list.temp", List);
	setenv("TMPPANEL_TEST_DIR", Path.c_str(), 1);
	for (const bool Utf8: { true, false })
	{
		host::Numbers[L"ListUTF8"] = Utf8;
		const auto Panel = open_panel(Plugin, L"%TMPPANEL_TEST_DIR%/list.temp");
		CHECK(Panel);
		if (!Panel)
			return;

		const auto Data = items(Plugin, Panel);
		CHECK(Data.size() == (Raw? 7u : 6u));
		if (Data.size() >= 6)
		{
			CHECK(Data[0].FileName == Directory + L'/' + posix::from_native(File));
			CHECK(Data[0].FileSize == 7);
			CHECK(Data[0].LastWriteTime.dwHighDateTime != 0);
			CHECK((Data[1].FileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_READONLY)) == (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_READONLY));
			CHECK(Data[2].FileAttributes & FILE_ATTRIBUTE_DIRECTORY);
			CHECK((Data[3].FileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) == (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
			CHECK(Data[4].FileName == Directory + L"/A");
			CHECK(Data[5].FileName == Directory + L"/a");
		}
		if (Raw && Data.size() == 7)
			CHECK(posix::to_native(Data[6].FileName) == Path + "/raw\xff");

		const auto Name = Utf8? L"utf8.temp" : L"utf16.temp";
		save(Plugin, Panel, Name);
		const auto Bytes = host::read_file(posix::to_native(SavedPath));
		CHECK(Bytes.starts_with(Utf8? "\xef\xbb\xbf" : "\xff\xfe"));
		if (Utf8)
			CHECK(Bytes.contains(File + "\r\n"));
		else
			CHECK(Bytes.contains("\x3d\xd8\x00\xde"s));

		const auto Reloaded = open_panel(Plugin, Name);
		CHECK(Reloaded);
		if (Reloaded)
		{
			const auto Other = items(Plugin, Reloaded);
			CHECK(Other.size() == Data.size());
			for (size_t i = 0; i < std::min(Data.size(), Other.size()); ++i)
				CHECK(std::wstring_view(Data[i].FileName) == Other[i].FileName);
			close_panel(Plugin, Reloaded);
		}
		close_panel(Plugin, Panel);
	}
	unsetenv("TMPPANEL_TEST_DIR");

	host::write_file(Path + "/be.temp", "\xfe\xff\x00\x41\x00\x0a"s);
	const auto BigEndian = open_panel(Plugin, L"be.temp");
	CHECK(BigEndian);
	if (BigEndian)
	{
		const auto Data = items(Plugin, BigEndian);
		CHECK(Data.size() == 1 && Data.front().FileName == Directory + L"/A");
		close_panel(Plugin, BigEndian);
	}
}

static void test_panel(const host::plugin& Plugin, const std::string& Path)
{
	const auto Panel = open_panel(Plugin, L"");
	CHECK(Panel);
	if (!Panel)
		return;

	PluginPanelItem Item{};
	Item.FileName = L"back\\slash-😀";
	const PutFilesInfo Put{ sizeof(Put), Panel, &Item, 1, FALSE, Directory.c_str() };
	CHECK(PLUGIN_FUNCTION(Plugin, PutFilesW)(&Put));
	const auto Data = items(Plugin, Panel);
	CHECK(Data.size() == 1 && Data.front().FileName == Directory + L"/back\\slash-😀");
	fs::remove(Path + "/back\\slash-😀");
	CHECK(items(Plugin, Panel).empty());
	close_panel(Plugin, Panel);

	const auto Output = open_panel(Plugin, L"+any <|%TMPPANEL_TEST_DIR%| printf 'A\\nmissing\\n'");
	CHECK(Output);
	if (Output)
	{
		const auto Lines = items(Plugin, Output);
		CHECK(Lines.size() == 2 && Lines[0].FileName == Directory + L"/A" && std::wstring_view(Lines[1].FileName) == L"missing");
		if (Lines.size() == 2)
		{
			CurrentItem = &Lines[1];
			ProcessPanelInputInfo Enter{ sizeof(Enter), Output };
			Enter.Rec.EventType = KEY_EVENT;
			Enter.Rec.Event.KeyEvent.wVirtualKeyCode = VK_RETURN;
			CHECK(PLUGIN_FUNCTION(Plugin, ProcessPanelInputW)(&Enter));
			CHECK(CommandLine == L"missing");
			CurrentItem = nullptr;
		}
		close_panel(Plugin, Output);
	}

	// More than a pipe buffer, with stderr included in the list.
	const auto Large = open_panel(Plugin, L"<printf '%070000d\\n' 0; printf 'A\\n' >&2");
	CHECK(Large);
	if (Large)
	{
		const auto Lines = items(Plugin, Large);
		CHECK(Lines.size() == 1 && Lines.front().FileName == Directory + L"/A");
		close_panel(Plugin, Large);
	}

	host::write_file(Path + "/menu.temp", "|-|\n|Title|command arguments\n");
	CHECK(!open_panel(Plugin, L"+menu menu.temp"));
	CHECK(MenuText == L"Title");
	CHECK(CommandLine == L"command arguments");
}

int main(int Argc, char** Argv)
{
	if (Argc != 3)
		return 2;

	const host::plugin Plugin(Argv[1]);
	const host::temp_directory Temp(Argv[2]);
	Directory = posix::from_native(Temp.Path);
	start(Plugin);
	test_lists(Plugin, Temp.Path);
	setenv("TMPPANEL_TEST_DIR", Temp.Path.c_str(), 1);
	test_panel(Plugin, Temp.Path);
	const ExitInfo Exit{ sizeof(Exit) };
	PLUGIN_FUNCTION(Plugin, ExitFARW)(&Exit);
	CHECK(Screens == 0);
	CHECK(host::OpenSettings == 0);
	return host::Failures? 1 : 0;
}
