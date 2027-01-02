// Native implementation of the functions declared in posix/windows.h

#include <windows.h>

#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

#ifdef __APPLE__
#include <crt_externs.h>
#endif

static BOOL fail(int Error)
{
	errno = Error;
	return FALSE;
}

// The cleanup must not change the error
static void free_keep_errno(void* Ptr)
{
	const int Error = errno;
	free(Ptr);
	errno = Error;
}

//---------------------------------------------------------------------------
// Strings

static BOOL is_utf8(UINT CodePage)
{
	return CodePage == CP_UTF8 || CodePage == CP_ACP || CodePage == CP_OEMCP;
}

// Same rules as in common/posix/native_name.hpp. Returns the number of bytes consumed.
static size_t decode(const unsigned char* Src, size_t Size, uint32_t* Code, BOOL* IsValid)
{
	const uint32_t First = *Src;
	const size_t Length =
		First < 0x80? 1 :
		First >= 0xC2 && First <= 0xDF? 2 :
		First >= 0xE0 && First <= 0xEF? 3 :
		First >= 0xF0 && First <= 0xF4? 4 :
		0;

	*IsValid = Length && Length <= Size;
	*Code = Length > 1? First & (0x7Fu >> Length) : First;

	for (size_t i = 1; *IsValid && i < Length; ++i)
	{
		*IsValid = (Src[i] & 0xC0) == 0x80;
		*Code = *Code << 6 | (Src[i] & 0x3F);
	}

	// Overlong sequences, surrogates and everything above U+10FFFF
	if (*IsValid && ((Length == 3 && *Code < 0x800) || (Length == 4 && *Code < 0x10000) || (*Code >= 0xD800 && *Code <= 0xDFFF) || *Code > 0x10FFFF))
		*IsValid = FALSE;

	if (*IsValid)
		return Length;

	*Code = 0xDC00 | First;
	return 1;
}

static size_t encode(uint32_t Code, unsigned char* Dest)
{
	if (Code < 0x80)
	{
		Dest[0] = (unsigned char)Code;
		return 1;
	}

	if (Code < 0x800)
	{
		Dest[0] = (unsigned char)(0xC0 | Code >> 6);
		Dest[1] = (unsigned char)(0x80 | (Code & 0x3F));
		return 2;
	}

	if (Code >= 0xDC80 && Code <= 0xDCFF)
	{
		Dest[0] = (unsigned char)(Code & 0xFF);
		return 1;
	}

	if ((Code >= 0xD800 && Code <= 0xDFFF) || Code > 0x10FFFF)
		Code = 0xFFFD;

	if (Code < 0x10000)
	{
		Dest[0] = (unsigned char)(0xE0 | Code >> 12);
		Dest[1] = (unsigned char)(0x80 | (Code >> 6 & 0x3F));
		Dest[2] = (unsigned char)(0x80 | (Code & 0x3F));
		return 3;
	}

	Dest[0] = (unsigned char)(0xF0 | Code >> 18);
	Dest[1] = (unsigned char)(0x80 | (Code >> 12 & 0x3F));
	Dest[2] = (unsigned char)(0x80 | (Code >> 6 & 0x3F));
	Dest[3] = (unsigned char)(0x80 | (Code & 0x3F));
	return 4;
}

int MultiByteToWideChar(UINT CodePage, DWORD Flags, const char* Src, int SrcSize, wchar_t* Dest, int DestSize)
{
	if (!is_utf8(CodePage) || Flags & ~(DWORD)MB_ERR_INVALID_CHARS)
		return fail(EINVAL);

	const unsigned char* Ptr = (const unsigned char*)Src;
	size_t Left = SrcSize < 0? strlen(Src) + 1 : (size_t)SrcSize;
	int Result = 0;

	while (Left)
	{
		uint32_t Code;
		BOOL IsValid;
		const size_t Length = decode(Ptr, Left, &Code, &IsValid);

		if (!IsValid && Flags & MB_ERR_INVALID_CHARS)
			return fail(EILSEQ);

		if (DestSize)
		{
			if (Result == DestSize)
				return fail(ERANGE);
			Dest[Result] = (wchar_t)Code;
		}

		++Result;
		Ptr += Length;
		Left -= Length;
	}

	return Result;
}

int WideCharToMultiByte(UINT CodePage, DWORD Flags, const wchar_t* Src, int SrcSize, char* Dest, int DestSize, const char* DefaultChar, BOOL* UsedDefaultChar)
{
	// As in Windows, these parameters are not applicable to UTF-8
	if (!is_utf8(CodePage) || Flags || DefaultChar || UsedDefaultChar)
		return fail(EINVAL);

	const size_t Size = SrcSize < 0? wcslen(Src) + 1 : (size_t)SrcSize;
	size_t Result = 0;

	for (size_t i = 0; i != Size; ++i)
	{
		unsigned char Buffer[4];
		const size_t Length = encode((uint32_t)Src[i], Buffer);

		if (DestSize)
		{
			if (Length > (size_t)DestSize - Result)
				return fail(ERANGE);
			memcpy(Dest + Result, Buffer, Length);
		}

		Result += Length;
	}

	return (int)Result;
}

char* lf_to_native(const wchar_t* Name)
{
	for (const wchar_t* i = Name; *i; ++i)
	{
		const uint32_t Code = (uint32_t)*i;
		if (Code > 0x10FFFF || (Code >= 0xD800 && Code <= 0xDFFF && !(Code >= 0xDC80 && Code <= 0xDCFF)))
		{
			errno = ENOENT;
			return NULL;
		}
	}

	const int Size = WideCharToMultiByte(CP_UTF8, 0, Name, -1, NULL, 0, NULL, NULL);
	char* Result = (char*)malloc((size_t)Size);
	if (Result)
		WideCharToMultiByte(CP_UTF8, 0, Name, -1, Result, Size, NULL, NULL);
	return Result;
}

