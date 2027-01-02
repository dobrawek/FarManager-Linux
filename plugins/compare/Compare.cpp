#include <algorithm>
#include <cwchar>
#include <plugin.hpp>
#include <PluginSettings.hpp>
#include <cctype>
#include <deque>
#include <memory>
#include <string>
#include <vector>
#ifdef _WIN32
#include <SimpleString.hpp>
#else
#include <posix/native_name.hpp>
#include <chrono>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#include "CompareLng.hpp"
#include "version.hpp"

#include "guid.hpp"
#include <initguid.h>
#include "guid.hpp"

#define GetCheck(i) (int)PsInfo.SendDlgMessage(hDlg,DM_GETCHECK,i,{})
#define GetDataPtr(i) ((const wchar_t *)PsInfo.SendDlgMessage(hDlg,DM_GETCONSTTEXTPTR,i,{}))
#define CheckDisabled(i) (!((int)PsInfo.SendDlgMessage(hDlg,DM_ENABLE,i,(void *)-1)))

/****************************************************************************
 * Текущие настройки плагина
 ****************************************************************************/
static struct Options
{
	int ProcessSubfolders,
	UseMaxScanDepth,
	MaxScanDepth,
	ProcessSelected,
	ProcessHidden,
	CompareTime,
	LowPrecisionTime,
	IgnorePossibleTimeZoneDifferences,
	CompareSize,
	CompareContents,
	CompareContentsIgnore,
	IgnoreWhitespace,
	IgnoreNewLines,
	MessageWhenNoDiff;
} Opt;

/****************************************************************************
 * Копии стандартных структур FAR
 ****************************************************************************/
static PluginStartupInfo PsInfo;
static FarStandardFunctions FSF;

#ifdef _WIN32
static void WFD2FFD(WIN32_FIND_DATA &wfd, PluginPanelItem &ffd)
{
	memset(&ffd, 0, sizeof(ffd));
	ffd.FileAttributes     = wfd.dwFileAttributes;
	ffd.CreationTime       = wfd.ftCreationTime;
	ffd.LastAccessTime     = wfd.ftLastAccessTime;
	ffd.LastWriteTime      = wfd.ftLastWriteTime;
	ffd.FileSize           = ((__int64)wfd.nFileSizeHigh << 32) | wfd.nFileSizeLow;
	ffd.AllocationSize     = 0;
	ffd.FileName           = wcsdup(wfd.cFileName);
	ffd.AlternateFileName  = wcsdup(wfd.cAlternateFileName);
}
#endif

struct OwnPanelInfo
{
	int PanelType;
	bool Plugin;
	PluginPanelItem *PanelItems;
	size_t ItemsNumber;
	PluginPanelItem *SelectedItems;
	size_t SelectedItemsNumber;
	wchar_t *CurDir;
};

/****************************************************************************
 * Обёртка сервисной функции FAR: получение строки из .lng-файла
 ****************************************************************************/
static const wchar_t *GetMsg(int CompareLng)
{
	return PsInfo.GetMsg(&MainGuid, CompareLng);
}

static __int64 GetSetting(FARSETTINGS_SUBFOLDERS Root,const wchar_t* Name)
{
	__int64 result=0;
	FarSettingsCreate settings={sizeof(FarSettingsCreate),FarGuid,INVALID_HANDLE_VALUE};
	HANDLE Settings=PsInfo.SettingsControl(INVALID_HANDLE_VALUE,SCTL_CREATE,0,&settings)?settings.Handle:nullptr;
	if(Settings)
	{
		FarSettingsItem item={sizeof(FarSettingsItem),(size_t)Root,Name,FST_UNKNOWN,{0}};
		if(PsInfo.SettingsControl(Settings,SCTL_GET,0,&item)&&FST_QWORD==item.Type)
		{
			result=item.Number;
		}
		PsInfo.SettingsControl(Settings,SCTL_FREE,0,{});
	}
	return result;
}

static int iTruncLen;

/****************************************************************************
 * Усекает начало длинных имен файлов (или дополняет короткие имена)
 * для правильного показа в сообщении сравнения
 ****************************************************************************/
static int SplitCopy(
	wchar_t* items[], int mitems, wchar_t *name1, const wchar_t *cpName)
{
	int iLen = lstrlen(cpName);
#ifdef _WIN32
	if (iLen >= MAX_PATH)
	{
		iLen -= 4; cpName += 4; // skip '\\?\'
	}
#endif

	int i = 0, nitems = (iLen+iTruncLen-1) / iTruncLen;
	if (nitems > mitems)
	{
		nitems = mitems;
		while (i < mitems/2)
		{
			items[i] = (i > 0 ? new wchar_t[iTruncLen + 1] : name1);
			wmemcpy(items[i], cpName, iTruncLen);
			items[i][iTruncLen] = L'\0';
			cpName += iTruncLen;
			iLen -= iTruncLen;
			++i;
		}
		lstrcpy(items[i++] = new wchar_t[3+1], L"...");
		cpName += iLen - iTruncLen*(nitems - i);
		iLen = iTruncLen*(nitems - i);
	}

	while (i < nitems)
	{
		items[i] = (i > 0 ? new wchar_t[iTruncLen + 1] : name1);
		int nw = std::min(iLen, iTruncLen);
		wmemcpy(items[i], cpName, nw);
		wmemset(items[i]+nw, L' ', iTruncLen-nw);
		items[i][iTruncLen] = L'\0';
		cpName += nw;
		iLen -= nw;
		++i;
	}

	return nitems;
}

static DWORD ticks()
{
#ifdef _WIN32
	return GetTickCount();
#else
	using namespace std::chrono;
	return static_cast<DWORD>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
#endif
}

static int nAdds = -1;
static bool bOpenFail;
static bool bMessageSuppressed;
static DWORD dwShowMessageTicks;
#define MessageOutputDelayMsecs 500

/****************************************************************************
 * Показывает сообщение о сравнении двух файлов
 ****************************************************************************/
static void ShowMessageRaw(const wchar_t *Name1, const wchar_t *Name2, DWORD dwNewTicks)
{
	dwShowMessageTicks = dwNewTicks;
	bMessageSuppressed = false;

	wchar_t name1[MAX_PATH], name2[MAX_PATH], sep[MAX_PATH];

	wchar_t *MsgItems[1+5+1+5] = {const_cast<wchar_t*>(GetMsg(MCmpTitle)), name1};
	int n1 = SplitCopy(MsgItems+1,5, name1, Name1);

   wmemset(sep, 0x2500, iTruncLen); sep[iTruncLen] = L'\0'; // -------
	MsgItems[1+n1] = sep;
	int n2 = SplitCopy(MsgItems+1+n1+1,5, name2, Name2);

	FARMENUFLAGS flags = FMSG_LEFTALIGN | FMSG_KEEPBACKGROUND;
	if (nAdds != n1 + n2)
	{
		if (n1 + n2 < nAdds)
		{
			PsInfo.PanelControl(PANEL_ACTIVE, FCTL_REDRAWPANEL,0,{});
			PsInfo.PanelControl(PANEL_PASSIVE, FCTL_REDRAWPANEL,0,{});
		}
		flags = FMSG_LEFTALIGN;
		nAdds = n1 + n2;
	}
	PsInfo.Message(&MainGuid, nullptr, flags, nullptr, MsgItems, 1+n1+1+n2, 0);

	while (--n2 > 0)
		delete[] MsgItems[1+n1+1+n2];

	while (--n1 > 0)
		delete[] MsgItems[1+n1];
}

