// Functional tests of luamacro.so: the real library, the original scripts and the protocol of far/macro.cpp.
// The profile is a temporary directory. No external commands are executed.
#include <posix/plugin_test_host.hpp>

#include <chrono>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <type_traits>
#include <utility>

#include <initguid.h>
#include "guid.hpp"

namespace fs = std::filesystem;

// far/macrovalues.hpp
enum { OP_ISEXECUTING = 1, OP_POSTNEWMACRO = 7, OP_GETINPUTFROMMACRO = 9, OP_TRYTOPOSTMACRO = 10, OP_GETLASTERROR = 11 };
enum { IMP_SCRBUF_GETLOCKCOUNT = 5, IMP_KEYNAMETOKEY = 9, IMP_KEYTOTEXT = 10 };
// constants.lua
enum { MCODE_F_CHECKALL = 0x80C64, MCODE_F_GETOPTIONS = 0x80C65, MCODE_F_KEYMACRO = 0x80C68 };

static const host::plugin* Plugin;
static std::vector<std::wstring> Messages;

// Keys: the code is the index + 1
static std::vector<std::wstring> KeyNames;

static int key_code(std::wstring const& Name)
{
	const auto Iterator = std::ranges::find(KeyNames, Name);
	if (Iterator != KeyNames.end())
		return static_cast<int>(Iterator - KeyNames.begin()) + 1;
	KeyNames.emplace_back(Name);
	return static_cast<int>(KeyNames.size());
}

// ACTL_SYNCHRO comes from the threads of the timers
static std::mutex SynchroLock;
static std::vector<void*> SynchroQueue;

static size_t process_synchro()
{
	std::vector<void*> Queue;
	{
		const std::scoped_lock Lock(SynchroLock);
		Queue.swap(SynchroQueue);
	}
	for (const auto Param: Queue)
	{
		const ProcessSynchroEventInfo Info{ sizeof(Info), SE_COMMONSYNCHRO, Param };
		PLUGIN_FUNCTION(*Plugin, ProcessSynchroEventW)(&Info);
	}
	return Queue.size();
}

static bool has_message(std::wstring const& Text)
{
	return std::ranges::any_of(Messages, [&](auto const& i){ return i.find(Text) != i.npos; });
}

// No messages are expected, show them if there are any
static void check_silent(int const Line)
{
	for (const auto& i: Messages)
		std::fprintf(stderr, "line %d: unexpected message: %s\n", Line, posix::to_native(i).c_str());
	host::Failures += static_cast<int>(Messages.size());
	Messages.clear();
}
#define CHECK_SILENT() check_silent(__LINE__)

// Calling the plugin the way the macro engine does

struct value
{
	FARMACROVARTYPE Type{ FMVT_NIL };
	double Number{};
	std::wstring String;
};

struct result
{
	bool Handled{};
	intptr_t Type{};
	std::vector<value> Values;

	std::wstring string(size_t const Index) const { return Index < Values.size()? Values[Index].String : L"<none>"; }
	double number(size_t const Index) const { return Index < Values.size()? Values[Index].Number : -1; }
};

static result call(MACROCALLTYPE const Type, std::vector<FarMacroValue> Args = {})
{
	FarMacroCall Call{ sizeof(Call), Args.size(), Args.data() };
	OpenMacroPluginInfo Macro{ Type, &Call };
	const OpenInfo Info{ sizeof(Info), OPEN_LUAMACRO, &MainGuid, reinterpret_cast<intptr_t>(&Macro) };

	result Result;
	Result.Handled = PLUGIN_FUNCTION(*Plugin, OpenW)(&Info) != nullptr;
	if (!Result.Handled)
		return Result;

	Result.Type = Macro.Ret.ReturnType;
	for (size_t i = 0; i != Macro.Ret.Count; ++i)
	{
		const auto& Src = Macro.Ret.Values[i];
		auto& Dest = Result.Values.emplace_back();
		Dest.Type = Src.Type;
		switch (Src.Type)
		{
		case FMVT_DOUBLE: Dest.Number = Src.Double; break;
		case FMVT_INTEGER: Dest.Number = static_cast<double>(Src.Integer); break;
		case FMVT_BOOLEAN: Dest.Number = Src.Boolean != 0; break;
		case FMVT_STRING: Dest.String = Src.String; break;
		default: break;
		}
	}
	return Result;
}

