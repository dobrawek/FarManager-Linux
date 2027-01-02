#include <plugin.hpp>
#include <PluginSettings.hpp>
#include <DlgBuilder.hpp>
#include "Lang.hpp"
#include "version.hpp"
#include <string>
#ifdef _WIN32
#include <rpc.h>
#else
#include <climits>
#include <cstdio>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <posix/native_name.hpp>
#endif

#include "guid.hpp"
#include <initguid.h>
#include "guid.hpp"


wchar_t *GetEditorFileName();
const wchar_t *FindTopic(bool ForwardDirect=false, bool RestorePos=true);
BOOL IsHlf();
void RestorePosition(EditorInfo *ei);
bool ShowHelp(const wchar_t *fullfilename,const wchar_t *topic, bool CmdLine=false, bool ShowError=true);
const wchar_t *GetMsg(int MsgId);
bool ShowCurrentHelpTopic();
static void ShowHelpFromTempFile();
void GetPluginConfig();
static bool inputrecord_compare(const INPUT_RECORD &r1,const INPUT_RECORD &r2);
static bool FindPluginHelp(const wchar_t* Name,std::wstring& DestPath);

static struct Options
{
	int ProcessEditorInput;
	int CheckMaskFile;
	wchar_t MaskFile[MAX_PATH];
	wchar_t AssignKeyName[64];
	INPUT_RECORD RecKey;
	int Style;
} Opt;

static PluginStartupInfo PsInfo;
static FarStandardFunctions FSF;

static INPUT_RECORD _DefKey={KEY_EVENT,{{TRUE,1,VK_F1,0x3B,{0},0}}};


// Receive(Buffer, Size) must return the size of the whole string including the terminating null,
// even if it does not fit, as FSF.GetCurrentDirectory and FSF.ConvertPath do. 0 is an error.
// The result is empty on any failure.
template<typename receiver>
static std::wstring ReceiveString(const receiver& Receive)
{
	std::wstring Buffer(MAX_PATH,L'\0');

	// The string can change between the calls, so the size is only known to be right if the string fits
	for (int Attempt=0; Attempt != 10; ++Attempt)
	{
		const size_t Size=Receive(&Buffer[0],Buffer.size());

		if (Size <= 1)
			break;

		if (Size <= Buffer.size())
		{
			Buffer.resize(Size-1);
			return Buffer;
		}

		Buffer.assign(Size,L'\0');
	}

	return {};
}

static std::wstring GetCurrentDir()
{
	return ReceiveString([](wchar_t* Buffer,size_t Size){ return FSF.GetCurrentDirectory(Size,Buffer); });
}

#ifdef _WIN32
#define CMD_BUFFER_SIZE 1024
#define PATH_BUFFER_SIZE MAX_PATH
#define PATH_SEPARATOR L"\\"

static bool FileExists(const wchar_t* Name)
{
	return GetFileAttributes(Name) != INVALID_FILE_ATTRIBUTES;
}

static bool StrToGuid(const wchar_t* Value,GUID* Guid)
{
	return UuidFromString(reinterpret_cast<unsigned short*>(const_cast<wchar_t*>(Value)), Guid) == RPC_S_OK;
}

static bool IsSeparator(wchar_t Ch)
{
	return Ch == L'\\' || Ch == L'/';
}

static std::wstring ExpandVariables(const wchar_t* Str)
{
	return ReceiveString([&](wchar_t* Buffer,size_t Size) -> size_t { return ExpandEnvironmentStrings(Str,Buffer,(DWORD)Size); });
}

static std::wstring GetFullName(const wchar_t* Name)
{
	return ReceiveString([&](wchar_t* Buffer,size_t Size) -> size_t
	{
		// The terminating null is included only if the buffer is too small
		const size_t Result=GetFullPathName(Name,(DWORD)Size,Buffer,nullptr);
		return Result && Result < Size? Result+1 : Result;
	});
}
#else
// PATH_MAX is in bytes, so it is always enough for a valid path in characters
#define CMD_BUFFER_SIZE PATH_MAX
#define PATH_BUFFER_SIZE PATH_MAX
#define PATH_SEPARATOR L"/"