/****************************************************************************
 * Показывает сообщение о сравнении двух файлов с ограничением частоты вывода
 ****************************************************************************/
static void ShowMessage(const wchar_t *Name1, const wchar_t *Name2)
{
	DWORD dwNewTicks = ticks();

	if (dwNewTicks - dwShowMessageTicks < MessageOutputDelayMsecs) {
		bMessageSuppressed = true;
		return;
	}

	ShowMessageRaw(Name1, Name2, dwNewTicks);
}


/******************************************************************************
 * Обёртка над ShowMessageRaw() для отображения "подавленных" ранее имён файлов
 ******************************************************************************/
static void ShowMessageWhenComparingContents(const wchar_t *Name1, const wchar_t *Name2, bool CancelMessageShown)
{
	DWORD dwNewTicks;
	if (CancelMessageShown)
		dwNewTicks = ticks();
	else if (bMessageSuppressed) {
		dwNewTicks = ticks();

		if (dwNewTicks - dwShowMessageTicks < MessageOutputDelayMsecs)
			return;
	}
	else
		return;

	ShowMessageRaw(Name1, Name2, dwNewTicks);
}

/****************************************************************************
 * Обработчик диалога для ShowDialog
 ****************************************************************************/
static INT_PTR WINAPI ShowDialogProc(HANDLE hDlg, intptr_t Msg, intptr_t Param1, void *Param2)
{
	static int CompareContents,
	CompareContentsIgnore,
	ProcessSubfolders,
	CompareTime;

	switch (Msg)
	{
		case DN_INITDIALOG:
			CompareContents = ((DWORD)PsInfo.SendDlgMessage(hDlg, DM_GETDLGDATA, 0, {})) & 0x000000FF;
			CompareContentsIgnore = CompareContents + 1;
			ProcessSubfolders = (((DWORD)PsInfo.SendDlgMessage(hDlg, DM_GETDLGDATA, 0, {})) >> 8) & 0x000000FF;
			CompareTime = ((DWORD)PsInfo.SendDlgMessage(hDlg, DM_GETDLGDATA, 0, {})) >> 16;
			break;
		case DN_BTNCLICK:

			if (Param1 == CompareTime || Param1 == ProcessSubfolders || Param1 == CompareContents || Param1 == CompareContentsIgnore)
			{
				if (Param2)
				{
					PsInfo.SendDlgMessage(hDlg, DM_ENABLE, Param1+1, (void *)TRUE);

					if (!(Param1 == CompareContents && !PsInfo.SendDlgMessage(hDlg, DM_GETCHECK, CompareContentsIgnore, {})))
					{
						PsInfo.SendDlgMessage(hDlg, DM_ENABLE, Param1+2, (void *)TRUE);

						if (Param1 == CompareContents)
							PsInfo.SendDlgMessage(hDlg, DM_ENABLE, Param1+3, (void *)TRUE);
					}
				}
				else
				{
					PsInfo.SendDlgMessage(hDlg, DM_ENABLE, Param1+1, (void *)FALSE);
					PsInfo.SendDlgMessage(hDlg, DM_ENABLE, Param1+2, (void *)FALSE);

					if (Param1 == CompareContents)
						PsInfo.SendDlgMessage(hDlg, DM_ENABLE, Param1+3, (void *)FALSE);
				}
			}

			break;
	}

	return PsInfo.DefDlgProc(hDlg, Msg, Param1, Param2);
}

/****************************************************************************
 * Читает настройки из реестра, показывает диалог с опциями сравнения,
 * заполняет структуру Opt, сохраняет (если надо) новые настройки в реестре,
 * возвращает true, если пользователь нажал OK
 ****************************************************************************/