static bool load(const wchar_t* const Path = {})
{
	return call(MCT_LOADMACROS, { true, Path? FarMacroValue(Path) : FarMacroValue(false), 0.0 }).Handled;
}

static void command_line(const wchar_t* const Command)
{
	const OpenCommandLineInfo Line{ sizeof(Line), Command };
	const OpenInfo Info{ sizeof(Info), OPEN_COMMANDLINE, &MainGuid, reinterpret_cast<intptr_t>(&Line) };
	CHECK(!PLUGIN_FUNCTION(*Plugin, OpenW)(&Info));
}

// Returns false if there is no such macro
static bool press(const wchar_t* const Key, FARMACROAREA const Area = MACROAREA_SHELL)
{
	return call(MCT_KEYMACRO, { double(OP_TRYTOPOSTMACRO), double(Area), Key, double(key_code(Key)) }).Handled;
}

// Runs everything that is in the queue. Returns what the macros do: the keys and "print"
using actions = std::vector<std::wstring>;
static actions run()
{
	actions Actions;
	for (int i = 0; i != 100; ++i)
	{
		const auto Result = call(MCT_KEYMACRO, { double(OP_GETINPUTFROMMACRO), false });
		if (!Result.Handled || Result.Type == MPRT_HASNOMACRO)
			return Actions;

		if (Result.Type == MPRT_KEYS)
		{
			CHECK(Result.number(0) == 3);
			const auto Code = static_cast<size_t>(Result.number(1));
			Actions.emplace_back(Code && Code <= KeyNames.size()? KeyNames[Code - 1] : L"<invalid key>");
		}
		else if (Result.Type == MPRT_PRINT)
			Actions.emplace_back(L"print " + Result.string(0));
		else
			Actions.emplace_back(L"<" + std::to_wstring(Result.Type) + L">");
	}
	CHECK(!"the macro does not finish");
	return Actions;
}

static result execute(const wchar_t* const Code, std::vector<FarMacroValue> Params = {})
{
	return call(MCT_EXECSTRING, { L"lua", Code, FarMacroValue(Params.data(), Params.size()), false });
}

// The host

static intptr_t WINAPI call_far(intptr_t const Code, FarMacroCall* const Data)
{
	const auto pass = [&](FarMacroValue Value)
	{
		Data->Callback(Data->CallbackData, &Value, 1);
		return 0;
	};

	switch (Code)
	{
	case MCODE_F_GETOPTIONS:
		return 0;

	case MCODE_F_CHECKALL:
		return pass(true);

	case MCODE_F_KEYMACRO:
		switch (static_cast<int>(Data->Values[0].Double))
		{
		case IMP_KEYNAMETOKEY:
			return std::wcscmp(Data->Values[1].String, L"NoSuchKey")? key_code(Data->Values[1].String) : -1;
		case IMP_KEYTOTEXT:
			return pass(KeyNames.at(static_cast<size_t>(Data->Values[1].Double) - 1).c_str());
		default:
			return 0;
		}

	default:
		std::fprintf(stderr, "unexpected function 0x%lX\n", static_cast<unsigned long>(Code));
		++host::Failures;
		return 0;
	}
}

static intptr_t WINAPI macro_control(const UUID* const Id, FAR_MACRO_CONTROL_COMMANDS const Command, intptr_t, void* const Param)
{
	CHECK(*Id == MainGuid);
	switch (Command)
	{
	case MCTL_GETAREA:
		return MACROAREA_SHELL;
	case MCTL_LOADALL:
		return load(static_cast<const FarMacroLoad*>(Param)->Path);
	default:
		CHECK(!"unexpected MacroControl");
		return 0;
	}
}

static intptr_t WINAPI message(const UUID*, const UUID*, FARMESSAGEFLAGS, const wchar_t*, const wchar_t* const* const Items, size_t const Count, intptr_t)
{
	std::wstring Text;
	for (size_t i = 0; i != Count; ++i)
		Text.append(Items[i]).append(L"\n");
	Messages.emplace_back(Text);
	return 0;
}