static bool IsSeparator(wchar_t Ch)
{
	return Ch == L'/';
}

static bool FileExists(const wchar_t* Name)
{
	struct stat Status;
	return stat(posix::to_native(Name).c_str(), &Status) == 0;
}

// 00000000-0000-0000-0000-000000000000. As in Windows, no string is the nil GUID.
static bool StrToGuid(const wchar_t* Value,GUID* Guid)
{
	BYTE Bytes[16]{};

	if (Value)
	{
		if (lstrlen(Value) != 36)
			return false;

		for (size_t i=0, Digits=0; i != 36; i++)
		{
			const auto Ch=Value[i];

			if (i == 8 || i == 13 || i == 18 || i == 23)
			{
				if (Ch != L'-')
					return false;
				continue;
			}

			const int Digit=
				Ch >= L'0' && Ch <= L'9'? Ch-L'0' :
				Ch >= L'a' && Ch <= L'f'? Ch-L'a'+10 :
				Ch >= L'A' && Ch <= L'F'? Ch-L'A'+10 :
				-1;

			if (Digit < 0)
				return false;

			Bytes[Digits/2]=static_cast<BYTE>(Bytes[Digits/2]<<4 | Digit);
			++Digits;
		}
	}

	Guid->Data1=static_cast<DWORD>(Bytes[0])<<24 | static_cast<DWORD>(Bytes[1])<<16 | static_cast<DWORD>(Bytes[2])<<8 | Bytes[3];
	Guid->Data2=static_cast<WORD>(Bytes[4]<<8 | Bytes[5]);
	Guid->Data3=static_cast<WORD>(Bytes[6]<<8 | Bytes[7]);
	memcpy(Guid->Data4, Bytes+8, sizeof(Guid->Data4));
	return true;
}

// %NAME%, the same syntax as in Far itself. Unknown names are left as is.
static std::wstring ExpandVariables(const wchar_t* Str)
{
	const std::wstring_view Source=Str;
	std::wstring Result;

	for (size_t Pos=0;;)
	{
		const auto Begin=Source.find(L'%', Pos);
		const auto End=Begin == Source.npos? Source.npos : Source.find(L'%', Begin+1);

		if (End == Source.npos)
		{
			Result+=Source.substr(Pos);
			return Result;
		}

		Result+=Source.substr(Pos, Begin-Pos);

		const auto Name=posix::to_native(Source.substr(Begin+1, End-Begin-1));
		if (const auto Value=Name.empty()? nullptr : getenv(Name.c_str()))
		{
			Result+=posix::from_native(Value);
			Pos=End+1;
		}
		else
		{
			Result+=Source.substr(Begin, End-Begin);
			Pos=End;
		}
	}
}

// The current directory of Far is not necessarily the one of the process, so only Far can do this
static std::wstring GetFullName(const wchar_t* Name)
{
	// Far would append the name to nothing
	if (!IsSeparator(*Name) && GetCurrentDir().empty())
		return {};

	return ReceiveString([&](wchar_t* Buffer,size_t Size){ return FSF.ConvertPath(CPM_FULL,Name,Buffer,Size); });
}
#endif

// An unknown directory gives an empty path, not a path in the root or in the current directory
static std::wstring JoinPath(std::wstring Directory,const wchar_t* Name)
{
	if (Directory.empty())
		return {};

	if (!IsSeparator(Directory.back()))
		Directory+=PATH_SEPARATOR;

	return Directory+=Name;
}

static bool CheckExtension(const wchar_t *ptrName)
{
	return !(Opt.CheckMaskFile && *Opt.MaskFile) || FSF.ProcessName(Opt.MaskFile, const_cast<wchar_t*>(ptrName), 0, PN_CMPNAMELIST | PN_SKIPPATH);
}

