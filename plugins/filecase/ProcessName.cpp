#include "FileCase.hpp"

#ifndef _WIN32
#include <cstdio>

#include <fcntl.h>

#include <posix/native_name.hpp>
#endif

#ifdef _WIN32
static const wchar_t PathSeparator = L'\\';
#else
static const wchar_t PathSeparator = L'/';
#endif

// Never overwrites anything
static bool RenameFile(const wchar_t *OldFullName, const wchar_t *NewFullName)
{
#ifdef _WIN32
	return MoveFile(OldFullName,NewFullName) != FALSE;
#elif defined(__APPLE__)
	// Atomically refuse to replace an existing destination, including aliases
	// on case-insensitive volumes. Never use a check-then-rename fallback.
	return renameatx_np(AT_FDCWD, posix::to_native(OldFullName).c_str(), AT_FDCWD, posix::to_native(NewFullName).c_str(), RENAME_EXCL) == 0;
#else
	// "a" and "A" are different files here. No fallback for the file systems without RENAME_NOREPLACE:
	// "check, then rename" can destroy someone's data. The same name is EEXIST, i.e. nothing to do.
	return renameat2(AT_FDCWD, posix::to_native(OldFullName).c_str(), AT_FDCWD, posix::to_native(NewFullName).c_str(), RENAME_NOREPLACE) == 0;
#endif
}

//   Process case conversion of single file\directory
//     ProcessName - convert case of given filename
//                   use all options from `Opt`
//                   Call recurse for subdirectories
void ProcessName(const wchar_t *OldFullName, DWORD FileAttributes)
{
	wchar_t *NewFullName=new wchar_t[lstrlen(OldFullName)+8];
	lstrcpy(NewFullName, OldFullName);

	wchar_t *ExtPtr;

	// Path
	ExtPtr = wcsrchr(NewFullName,PathSeparator);

	if (ExtPtr)
		ExtPtr[1] = 0;
	else
		NewFullName[0] = 0;

	//Name
	ExtPtr=const_cast<wchar_t*>(FSF.PointToName(OldFullName));
	wchar_t *NewName=new wchar_t[lstrlen(ExtPtr)+1];
	lstrcpy(NewName,ExtPtr);

	//Ext
	bool dynExt=true;
	ExtPtr = wcsrchr(NewName,L'.');
	wchar_t *NewExt=nullptr;

	if (ExtPtr)
	{
		ExtPtr[0] = 0; //delete extension from name
		NewExt=new wchar_t[lstrlen(ExtPtr+1)+1];
		lstrcpy(NewExt,ExtPtr+1);
	}
	else
	{
		static wchar_t dummy[1]={};
		NewExt = dummy;
		dynExt = false;
	}

#ifdef _WIN32
	if (*NewExt==0 && (*NewName==0 || (*NewName==L'.' && NewName[1]==0) || (*NewName==L'.' && NewName[1]==L'.' && NewName[2]==0)))
#else
	// "..." is an ordinary name
	if (*NewExt==0 && (*NewName==0 || (*NewName==L'.' && NewName[1]==0)))
#endif
	{
		if (dynExt)
			delete[] NewExt;
		delete[] NewName;
		delete[] NewFullName;
		return;
	}

	//Check need to convert
	int mN = Opt.ConvertMode!=MODE_NONE && (!Opt.SkipMixedCase || !IsCaseMixed(NewName));
	int mE = Opt.ConvertModeExt!=MODE_NONE && (!Opt.SkipMixedCase || !IsCaseMixed(NewExt));

	bool Renamed=false;

	//Case single file\dir
	if ((mN || mE) && (Opt.ProcessDir || (FileAttributes&FILE_ATTRIBUTE_DIRECTORY) == 0))
	{
		if (mN)
			CaseWord(NewName,Opt.ConvertMode);

		if (mE)
			CaseWord(NewExt,Opt.ConvertModeExt);

		lstrcat(NewFullName,NewName);

#ifdef _WIN32
		if (NewExt[0])
#else
		if (dynExt) // The trailing dot is a part of the name
#endif
		{
			lstrcat(NewFullName,L".");
			lstrcat(NewFullName,NewExt);
		}

		Renamed=RenameFile(OldFullName,NewFullName);
	}

	if (dynExt)
		delete[] NewExt;
	delete[] NewName;

	//Recurce to directories
	if (Opt.ProcessSubDir && (FileAttributes&FILE_ATTRIBUTE_DIRECTORY)
#ifndef _WIN32
		// A link can lead anywhere, including its own parent
		&& !(FileAttributes&FILE_ATTRIBUTE_REPARSE_POINT)
#endif
	)
	{
		PluginPanelItem *Items={};
		size_t ItemsNumber=0;

		// The items must have the actual path
		if (PsInfo.GetDirList(Renamed?NewFullName:OldFullName,&Items,&ItemsNumber))
		{
			for (size_t I=0; I < ItemsNumber; I++)
			{
#ifndef _WIN32
				// The list includes all the subdirectories, and the first item is always at the top level.
				// The rest is processed recursively: here these names can be already out of date or come from a link.
				if (FSF.PointToName(Items[I].FileName)-Items[I].FileName != FSF.PointToName(Items[0].FileName)-Items[0].FileName)
					continue;
#endif
				ProcessName(Items[I].FileName,(DWORD)Items[I].FileAttributes);
			}

			PsInfo.FreeDirList(Items, ItemsNumber);
		}
	}

	delete[] NewFullName;
}
