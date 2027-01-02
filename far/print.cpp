/*
print.cpp

Печать (Alt-F5)
*/
/*
Copyright © 1996 Eugene Roshal
Copyright © 2000 Far Group
All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions
are met:
1. Redistributions of source code must retain the above copyright
   notice, this list of conditions and the following disclaimer.
2. Redistributions in binary form must reproduce the above copyright
   notice, this list of conditions and the following disclaimer in the
   documentation and/or other materials provided with the distribution.
3. The name of the authors may not be used to endorse or promote products
   derived from this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS OR
IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY DIRECT, INDIRECT,
INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT
NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF
THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
*/

// BUGBUG
#include "platform.headers.hpp"

// Self:
#include "print.hpp"

// Internal:
#include "panel.hpp"
#include "vmenu.hpp"
#include "vmenu2.hpp"
#include "filelist.hpp"
#include "savescr.hpp"
#include "ctrlobj.hpp"
#include "interf.hpp"
#include "message.hpp"
#include "delete.hpp"
#include "mix.hpp"
#include "lang.hpp"
#include "plugins.hpp"
#include "strmix.hpp"
#include "global.hpp"
#include "log.hpp"
#include "stddlg.hpp"
#include "datetime.hpp"
#include "exception.hpp"

// Platform:
#include "platform.hpp"
#include "platform.fs.hpp"

// Common:
#include "common/io.hpp"
#include "common/scope_exit.hpp"

// External:
#ifdef __APPLE__
#include <crt_externs.h>
#endif
#include "format.hpp"
#ifndef _WIN32
#include "cvtname.hpp"
#include <fcntl.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

//----------------------------------------------------------------------------

#ifdef _WIN32
static void AddToPrintersMenu(VMenu2 *PrinterList, std::span<PRINTER_INFO_4 const> const Printers)
{
	string strDefaultPrinter;
	// BUGBUG check result
	if (!os::GetDefaultPrinter(strDefaultPrinter))
	{
		LOGWARNING(L"GetDefaultPrinter(): {}"sv, os::last_error());
	}

	bool bDefaultPrinterFound = false;

	for (const auto& printer: Printers)
	{
		menu_item_ex Item{ printer.pPrinterName };

		if (!bDefaultPrinterFound && printer.pPrinterName == strDefaultPrinter)
		{
			bDefaultPrinterFound = true;
			Item.set_check(true);
			Item.set_select(true);
		}
		Item.ComplexUserData = Item.get_name();
		PrinterList->AddItem(Item);
	}

	if (!bDefaultPrinterFound)
		PrinterList->SetSelectPos(0, 1);
}

#else