static bool ShowDialog(bool bPluginPanels, bool bSelectionPresent)
{
	static struct InitDialogItem
	{
		FARDIALOGITEMTYPES Type;
		unsigned char X1, Y1, X2, Y2;
		int           Data;
		int           DefaultRegValue;
		const wchar_t   *SelectedRegValue;
		unsigned int  Flags;
		int          *StoreTo;
	} InitItems[] =
	{
		/* 0*/ { DI_DOUBLEBOX,    3,  1, 62, 20, MCmpTitle,                0, {},                                   0, {} },
		/* 1*/ { DI_TEXT,         5,  2,  0,  0, MProcessBox,              0, {},                                   0, {} },
		/* 2*/ { DI_CHECKBOX,     5,  3,  0,  0, MProcessSubfolders,       0, L"ProcessSubfolders",                 0, &Opt.ProcessSubfolders },
		/* 3*/ { DI_CHECKBOX,     9,  4,  0,  0, MUseMaxScanDepth,         0, L"UseMaxScanDepth",                   0, &Opt.UseMaxScanDepth },
		/* 4*/ { DI_FIXEDIT,      0,  4,  4,  0, MNoLngStringDefined,     99, L"MaxScanDepth",           DIF_MASKEDIT, &Opt.MaxScanDepth },
		/* 5*/ { DI_CHECKBOX,     5,  5,  0,  0, MProcessSelected,         0, L"ProcessSelected",                   0, &Opt.ProcessSelected },
		/* 6*/ { DI_TEXT,         0,  6,  0,  0, MNoLngStringDefined,      0, {},                       DIF_SEPARATOR, {} },
		/* 7*/ { DI_TEXT,         5,  7,  0,  0, MCompareBox,              0, {},                                   0, {} },
		/* 8*/ { DI_CHECKBOX,     5,  8,  0,  0, MCompareTime,             1, L"CompareTime",                       0, &Opt.CompareTime },
		/* 9*/ { DI_CHECKBOX,     9,  9,  0,  0, MCompareLowPrecision,     1, L"LowPrecisionTime",                  0, &Opt.LowPrecisionTime },
		/*10*/ { DI_CHECKBOX,     9, 10,  0,  0, MCompareIgnoreTimeZone,   1, L"IgnorePossibleTimeZoneDifferences", 0, &Opt.IgnorePossibleTimeZoneDifferences },
		/*11*/ { DI_CHECKBOX,     5, 11,  0,  0, MCompareSize,             1, L"CompareSize",                       0, &Opt.CompareSize },
		/*12*/ { DI_CHECKBOX,     5, 12,  0,  0, MCompareContents,         0, L"CompareContents",                   0, &Opt.CompareContents },
		/*13*/ { DI_CHECKBOX,     9, 13,  0,  0, MCompareContentsIgnore,   0, L"CompareContentsIgnore",             0, &Opt.CompareContentsIgnore },
		/*14*/ { DI_RADIOBUTTON, 13, 14,  0,  0, MCompareIgnoreNewLines,   1, L"IgnoreNewLines",            DIF_GROUP, &Opt.IgnoreNewLines },
		/*15*/ { DI_RADIOBUTTON, 13, 15,  0,  0, MCompareIgnoreWhitespace, 0, L"IgnoreWhitespace",                  0, &Opt.IgnoreWhitespace },
		/*16*/ { DI_TEXT,         0, 16,  0,  0, MNoLngStringDefined,      0, {},                       DIF_SEPARATOR, {} },
		/*17*/ { DI_CHECKBOX,     5, 17,  0,  0, MMessageWhenNoDiff,       0, L"MessageWhenNoDiff",                 0, &Opt.MessageWhenNoDiff },
		/*18*/ { DI_TEXT,         0, 18,  0,  0, MNoLngStringDefined,      0, {},                       DIF_SEPARATOR, {} },
		/*19*/ { DI_BUTTON,       0, 19,  0,  0, MOK,                      0, {},                     DIF_CENTERGROUP, {} },
		/*20*/ { DI_BUTTON,       0, 19,  0,  0, MCancel,                  0, {},                     DIF_CENTERGROUP, {} }
	};
	FarDialogItem DialogItems[ARRAYSIZE(InitItems)];
	wchar_t Mask[] = L"99999";
	wchar_t tmpnum[ARRAYSIZE(InitItems)][32];
	memset(DialogItems,0,sizeof(DialogItems));
	PluginSettings settings(MainGuid, PsInfo.SettingsControl);
	size_t DlgData=0;
	bool bNoFocus = true;
	size_t i;

	for (i = 0; i < ARRAYSIZE(InitItems); i++)
	{
		DialogItems[i].Type           = InitItems[i].Type;
		DialogItems[i].X1             = InitItems[i].X1;
		DialogItems[i].Y1             = InitItems[i].Y1;
		DialogItems[i].X2             = InitItems[i].X2;
		DialogItems[i].Y2             = InitItems[i].Y2;
		DialogItems[i].Flags          = InitItems[i].Flags;
		DialogItems[i].Data = (InitItems[i].Data == MNoLngStringDefined) ? L"" : GetMsg(InitItems[i].Data);
		int Value = InitItems[i].SelectedRegValue ? settings.Get(0, InitItems[i].SelectedRegValue, InitItems[i].DefaultRegValue) : InitItems[i].DefaultRegValue;

		if (DialogItems[i].Type == DI_CHECKBOX || DialogItems[i].Type == DI_RADIOBUTTON)
		{
			DialogItems[i].Selected = Value;
		}
		else if (DialogItems[i].Type == DI_FIXEDIT)
		{
			FSF.itoa(Value, tmpnum[i], 10);
			DialogItems[i].Data = tmpnum[i];
			DialogItems[i].Mask = Mask;
			DialogItems[i].X1 = DialogItems[i-1].X1 + lstrlen(DialogItems[i-1].Data) - (wcschr(DialogItems[i-1].Data, L'&')?1:0) + 5;
			DialogItems[i].X2 += DialogItems[i].X1;
		}

		switch (InitItems[i].Data)
		{
			case MCompareContents:
				DlgData += i;

				if (bPluginPanels)
				{
					DialogItems[i].Flags |= DIF_DISABLE;
					DialogItems[i].Selected = 0;
				}

				if (!DialogItems[i].Selected)
				{
					InitItems[i+1].Flags |= DIF_DISABLE;
					InitItems[i+2].Flags |= DIF_DISABLE;
					InitItems[i+3].Flags |= DIF_DISABLE;
				}
				else
				{
					InitItems[i+1].Flags &= ~DIF_DISABLE;
					InitItems[i+2].Flags &= ~DIF_DISABLE;
					InitItems[i+3].Flags &= ~DIF_DISABLE;
				}

				break;
			case MCompareContentsIgnore:

				if (!DialogItems[i].Selected || DialogItems[i].Flags & DIF_DISABLE)
				{
					InitItems[i+1].Flags |= DIF_DISABLE;
					InitItems[i+2].Flags |= DIF_DISABLE;
				}
				else
				{
					InitItems[i+1].Flags &= ~DIF_DISABLE;
					InitItems[i+2].Flags &= ~DIF_DISABLE;
				}

				break;
			case MCompareIgnoreWhitespace:

				if (DialogItems[i].Selected == DialogItems[i-1].Selected)
				{
					DialogItems[i-1].Selected = 1;
					DialogItems[i].Selected = 0;
				}

				break;
			case MProcessSubfolders:
				DlgData += i<<8;

				if (bPluginPanels)
				{
					DialogItems[i].Flags |= DIF_DISABLE;
					DialogItems[i].Selected = 0;
				}

				if (!DialogItems[i].Selected)
				{
					InitItems[i+1].Flags |= DIF_DISABLE;
					InitItems[i+2].Flags |= DIF_DISABLE;
				}
				else
				{
					InitItems[i+1].Flags &= ~DIF_DISABLE;
					InitItems[i+2].Flags &= ~DIF_DISABLE;
				}

				break;
			case MProcessSelected:

				if (!bSelectionPresent)
				{
					DialogItems[i].Flags |= DIF_DISABLE;
					DialogItems[i].Selected = 0;
				}

				break;
			case MCompareTime:
				DlgData += i<<16;

				if (!DialogItems[i].Selected)
				{
					InitItems[i+1].Flags |= DIF_DISABLE;
					InitItems[i+2].Flags |= DIF_DISABLE;
				}
				else
				{
					InitItems[i+1].Flags &= ~DIF_DISABLE;
					InitItems[i+2].Flags &= ~DIF_DISABLE;
				}

				break;
			case MOK:
				DialogItems[i].Flags |= DIF_DEFAULTBUTTON;
				break;
		}

		if (bNoFocus && DialogItems[i].Type == DI_CHECKBOX && !(DialogItems[i].Flags & DIF_DISABLE))
		{
			DialogItems[i].Flags |= DIF_FOCUS;
			bNoFocus = false;
		}
	}

	HANDLE hDlg = PsInfo.DialogInit(&MainGuid, &DialogGuid, -1, -1, 66, 22, L"Contents",
	                              DialogItems, ARRAYSIZE(DialogItems), 0, 0,
	                              ShowDialogProc, (void *)DlgData);

	if (hDlg == INVALID_HANDLE_VALUE)
		return false;

	intptr_t ExitCode = PsInfo.DialogRun(hDlg);

	if (ExitCode == (ARRAYSIZE(InitItems) - 2))
	{
		for (i = 0; i < ARRAYSIZE(InitItems); i++)
		{
			if (InitItems[i].StoreTo)
			{
				if (InitItems[i].Type == DI_CHECKBOX || InitItems[i].Type == DI_RADIOBUTTON)
					*InitItems[i].StoreTo = (DWORD)GetCheck((int)i);
				else if (InitItems[i].Type == DI_FIXEDIT)
					*InitItems[i].StoreTo = FSF.atoi(GetDataPtr((int)i));
			}
		}

		for (i = 0; i < ARRAYSIZE(InitItems); i++)
		{
			if (!(CheckDisabled((int)i)) && InitItems[i].SelectedRegValue)
			{
				settings.Set(0, InitItems[i].SelectedRegValue, *InitItems[i].StoreTo);
			}
		}

		if (bPluginPanels)
		{
			Opt.ProcessSubfolders = FALSE;
			Opt.CompareContents = FALSE;
		}

		Opt.ProcessHidden = GetSetting(FSSF_PANEL,L"ShowHidden")?true:false;
		PsInfo.DialogFree(hDlg);
		return true;
	}

	PsInfo.DialogFree(hDlg);
	return false;
}

static bool bBrokenByEsc;
#ifdef _WIN32
static HANDLE hConInp = INVALID_HANDLE_VALUE;
#endif

/****************************************************************************
 * Проверка на Esc. Возвращает true, если пользователь нажал Esc
 * MessageWasShown устанавливается в true, если было показано диалоговое
 * окно; не изменяется в остальных случаях.
 ****************************************************************************/
