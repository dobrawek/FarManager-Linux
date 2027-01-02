#include "Proclist.hpp"

#ifndef _WIN32

#include <posix/native_name.hpp>

#include <cerrno>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

handle CreateInfoFile(const std::wstring& Name, bool const New)
{
	// The command line, paths and so on are not for everyone.
	// Do not follow links and do not hang on named pipes: the directory can be shared.
	const auto File = open(posix::to_native(Name).c_str(), O_WRONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK | (New? O_EXCL : 0), S_IRUSR | S_IWUSR);
	if (File < 0)
		return {};

	struct stat Status;
	if (!fstat(File, &Status) && S_ISREG(Status.st_mode) && !ftruncate(File, 0))
	{
		if (const auto Stream = fdopen(File, "wb"))
			return handle(Stream);
	}

	const auto Error = errno;
	close(File);
	errno = Error;
	return {};
}

bool CloseInfoFile(handle& File)
{
	const auto Stream = static_cast<std::FILE*>(File.release());
	const auto HasErrors = std::ferror(Stream) != 0;
	return !std::fclose(Stream) && !HasErrors;
}

// UTF-8. Returns the number of characters, not bytes, because it is used for alignment.
size_t WriteToFile(HANDLE File, const std::wstring_view& Str)
{
	std::string Buffer;
	Buffer.reserve(Str.size());

	for (const auto i: Str)
	{
		const auto Code = static_cast<uint32_t>(i);

		if (Code >= 0xDC80 && Code <= 0xDCFF) // See native_name.hpp
			Buffer.push_back(static_cast<char>(Code & 0xFF));
		else
			posix::append_utf8(Buffer, posix::is_code_point(Code)? Code : 0xFFFD);
	}

	return std::fwrite(Buffer.data(), 1, Buffer.size(), static_cast<std::FILE*>(File)) == Buffer.size()? Str.size() : 0;
}

#else

size_t WriteToFile(HANDLE File, const std::wstring_view& Str)
{
	DWORD Written;
	if (!WriteFile(File, Str.data(), static_cast<DWORD>(Str.size() * sizeof(wchar_t)), &Written, {}))
		return 0;

	return Written / sizeof(wchar_t);
}

#endif

size_t WriteToFile(HANDLE File, wchar_t Char)
{
	// BUGBUG this is mental
	return WriteToFile(File, std::wstring_view{ &Char, 1 });
}