bool ShowHelp(const wchar_t *fullfilename,const wchar_t *topic, bool CmdLine, bool ShowError)
{
	if (fullfilename && (CmdLine || CheckExtension(fullfilename)))
	{
		const wchar_t *Topic=topic;

		if (!Topic)
			Topic=GetMsg(MDefaultTopic);

		return PsInfo.ShowHelp(fullfilename,Topic,FHELP_CUSTOMFILE|(ShowError?0:FHELP_NOSHOWERROR))?true:false;
	}

	return false;
}

const wchar_t *GetMsg(int MsgId)
{
	return PsInfo.GetMsg(&MainGuid,MsgId);
}

void WINAPI GetGlobalInfoW(GlobalInfo *Info)
{
	Info->StructSize=sizeof(GlobalInfo);
	Info->MinFarVersion=FARMANAGERVERSION;
	Info->Version=PLUGIN_VERSION;
	Info->Guid=MainGuid;
	Info->Title=PLUGIN_NAME;
	Info->Description=PLUGIN_DESC;
	Info->Author=PLUGIN_AUTHOR;
}

void WINAPI SetStartupInfoW(const PluginStartupInfo *Info)
{
	PsInfo=*Info;
	FSF=*PsInfo.FSF;
	PsInfo.FSF=&FSF;

	GetPluginConfig();
}