static bool CheckForEsc(bool& MessageWasShown)
{
#ifdef _WIN32
	if (hConInp == INVALID_HANDLE_VALUE)
		return false;
#endif

	DWORD dwNewTicks = ticks();
	static DWORD dwTicks = dwNewTicks - 500;

	if (dwNewTicks - dwTicks < 500)
		return false;

	dwTicks = dwNewTicks;
#ifdef _WIN32
	INPUT_RECORD rec;
	DWORD ReadCount;

	while (PeekConsoleInput(hConInp, &rec, 1, &ReadCount) && ReadCount)
	{
		ReadConsoleInput(hConInp, &rec, 1, &ReadCount);

		if (rec.EventType == KEY_EVENT && rec.Event.KeyEvent.wVirtualKeyCode == VK_ESCAPE &&
		        rec.Event.KeyEvent.bKeyDown)
#else
	{
		if (PsInfo.AdvControl(&MainGuid, ACTL_CHECKESCAPE, 0, {}))
#endif
			// Опциональное подтверждение прерывания по Esc
		{
			if (GetSetting(FSSF_CONFIRMATIONS,L"Esc"))
			{
				const wchar_t *MsgItems[] =
				{
					GetMsg(MEscTitle),
					GetMsg(MEscBody),
					GetMsg(MYes),
					GetMsg(MNo)
				};

				MessageWasShown = true;

				if (!PsInfo.Message(&MainGuid, nullptr, FMSG_WARNING, {}, MsgItems, ARRAYSIZE(MsgItems), 2))
					return bBrokenByEsc = true;
				else
					nAdds = -1;
			}
			else
			{
				return bBrokenByEsc = true;
			}
		}
	}

	return false;
}

/****************************************************************************
 * Строит полное имя файла из пути и имени
 ****************************************************************************/

class FileName
{
private:
	wchar_t tName[MAX_PATH];
	wchar_t *pBuff;
	int      bSize;

public:
	FileName() { pBuff = tName; bSize = static_cast<int>ARRAYSIZE(tName); tName[0] = '\0'; }
	~FileName() { if (pBuff != tName) delete[] pBuff; }

	const wchar_t* BuildName(const wchar_t *dir, const wchar_t *file)
	{
		int mlen = lstrlen(dir) + lstrlen(file) + 6;
		if (mlen > bSize)
		{
			if (pBuff != tName) delete[] pBuff;
			pBuff = new wchar_t[bSize = mlen+128];
		}

#ifdef _WIN32
		if (mlen >= MAX_PATH && dir[0] != L'\\')
			lstrcpy(pBuff, L"\\\\?\\");
		else
#endif
			*pBuff = L'\0';

		FSF.AddEndSlash(lstrcat(pBuff, dir));
		return lstrcat(pBuff, file);
	}
};

struct FileIndex
{
	PluginPanelItem **ppi;
	int iCount;
};

/****************************************************************************
 * Функция сравнения имён файлов в двух структурах PluginPanelItem
 * для нужд qsort()
 ****************************************************************************/
static int WINAPI PICompare(const void *el1, const void *el2, void*)
{
	const auto
		ppi1 = *static_cast<const PluginPanelItem* const*>(el1),
		ppi2 = *static_cast<const PluginPanelItem* const*>(el2);

	if (ppi1->FileAttributes & FILE_ATTRIBUTE_DIRECTORY)
	{
		if (!(ppi2->FileAttributes & FILE_ATTRIBUTE_DIRECTORY))
			return -1;
	}
	else
	{
		if (ppi2->FileAttributes & FILE_ATTRIBUTE_DIRECTORY)
			return 1;
	}

#ifdef _WIN32
	return -FSF.LStricmp(ppi1->FileName, ppi2->FileName);
#else
	// Linux names are case-sensitive. CompareDirs needs exactly -1, 0 or 1.
	const auto Result = std::wcscmp(ppi1->FileName, ppi2->FileName);
	return (Result < 0) - (Result > 0);
#endif
}

/****************************************************************************
 * Построение сортированного списка файлов для быстрого сравнения
 ****************************************************************************/
static bool BuildPanelIndex(const OwnPanelInfo *pInfo, FileIndex *pIndex, HANDLE Filter)
{
	const auto bProcessSelected = Opt.ProcessSelected && pInfo->SelectedItemsNumber && pInfo->SelectedItems[0].Flags & PPIF_SELECTED;

	pIndex->ppi = {};
	pIndex->iCount = static_cast<int>(bProcessSelected? pInfo->SelectedItemsNumber : pInfo->ItemsNumber);

	if (!pIndex->iCount)
		return true;

	pIndex->ppi = static_cast<PluginPanelItem**>(malloc(pIndex->iCount * sizeof(pIndex->ppi[0])));
	if (!pIndex->ppi)
		return false;

	int j = 0;

	for (int i = (int)pInfo->ItemsNumber - 1; i >= 0 && j < pIndex->iCount; i--)
	{
		if ((Opt.ProcessSubfolders ||
		        !(pInfo->PanelItems[i].FileAttributes & FILE_ATTRIBUTE_DIRECTORY)) &&
		        (!bProcessSelected || (pInfo->PanelItems[i].Flags & PPIF_SELECTED)) &&
		        lstrcmp(pInfo->PanelItems[i].FileName, L"..") &&
		        lstrcmp(pInfo->PanelItems[i].FileName, L"."))
		{
			if (!PsInfo.FileFilterControl(Filter,FFCTL_ISFILEINFILTER,0,&pInfo->PanelItems[i]))
				continue;

			pIndex->ppi[j++] = &pInfo->PanelItems[i];
		}
	}

	if ((pIndex->iCount = j) != 0)
	{
		FSF.qsort(pIndex->ppi, j, sizeof(pIndex->ppi[0]), PICompare, nullptr);
	}
	else
	{
		free(pIndex->ppi);
		pIndex->ppi = {};
	}

	return true;
}

/****************************************************************************
 * Освобождение памяти
 ****************************************************************************/
static void FreePanelIndex(FileIndex *pIndex)
{
	free(pIndex->ppi);

	pIndex->ppi = {};
	pIndex->iCount = 0;
}

/****************************************************************************
 * Замена сервисной функции Info.GetDirList(). В отличие от оной возвращает
 * список файлов только в каталоге Dir, без подкаталогов.
 ****************************************************************************/
#ifdef _WIN32
static int GetDirList(OwnPanelInfo *PInfo, const wchar_t *Dir)
{
	WIN32_FIND_DATA wfdFindData;
	HANDLE hFind;
	PluginPanelItem **pPanelItem = &PInfo->PanelItems;
	size_t *pItemsNumber = &PInfo->ItemsNumber;
	PInfo->CurDir = wcsdup(Dir);
	*pPanelItem = {};
	*pItemsNumber = 0;
	string strPathMask(Dir);
	strPathMask += L"\\*";

	if ((hFind = FindFirstFile(strPathMask, &wfdFindData)) == INVALID_HANDLE_VALUE)
		return TRUE;

	int iRet = TRUE;

	do
	{
		if (!lstrcmp(wfdFindData.cFileName, L".") || !lstrcmp(wfdFindData.cFileName, L".."))
			continue;

		if ((wfdFindData.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) && !Opt.ProcessHidden)
			continue;

		const auto pPPI = static_cast<PluginPanelItem*>(realloc(*pPanelItem, (*pItemsNumber + 1) * sizeof(PluginPanelItem)));
		if (!pPPI)
		{
			iRet = FALSE;
			break;
		}

		*pPanelItem = pPPI;
		WFD2FFD(wfdFindData,(*pPanelItem)[(*pItemsNumber)++]);
	}
	while (FindNextFile(hFind, &wfdFindData));

	FindClose(hFind);
	return iRet;
}

/****************************************************************************
 * Замена сервисной функции Info.FreeDirList().
 ****************************************************************************/
static void FreeDirList(OwnPanelInfo *AInfo)
{
	if (AInfo->PanelItems)
	{
		for (size_t i = 0; i < AInfo->ItemsNumber; i++)
		{
			free(const_cast<wchar_t*>(AInfo->PanelItems[i].AlternateFileName));
			free(const_cast<wchar_t*>(AInfo->PanelItems[i].FileName));
		}

		free(AInfo->PanelItems);
	}
	free(AInfo->CurDir);
}
#else
#include "compare_posix.hpp"
#endif

static bool CompareDirs(const OwnPanelInfo *AInfo, const OwnPanelInfo *PInfo, bool bCompareAll, int ScanDepth);
static DWORD bufSize;
static HANDLE AFilter, PFilter;

//TODO: эта часть (до конца CompareFiles) НЕ адоптировано к unicode/locale
//      и, тем паче, к автоопознованию файлов
static char *ABuf, *PBuf;

class input_file
{
public:
	explicit input_file(const wchar_t* const Name)
	{
#ifdef _WIN32
		m_Handle = CreateFile(Name, GENERIC_READ, FILE_SHARE_READ, {}, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, {});
#else
		// O_NONBLOCK also protects against a race replacing a file with a FIFO.
		m_Handle = open(posix::to_native(Name).c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK | O_NOCTTY);
		struct stat Status;
		if (m_Handle >= 0 && (fstat(m_Handle, &Status) || !S_ISREG(Status.st_mode)))
		{
			close(m_Handle);
			m_Handle = -1;
		}
#endif
	}

	input_file(const input_file&) = delete;
	input_file& operator=(const input_file&) = delete;

	~input_file()
	{
		if (*this)
#ifdef _WIN32
			CloseHandle(m_Handle);
#else
			close(m_Handle);
#endif
	}

	explicit operator bool() const
	{
#ifdef _WIN32
		return m_Handle != INVALID_HANDLE_VALUE;
#else
		return m_Handle >= 0;
#endif
	}

	bool read_block(char* const Buffer, DWORD const Size, DWORD& ReadSize) const
	{
#ifdef _WIN32
		return ReadFile(m_Handle, Buffer, Size, &ReadSize, {});
#else
		// CompareFiles treats a short block as EOF.
		ReadSize = 0;
		while (ReadSize < Size)
		{
			const auto Count = read(m_Handle, Buffer + ReadSize, Size - ReadSize);
			if (Count < 0 && errno == EINTR)
				continue;
			if (Count < 0)
			{
				bOpenFail = true;
				return false;
			}
			if (!Count)
				break;
			ReadSize += static_cast<DWORD>(Count);
		}
		return true;
#endif
	}

private:
#ifdef _WIN32
	HANDLE m_Handle;
#else
	int m_Handle;
#endif
};

static bool isnewline(int c)
{
	return (c == '\r' || c == '\n');
}

/****************************************************************************
 * Сравнение атрибутов и прочего для двух одноимённых элементов (файлов или
 * подкаталогов).
 * Возвращает true, если они совпадают.
 ****************************************************************************/
static bool CompareFiles(const PluginPanelItem *AData, const PluginPanelItem *PData,
                         const wchar_t *ACurDir, const wchar_t *PCurDir, int ScanDepth)
{
	FileName FileA, FileP;

#ifndef _WIN32
	// Never descend through links, including links back to a parent.
	if ((AData->FileAttributes ^ PData->FileAttributes) & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE))
		return false;
	const auto Link = AData->FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT;
	if (!Link && (AData->FileAttributes & FILE_ATTRIBUTE_DIRECTORY))
#else
	if (AData->FileAttributes & FILE_ATTRIBUTE_DIRECTORY)
#endif
	{
		// Здесь сравниваем два подкаталога
		if (Opt.ProcessSubfolders)
		{
			if (Opt.UseMaxScanDepth && Opt.MaxScanDepth<ScanDepth+1)
				return true;

			// Составим списки файлов в подкаталогах
#ifdef _WIN32
			OwnPanelInfo AInfo, PInfo;
			memset(&AInfo, 0, sizeof(AInfo));
			memset(&PInfo, 0, sizeof(PInfo));
			bool bEqual;

			if (!GetDirList(&AInfo, FileA.BuildName(ACurDir, AData->FileName))
			 || !GetDirList(&PInfo, FileP.BuildName(PCurDir, PData->FileName)))
			{
				bBrokenByEsc = true; // То ли юзер прервал, то ли ошибка чтения
				bEqual = false; // Остановим сравнение
			}
			else
				bEqual = CompareDirs(&AInfo, &PInfo, false, ScanDepth+1);

			FreeDirList(&AInfo);
			FreeDirList(&PInfo);
			return bEqual;
#else
			directory_list AInfo, PInfo;
			if (!AInfo.read_directory(FileA.BuildName(ACurDir, AData->FileName)) ||
				!PInfo.read_directory(FileP.BuildName(PCurDir, PData->FileName)))
			{
				bOpenFail = !bBrokenByEsc;
				return false;
			}
			return CompareDirs(&AInfo, &PInfo, false, ScanDepth+1);
#endif
		}
	}
	else
	{
		// Здесь сравниваем два файла
		if (Opt.CompareSize)
			if (AData->FileSize != PData->FileSize)
				return false;

		if (Opt.CompareTime)
		{
			if (Opt.LowPrecisionTime || Opt.IgnorePossibleTimeZoneDifferences)
			{
				union
				{
					__int64 num;
					struct
					{
						DWORD lo;
						DWORD hi;
					} hilo;
				} Precision, Difference, TimeDelta, temp;
				Precision.hilo.hi = 0;
				Precision.hilo.lo = Opt.LowPrecisionTime ? 20000000 : 0; //2s or 0s
				Difference.num = 9000000000ll; //15m

				if (AData->LastWriteTime.dwHighDateTime > PData->LastWriteTime.dwHighDateTime)
				{
					TimeDelta.hilo.hi = AData->LastWriteTime.dwHighDateTime - PData->LastWriteTime.dwHighDateTime;
					TimeDelta.hilo.lo = AData->LastWriteTime.dwLowDateTime  - PData->LastWriteTime.dwLowDateTime;

					if (TimeDelta.hilo.lo > AData->LastWriteTime.dwLowDateTime)
						--TimeDelta.hilo.hi;
				}
				else
				{
					if (AData->LastWriteTime.dwHighDateTime == PData->LastWriteTime.dwHighDateTime)
					{
						TimeDelta.hilo.hi = 0;
						TimeDelta.hilo.lo = std::max(PData->LastWriteTime.dwLowDateTime,AData->LastWriteTime.dwLowDateTime)-
						                    std::min(PData->LastWriteTime.dwLowDateTime,AData->LastWriteTime.dwLowDateTime);
					}
					else
					{
						TimeDelta.hilo.hi = PData->LastWriteTime.dwHighDateTime - AData->LastWriteTime.dwHighDateTime;
						TimeDelta.hilo.lo = PData->LastWriteTime.dwLowDateTime  - AData->LastWriteTime.dwLowDateTime;

						if (TimeDelta.hilo.lo > PData->LastWriteTime.dwLowDateTime)
							--TimeDelta.hilo.hi;
					}
				}

				//игнорировать различия не больше чем 26 часов.
				if (Opt.IgnorePossibleTimeZoneDifferences)
				{
					int counter=0;

					while (TimeDelta.hilo.hi > Difference.hilo.hi && counter<=26*4)
					{
						temp.hilo.lo = TimeDelta.hilo.lo - Difference.hilo.lo;
						temp.hilo.hi = TimeDelta.hilo.hi - Difference.hilo.hi;

						if (temp.hilo.lo > TimeDelta.hilo.lo)
							--temp.hilo.hi;

						TimeDelta.hilo.lo = temp.hilo.lo;
						TimeDelta.hilo.hi = temp.hilo.hi;
						++counter;
					}

					if (counter<=26*4 && TimeDelta.hilo.hi == Difference.hilo.hi)
					{
						TimeDelta.hilo.hi = 0;
						TimeDelta.hilo.lo = std::max(TimeDelta.hilo.lo,Difference.hilo.lo) - std::min(TimeDelta.hilo.lo,Difference.hilo.lo);
					}
				}

				if (Precision.hilo.hi < TimeDelta.hilo.hi ||
				        (Precision.hilo.hi == TimeDelta.hilo.hi && Precision.hilo.lo < TimeDelta.hilo.lo))
					return false;
			}
			else if (AData->LastWriteTime.dwLowDateTime  != PData->LastWriteTime.dwLowDateTime ||
			         AData->LastWriteTime.dwHighDateTime != PData->LastWriteTime.dwHighDateTime)
				return false;
		}

		if (Opt.CompareContents)
		{
			const wchar_t *const cpFileA = FileA.BuildName(ACurDir, AData->FileName);
			const wchar_t *const cpFileP = FileP.BuildName(PCurDir, PData->FileName);

			ShowMessage(cpFileA, cpFileP);

#ifndef _WIN32
			if (Link)
				return compare_link_targets(cpFileA, cpFileP);

			if (AData->FileAttributes & FILE_ATTRIBUTE_DEVICE)
			{
				bOpenFail = true;
				return false;
			}
#endif
			input_file hFileA(cpFileA), hFileP(cpFileP);
			if (!hFileA || !hFileP)
			{
				bOpenFail = true;
				return false;
			}

			bool bEqual = true;
			DWORD ReadSizeA, ReadSizeP;

			if (!Opt.CompareContentsIgnore)
			{
				do
				{
					bool CancelMessageShown = false;
					if (CheckForEsc(CancelMessageShown)
					        || !hFileA.read_block(ABuf, bufSize, ReadSizeA)
					        || !hFileP.read_block(PBuf, bufSize, ReadSizeP)
					        || ReadSizeA != ReadSizeP
					        || memcmp(ABuf, PBuf, ReadSizeA))
					{
						bEqual = false;
						break;
					}

					ShowMessageWhenComparingContents(cpFileA, cpFileP, CancelMessageShown);
				}
				while (ReadSizeA == bufSize);
			}
			else
			{
				ReadSizeA=1;
				ReadSizeP=1;
				char *PtrA=ABuf+ReadSizeA, *PtrP=PBuf+ReadSizeP;
				bool bExpectNewLineA = false;
				bool bExpectNewLineP = false;

				while (true)
				{
					while (PtrA >= ABuf+ReadSizeA && ReadSizeA)
					{
						bool CancelMessageShown = false;
						if (CheckForEsc(CancelMessageShown) || !hFileA.read_block(ABuf, bufSize, ReadSizeA))
						{
							bEqual = false;
							break;
						}

						ShowMessageWhenComparingContents(cpFileA, cpFileP, CancelMessageShown);

						PtrA=ABuf;
					}

					if (!bEqual)
						break;

					while (PtrP >= PBuf+ReadSizeP && ReadSizeP)
					{
						bool CancelMessageShown = false;
						if (CheckForEsc(CancelMessageShown) || !hFileP.read_block(PBuf, bufSize, ReadSizeP))
						{
							bEqual = false;
							break;
						}

						ShowMessageWhenComparingContents(cpFileA, cpFileP, CancelMessageShown);

						PtrP=PBuf;
					}

					if (!bEqual || (!ReadSizeP && !ReadSizeA))
						break;

					if (Opt.IgnoreWhitespace)
					{
						while (PtrA < ABuf+ReadSizeA && PtrP < PBuf+ReadSizeP && !std::isspace(static_cast<unsigned char>(*PtrA)) && !std::isspace(static_cast<unsigned char>(*PtrP)))
						{
							if (*PtrA != *PtrP)
							{
								bEqual = false;
								break;
							}

							++PtrA;
							++PtrP;
						}

						if (!bEqual)
							break;

						while (PtrA < ABuf+ReadSizeA && std::isspace(static_cast<unsigned char>(*PtrA)))
							++PtrA;

						while (PtrP < PBuf+ReadSizeP && std::isspace(static_cast<unsigned char>(*PtrP)))
							++PtrP;
					}
					else
					{
						if (bExpectNewLineA)
						{
							bExpectNewLineA = false;

							if (PtrA < ABuf+ReadSizeA && *PtrA == '\n')
								++PtrA;
						}

						if (bExpectNewLineP)
						{
							bExpectNewLineP = false;

							if (PtrP < PBuf+ReadSizeP && *PtrP == '\n')
								++PtrP;
						}

						while (PtrA < ABuf+ReadSizeA && PtrP < PBuf+ReadSizeP && !isnewline(*PtrA) && !isnewline(*PtrP))
						{
							if (*PtrA != *PtrP)
							{
								bEqual = false;
								break;
							}

							++PtrA;
							++PtrP;
						}

						if (!bEqual)
							break;

						if (PtrA < ABuf+ReadSizeA && PtrP < PBuf+ReadSizeP && (!isnewline(*PtrA) || !isnewline(*PtrP)))
						{
							bEqual = false;
							break;
						}

						if (PtrA < ABuf+ReadSizeA && PtrP < PBuf+ReadSizeP)
						{
							if (*PtrA == '\r')
								bExpectNewLineA = true;

							if (*PtrP == '\r')
								bExpectNewLineP = true;

							++PtrA;
							++PtrP;
						}
					}

					if (PtrA < ABuf+ReadSizeA && !ReadSizeP)
					{
						bEqual = false;
						break;
					}

					if (PtrP < PBuf+ReadSizeP && !ReadSizeA)
					{
						bEqual = false;
						break;
					}
				}
			}

			return bEqual;
		}
	}

	return true;
}

