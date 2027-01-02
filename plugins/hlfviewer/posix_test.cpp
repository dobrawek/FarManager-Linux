/*
Functional tests of HlfViewer.so, see "check" in makefile_gcc_linux. Linux only.

Usage: posix_test <library> <directory for temporary files>
*/

#include <posix/plugin_test_host.hpp>

#include <cstdlib>

#include <sys/stat.h>

#include "Lang.hpp"

using namespace std::string_literals;
namespace fs = std::filesystem;

static std::wstring CurrentDirectory, TempName, PluginModule;

// ShowHelp

struct help_call
{
	std::wstring File, Topic;
	GUID Guid;
	FARHELPFLAGS Flags;
	std::string Data;
	mode_t Mode;
};

static std::vector<help_call> HelpCalls;

static BOOL WINAPI show_help(const wchar_t* const Module, const wchar_t* const Topic, FARHELPFLAGS const Flags)
{
	help_call Call{};
	Call.Topic = Topic? Topic : L"";
	Call.Flags = Flags;

	if (Flags & FHELP_GUID)
		std::memcpy(&Call.Guid, Module, sizeof(Call.Guid));
	else if (Module)
		Call.File = Module;

	const auto Name = posix::to_native(Call.File);
	// The name can be too long
	std::error_code Error;
	const auto Exists = fs::is_regular_file(Name, Error);
	if (Exists)
	{
		Call.Data = host::read_file(Name);
		if (struct stat Status; !stat(Name.c_str(), &Status))
			Call.Mode = Status.st_mode & 0777;
	}

	HelpCalls.emplace_back(Call);
	return Exists;
}

// The editor

static std::vector<std::wstring> Lines;
static EditorInfo Editor;

static intptr_t WINAPI editor_control(intptr_t, EDITOR_CONTROL_COMMANDS const Command, intptr_t const Param1, void* const Param2)
{
	switch (Command)
	{
	case ECTL_GETINFO:
		*static_cast<EditorInfo*>(Param2) = Editor;
		return TRUE;

	case ECTL_GETFILENAME:
		return host::copy_string(CurrentDirectory + L"/edited.hlf", static_cast<wchar_t*>(Param2), Param1);

	case ECTL_SETPOSITION:
		Editor.CurLine = static_cast<const EditorSetPosition*>(Param2)->CurLine;
		return TRUE;

	case ECTL_GETSTRING:
		{
			auto& String = *static_cast<EditorGetString*>(Param2);
			const auto& Line = Lines[String.StringNumber < 0? Editor.CurLine : String.StringNumber];
			String.StringText = Line.c_str();
			String.StringLength = Line.size();
			return TRUE;
		}

	default:
		return FALSE;
	}
}

// Everything else

// What the next calls return instead of the real value, e.g. because someone else changes the directory
static std::vector<std::wstring> OtherDirectories;
static bool FailCurrentDirectory;

static size_t WINAPI get_current_directory(size_t const Size, wchar_t* const Buffer)
{
	if (FailCurrentDirectory)
		return host::copy_string({}, Buffer, Size);

	if (!OtherDirectories.empty())
	{
		const auto Directory = OtherDirectories.front();
		OtherDirectories.erase(OtherDirectories.begin());
		return host::copy_string(Directory, Buffer, Size);
	}

	return host::copy_string(CurrentDirectory, Buffer, Size);
}

enum class convert_failure { none, zero, empty };
static convert_failure ConvertFailure;

static size_t WINAPI convert_path(CONVERTPATHMODES const Mode, const wchar_t* const Path, wchar_t* const Dest, size_t const Size)
{
	CHECK(Mode == CPM_FULL);

	if (ConvertFailure == convert_failure::zero)
		return 0;

	if (ConvertFailure == convert_failure::empty)
		return host::copy_string({}, Dest, Size);

	return host::copy_string(*Path == L'/'? Path : CurrentDirectory + L'/' + Path, Dest, Size);
}

static size_t WINAPI make_temp(wchar_t* const Dest, size_t const Size, const wchar_t*)
{
	return host::copy_string(TempName, Dest, Size);
}