wchar_t* lf_from_native(const char* Name)
{
	const int Size = MultiByteToWideChar(CP_UTF8, 0, Name, -1, NULL, 0);
	wchar_t* Result = (wchar_t*)malloc((size_t)Size * sizeof(wchar_t));
	if (Result)
		MultiByteToWideChar(CP_UTF8, 0, Name, -1, Result, Size);
	return Result;
}

// The convention of GetEnvironmentVariable & co: the length, or the required size if the buffer is too small
static DWORD copy_native(const char* Str, wchar_t* Buffer, DWORD Size)
{
	const DWORD Required = (DWORD)MultiByteToWideChar(CP_UTF8, 0, Str, -1, NULL, 0);
	if (Required > Size)
		return Required;

	MultiByteToWideChar(CP_UTF8, 0, Str, -1, Buffer, (int)Size);
	return Required - 1;
}

char* _strupr(char* Str)
{
	for (char* i = Str; *i; ++i)
	{
		if (*i >= 'a' && *i <= 'z')
			*i = (char)(*i - 'a' + 'A');
	}
	return Str;
}

int CompareStringW(LCID Locale, DWORD Flags, const wchar_t* Str1, int Size1, const wchar_t* Str2, int Size2)
{
	(void)Locale;

	if (Flags & ~(DWORD)(NORM_IGNORECASE | SORT_STRINGSORT))
		return fail(EINVAL);

	wchar_t* Copy = (wchar_t*)malloc(((size_t)Size1 + (size_t)Size2 + 2) * sizeof(wchar_t));
	if (!Copy)
		return 0;

	wchar_t* Copy2 = Copy + Size1 + 1;
	wmemcpy(Copy, Str1, (size_t)Size1)[Size1] = L'\0';
	wmemcpy(Copy2, Str2, (size_t)Size2)[Size2] = L'\0';

	if (Flags & NORM_IGNORECASE)
	{
		for (int i = 0; i != Size1; ++i)
			Copy[i] = (wchar_t)towlower((wint_t)Copy[i]);
		for (int i = 0; i != Size2; ++i)
			Copy2[i] = (wchar_t)towlower((wint_t)Copy2[i]);
	}

	const int Result = wcscoll(Copy, Copy2);
	free(Copy);

	// CSTR_LESS_THAN, CSTR_EQUAL, CSTR_GREATER_THAN
	return Result < 0? 1 : Result > 0? 3 : 2;
}

//---------------------------------------------------------------------------
// C runtime

static char* mode_to_native(const wchar_t* Mode, char* Buffer, size_t Size)
{
	size_t i = 0;
	for (; Mode[i] && i + 2 < Size; ++i)
		Buffer[i] = (char)Mode[i];
	// The files must not leak to the programs started by Far
	Buffer[i++] = 'e';
	Buffer[i] = '\0';
	return Buffer;
}

FILE* _wfopen(const wchar_t* Name, const wchar_t* Mode)
{
	char NativeMode[8];
	char* NativeName = lf_to_native(Name);
	FILE* Result = NativeName? fopen(NativeName, mode_to_native(Mode, NativeMode, sizeof(NativeMode))) : NULL;
	free_keep_errno(NativeName);
	return Result;
}

FILE* _wfreopen(const wchar_t* Name, const wchar_t* Mode, FILE* File)
{
	char NativeMode[8];
	char* NativeName = lf_to_native(Name);
	if (!NativeName)
	{
		// freopen always closes the file
		const int Error = errno;
		fclose(File);
		errno = Error;
		return NULL;
	}

	FILE* Result = freopen(NativeName, mode_to_native(Mode, NativeMode, sizeof(NativeMode)), File);
	free_keep_errno(NativeName);
	return Result;
}

FILE* _wpopen(const wchar_t* Command, const wchar_t* Mode)
{
	// Unlike in Windows, there are no text and binary modes here and popen rejects "b"
	if (*Mode != L'r' && *Mode != L'w')
	{
		errno = EINVAL;
		return NULL;
	}

	char* NativeCommand = lf_to_native(Command);
	FILE* Result = NativeCommand? popen(NativeCommand, *Mode == L'r'? "r" : "w") : NULL;
	free_keep_errno(NativeCommand);
	return Result;
}

int _wsystem(const wchar_t* Command)
{
	if (!Command)
		return system(NULL);

	char* NativeCommand = lf_to_native(Command);
	if (!NativeCommand)
		return -1;

	const int Status = system(NativeCommand);
	free_keep_errno(NativeCommand);

	// The exit code, as in Windows, rather than the wait status
	return
		Status == -1? -1 :
		WIFEXITED(Status)? WEXITSTATUS(Status) :
		WIFSIGNALED(Status)? 128 + WTERMSIG(Status) :
		Status;
}

//---------------------------------------------------------------------------
// Environment

char** lf_environ(void)
{
#ifdef __APPLE__
	return *_NSGetEnviron();
#else
	return environ;
#endif
}

DWORD GetEnvironmentVariableW(const wchar_t* Name, wchar_t* Buffer, DWORD Size)
{
	char* NativeName = lf_to_native(Name);
	const char* Value = NativeName? getenv(NativeName) : NULL;
	free(NativeName);

	if (!Value)
		return (DWORD)fail(ENOENT);

	return copy_native(Value, Buffer, Size);
}