/****************************************************************************
 * Сравнение двух каталогов, описанных структурами AInfo и PInfo.
 * Возвращает true, если они совпадают.
 * Параметр bCompareAll определяет,
 * надо ли сравнивать все файлы и взводить PPIF_SELECTED (bCompareAll == true)
 * или просто вернуть false при первом несовпадении (bCompareAll == false).
 ****************************************************************************/
static bool CompareDirs(const OwnPanelInfo *AInfo, const OwnPanelInfo *PInfo, bool bCompareAll, int ScanDepth)
{
	// Строим индексы файлов для быстрого сравнения
	FileIndex sfiA{}, sfiP{};
	FileName DirA, DirP;
	ShowMessage(DirA.BuildName(AInfo->CurDir, L"*"), DirP.BuildName(PInfo->CurDir, L"*"));

	if (!BuildPanelIndex(AInfo, &sfiA, AFilter) || !BuildPanelIndex(PInfo, &sfiP, PFilter))
	{
		const wchar_t *MsgItems[] =
		{
			GetMsg(MNoMemTitle),
			GetMsg(MNoMemBody),
			GetMsg(MOK)
		};
		PsInfo.Message(&MainGuid, nullptr, FMSG_WARNING, {}, MsgItems, ARRAYSIZE(MsgItems), 1);
		bBrokenByEsc = true;
		FreePanelIndex(&sfiA);
		FreePanelIndex(&sfiP);
		return true;
	}

	bool bDifferenceNotFound = true;
	int i = sfiA.iCount - 1, j = sfiP.iCount - 1;

	while (i >= 0 && j >= 0 && (bDifferenceNotFound || bCompareAll) && !bBrokenByEsc)
	{
		const int iMaxCounter = 256;
		static int iCounter = iMaxCounter;

		if (!--iCounter)
		{
			iCounter = iMaxCounter;

			bool CancelMessageShown = false;
			if (CheckForEsc(CancelMessageShown))
				break;
		}

		switch (PICompare(&sfiA.ppi[i], &sfiP.ppi[j], nullptr))
		{
			case 0: // Имена совпали - проверяем всё остальное

				if (CompareFiles(sfiA.ppi[i], sfiP.ppi[j], AInfo->CurDir, PInfo->CurDir, ScanDepth))
				{ // И остальное совпало
					sfiA.ppi[i--]->Flags &= ~PPIF_SELECTED;
					sfiP.ppi[j--]->Flags &= ~PPIF_SELECTED;
				}
				else
				{
					bDifferenceNotFound = false;
					sfiA.ppi[i--]->Flags |= PPIF_SELECTED;
					sfiP.ppi[j--]->Flags |= PPIF_SELECTED;
				}

				break;
			case 1: // Элемент sfiA.ppi[i] не имеет одноимённых в sfiP.ppi
				bDifferenceNotFound = false;
				sfiA.ppi[i--]->Flags |= PPIF_SELECTED;
				break;
			case -1: // Элемент sfiP.ppi[j] не имеет одноимённых в sfiA.ppi
				bDifferenceNotFound = false;
				sfiP.ppi[j--]->Flags |= PPIF_SELECTED;
				break;
		}
	}

	if (!bBrokenByEsc)
	{
		// Собственно сравнение окончено. Пометим то, что осталось необработанным в массивах
		if (i >= 0)
		{
			bDifferenceNotFound = false;

			if (bCompareAll)
				for (; i >= 0; i--)
					sfiA.ppi[i]->Flags |= PPIF_SELECTED;
		}

		if (j >= 0)
		{
			bDifferenceNotFound = false;

			if (bCompareAll)
				for (; j >= 0; j--)
					sfiP.ppi[j]->Flags |= PPIF_SELECTED;
		}
	}

	FreePanelIndex(&sfiA);
	FreePanelIndex(&sfiP);
	return bDifferenceNotFound;
}