static size_t WINAPI process_name(const wchar_t* const Mask, wchar_t* const Name, size_t, PROCESSNAME_FLAGS)
{
	CHECK(Mask == L"*.hlf"s);
	return std::wstring_view(Name).ends_with(L".hlf");
}

static BOOL WINAPI key_name_to_record(const wchar_t*, INPUT_RECORD*)
{
	return FALSE;
}

static void WINAPI recursive_search(const wchar_t* const Directory, const wchar_t* const Mask, FRSUSERFUNC const Function, FRSMODE, void* const Param)
{
	// The result is longer than MAX_PATH
	const auto Name = Directory + (L"sub/"s + Mask);
	const PluginPanelItem Item{};
	if (std::error_code Error; fs::exists(posix::to_native(Name), Error))
		Function(&Item, Name.c_str(), Param);
}

static intptr_t WINAPI plugins_control(HANDLE, FAR_PLUGINS_CONTROL_COMMANDS const Command, intptr_t, void* const Param2)
{
	switch (Command)
	{
	case PCTL_GETPLUGINS:
		if (Param2)
			*static_cast<HANDLE*>(Param2) = &PluginModule;
		return 1;

	case PCTL_GETPLUGININFORMATION:
		if (Param2)
			static_cast<FarGetPluginInformation*>(Param2)->ModuleName = PluginModule.c_str();
		return sizeof(FarGetPluginInformation);

	default:
		return 0;
	}
}

// Tests

static void start(host::plugin const& Plugin)
{
	static FarStandardFunctions Functions{ sizeof(Functions) };
	Functions.Trim = host::trim;
	Functions.LStrnicmp = host::compare_n;
	Functions.PointToName = host::point_to_name;
	Functions.AddEndSlash = host::add_end_slash;
	Functions.GetCurrentDirectory = get_current_directory;
	Functions.ConvertPath = convert_path;
	Functions.MkTemp = make_temp;
	Functions.ProcessName = process_name;
	Functions.FarNameToInputRecord = key_name_to_record;
	Functions.FarRecursiveSearch = recursive_search;

	PluginStartupInfo Info{ sizeof(Info) };
	Info.FSF = &Functions;
	Info.GetMsg = host::get_msg;
	Info.ShowHelp = show_help;
	Info.EditorControl = editor_control;
	Info.PluginsControl = plugins_control;
	Info.SettingsControl = host::settings_control;

	PLUGIN_FUNCTION(Plugin, SetStartupInfoW)(&Info);
	CHECK(!host::OpenSettings);
}

static std::vector<help_call> command(host::plugin const& Plugin, std::wstring const& CommandLine)
{
	HelpCalls.clear();
	OpenCommandLineInfo Data{ sizeof(Data), CommandLine.c_str() };
	const OpenInfo Info{ sizeof(Info), OPEN_COMMANDLINE, {}, reinterpret_cast<intptr_t>(&Data) };
	PLUGIN_FUNCTION(Plugin, OpenW)(&Info);
	return HelpCalls;
}