HANDLE WINAPI OpenW(const OpenInfo *Info)
{
	if (Info->OpenFrom == OPEN_EDITOR || Info->OpenFrom==OPEN_FROMMACRO)
	{
		HANDLE MacroResult=nullptr;
		// в редакторе проверяем файл на принадлежность к системе помощи Far Manager
		if (IsHlf())
		{
			if (ShowCurrentHelpTopic())
				MacroResult=INVALID_HANDLE_VALUE;
		}
		else if (Info->OpenFrom!=OPEN_FROMMACRO)
		{
			const wchar_t *Items[] = { GetMsg(MTitle), GetMsg(MNotAnHLF), GetMsg(MOk) };
			PsInfo.Message(&MainGuid, nullptr, 0, {}, Items, ARRAYSIZE(Items), 1);
		}

		return (Info->OpenFrom==OPEN_FROMMACRO)?MacroResult:nullptr;
	}

	if (Info->OpenFrom==OPEN_COMMANDLINE)
	{
#ifdef __APPLE__
		// Help topics are not filesystem paths and can exceed macOS PATH_MAX.
		std::wstring CommandLine(((OpenCommandLineInfo*)Info->Data)->CommandLine);
		auto* cmdbuf = CommandLine.data();
		wchar_t *ptrTopic, *ptrName;
#else
		static wchar_t cmdbuf[CMD_BUFFER_SIZE], *ptrTopic, *ptrName;

		// разбор "параметров ком.строки"
		lstrcpyn(cmdbuf,((OpenCommandLineInfo*)Info->Data)->CommandLine,ARRAYSIZE(cmdbuf));
#endif

		if (cmdbuf[0])
		{
			FSF.Trim(cmdbuf);
			ptrName=ptrTopic=cmdbuf;

			if (*cmdbuf==L'\"')
			{
				ptrName++;
				ptrTopic++;

				while (*ptrTopic!=L'\"' && *ptrTopic)
					ptrTopic++;
			}
			else
			{
				while (*ptrTopic!=L' ' && *ptrTopic)
					ptrTopic++;
			}

			int hasTopic = (*ptrTopic == L' ');
			*ptrTopic=0;
			if (hasTopic)
			{
				ptrTopic++;
				if (*ptrTopic == L'@')
					ptrTopic++;

				if (lstrlen(ptrTopic))
					FSF.Trim(ptrTopic);
				else
					ptrTopic={};
			}
			else
			{
				if (*ptrName == L'@')
				{
					ptrTopic=ptrName+1;
					FSF.Trim(ptrTopic);
					ptrName={};
				}
				else
					ptrTopic = {};
			}

			// Здесь: ptrName - тмя файла/GUID, ptrTopic - имя темы

			// показ темы помощи по GUID`у
			GUID FindGuid;
			bool guidMode=StrToGuid(ptrName,&FindGuid);
			if (!guidMode && *ptrName == L'{')
			{
				ptrName++;
				wchar_t *ptrNameEnd=ptrName+lstrlen(ptrName)-1;

				if (*ptrNameEnd == L'}')
					*ptrNameEnd=0;
				guidMode=StrToGuid(ptrName,&FindGuid);
			}

			if (guidMode)
				PsInfo.ShowHelp((const wchar_t*)&FindGuid,ptrTopic,FHELP_GUID);

			// по GUID`у не найдено, пробуем имя файла
			if (!guidMode)
			{
				std::wstring FileName;

				// Если имя файла без пути...
				if (FSF.PointToName(ptrName) == ptrName)
				{
					// ...смотрим в текущем каталоге
					FileName=JoinPath(GetCurrentDir(),ptrName);

					// ...в текущем нет...
					if (FileName.empty() || !FileExists(FileName.c_str()))
					{
						// ...смотрим в %FARHOME%
						const wchar_t FarHomeVariable[]=L"%FARHOME%";
						auto FarHome=ExpandVariables(FarHomeVariable);
						// Переменная не определена
						if (FarHome == FarHomeVariable)
							FarHome.clear();

						FileName=JoinPath(FarHome,ptrName);

						// ...в %FARHOME% нет, поищем по путям плагинов.
						if ((FileName.empty() || !FileExists(FileName.c_str())) && !FindPluginHelp(ptrName,FileName))
							FileName=ptrName;
					}
				}
				else
				{
					// ptrName указан с путём.
					FileName=ExpandVariables(ptrName);
				}

				if (!FileName.empty())
					FileName=GetFullName(FileName.c_str());

				if (FileName.empty() || !ShowHelp(FileName.c_str(),ptrTopic,true,(!ptrTopic || !*ptrTopic?false:true)))
				{
					// синтаксис hlf:topic_из_ФАР_хелпа ==> ptrName
					PsInfo.ShowHelp(nullptr,ptrName,FHELP_FARHELP);
				}
			}
		}
		else
		{
			// параметры не указаны, выводим подсказку по использованию плагина.
			PsInfo.ShowHelp(PsInfo.ModuleName,L"cmd",FHELP_SELFHELP);
		}
	}

	return nullptr;
}

void WINAPI GetPluginInfoW(PluginInfo *Info)
{
	Info->StructSize=sizeof(*Info);
	Info->Flags=PF_EDITOR|PF_DISABLEPANELS;

	static const wchar_t *PluginConfigStrings[1];
	PluginConfigStrings[0]=GetMsg(MTitle);
	Info->PluginConfig.Guids=&MenuGuid;
	Info->PluginConfig.Strings=PluginConfigStrings;
	Info->PluginConfig.Count=ARRAYSIZE(PluginConfigStrings);

	if (!Opt.ProcessEditorInput)
	{
		static const wchar_t *PluginMenuStrings[1];
		PluginMenuStrings[0]=GetMsg(MShowHelpTopic);
		Info->PluginMenu.Guids=&MenuGuid;
		Info->PluginMenu.Strings=PluginMenuStrings;
		Info->PluginMenu.Count=ARRAYSIZE(PluginMenuStrings);
	}

	Info->CommandPrefix=L"HLF";
}