/****************************************************************************
 ***************************** Exported functions ***************************
 ****************************************************************************/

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

/****************************************************************************
 * Эту функцию плагина FAR вызывает в первую очередь
 ****************************************************************************/
void WINAPI SetStartupInfoW(const PluginStartupInfo *Info)
{
	PsInfo = *Info;
	FSF = *PsInfo.FSF;
	PsInfo.FSF = &FSF;
}

/****************************************************************************
 * Эту функцию плагина FAR вызывает во вторую очередь
 ****************************************************************************/
void WINAPI GetPluginInfoW(PluginInfo *Info)
{
	Info->StructSize=sizeof(*Info);
	Info->Flags=0;
	static const wchar_t *PluginMenuStrings[1];
	PluginMenuStrings[0]=GetMsg(MCompare);
	Info->PluginMenu.Guids=&MenuGuid;
	Info->PluginMenu.Strings=PluginMenuStrings;
	Info->PluginMenu.Count=ARRAYSIZE(PluginMenuStrings);
}

// Own the panel names. Far's variable-length buffers can change size
// between the query and the read, e.g. if the directory was refreshed.
struct panel_snapshot: OwnPanelInfo
{
	panel_snapshot(): OwnPanelInfo{} {}

	bool load(HANDLE const Panel)
	{
		PanelInfo Info{ sizeof(Info) };
		if (!PsInfo.PanelControl(Panel, FCTL_GETPANELINFO, 0, &Info))
			return false;

		PanelType = Info.PanelType;
		Plugin = (Info.Flags & PFLAGS_PLUGIN) != 0;
		const auto Size = PsInfo.PanelControl(Panel, FCTL_GETPANELDIRECTORY, 0, {});
		if (Size < static_cast<intptr_t>(sizeof(FarPanelDirectory)))
			return false;

		const auto Directory = static_cast<FarPanelDirectory*>(allocate(Size));
		Directory->StructSize = sizeof(*Directory);
		const auto Actual = PsInfo.PanelControl(Panel, FCTL_GETPANELDIRECTORY, Size, Directory);
		if (Actual <= 0 || Actual > Size || !Directory->Name)
			return false;

		Path = Directory->Name;
		CurDir = Path.data();
		if (!load_items(Panel, FCTL_GETPANELITEM, Info.ItemsNumber, Items) ||
			!load_items(Panel, FCTL_GETSELECTEDPANELITEM, Info.SelectedItemsNumber, Selected))
			return false;

		PanelItems = Items.data();
		ItemsNumber = Items.size();
		SelectedItems = Selected.data();
		SelectedItemsNumber = Selected.size();
		return true;
	}

#ifndef _WIN32
	// A refresh from inotify during a modal dialog can change panel indices.
	bool still_current(HANDLE const Panel) const
	{
		panel_snapshot Current;
		if (!Current.load(Panel) || ItemsNumber != Current.ItemsNumber || std::wcscmp(CurDir, Current.CurDir))
			return false;

		for (size_t i = 0; i != ItemsNumber; ++i)
		{
			if (std::wcscmp(PanelItems[i].FileName, Current.PanelItems[i].FileName))
				return false;
		}
		return true;
	}
#endif

private:
	void* allocate(size_t const Size)
	{
		if (Size > Capacity)
		{
			Buffer = std::make_unique<char[]>(Size);
			Capacity = Size;
		}
		return Buffer.get();
	}