static void test_files(host::plugin const& Plugin)
{
	const auto DefaultTopic = host::get_msg({}, MDefaultTopic);

	const auto LongName = CurrentDirectory + L'/' + std::wstring(200, L'd') + L'/' + std::wstring(200, L'f') + L".hlf";
	fs::create_directory(posix::to_native(CurrentDirectory + L'/' + std::wstring(200, L'd')));

	const auto FarHome = CurrentDirectory + L"/far";
	fs::create_directory(posix::to_native(FarHome));
	setenv("FARHOME", posix::to_native(FarHome).c_str(), 1);
	setenv("HLF_TEST_\xC5\x81", posix::to_native(CurrentDirectory).c_str(), 1);

	PluginModule = CurrentDirectory + L'/' + std::wstring(200, L'p') + L'/' + std::wstring(100, L'q') + L"/Plugin.so";
	const auto PluginHelp = PluginModule.substr(0, PluginModule.rfind(L'/')) + L"/sub/plugin.hlf";
	fs::create_directories(fs::path(posix::to_native(PluginHelp)).parent_path());

	const auto
		Simple = CurrentDirectory + L"/file.hlf",
		Backslash = CurrentDirectory + L"/a\\b.hlf",
		Unicode = CurrentDirectory + L"/\x17C\x1F600.hlf",
		Home = FarHome + L"/home.hlf";

	for (const auto& i: { Simple, Backslash, Unicode, LongName, Home, PluginHelp })
		host::write_file(posix::to_native(i), "help");

	const struct
	{
		std::wstring CommandLine, File, Topic;
	}
	Tests[]
	{
		{ L"file.hlf Topic",                     Simple,     L"Topic" },
		{ L"file.hlf @Topic",                    Simple,     L"Topic" },
		{ L"  ./file.hlf   Topic ",              CurrentDirectory + L"/./file.hlf", L"Topic" },
		{ L"\"file.hlf\"",                       Simple,     DefaultTopic },
		{ L"file.hlf",                           Simple,     DefaultTopic },
		{ L"a\\b.hlf Topic",                     Backslash,  L"Topic" },
		{ L"\x17C\x1F600.hlf Topic",             Unicode,    L"Topic" },
		{ LongName + L" Topic",                  LongName,   L"Topic" },
		{ L"%HLF_TEST_\x141%/file.hlf Topic",    Simple,     L"Topic" },
		{ L"home.hlf Topic",                     Home,       L"Topic" },
		{ L"plugin.hlf Topic",                   PluginHelp, L"Topic" },
	};

	for (const auto& i: Tests)
	{
		const auto Calls = command(Plugin, i.CommandLine);
		const auto Ok = Calls.size() == 1 && Calls[0].File == i.File && Calls[0].Topic == i.Topic && Calls[0].Data == "help" && Calls[0].Flags & FHELP_CUSTOMFILE;
		if (!Ok)
			std::fprintf(stderr, "%s: %zu calls, %s\n", posix::to_native(i.CommandLine).c_str(), Calls.size(), Calls.empty()? "" : posix::to_native(Calls[0].File).c_str());
		CHECK(Ok);
	}

	const auto is_shown = [&](std::wstring const& CommandLine, std::wstring const& File)
	{
		const auto Calls = command(Plugin, CommandLine);
		return Calls.size() == 1 && Calls[0].File == File && Calls[0].Topic == L"Topic" && Calls[0].Data == "help";
	};

	// Without the custom file at all
	const auto is_far_topic = [&](std::wstring const& CommandLine, std::wstring const& Topic)
	{
		const auto Calls = command(Plugin, CommandLine);
		return Calls.size() == 1 && Calls[0].File.empty() && Calls[0].Topic == Topic && Calls[0].Flags == FHELP_FARHELP;
	};

	// The directory becomes longer after each call, then shorter
	OtherDirectories = { std::wstring(1000, L'a'), std::wstring(5000, L'b'), std::wstring(6000, L'c') };
	CHECK(is_shown(L"file.hlf Topic", Simple));
	CHECK(OtherDirectories.empty());

	// It never fits
	for (size_t i = 1; i != 100; ++i)
		OtherDirectories.emplace_back(i * 1000, L'a');
	CHECK(is_shown(L"home.hlf Topic", Home));
	OtherDirectories.clear();

	// The name must not be appended to an empty directory
	FailCurrentDirectory = true;
	CHECK(is_shown(L"home.hlf Topic", Home));
	CHECK(is_shown(L"plugin.hlf Topic", PluginHelp));
	CHECK(is_shown(Simple + L" Topic", Simple));
	CHECK(is_far_topic(L"file.hlf Topic", L"file.hlf"));
	CHECK(is_far_topic(L"./file.hlf Topic", L"./file.hlf"));
	FailCurrentDirectory = false;

	// The previous file must not be shown again
	for (const auto i: { convert_failure::zero, convert_failure::empty })
	{
		ConvertFailure = convert_failure::none;
		CHECK(is_shown(L"file.hlf Topic", Simple));
		ConvertFailure = i;
		CHECK(is_far_topic(L"file.hlf Topic", L"file.hlf"));
	}
	ConvertFailure = convert_failure::none;

	// Empty or unknown FARHOME is not a directory
	setenv("FARHOME", "", 1);
	CHECK(is_shown(L"plugin.hlf Topic", PluginHelp));
	unsetenv("FARHOME");
	CHECK(is_shown(L"plugin.hlf Topic", PluginHelp));

	// Not a file, so this is a topic of the Far help. Too long and unknown variables must not break anything either.
	PluginModule.clear();
	setenv("FARHOME", std::string(100000, 'x').c_str(), 1);

	for (const auto& i: { L"Keyboard"s, L"%HLF_TEST_UNKNOWN%/file"s, L"%FARHOME%/file"s, std::wstring(4000, L'x') })
	{
		const auto Calls = command(Plugin, i);
		CHECK(Calls.size() == 2);
		CHECK(Calls.size() == 2 && Calls[1].Topic == i && Calls[1].Flags == FHELP_FARHELP);
	}
}