intptr_t WINAPI ProcessEditorInputW(const ProcessEditorInputInfo *InputInfo)
{
	BOOL Result=FALSE;

	if (Opt.ProcessEditorInput)
	{
		if (InputInfo->Rec.EventType==KEY_EVENT && InputInfo->Rec.Event.KeyEvent.bKeyDown && inputrecord_compare(InputInfo->Rec,Opt.RecKey))
		{
			EditorInfo ei = { sizeof(EditorInfo) };
			PsInfo.EditorControl(-1,ECTL_GETINFO,0,&ei);
			wchar_t *FileName=GetEditorFileName();

			if (IsHlf() || (Opt.CheckMaskFile && CheckExtension(FileName)))
			{
				if (ShowCurrentHelpTopic())
					Result=TRUE;
			}

			delete[] FileName;
		}
	}

	return Result;
}

wchar_t *GetEditorFileName()
{
	wchar_t *FileName=nullptr;
	size_t FileNameSize=PsInfo.EditorControl(-1,ECTL_GETFILENAME,0,{});

	if (FileNameSize)
	{
		FileName=new wchar_t[FileNameSize];
		PsInfo.EditorControl(-1,ECTL_GETFILENAME,FileNameSize,FileName);
	}

	return FileName;
}

bool ShowCurrentHelpTopic()
{
	bool Result=true;
	wchar_t *FileName=GetEditorFileName();
	EditorInfo ei = { sizeof(EditorInfo) };
	PsInfo.EditorControl(-1,ECTL_GETINFO,0,&ei);

	switch (Opt.Style)
	{
		case 1:

			if (!(ei.CurState & ECSTATE_SAVED))
				ShowHelpFromTempFile();
			else
			{
				const wchar_t *Topic=FindTopic(false);
				if (!Topic)
					Topic=FindTopic(true);
				if (Topic && *Topic)
					ShowHelp(FileName,Topic,false);
				else
					Result=false;
			}

			break;
		case 2:

			if (!(ei.CurState & ECSTATE_SAVED))
				PsInfo.EditorControl(-1,ECTL_SAVEFILE, 0, {});
			[[fallthrough]];
		default:
			ShowHelp(FileName,FindTopic(),false);
			break;
	}

	delete[] FileName;

	return Result;
}

static void ShowHelpFromTempFile()
{
	EditorSaveFile esf={sizeof(EditorSaveFile)};
	wchar_t fname[PATH_BUFFER_SIZE];
	esf.FileName = fname;

	// The size of the whole name is returned even if it does not fit
	const size_t TempSize=FSF.MkTemp(fname, ARRAYSIZE(fname)-4,L"HLF");

	if (TempSize>1 && TempSize<=ARRAYSIZE(fname)-4)
	{
		lstrcat(fname,L".hlf");
		/*
		  esf.FileEOL={};
		  PsInfo.EditorControl(ECTL_SAVEFILE, &esf);
		  ShowHelp(esf.FileName, FindTopic());
		  DeleteFile(esf.FileName);
		*/
		EditorGetString egs={sizeof(EditorGetString)};
		EditorInfo ei={sizeof(EditorInfo)};
#ifdef _WIN32
		DWORD Count;

		HANDLE Handle=CreateFile(esf.FileName, GENERIC_WRITE, FILE_SHARE_READ,
		                         {}, CREATE_NEW, 0, {});

		if (Handle != INVALID_HANDLE_VALUE)
		{
			PsInfo.EditorControl(-1,ECTL_GETINFO,0,&ei);
			#define SIGN_UNICODE    0xFEFF
			WORD sign=SIGN_UNICODE;
			WriteFile(Handle, &sign, 2, &Count, {});

			for (egs.StringNumber=0; egs.StringNumber<ei.TotalLines; egs.StringNumber++)
			{
				PsInfo.EditorControl(-1,ECTL_GETSTRING,0,&egs);
				WriteFile(Handle, egs.StringText, (DWORD)(egs.StringLength*sizeof(wchar_t)), &Count, {});
				WriteFile(Handle, L"\r\n", 2*sizeof(wchar_t), &Count, {});
			}

			CloseHandle(Handle);

			ShowHelp(esf.FileName, FindTopic());

			DeleteFile(esf.FileName);
		}
#else
		const auto NativeName=posix::to_native(esf.FileName);
		// It must be a new file, and only the user can read it: this is an unsaved text
		const int Handle=open(NativeName.c_str(), O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC, S_IRUSR|S_IWUSR);

		if (Handle >= 0)
		{
			// wchar_t is not UTF-16 here, so the file is UTF-8 with the signature
			std::string Text;
			posix::append_utf8(Text, 0xFEFF);

			PsInfo.EditorControl(-1,ECTL_GETINFO,0,&ei);

			for (egs.StringNumber=0; egs.StringNumber<ei.TotalLines; egs.StringNumber++)
			{
				PsInfo.EditorControl(-1,ECTL_GETSTRING,0,&egs);

				for (intptr_t i=0; i<egs.StringLength; i++)
				{
					const auto Code=static_cast<uint32_t>(egs.StringText[i]);
					posix::append_utf8(Text, posix::is_code_point(Code)? Code : 0xFFFD);
				}

				Text+='\n';
			}

			bool Written=false;

			if (const auto File=fdopen(Handle, "w"))
			{
				Written=fwrite(Text.data(), 1, Text.size(), File) == Text.size();
				Written=fclose(File) == 0 && Written;
			}
			else
				close(Handle);

			if (Written)
				ShowHelp(esf.FileName, FindTopic());

			unlink(NativeName.c_str());
		}
#endif
	}
}