BOOL SetEnvironmentVariableW(const wchar_t* Name, const wchar_t* Value)
{
	char* NativeName = lf_to_native(Name);
	char* NativeValue = Value? lf_to_native(Value) : NULL;

	const BOOL Result = NativeName && (!Value || NativeValue) &&
		(NativeValue? setenv(NativeName, NativeValue, 1) : unsetenv(NativeName)) == 0;

	free_keep_errno(NativeName);
	free_keep_errno(NativeValue);
	return Result;
}

//---------------------------------------------------------------------------
// Time

// 100 ns intervals between 1 Jan 1601 and 1 Jan 1970
static const long long EpochDifference = 116444736000000000LL;
static const long long TicksPerSecond = 10000000LL;

static FILETIME ticks_to_filetime(long long Ticks)
{
	const unsigned long long Value = Ticks < 0? 0 : (unsigned long long)Ticks;
	const FILETIME Result = { (DWORD)(Value & 0xFFFFFFFF), (DWORD)(Value >> 32) };
	return Result;
}

static long long filetime_to_ticks(const FILETIME* Time)
{
	return (long long)((unsigned long long)Time->dwHighDateTime << 32 | Time->dwLowDateTime);
}

static FILETIME timespec_to_filetime(struct timespec Time)
{
	return ticks_to_filetime((long long)Time.tv_sec * TicksPerSecond + Time.tv_nsec / 100 + EpochDifference);
}

// Returns the remaining ticks, always positive
static long long split_ticks(long long Ticks, time_t* Seconds)
{
	const long long Unix = Ticks - EpochDifference;
	long long Rest = Unix % TicksPerSecond;
	if (Rest < 0)
		Rest += TicksPerSecond;
	*Seconds = (time_t)((Unix - Rest) / TicksPerSecond);
	return Rest;
}

static struct timespec filetime_to_timespec(const FILETIME* Time)
{
	struct timespec Result;
	const long long Rest = split_ticks(filetime_to_ticks(Time), &Result.tv_sec);
	Result.tv_nsec = (long)(Rest * 100);
	return Result;
}

static void tm_to_systemtime(const struct tm* Tm, int Milliseconds, SYSTEMTIME* Time)
{
	Time->wYear = (WORD)(Tm->tm_year + 1900);
	Time->wMonth = (WORD)(Tm->tm_mon + 1);
	Time->wDayOfWeek = (WORD)Tm->tm_wday;
	Time->wDay = (WORD)Tm->tm_mday;
	Time->wHour = (WORD)Tm->tm_hour;
	Time->wMinute = (WORD)Tm->tm_min;
	// Leap seconds
	Time->wSecond = (WORD)(Tm->tm_sec > 59? 59 : Tm->tm_sec);
	Time->wMilliseconds = (WORD)Milliseconds;
}

void Sleep(DWORD Milliseconds)
{
	struct timespec Time = { (time_t)(Milliseconds / 1000), (long)(Milliseconds % 1000) * 1000000 };
	while (nanosleep(&Time, &Time) == -1 && errno == EINTR)
		;
}

void GetSystemTimeAsFileTime(FILETIME* Time)
{
	struct timespec Now;
	clock_gettime(CLOCK_REALTIME, &Now);
	*Time = timespec_to_filetime(Now);
}

void GetSystemTime(SYSTEMTIME* Time)
{
	FILETIME Now;
	GetSystemTimeAsFileTime(&Now);
	FileTimeToSystemTime(&Now, Time);
}

void GetLocalTime(SYSTEMTIME* Time)
{
	struct timespec Now;
	struct tm Tm;
	clock_gettime(CLOCK_REALTIME, &Now);
	localtime_r(&Now.tv_sec, &Tm);
	tm_to_systemtime(&Tm, (int)(Now.tv_nsec / 1000000), Time);
}

BOOL FileTimeToSystemTime(const FILETIME* FileTime, SYSTEMTIME* SystemTime)
{
	const long long Ticks = filetime_to_ticks(FileTime);
	if (Ticks < 0)
		return fail(EINVAL);

	time_t Seconds;
	struct tm Tm;
	const long long Rest = split_ticks(Ticks, &Seconds);
	if (!gmtime_r(&Seconds, &Tm))
		return FALSE;

	tm_to_systemtime(&Tm, (int)(Rest / 10000), SystemTime);
	return TRUE;
}

BOOL SystemTimeToFileTime(const SYSTEMTIME* SystemTime, FILETIME* FileTime)
{
	struct tm Tm = {0};
	Tm.tm_year = SystemTime->wYear - 1900;
	Tm.tm_mon = SystemTime->wMonth - 1;
	Tm.tm_mday = SystemTime->wDay;
	Tm.tm_hour = SystemTime->wHour;
	Tm.tm_min = SystemTime->wMinute;
	Tm.tm_sec = SystemTime->wSecond;

	// timegm normalises invalid dates, Windows rejects them
	struct tm Normalised = Tm;
	const time_t Seconds = timegm(&Normalised);
	if (SystemTime->wYear < 1601 || SystemTime->wMilliseconds > 999 ||
		Normalised.tm_year != Tm.tm_year || Normalised.tm_mon != Tm.tm_mon || Normalised.tm_mday != Tm.tm_mday ||
		Normalised.tm_hour != Tm.tm_hour || Normalised.tm_min != Tm.tm_min || Normalised.tm_sec != Tm.tm_sec)
		return fail(EINVAL);

	*FileTime = ticks_to_filetime((long long)Seconds * TicksPerSecond + SystemTime->wMilliseconds * 10000LL + EpochDifference);
	return TRUE;
}

