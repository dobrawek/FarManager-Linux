#include "Proclist.hpp"
#include "Proclng.hpp"
#include "guid.hpp"

#ifdef _WIN32
#include <smart_ptr.hpp>
#else
#include <posix/native_name.hpp>

#include <cerrno>
#endif

const wchar_t* GetMsg(int MsgId)
{
	return PsInfo.GetMsg(&MainGuid, MsgId);
}

void ConvertDate(const FILETIME& ft, wchar_t* DateText, wchar_t* TimeText)
{
	if (ft.dwHighDateTime == 0 && ft.dwLowDateTime == 0)
	{
		if (DateText)
			*DateText = 0;

		if (TimeText)
			*TimeText = 0;

		return;
	}

#ifdef _WIN32
	FILETIME ct;
	FileTimeToLocalFileTime(&ft, &ct);

	SYSTEMTIME st;
	FileTimeToSystemTime(&ct, &st);

	if (TimeText)
		GetTimeFormat(LOCALE_USER_DEFAULT, 0, &st, {}, TimeText, MAX_DATETIME);

	if (DateText)
		GetDateFormat(LOCALE_USER_DEFAULT, 0, &st, {}, DateText, MAX_DATETIME);
#else
	const auto Time = static_cast<time_t>(((static_cast<uint64_t>(ft.dwHighDateTime) << 32 | ft.dwLowDateTime) / 10'000'000) - 11'644'473'600);
	tm Local{};
	localtime_r(&Time, &Local);

	if (TimeText && !std::wcsftime(TimeText, MAX_DATETIME, L"%H:%M:%S", &Local))
		*TimeText = 0;

	if (DateText && !std::wcsftime(DateText, MAX_DATETIME, L"%Y-%m-%d", &Local))
		*DateText = 0;
#endif
}

#ifndef _WIN32
int WinError()
{
	const auto Buffer = posix::from_native(std::system_category().message(errno));
#else
int WinError(const wchar_t* pSourceModule)
{
	local_ptr<wchar_t> SysBuffer;
	const auto LastError = GetLastError();

	std::wstring Buffer;

	if (const auto Size = FormatMessage(
		(pSourceModule? FORMAT_MESSAGE_FROM_HMODULE : FORMAT_MESSAGE_FROM_SYSTEM) | FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_IGNORE_INSERTS,
		pSourceModule? GetModuleHandle(pSourceModule) : nullptr,
		LastError,
		0,
		reinterpret_cast<wchar_t*>(&std::out_ptr(SysBuffer)), 0, {}))
	{
		Buffer = { SysBuffer.get(), Size };
	}
	else
	{
		Buffer = far::format(L"Error 0x{0:08X}"sv, LastError);
	}

	Buffer.resize(Buffer.find_last_not_of(L"\r\n") + 1);
#endif

	const wchar_t* items[]
	{
		GetMsg(MError),
		Buffer.c_str(),
		GetMsg(MOk),
	};

	return Message(FMSG_WARNING, {}, items, std::size(items));
}