void RestorePosition(EditorInfo *ei)
{
	EditorSetPosition esp={sizeof(EditorSetPosition)};
	esp.CurLine=ei->CurLine;
	esp.CurPos=ei->CurPos;
	esp.TopScreenLine=ei->TopScreenLine;
	esp.LeftPos=ei->LeftPos;
	esp.CurTabPos=-1;
	esp.Overtype=-1;
	PsInfo.EditorControl(-1,ECTL_SETPOSITION,0,&esp);
}

// это HLF-файл?
// первая строка hlf всегда начинается с ".Language="
BOOL IsHlf()
{
	BOOL ret=FALSE;
	EditorInfo ei={sizeof(EditorInfo)};
	PsInfo.EditorControl(-1,ECTL_GETINFO,0,&ei);
	bool CheckedHlf=true;

	if (Opt.CheckMaskFile)
	{
		wchar_t *FileName=GetEditorFileName();
		if (FileName)
		{
			if (!CheckExtension(FileName))
				CheckedHlf=false;
			delete[] FileName;
		}
	}

	if (CheckedHlf)
	{
		EditorSetPosition esp = { sizeof(EditorSetPosition) };
		EditorGetString egs = { sizeof(EditorGetString) };
		egs.StringNumber=-1;
		intptr_t total=(ei.TotalLines<3)?ei.TotalLines:3;

		if (total>2)
		{
			for (esp.CurLine=0; esp.CurLine<total; esp.CurLine++)
			{
				PsInfo.EditorControl(-1,ECTL_SETPOSITION,0,&esp);
				PsInfo.EditorControl(-1,ECTL_GETSTRING,0,&egs);

				if (!FSF.LStrnicmp(L".Language=",egs.StringText,10))
				{
					// доп.проверка
					if (FindTopic(true,false))
						ret=TRUE;
					break;
				}
			}

			RestorePosition(&ei);
		}
	}

	return ret;
}