BOOL FileTimeToLocalFileTime(const FILETIME* FileTime, FILETIME* LocalFileTime)
{
	// As in Windows, with the current offset rather than the one at that time
	const time_t Now = time(NULL);
	struct tm Tm;
	if (!localtime_r(&Now, &Tm))
		return FALSE;

	*LocalFileTime = ticks_to_filetime(filetime_to_ticks(FileTime) + Tm.tm_gmtoff * TicksPerSecond);
	return TRUE;
}

//---------------------------------------------------------------------------
// Files

// Same rules as in os::fs::get_attributes in far/platform.fs.cpp
static DWORD get_attributes(const char* NativeName, const struct stat* Status)
{
	DWORD Result = 0;

	if (S_ISDIR(Status->st_mode))
		Result |= FILE_ATTRIBUTE_DIRECTORY;
	else if (S_ISLNK(Status->st_mode))
	{
		struct stat Target;
		Result |= FILE_ATTRIBUTE_REPARSE_POINT;
		if (stat(NativeName, &Target) == 0 && S_ISDIR(Target.st_mode))
			Result |= FILE_ATTRIBUTE_DIRECTORY;
	}
	else if (!S_ISREG(Status->st_mode))
		Result |= FILE_ATTRIBUTE_DEVICE;

	if (!S_ISLNK(Status->st_mode) && !(Status->st_mode & (S_IWUSR | S_IWGRP | S_IWOTH)))
		Result |= FILE_ATTRIBUTE_READONLY;

	const char* Slash = strrchr(NativeName, '/');
	const char* Name = Slash? Slash + 1 : NativeName;
	if (*Name == '.' && strcmp(Name, ".") != 0 && strcmp(Name, "..") != 0)
		Result |= FILE_ATTRIBUTE_HIDDEN;
#ifdef __APPLE__
	else if (Status->st_flags & UF_HIDDEN)
		Result |= FILE_ATTRIBUTE_HIDDEN;
#endif

	return Result? Result : FILE_ATTRIBUTE_NORMAL;
}

static FILETIME get_creation_time(const char* NativeName, const struct stat* Status)
{
	const FILETIME None = {0};
#ifdef __APPLE__
	(void)NativeName;
	return Status->st_birthtimespec.tv_sec > 0? timespec_to_filetime(Status->st_birthtimespec) : None;
#else
	struct statx Extended;
	(void)Status;
	if (statx(AT_FDCWD, NativeName, AT_SYMLINK_NOFOLLOW, STATX_BTIME, &Extended) != 0 || !(Extended.stx_mask & STATX_BTIME))
		return None;
	const struct timespec Time = { Extended.stx_btime.tv_sec, Extended.stx_btime.tv_nsec };
	return timespec_to_filetime(Time);
#endif
}

DWORD GetFileAttributesW(const wchar_t* Name)
{
	struct stat Status;
	char* NativeName = lf_to_native(Name);
	const DWORD Result = NativeName && lstat(NativeName, &Status) == 0? get_attributes(NativeName, &Status) : INVALID_FILE_ATTRIBUTES;
	free_keep_errno(NativeName);
	return Result;
}

BOOL lf_get_find_data(const wchar_t* Name, WIN32_FIND_DATAW* Data)
{
	struct stat Status;
	char* NativeName = lf_to_native(Name);
	if (!NativeName || lstat(NativeName, &Status) != 0)
	{
		free_keep_errno(NativeName);
		return FALSE;
	}

	memset(Data, 0, sizeof(*Data));
	Data->dwFileAttributes = get_attributes(NativeName, &Status);
	Data->ftCreationTime = get_creation_time(NativeName, &Status);
#ifdef __APPLE__
	Data->ftLastAccessTime = timespec_to_filetime(Status.st_atimespec);
	Data->ftLastWriteTime = timespec_to_filetime(Status.st_mtimespec);
	Data->ftChangeTime = timespec_to_filetime(Status.st_ctimespec);
#else
	Data->ftLastAccessTime = timespec_to_filetime(Status.st_atim);
	Data->ftLastWriteTime = timespec_to_filetime(Status.st_mtim);
	Data->ftChangeTime = timespec_to_filetime(Status.st_ctim);
#endif

	if (!S_ISDIR(Status.st_mode))
	{
		Data->nFileSizeLow = (DWORD)((unsigned long long)Status.st_size & 0xFFFFFFFF);
		Data->nFileSizeHigh = (DWORD)((unsigned long long)Status.st_size >> 32);
	}

	// Trailing slashes are not a part of the name
	size_t End = wcslen(Name);
	while (End > 1 && Name[End - 1] == L'/')
		--End;
	size_t Begin = End;
	while (Begin && Name[Begin - 1] != L'/')
		--Begin;
	// A name cannot be longer than 255 bytes, otherwise lstat would have failed
	wcsncpy(Data->cFileName, Name + Begin, End - Begin < MAX_PATH? End - Begin : MAX_PATH - 1);

	free(NativeName);
	return TRUE;
}

BOOL lf_set_file_times(const wchar_t* Name, const FILETIME* LastAccessTime, const FILETIME* LastWriteTime)
{
	const struct timespec Omit = { 0, UTIME_OMIT };
	const struct timespec Times[] =
	{
		LastAccessTime? filetime_to_timespec(LastAccessTime) : Omit,
		LastWriteTime? filetime_to_timespec(LastWriteTime) : Omit,
	};

	char* NativeName = lf_to_native(Name);
	const BOOL Result = NativeName && utimensat(AT_FDCWD, NativeName, Times, 0) == 0;
	free_keep_errno(NativeName);
	return Result;
}