	bool load_items(HANDLE const Panel, FILE_CONTROL_COMMANDS const Command, size_t const Count, std::vector<PluginPanelItem>& Result)
	{
		Result.reserve(Count);
		for (size_t i = 0; i != Count; ++i)
		{
			const auto Size = PsInfo.PanelControl(Panel, Command, i, {});
			if (Size < static_cast<intptr_t>(sizeof(PluginPanelItem)))
				return false;

			const auto Item = static_cast<PluginPanelItem*>(allocate(Size));
			FarGetPluginPanelItem Request{ sizeof(Request), static_cast<size_t>(Size), Item };
			const auto Actual = PsInfo.PanelControl(Panel, Command, i, &Request);
			if (Actual <= 0 || Actual > Size || !Item->FileName)
				return false;

			auto& Copy = Result.emplace_back(*Item);
			Copy.FileName = Names.emplace_back(Item->FileName).c_str();
			Copy.AlternateFileName = Item->AlternateFileName? Names.emplace_back(Item->AlternateFileName).c_str() : L"";
			Copy.Description = {};
			Copy.Owner = {};
			Copy.CustomColumnData = {};
			Copy.CustomColumnNumber = 0;
			Copy.UserData = {};
		}
		return true;
	}

	std::unique_ptr<char[]> Buffer;
	size_t Capacity{};
	std::wstring Path;
	std::deque<std::wstring> Names;
	std::vector<PluginPanelItem> Items, Selected;
};