static bool run_print_command(char* const* Args, int Input, std::string* Output)
{
	posix_spawn_file_actions_t Actions;
	if (const auto Error = posix_spawn_file_actions_init(&Actions))
	{
		errno = Error;
		return false;
	}
	SCOPE_EXIT{ posix_spawn_file_actions_destroy(&Actions); };

	int Pipe[2]{ -1, -1 };
#ifdef __APPLE__
	if (Output && pipe(Pipe))
#else
	if (Output && pipe2(Pipe, O_CLOEXEC))
#endif
		return false;

	os::fs::detail::file_descriptor Read(Pipe[0]), Write(Pipe[1]);
#ifdef __APPLE__
	if (Output)
	{
		for (const auto i: Pipe)
		{
			if (fcntl(i, F_SETFD, FD_CLOEXEC) < 0)
			{
				const auto Error = errno;
				Read.close();
				Write.close();
				errno = Error;
				return false;
			}
		}
	}
#endif
	const auto Redirect = [&](int Destination, int Source)
	{
		return Source == -1?
			posix_spawn_file_actions_addopen(&Actions, Destination, "/dev/null", Destination == STDIN_FILENO? O_RDONLY : O_WRONLY, 0) :
			posix_spawn_file_actions_adddup2(&Actions, Source, Destination);
	};

	for (const auto& [Destination, Source]: { std::pair{ STDIN_FILENO, Input }, std::pair{ STDOUT_FILENO, Pipe[1] }, std::pair{ STDERR_FILENO, -1 } })
	{
		if (const auto Error = Redirect(Destination, Source))
		{
			errno = Error;
			return false;
		}
	}


#ifndef __APPLE__
	if (const auto Error = posix_spawn_file_actions_addclosefrom_np(&Actions, 3))
	{
		errno = Error;
		return false;
	}

#endif
	posix_spawnattr_t Attributes;
	if (const auto Error = posix_spawnattr_init(&Attributes))
	{
		errno = Error;
		return false;
	}
	SCOPE_EXIT{ posix_spawnattr_destroy(&Attributes); };
#ifdef __APPLE__
	if (const auto Error = posix_spawnattr_setflags(&Attributes, POSIX_SPAWN_CLOEXEC_DEFAULT))
	{
		errno = Error;
		return false;
	}
	const auto Environment = *_NSGetEnviron();
#else
	const auto Environment = environ;
#endif
	pid_t Child;
	if (const auto Error = posix_spawnp(&Child, Args[0], &Actions, &Attributes, Args, Environment))
	{
		errno = Error;
		return false;
	}
	Write.close();

	int Status{};
	const auto Wait = [&]
	{
		Read.close();
		int Result;
		do
			Result = waitpid(Child, &Status, 0);
		while (Result < 0 && errno == EINTR);

		return Result == Child;
	};
	SCOPE_FAIL{ Wait(); };

	int ReadError{};
	if (Output)
	{
		char Buffer[4096];
		for (;;)
		{
			const auto Size = read(Read.native_handle(), Buffer, sizeof(Buffer));
			if (!Size)
				break;
			if (Size < 0)
			{
				if (errno == EINTR)
					continue;
				ReadError = errno;
				break;
			}
			if (Output->size() + static_cast<size_t>(Size) > 1024 * 1024)
			{
				ReadError = EOVERFLOW;
				break;
			}
			Output->append(Buffer, static_cast<size_t>(Size));
		}
	}

	if (!Wait())
		return false;

	if (ReadError || !WIFEXITED(Status) || WEXITSTATUS(Status))
	{
		errno = ReadError? ReadError : EIO;
		return false;
	}
	return true;
}

static std::vector<string> parse_printers(std::string_view Output)
{
	std::vector<string> Result;
	while (!Output.empty())
	{
		const auto End = Output.find('\n');
		auto Name = Output.substr(0, End);
		if (Name.ends_with('\r'))
			Name.remove_suffix(1);

		if (!Name.empty() && !Name.starts_with('-') && !Name.contains('/') &&
			std::ranges::none_of(Name, [](unsigned char Char){ return Char <= 32 || Char == 127; }))
		{
			const auto Value = os::fs::from_native(Name);
			if (!std::ranges::contains(Result, Value))
				Result.emplace_back(Value);
		}

		if (End == Output.npos)
			break;
		Output.remove_prefix(End + 1);
	}
	return Result;
}

static void AddToPrintersMenu(VMenu2* PrinterList, std::span<const string> Printers)
{
	char Command[] = "lpstat", Option[] = "-d";
	char* Args[]{ Command, Option, nullptr };
	std::string Output;
	string Default;
	if (run_print_command(Args, -1, &Output))
	{
		if (const auto Pos = Output.find(": "); Pos != Output.npos)
		{
			const auto Names = parse_printers(std::string_view(Output).substr(Pos + 2));
			if (!Names.empty())
				Default = Names.front();
		}
	}

	for (const auto& Printer: Printers)
	{
		menu_item_ex Item{ Printer };
		Item.set_check(Printer == Default);
		Item.set_select(Printer == Default);
		Item.ComplexUserData = Printer;
		PrinterList->AddItem(Item);
	}
	if (!std::ranges::contains(Printers, Default))
		PrinterList->SetSelectPos(0, 1);
}