// для "этой темы" ищем её имя (от позиции курсора вверх/вниз по файлу)
const wchar_t *FindTopic(bool ForwardDirect, bool RestorePos)
{
	const wchar_t*ret{};
	EditorInfo ei={sizeof(EditorInfo)};
	PsInfo.EditorControl(-1,ECTL_GETINFO,0,&ei);

	EditorSetPosition esp = { sizeof(EditorSetPosition) };
	EditorGetString egs = { sizeof(EditorGetString) };
	egs.StringNumber=-1;

	intptr_t Direct=ForwardDirect?1:-1;

	for (esp.CurLine=ei.CurLine; (ForwardDirect?esp.CurLine<ei.TotalLines:esp.CurLine>=0); esp.CurLine+=Direct)
	{
		PsInfo.EditorControl(-1,ECTL_SETPOSITION,0,&esp);
		PsInfo.EditorControl(-1,ECTL_GETSTRING,0,&egs);
		auto tmp=egs.StringText;

		// "Тема": начинается '@', дальше букво-цифры, не содержит '='
		if (lstrlen(tmp)>1 && *tmp==L'@' && *(tmp+1)!=L'-' && *(tmp+1)!=L'+' && !wcschr(tmp,L'='))
		{
			ret=tmp+1;
			break;
		}
	}

	if (RestorePos)
		RestorePosition(&ei);

	return ret;
}

static bool inputrecord_compare(const INPUT_RECORD &r1,const INPUT_RECORD &r2)
{
	if (r1.EventType == r2.EventType)
	{
		switch(r1.EventType)
		{
			case KEY_EVENT:   // Event contains key event record
				#define RMASK (RIGHT_ALT_PRESSED|LEFT_ALT_PRESSED|RIGHT_CTRL_PRESSED|LEFT_CTRL_PRESSED|SHIFT_PRESSED)

				return r1.Event.KeyEvent.wVirtualKeyCode == r2.Event.KeyEvent.wVirtualKeyCode &&
					(r1.Event.KeyEvent.dwControlKeyState&RMASK) == (r2.Event.KeyEvent.dwControlKeyState&RMASK);

			case MOUSE_EVENT: // Event contains mouse event record
				return r1.Event.MouseEvent.dwButtonState == r2.Event.MouseEvent.dwButtonState &&
					r1.Event.MouseEvent.dwControlKeyState == r2.Event.MouseEvent.dwControlKeyState &&
					r1.Event.MouseEvent.dwEventFlags == r2.Event.MouseEvent.dwEventFlags;
		}

		return false;
	}

	return false;
}


// поиск hlf-файла Name в каталогах плагинов (первый найденный!)
// в DestPath возвращает полный путь к найденному hlf-файлу
static int WINAPI frsuserfunc(const PluginPanelItem *FData,const wchar_t *FullName,void *Param)
{
	*static_cast<std::wstring*>(Param)=FullName;
	return FALSE;
}

static bool FindPluginHelp(const wchar_t* Name,std::wstring& DestPath)
{
	bool Result=false;
	DestPath.clear();

	// 1. Получить количество плагинов в "этом сеансе" Far Manager
	int CountPlugin = (int)PsInfo.PluginsControl(INVALID_HANDLE_VALUE,PCTL_GETPLUGINS,0,{});

	if (CountPlugin > 0)
	{
			HANDLE *hPlugins=new HANDLE[CountPlugin];

			// 2. Получить хэндлы плагинов
			CountPlugin = PsInfo.PluginsControl(INVALID_HANDLE_VALUE, PCTL_GETPLUGINS, CountPlugin, hPlugins);

			// 3. Посмотреть на эти плагины
			for (int I=0; I < CountPlugin; ++I)
			{
				// 4. Для очередного плагина получить размер необходимой памяти по информационные структуры
				int SizeMemory=(int)PsInfo.PluginsControl(hPlugins[I],PCTL_GETPLUGININFORMATION,0,{});
				if (!SizeMemory)
					continue;

				const auto data = new BYTE[SizeMemory];
				const auto fgpi=reinterpret_cast<FarGetPluginInformation*>(data);
				fgpi->StructSize = sizeof(*fgpi);

				// 5. Для очередного плагина получить информационные структуры
				if (PsInfo.PluginsControl(hPlugins[I],PCTL_GETPLUGININFORMATION,SizeMemory,fgpi) == SizeMemory)
				{
						// 6. Путь к плагину
						wchar_t *ModuleName=new wchar_t[lstrlen(fgpi->ModuleName)+1];
						lstrcpy(ModuleName,fgpi->ModuleName);
						const auto ptrModuleName=const_cast<wchar_t*>(FSF.PointToName(ModuleName));
						if (ptrModuleName)
							*ptrModuleName=0;

						// 7. Поиск hlf-файла в "этом каталоге"
						FSF.FarRecursiveSearch(ModuleName,Name,(FRSUSERFUNC)frsuserfunc,FRS_RECUR|FRS_SCANSYMLINK,&DestPath);

						if (!DestPath.empty())
						{
							// НАЙДЕНО!
							Result=true;
						}

						delete[] ModuleName;
				}

				delete[] data;

				if (Result)
					break;
			}

			delete[] hPlugins;
	}

	return Result;
}