static void WINAPI recursive_search(const wchar_t* const Dir, const wchar_t* const Mask, FRSUSERFUNC const Function, FRSMODE const Flags, void* const Param)
{
	std::vector<fs::path> Files;
	std::error_code Error;
	for (const auto& i: fs::directory_iterator(posix::to_native(Dir), Error))
		Files.emplace_back(i.path());
	std::ranges::sort(Files);

	for (const auto& i: Files)
	{
		const auto FullName = posix::from_native(i.native());
		if (fs::is_directory(i))
		{
			if (Flags & FRS_RECUR)
				recursive_search(FullName.c_str(), Mask, Function, Flags, Param);
			continue;
		}

		// Only the masks used by the scripts
		if (!i.has_extension() || !std::wcsstr(Mask, (L"*" + posix::from_native(i.extension().native())).c_str()))
			continue;

		const auto Name = posix::from_native(i.filename().native());
		PluginPanelItem Item{};
		Item.FileName = Name.c_str();
		Item.FileSize = fs::file_size(i);
		if (!Function(&Item, FullName.c_str(), Param))
			return;
	}
}

// Tests

static void test_metadata()
{
	PluginInfo Info{ sizeof(Info) };
	PLUGIN_FUNCTION(*Plugin, GetPluginInfoW)(&Info);
	CHECK(Info.Flags == (PF_PRELOAD | PF_FULLCMDLINE | PF_EDITOR | PF_VIEWER | PF_DIALOG));
	CHECK(Info.CommandPrefix == std::wstring_view(L"lm:macro:lua:moon:luas:moons:hello"));
	CHECK(Info.PluginMenu.Count == 2);
	CHECK(Info.PluginMenu.Strings[0] == std::wstring_view(L"Macro Browser"));
	CHECK(Info.PluginMenu.Strings[1] == std::wstring_view(L"Pozycja żółta"));
	CHECK_SILENT();
}

static void write_scripts(std::string const& Macros)
{
	fs::create_directories(Macros + "/scripts/podkatalog żółty");
	fs::create_directories(Macros + "/modules");

	host::write_file(Macros + "/modules/moduł.lua", "return { value = 'z modułu' }\n");
	host::write_file(Macros + "/scripts/main.lua", R"lua(
Macro { area="Shell"; key="CtrlF5"; description="Kopiuj żółwia"; action=function()
	Keys("F5 2*Esc")
	print("zażółć 😀")
	Keys("NoSuchKey")
end }
Macro { area="Editor"; key="CtrlF6"; action=function() print("editor") end }
Macro { area="Common"; key="CtrlF6"; action=function() print("common "..akey(1)) end }
Macro { area="Shell"; key="F9"; action=function() error("boom") end }
Macro { area="Shell"; key="F8"; code="Keys('Del')"; condition=function() return Allowed end }
Macro { area="Shell"; key="F7"; action=function()
	mf.postmacro(function(...) print("posted", ...) end, 1)
	print(require "moduł".value)
end }
Macro { area="Shell"; key="F4"; flags="RunAfterFARStart"; action=function() print("autostart") end }
Event { group="ConsoleInput"; action=function(Rec, Flags) _G.LastInput = Rec; return 1 end }
Event { group="ExitFAR"; action=function(Reload) _G.Exits = (Exits or "")..tostring(Reload).." " end }
CommandLine { prefixes="hello"; action=function(Prefix, Text) far.Message(Text, Prefix) end }
MenuItem { menu="Plugins"; area="Shell"; guid="01234567-89AB-CDEF-0123-456789ABCDEF"; text="Pozycja żółta";
	action=function() far.Message("z menu") end }
)lua");
	host::write_file(Macros + "/scripts/podkatalog żółty/skrypt ęą.moon", R"(
Macro
  area: "Shell"
  key: "CtrlM"
  action: ->
    Keys key for key in *{"Up", "Down"}
)");
}