BOOL SetFileAttributesW(const wchar_t* Name, DWORD Attributes)
{
	const DWORD Current = GetFileAttributesW(Name);
	if (Current == INVALID_FILE_ATTRIBUTES)
		return FALSE;

	// Only the read-only attribute can be changed. Do not pretend that the others have been set.
	if (Attributes & ~(Current | FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_NORMAL | FILE_ATTRIBUTE_ARCHIVE))
		return fail(ENOTSUP);

	struct stat Status;
	char* NativeName = lf_to_native(Name);
	BOOL Result = NativeName && stat(NativeName, &Status) == 0;

	if (Result)
	{
		const mode_t AnyWrite = S_IWUSR | S_IWGRP | S_IWOTH;
		const mode_t Mode = Status.st_mode & 07777;
		const mode_t NewMode =
			Attributes & FILE_ATTRIBUTE_READONLY? Mode & ~AnyWrite :
			Mode & AnyWrite? Mode :
			Mode | S_IWUSR;

		Result = NewMode == Mode || chmod(NativeName, NewMode) == 0;
	}

	free_keep_errno(NativeName);
	return Result;
}

BOOL CreateDirectoryW(const wchar_t* Name, void* SecurityAttributes)
{
	(void)SecurityAttributes;
	char* NativeName = lf_to_native(Name);
	const BOOL Result = NativeName && mkdir(NativeName, 0777) == 0;
	free_keep_errno(NativeName);
	return Result;
}

BOOL RemoveDirectoryW(const wchar_t* Name)
{
	char* NativeName = lf_to_native(Name);
	const BOOL Result = NativeName && rmdir(NativeName) == 0;
	free_keep_errno(NativeName);
	return Result;
}

BOOL DeleteFileW(const wchar_t* Name)
{
	char* NativeName = lf_to_native(Name);
	const BOOL Result = NativeName && unlink(NativeName) == 0;
	free_keep_errno(NativeName);
	return Result;
}

static BOOL copy_data(int From, int To)
{
	char Buffer[65536];

	for (;;)
	{
		const ssize_t Read = read(From, Buffer, sizeof(Buffer));
		if (!Read)
			return TRUE;

		if (Read < 0)
		{
			if (errno == EINTR)
				continue;
			return FALSE;
		}

		for (ssize_t Done = 0; Done != Read;)
		{
			const ssize_t Written = write(To, Buffer + Done, (size_t)(Read - Done));
			if (Written >= 0)
				Done += Written;
			else if (errno != EINTR)
				return FALSE;
		}
	}
}