intptr_t WINAPI ConfigureW(const ConfigureInfo* CfgInfo)
{
	GetPluginConfig();

	PluginDialogBuilder Builder(PsInfo, MainGuid, DialogGuid, MConfig, L"Config");

	Builder.StartColumns();
	Builder.AddCheckbox(MProcessEditorInput, &Opt.ProcessEditorInput);
	Builder.AddCheckbox(MCheckMaskFile, &Opt.CheckMaskFile);
	Builder.ColumnBreak();
	FarDialogItem *ItemAssignKeyName=Builder.AddEditField(Opt.AssignKeyName, ARRAYSIZE(Opt.AssignKeyName), 20);
	Builder.AddEditField(Opt.MaskFile, ARRAYSIZE(Opt.MaskFile), 20);
	Builder.EndColumns();

    Builder.AddSeparator();

	Builder.AddText(MStyle);

    const int StyleIDs[] = {MStr1, MStr2, MStr3};
    Builder.AddRadioButtons((int*)&Opt.Style, ARRAYSIZE(StyleIDs), StyleIDs);

    Builder.AddOKCancel(MOk, MCancel);

	if (Builder.ShowDialog())
	{
		lstrcpyn(Opt.AssignKeyName,ItemAssignKeyName->Data,ARRAYSIZE(Opt.AssignKeyName));
		if (!FSF.FarNameToInputRecord(Opt.AssignKeyName,&Opt.RecKey))
		{
			lstrcpyn(Opt.AssignKeyName,L"F1",ARRAYSIZE(Opt.AssignKeyName));
			Opt.RecKey=_DefKey;
		}

		PluginSettings settings(MainGuid, PsInfo.SettingsControl);
		settings.Set(0,L"ProcessEditorInput",Opt.ProcessEditorInput);
		settings.Set(0,L"Style",Opt.Style);
		settings.Set(0,L"EditorKey",Opt.AssignKeyName);
		settings.Set(0,L"CheckMaskFile",Opt.CheckMaskFile);
		settings.Set(0,L"MaskFile",Opt.MaskFile);
		return TRUE;
	}
	return FALSE;
}

void GetPluginConfig()
{
	PluginSettings settings(MainGuid, PsInfo.SettingsControl);

	settings.Get(0,L"EditorKey",Opt.AssignKeyName,ARRAYSIZE(Opt.AssignKeyName),L"F1");

	if (!FSF.FarNameToInputRecord(Opt.AssignKeyName,&Opt.RecKey))
	{
		lstrcpyn(Opt.AssignKeyName,L"F1",ARRAYSIZE(Opt.AssignKeyName));
		Opt.RecKey=_DefKey;
	}

	Opt.ProcessEditorInput=settings.Get(0,L"ProcessEditorInput",1);
	Opt.Style=settings.Get(0,L"Style",0);
	Opt.CheckMaskFile=settings.Get(0,L"CheckMaskFile",1);
	settings.Get(0,L"MaskFile",Opt.MaskFile,ARRAYSIZE(Opt.MaskFile),L"*.hlf");
}