static void test_scripts()
{
	// Keys, output, Unicode, an unknown key is KEY_NONE
	CHECK(press(L"CtrlF5"));
	CHECK(call(MCT_KEYMACRO, { double(OP_ISEXECUTING), false }).Type == MACROSTATE_NOMACRO);
	CHECK(run() == actions{ L"F5", L"Esc", L"Esc", L"print zażółć 😀", L"<invalid key>" });
	CHECK(press(L"RCtrlF5"));
	CHECK(run().size() == 5);
	CHECK(!press(L"CtrlF1"));
	CHECK(run().empty());

	// Areas
	CHECK(press(L"CtrlF6"));
	CHECK(run() == actions{ L"print common CtrlF6" });

	// Conditions
	CHECK(!press(L"F8"));
	CHECK(execute(L"_G.Allowed = true").Type == MPRT_NORMALFINISH);
	CHECK(press(L"F8"));
	CHECK(run() == actions{ L"Del" });

	// Modules, the queue
	CHECK(press(L"F7"));
	CHECK(run() == actions{ L"print z modułu", L"print posted" });

	// MoonScript: LPeg, the compiler, a file with a non-ASCII name
	CHECK(press(L"CtrlM"));
	CHECK(run() == actions{ L"Up", L"Down" });

	CHECK(call(MCT_RUNSTARTMACRO).Handled);
	CHECK(run() == actions{ L"print autostart" });

	// The state is visible during the execution
	CHECK(press(L"CtrlF5"));
	CHECK(call(MCT_KEYMACRO, { double(OP_GETINPUTFROMMACRO), false }).Type == MPRT_KEYS);
	CHECK(call(MCT_KEYMACRO, { double(OP_ISEXECUTING), false }).Type == MACROSTATE_EXECUTING_COMMON);
	CHECK(run().size() == 4);

	const auto Macro = call(MCT_GETMACRO, { double(MACROAREA_SHELL), L"CtrlF5", true });
	CHECK(Macro.Values.size() == 5);
	CHECK(Macro.number(0) == double(MACROAREA_SHELL));
	CHECK(Macro.string(2) == L"Kopiuj żółwia");
	CHECK(Macro.number(4) == 0);

	actions Names;
	for (auto i = call(MCT_ENUMMACROS, { L"Shell", true }); i.Values.size() == 2; i = call(MCT_ENUMMACROS, { L"Shell", false }))
		Names.emplace_back(i.string(0));
	CHECK(Names == actions{ L"CtrlF5", L"F9", L"F8", L"F7", L"F4", L"CtrlM" });

	constexpr UUID ItemId{ 0x01234567, 0x89AB, 0xCDEF, { 0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF } };
	const OpenInfo Menu{ sizeof(Menu), OPEN_PLUGINSMENU, &ItemId };
	CHECK(!PLUGIN_FUNCTION(*Plugin, OpenW)(&Menu));
	CHECK(Messages.size() == 1 && has_message(L"z menu"));
	Messages.clear();
}

static void test_command_line(std::string const& Root)
{
	command_line(L"lua: Keys('Home') print('wiersz')");
	CHECK(run() == actions{ L"Home", L"print wiersz" });

	command_line(L"luas: _G.FromCommandLine = 42");
	CHECK(run().empty());
	CHECK(execute(L"return FromCommandLine, 'ż', true, nil").number(0) == 42);

	command_line(L"moon: Keys k for k in *{'PgUp', 'PgDn'}");
	CHECK(run() == actions{ L"PgUp", L"PgDn" });

	// A file with parameters
	host::write_file(Root + "/plik ż.lua", "print(_filename:match('[^/]+$'), ...) print((select(2, ...)))\n");
	command_line((L"lua: @\"" + posix::from_native(Root) + L"/plik ż.lua\" 1, 'drugi'").c_str());
	CHECK(run() == actions{ L"print plik ż.lua", L"print drugi" });
	CHECK_SILENT();

	command_line(L"luas:=6*7");
	CHECK(Messages.size() == 1 && has_message(L"42"));
	Messages.clear();

	command_line(L"hello: świecie");
	CHECK(Messages.size() == 1 && has_message(L"hello\nświecie\n"));
	Messages.clear();

	command_line(L"lm:about");
	CHECK(Messages.size() == 1 && has_message(L"Lua 5.1") && has_message(L"MoonScript") && has_message(L"LPeg"));
	Messages.clear();

	command_line(L"lm:");
	CHECK(Messages.size() == 1 && has_message(L"lm:load"));
	Messages.clear();
}

static void test_errors()
{
	// At run time
	CHECK(press(L"F9"));
	CHECK(run().empty());
	CHECK(Messages.size() == 1 && has_message(L"main.lua:") && has_message(L"boom") && has_message(L"stack traceback"));
	Messages.clear();

	// Syntax
	command_line(L"lua: if");
	CHECK(run().empty());
	CHECK(Messages.size() == 1);
	Messages.clear();

	CHECK(call(MCT_MACROPARSE, { L"lua", L"Keys('F1')", true, false }).Type == MPRT_NORMALFINISH);
	CHECK(call(MCT_MACROPARSE, { L"lua", L"\n\nKeys(", true, false }).Type == MPRT_ERRORPARSE);
	const auto Error = call(MCT_KEYMACRO, { double(OP_GETLASTERROR), false });
	CHECK(Error.string(0).find(L":3:") != std::wstring::npos);
	CHECK(Error.number(1) == 3);
	CHECK_SILENT();

	CHECK(!call(MCT_KEYMACRO, { double(OP_POSTNEWMACRO), L"lua", L"Keys(", 0.0, 0.0, true }).Handled);
	CHECK(call(MCT_KEYMACRO, { double(OP_POSTNEWMACRO), L"lua", L"Keys('End')", 0.0, 0.0, false }).Handled);
	CHECK(run() == actions{ L"End" });
	CHECK_SILENT();
}