static bool print_file(string_view Name, string_view Printer)
{
	const auto Path = os::fs::to_native(ConvertNameToFull(Name));
	os::fs::detail::file_descriptor File(open(Path.c_str(), O_RDONLY | O_CLOEXEC | O_NOCTTY | O_NONBLOCK));
	if (!File)
		return false;

	struct stat Status;
	if (fstat(File.native_handle(), &Status))
		return false;

	if (!S_ISREG(Status.st_mode))
	{
		errno = EINVAL;
		return false;
	}

	auto Destination = os::fs::to_native(Printer);
	char Command[] = "lp", Silent[] = "-s", Option[] = "-d";
	char* Args[]{ Command, Silent, Option, Destination.data(), nullptr };
	return run_print_command(Args, File.native_handle(), nullptr);
}
#endif

void PrintFiles(FileList* SrcPanel)
{
	try
	{
		const auto SelCount = SrcPanel->GetSelCount();
		if (!SelCount)
			return;

		const auto Enumerator = SrcPanel->enum_selected();
		const auto DirsCount = std::ranges::fold_left(Enumerator, 0uz, [](size_t Count, const os::fs::find_data& i)
		{
			return Count + os::fs::is_directory(i);
		});

		if (DirsCount == SelCount)
			return;

#ifdef _WIN32
#define PRINTER_INFO_LEVEL 4
#define PRINTER_INFO(n) CONCATENATE(PRINTER_INFO_, n)

		block_ptr<PRINTER_INFO(PRINTER_INFO_LEVEL), os::default_buffer_size> pi(os::default_buffer_size);

		DWORD Needed = 0, PrintersCount = 0;

		while (!EnumPrinters(
			PRINTER_ENUM_LOCAL | PRINTER_ENUM_CONNECTIONS,
			nullptr,
			PRINTER_INFO_LEVEL,
			std::bit_cast<BYTE*>(pi.data()),
			static_cast<DWORD>(pi.size()),
			&Needed,
			&PrintersCount
		))
		{
			if (Needed > pi.size())
			{
				pi.reset(Needed);
				continue;
			}

			throw far_exception(msg(lng::MCannotEnumeratePrinters));
		}

		if (!PrintersCount)
			return;

#else
		char Command[] = "lpstat", Option[] = "-e";
		char* Args[]{ Command, Option, nullptr };
		std::string Output;
		if (!run_print_command(Args, -1, &Output))
			throw far_exception(msg(lng::MCannotEnumeratePrinters));

		const auto Printers = parse_printers(Output);
		if (Printers.empty())
			return;
#endif

		string strPrinterName;

		{
			string strTitle;
			if (SelCount == 1)
			{
				os::fs::find_data Data;
				if (!SrcPanel->get_first_selected(Data))
					return;

				strTitle = far::vformat(msg(lng::MPrintTo), quote_unconditional(truncate_left(Data.FileName, 50)));
			}
			else
			{
				strTitle = far::vformat(msg(lng::MPrintFilesTo), SelCount - DirsCount);
			}

			const auto PrinterList = VMenu2::create(strTitle, {}, ScrY - 4);
			PrinterList->SetMenuFlags(VMENU_WRAPMODE | VMENU_SHOWAMPERSAND);
			PrinterList->SetPosition({ -1, -1, 0, 0 });
#ifdef _WIN32
			AddToPrintersMenu(PrinterList.get(), { pi.data(), PrintersCount });
#else
			AddToPrintersMenu(PrinterList.get(), Printers);
#endif

			if (PrinterList->Run() < 0)
				return;

			strPrinterName = *PrinterList->GetComplexUserDataPtr<string>();
		}

#ifdef _WIN32
		os::printer_handle Printer;

		if (!OpenPrinter(UNSAFE_CSTR(strPrinterName), std::out_ptr(Printer), nullptr))
			throw far_exception(msg(lng::MCannotOpenPrinter));

#endif
		SCOPED_ACTION(SaveScreen);

		single_progress const Progress(msg(lng::MPrintTitle), {}, 0);
		time_check const TimeCheck;

		HideCursor();

		const auto hPlugin = SrcPanel->GetPluginHandle();

		const auto UseInternalCommand = [&]
		{
			OpenPanelInfo Info;
			Global->CtrlObject->Plugins->GetOpenPanelInfo(hPlugin, &Info);
			return PluginManager::UseInternalCommand(hPlugin, PLUGIN_FARGETFILE, Info);
		};

		const auto PluginMode = SrcPanel->GetMode() == panel_mode::PLUGIN_PANEL && !UseInternalCommand();

		size_t PrintIndex{};

		for (const auto& i: SrcPanel->enum_selected())
		{
			if (i.Attributes & FILE_ATTRIBUTE_DIRECTORY)
				continue;

			if (TimeCheck)
			{
				if (CheckForEscAndConfirmAbort())
					break;

				Progress.update(far::vformat(msg(lng::MPrintingFile), i.FileName));
				Progress.update(ToPercent(PrintIndex, SelCount - DirsCount));
			}

			++PrintIndex;

			delayed_deleter Deleter(true);

			string FileName;

			if (PluginMode)
			{
				const auto strTempDir = MakeTemp();
				if (!os::fs::create_directory(strTempDir))
					throw far_exception(L"create_directory error"sv);

				const auto ListItem = SrcPanel->GetLastSelectedItem();
				if (!ListItem)
					throw far_exception(L"GetLastSelectedItem error"sv);

				PluginPanelItemHolderHeap PanelItem;
				SrcPanel->FileListToPluginItem(*ListItem, PanelItem);

				if (!Global->CtrlObject->Plugins->GetFile(hPlugin, &PanelItem.Item, strTempDir, FileName, OPM_SILENT))
				{
					// BUGBUG check result
					if (!os::fs::remove_directory(strTempDir))
					{
						LOGWARNING(L"remove_directory({}): {}"sv, strTempDir, os::last_error());
					}

					throw far_exception(L"GetFile error"sv);
				}

				Deleter.add(FileName);
			}
			else
			{
				FileName = i.FileName;
			}

			try
			{
#ifdef _WIN32
				const os::fs::file SrcFile(FileName, FILE_READ_DATA, os::fs::file_share_all, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN);
				if (!SrcFile)
					throw far_exception(L"Cannot open the file"sv);

				os::fs::filebuf StreamBuffer(SrcFile, std::ios::in);
				std::istream Stream(&StreamBuffer);
				Stream.exceptions(Stream.badbit | Stream.failbit);

				DOC_INFO_1 di1{ UNSAFE_CSTR(FileName) };

				if (!StartDocPrinter(Printer.native_handle(), 1, std::bit_cast<BYTE*>(&di1)))
					throw far_exception(L"StartDocPrinter error"sv);

				SCOPE_EXIT{ EndDocPrinter(Printer.native_handle()); };

				for (;;)
				{
					std::byte Buffer[8192];
					const auto Read = io::read(Stream, Buffer);
					if (!Read)
						break;

					DWORD Written;
					if (!WritePrinter(Printer.native_handle(), Buffer, static_cast<DWORD>(Read), &Written))
						throw far_exception(L"WritePrinter error"sv);
				}

#else
				if (!print_file(FileName, strPrinterName))
					throw far_exception(msg(lng::MCannotPrint));
#endif
				SrcPanel->ClearLastGetSelection();
			}
			catch (std::exception const& e)
			{
				if (Message(MSG_WARNING, e,
					msg(lng::MPrintTitle),
					{
						msg(lng::MCannotPrint),
						i.FileName
					},
					{ lng::MSkip, lng::MCancel }) != message_result::first_button)
					break;
			}
		}
	}
	catch (std::exception const& e)
	{
		Message(MSG_WARNING, e,
			msg(lng::MPrintTitle),
			{},
			{ lng::MOk });
	}

	SrcPanel->Redraw();
}

#if defined(ENABLE_TESTS) && !defined(_WIN32)
#include "testing.hpp"

TEST_CASE("print.posix.printers")
{
	const auto Names = parse_printers("laser\nphoto\r\nlaser\n\n-bad\ninvalid name\nbad/queue\nlast"sv);
	REQUIRE(Names == std::vector<string>{ L"laser", L"photo", L"last" });
	REQUIRE(parse_printers({}).empty());
	REQUIRE(parse_printers("invalid\0name\n"sv).empty());
}
#endif