static BOOL copy_file(const char* From, const char* To, BOOL FailIfExists)
{
	struct stat FromStatus, ToStatus;

	// Do not hang on FIFO
	const int Source = open(From, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
	if (Source == -1)
		return FALSE;

	int Error = 0;
	int Target = -1;
	BOOL Created = FALSE;

	if (fstat(Source, &FromStatus) != 0)
		Error = errno;
	else if (!S_ISREG(FromStatus.st_mode))
		Error = S_ISDIR(FromStatus.st_mode)? EISDIR : ENOTSUP;
	else
	{
		Target = open(To, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, FromStatus.st_mode & 0777);
		Created = Target != -1;

		// No O_TRUNC: it can be the same file
		if (Target == -1 && errno == EEXIST && !FailIfExists)
			Target = open(To, O_WRONLY | O_CLOEXEC | O_NONBLOCK);

		if (Target == -1 || fstat(Target, &ToStatus) != 0)
			Error = errno;
		else if (!S_ISREG(ToStatus.st_mode))
			Error = ENOTSUP;
		else if (FromStatus.st_dev == ToStatus.st_dev && FromStatus.st_ino == ToStatus.st_ino)
			Error = EBUSY;
		else if ((!Created && ftruncate(Target, 0) != 0) || !copy_data(Source, Target))
			Error = errno;
		else
		{
			// CopyFile preserves the time. It is not always possible and is not a reason to fail.
#ifdef __APPLE__
			const struct timespec Times[] = { FromStatus.st_atimespec, FromStatus.st_mtimespec };
#else
			const struct timespec Times[] = { FromStatus.st_atim, FromStatus.st_mtim };
#endif
			(void)futimens(Target, Times);
		}
	}

	// Delayed write errors
	if (Target != -1 && close(Target) != 0 && !Error)
		Error = errno;

	close(Source);

	if (Error && Created)
		unlink(To);

	return Error? fail(Error) : TRUE;
}

BOOL CopyFileW(const wchar_t* From, const wchar_t* To, BOOL FailIfExists)
{
	char* NativeFrom = lf_to_native(From);
	char* NativeTo = lf_to_native(To);
	const BOOL Result = NativeFrom && NativeTo && copy_file(NativeFrom, NativeTo, FailIfExists);
	free_keep_errno(NativeFrom);
	free_keep_errno(NativeTo);
	return Result;
}

static BOOL rename_no_replace(const char* From, const char* To)
{
#ifdef __APPLE__
	const int Result = renamex_np(From, To, RENAME_EXCL);
#else
	const int Result = renameat2(AT_FDCWD, From, AT_FDCWD, To, RENAME_NOREPLACE);
#endif
	if (Result == 0)
		return TRUE;

	if (errno == EEXIST)
	{
		// Changing the case on a case-insensitive file system
		struct stat FromStatus, ToStatus;
		if (strcasecmp(From, To) == 0 && lstat(From, &FromStatus) == 0 && lstat(To, &ToStatus) == 0 &&
			FromStatus.st_dev == ToStatus.st_dev && FromStatus.st_ino == ToStatus.st_ino)
			return rename(From, To) == 0;

		return fail(EEXIST);
	}

	// Not every file system supports it
	if (errno != EINVAL && errno != ENOSYS && errno != ENOTSUP)
		return FALSE;

	struct stat Status;
	if (lstat(To, &Status) == 0)
		return fail(EEXIST);

	return rename(From, To) == 0;
}

BOOL MoveFileExW(const wchar_t* From, const wchar_t* To, DWORD Flags)
{
	if (Flags & MOVEFILE_DELAY_UNTIL_REBOOT)
		return fail(ENOTSUP);

	char* NativeFrom = lf_to_native(From);
	char* NativeTo = lf_to_native(To);
	BOOL Result = NativeFrom && NativeTo;

	if (Result)
	{
		Result = Flags & MOVEFILE_REPLACE_EXISTING? rename(NativeFrom, NativeTo) == 0 : rename_no_replace(NativeFrom, NativeTo);

		// As in Windows, only files can be moved to another file system
		if (!Result && errno == EXDEV && Flags & MOVEFILE_COPY_ALLOWED)
			Result = copy_file(NativeFrom, NativeTo, !(Flags & MOVEFILE_REPLACE_EXISTING)) && unlink(NativeFrom) == 0;
	}

	free_keep_errno(NativeFrom);
	free_keep_errno(NativeTo);
	return Result;
}

BOOL ReplaceFileW(const wchar_t* Replaced, const wchar_t* Replacement, const wchar_t* Backup, DWORD Flags, void* Exclude, void* Reserved)
{
	// The flags only control the merging of ACLs and attributes, there is nothing to merge here
	(void)Flags;
	(void)Exclude;
	(void)Reserved;

	struct stat Status;
	char* NativeReplaced = lf_to_native(Replaced);
	char* NativeReplacement = lf_to_native(Replacement);
	char* NativeBackup = Backup? lf_to_native(Backup) : NULL;

	BOOL Result = NativeReplaced && NativeReplacement && (!Backup || NativeBackup) &&
		lstat(NativeReplaced, &Status) == 0 && lstat(NativeReplacement, &Status) == 0;

	if (Result && NativeBackup)
		Result = rename(NativeReplaced, NativeBackup) == 0;

	if (Result)
	{
		Result = rename(NativeReplacement, NativeReplaced) == 0;
		if (!Result && NativeBackup)
		{
			const int Error = errno;
			(void)!rename(NativeBackup, NativeReplaced);
			errno = Error;
		}
	}

	free_keep_errno(NativeReplaced);
	free_keep_errno(NativeReplacement);
	free_keep_errno(NativeBackup);
	return Result;
}

DWORD GetCurrentDirectoryW(DWORD Size, wchar_t* Buffer)
{
	char* Name = getcwd(NULL, 0);
	if (!Name)
		return 0;

	const DWORD Result = copy_native(Name, Buffer, Size);
	free(Name);
	return Result;
}

BOOL SetCurrentDirectoryW(const wchar_t* Name)
{
	char* NativeName = lf_to_native(Name);
	const BOOL Result = NativeName && chdir(NativeName) == 0;
	free_keep_errno(NativeName);
	return Result;
}

DWORD SearchPathW(const wchar_t* Path, const wchar_t* Name, const wchar_t* Extension, DWORD Size, wchar_t* Buffer, wchar_t** FilePart)
{
	char* NativeName = lf_to_native(Name);
	char* NativeExtension = Extension? lf_to_native(Extension) : NULL;
	char* NativePath = Path? lf_to_native(Path) : strdup(getenv("PATH")? getenv("PATH") : "");
	DWORD Result = 0;
	int Error = ENOENT;

	if (NativeName && *NativeName && NativePath && (!Extension || NativeExtension))
	{
		const char* Slash = strrchr(NativeName, '/');
		const char* Suffix = NativeExtension && !strchr(Slash? Slash : NativeName, '.')? NativeExtension : "";
		const char* Next = *NativeName == '/'? "" : NativePath;

		while (Next && !Result)
		{
			const size_t Length = strcspn(Next, ":");
			const size_t FullSize = Length + strlen(NativeName) + strlen(Suffix) + 3;
			char* Full = (char*)malloc(FullSize);
			if (!Full)
				break;

			if (*NativeName == '/')
				snprintf(Full, FullSize, "%s%s", NativeName, Suffix);
			else if (Length)
				snprintf(Full, FullSize, "%.*s/%s%s", (int)Length, Next, NativeName, Suffix);
			else
				// An empty item is the current directory
				snprintf(Full, FullSize, "./%s%s", NativeName, Suffix);

			struct stat Status;
			if (stat(Full, &Status) == 0 && !S_ISDIR(Status.st_mode))
			{
				Result = copy_native(Full, Buffer, Size);
				if (Result >= Size)
				{
					Result = 0;
					Error = ERANGE;
				}
				else
					*FilePart = wcsrchr(Buffer, L'/') + 1;
			}

			free(Full);
			if (Error == ERANGE)
				break;
			Next = Next[Length]? Next + Length + 1 : NULL;
		}
	}

	free(NativeName);
	free(NativeExtension);
	free(NativePath);

	if (!Result)
		errno = Error;
	return Result;
}

//---------------------------------------------------------------------------
// UUID

int UuidCreate(GUID* Uuid)
{
	if (getentropy(Uuid, sizeof(*Uuid)) != 0)
		return errno;

	// Version 4, variant 1
	Uuid->Data3 = (uint16_t)((Uuid->Data3 & 0x0FFF) | 0x4000);
	Uuid->Data4[0] = (uint8_t)((Uuid->Data4[0] & 0x3F) | 0x80);
	return RPC_S_OK;
}

int UuidToStringA(const GUID* Uuid, unsigned char** Str)
{
	// The source can be a Lua string, do not rely on its alignment
	GUID Copy;
	memcpy(&Copy, Uuid, sizeof(Copy));

	const size_t Size = 36 + 1;
	char* Result = (char*)malloc(Size);
	if (!Result)
		return ENOMEM;

	snprintf(Result, Size, "%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x",
		(unsigned)Copy.Data1, (unsigned)Copy.Data2, (unsigned)Copy.Data3,
		Copy.Data4[0], Copy.Data4[1], Copy.Data4[2], Copy.Data4[3], Copy.Data4[4], Copy.Data4[5], Copy.Data4[6], Copy.Data4[7]);

	*Str = (unsigned char*)Result;
	return RPC_S_OK;
}

int UuidFromStringA(const unsigned char* Str, GUID* Uuid)
{
	uint8_t Bytes[16];
	size_t Digits = 0;

	for (size_t i = 0; i != 36; ++i)
	{
		const unsigned char Char = Str[i];

		if (i == 8 || i == 13 || i == 18 || i == 23)
		{
			if (Char != '-')
				return EINVAL;
			continue;
		}

		const int Digit =
			Char >= '0' && Char <= '9'? Char - '0' :
			Char >= 'a' && Char <= 'f'? Char - 'a' + 10 :
			Char >= 'A' && Char <= 'F'? Char - 'A' + 10 :
			-1;

		// Including the terminating null character
		if (Digit < 0)
			return EINVAL;

		Bytes[Digits / 2] = (uint8_t)(Digits % 2? Bytes[Digits / 2] << 4 | Digit : Digit);
		++Digits;
	}

	if (Str[36])
		return EINVAL;

	Uuid->Data1 = (uint32_t)Bytes[0] << 24 | (uint32_t)Bytes[1] << 16 | (uint32_t)Bytes[2] << 8 | Bytes[3];
	Uuid->Data2 = (uint16_t)(Bytes[4] << 8 | Bytes[5]);
	Uuid->Data3 = (uint16_t)(Bytes[6] << 8 | Bytes[7]);
	memcpy(Uuid->Data4, Bytes + 8, 8);
	return RPC_S_OK;
}

int RpcStringFreeA(unsigned char** Str)
{
	free(*Str);
	*Str = NULL;
	return RPC_S_OK;
}

//---------------------------------------------------------------------------
// Modules

DWORD lf_get_own_file_name(wchar_t* Buffer, DWORD Size)
{
	static const char Anchor = 0;
	Dl_info Info;
	if (!dladdr(&Anchor, &Info) || !Info.dli_fname)
		return 0;

	// It is the name passed to dlopen. Links must not be resolved unless there is no other way to get the full name.
	char* FullName = *Info.dli_fname == '/'? strdup(Info.dli_fname) : realpath(Info.dli_fname, NULL);
	if (!FullName)
		return 0;

	const DWORD Result = copy_native(FullName, Buffer, Size);
	free(FullName);
	return Result;
}

HMODULE GetModuleHandleW(const wchar_t* Name)
{
	char* NativeName = lf_to_native(Name);
	void* Module = NativeName? dlopen(NativeName, RTLD_NOW | RTLD_LOCAL | RTLD_NOLOAD) : NULL;
	free(NativeName);

	// The caller does not own it
	if (Module)
		dlclose(Module);

	return (HMODULE)Module;
}

FARPROC GetProcAddress(HMODULE Module, const char* Name)
{
	return (FARPROC)(intptr_t)dlsym(Module, Name);
}

//---------------------------------------------------------------------------
// Synchronisation

void InitializeCriticalSection(CRITICAL_SECTION* Section)
{
	pthread_mutexattr_t Attributes;
	pthread_mutexattr_init(&Attributes);
	pthread_mutexattr_settype(&Attributes, PTHREAD_MUTEX_RECURSIVE);
	pthread_mutex_init(Section, &Attributes);
	pthread_mutexattr_destroy(&Attributes);
}

typedef struct timer_queue timer_queue;

typedef struct timer
{
	struct timer* Next;
	pthread_t Thread;
	pthread_mutex_t Mutex;
	pthread_cond_t Condition;
	WAITORTIMERCALLBACK Callback;
	void* Parameter;
	DWORD DueTime;
	DWORD Period;
	// Increased on every change, so the thread knows that it has to start over
	unsigned Generation;
	BOOL Stop;
} timer;

// Queues are only accessed from the main thread
struct timer_queue
{
	timer* First;
};

static struct timespec monotonic_now(void)
{
	struct timespec Result;
	clock_gettime(CLOCK_MONOTONIC, &Result);
	return Result;
}

static struct timespec add_milliseconds(struct timespec Time, DWORD Milliseconds)
{
	Time.tv_sec += (time_t)(Milliseconds / 1000);
	Time.tv_nsec += (long)(Milliseconds % 1000) * 1000000;
	if (Time.tv_nsec >= 1000000000)
	{
		Time.tv_nsec -= 1000000000;
		++Time.tv_sec;
	}
	return Time;
}

static BOOL is_earlier(struct timespec Time1, struct timespec Time2)
{
	return Time1.tv_sec != Time2.tv_sec? Time1.tv_sec < Time2.tv_sec : Time1.tv_nsec < Time2.tv_nsec;
}

static void wait_until(timer* Timer, struct timespec Deadline)
{
#ifdef __APPLE__
	// There is no pthread_condattr_setclock in Darwin
	const struct timespec Now = monotonic_now();
	struct timespec Left = { Deadline.tv_sec - Now.tv_sec, Deadline.tv_nsec - Now.tv_nsec };
	if (Left.tv_nsec < 0)
	{
		Left.tv_nsec += 1000000000;
		--Left.tv_sec;
	}
	if (Left.tv_sec >= 0)
		pthread_cond_timedwait_relative_np(&Timer->Condition, &Timer->Mutex, &Left);
#else
	pthread_cond_timedwait(&Timer->Condition, &Timer->Mutex, &Deadline);
#endif
}

static void* timer_thread(void* Parameter)
{
	timer* Timer = (timer*)Parameter;

	pthread_mutex_lock(&Timer->Mutex);

	while (!Timer->Stop)
	{
		const unsigned Generation = Timer->Generation;
		struct timespec Deadline = add_milliseconds(monotonic_now(), Timer->DueTime);

		while (!Timer->Stop && Timer->Generation == Generation)
		{
			if (is_earlier(monotonic_now(), Deadline))
			{
				wait_until(Timer, Deadline);
				continue;
			}

			// The callback can block, e.g. on the message queue of Far
			pthread_mutex_unlock(&Timer->Mutex);
			Timer->Callback(Timer->Parameter, TRUE);
			pthread_mutex_lock(&Timer->Mutex);

			// Do not try to catch up after a delay
			Deadline = add_milliseconds(Deadline, Timer->Period);
			if (is_earlier(Deadline, monotonic_now()))
				Deadline = add_milliseconds(monotonic_now(), Timer->Period);
		}
	}

	pthread_mutex_unlock(&Timer->Mutex);
	return NULL;
}

static void stop_timer(timer* Timer)
{
	pthread_mutex_lock(&Timer->Mutex);
	Timer->Stop = TRUE;
	pthread_cond_signal(&Timer->Condition);
	pthread_mutex_unlock(&Timer->Mutex);

	pthread_join(Timer->Thread, NULL);
	pthread_cond_destroy(&Timer->Condition);
	pthread_mutex_destroy(&Timer->Mutex);
	free(Timer);
}

HANDLE CreateTimerQueue(void)
{
	return calloc(1, sizeof(timer_queue));
}

BOOL DeleteTimerQueueEx(HANDLE Queue, HANDLE Event)
{
	(void)Event;
	timer_queue* TimerQueue = (timer_queue*)Queue;

	while (TimerQueue->First)
	{
		timer* Timer = TimerQueue->First;
		TimerQueue->First = Timer->Next;
		stop_timer(Timer);
	}

	free(TimerQueue);
	return TRUE;
}

BOOL CreateTimerQueueTimer(HANDLE* Result, HANDLE Queue, WAITORTIMERCALLBACK Callback, void* Parameter, DWORD DueTime, DWORD Period, ULONG Flags)
{
	(void)Flags;
	timer* Timer = (timer*)calloc(1, sizeof(timer));
	if (!Timer)
		return FALSE;

	Timer->Callback = Callback;
	Timer->Parameter = Parameter;
	Timer->DueTime = DueTime;
	Timer->Period = Period;

	pthread_condattr_t Attributes;
	pthread_condattr_init(&Attributes);
#ifndef __APPLE__
	pthread_condattr_setclock(&Attributes, CLOCK_MONOTONIC);
#endif
	pthread_cond_init(&Timer->Condition, &Attributes);
	pthread_condattr_destroy(&Attributes);
	pthread_mutex_init(&Timer->Mutex, NULL);

	// Signals are for the threads of Far
	sigset_t All, Previous;
	sigfillset(&All);
	pthread_sigmask(SIG_SETMASK, &All, &Previous);
	const int Error = pthread_create(&Timer->Thread, NULL, timer_thread, Timer);
	pthread_sigmask(SIG_SETMASK, &Previous, NULL);

	if (Error)
	{
		pthread_cond_destroy(&Timer->Condition);
		pthread_mutex_destroy(&Timer->Mutex);
		free(Timer);
		return fail(Error);
	}

	timer_queue* TimerQueue = (timer_queue*)Queue;
	Timer->Next = TimerQueue->First;
	TimerQueue->First = Timer;
	*Result = Timer;
	return TRUE;
}

BOOL ChangeTimerQueueTimer(HANDLE Queue, HANDLE Handle, ULONG DueTime, ULONG Period)
{
	(void)Queue;
	timer* Timer = (timer*)Handle;
	pthread_mutex_lock(&Timer->Mutex);
	Timer->DueTime = DueTime;
	Timer->Period = Period;
	++Timer->Generation;
	pthread_cond_signal(&Timer->Condition);
	pthread_mutex_unlock(&Timer->Mutex);
	return TRUE;
}

BOOL DeleteTimerQueueTimer(HANDLE Queue, HANDLE Handle, HANDLE Event)
{
	(void)Event;
	for (timer** i = &((timer_queue*)Queue)->First; *i; i = &(*i)->Next)
	{
		if (*i == Handle)
		{
			timer* Timer = *i;
			*i = Timer->Next;
			stop_timer(Timer);
			return TRUE;
		}
	}

	return fail(EINVAL);
}

//---------------------------------------------------------------------------

void OutputDebugStringW(const wchar_t* Str)
{
	char* NativeStr = lf_to_native(Str);
	if (NativeStr)
		syslog(LOG_USER | LOG_DEBUG, "%s", NativeStr);
	free(NativeStr);
}