static void test_recording(std::string const& Macros)
{
	const auto File = Macros + "/internal/Shell_CtrlShiftSlash.lua";
	const auto Key = L"CtrlShift/";
	const auto Code = L"Keys('F3 Esc') print(\"ąę \\\\ \\\"x\\\"\")";

	const auto Record = [&](const wchar_t* const Sequence)
	{
		call(MCT_RECORDEDMACRO, { double(MACROAREA_SHELL), Key, Sequence, 9ULL, L"Opis ćma" });
	};

	const auto Check = [&]
	{
		const auto Macro = call(MCT_GETMACRO, { double(MACROAREA_SHELL), Key, true });
		CHECK(Macro.Values.size() == 5);
		CHECK(Macro.string(1) == Code);
		CHECK(Macro.string(2) == L"Opis ćma");
		CHECK(Macro.number(3) == 9);
		CHECK(Macro.number(4) == 1);
		CHECK(press(Key));
		CHECK(run() == actions{ L"F3", L"Esc", L"print ąę \\ \"x\"" });
	};

	Record(Code);
	Check();
	CHECK(!fs::exists(File));
	CHECK(call(MCT_WRITEMACROS).Handled);
	CHECK(fs::exists(File));
	const auto Data = host::read_file(File);
	CHECK(Data.find("flags=\"EnableOutput RunAfterFARStart\"") != Data.npos);
	CHECK(Data.find("Opis ćma") != Data.npos);

	// From the file
	CHECK(load());
	Check();
	command_line(L"lm:unload");
	CHECK(!press(Key));
	command_line(L"lm:load");
	Check();

	// A file with a wrong name is rejected
	fs::copy_file(File, Macros + "/internal/Shell_F1.lua");
	CHECK(!load());
	CHECK(!press(L"F1"));
	fs::remove(Macros + "/internal/Shell_F1.lua");

	// An empty sequence deletes the macro
	CHECK(load());
	Record(L"");
	CHECK(!press(Key));
	command_line(L"lm:save");
	CHECK(!fs::exists(File));
	CHECK(load());
	CHECK(!press(Key));
	CHECK_SILENT();
}

static void test_bad_scripts(std::string const& Macros)
{
	host::write_file(Macros + "/scripts/a_syntax.lua", "Macro {\n");
	host::write_file(Macros + "/scripts/b_error.lua", "local x = nil + 1\n");
	host::write_file(Macros + "/scripts/c_moon.moon", "x = = 1\n");
	CHECK(!load());
	CHECK(Messages.size() == 3);
	CHECK(has_message(L"a_syntax.lua") && has_message(L"b_error.lua:1") && has_message(L"c_moon.moon"));
	Messages.clear();

	// The rest is loaded
	CHECK(press(L"CtrlF6"));
	CHECK(run().size() == 1);

	for (const auto Name: { "a_syntax.lua", "b_error.lua", "c_moon.moon" })
		fs::remove(Macros + "/scripts/" + Name);
	CHECK(load());

	// Another directory
	fs::create_directory(Macros + "/inne");
	host::write_file(Macros + "/inne/x.lua", "Macro { area='Shell'; key='F2'; action=function() Keys('Ins') end }\n");
	CHECK(load(posix::from_native(Macros + "/inne").c_str()));
	CHECK(press(L"F2"));
	CHECK(run() == actions{ L"Ins" });
	CHECK(!press(L"CtrlF5"));
	CHECK(load());
	CHECK(press(L"CtrlF5"));
	CHECK(run().size() == 5);
	CHECK_SILENT();
}