/****************************************************************************
 * Основная функция плагина. FAR её вызывает, когда пользователь зовёт плагин
 ****************************************************************************/
HANDLE WINAPI OpenW(const OpenInfo *Info)
{
	panel_snapshot AInfo, PInfo;
	if (!AInfo.load(PANEL_ACTIVE) || !PInfo.load(PANEL_PASSIVE))
		return nullptr;

	// Если панели нефайловые...
	if (AInfo.PanelType != PTYPE_FILEPANEL || PInfo.PanelType != PTYPE_FILEPANEL)
	{
		const wchar_t *MsgItems[] =
		{
			GetMsg(MCmpTitle),
			GetMsg(MFilePanelsRequired),
			GetMsg(MOK)
		};
		PsInfo.Message(&MainGuid, nullptr, FMSG_WARNING, {}, MsgItems, ARRAYSIZE(MsgItems), 1);
		return nullptr;
	}

	// Если не можем показать диалог плагина...
	if (!ShowDialog(AInfo.Plugin || PInfo.Plugin,
	                (AInfo.SelectedItemsNumber && (AInfo.SelectedItems[0].Flags & PPIF_SELECTED)) ||
	                (PInfo.SelectedItemsNumber && (PInfo.SelectedItems[0].Flags & PPIF_SELECTED))))
	{
		return nullptr;
	}

	// Откроем консольный ввод для проверок на Esc...
	HANDLE hScreen = PsInfo.SaveScreen(0, 0, -1, -1);
#ifdef _WIN32
	hConInp = CreateFile(L"CONIN$", GENERIC_READ, FILE_SHARE_READ, {}, OPEN_EXISTING, 0, {});
#endif
	// Определим оптимальную ширину диалога сравнения...
	SMALL_RECT rcFar = {0};

	if (PsInfo.AdvControl(&MainGuid, ACTL_GETFARRECT, 0, &rcFar))
	{
		SHORT X = rcFar.Right - rcFar.Left + 1;

		if ((iTruncLen = X - 20) > MAX_PATH - 2)
			iTruncLen = MAX_PATH - 2;
		else if (iTruncLen <= 0)
			iTruncLen = X > 0? X - X / 4 : 1;
	}
	else
	{
		iTruncLen = 60;
	}

#ifdef _WIN32
	// На время сравнения изменим заголовок консоли ФАРа...
	wchar_t cConsoleTitle[512], cBuffer[MAX_PATH];
	DWORD dwTitleSaved = GetConsoleTitle(cConsoleTitle, ARRAYSIZE(cConsoleTitle));
	lstrcpy(cBuffer, GetMsg(MComparingFiles));
	SetConsoleTitle(cBuffer);
#endif
	// Читаем размер буфера сравнения из настроек...
	{
		PluginSettings settings(MainGuid, PsInfo.SettingsControl);
		bufSize = settings.Get(0, L"CompareBufferSize", 32768);

		if (bufSize < 32768)
			bufSize = 32768;
	}
	ABuf = (char*)malloc(bufSize);
	PBuf = (char*)malloc(bufSize);
	bBrokenByEsc = false;
	nAdds = -1;
	bOpenFail = false;
	bool bDifferenceNotFound = false;
	AFilter = INVALID_HANDLE_VALUE;
	PFilter = INVALID_HANDLE_VALUE;
	PsInfo.FileFilterControl(PANEL_ACTIVE,  FFCTL_CREATEFILEFILTER, FFT_PANEL, &AFilter);
	PsInfo.FileFilterControl(PANEL_PASSIVE, FFCTL_CREATEFILEFILTER, FFT_PANEL, &PFilter);
	PsInfo.FileFilterControl(AFilter, FFCTL_STARTINGTOFILTER, 0, {});
	PsInfo.FileFilterControl(PFilter, FFCTL_STARTINGTOFILTER, 0, {});

	// Теперь можем сравнить объекты на панелях...
	if (ABuf && PBuf && AFilter != INVALID_HANDLE_VALUE && PFilter != INVALID_HANDLE_VALUE)
	{
		bDifferenceNotFound = CompareDirs(&AInfo, &PInfo, true, 0);
	}

	PsInfo.FileFilterControl(AFilter, FFCTL_FREEFILEFILTER, 0, {});
	PsInfo.FileFilterControl(PFilter, FFCTL_FREEFILEFILTER, 0, {});
	free(ABuf);
	free(PBuf);
#ifdef _WIN32
	CloseHandle(hConInp);
#endif
	PsInfo.RestoreScreen(hScreen);

	// Отмечаем файлы и перерисовываем панели. Если нужно показываем сообщение...
#ifndef _WIN32
	if (!bBrokenByEsc && (!AInfo.still_current(PANEL_ACTIVE) || !PInfo.still_current(PANEL_PASSIVE)))
		return nullptr;
#endif
	if (!bBrokenByEsc)
	{
		PsInfo.PanelControl(PANEL_ACTIVE,FCTL_BEGINSELECTION,0,{});

		for (size_t i=0; i<AInfo.ItemsNumber; i++)
		{
			PsInfo.PanelControl(PANEL_ACTIVE, FCTL_SETSELECTION,i,(void *)(AInfo.PanelItems[i].Flags&PPIF_SELECTED));
		}

		PsInfo.PanelControl(PANEL_ACTIVE,FCTL_ENDSELECTION,0,{});
		PsInfo.PanelControl(PANEL_PASSIVE,FCTL_BEGINSELECTION,0,{});

		for (size_t i=0; i<PInfo.ItemsNumber; i++)
		{
			PsInfo.PanelControl(PANEL_PASSIVE, FCTL_SETSELECTION,i,(void *)(PInfo.PanelItems[i].Flags&PPIF_SELECTED));
		}

		PsInfo.PanelControl(PANEL_PASSIVE,FCTL_ENDSELECTION,0,{});
		PsInfo.PanelControl(PANEL_ACTIVE, FCTL_REDRAWPANEL,0,{});
		PsInfo.PanelControl(PANEL_PASSIVE, FCTL_REDRAWPANEL,0,{});

		if (bOpenFail)
		{
			const wchar_t *MsgItems[] =
			{
				GetMsg(MOpenErrorTitle),
				GetMsg(MOpenErrorBody),
				GetMsg(MOK),
			};
			PsInfo.Message(&MainGuid, nullptr, FMSG_WARNING, {}, MsgItems, ARRAYSIZE(MsgItems), 1);
		}

		if (bDifferenceNotFound && Opt.MessageWhenNoDiff)
		{
			const wchar_t *MsgItems[] =
			{
				GetMsg(MNoDiffTitle),
				GetMsg(MNoDiffBody),
				GetMsg(MOK)
			};
			PsInfo.Message(&MainGuid, nullptr, 0, {}, MsgItems, ARRAYSIZE(MsgItems), 1);
		}
	}

#ifdef _WIN32
	// Восстановим заголовок консоли ФАРа...
	if (dwTitleSaved)
		SetConsoleTitle(cConsoleTitle);
#endif

	return nullptr;
}