static void test_guids(host::plugin const& Plugin)
{
	static const GUID Guid{ 0x1AF0754D, 0x5020, 0x49CB, { 0x94, 0x74, 0x1F, 0x82, 0x69, 0x1C, 0x84, 0xC1 } };

	for (const auto& i: { L"1AF0754D-5020-49CB-9474-1F82691C84C1 Topic"s, L"{1af0754d-5020-49cb-9474-1f82691c84c1} @Topic"s })
	{
		const auto Calls = command(Plugin, i);
		CHECK(Calls.size() == 1 && Calls[0].Flags == FHELP_GUID && Calls[0].Guid == Guid && Calls[0].Topic == L"Topic");
	}

	// No file, no GUID
	{
		const auto Calls = command(Plugin, L"@Topic");
		CHECK(Calls.size() == 1 && Calls[0].Flags == FHELP_GUID && Calls[0].Guid == GUID{} && Calls[0].Topic == L"Topic");
	}

	for (const auto& i: { L"1AF0754D-5020-49CB-9474-1F82691C84C"s, L"1AF0754D-5020-49CB-9474-1F82691C84C1A"s, L"1AF0754D+5020-49CB-9474-1F82691C84C1"s, L"1AF0754G-5020-49CB-9474-1F82691C84C1"s })
	{
		for (const auto& Call: command(Plugin, i))
			CHECK(!(Call.Flags & FHELP_GUID));
	}
}

static void test_editor(host::plugin const& Plugin)
{
	// Use a temporary file
	host::Numbers[L"Style"] = 1;
	start(Plugin);

	Lines = { L".Language=English,English", L".PluginContents=Test", L"@Contents", L"$ # \x17C\x1F600 #", L"\xDCFF" };
	Editor = {};
	Editor.StructSize = sizeof(Editor);
	Editor.TotalLines = Lines.size();
	Editor.CurLine = 3;

	TempName = CurrentDirectory + L"/FAR0001";
	const auto TempFile = posix::to_native(TempName + L".hlf");

	const OpenInfo Info{ sizeof(Info), OPEN_EDITOR };

	HelpCalls.clear();
	PLUGIN_FUNCTION(Plugin, OpenW)(&Info);

	CHECK(HelpCalls.size() == 1);
	if (HelpCalls.size() == 1)
	{
		CHECK(HelpCalls[0].File == TempName + L".hlf");
		CHECK(HelpCalls[0].Topic == L"Contents");
		CHECK(HelpCalls[0].Data == "\uFEFF.Language=English,English\n.PluginContents=Test\n@Contents\n$ # \u017C\U0001F600 #\n\uFFFD\n");
		CHECK(HelpCalls[0].Mode == 0600);
	}
	CHECK(!fs::exists(TempFile));
	CHECK(Editor.CurLine == 3);

	// An existing file or a link must be neither used nor removed
	const auto Victim = posix::to_native(CurrentDirectory + L"/victim");
	host::write_file(Victim, "data");
	fs::create_symlink(Victim, TempFile);

	HelpCalls.clear();
	PLUGIN_FUNCTION(Plugin, OpenW)(&Info);

	CHECK(HelpCalls.empty());
	CHECK(fs::is_symlink(TempFile));
	CHECK(host::read_file(Victim) == "data");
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
		CurrentDirectory = posix::from_native(Temp.Path);

		start(Plugin);
		test_files(Plugin);
		test_guids(Plugin);
		test_editor(Plugin);
	}
	catch (std::exception const& e)
	{
		std::fprintf(stderr, "%s\n", e.what());
		return 1;
	}

	return host::Failures? 1 : 0;
}