// INPUT_RECORD in C (posix/windows.h) must be the same as in C++
static void test_input_record()
{
	ProcessConsoleInputInfo Info{ sizeof(Info) };
	Info.Rec.EventType = KEY_EVENT;
	auto& Key = Info.Rec.Event.KeyEvent;
	Key.bKeyDown = TRUE;
	Key.wRepeatCount = 2;
	Key.wVirtualKeyCode = 0x1234;
	Key.wVirtualScanCode = 0x5678;
	Key.uChar.UnicodeChar = L'😀';
	Key.dwControlKeyState = SHIFT_PRESSED | RIGHT_ALT_PRESSED;
	CHECK(PLUGIN_FUNCTION(*Plugin, ProcessConsoleInputW)(&Info) == 1);
	const auto KeyResult = execute(LR"(local r = LastInput
		return r.EventType==far.Flags.KEY_EVENT and r.KeyDown and r.RepeatCount==2 and r.VirtualKeyCode==0x1234 and
			r.VirtualScanCode==0x5678 and r.UnicodeChar=="😀" and r.ControlKeyState==0x11)");
	CHECK(KeyResult.number(0) == 1);

	Info.Rec = {};
	Info.Rec.EventType = MOUSE_EVENT;
	auto& Mouse = Info.Rec.Event.MouseEvent;
	Mouse.dwMousePosition = { 11, 22 };
	Mouse.dwButtonState = 1;
	Mouse.dwControlKeyState = 2;
	Mouse.dwEventFlags = DOUBLE_CLICK;
	CHECK(PLUGIN_FUNCTION(*Plugin, ProcessConsoleInputW)(&Info) == 1);
	const auto MouseResult = execute(LR"(local r = LastInput
		return r.EventType==far.Flags.MOUSE_EVENT and r.MousePositionX==11 and r.MousePositionY==22 and
			r.ButtonState==1 and r.ControlKeyState==2 and r.EventFlags==2)");
	CHECK(MouseResult.number(0) == 1);
	CHECK_SILENT();
}

static void test_library(std::string const& Root)
{
	const auto Path = posix::from_native(Root);
	const auto Result = execute(LR"(
local T = ...
local F = far.Flags

-- Names
assert(package.config:sub(1,1) == "/")
assert(win.JoinPath("/a", "b/", "/c") == "/a/b/c")
assert(far.PluginStartupInfo().ModuleDir:sub(-1) == "/")
assert(not package.loadlib(T.."/none.so", "x"))
assert(not pcall(require, "no.such.module"))

-- Directories and files
local dir = win.JoinPath(T, "nowy", "żółć \\ i spacja ")
assert(win.CreateDir(dir))
assert(not win.CreateDir(dir))
assert(win.CreateDir(dir, "t"))
assert(win.GetFileAttr(dir):find("d"))
local name = win.JoinPath(dir, "файл 😀.txt")
local file = assert(io.open(name, "wb"))
assert(file:write("abc\0def\n"))
assert(file:seek("cur") == 8)
assert(file:close())
local file = assert(io.open(name, "rb"))
assert(file:read("*a") == "abc\0def\n")
file:close()
local ok, msg = io.open(T.."/none")
assert(not ok and msg:find("none"))
local info = assert(win.GetFileInfo(name))
assert(info.FileSize == 8 and info.FileName == "файл 😀.txt" and not info.FileAttributes:find("d"))
assert(win.CopyFile(name, name.."2"))
assert(not win.CopyFile(name, name.."2", true))
assert(not win.MoveFile(name.."2", name))
assert(win.MoveFile(name.."2", name, "r"))
assert(not win.GetFileAttr(name.."2"))
local ok, msg = win.DeleteFile(name.."2")
assert(not ok and type(msg) == "string")

-- Time
local time = assert(win.GetFileTimes(name)).LastWriteTime - bit64.new("36000000000")
assert(win.SetFileTimes(name, { LastWriteTime=time }))
assert(win.GetFileTimes(name).LastWriteTime == time)
assert(win.SetFileTimes(name, { CreationTime=time }) == false)
local st = win.FileTimeToSystemTime(win.SystemTimeToFileTime { wYear=2024, wMonth=2, wDay=29, wHour=23, wMinute=59, wSecond=58 })
assert(st.wYear==2024 and st.wMonth==2 and st.wDay==29 and st.wHour==23 and st.wSecond==58 and st.wDayOfWeek==4)

assert(win.DeleteFile(name))
assert(win.RemoveDir(dir))

-- Environment
local long = ("ż"):rep(1000)
assert(win.SetEnv("LUAMACRO_TEST", long))
assert(win.GetEnv("LUAMACRO_TEST") == long)
assert(win.GetEnvironmentStrings().LUAMACRO_TEST == long)
assert(win.SetEnv("LUAMACRO_TEST"))
assert(win.GetEnv("LUAMACRO_TEST") == nil)

-- Strings
local wide = win.Utf8ToUtf16("ż😀x")
assert(win.lenW(wide) == 3)
assert(win.Utf16ToUtf8(win.subW(wide, 2, 2)) == "😀")
assert(win.Utf16ToUtf8(wide) == "ż😀x")
assert(win.WideCharToMultiByte(wide, 65001) == "ż😀x")
assert(not win.WideCharToMultiByte(wide, 1252))
assert(("ŻÓŁĆ"):lower() == "żółć" and ("żółć"):len() == 4)
assert(("%-4s|%q"):format("żó", 'a"b') == 'żó  |"a\\"b"')
assert(win.Utf8ToUtf16("a"):len() > 0 and ("\255"):utf8valid() == false)
assert(win.CompareString("a", "b") == -1 and win.CompareString("A", "a", nil, "c") == 0)
assert(win.Uuid("4EBBEFC8-2084-4B7F-94C0-692CE136894D") == far.PluginStartupInfo().PluginGuid)
assert(win.Uuid(far.PluginStartupInfo().PluginGuid):upper() == "4EBBEFC8-2084-4B7F-94C0-692CE136894D")
assert(#win.Uuid() == 16 and win.Uuid() ~= win.Uuid())

-- 64 bits
assert(tostring(bit64.new("9223372036854775807")) == "0x7FFFFFFFFFFFFFFF")
assert(bit64.band(0xFF, 0x0F) == 0x0F)

-- LPeg
local lpeg = require "lpeg"
assert(lpeg.match(lpeg.C(lpeg.R("az")^1), "abc1") == "abc")

-- Only what really works is available
assert(win.GetRegKey == nil and win.ShellExecute == nil and win.IsWinVersion("W10") == false)
return "ok")", { Path.c_str() });
	CHECK(Result.string(0) == L"ok");
	CHECK_SILENT();

	// A name that is not valid UTF-8
	if (host::write_file(Root + "/raw\xff.lua", "return 'raw'"))
	{
		const auto Raw = execute(LR"(
			local T, name = ...
			assert(win.GetFileInfo(T.."/"..name).FileName == name)
			return dofile(T.."/"..name))", { Path.c_str(), L"raw\xDCFF.lua" });
		CHECK(Raw.string(0) == L"raw");
		CHECK_SILENT();
	}
}

static void test_timer()
{
	CHECK(execute(LR"(
		_G.Ticks = 0
		_G.Timer = far.Timer(2, function(timer, step)
			_G.Ticks = Ticks + step
			if Ticks == 30 then timer:Close() end
		end, 10)
		return Timer.Interval)").number(0) == 2);

	const auto Ticks = []{ return execute(L"return Ticks").number(0); };
	const auto End = std::chrono::steady_clock::now() + std::chrono::seconds(10);
	while (Ticks() < 30 && std::chrono::steady_clock::now() < End)
	{
		process_synchro();
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	CHECK(Ticks() == 30);

	// No more events
	while (process_synchro());
	std::this_thread::sleep_for(std::chrono::milliseconds(20));
	CHECK(!process_synchro());
	CHECK(Ticks() == 30);
	CHECK(execute(L"return Timer.Closed").number(0) == 1);

	// This one is still active at exit
	CHECK(execute(L"_G.Timer2 = far.Timer(1000, function() end)").Handled);
	CHECK_SILENT();
}

// The functions that the test does not provide: a clear message instead of a jump to nowhere
template<typename type, size_t Index>
static void missing_function()
{
	std::fprintf(stderr, "%s: pointer #%zu is called, but it is not implemented in the test\n",
		std::is_same_v<type, PluginStartupInfo>? "PluginStartupInfo" : "FarStandardFunctions", Index);
	std::_Exit(1);
}

template<typename type>
static void fill_missing(type& Api)
{
	using pointer = void(*)();
	[&]<size_t... I>(std::index_sequence<I...>)
	{
		const pointer Functions[]{ missing_function<type, I>... };
		const auto Slots = reinterpret_cast<char*>(&Api);
		for (size_t i = 1; i != sizeof...(I); ++i) // 0 is StructSize
		{
			pointer Slot;
			std::memcpy(&Slot, Slots + i * sizeof(Slot), sizeof(Slot));
			if (!Slot)
				std::memcpy(Slots + i * sizeof(Slot), &Functions[i], sizeof(Slot));
		}
	}(std::make_index_sequence<sizeof(type) / sizeof(pointer)>{});
}

int main(int, char** Argv)
{
	setlocale(LC_ALL, "C.UTF-8");

	const host::temp_directory Temp(Argv[2]);
	const auto Macros = Temp.Path + "/Macros";
	setenv("FARPROFILE", Temp.Path.c_str(), 1);
	setenv("FARLANG", "English", 1);
	unsetenv("LUA_PATH");
	unsetenv("LUA_CPATH");
	unsetenv("LUA_INIT");

	{
		const host::plugin Library(Argv[1]);
		Plugin = &Library;

		GlobalInfo Global{ sizeof(Global) };
		PLUGIN_FUNCTION(Library, GetGlobalInfoW)(&Global);
		CHECK(Global.Guid == MainGuid);

		FarStandardFunctions Functions{ sizeof(Functions) };
		Functions.LStricmp = [](const wchar_t* Str1, const wchar_t* Str2) -> int { return wcscasecmp_l(Str1, Str2, host::ctype()); };
		Functions.ConvertPath = [](CONVERTPATHMODES, const wchar_t* Src, wchar_t* Dest, size_t Size)
		{
			return host::copy_string(posix::from_native(fs::absolute(posix::to_native(Src)).native()), Dest, Size);
		};
		Functions.FarRecursiveSearch = recursive_search;

		const MacroPrivateInfo Private{ sizeof(Private), call_far };
		const auto ModuleName = posix::from_native(fs::canonical(Argv[1]).native());

		PluginStartupInfo Info{ sizeof(Info) };
		Info.ModuleName = ModuleName.c_str();
		Info.FSF = &Functions;
		Info.Private = &Private;
		Info.GetMsg = host::get_msg;
		Info.Message = message;
		Info.SettingsControl = host::settings_control;
		Info.MacroControl = macro_control;
		Info.Text = [](intptr_t, intptr_t, const FarColor*, const wchar_t*){};
		Info.PanelControl = [](HANDLE, FILE_CONTROL_COMMANDS Command, intptr_t, void*) -> intptr_t
		{
			CHECK(Command == FCTL_CHECKPANELSEXIST);
			return TRUE;
		};
		Info.AdvControl = [](const UUID* Id, ADVANCED_CONTROL_COMMANDS Command, intptr_t, void* Param) -> intptr_t
		{
			if (Command == ACTL_SYNCHRO)
			{
				const std::scoped_lock Lock(SynchroLock);
				SynchroQueue.emplace_back(Param);
				return TRUE;
			}
			CHECK(*Id == MainGuid && Command == ACTL_GETFARRECT);
			return FALSE;
		};

		// Hot keys of the menus are not used here
		Functions.FarNameToInputRecord = [](const wchar_t*, INPUT_RECORD*) -> BOOL { return FALSE; };
		// Same as the messages, always cancelled
		Info.Menu = [](const UUID*, const UUID*, intptr_t, intptr_t, intptr_t, FARMENUFLAGS, const wchar_t*, const wchar_t*, const wchar_t*,
			const FarKey*, intptr_t*, const FarMenuItem* Items, size_t Count) -> intptr_t
		{
			auto& Text = Messages.emplace_back();
			for (size_t i = 0; i != Count; ++i)
				Text.append(Items[i].Text).append(L"\n");
			return -1;
		};
		fill_missing(Functions);
		fill_missing(Info);
		PLUGIN_FUNCTION(Library, SetStartupInfoW)(&Info);
		CHECK_SILENT();

		write_scripts(Macros);
		CHECK(load());
		CHECK_SILENT();
		CHECK(fs::is_directory(Macros + "/lib64"));

		test_metadata();
		test_scripts();
		test_command_line(Temp.Path);
		test_errors();
		test_input_record();
		test_library(Temp.Path);
		test_recording(Macros);
		test_bad_scripts(Macros);
		test_timer();

		// ExitFAR handlers: "true" on each reload
		CHECK(execute(L"return Exits").string(0).starts_with(L"true "));
		host::write_file(Macros + "/scripts/exit.lua",
			"Event { group='ExitFAR'; action=function(Reload) if not Reload then assert(io.open([[" + Temp.Path + "/exit]], 'w')):close() end end }\n");
		CHECK(load());
		const ExitInfo Exit{ sizeof(Exit) };
		PLUGIN_FUNCTION(Library, ExitFARW)(&Exit);
		CHECK(fs::exists(Temp.Path + "/exit"));
		CHECK_SILENT();
	}

	return host::Failures? 1 : 0;
}
