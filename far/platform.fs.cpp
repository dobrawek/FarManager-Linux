/*
platform.fs.cpp

*/
/*
Copyright © 2017 Far Group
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
#include "platform.fs.hpp"

// Internal:
#ifdef _WIN32
#include "cvtname.hpp"
#include "drivemix.hpp"
#include "elevation.hpp"
#include "flink.hpp"
#include "pathmix.hpp"
#include "string_utils.hpp"
#include "strmix.hpp"
#include "exception.hpp"
#include "exception_handler.hpp"
#include "mix.hpp"
#include "log.hpp"
#else
#include "string_utils.hpp"
#include "exception.hpp"
#include "mix.hpp"
#endif

// Platform:
#include "platform.hpp"
#include "platform.imports.hpp"
#ifdef _WIN32
#include "platform.reg.hpp"
#include "platform.version.hpp"
#else
#include "platform.terminal.hpp"
#endif

// Common:
#include "common.hpp"
#include "common/algorithm.hpp"
#include "common/scope_exit.hpp"
#include "common/string_utils.hpp"
#include "common/uuid.hpp"

// External:

#ifdef _WIN32
#include <share.h>
#else
#include <pwd.h>
#include <sys/ioctl.h>
#include <sys/statvfs.h>
#include <sys/xattr.h>
#ifdef __APPLE__
#include "platform.fs.macos.hpp"
#include <libproc.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/acl.h>
#include <sys/attr.h>
#include <sys/disk.h>
#include <sys/mount.h>

// The same fields, but the names predate POSIX.1-2008
#define st_atim st_atimespec
#define st_mtim st_mtimespec
#define st_ctim st_ctimespec
#else
#include <linux/fs.h>
#include <sys/sysmacros.h>
#endif
#endif

//----------------------------------------------------------------------------

#ifdef _WIN32
namespace
{
	class i_find_file_handle_impl
	{
	public:
		virtual ~i_find_file_handle_impl() = 0;
	};

	i_find_file_handle_impl::~i_find_file_handle_impl() = default;

	class far_find_file_handle_impl final: public i_find_file_handle_impl
	{
	public:
		os::fs::file Object;
		block_ptr<BYTE> BufferBase;
		block_ptr<BYTE> Buffer2;
		ULONG NextOffset{};
		bool Extended{};
		bool ReadDone{};
	};

	class os_find_file_handle_impl final: public i_find_file_handle_impl, public os::fs::find_handle
	{
		using os::fs::find_handle::find_handle;
	};

	DWORD SHErrorToWinError(DWORD const SHError)
	{
		switch (SHError)
		{
		// https://docs.microsoft.com/en-us/windows/win32/api/shellapi/nf-shellapi-shfileoperationw
		// To examine the nonzero values for troubleshooting purposes, they largely map to those defined in Winerror.h.
		// However, several of its possible return values are based on pre-Win32 error codes, which in some cases
		// overlap the later Winerror.h values without matching their meaning. Those particular values are detailed here,
		// and for these specific values only these meanings should be accepted over the Winerror.h codes.

		case 0x71:    return ERROR_ALREADY_EXISTS;    // DE_SAMEFILE            The source and destination files are the same file.
		case 0x72:    return ERROR_INVALID_PARAMETER; // DE_MANYSRC1DEST        Multiple file paths were specified in the source buffer, but only one destination file path.
		case 0x73:    return ERROR_NOT_SAME_DEVICE;   // DE_DIFFDIR             Rename operation was specified but the destination path is a different directory. Use the move operation instead.
		case 0x74:    return ERROR_INVALID_PARAMETER; // DE_ROOTDIR             The source is a root directory, which cannot be moved or renamed.
		case 0x75:    return ERROR_CANCELLED;         // DE_OPCANCELLED         The operation was canceled by the user, or silently canceled if the appropriate flags were supplied to SHFileOperation.
		case 0x76:    return ERROR_BAD_PATHNAME;      // DE_DESTSUBTREE         The destination is a subtree of the source.
		case 0x78:    return ERROR_ACCESS_DENIED;     // DE_ACCESSDENIEDSRC     Security settings denied access to the source.
		case 0x79:    return ERROR_BUFFER_OVERFLOW;   // DE_PATHTOODEEP         The source or destination path exceeded or would exceed MAX_PATH.
		case 0x7A:    return ERROR_INVALID_PARAMETER; // DE_MANYDEST            The operation involved multiple destination paths, which can fail in the case of a move operation.
		case 0x7C:    return ERROR_BAD_PATHNAME;      // DE_INVALIDFILES        The path in the source or destination or both was invalid.
		case 0x7D:    return ERROR_INVALID_PARAMETER; // DE_DESTSAMETREE        The source and destination have the same parent folder.
		case 0x7E:    return ERROR_ALREADY_EXISTS;    // DE_FLDDESTISFILE       The destination path is an existing file.
		case 0x80:    return ERROR_ALREADY_EXISTS;    // DE_FILEDESTISFLD       The destination path is an existing folder.
		case 0x81:    return ERROR_BUFFER_OVERFLOW;   // DE_FILENAMETOOLONG     The name of the file exceeds MAX_PATH.
		case 0x82:    return ERROR_WRITE_FAULT;       // DE_DEST_IS_CDROM       The destination is a read-only CD-ROM, possibly unformatted.
		case 0x83:    return ERROR_WRITE_FAULT;       // DE_DEST_IS_DVD         The destination is a read-only DVD, possibly unformatted.
		case 0x84:    return ERROR_WRITE_FAULT;       // DE_DEST_IS_CDRECORD    The destination is a writable CD-ROM, possibly unformatted.
		case 0x85:    return ERROR_DISK_FULL;         // DE_FILE_TOO_LARGE      The file involved in the operation is too large for the destination media or file system.
		case 0x86:    return ERROR_READ_FAULT;        // DE_SRC_IS_CDROM        The source is a read-only CD-ROM, possibly unformatted.
		case 0x87:    return ERROR_READ_FAULT;        // DE_SRC_IS_DVD          The source is a read-only DVD, possibly unformatted.
		case 0x88:    return ERROR_READ_FAULT;        // DE_SRC_IS_CDRECORD     The source is a writable CD-ROM, possibly unformatted.
		case 0xB7:    return ERROR_BUFFER_OVERFLOW;   // DE_ERROR_MAX           MAX_PATH was exceeded during the operation.
		case 0x402:   return ERROR_PATH_NOT_FOUND;    //                        An unknown error occurred. This is typically due to an invalid path in the source or destination. This error does not occur on Windows Vista and later.
		case 0x10000: return ERROR_GEN_FAILURE;       // ERRORONDEST            An unspecified error occurred on the destination.
		case 0x10074: return ERROR_INVALID_PARAMETER; // DE_ROOTDIR|ERRORONDEST Destination is a root directory and cannot be renamed.
		default:      return SHError;
		}
	}
}
#endif

namespace os::fs
{
#ifdef _WIN32
	namespace detail
	{
		void find_handle_closer::operator()(HANDLE Handle) const noexcept
		{
			if (!FindClose(Handle))
				LOGWARNING(L"FindClose(): {}"sv, last_error());
		}

		void find_file_handle_closer::operator()(HANDLE Handle) const noexcept
		{
			std::unique_ptr<i_find_file_handle_impl>{static_cast<i_find_file_handle_impl*>(Handle)};
		}

		void find_volume_handle_closer::operator()(HANDLE Handle) const noexcept
		{
			if (!FindVolumeClose(Handle))
				LOGWARNING(L"FindVolumeClose(): {}"sv, last_error());
		}
	}
#else
	namespace detail
	{
		void directory_closer::operator()(DIR* const Directory) const noexcept
		{
			const auto Error = errno;
			closedir(Directory);
			errno = Error;
		}

		file_descriptor::file_descriptor(int const Descriptor):
			m_Descriptor(Descriptor)
		{
		}

		file_descriptor::file_descriptor(file_descriptor&& rhs) noexcept:
			m_Descriptor(std::exchange(rhs.m_Descriptor, -1))
		{
		}

		file_descriptor& file_descriptor::operator=(file_descriptor&& rhs) noexcept
		{
			if (this != &rhs)
			{
				close();
				m_Descriptor = std::exchange(rhs.m_Descriptor, -1);
			}

			return *this;
		}

		file_descriptor::~file_descriptor()
		{
			close();
		}

		file_descriptor::operator bool() const noexcept
		{
			return m_Descriptor >= 0;
		}

		int file_descriptor::native_handle() const
		{
			return m_Descriptor;
		}

		int file_descriptor::release() noexcept
		{
			return std::exchange(m_Descriptor, -1);
		}

		void file_descriptor::close()
		{
			if (m_Descriptor < 0)
				return;

			const auto Error = errno;
			// No retries on EINTR: the descriptor is released anyway
			::close(release());
			errno = Error;
		}
	}

	std::string to_native(string_view const Str)
	{
		std::string Result;
		Result.reserve(Str.size());

		const auto push = [&](uint32_t const Byte)
		{
			Result.push_back(static_cast<char>(Byte));
		};

		for (const auto Char: Str)
		{
			const auto Code = static_cast<uint32_t>(Char);

			if (!Code)
				return {};

			if (Code < 0x80)
			{
				push(Code);
			}
			else if (Code < 0x800)
			{
				push(0xC0 | Code >> 6);
				push(0x80 | (Code & 0x3F));
			}
			else if (in_closed_range(0xDC80u, Code, 0xDCFFu))
			{
				// See from_native
				push(Code & 0xFF);
			}
			else if (in_closed_range(0xD800u, Code, 0xDFFFu) || Code > 0x10FFFF)
			{
				return {};
			}
			else if (Code < 0x10000)
			{
				push(0xE0 | Code >> 12);
				push(0x80 | (Code >> 6 & 0x3F));
				push(0x80 | (Code & 0x3F));
			}
			else
			{
				push(0xF0 | Code >> 18);
				push(0x80 | (Code >> 12 & 0x3F));
				push(0x80 | (Code >> 6 & 0x3F));
				push(0x80 | (Code & 0x3F));
			}
		}

		return Result;
	}

	// A name is just a sequence of bytes. Whatever is not valid UTF-8 must survive the round trip,
	// otherwise we will not be able to access the file, so invalid bytes are mapped to U+DC80 - U+DCFF.
	string from_native(std::string_view const Str)
	{
		string Result;
		Result.reserve(Str.size());

		for (size_t i = 0; i != Str.size();)
		{
			const auto byte = [&](size_t const Index){ return static_cast<uint32_t>(static_cast<unsigned char>(Str[Index])); };

			const auto First = byte(i);
			const size_t Size =
				First < 0x80? 1 :
				in_closed_range(0xC2u, First, 0xDFu)? 2 :
				in_closed_range(0xE0u, First, 0xEFu)? 3 :
				in_closed_range(0xF0u, First, 0xF4u)? 4 :
				0;

			auto Valid = Size && Size <= Str.size() - i;
			auto Code = Size > 1? First & (0x7Fu >> Size) : First;

			for (size_t n = 1; Valid && n < Size; ++n)
			{
				const auto Next = byte(i + n);
				Valid = (Next & 0xC0) == 0x80;
				Code = Code << 6 | (Next & 0x3F);
			}

			if (Valid && (
				(Size == 3 && (Code < 0x800 || in_closed_range(0xD800u, Code, 0xDFFFu))) ||
				(Size == 4 && !in_closed_range(0x10000u, Code, 0x10FFFFu))
			))
				Valid = false;

			Result.push_back(static_cast<wchar_t>(Valid? Code : 0xDC00 | First));
			i += Valid? Size : 1;
		}

		return Result;
	}

	static string_view without_trailing_slashes(string_view Path)
	{
		while (Path.size() > 1 && Path.back() == L'/')
			Path.remove_suffix(1);

		return Path;
	}

	// Trailing slashes are significant and must reach the system: "name/" can only be a directory or a link to it.
	// The system verifies that atomically with the operation itself. Without the slash "name/" would be a different object,
	// e.g. an attempt to delete or overwrite a directory could destroy a file or a link.
	static string full_path(string_view const Path)
	{
		if (Path.empty())
			return {};

		string Result;

		if (Path.front() != L'/')
		{
			Result = get_current_directory();

			if (!Result.empty() && Result.back() != L'/')
				Result += L'/';
		}

		Result += Path;
		return Result;
	}

	// An empty result is not a valid path, so the system functions fail with ENOENT
	static std::string native_path(string_view const Path)
	{
		return to_native(full_path(Path));
	}

	// The name only, without trailing slashes
	static string_view name_part(string_view const FullPath)
	{
		const auto Path = without_trailing_slashes(FullPath);
		const auto Pos = Path.rfind(L'/');
		return Pos == Path.npos? Path : Path.substr(Pos + 1);
	}

	static bool has_wildcards(string_view const Str)
	{
		return Str.find_first_of(L"*?"sv) != Str.npos;
	}

	static bool match_wildcards(string_view const Str, string_view const Mask)
	{
		size_t StrPos = 0, MaskPos = 0, StarPos = Mask.npos, StarStrPos = 0;

		while (StrPos != Str.size())
		{
			if (MaskPos != Mask.size() && Mask[MaskPos] == L'*')
			{
				StarPos = MaskPos++;
				StarStrPos = StrPos;
			}
			else if (MaskPos != Mask.size() && (Mask[MaskPos] == L'?' || Mask[MaskPos] == Str[StrPos]))
			{
				++MaskPos;
				++StrPos;
			}
			else if (StarPos != Mask.npos)
			{
				MaskPos = StarPos + 1;
				StrPos = ++StarStrPos;
			}
			else
				return false;
		}

		return Mask.find_first_not_of(L'*', MaskPos) == Mask.npos;
	}

#ifdef __APPLE__
	// There is no statx in Darwin, but its stat has everything we need, including the creation time.
	// This is the common representation for the code below.
	using statx_timestamp = timespec;

	static constexpr unsigned STATX_BTIME = 1;

	struct statx
	{
		unsigned stx_mask;
		mode_t stx_mode;
		uid_t stx_uid;
		gid_t stx_gid;
		uint64_t stx_ino;
		uint64_t stx_size;
		uint64_t stx_blocks;
		unsigned stx_dev_major;
		unsigned stx_dev_minor;
		statx_timestamp stx_atime;
		statx_timestamp stx_btime;
		statx_timestamp stx_ctime;
		statx_timestamp stx_mtime;
		// UF_*, SF_*
		unsigned stx_flags;
	};

	static void from_stat(struct stat const& Native, struct statx& Status)
	{
		Status = {};
		// 0 or -1 if the file system does not have it
		Status.stx_mask = Native.st_birthtimespec.tv_sec > 0? STATX_BTIME : 0;
		Status.stx_mode = Native.st_mode;
		Status.stx_uid = Native.st_uid;
		Status.stx_gid = Native.st_gid;
		Status.stx_ino = Native.st_ino;
		Status.stx_size = Native.st_size;
		Status.stx_blocks = Native.st_blocks;
		Status.stx_dev_major = major(Native.st_dev);
		Status.stx_dev_minor = minor(Native.st_dev);
		Status.stx_atime = Native.st_atimespec;
		Status.stx_btime = Native.st_birthtimespec;
		Status.stx_ctime = Native.st_ctimespec;
		Status.stx_mtime = Native.st_mtimespec;
		Status.stx_flags = Native.st_flags;
	}

	static bool has_trailing_slash(std::string_view const Path)
	{
		return Path.size() > 1 && Path.ends_with('/');
	}

	static std::string remove_trailing_slashes(std::string const& Path)
	{
		return Path.substr(0, std::max(Path.find_last_not_of('/') + 1, size_t{ 1 }));
	}

	// See full_path. Darwin is less strict than Linux: it can ignore the slash or follow the link even when deleting or renaming.
	// So "name/" has to be verified explicitly. Follow: whether a link to a directory is good enough.
	static bool check_trailing_slash(std::string const& Path, bool const Follow)
	{
		if (!has_trailing_slash(Path))
			return true;

		const auto Name = remove_trailing_slashes(Path);

		struct stat Status;
		if ((Follow? ::stat(Name.c_str(), &Status) : ::lstat(Name.c_str(), &Status)) != 0)
			return false;

		if (S_ISDIR(Status.st_mode))
			return true;

		errno = ENOTDIR;
		return false;
	}

	static bool get_status(int const Directory, const char* const Name, int Flags, struct statx& Status)
	{
		if (Directory == AT_FDCWD && has_trailing_slash(Name))
		{
			if (!check_trailing_slash(Name, true))
				return false;

			Flags &= ~AT_SYMLINK_NOFOLLOW;
		}

		struct stat Native;
		if (fstatat(Directory, Name, &Native, Flags) != 0)
			return false;

		from_stat(Native, Status);
		return true;
	}

	static bool get_handle_status(int const Descriptor, struct statx& Status)
	{
		struct stat Native;
		if (fstat(Descriptor, &Native) != 0)
			return false;

		from_stat(Native, Status);
		return true;
	}
#else
	static bool get_status(int const Directory, const char* const Name, int const Flags, struct statx& Status)
	{
		return ::statx(Directory, Name, Flags, STATX_BASIC_STATS | STATX_BTIME, &Status) == 0;
	}

	static bool get_handle_status(int const Descriptor, struct statx& Status)
	{
		return get_status(Descriptor, "", AT_EMPTY_PATH, Status);
	}
#endif

	static bool get_link_status(std::string const& Path, struct statx& Status)
	{
		return get_status(AT_FDCWD, Path.c_str(), AT_SYMLINK_NOFOLLOW, Status);
	}

	static constexpr int64_t hns_per_second = 10'000'000;

	// 1 Jan 1970
	static int64_t posix_epoch()
	{
		return chrono::nt_clock::to_hectonanoseconds(chrono::nt_clock::from_time_t(0));
	}

	static chrono::time_point to_time_point(statx_timestamp const& Time)
	{
		// time_point is unsigned
		if (Time.tv_sec < -posix_epoch() / hns_per_second)
			return {};

		return chrono::nt_clock::from_hectonanoseconds(posix_epoch() + Time.tv_sec * hns_per_second + Time.tv_nsec / 100);
	}

	static void get_times(
		struct statx const& Status,
		chrono::time_point* const CreationTime,
		chrono::time_point* const LastAccessTime,
		chrono::time_point* const LastWriteTime,
		chrono::time_point* const ChangeTime
	)
	{
		// Not all file systems have it
		if (CreationTime)
			*CreationTime = Status.stx_mask & STATX_BTIME? to_time_point(Status.stx_btime) : chrono::time_point{};

		if (LastAccessTime)
			*LastAccessTime = to_time_point(Status.stx_atime);

		if (LastWriteTime)
			*LastWriteTime = to_time_point(Status.stx_mtime);

		if (ChangeTime)
			*ChangeTime = to_time_point(Status.stx_ctime);
	}

	// As usual, the default value means "do not change"
	static timespec to_timespec(chrono::time_point const Time)
	{
		if (Time == chrono::time_point{})
			return { .tv_sec = 0, .tv_nsec = UTIME_OMIT };

		const auto Value = chrono::nt_clock::to_hectonanoseconds(Time) - posix_epoch();
		const auto Remainder = (Value % hns_per_second + hns_per_second) % hns_per_second;

		return { .tv_sec = (Value - Remainder) / hns_per_second, .tv_nsec = Remainder * 100 };
	}

	static bool is_hidden_name(string_view const Name)
	{
		return Name.starts_with(L'.') && Name != L"."sv && Name != L".."sv;
	}

	// A link to a directory is presented in the same way as in Windows: both flags are set
	static attributes get_attributes(int const Directory, const char* const NativeName, string_view const Name, struct statx const& Status)
	{
		attributes Result{};

		switch (Status.stx_mode & S_IFMT)
		{
		case S_IFREG:
			break;

		case S_IFDIR:
			Result |= FILE_ATTRIBUTE_DIRECTORY;
			break;

		case S_IFLNK:
			Result |= FILE_ATTRIBUTE_REPARSE_POINT;
			if (struct statx Target; get_status(Directory, NativeName, 0, Target) && S_ISDIR(Target.stx_mode))
				Result |= FILE_ATTRIBUTE_DIRECTORY;
			break;

		default:
			Result |= FILE_ATTRIBUTE_DEVICE;
			break;
		}

		// Links do not have their own permissions
		if (!S_ISLNK(Status.stx_mode) && !(Status.stx_mode & (S_IWUSR | S_IWGRP | S_IWOTH)))
			Result |= FILE_ATTRIBUTE_READONLY;

		if (is_hidden_name(Name)
#ifdef __APPLE__
			|| (Status.stx_flags & UF_HIDDEN)
#endif
		)
			Result |= FILE_ATTRIBUTE_HIDDEN;

		return Result? Result : FILE_ATTRIBUTE_NORMAL;
	}

	static bool fill_find_data(int const Directory, const char* const NativeName, string_view const Name, find_data& Data)
	{
		struct statx Status;
		if (!get_status(Directory, NativeName, AT_SYMLINK_NOFOLLOW, Status))
			return false;

		Data = {};
		Data.FileName = Name;

		get_times(Status, &Data.CreationTime, &Data.LastAccessTime, &Data.LastWriteTime, &Data.ChangeTime);

		if (S_ISREG(Status.stx_mode))
		{
			Data.FileSize = Status.stx_size;
			Data.AllocationSizeRaw = Status.stx_blocks * 512;
		}

		Data.FileId = Status.stx_ino;
		Data.DeviceId = makedev(Status.stx_dev_major, Status.stx_dev_minor);
		Data.Attributes = get_attributes(Directory, NativeName, Name, Status);

		if (S_ISLNK(Status.stx_mode))
			Data.ReparseTag = IO_REPARSE_TAG_SYMLINK;

		return true;
	}

	static bool read_link(const char* const Path, string& Target)
	{
		for (std::string Buffer(1024, '\0');; Buffer.resize(Buffer.size() * 2))
		{
			const auto Size = readlink(Path, Buffer.data(), Buffer.size());
			if (Size < 0)
				return false;

			if (static_cast<size_t>(Size) < Buffer.size())
			{
				Target = from_native({ Buffer.data(), static_cast<size_t>(Size) });
				return true;
			}
		}
	}

	// Inheritance is supported, security descriptors are not
	static bool check_security_attributes(const SECURITY_ATTRIBUTES* const SecurityAttributes)
	{
		if (!SecurityAttributes || !SecurityAttributes->lpSecurityDescriptor)
			return true;

		errno = ENOTSUP;
		return false;
	}

	static detail::file_descriptor open_file(string_view const Object, DWORD const DesiredAccess, const SECURITY_ATTRIBUTES* const SecurityAttributes, DWORD const CreationDistribution, DWORD const FlagsAndAttributes)
	{
		if (!check_security_attributes(SecurityAttributes))
			return {};

		// Fail rather than silently ignore something that the caller relies on
		constexpr DWORD Supported =
			FILE_ATTRIBUTE_READONLY |
			FILE_ATTRIBUTE_HIDDEN | // See below
			FILE_ATTRIBUTE_NORMAL |
			FILE_ATTRIBUTE_TEMPORARY | // See below
			FILE_FLAG_DELETE_ON_CLOSE | // See below
			FILE_FLAG_WRITE_THROUGH |
			FILE_FLAG_NO_BUFFERING |
			FILE_FLAG_RANDOM_ACCESS |
			FILE_FLAG_SEQUENTIAL_SCAN |
			FILE_FLAG_BACKUP_SEMANTICS | // Always on
			FILE_FLAG_POSIX_SEMANTICS | // Obviously
			FILE_FLAG_OPEN_REPARSE_POINT;

		constexpr DWORD SupportedAccess =
			GENERIC_READ | GENERIC_WRITE | GENERIC_ALL |
			FILE_READ_DATA | FILE_WRITE_DATA | FILE_APPEND_DATA |
			FILE_READ_ATTRIBUTES | FILE_WRITE_ATTRIBUTES;

		const auto Path = full_path(Object);

		if (DesiredAccess & ~SupportedAccess || FlagsAndAttributes & ~Supported || (FlagsAndAttributes & FILE_ATTRIBUTE_HIDDEN && !is_hidden_name(name_part(Path))))
		{
			errno = ENOTSUP;
			return {};
		}

		int Flags = O_NOCTTY;

		switch (CreationDistribution)
		{
		case CREATE_NEW:        Flags |= O_CREAT | O_EXCL;  break;
		case CREATE_ALWAYS:     Flags |= O_CREAT | O_TRUNC; break;
		case OPEN_EXISTING:                                 break;
		case OPEN_ALWAYS:       Flags |= O_CREAT;           break;
		case TRUNCATE_EXISTING: Flags |= O_TRUNC;           break;
		default:
			errno = EINVAL;
			return {};
		}

		// The name is deleted right away rather than on close, so it makes sense only for our own new files
		const auto DeleteOnClose = (FlagsAndAttributes & FILE_FLAG_DELETE_ON_CLOSE) != 0;
		if (DeleteOnClose)
		{
			if (CreationDistribution != CREATE_NEW && CreationDistribution != CREATE_ALWAYS)
			{
				errno = ENOTSUP;
				return {};
			}

			Flags = O_NOCTTY | O_CREAT | O_EXCL;
		}

		const auto
			Read = (DesiredAccess & (GENERIC_READ | GENERIC_ALL | FILE_READ_DATA)) != 0,
			Overwrite = (DesiredAccess & (GENERIC_WRITE | GENERIC_ALL | FILE_WRITE_DATA)) != 0,
			Append = (DesiredAccess & FILE_APPEND_DATA) != 0,
			Write = Overwrite || Append,
			AttributesOnly = !Read && !Write;

		// Never destroy the content unless the caller has explicitly requested the access that allows that.
		// The right to append is not enough.
		if (Flags & O_TRUNC && !Overwrite)
		{
			errno = EACCES;
			return {};
		}

		Flags |= Read && Write? O_RDWR : Write? O_WRONLY : O_RDONLY;

		if (Append && !Overwrite)
			Flags |= O_APPEND;

		if (FlagsAndAttributes & FILE_FLAG_WRITE_THROUGH)
			Flags |= O_SYNC;

#ifndef __APPLE__ // See F_NOCACHE below
		if (FlagsAndAttributes & FILE_FLAG_NO_BUFFERING)
			Flags |= O_DIRECT;
#endif

		if (FlagsAndAttributes & FILE_FLAG_OPEN_REPARSE_POINT)
			Flags |= O_NOFOLLOW;

		if (!SecurityAttributes || !SecurityAttributes->bInheritHandle)
			Flags |= O_CLOEXEC;

		// Temporary files can contain anything, so nobody else should be able to read them
		const mode_t Mode = (FlagsAndAttributes & FILE_ATTRIBUTE_READONLY? 0444 : 0666) & (FlagsAndAttributes & (FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE)? 0600 : 0777);
		const auto NativePath = to_native(Path);

#ifdef __APPLE__
		if (!check_trailing_slash(NativePath, true))
			return {};
#endif

		const auto open_native = [&](const char* const Name, int const OpenFlags)
		{
			int Descriptor;
			do
				Descriptor = open(Name, OpenFlags, Mode);
			while (Descriptor < 0 && errno == EINTR);

			return detail::file_descriptor(Descriptor);
		};

		if (AttributesOnly && !DeleteOnClose)
		{
#ifdef __APPLE__
			// The closest thing to O_PATH. It does not prevent unmounting, but requires a permission for the file
			// and does not forbid to access the content, see file::Open for the latter.
			// O_SYMLINK opens the link itself, O_NOFOLLOW would fail. O_NONBLOCK: do not wait for the other side of a FIFO.
			const auto PathFlags = O_EVTONLY | O_NONBLOCK | (Flags & O_NOFOLLOW? O_SYMLINK : 0) | (Flags & O_CLOEXEC);
#else
			// Does not require any permissions for the file itself and does not allow to access the content
			const auto PathFlags = O_PATH | (Flags & (O_NOFOLLOW | O_CLOEXEC));
#endif

			if (!(Flags & O_EXCL))
			{
				auto Existing = open_native(NativePath.c_str(), PathFlags);
#ifdef __APPLE__
				// Any permission will do
				if (!Existing && errno == EACCES)
					Existing = open_native(NativePath.c_str(), PathFlags | O_WRONLY);
#endif
				if (Existing || errno != ENOENT || !(Flags & O_CREAT))
					return Existing;
			}

#ifdef __APPLE__
			return open_native(NativePath.c_str(), Flags);
#else
			// O_PATH cannot create files
			const auto Created = open_native(NativePath.c_str(), Flags);
			if (!Created)
				return {};

			return open_native(("/proc/self/fd/" + std::to_string(Created.native_handle())).c_str(), PathFlags & ~O_NOFOLLOW);
#endif
		}

		auto Result = open_native(NativePath.c_str(), Flags);

		if (Result)
		{
			if (DeleteOnClose && unlink(NativePath.c_str()) != 0)
				return {};

#ifdef __APPLE__
			if (FlagsAndAttributes & FILE_FLAG_NO_BUFFERING && fcntl(Result.native_handle(), F_NOCACHE, 1) == -1)
				return {};

			// Only hints
			if (FlagsAndAttributes & (FILE_FLAG_SEQUENTIAL_SCAN | FILE_FLAG_RANDOM_ACCESS))
				(void)fcntl(Result.native_handle(), F_RDAHEAD, FlagsAndAttributes & FILE_FLAG_SEQUENTIAL_SCAN? 1 : 0);
#else
			// Only hints
			if (FlagsAndAttributes & FILE_FLAG_SEQUENTIAL_SCAN)
				(void)posix_fadvise(Result.native_handle(), 0, 0, POSIX_FADV_SEQUENTIAL);
			else if (FlagsAndAttributes & FILE_FLAG_RANDOM_ACCESS)
				(void)posix_fadvise(Result.native_handle(), 0, 0, POSIX_FADV_RANDOM);
#endif
		}

		return Result;
	}

	handle create_file(string_view const Object, DWORD const DesiredAccess, DWORD, SECURITY_ATTRIBUTES* const SecurityAttributes, DWORD const CreationDistribution, DWORD const FlagsAndAttributes, HANDLE const TemplateFile, bool const ForceElevation)
	{
		if (TemplateFile || ForceElevation)
		{
			errno = ENOTSUP;
			return nullptr;
		}

		auto File = open_file(Object, DesiredAccess, SecurityAttributes, CreationDistribution, FlagsAndAttributes);
		return File? handle(terminal::to_handle(File.release())) : nullptr;
	}

	// The kernel escapes spaces, tabs, line breaks and backslashes as \ooo.
	// Returns false if there is something else after a backslash, in this case it is left as is.
	static bool unescape_octal(std::string_view const Str, std::string& Result)
	{
		Result.clear();
		Result.reserve(Str.size());
		auto Valid = true;

		for (size_t i = 0; i != Str.size(); ++i)
		{
			if (Str[i] != '\\')
			{
				Result.push_back(Str[i]);
				continue;
			}

			const auto digit = [&](size_t const Index, char const Max)
			{
				return Index < Str.size() && in_closed_range('0', Str[Index], Max)? Str[Index] - '0' : -1;
			};

			const auto High = digit(i + 1, '3'), Middle = digit(i + 2, '7'), Low = digit(i + 3, '7');
			const auto Code = High < 0 || Middle < 0 || Low < 0? 0 : High << 6 | Middle << 3 | Low;

			if (!Code)
			{
				Valid = false;
				Result.push_back(Str[i]);
				continue;
			}

			Result.push_back(static_cast<char>(Code));
			i += 3;
		}

		return Valid;
	}

	static bool parse_number(std::string_view const Str, unsigned& Value)
	{
		const auto End = Str.data() + Str.size();
		const auto Result = std::from_chars(Str.data(), End, Value);
		return Result.ec == std::errc{} && Result.ptr == End;
	}

	// 36 35 98:0 /mnt1 /mnt2 rw,noatime master:1 - ext3 /dev/root rw,errors=continue
	static bool parse_mount(std::string_view Line, mount& Mount)
	{
		// Exactly one space: fields can be empty
		const auto next = [&]
		{
			const auto Field = Line.substr(0, Line.find(' '));
			Line.remove_prefix(std::min(Field.size() + 1, Line.size()));
			return Field;
		};

		if (!parse_number(next(), Mount.Id) || !parse_number(next(), Mount.ParentId))
			return false;

		const auto Device = next();
		const auto Colon = Device.find(':');
		if (Colon == Device.npos || !parse_number(Device.substr(0, Colon), Mount.Major) || !parse_number(Device.substr(Colon + 1), Mount.Minor))
			return false;

		next(); // The directory of that file system

		std::string Buffer;

		// A wrong path is worse than no path
		if (!unescape_octal(next(), Buffer) || !Buffer.starts_with('/'))
			return false;

		Mount.Path = from_native(Buffer);

		next(); // Options

		// Any number of optional fields
		for (;;)
		{
			if (Line.empty())
				return false;

			if (next() == "-"sv)
				break;
		}

		if (!unescape_octal(next(), Buffer) || Buffer.empty())
			return false;

		Mount.FileSystem = from_native(Buffer);

		// Only to show it
		(void)unescape_octal(next(), Buffer);
		Mount.Source = from_native(Buffer);

		return true;
	}

	std::vector<mount> parse_mounts(std::string_view Data)
	{
		std::vector<mount> Result;
		std::unordered_set<unsigned> Ids;

		while (!Data.empty())
		{
			const auto Line = Data.substr(0, Data.find('\n'));
			Data.remove_prefix(std::min(Line.size() + 1, Data.size()));

			if (mount Mount; parse_mount(Line, Mount) && Ids.emplace(Mount.Id).second)
				Result.emplace_back(std::move(Mount));
		}

		return Result;
	}

#ifdef __APPLE__
	static mount to_mount(struct statfs const& Status)
	{
		// The same as st_dev
		const dev_t Device = Status.f_fsid.val[0];

		mount Mount;
		Mount.Major = major(Device);
		Mount.Minor = minor(Device);
		Mount.Path = from_native(Status.f_mntonname);
		Mount.FileSystem = from_native(Status.f_fstypename);
		Mount.Source = from_native(Status.f_mntfromname);
		return Mount;
	}

	static bool get_native_mounts(std::vector<struct statfs>& Mounts)
	{
		for (;;)
		{
			// MNT_NOWAIT: unavailable servers must not block us
			const auto Count = getfsstat(nullptr, 0, MNT_NOWAIT);
			if (Count < 0)
				return false;

			// Something can be mounted in between
			Mounts.resize(Count + 8);
			const auto RealCount = getfsstat(Mounts.data(), static_cast<int>(Mounts.size() * sizeof(struct statfs)), MNT_NOWAIT);
			if (RealCount < 0)
				return false;

			if (static_cast<size_t>(RealCount) == Mounts.size())
				continue;

			Mounts.resize(RealCount);
			return true;
		}
	}
#endif

	bool get_mounts(std::vector<mount>& Mounts)
	{
		Mounts.clear();

#ifdef __APPLE__
		std::vector<struct statfs> NativeMounts;
		if (!get_native_mounts(NativeMounts))
			return false;

		// It is the order of mounting, but everything depends on the root, so make sure that it is the first
		(void)std::ranges::stable_partition(NativeMounts, [](struct statfs const& i){ return i.f_mntonname == "/"sv; });

		Mounts.reserve(NativeMounts.size());

		for (const auto& i: NativeMounts)
		{
			auto Mount = to_mount(i);
			Mount.Id = static_cast<unsigned>(Mounts.size() + 1);

			// The system does not report parents, but it is whatever was there at the moment of mounting
			const auto Parent = find_mount(Mounts, Mount.Path);
			Mount.ParentId = Parent? Parent->Id : Mount.Id;

			Mounts.emplace_back(std::move(Mount));
		}

		return true;
#else
		const detail::file_descriptor File(open("/proc/self/mountinfo", O_RDONLY | O_CLOEXEC));
		if (!File)
			return false;

		std::string Data;
		char Buffer[16384];

		for (;;)
		{
			const auto Size = read(File.native_handle(), Buffer, std::size(Buffer));

			if (!Size)
				break;

			if (Size > 0)
				Data.append(Buffer, Size);
			else if (errno != EINTR)
				return false;
		}

		Mounts = parse_mounts(Data);
		return true;
#endif
	}

	const mount* find_mount(std::span<mount const> const Mounts, string_view Path)
	{
		if (!Path.starts_with(L'/'))
			return {};

		Path = without_trailing_slashes(Path);

		// It is not enough to find the longest path: a mount can be hidden by another one, which is mounted later
		// on top of it or of a parent directory, and the order of the lines does not tell that.
		// So do the same as the system: go from the root and enter whatever is mounted on the current mount.
		const mount* Current{};

		const auto is_child = [&](mount const& Mount)
		{
			if (Current)
				return &Mount != Current && Mount.ParentId == Current->Id;

			// The parent of the topmost mount is either not visible to us or itself.
			// In chroot there can be many of them and nothing in the root.
			return Mount.ParentId == Mount.Id || std::ranges::none_of(Mounts, [&](mount const& i){ return i.Id == Mount.ParentId; });
		};

		for (size_t Size = 1, Steps = 0;;)
		{
			const auto Directory = Path.substr(0, Size);
			const auto Child = std::ranges::find_last_if(Mounts, [&](mount const& i){ return i.Path == Directory && is_child(i); });

			// The limit is only for inconsistent data, e.g. loops
			if (!Child.empty() && Steps != Mounts.size())
			{
				Current = std::to_address(Child.begin());
				++Steps;
				continue;
			}

			if (Size == Path.size())
				return Current;

			Size = std::min(Path.find(L'/', Size + 1), Path.size());
		}
	}

	bool get_real_path(string_view const Path, string& RealPath)
	{
		const std::unique_ptr<char, decltype([](char* const Ptr){ free(Ptr); })> Buffer(realpath(native_path(Path).c_str(), {}));
		if (!Buffer)
			return false;

		RealPath = from_native(Buffer.get());
		return true;
	}

	static bool get_mount(string_view const Path, mount& Mount)
	{
#ifdef __APPLE__
		// The path is not enough: because of firmlinks /Users is not on the same volume as /, but it is not a mount point
		struct statfs Status;
		if (statfs(native_path(Path).c_str(), &Status) != 0)
			return false;

		Mount = to_mount(Status);
		return true;
#else
		string RealPath;
		std::vector<mount> Mounts;
		if (!get_real_path(Path, RealPath) || !get_mounts(Mounts))
			return false;

		const auto Found = find_mount(Mounts, RealPath);
		if (!Found)
		{
			errno = ENODEV;
			return false;
		}

		Mount = *Found;
		return true;
#endif
	}

#ifdef __APPLE__
	static bool get_volume_attribute(mount const& Mount, attrgroup_t const Attribute, void* const Buffer, size_t const Size)
	{
		struct attrlist List{};
		List.bitmapcount = ATTR_BIT_MAP_COUNT;
		List.volattr = ATTR_VOL_INFO | Attribute;
		return getattrlist(to_native(Mount.Path).c_str(), &List, Buffer, Size, 0) == 0;
	}

	// Empty if there is no label
	static string get_volume_label(mount const& Mount)
	{
		struct
		{
			uint32_t Size;
			attrreference_t Name;
			char Data[NAME_MAX * 3 + 1];
		}
		Buffer{};

		if (!get_volume_attribute(Mount, ATTR_VOL_NAME, &Buffer, sizeof(Buffer)) || !Buffer.Name.attr_length)
			return {};

		// The offset is relative to the reference itself, the length includes the trailing zero
		const auto Name = reinterpret_cast<const char*>(&Buffer.Name) + Buffer.Name.attr_dataoffset;
		return from_native({ Name, strnlen(Name, Buffer.Name.attr_length) });
	}

	static bool is_hard_links_supported(mount const& Mount)
	{
		struct
		{
			uint32_t Size;
			vol_capabilities_attr_t Capabilities;
		}
		Buffer{};

		return
			get_volume_attribute(Mount, ATTR_VOL_CAPABILITIES, &Buffer, sizeof(Buffer)) &&
			(Buffer.Capabilities.valid[VOL_CAPABILITIES_FORMAT] & VOL_CAP_FMT_HARDLINKS) &&
			(Buffer.Capabilities.capabilities[VOL_CAPABILITIES_FORMAT] & VOL_CAP_FMT_HARDLINKS);
	}

	static bool is_removable_device([[maybe_unused]] unsigned const Major, [[maybe_unused]] unsigned const Minor)
	{
#ifdef MNT_REMOVABLE
		std::vector<struct statfs> Mounts;
		if (!get_native_mounts(Mounts))
			return false;

		const dev_t Device = makedev(Major, Minor);
		return std::ranges::any_of(Mounts, [&](struct statfs const& i){ return i.f_fsid.val[0] == Device && (i.f_flags & MNT_REMOVABLE); });
#else
		return false;
#endif
	}
#else
	// udev escapes everything unusual as \xHH
	static string unescape_label(std::string_view const Str)
	{
		std::string Result;

		for (size_t i = 0; i != Str.size(); ++i)
		{
			if (Str.substr(i).starts_with("\\x"sv) && Str.size() - i >= 4)
			{
				const auto End = Str.data() + i + 4;
				unsigned char Code;
				if (const auto Number = std::from_chars(Str.data() + i + 2, End, Code, 16); Number.ec == std::errc{} && Number.ptr == End && Code)
				{
					Result.push_back(static_cast<char>(Code));
					i += 3;
					continue;
				}
			}

			Result.push_back(Str[i]);
		}

		return from_native(Result);
	}

	// Empty if there is no label or if it is not known to udev
	static string get_volume_label(mount const& Mount)
	{
		auto Device = makedev(Mount.Major, Mount.Minor);

		// Some file systems, e.g. btrfs, have their own device numbers
		if (!Mount.Major)
		{
			struct stat Status;
			if (!Mount.Source.starts_with(L'/') || stat(to_native(Mount.Source).c_str(), &Status) != 0 || !S_ISBLK(Status.st_mode))
				return {};

			Device = Status.st_rdev;
		}

		const std::unique_ptr<DIR, detail::directory_closer> Directory(opendir("/dev/disk/by-label"));
		if (!Directory)
			return {};

		while (const auto Entry = readdir(Directory.get()))
		{
			struct stat Status;
			if (fstatat(dirfd(Directory.get()), Entry->d_name, &Status, 0) == 0 && S_ISBLK(Status.st_mode) && Status.st_rdev == Device)
				return unescape_label(Entry->d_name);
		}

		return {};
	}

	static bool is_removable_device(unsigned const Major, unsigned const Minor)
	{
		const auto Device = "/sys/dev/block/" + std::to_string(Major) + ':' + std::to_string(Minor);

		// Partitions do not have this attribute, but the disks they are on do
		for (const auto& i: { "/removable", "/../removable" })
		{
			const detail::file_descriptor File(open((Device + i).c_str(), O_RDONLY | O_CLOEXEC));
			char Value;
			if (File && read(File.native_handle(), &Value, 1) == 1)
				return Value == '1';
		}

		return false;
	}
#endif
#endif

	namespace state
	{
		static std::atomic_bool current_directory_syncronisation = false;

		void set_current_directory_syncronisation(bool const Value)
		{
			current_directory_syncronisation = Value;
		}
	}

	const string& find_data::AlternateFileName() const
	{
		return HasAlternateFileName()? AlternateFileNameData : FileName;
	}

	void find_data::SetAlternateFileName(string_view Name)
	{
		AlternateFileNameData = Name;
	}

	bool find_data::HasAlternateFileName() const
	{
		return !AlternateFileNameData.empty();
	}

	namespace drive
	{
		bool is_standard_letter(wchar_t Letter)
		{
			return in_closed_range(L'A', upper(Letter), L'Z');
		}

		size_t get_number(wchar_t Letter)
		{
			assert(is_standard_letter(Letter));

			return upper(Letter) - L'A';
		}

		wchar_t get_letter(size_t Number)
		{
			assert(Number < 26);

			return static_cast<wchar_t>(L'A' + Number);
		}

		string get_device_path(wchar_t Letter)
		{
			return { Letter, L':' };
		}

		string get_win32nt_device_path(wchar_t Letter)
		{
			return { L'\\', L'\\', L'?', L'\\', Letter, L':' };
		}

		string get_root_directory(wchar_t Letter)
		{
			return { Letter, L':', L'\\' };
		}

		string get_win32nt_root_directory(wchar_t Letter)
		{
			return { L'\\', L'\\', L'?', L'\\', Letter, L':', L'\\' };
		}

#ifdef _WIN32
		unsigned get_type(string_view const Path)
		{
			bool IsRoot = false;
			if (const auto PathType = ParsePath(Path, {}, &IsRoot); IsRoot && (PathType == root_type::drive_letter || PathType == root_type::win32nt_drive_letter))
			{
				// It seems that Windows caches this information for drive letters, but not for other paths.
				// We want to utilise it, if possible, to avoid delays with network drives.
				return GetDriveType(get_root_directory(PathType == root_type::drive_letter? Path[0] : Path[4]).c_str());
			}

			auto NtPath = nt_path(Path.empty()? os::fs::get_current_directory() : Path);
			AddEndSlash(NtPath);

			return GetDriveType(NtPath.c_str());
		}
#else
		unsigned get_type(mount const& Mount)
		{
			// These are on another computer or on the host of a virtual machine
			if (any_of(Mount.FileSystem,
				L"9p"sv, L"afs"sv, L"ceph"sv, L"cifs"sv, L"coda"sv, L"davfs"sv, L"fuse.curlftpfs"sv, L"fuse.glusterfs"sv,
				L"fuse.rclone"sv, L"fuse.s3fs"sv, L"fuse.sshfs"sv, L"fuse.vmhgfs-fuse"sv, L"lustre"sv, L"ncpfs"sv, L"nfs"sv, L"nfs4"sv,
				// Darwin
				L"afpfs"sv, L"ftp"sv, L"webdav"sv,
				L"prl_fs"sv,L"smb3"sv, L"smbfs"sv, L"vboxsf"sv, L"virtiofs"sv))
				return DRIVE_REMOTE;

			if (any_of(Mount.FileSystem, L"tmpfs"sv, L"ramfs"sv))
				return DRIVE_RAMDISK;

#ifdef __APPLE__
			if (any_of(Mount.FileSystem, L"cd9660"sv, L"cddafs"sv, L"iso9660"sv, L"udf"sv))
				return DRIVE_CDROM;
#else
			// SCSI_CDROM_MAJOR
			if (Mount.Major == 11)
				return DRIVE_CDROM;
#endif

			return Mount.Major && is_removable_device(Mount.Major, Mount.Minor)? DRIVE_REMOVABLE : DRIVE_FIXED;
		}

		unsigned get_type(string_view const Path)
		{
			const auto& Directory = Path.empty()? get_current_directory() : string(Path);

			if (!is_directory(Directory))
				return DRIVE_NO_ROOT_DIR;

			mount Mount;
			return get_mount(Directory, Mount)? get_type(Mount) : DRIVE_UNKNOWN;
		}
#endif
	}

	//-------------------------------------------------------------------------

	enum_drives::enum_drives(drives_set Drives):
		m_Drives(Drives)
	{
	}

	bool enum_drives::get(bool Reset, wchar_t& Value) const
	{
		if (Reset)
			m_CurrentIndex = 0;

		while (m_CurrentIndex != m_Drives.size() && !m_Drives[m_CurrentIndex])
			++m_CurrentIndex;

		if (m_CurrentIndex == m_Drives.size())
			return false;

		Value = drive::get_letter(m_CurrentIndex);
		++m_CurrentIndex;
		return true;
	}

	//-------------------------------------------------------------------------

#ifdef _WIN32
	static string enum_files_prepare(const string_view Object)
	{
		string PreparedObject = nt_path(Object);
		auto Root = false;
		ParsePath(PreparedObject, nullptr, &Root);
		if (Root)
		{
			AddEndSlash(PreparedObject);
		}
		else
		{
			DeleteEndSlash(PreparedObject);
		}
		return PreparedObject;
	}

	enum_files::enum_files(const string_view Object, const bool ScanSymlink):
		m_Object(enum_files_prepare(Object)),
		m_ScanSymlink(ScanSymlink)
	{
	}

	// MSDN verse 2.4.17:
	// "When working with this field, use FileNameLength to determine the length of the file name
	// rather than assuming the presence of a trailing null delimiter."

	// Some buggy implementations (e.g. ms sharepoint, rdesktop) set the length incorrectly
	// (e.g. including the terminating \0 or as ((number of bytes in the source string) * 2) when source is in UTF-8),
	// so instead of, say, "name" (4) they return "name\0\0\0\0" (8).
	// Generally speaking, it's their own problems, and we shall use it as is, as per the verse above.
	// However, most of the applications use FindFirstFile API, which copies this string
	// to a fixed-size buffer, WIN32_FIND_DATA.cFileName, leaving the burden of finding its length
	// to the application itself, which, by coincidence, does it correctly, effectively masking the initial error.
	// So people come to us and claim that Far isn't working properly while other programs are fine.
	static auto trim_trailing_zeros(string_view const Str)
	{
		const auto Pos = Str.find_last_not_of(L'\0');
		return Pos != string::npos? Str.substr(0, Pos + 1) : string_view{};
	}

	// Some other buggy implementations just set the first char of AlternateFileName to '\0' to make it "empty", leaving rubbish in others. Double facepalm.
	static auto empty_if_zero(string_view const Str)
	{
		return Str.starts_with(L'\0')? string_view{} : Str;
	}

	static void DirectoryInfoToFindData(const FILE_ID_BOTH_DIR_INFORMATION& DirectoryInfo, find_data& FindData, bool IsExtended)
	{
		FindData.Attributes = DirectoryInfo.FileAttributes;
		FindData.CreationTime = os::chrono::nt_clock::from_hectonanoseconds(DirectoryInfo.CreationTime.QuadPart);
		FindData.LastAccessTime = os::chrono::nt_clock::from_hectonanoseconds(DirectoryInfo.LastAccessTime.QuadPart);
		FindData.LastWriteTime = os::chrono::nt_clock::from_hectonanoseconds(DirectoryInfo.LastWriteTime.QuadPart);
		FindData.ChangeTime = os::chrono::nt_clock::from_hectonanoseconds(DirectoryInfo.ChangeTime.QuadPart);
		FindData.FileSize = DirectoryInfo.EndOfFile.QuadPart;
		FindData.AllocationSizeRaw = DirectoryInfo.AllocationSize.QuadPart;
		FindData.ReparseTag = FindData.Attributes&FILE_ATTRIBUTE_REPARSE_POINT? DirectoryInfo.EaSize : 0;

		const auto CopyNames = [&FindData](const auto& DirInfo)
		{
			FindData.FileName = trim_trailing_zeros({ DirInfo.FileName, DirInfo.FileNameLength / sizeof(wchar_t) });
			FindData.SetAlternateFileName(trim_trailing_zeros(empty_if_zero({ DirInfo.ShortName, DirInfo.ShortNameLength / sizeof(wchar_t) })));
		};

		if (IsExtended)
		{
			FindData.FileId = DirectoryInfo.FileId.QuadPart;
			CopyNames(DirectoryInfo);
		}
		else
		{
			FindData.FileId = 0;
			CopyNames(view_as<FILE_BOTH_DIR_INFORMATION>(&DirectoryInfo));
		}
	}

	// gh-425 Incorrect file sizes shown/calculated for files compressed with LZX
	// WOF-based compression doesn't set FILE_ATTRIBUTE_COMPRESSED and doesn't fill AllocationSize
	bool is_allocation_size_read(find_data const& FindData)
	{
		// Is it already non-0?
		if (FindData.AllocationSizeRaw)
			return true;

		// Do we even care?
		if (!FindData.FileSize)
			return true;

		// Can it be?
		if (flags::check_any(FindData.Attributes, FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))
			return true;

		// Is it supported?
		static const auto IsWeirdCompressionAvailable = IsWindows10OrGreater();
		if (!IsWeirdCompressionAvailable)
			return true;

		// Might as well try at this point
		return false;
	}

	bool get_allocation_size(string_view const FileName, unsigned long long& AllocationSize)
	{
		// TODO: elevation?
		ULARGE_INTEGER Size;
		Size.LowPart = GetCompressedFileSize(nt_path(FileName).c_str(), &Size.HighPart);
		if (Size.LowPart == INVALID_FILE_SIZE && GetLastError() != NO_ERROR)
			return false;

		AllocationSize = Size.QuadPart;
		return true;
	}

	static find_file_handle FindFirstFileInternal(string_view const Name, find_data& FindData)
	{
		if (Name.empty() || path::get_is_separator(Name)(Name.back()))
			return nullptr;

		auto Handle = std::make_unique<far_find_file_handle_impl>();

		string_view NamePart;
		auto Directory = Name;
		if (CutToSlash(Directory))
		{
			NamePart = Name.substr(Directory.size());
		}

		const auto OpenDirectory = [&]
		{
			return Handle->Object.Open(Directory, FILE_LIST_DIRECTORY, file_share_all, nullptr, OPEN_EXISTING);
		};

		if (!OpenDirectory())
		{
			// fix error code if we are looking for FILE(S) in a non-existent directory, not for a directory itself
			if (GetLastError() == ERROR_FILE_NOT_FOUND && !NamePart.empty())
			{
				SetLastError(ERROR_PATH_NOT_FOUND);
			}
			return nullptr;
		}

		// for network paths buffer size must be <= 64k
		Handle->BufferBase.reset(65536);
		Handle->Extended = true;

		bool QueryResult = Handle->Object.NtQueryDirectoryFile(Handle->BufferBase.data(), Handle->BufferBase.size(), FileIdBothDirectoryInformation, false, NamePart, true);
		if (QueryResult) // try next read immediately to avoid M#2128 bug
		{
			block_ptr<BYTE> Buffer2(Handle->BufferBase.size());
			if (Handle->Object.NtQueryDirectoryFile(Buffer2.data(), Buffer2.size(), FileIdBothDirectoryInformation, false, NamePart, false))
			{
				Handle->Buffer2 = std::move(Buffer2);
			}
			else
			{
				if (GetLastError() != ERROR_INVALID_LEVEL)
					Handle->ReadDone = true;
				else
					QueryResult = false;
			}
		}

		if (!QueryResult)
		{
			Handle->Extended = false;

			// recreate the handle to avoid weird bugs with some network emulators
			Handle->Object.Close();
			if (OpenDirectory())
			{
				QueryResult = Handle->Object.NtQueryDirectoryFile(Handle->BufferBase.data(), Handle->BufferBase.size(), FileBothDirectoryInformation, false, NamePart, true);
			}
		}

		if (!QueryResult)
			return nullptr;

		const auto& DirectoryInfo = view_as<FILE_ID_BOTH_DIR_INFORMATION>(Handle->BufferBase.data());
		DirectoryInfoToFindData(DirectoryInfo, FindData, Handle->Extended);
		Handle->NextOffset = DirectoryInfo.NextEntryOffset;
		return find_file_handle(Handle.release());
	}

	static bool FindNextFileInternal(const find_file_handle& Find, find_data& FindData)
	{
		bool Result = false;
		auto& Handle = *static_cast<far_find_file_handle_impl*>(Find.native_handle());
		bool Status = true, set_errcode = true;
		auto DirectoryInfo = std::bit_cast<const FILE_ID_BOTH_DIR_INFORMATION*>(Handle.BufferBase.data());
		if (Handle.NextOffset)
		{
			DirectoryInfo = view_as<const FILE_ID_BOTH_DIR_INFORMATION*>(DirectoryInfo, Handle.NextOffset);
		}
		else
		{
			if (Handle.ReadDone)
			{
				Status = false;
			}
			else
			{
				if (Handle.Buffer2)
				{
					Handle.BufferBase = std::move(Handle.Buffer2);
					DirectoryInfo = view_as<const FILE_ID_BOTH_DIR_INFORMATION*>(Handle.BufferBase.data());
				}
				else
				{
					Status = Handle.Object.NtQueryDirectoryFile(Handle.BufferBase.data(), Handle.BufferBase.size(), Handle.Extended? FileIdBothDirectoryInformation : FileBothDirectoryInformation, false, {}, false);
					set_errcode = false;
				}
			}
		}

		if (Status)
		{
			DirectoryInfoToFindData(*DirectoryInfo, FindData, Handle.Extended);
			Handle.NextOffset = DirectoryInfo->NextEntryOffset? Handle.NextOffset + DirectoryInfo->NextEntryOffset : 0;
			Result = true;
		}

		if (set_errcode)
			SetLastError(Result? ERROR_SUCCESS : ERROR_NO_MORE_FILES);

		return Result;
	}

	bool enum_files::get(bool Reset, find_data& Value) const
	{
		if (Reset)
		{
			// temporarily disable elevation to try the requested name first
			{
				SCOPED_ACTION(auto)(elevation::suppress(true));
				m_Handle = FindFirstFileInternal(m_Object, Value);
			}

			if (!m_Handle && GetLastError() == ERROR_ACCESS_DENIED)
			{
				if (m_ScanSymlink)
				{
					string_view Str = m_Object;
					// only links in the path should be processed, not the object name itself
					CutToSlash(Str);
					m_Handle = FindFirstFileInternal(nt_path(path::join(ConvertNameToReal(Str), PointToName(m_Object))), Value);
				}

				if (!m_Handle && ElevationRequired(ELEVATION_READ_REQUEST))
				{
					m_Handle = FindFirstFileInternal(m_Object, Value);
				}
			}

			if (!m_Handle)
				return false;
		}
		else
		{
			if (!FindNextFileInternal(m_Handle, Value))
				return false;
		}

		// skip ".." & "."
		if (Value.Attributes & FILE_ATTRIBUTE_DIRECTORY &&
			Value.FileName[0] == L'.' && ((Value.FileName.size() == 2 && Value.FileName[1] == L'.') || Value.FileName.size() == 1) &&
			// These "virtual" folders either don't have an SFN at all or it's the same as LFN:
			(!Value.HasAlternateFileName() || Value.AlternateFileName() == Value.FileName))
		{
			return get(false, Value);
		}

		return true;
	}

	//-------------------------------------------------------------------------

	static find_handle FindFirstFileName(const string_view FileName, const DWORD Flags, string& LinkName)
	{
		if (!imports.FindFirstFileNameW)
			return {};

		const auto NtFileName = nt_path(FileName);
		find_handle Handle;
		// BUGBUG check result
		(void)os::detail::ApiDynamicStringReceiver(LinkName, [&](std::span<wchar_t> Buffer)
		{
			auto BufferSize = static_cast<DWORD>(Buffer.size());
			Handle.reset(imports.FindFirstFileNameW(NtFileName.c_str(), Flags, &BufferSize, Buffer.data()));
			if (Handle)
				// FindFirstFileNameW always includes terminating \0 in the returned size
				return BufferSize - 1;
			return GetLastError() == ERROR_MORE_DATA? BufferSize : 0;
		});
		return Handle;
	}

	static bool FindNextFileName(const find_handle& hFindStream, string& LinkName)
	{
		if (!imports.FindNextFileNameW)
			return false;

		return os::detail::ApiDynamicStringReceiver(LinkName, [&](std::span<wchar_t> Buffer)
		{
			auto BufferSize = static_cast<DWORD>(Buffer.size());
			if (imports.FindNextFileNameW(hFindStream.native_handle(), &BufferSize, Buffer.data()))
				// FindNextFileNameW always includes terminating \0 in the returned size
				return BufferSize - 1;
			return GetLastError() == ERROR_MORE_DATA? BufferSize : 0;
		});
	}

	enum_names::enum_names(const string_view Object):
		m_Object(Object)
	{
	}

	bool enum_names::get(bool Reset, string& Value) const
	{
		if (Reset)
		{
			m_Handle = FindFirstFileName(m_Object, 0, Value);
			return m_Handle != nullptr;
		}

		return FindNextFileName(m_Handle, Value);
	}

	//-------------------------------------------------------------------------

	static bool FileStreamInformationToFindStreamData(const FILE_STREAM_INFORMATION& StreamInfo, WIN32_FIND_STREAM_DATA& StreamData)
	{
		const auto Length = StreamInfo.StreamNameLength / sizeof(wchar_t);
		if (!Length || Length >= std::size(StreamData.cStreamName))
			return false;

		*std::copy_n(std::cbegin(StreamInfo.StreamName), Length, StreamData.cStreamName) = {};
		StreamData.StreamSize = StreamInfo.StreamSize;
		return true;
	}

	static find_file_handle FindFirstStream(const string_view FileName, const STREAM_INFO_LEVELS InfoLevel, void* const FindStreamData, const DWORD Flags)
	{
		if (imports.FindFirstStreamW && imports.FindNextStreamW)
		{
			os_find_file_handle_impl Handle(imports.FindFirstStreamW(nt_path(FileName).c_str(), InfoLevel, FindStreamData, Flags));
			return find_file_handle(Handle? std::make_unique<os_find_file_handle_impl>(Handle.release()).release() : nullptr);
		}

		if (InfoLevel != FindStreamInfoStandard)
			return nullptr;

		auto Handle = std::make_unique<far_find_file_handle_impl>();

		if (!Handle->Object.Open(FileName, 0, file_share_all, nullptr, OPEN_EXISTING))
			return nullptr;

		const auto ReasonableSize = 1024;
		Handle->BufferBase.reset(ReasonableSize);

		for(;;)
		{
			// sometimes for directories NtQueryInformationFile returns STATUS_SUCCESS but doesn't fill the buffer
			edit_as<FILE_STREAM_INFORMATION>(Handle->BufferBase.data()).StreamNameLength = 0;

			NTSTATUS Result;
			if (Handle->Object.NtQueryInformationFile(Handle->BufferBase.data(), Handle->BufferBase.size(), FileStreamInformation, &Result))
				break;

			if (!os::detail::is_buffer_too_small(Result))
			{
				LOGWARNING(L"NtQueryInformationFile(): {}"sv, format_ntstatus(Result));
				Handle->BufferBase.reset();
				return nullptr;
			}

			Handle->BufferBase.reset(grow_exp(Handle->BufferBase.size(), {}));
		}

		const auto& StreamInfo = view_as<FILE_STREAM_INFORMATION>(Handle->BufferBase.data());
		Handle->NextOffset = StreamInfo.NextEntryOffset;
		const auto StreamData = static_cast<WIN32_FIND_STREAM_DATA*>(FindStreamData);

		if (!FileStreamInformationToFindStreamData(StreamInfo, *StreamData))
			return nullptr;

		return find_file_handle(Handle.release());
	}

	static bool FindNextStream(const find_file_handle& hFindStream, void* FindStreamData)
	{
		if (imports.FindFirstStreamW && imports.FindNextStreamW)
		{
			return imports.FindNextStreamW(static_cast<os_find_file_handle_impl*>(hFindStream.native_handle())->native_handle(), FindStreamData) != FALSE;
		}

		const auto Handle = static_cast<far_find_file_handle_impl*>(hFindStream.native_handle());

		if (!Handle->NextOffset)
			return false;

		const auto& StreamInfo = view_as<FILE_STREAM_INFORMATION>(Handle->BufferBase.data() + Handle->NextOffset);
		Handle->NextOffset = StreamInfo.NextEntryOffset? Handle->NextOffset + StreamInfo.NextEntryOffset : 0;
		const auto StreamData = static_cast<WIN32_FIND_STREAM_DATA*>(FindStreamData);

		return FileStreamInformationToFindStreamData(StreamInfo, *StreamData);
	}

	enum_streams::enum_streams(const string_view Object):
		m_Object(Object)
	{
	}

	bool enum_streams::get(bool Reset, WIN32_FIND_STREAM_DATA& Value) const
	{
		if (Reset)
		{
			m_Handle = FindFirstStream(m_Object, FindStreamInfoStandard, &Value, 0);
			return m_Handle != nullptr;
		}

		return FindNextStream(m_Handle, &Value);
	}

	//-------------------------------------------------------------------------

	enum_volumes::enum_volumes() = default;

	bool enum_volumes::get(bool Reset, string& Value) const
	{
		// A reasonable size for the buffer to accommodate the largest possible volume UUID path is 50 characters.
		wchar_t VolumeName[50];

		if (Reset)
		{
			m_Handle.reset(FindFirstVolume(VolumeName, static_cast<DWORD>(std::size(VolumeName))));
			if (!m_Handle)
			{
				return false;
			}
		}
		else
		{
			if (!FindNextVolume(m_Handle.native_handle(), VolumeName, static_cast<DWORD>(std::size(VolumeName))))
			{
				return false;
			}
		}

		Value = VolumeName;
		return true;
	}

	//-------------------------------------------------------------------------

	enum_devices::enum_devices(string_view const Object)
	{
		m_Object = os::detail::make_readonly_unicode_string(Object);

		OBJECT_ATTRIBUTES Attributes;
		InitializeObjectAttributes(&Attributes, &m_Object, 0, nullptr, nullptr)

		if (const auto Result = imports.NtOpenDirectoryObject(std::out_ptr(m_Handle), GENERIC_READ, &Attributes); !NT_SUCCESS(Result))
		{
			LOGWARNING(L"NtOpenDirectoryObject({}): {}"sv, Object, format_ntstatus(Result));
			return;
		}

		m_Buffer.reset(32 * 1024);
	}

	bool enum_devices::get(bool const Reset, string_view& Value) const
	{
		if (!m_Handle)
			return false;

		const auto Entries = std::bit_cast<OBJECT_DIRECTORY_INFORMATION const*>(m_Buffer.data());

		if (Reset || !Entries[*m_Index].Name.Length)
		{
			m_Index.reset();

			if (const auto Result = imports.NtQueryDirectoryObject(m_Handle.native_handle(), m_Buffer.data(), static_cast<ULONG>(m_Buffer.size()), false, Reset, &m_Context, {}); !NT_SUCCESS(Result))
			{
				if (Result != STATUS_NO_MORE_ENTRIES)
					LOGWARNING(L"NtQueryDirectoryObject(): {}"sv, format_ntstatus(Result));

				return false;
			}

			m_Index = 0;
		}

		Value = os::detail::make_string_view(Entries[*m_Index].Name);
		++*m_Index;

		return true;
	}
#else
	enum_files::enum_files(string_view const Object, bool /*ScanSymlink*/):
		m_Object(full_path(Object))
	{
	}

	bool enum_files::get(bool const Reset, find_data& Value) const
	{
		const auto Name = name_part(m_Object);

		if (Reset)
		{
			m_Directory.reset();

			if (Name.empty())
			{
				errno = ENOENT;
				return false;
			}

			if (!has_wildcards(Name))
				return fill_find_data(AT_FDCWD, to_native(m_Object).c_str(), Name, Value);

			const auto Directory = string_view(m_Object).substr(0, Name.data() - m_Object.data());
			m_Directory.reset(opendir(Directory.empty()? "." : to_native(Directory).c_str()));
		}

		if (!m_Directory)
			return false;

		// "*/"
		const auto is_suitable = [&]{ return !m_Object.ends_with(L'/') || Value.Attributes & FILE_ATTRIBUTE_DIRECTORY; };

		for (;;)
		{
			errno = 0;
			const auto Entry = readdir(m_Directory.get());
			if (!Entry)
				return false;

			if (Entry->d_name == "."sv || Entry->d_name == ".."sv)
				continue;

			const auto EntryName = from_native(Entry->d_name);
			if (!match_wildcards(EntryName, Name))
				continue;

			if (fill_find_data(dirfd(m_Directory.get()), Entry->d_name, EntryName, Value))
			{
				if (is_suitable())
					return true;

				continue;
			}

			// Already deleted
			if (errno == ENOENT)
				continue;

			// It is possible to have a permission to list a directory, but not to access its items.
			// The item exists, so return at least what we know about it.
			Value = {};
			Value.FileName = EntryName;
			Value.FileId = Entry->d_ino;
			Value.Attributes =
				(Entry->d_type == DT_DIR? FILE_ATTRIBUTE_DIRECTORY : 0) |
				(Entry->d_type == DT_LNK? FILE_ATTRIBUTE_REPARSE_POINT : 0) |
				(is_hidden_name(EntryName)? FILE_ATTRIBUTE_HIDDEN : 0);

			if (!Value.Attributes)
				Value.Attributes = FILE_ATTRIBUTE_NORMAL;

			if (Entry->d_type == DT_LNK)
				Value.ReparseTag = IO_REPARSE_TAG_SYMLINK;

			if (!is_suitable())
				continue;

			return true;
		}
	}

	bool is_allocation_size_read(find_data const&)
	{
		// 0 is a valid value for sparse and inline files
		return true;
	}

	bool get_allocation_size(string_view const FileName, unsigned long long& AllocationSize)
	{
		struct statx Status;
		if (!get_link_status(native_path(FileName), Status))
			return false;

		AllocationSize = Status.stx_blocks * 512;
		return true;
	}
#endif

	//-------------------------------------------------------------------------

	file::file():
		m_Pointer(),
		m_NeedSyncPointer(),
		m_ShareMode()
	{
	}

#ifdef _WIN32
	file::file(handle&& Handle):
		m_Handle(std::move(Handle)),
		m_Pointer(),
		m_NeedSyncPointer(),
		m_ShareMode()
	{
		LARGE_INTEGER NewPointer;
		SetFilePointerEx(m_Handle.native_handle(), {}, &NewPointer, FILE_CURRENT);
		m_Pointer = NewPointer.QuadPart;
	}
#endif

	file::operator bool() const noexcept
	{
		return m_Handle.operator bool();
	}

	bool file::Open(const string_view Object, const DWORD DesiredAccess, const DWORD ShareMode, SECURITY_ATTRIBUTES* SecurityAttributes, const DWORD CreationDistribution, const DWORD FlagsAndAttributes, const file* TemplateFile, const bool ForceElevation)
	{
		assert(!m_Handle);

		m_Pointer = 0;
		m_NeedSyncPointer = false;

#ifdef _WIN32
		const auto TemplateFileHandle = TemplateFile? TemplateFile->m_Handle.native_handle() : nullptr;

		m_Handle = create_file(Object, DesiredAccess, ShareMode, SecurityAttributes, CreationDistribution, FlagsAndAttributes, TemplateFileHandle, ForceElevation);
#else
		m_Handle.close();
		m_PointerError = 0;
		m_AppendOnly = false;

		// There are no mandatory locks in POSIX, so ShareMode has no effect
		if (TemplateFile || ForceElevation)
			errno = ENOTSUP;
		else
			m_Handle = open_file(Object, DesiredAccess, SecurityAttributes, CreationDistribution, FlagsAndAttributes);

		if (m_Handle)
			m_AppendOnly = (DesiredAccess & FILE_APPEND_DATA) && !(DesiredAccess & (GENERIC_WRITE | GENERIC_ALL | FILE_WRITE_DATA));

#ifdef __APPLE__
		// The system does not enforce that, see open_file. SetPointer never resets this error.
		if (m_Handle && !(DesiredAccess & (GENERIC_READ | GENERIC_WRITE | GENERIC_ALL | FILE_READ_DATA | FILE_WRITE_DATA | FILE_APPEND_DATA)))
			m_PointerError = EBADF;
#endif
#endif

		if (!m_Handle)
		{
			m_Name.clear();
			m_ShareMode = 0;
			return false;
		}

		m_Name = Object;
		m_ShareMode = ShareMode;
		return true;
	}

	bool file::Read(void* Buffer, size_t NumberOfBytesToRead, size_t& NumberOfBytesRead) const
	{
		assert(NumberOfBytesToRead <= std::numeric_limits<DWORD>::max());

#ifdef _WIN32
		SyncPointer();

		NumberOfBytesRead = 0;
		DWORD BytesRead = 0;

		if (!ReadFile(m_Handle.native_handle(), Buffer, static_cast<DWORD>(NumberOfBytesToRead), &BytesRead, nullptr))
			return false;
#else
		NumberOfBytesRead = 0;

		if (!SyncPointer())
			return false;

		ssize_t BytesRead;
		do
			BytesRead = read(m_Handle.native_handle(), Buffer, NumberOfBytesToRead);
		while (BytesRead < 0 && errno == EINTR);

		if (BytesRead < 0)
			return false;
#endif

		NumberOfBytesRead = BytesRead;
		m_Pointer += NumberOfBytesRead;
		return true;
	}

	bool file::Write(const void* Buffer, size_t NumberOfBytesToWrite) const
	{
		assert(NumberOfBytesToWrite <= std::numeric_limits<DWORD>::max());

#ifdef _WIN32
		SyncPointer();

		DWORD BytesWritten = 0;
		if (!WriteFile(m_Handle.native_handle(), Buffer, static_cast<DWORD>(NumberOfBytesToWrite), &BytesWritten, nullptr))
			return false;

		m_Pointer += BytesWritten;
#else
		if (!SyncPointer())
			return false;

		// Unlike WriteFile, write can legitimately write less than requested
		for (auto Data = static_cast<const char*>(Buffer); NumberOfBytesToWrite;)
		{
			const auto BytesWritten = write(m_Handle.native_handle(), Data, NumberOfBytesToWrite);
			if (BytesWritten < 0)
			{
				if (errno == EINTR)
					continue;

				return false;
			}

			// No progress and no error, e.g. a broken driver. Do not try forever.
			if (!BytesWritten)
			{
				errno = EIO;
				return false;
			}

			Data += BytesWritten;
			NumberOfBytesToWrite -= BytesWritten;
			m_Pointer += BytesWritten;

			if (m_AppendOnly)
			{
				// The data goes to the end of the file, regardless of the current position.
				// An error means that the object is not seekable, so there is nothing to correct.
				if (const auto NewPointer = lseek(m_Handle.native_handle(), 0, SEEK_CUR); NewPointer >= 0)
					m_Pointer = NewPointer;
			}
		}
#endif
		return true;
	}

	unsigned long long file::GetPointer() const
	{
		return m_Pointer;
	}

	bool file::SetPointer(long long DistanceToMove, unsigned long long* NewFilePointer, DWORD MoveMethod) const
	{
#ifndef _WIN32
		const auto fail = [&](int const Error)
		{
			m_PointerError = Error;
			errno = Error;
			return false;
		};

		if (!m_Handle)
			return fail(EBADF);

#ifdef __APPLE__
		// Opened only for the attributes
		if (m_PointerError == EBADF)
			return fail(EBADF);
#endif

		unsigned long long Base = 0;

		switch (MoveMethod)
		{
		case FILE_BEGIN:
			break;

		case FILE_CURRENT:
			// The current position is unknown
			if (m_PointerError)
				return fail(m_PointerError);

			Base = m_Pointer;
			break;

		case FILE_END:
			if (!GetSize(Base))
				return fail(errno);
			break;

		default:
			return fail(EINVAL);
		}

		off_t Position;
		if (__builtin_add_overflow(Base, DistanceToMove, &Position))
			return fail(DistanceToMove < 0? EINVAL : EOVERFLOW);

		if (Position < 0)
			return fail(EINVAL);

		// Do it right away: the position can be valid, but not supported by the file system or the object
		if (m_NeedSyncPointer || static_cast<unsigned long long>(Position) != m_Pointer)
		{
			const auto NewPosition = lseek(m_Handle.native_handle(), Position, SEEK_SET);
			if (NewPosition < 0)
				return fail(errno);

			m_NeedSyncPointer = false;
			m_Pointer = NewPosition;

			// Some devices accept everything and do nothing
			if (NewPosition != Position)
				return fail(ESPIPE);
		}

		m_PointerError = 0;

		if (NewFilePointer)
			*NewFilePointer = m_Pointer;

		return true;
#else
		const auto OldPointer = m_Pointer;

		switch (MoveMethod)
		{
		case FILE_BEGIN:
			m_Pointer = DistanceToMove;
			break;

		case FILE_CURRENT:
			m_Pointer += DistanceToMove;
			break;

		case FILE_END:
			{
				unsigned long long Size = 0;
				// BUGBUG check result
				(void)GetSize(Size);
				m_Pointer = Size + DistanceToMove;
			}
			break;
		}

		if (OldPointer != m_Pointer)
		{
			m_NeedSyncPointer = true;
		}

		if (NewFilePointer)
		{
			*NewFilePointer = m_Pointer;
		}

		return true;
#endif
	}

	bool file::SetEnd()
	{
#ifdef _WIN32
		SyncPointer();
		if (SetEndOfFile(m_Handle.native_handle()))
			return true;

		if (!m_Name.empty() && GetLastError() == ERROR_INVALID_PARAMETER) // OSX buggy SMB workaround
		{
			const auto fsize = GetPointer();
			Close();
			if (Open(m_Name, GENERIC_WRITE, m_ShareMode, nullptr, OPEN_EXISTING, 0))
			{
				SetPointer(fsize, nullptr, FILE_BEGIN);
				SyncPointer();
				return SetEndOfFile(m_Handle.native_handle()) != FALSE;
			}
		}

		return false;
#else
		if (!SyncPointer())
			return false;

		// ftruncate allows that, but the right to append is not the right to delete
		if (m_AppendOnly)
		{
			errno = EACCES;
			return false;
		}

		int Result;
		do
			Result = ftruncate(m_Handle.native_handle(), m_Pointer);
		while (Result < 0 && errno == EINTR);

		return Result == 0;
#endif
	}

#ifdef _WIN32
	bool file::GetTime(
		chrono::time_point* const CreationTime,
		chrono::time_point* const LastAccessTime,
		chrono::time_point* const LastWriteTime,
		chrono::time_point* const ChangeTime
	) const
	{
		const auto convert_time = [](LARGE_INTEGER const& From, chrono::time_point* const To)
		{
			if (To)
				*To = chrono::nt_clock::from_hectonanoseconds(From.QuadPart);
		};

		FILE_BASIC_INFORMATION fbi;

		if (!NtQueryInformationFile(&fbi, sizeof fbi, FileBasicInformation))
			return false;

		convert_time(fbi.CreationTime, CreationTime);
		convert_time(fbi.LastAccessTime, LastAccessTime);
		convert_time(fbi.LastWriteTime, LastWriteTime);
		convert_time(fbi.ChangeTime, ChangeTime);

		return true;
	}

	bool file::SetTime(
		chrono::time_point const CreationTime,
		chrono::time_point const LastAccessTime,
		chrono::time_point const LastWriteTime,
		chrono::time_point const ChangeTime
	) const
	{
		const auto convert_time = [](chrono::time_point const From, LARGE_INTEGER& To)
		{
			To.QuadPart = chrono::nt_clock::to_hectonanoseconds(From);
		};

		FILE_BASIC_INFORMATION fbi{};

		convert_time(CreationTime, fbi.CreationTime);
		convert_time(LastAccessTime, fbi.LastAccessTime);
		convert_time(LastWriteTime, fbi.LastWriteTime);
		convert_time(ChangeTime, fbi.ChangeTime);

		IO_STATUS_BLOCK IoStatusBlock;
		const auto Status = imports.NtSetInformationFile(m_Handle.native_handle(), &IoStatusBlock, &fbi, sizeof fbi, FileBasicInformation);
		set_last_error_from_ntstatus(Status);

		return NT_SUCCESS(Status);
	}

	bool file::GetSize(unsigned long long& Size) const
	{
		GET_LENGTH_INFORMATION gli;

		if (!GetFileSizeEx(m_Handle.native_handle(), &gli.Length) && !IoControl(IOCTL_DISK_GET_LENGTH_INFO, nullptr, 0, &gli, sizeof(gli)))
			return false;

		Size = gli.Length.QuadPart;
		return true;
	}

	bool file::FlushBuffers() const
	{
		return FlushFileBuffers(m_Handle.native_handle()) != FALSE;
	}

	bool file::GetInformation(BY_HANDLE_FILE_INFORMATION& info) const
	{
		return GetFileInformationByHandle(m_Handle.native_handle(), &info) != FALSE;
	}

	bool file::IoControl(DWORD IoControlCode, void* InBuffer, DWORD InBufferSize, void* OutBuffer, DWORD OutBufferSize, DWORD* BytesReturned, OVERLAPPED* Overlapped) const
	{
		DWORD BytesReturnedFallback = 0;
		if (!BytesReturned)
			BytesReturned = &BytesReturnedFallback;
		return DeviceIoControl(m_Handle.native_handle(), IoControlCode, InBuffer, InBufferSize, OutBuffer, OutBufferSize, BytesReturned, Overlapped) != FALSE;
	}

	bool file::GetStorageDependencyInformation(GET_STORAGE_DEPENDENCY_FLAG Flags, ULONG StorageDependencyInfoSize, PSTORAGE_DEPENDENCY_INFO StorageDependencyInfo, PULONG SizeUsed) const
	{
		if (!imports.GetStorageDependencyInformation)
			return false;

		const auto Result = imports.GetStorageDependencyInformation(m_Handle.native_handle(), Flags, StorageDependencyInfoSize, StorageDependencyInfo, SizeUsed);
		SetLastError(Result);
		return Result == ERROR_SUCCESS;
	}

	bool file::NtQueryDirectoryFile(void* FileInformation, size_t Length, FILE_INFORMATION_CLASS FileInformationClass, bool ReturnSingleEntry, string_view const FileName, bool RestartScan, NTSTATUS* Status) const
	{
		IO_STATUS_BLOCK IoStatusBlock;
		PUNICODE_STRING pNameString = nullptr;
		UNICODE_STRING NameString;
		if (!FileName.empty())
		{
			NameString = os::detail::make_readonly_unicode_string(FileName);
			pNameString = &NameString;
		}
		const auto di = static_cast<FILE_ID_BOTH_DIR_INFORMATION*>(FileInformation);
		di->NextEntryOffset = 0xffffffffUL;

		const auto Result = imports.NtQueryDirectoryFile(m_Handle.native_handle(), nullptr, nullptr, nullptr, &IoStatusBlock, FileInformation, static_cast<ULONG>(Length), FileInformationClass, ReturnSingleEntry, pNameString, RestartScan);
		set_last_error_from_ntstatus(Result);

		if (Status)
		{
			*Status = Result;
		}

		return NT_SUCCESS(Result) && (di->NextEntryOffset != 0xffffffffUL);
	}

	bool file::NtQueryInformationFile(void* FileInformation, size_t Length, FILE_INFORMATION_CLASS FileInformationClass, NTSTATUS* Status) const
	{
		IO_STATUS_BLOCK IoStatusBlock;
		const auto Result = imports.NtQueryInformationFile(m_Handle.native_handle(), &IoStatusBlock, FileInformation, static_cast<ULONG>(Length), FileInformationClass);
		set_last_error_from_ntstatus(Result);

		if (Status)
			*Status = Result;

		return NT_SUCCESS(Result);
	}

	static bool GetObjectName(HANDLE hFile, string& ObjectName)
	{
		// https://docs.microsoft.com/en-us/windows-hardware/drivers/ddi/content/ntifs/nf-ntifs-obquerynamestring
		// A reasonable size for the buffer to accommodate most object names is 1024 bytes.
		const auto ReasonableSize = 1024;
		block_ptr<OBJECT_NAME_INFORMATION, ReasonableSize> Buffer(ReasonableSize);

		for (;;)
		{
			ULONG ReturnSize{};
			const auto Result = imports.NtQueryObject(hFile, ObjectNameInformation, Buffer.data(), static_cast<unsigned long>(Buffer.size()), &ReturnSize);
			if (NT_SUCCESS(Result))
				break;

			if (!os::detail::is_buffer_too_small(Result))
			{
				LOGWARNING(L"NtQueryObject(): {}"sv, format_ntstatus(Result));
				Buffer.reset();
				return false;
			}

			Buffer.reset(ReturnSize? ReturnSize : grow_exp(Buffer.size(), {}));
		}

		ObjectName = os::detail::make_string_view(Buffer->Name);
		return true;
	}

	static int MatchNtPathRoot(string_view const NtPath, const string_view DeviceName)
	{
		string TargetPath;
		if (!resolve_kernel_link(DeviceName, TargetPath))
			return 0;

		if (PathStartsWith(NtPath, TargetPath))
			return static_cast<int>(TargetPath.size());

		// path could be an Object Manager symlink, try to resolve
		if (!resolve_kernel_link(TargetPath, TargetPath))
			return 0;

		if (PathStartsWith(NtPath, TargetPath))
			return static_cast<int>(TargetPath.size());

		return 0;
	}

	static bool nt_path_to_win32_path(string& NtPath)
	{
		const auto ReplaceRoot = [&](const auto& OldRoot, const auto& NewRoot)
		{
			if (!NtPath.starts_with(OldRoot))
				return false;

			NtPath.replace(0, OldRoot.size(), NewRoot);
			return true;
		};

		// simple way to handle network paths
		for (const auto NetworkPrefix: {
			L"\\Device\\LanmanRedirector\\"sv,
			L"\\Device\\Mup\\"sv,
			L"\\Device\\WinDfs\\Root\\"sv
		})
		{
			if (ReplaceRoot(NetworkPrefix, L"\\\\"sv))
				return true;
		}

		// Mapped drives resolve to \Device\WinDfs\X:<whatever>\server\share
		if (const auto DfsPrefix = L"\\Device\\WinDfs\\"sv; NtPath.starts_with(DfsPrefix))
		{
			const auto ServerStart = NtPath.find(L'\\', DfsPrefix.size());
			NtPath.replace(0, ServerStart, 1, L'\\');
			return true;
		}

		// try to convert NT path (\Device\HarddiskVolume1) to drive letter
		for (const auto& i: enum_drives(get_logical_drives()))
		{
			if (const auto Len = MatchNtPathRoot(NtPath, drive::get_win32nt_device_path(i)))
			{
				NtPath.replace(0, Len, drive::get_device_path(i));
				return true;
			}
		}

		// try to convert NT path (\Device\HarddiskVolume1) to \\?\Volume{...} path
		for (const auto& VolumeName: enum_volumes())
		{
			if (const auto Len = MatchNtPathRoot(NtPath, DeleteEndSlash(VolumeName)))
			{
				NtPath.replace(0, Len, VolumeName);
				return true;
			}
		}

		return false;
	}

	static bool internalNtQueryGetFinalPathNameByHandle(HANDLE hFile, string& FinalFilePath)
	{
		return GetObjectName(hFile, FinalFilePath) && nt_path_to_win32_path(FinalFilePath);
	}

	bool file::GetFinalPathName(string& FinalFilePath) const
	{
		const auto GetFinalPathNameByHandleGuarded = [](HANDLE File, wchar_t* Buffer, DWORD Size, DWORD Flags)
		{
			// It seems that Microsoft has forgotten to put an exception handler around this function.
			// It causes EXCEPTION_ACCESS_VIOLATION (read from 0) in kernel32 under certain conditions,
			// e.g. badly written file system drivers or weirdly formatted volumes.
			return seh_try_no_ui(
			[&]
			{
				return imports.GetFinalPathNameByHandle(File, Buffer, Size, Flags);
			},
			[](DWORD)
			{
				SetLastError(ERROR_UNHANDLED_EXCEPTION);
				return 0ul;
			});
		};

		const auto GetFinalPathNameByHandleImpl = [&]
		{
			return os::detail::ApiDynamicStringReceiver(FinalFilePath, [&](std::span<wchar_t> Buffer)
			{
				return GetFinalPathNameByHandleGuarded(m_Handle.native_handle(), Buffer.data(), static_cast<DWORD>(Buffer.size()), VOLUME_NAME_GUID);
			});
		};

		return (imports.GetFinalPathNameByHandleW && GetFinalPathNameByHandleImpl()) || internalNtQueryGetFinalPathNameByHandle(m_Handle.native_handle(), FinalFilePath);
	}
#else
	bool file::GetTime(
		chrono::time_point* const CreationTime,
		chrono::time_point* const LastAccessTime,
		chrono::time_point* const LastWriteTime,
		chrono::time_point* const ChangeTime
	) const
	{
		struct statx Status;
		if (!get_handle_status(m_Handle.native_handle(), Status))
			return false;

		get_times(Status, CreationTime, LastAccessTime, LastWriteTime, ChangeTime);
		return true;
	}

	bool file::SetTime(
		chrono::time_point const CreationTime,
		chrono::time_point const LastAccessTime,
		chrono::time_point const LastWriteTime,
		chrono::time_point const ChangeTime
	) const
	{
		// These are maintained by the system and cannot be set
		if (CreationTime != chrono::time_point{} || ChangeTime != chrono::time_point{})
		{
			errno = ENOTSUP;
			return false;
		}

		const timespec Times[]{ to_timespec(LastAccessTime), to_timespec(LastWriteTime) };
#ifdef __APPLE__
		return futimens(m_Handle.native_handle(), Times) == 0;
#else
		// Not futimens: it does not work with O_PATH
		return utimensat(m_Handle.native_handle(), "", Times, AT_EMPTY_PATH) == 0;
#endif
	}

	bool file::GetSize(unsigned long long& Size) const
	{
		struct statx Status;
		if (!get_handle_status(m_Handle.native_handle(), Status))
			return false;

		if (S_ISREG(Status.stx_mode))
		{
			Size = Status.stx_size;
			return true;
		}

		if (S_ISBLK(Status.stx_mode))
		{
			uint64_t DeviceSize;
#ifdef __APPLE__
			uint32_t BlockSize;
			if (ioctl(m_Handle.native_handle(), DKIOCGETBLOCKSIZE, &BlockSize) != 0 || ioctl(m_Handle.native_handle(), DKIOCGETBLOCKCOUNT, &DeviceSize) != 0)
				return false;

			DeviceSize *= BlockSize;
#else
			if (ioctl(m_Handle.native_handle(), BLKGETSIZE64, &DeviceSize) != 0)
				return false;
#endif

			Size = DeviceSize;
			return true;
		}

		errno = S_ISDIR(Status.stx_mode)? EISDIR : ESPIPE;
		return false;
	}

	bool file::FlushBuffers() const
	{
#ifdef __APPLE__
		// fsync does not flush the cache of the device. Not all file systems support this.
		if (fcntl(m_Handle.native_handle(), F_FULLFSYNC) != -1)
			return true;
#endif
		return fsync(m_Handle.native_handle()) == 0;
	}

	bool file::IsSparse() const
	{
		struct statx Status;
		return
			get_handle_status(m_Handle.native_handle(), Status) &&
			S_ISREG(Status.stx_mode) &&
#ifdef __APPLE__
			// Transparently compressed files and the ones that are still in the cloud take less space, but have no holes
			!(Status.stx_flags & (UF_COMPRESSED | SF_DATALESS)) &&
#endif
			Status.stx_blocks * 512 < Status.stx_size;
	}

	bool file::GetAllocatedRange(unsigned long long const Offset, unsigned long long& Begin, unsigned long long& End) const
	{
		// lseek moves the real pointer
		m_NeedSyncPointer = true;

		const auto Data = lseek(m_Handle.native_handle(), Offset, SEEK_DATA);
#ifdef __APPLE__
		// Unlike Linux, there is no default implementation for the file systems without holes
		if (Data < 0 && any_of(errno, ENOTTY, EINVAL, ENOTSUP))
		{
			unsigned long long Size;
			if (!GetSize(Size))
				return false;

			if (Offset >= Size)
			{
				errno = ENXIO;
				return false;
			}

			Begin = Offset;
			End = Size;
			return true;
		}
#endif
		if (Data < 0)
			return false;

		// There is always an implicit hole at the end
		const auto Hole = lseek(m_Handle.native_handle(), Data, SEEK_HOLE);
		if (Hole < 0)
			return false;

		Begin = Data;
		End = Hole;
		return true;
	}

	bool file::GetFinalPathName(string& FinalFilePath) const
	{
		string Path;
#ifdef __APPLE__
		char Buffer[PATH_MAX];
		if (fcntl(m_Handle.native_handle(), F_GETPATH, Buffer) == -1)
			return false;

		Path = from_native(Buffer);
#else
		if (!read_link(("/proc/self/fd/" + std::to_string(m_Handle.native_handle())).c_str(), Path))
			return false;
#endif

		// The path could be already deleted, replaced, or never exist (e.g. a pipe)
		struct statx HandleStatus, PathStatus;
		if (!get_handle_status(m_Handle.native_handle(), HandleStatus) || !get_link_status(to_native(Path), PathStatus))
			return false;

		if (
			HandleStatus.stx_ino != PathStatus.stx_ino ||
			HandleStatus.stx_dev_major != PathStatus.stx_dev_major ||
			HandleStatus.stx_dev_minor != PathStatus.stx_dev_minor
		)
		{
			errno = ENOENT;
			return false;
		}

		FinalFilePath = std::move(Path);
		return true;
	}
#endif

	void file::Close()
	{
		m_Handle.close();
	}

	bool file::Eof() const
	{
		const auto Ptr = GetPointer();
		unsigned long long Size = 0;
		// BUGBUG check result
		(void)GetSize(Size);
		return Ptr >= Size;
	}

	const string& file::GetName() const
	{
		return m_Name;
	}

#ifdef _WIN32
	const handle& file::get() const
	{
		return m_Handle;
	}
#endif

#ifdef _WIN32
	void file::SyncPointer() const
	{
		if (!m_NeedSyncPointer)
			return;

		LARGE_INTEGER Distance, NewPointer;
		Distance.QuadPart = m_Pointer;
		if (!SetFilePointerEx(m_Handle.native_handle(), Distance, &NewPointer, FILE_BEGIN))
			return;

		m_Pointer = NewPointer.QuadPart;
		m_NeedSyncPointer = false;
	}
#else
	bool file::SyncPointer() const
	{
		if (!m_Handle)
		{
			errno = EBADF;
			return false;
		}

		if (m_PointerError)
		{
			errno = m_PointerError;
			return false;
		}

		// SetPointer moves the real pointer itself, so it is only needed after GetAllocatedRange
		if (!m_NeedSyncPointer)
			return true;

		return SetPointer(m_Pointer, nullptr, FILE_BEGIN);
	}
#endif

	//-------------------------------------------------------------------------

	struct file_walker::Chunk
	{
		unsigned long long Offset;
		DWORD Size;

		Chunk(unsigned long long Offset, DWORD Size):
			Offset(Offset),
			Size(Size)
		{
		}
	};

	file_walker::file_walker() = default;

	file_walker::~file_walker() = default;

	bool file_walker::InitWalk(size_t BlockSize)
	{
		if (!GetSize(m_FileSize) || !m_FileSize)
			return false;

		m_ChunkSize = static_cast<DWORD>(BlockSize);

#ifdef _WIN32
		BY_HANDLE_FILE_INFORMATION bhfi;
		m_IsSparse = GetInformation(bhfi) && bhfi.dwFileAttributes & FILE_ATTRIBUTE_SPARSE_FILE;
#else
		m_IsSparse = IsSparse();
#endif

		if (!m_IsSparse)
		{
			m_AllocSize = m_FileSize;
			m_ChunkList.emplace_back(0, static_cast<DWORD>(std::min(static_cast<unsigned long long>(BlockSize), m_FileSize)));
			m_CurrentChunk = m_ChunkList.begin();
			return true;
		}

#ifdef _WIN32
		FILE_ALLOCATED_RANGE_BUFFER QueryRange{};
		QueryRange.Length.QuadPart = m_FileSize;

		for (;;)
		{
			FILE_ALLOCATED_RANGE_BUFFER Ranges[512];
			DWORD BytesReturned;
			const auto QueryResult = IoControl(FSCTL_QUERY_ALLOCATED_RANGES, &QueryRange, sizeof(QueryRange), Ranges, sizeof(Ranges), &BytesReturned);
			if ((!QueryResult && GetLastError() != ERROR_MORE_DATA) || !BytesReturned)
				break;

			for (const auto& i: std::span(Ranges, BytesReturned / sizeof(*Ranges)))
			{
				m_AllocSize += i.Length.QuadPart;
				for (unsigned long long j = i.FileOffset.QuadPart, RangeEndOffset = i.FileOffset.QuadPart + i.Length.QuadPart; j < RangeEndOffset; j += m_ChunkSize)
				{
					m_ChunkList.emplace_back(j, static_cast<DWORD>(std::min(RangeEndOffset - j, static_cast<unsigned long long>(m_ChunkSize))));
				}
			}

			QueryRange.FileOffset.QuadPart = m_ChunkList.back().Offset + m_ChunkList.back().Size;
			QueryRange.Length.QuadPart = m_FileSize - QueryRange.FileOffset.QuadPart;
		}
#else
		for (unsigned long long Begin, End = 0; End < m_FileSize && GetAllocatedRange(End, Begin, End);)
		{
			m_AllocSize += End - Begin;
			for (auto i = Begin; i < End; i += m_ChunkSize)
			{
				m_ChunkList.emplace_back(i, static_cast<DWORD>(std::min(End - i, static_cast<unsigned long long>(m_ChunkSize))));
			}
		}
#endif

		m_CurrentChunk = m_ChunkList.begin();
		return !m_ChunkList.empty();
	}

	bool file_walker::Step()
	{
		if (!m_IsSparse)
		{
			const auto NewOffset = (!m_CurrentChunk->Size) ? 0 : m_CurrentChunk->Offset + m_ChunkSize;
			if (NewOffset >= m_FileSize)
				return false;

			m_CurrentChunk->Offset = NewOffset;
			const auto rest = m_FileSize - NewOffset;
			m_CurrentChunk->Size = (rest >= m_ChunkSize) ? m_ChunkSize : rest;
			m_ProcessedSize += m_CurrentChunk->Size;
			return true;
		}

		++m_CurrentChunk;
		if (m_CurrentChunk == m_ChunkList.end())
			return false;

		SetPointer(m_CurrentChunk->Offset, nullptr, FILE_BEGIN);
		m_ProcessedSize += m_CurrentChunk->Size;
		return true;
	}

	unsigned long long file_walker::GetChunkOffset() const
	{
		return m_CurrentChunk->Offset;
	}

	DWORD file_walker::GetChunkSize() const
	{
		return m_CurrentChunk->Size;
	}

	int file_walker::GetPercent() const
	{
		return ToPercent(m_ProcessedSize, m_AllocSize);
	}

	//-------------------------------------------------------------------------
	filebuf::filebuf(const file& File, std::ios::openmode Mode, size_t BufferSize):
		m_File(File),
		m_Mode(Mode),
		m_Buffer(BufferSize)
	{
		if (!(m_Mode & std::ios::in) == !(m_Mode & std::ios::out))
			throw far_fatal_exception(L"Unsupported mode"sv);

		reset_get_area();
		reset_put_area();
	}

	filebuf::int_type filebuf::underflow()
	{
		if (!m_File)
			throw far_fatal_exception(L"File not opened"sv);

		if (!(m_Mode & std::ios::in))
			throw far_fatal_exception(L"Buffer not opened for reading"sv);

		size_t Read;
		if (!m_File.Read(m_Buffer.data(), m_Buffer.size() * sizeof(char), Read))
			throw far_exception(L"Read error"sv);

		if (!Read)
			return traits_type::eof();

		setg(m_Buffer.data(), m_Buffer.data(), m_Buffer.data() + Read / sizeof(char));
		return m_Buffer[0];
	}

	filebuf::int_type filebuf::overflow(int_type Ch)
	{
		if (!m_File)
			throw far_fatal_exception(L"File not opened"sv);

		if (!(m_Mode & std::ios::out))
			throw far_fatal_exception(L"Buffer not opened for writing"sv);

		if (pptr() != pbase())
		{
			if (!m_File.Write(pbase(), static_cast<size_t>(pptr() - pbase()) * sizeof(char)))
				throw far_exception(L"Write error"sv);
		}

		reset_put_area();

		if (!traits_type::eq_int_type(Ch, traits_type::eof()))
			sputc(Ch);

		return 0;
	}

	int filebuf::sync()
	{
		if (m_Mode & std::ios::in)
			reset_get_area();

		if (m_Mode & std::ios::out)
			overflow(traits_type::eof());

		return 0;
	}

	bool filebuf::adjust_pos_in_cache(std::streamoff Offset)
	{
		if (m_Mode & std::ios::in)
		{
			if (gptr() + Offset >= eback() && gptr() + Offset < egptr())
			{
				gbump(Offset);
				return true;
			}
		}
		else if (m_Mode & std::ios::out)
		{
			if (pptr() + Offset >= pbase() && pptr() + Offset < epptr())
			{
				pbump(Offset);
				return true;
			}
		}
		return false;
	}

	filebuf::pos_type filebuf::seekoff(off_type Offset, std::ios::seekdir Way, std::ios::openmode Which)
	{
		if (!m_File)
			throw far_fatal_exception(L"File not opened"sv);

		switch (Way)
		{
		case std::ios::beg:
			sync();
			return set_pointer(Offset, FILE_BEGIN);

		case std::ios::end:
			sync();
			return set_pointer(Offset, FILE_END);

		case std::ios::cur:
			{
				int CacheShift = 0;

				if (m_Mode & std::ios::in)
					CacheShift = -(egptr() - gptr());
				else if (m_Mode & std::ios::out)
					CacheShift = pptr() - pbase();

				if (adjust_pos_in_cache(Offset))
					return m_File.GetPointer() + CacheShift + Offset;
			}

			sync();
			return set_pointer(Offset, FILE_CURRENT);

		default:
			throw far_fatal_exception(L"Unknown seekdir"sv);
		}
	}

	filebuf::pos_type filebuf::seekpos(pos_type Pos, std::ios::openmode Which)
	{
		return seekoff(Pos, std::ios::beg, Which);
	}

WARNING_PUSH()
WARNING_DISABLE_CLANG("-Wmissing-noreturn")
	filebuf::int_type filebuf::pbackfail(int_type Ch)
	{
		throw far_fatal_exception(L"Not implemented"sv);
	}
WARNING_POP()

	void filebuf::reset_get_area()
	{
		// buffer is not available for reading
		setg(m_Buffer.data(), m_Buffer.data() + m_Buffer.size(), m_Buffer.data() + m_Buffer.size());
	}

	void filebuf::reset_put_area()
	{
		// buffer is available for writing
		setp(m_Buffer.data(), m_Buffer.data() + m_Buffer.size());
	}

	unsigned long long filebuf::set_pointer(unsigned long long Value, int Way)
	{
		unsigned long long Result;
		if (!m_File.SetPointer(Value, &Result, Way))
			throw far_exception(L"SetFilePointer error"sv);

		return Result;
	}

	//-------------------------------------------------------------------------

	file_status::file_status():
		m_Data(INVALID_FILE_ATTRIBUTES)
	{
	}

	file_status::file_status(const string_view Object):
		m_Data(get_file_attributes(Object))
	{
	}

	bool file_status::check(DWORD Data) const
	{
		return m_Data != INVALID_FILE_ATTRIBUTES && m_Data & Data;
	}

	//-------------------------------------------------------------------------

	bool exists(file_status Status)
	{
		return Status.check(~0);
	}

	bool exists(const string_view Object)
	{
		return exists(file_status(Object));
	}

	bool is_file(file_status Status)
	{
		return exists(Status) && !is_directory(Status);
	}

	bool is_file(const string_view Object)
	{
		return is_file(file_status(Object));
	}

	bool is_file(find_data const& Data)
	{
		return is_file(Data.Attributes);
	}

	bool is_file(attributes const Attributes)
	{
		return Attributes != INVALID_FILE_ATTRIBUTES && !flags::check_one(Attributes, FILE_ATTRIBUTE_DIRECTORY);
	}

	bool is_directory(file_status Status)
	{
		return Status.check(FILE_ATTRIBUTE_DIRECTORY);
	}

	bool is_directory(const string_view Object)
	{
		return is_directory(file_status(Object));
	}

	bool is_directory(find_data const& Data)
	{
		return is_directory(Data.Attributes);
	}

	bool is_directory(attributes const Attributes)
	{
		return Attributes != INVALID_FILE_ATTRIBUTES && flags::check_one(Attributes, FILE_ATTRIBUTE_DIRECTORY);
	}

	bool is_not_empty_directory(string_view const Object)
	{
#ifdef _WIN32
		const auto Find = enum_files(path::join(Object, L'*'));
#else
		const auto Find = enum_files(Object + L"/*"sv);
#endif
		return !Find.empty();
	}

	//-------------------------------------------------------------------------

#ifdef _WIN32
	bool is_file_name_too_long(string_view const LongName)
	{
		return LongName.size() >= MAX_PATH - 1;
	}

	bool is_directory_name_too_long(string_view const LongName)
	{
		assert(!LongName.empty());

		const auto HasEndSlash = path::is_separator(LongName.back());

		return LongName.size() >= MAX_PATH - (HasEndSlash? 1uz : 2uz);
	}

	bool shorten(string_view Name, string& ShortName, function_ref<bool(string_view)> IsTooLong)
	{
		if (!ShortName.empty() || !IsTooLong(Name))
			return false;

		ShortName = ConvertNameToShort(Name);

		// Short names can still exceed the limit or be disabled entirely
		if (IsTooLong(ShortName))
		{
			ShortName.clear();
			LOGWARNING(L"Name [{}] is too long"sv, Name);
			return false;
		}

		LOGWARNING(L"Name [{}] is too long, trying [{}]"sv, Name, ShortName);
		return true;
	}

	bool resolve_kernel_link(string_view const DevicePath, string& TargetDevicePath)
	{
		assert(DevicePath.starts_with(L"\\"));
		assert(!DevicePath.ends_with(L"\\"));

		const auto KernelDevicePath = kernel_path(DevicePath);

		auto ObjName = os::detail::make_readonly_unicode_string(KernelDevicePath);

		OBJECT_ATTRIBUTES ObjAttrs;
		InitializeObjectAttributes(&ObjAttrs, &ObjName, 0, nullptr, nullptr)

		nt_handle SymLink;
		if (!NT_SUCCESS(imports.NtOpenSymbolicLinkObject(std::out_ptr(SymLink), GENERIC_READ, &ObjAttrs)))
			return false;

		const auto ReasonableSize = 1024;
		wchar_t_ptr Buffer(ReasonableSize);
		UNICODE_STRING LinkTarget;

		for (;;)
		{
			LinkTarget = { 0, static_cast<USHORT>(Buffer.size() * sizeof(wchar_t)), Buffer.data() };
			ULONG ReturnSize{};
			const auto Result = imports.NtQuerySymbolicLinkObject(SymLink.native_handle(), &LinkTarget, &ReturnSize);
			if (NT_SUCCESS(Result))
				break;

			if (!os::detail::is_buffer_too_small(Result))
			{
				LOGWARNING(L"NtQuerySymbolicLinkObject(): {}"sv, format_ntstatus(Result));
				Buffer.reset();
				return false;
			}

			Buffer.reset(ReturnSize? ReturnSize / sizeof(wchar_t) : grow_exp(Buffer.size(), {}));
		}

		TargetDevicePath = os::detail::make_string_view(LinkTarget);
		return true;
	}
#endif

	current_directory_guard::current_directory_guard(const string_view Directory):
		m_Directory(get_current_directory()),
		m_Active(set_current_directory(Directory))
	{
	}

	current_directory_guard::~current_directory_guard()
	{
		// No need to validate, we can trust ourselves
		if (m_Active)
			set_current_directory(m_Directory, false);
	}

	static bool set_current_directory_with_short_names_fallback(string_view const Directory)
	{
		if (SetProcessRealCurrentDirectory(Directory))
			return true;

#ifdef _WIN32
		if (last_error().Win32Error == ERROR_FILENAME_EXCED_RANGE)
		{
			if (string ShortDirectory; shorten(Directory, ShortDirectory, is_directory_name_too_long))
				return SetProcessRealCurrentDirectory(ShortDirectory);
		}
#endif

		return false;
	}

	process_current_directory_guard::process_current_directory_guard(const string_view Directory):
		m_Active(GetProcessRealCurrentDirectory(m_Directory) && set_current_directory_with_short_names_fallback(Directory))
	{
	}

	process_current_directory_guard::~process_current_directory_guard()
	{
		if (m_Active)
			SetProcessRealCurrentDirectory(m_Directory);
	}

	//-------------------------------------------------------------------------

#ifdef _WIN32
	namespace low
	{
		HANDLE create_file(const wchar_t* FileName, DWORD DesiredAccess, DWORD ShareMode, SECURITY_ATTRIBUTES* SecurityAttributes, DWORD CreationDistribution, DWORD FlagsAndAttributes, HANDLE TemplateFile)
		{
			return ::CreateFile(FileName, DesiredAccess, ShareMode, SecurityAttributes, CreationDistribution, FlagsAndAttributes, TemplateFile);
		}

		bool create_directory(const wchar_t* TemplateDirectory, const wchar_t* NewDirectory, SECURITY_ATTRIBUTES* SecurityAttributes)
		{
			return (*TemplateDirectory? ::CreateDirectoryEx(TemplateDirectory, NewDirectory, SecurityAttributes) : ::CreateDirectory(NewDirectory, SecurityAttributes)) != FALSE;
		}

		bool remove_directory(const wchar_t* PathName)
		{
			return ::RemoveDirectory(PathName) != FALSE;
		}

		bool delete_file(const wchar_t* FileName)
		{
			return ::DeleteFile(FileName) != FALSE;
		}

		attributes get_file_attributes(const wchar_t* const FileName)
		{
			return ::GetFileAttributes(FileName);
		}

		bool set_file_attributes(const wchar_t* const FileName, attributes const Attributes)
		{
			return ::SetFileAttributes(FileName, Attributes) != FALSE;
		}

		bool create_hard_link(const wchar_t* FileName, const wchar_t* ExistingFileName, SECURITY_ATTRIBUTES* SecurityAttributes)
		{
			return ::CreateHardLink(FileName, ExistingFileName, SecurityAttributes) != FALSE;
		}

		using progress_callback = std::pair<progress_routine, void*>;

		static DWORD WINAPI progress_routine_wrapper(
			LARGE_INTEGER const TotalFileSize,
			LARGE_INTEGER const TotalBytesTransferred,
			LARGE_INTEGER const StreamSize,
			LARGE_INTEGER const StreamBytesTransferred,
			DWORD const StreamNumber,
			DWORD const CallbackReason,
			HANDLE,
			HANDLE,
			void* const Data)
		{
			const auto [CallbackRoutine, CallbackData] = view_as<progress_callback>(Data);
			return CallbackRoutine(
				TotalFileSize.QuadPart,
				TotalBytesTransferred.QuadPart,
				StreamSize.QuadPart,
				StreamBytesTransferred.QuadPart,
				StreamNumber,
				CallbackReason,
				CallbackData
			);
		}

		bool copy_file(const wchar_t* ExistingFileName, const wchar_t* NewFileName, progress_routine const ProgressRoutine, void* Data, DWORD CopyFlags)
		{
			progress_callback Callback{ ProgressRoutine, Data };
			return ::CopyFileEx(ExistingFileName, NewFileName, progress_routine_wrapper, &Callback, {}, CopyFlags) != FALSE;
		}

		bool move_file(const wchar_t* ExistingFileName, const wchar_t* NewFileName, DWORD Flags)
		{
			return (Flags? ::MoveFileEx(ExistingFileName, NewFileName, Flags) : ::MoveFile(ExistingFileName, NewFileName)) != FALSE;
		}

		bool replace_file(const wchar_t* ReplacedFileName, const wchar_t* ReplacementFileName, const wchar_t* BackupFileName, DWORD ReplaceFlags)
		{
			static bool IgnoreAclErrorsSupported = IsWindowsVistaOrGreater();
			if (!IgnoreAclErrorsSupported)
				ReplaceFlags &= ~REPLACEFILE_IGNORE_ACL_ERRORS;

			return ::ReplaceFile(ReplacedFileName, ReplacementFileName, EmptyToNull(BackupFileName), ReplaceFlags, nullptr, nullptr) != FALSE;
		}

		bool detach_virtual_disk(const wchar_t* Object, VIRTUAL_STORAGE_TYPE& VirtualStorageType)
		{
			handle Handle;
			DWORD Result = imports.OpenVirtualDisk(&VirtualStorageType, Object, VIRTUAL_DISK_ACCESS_DETACH, OPEN_VIRTUAL_DISK_FLAG_NONE, nullptr, std::out_ptr(Handle));
			if (Result != ERROR_SUCCESS)
			{
				SetLastError(Result);
				return false;
			}

			Result = imports.DetachVirtualDisk(Handle.native_handle(), DETACH_VIRTUAL_DISK_FLAG_NONE, 0);
			if (Result != ERROR_SUCCESS)
			{
				SetLastError(Result);
				return false;
			}

			return true;
		}

		bool get_disk_free_space(const wchar_t* DirectoryName, unsigned long long* FreeBytesAvailableToCaller, unsigned long long* TotalNumberOfBytes, unsigned long long* TotalNumberOfFreeBytes)
		{
			ULARGE_INTEGER uFreeBytesAvailableToCaller, uTotalNumberOfBytes, uTotalNumberOfFreeBytes;

			if (!::GetDiskFreeSpaceEx(DirectoryName, &uFreeBytesAvailableToCaller, &uTotalNumberOfBytes, &uTotalNumberOfFreeBytes))
				return false;

			const auto SetOpt = [](const ULARGE_INTEGER& From, unsigned long long* To)
			{
				if (To)
					*To = From.QuadPart;
			};

			SetOpt(uFreeBytesAvailableToCaller, FreeBytesAvailableToCaller);
			SetOpt(uTotalNumberOfBytes, TotalNumberOfBytes);
			SetOpt(uTotalNumberOfFreeBytes, TotalNumberOfFreeBytes);

			return true;
		}

		bool set_file_encryption(const wchar_t* FileName, bool Encrypt)
		{
			return (Encrypt? ::EncryptFile(FileName) : ::DecryptFile(FileName, 0)) != FALSE;
		}

		bool move_to_recycle_bin(string_view const Object)
		{
			const auto ObjectsArray = Object + L"\0"sv;
			SHFILEOPSTRUCT fop{};
			fop.wFunc = FO_DELETE;
			fop.pFrom = ObjectsArray.c_str();
			fop.fFlags = FOF_NO_UI | FOF_ALLOWUNDO;

			const auto Result = SHErrorToWinError(SHFileOperation(&fop));
			SetLastError(Result);
			return Result == ERROR_SUCCESS && !fop.fAnyOperationsAborted;
		}

		bool set_volume_label(const wchar_t* Object, const wchar_t* Label)
		{
			return SetVolumeLabel(Object, Label) != FALSE;
		}
	}

	//-------------------------------------------------------------------------

	bool GetProcessRealCurrentDirectory(string& Directory)
	{
		return os::detail::ApiDynamicStringReceiver(Directory, [](std::span<wchar_t> Buffer)
		{
			return ::GetCurrentDirectory(static_cast<DWORD>(Buffer.size()), Buffer.data());
		});
	}

	bool SetProcessRealCurrentDirectory(const string_view Directory)
	{
		// https://docs.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-setcurrentdirectory
		// The final character before the null character must be a backslash ('\').
		// If you do not specify the backslash, it will be added for you

		// It seems that "it will be added for you" doesn't work for funny names with trailing dots or spaces, so we add it ourselves.

		if (!Directory.empty() && path::get_is_separator(Directory)(Directory.back()))
			return ::SetCurrentDirectory(null_terminated(Directory).c_str()) != FALSE;

		return ::SetCurrentDirectory(AddEndSlash(Directory).c_str()) != FALSE;
	}
#else
	bool GetProcessRealCurrentDirectory(string& Directory)
	{
		struct deleter
		{
			void operator()(char* const Ptr) const noexcept { free(Ptr); }
		};

		const std::unique_ptr<char, deleter> Result(getcwd(nullptr, 0));
		if (!Result)
			return false;

		// "(unreachable)/..."
		if (*Result != '/')
		{
			errno = ENOENT;
			return false;
		}

		Directory = from_native(Result.get());
		return true;
	}

	bool SetProcessRealCurrentDirectory(string_view const Directory)
	{
		return chdir(native_path(Directory).c_str()) == 0;
	}
#endif

	void InitCurrentDirectory()
	{
		string InitCurDir;
		if (GetProcessRealCurrentDirectory(InitCurDir))
		{
			set_current_directory(InitCurDir);
		}
	}

	static string& CurrentDirectory()
	{
		static string sCurrentDirectory;
		return sCurrentDirectory;
	}

	const string& get_current_directory()
	{
		return CurrentDirectory();
	}

	bool set_current_directory(const string_view PathName, const bool Validate)
	{
#ifdef _WIN32
		// correct path to our standard
		auto strDir = path::normalize_separators(PathName);
		bool Root = false;
		ParsePath(strDir, nullptr, &Root);
		if (Root)
		{
			AddEndSlash(strDir);
		}
		else
		{
			DeleteEndSlash(strDir);
		}
#else
		const string strDir(without_trailing_slashes(full_path(PathName)));

		if (to_native(strDir).empty())
		{
			errno = ENOENT;
			return false;
		}
#endif

#ifdef _WIN32
		if (strDir == CurrentDirectory())
			return true;
#endif
		// In POSIX the current directory or a link to it can be deleted or replaced at any time,
		// so the same path is not necessarily valid or the same directory

		if (Validate)
		{
#ifdef _WIN32
			find_data fd;
			if (!get_find_data(path::join(PathName, L'*'), fd))
			{
				const auto LastError = GetLastError();
				if (!(LastError == ERROR_FILE_NOT_FOUND || LastError == ERROR_NO_MORE_FILES))
					return false;
			}
#else
			// "/." requires the permission to search the directory, not only to list it: chdir would fail without it too
			if (!std::unique_ptr<DIR, detail::directory_closer>(opendir((to_native(strDir) + "/."s).c_str())))
				return false;
#endif
		}

		if (strDir != CurrentDirectory())
			CurrentDirectory() = strDir;

		// try to synchronize far current directory with process current directory
		if (
			// https://docs.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-setcurrentdirectory
			// Starting with Windows 10, version 1607, for the unicode version of this function (SetCurrentDirectoryW), you can opt-in to remove the MAX_PATH limitation
			// I'm not yet sure we should though
#ifdef _WIN32
			(features::win10_curdir && version::is_win10_1607_or_later()) ||
#endif
#ifndef NO_WRAPPER

			// Legacy plugins expect that the current directory is set
			state::current_directory_syncronisation
#else
			false
#endif // NO_WRAPPER
		)
		{
			SetProcessRealCurrentDirectory(strDir);
		}
		return true;
	}

	bool create_directory(const string_view PathName, SECURITY_ATTRIBUTES* SecurityAttributes)
	{
		return create_directory(L""sv, PathName, SecurityAttributes);
	}

#ifdef _WIN32
	bool create_directory(const string_view TemplateDirectory, const string_view NewDirectory, SECURITY_ATTRIBUTES* SecurityAttributes)
	{
		const auto NtNewDirectory = nt_path(NewDirectory);

		const auto Create = [&](const string& Template)
		{
			if (low::create_directory(Template.c_str(), NtNewDirectory.c_str(), SecurityAttributes))
				return true;

			if (ElevationRequired(ELEVATION_MODIFY_REQUEST))
				return elevation::instance().create_directory(Template, NtNewDirectory, SecurityAttributes);

			return false;
		};

		const auto Existed = exists(NtNewDirectory);

		if (TemplateDirectory.empty())
			return Create({});

		if (Create(nt_path(TemplateDirectory)))
			return true;

		// CreateDirectoryEx not only can fail on some buggy FS (e.g. Samba),
		// but can also leave rubbish (see gh-368). Shame on them.
		// Try to restore the status quo and fall back to the simple method:
		if (!Existed && exists(NtNewDirectory))
			(void)remove_directory(NtNewDirectory);

		return Create({});
	}

	bool remove_directory(const string_view DirName)
	{
		const auto strNtName = nt_path(DirName);
		if (low::remove_directory(strNtName.c_str()))
			return true;

		{
			last_error_guard const Guard;
			const auto Error = Guard.get().Win32Error;

			// exists can return false on access errors, so check the last error too
			if ((Error == ERROR_FILE_NOT_FOUND || Error == ERROR_PATH_NOT_FOUND) && !exists(strNtName))
			{
				// Someone deleted it already,
				// but the job is done, no need to report the error.
				return true;
			}
		}

		if (ElevationRequired(ELEVATION_MODIFY_REQUEST))
			return elevation::instance().remove_directory(strNtName);

		return false;
	}

	handle create_file(const string_view Object, const DWORD DesiredAccess, const DWORD ShareMode, SECURITY_ATTRIBUTES* SecurityAttributes, const DWORD CreationDistribution, DWORD FlagsAndAttributes, HANDLE TemplateFile, const bool ForceElevation)
	{
		const auto strObject = nt_path(Object);
		FlagsAndAttributes |= FILE_FLAG_BACKUP_SEMANTICS;
		if (CreationDistribution == OPEN_EXISTING || CreationDistribution == TRUNCATE_EXISTING)
		{
			FlagsAndAttributes |= FILE_FLAG_POSIX_SEMANTICS;
		}

		const auto create_elevated = [&]
		{
			return handle(elevation::instance().create_file(strObject, DesiredAccess, ShareMode, SecurityAttributes, CreationDistribution, FlagsAndAttributes, TemplateFile));
		};

		if (ForceElevation)
			return create_elevated();

		if (auto Handle = handle(low::create_file(strObject.c_str(), DesiredAccess, ShareMode, SecurityAttributes, CreationDistribution, FlagsAndAttributes, TemplateFile)))
			return Handle;

		const auto LastError = last_error();

		if (LastError.NtError == STATUS_STOPPED_ON_SYMLINK && LastError.Win32Error != ERROR_STOPPED_ON_SYMLINK)
		{
			SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
			return nullptr;
		}

		if (LastError.Win32Error == ERROR_FILE_NOT_FOUND || LastError.Win32Error == ERROR_PATH_NOT_FOUND)
		{
			FlagsAndAttributes &= ~FILE_FLAG_POSIX_SEMANTICS;
			if (auto Handle = handle(low::create_file(strObject.c_str(), DesiredAccess, ShareMode, SecurityAttributes, CreationDistribution, FlagsAndAttributes, TemplateFile)))
				return Handle;
		}

		if (ElevationRequired(DesiredAccess & (GENERIC_ALL | GENERIC_WRITE | WRITE_OWNER | WRITE_DAC | DELETE | FILE_WRITE_DATA | FILE_ADD_FILE | FILE_APPEND_DATA | FILE_ADD_SUBDIRECTORY | FILE_CREATE_PIPE_INSTANCE | FILE_WRITE_EA | FILE_DELETE_CHILD | FILE_WRITE_ATTRIBUTES)? ELEVATION_MODIFY_REQUEST : ELEVATION_READ_REQUEST))
			return create_elevated();

		return nullptr;
	}

	bool delete_file(const string_view FileName)
	{
		const auto strNtName = nt_path(FileName);

		if (low::delete_file(strNtName.c_str()))
			return true;

		{
			last_error_guard const Guard;
			const auto Error = Guard.get().Win32Error;

			// exists can return false on access errors, so check the last error too
			if ((Error == ERROR_FILE_NOT_FOUND || Error == ERROR_PATH_NOT_FOUND) && !exists(strNtName))
			{
				// Someone deleted it already,
				// but the job is done, no need to report the error.
				return true;
			}
		}

		if (ElevationRequired(ELEVATION_MODIFY_REQUEST))
			return elevation::instance().delete_file(strNtName);

		return false;
	}

	static DWORD progress_routine_wrapper(
		uint64_t const TotalFileSize,
		uint64_t const TotalBytesTransferred,
		uint64_t const StreamSize,
		uint64_t const StreamBytesTransferred,
		DWORD const StreamNumber,
		DWORD const CallbackReason,
		void* const Data)
	{
		const auto Routine = view_as<progress_routine>(Data);
		return Routine(
			TotalFileSize,
			TotalBytesTransferred,
			StreamSize,
			StreamBytesTransferred,
			StreamNumber,
			CallbackReason
		);
	}

	bool copy_file(const string_view ExistingFileName, const string_view NewFileName, progress_routine ProgressRoutine, const DWORD CopyFlags)
	{
		const auto strFrom = nt_path(ExistingFileName);
		auto strTo = nt_path(NewFileName);

		if (path::get_is_separator(strTo)(strTo.back()))
		{
			append(strTo, PointToName(strFrom));
		}

		const auto RoutinePtr = ProgressRoutine? &progress_routine_wrapper : nullptr;
		const auto DataPtr = ProgressRoutine? &ProgressRoutine : nullptr;

		if (low::copy_file(strFrom.c_str(), strTo.c_str(), RoutinePtr, DataPtr, CopyFlags))
			return true;

		const auto LastError = last_error();

		if (LastError.NtError == STATUS_STOPPED_ON_SYMLINK && LastError.Win32Error != ERROR_STOPPED_ON_SYMLINK)
		{
			SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
			return false;
		}

		if (LastError.NtError == STATUS_FILE_IS_A_DIRECTORY)
		{
			SetLastError(ERROR_FILE_EXISTS);
			return false;
		}

		if (ElevationRequired(ELEVATION_MODIFY_REQUEST)) //BUGBUG, really unknown
			return elevation::instance().copy_file(strFrom, strTo, RoutinePtr, DataPtr, CopyFlags);

		return false;
	}

	bool move_file(const string_view ExistingFileName, const string_view NewFileName, const DWORD Flags)
	{
		const auto strFrom = nt_path(ExistingFileName);
		auto strTo = nt_path(NewFileName);

		if (path::get_is_separator(strTo)(strTo.back()))
		{
			append(strTo, PointToName(strFrom));
		}

		if (low::move_file(strFrom.c_str(), strTo.c_str(), Flags))
			return true;

		const auto LastError = last_error();

		if (LastError.NtError == STATUS_STOPPED_ON_SYMLINK && LastError.Win32Error != ERROR_STOPPED_ON_SYMLINK)
		{
			SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
			return false;
		}

		if (ElevationRequired(ELEVATION_MODIFY_REQUEST)) //BUGBUG, really unknown
		{
			last_error_guard gle;
			// exclude fake elevation request for: move file over existing directory with same name
			const file_status SrcStatus(strFrom), DstStatus(strTo);
			if (is_directory(DstStatus) && is_file(SrcStatus))
			{
				SetLastError(ERROR_FILE_EXISTS); // existing directory name == moved file name
				gle.dismiss();
				return false;
			}
			return elevation::instance().move_file(strFrom, strTo, Flags);
		}

		return false;
	}

	bool replace_file(string_view ReplacedFileName, string_view ReplacementFileName, string_view BackupFileName, DWORD Flags)
	{
		const auto
			To = nt_path(ReplacedFileName),
			From = nt_path(ReplacementFileName),
			Backup = nt_path(BackupFileName);

		if (low::replace_file(To.c_str(), From.c_str(), Backup.c_str(), Flags))
			return true;

		if (ElevationRequired(ELEVATION_MODIFY_REQUEST)) //BUGBUG, really unknown
			return elevation::instance().replace_file(To, From, Backup, Flags);

		return false;
	}


	attributes get_file_attributes(const string_view FileName)
	{
		const auto NtName = nt_path(FileName);

		const auto Result = low::get_file_attributes(NtName.c_str());
		if (Result != INVALID_FILE_ATTRIBUTES)
			return Result;

		if (ElevationRequired(ELEVATION_READ_REQUEST))
			return elevation::instance().get_file_attributes(NtName);

		// NOT find_data, it goes back here on error
		enum_files const Find(FileName);
		if (auto ItemIterator = Find.begin(); ItemIterator != Find.end())
			return ItemIterator->Attributes;

		return INVALID_FILE_ATTRIBUTES;
	}

	bool set_file_attributes(string_view const FileName, attributes const Attributes)
	{
		const auto NtName = nt_path(FileName);

		if (low::set_file_attributes(NtName.c_str(), Attributes))
			return true;

		if (ElevationRequired(ELEVATION_MODIFY_REQUEST))
			return elevation::instance().set_file_attributes(NtName, Attributes);

		return false;
	}

	bool GetLongPathName(string_view const ShortPath, string& LongPath)
	{
		return os::detail::ApiDynamicStringReceiver(LongPath, [&](std::span<wchar_t> Buffer)
		{
			return ::GetLongPathName(null_terminated(ShortPath).c_str(), Buffer.data(), static_cast<DWORD>(Buffer.size()));
		});
	}

	bool GetShortPathName(string_view const LongPath, string& ShortPath)
	{
		return os::detail::ApiDynamicStringReceiver(ShortPath, [&](std::span<wchar_t> Buffer)
		{
			return ::GetShortPathName(null_terminated(LongPath).c_str(), Buffer.data(), static_cast<DWORD>(Buffer.size()));
		});
	}

	bool GetVolumeInformation(string_view const RootPathName, string* VolumeName, DWORD* VolumeSerialNumber, DWORD* MaximumComponentLength, DWORD* FileSystemFlags, string* FileSystemName)
	{
		wchar_t VolumeNameBuffer[MAX_PATH + 1], FileSystemNameBuffer[MAX_PATH + 1];
		if (VolumeName)
		{
			VolumeNameBuffer[0] = {};
		}
		if (FileSystemName)
		{
			FileSystemNameBuffer[0] = {};
		}

		if (!::GetVolumeInformation(null_terminated(RootPathName).c_str(), VolumeNameBuffer, static_cast<DWORD>(std::size(VolumeNameBuffer)), VolumeSerialNumber,
			MaximumComponentLength, FileSystemFlags, FileSystemNameBuffer, static_cast<DWORD>(std::size(FileSystemNameBuffer))))
			return false;

		if (VolumeName)
			*VolumeName = VolumeNameBuffer;

		if (FileSystemName)
			*FileSystemName = FileSystemNameBuffer;

		return true;
	}

	bool GetVolumeNameForVolumeMountPoint(string_view const VolumeMountPoint, string& VolumeName)
	{
		wchar_t VolumeNameBuffer[50];
		auto strVolumeMountPoint = nt_path(VolumeMountPoint);
		AddEndSlash(strVolumeMountPoint);
		if (!::GetVolumeNameForVolumeMountPoint(strVolumeMountPoint.c_str(), VolumeNameBuffer, static_cast<DWORD>(std::size(VolumeNameBuffer))))
			return false;

		VolumeName = VolumeNameBuffer;
		return true;
	}

	bool GetVolumePathNamesForVolumeName(const string& VolumeName, string& VolumePathNames)
	{
		if (!imports.GetVolumePathNamesForVolumeNameW)
			return false;

		return os::detail::ApiDynamicStringReceiver(VolumePathNames, [&](std::span<wchar_t> Buffer)
		{
			DWORD ReturnLength = 0;
			return (imports.GetVolumePathNamesForVolumeNameW(VolumeName.c_str(), Buffer.data(), static_cast<DWORD>(Buffer.size()), &ReturnLength) || !ReturnLength)?
				ReturnLength :
				ReturnLength + 1;
		});
	}

	bool QueryDosDevice(string_view const DeviceName, string &Path)
	{
		null_terminated const C_DeviceName(DeviceName);
		const auto DeviceNamePtr = EmptyToNull(C_DeviceName);
		return os::detail::ApiDynamicErrorBasedStringReceiver(ERROR_INSUFFICIENT_BUFFER, Path, [&](std::span<wchar_t> Buffer)
		{
			const auto ReturnedSize = ::QueryDosDevice(DeviceNamePtr, Buffer.data(), static_cast<DWORD>(Buffer.size()));
			// Upon success, it includes two trailing '\0', we don't need them
			return ReturnedSize? ReturnedSize - 2 : 0;
		});
	}

	bool SearchPath(const wchar_t* Path, string_view const FileName, const wchar_t* Extension, string& strDest)
	{
		return os::detail::ApiDynamicStringReceiver(strDest, [&](std::span<wchar_t> Buffer)
		{
			return ::SearchPath(Path, null_terminated(FileName).c_str(), Extension, static_cast<DWORD>(Buffer.size()), Buffer.data(), nullptr);
		});
	}

	bool GetTempPath(string& strBuffer)
	{
		return os::detail::ApiDynamicStringReceiver(strBuffer, [&](std::span<wchar_t> Buffer)
		{
			return ::GetTempPath(static_cast<DWORD>(Buffer.size()), Buffer.data());
		});
	}

	bool get_module_file_name(HANDLE hProcess, HMODULE hModule, string &strFileName)
	{
		if (!os::detail::ApiDynamicErrorBasedStringReceiver(ERROR_INSUFFICIENT_BUFFER, strFileName, [&](std::span<wchar_t> Buffer)
		{
			if (!hProcess)
			{
				auto ReturnedSize = ::GetModuleFileName(hModule, Buffer.data(), static_cast<DWORD>(Buffer.size()));
				if (ReturnedSize == Buffer.size())
				{
					// os <= XP doesn't set this
					SetLastError(ERROR_INSUFFICIENT_BUFFER);
					ReturnedSize = 0;
				}
				return ReturnedSize;
			}

			if (imports.QueryFullProcessImageNameW && !hModule)
			{
				auto Size = static_cast<DWORD>(Buffer.size());
				if (imports.QueryFullProcessImageNameW(hProcess, 0, Buffer.data(), &Size))
					return Size;
			}

			return ::GetModuleFileNameEx(hProcess, hModule, Buffer.data(), static_cast<DWORD>(Buffer.size()));
		}))
			return false;

		if (strFileName.starts_with(L'\\'))
			// OS can return NT path (\Device\Whatever) in corner cases, try to resolve it to Win32 path
			nt_path_to_win32_path(strFileName);

		return true;
	}

	string get_current_process_file_name()
	{
		string FileName;

		// - This shouldn't fail
		// - It's tiresome to check every time
		// - There's not much we can do without it anyways
		if (!get_module_file_name({}, {}, FileName))
			throw far_fatal_exception(L"get_current_process_file_name");

		return FileName;
	}

	security::descriptor get_file_security(const string_view Object, const SECURITY_INFORMATION RequestedInformation)
	{
		return security::get_security(nt_path(Object), SE_FILE_OBJECT, RequestedInformation);
	}

	bool get_file_owner(string_view const Object, string const& Computer, string& Owner)
	{
		return security::get_owner(nt_path(Object), SE_FILE_OBJECT, Computer, Owner);
	}

	bool set_file_security(const string_view Object, const SECURITY_INFORMATION RequestedInformation, const security::descriptor& SecurityDescriptor)
	{
		return security::set_security(nt_path(Object), SE_FILE_OBJECT, RequestedInformation, SecurityDescriptor);
	}

	bool set_file_owner(string_view const Object, string const& Computer, string const& Owner)
	{
		return security::set_owner(nt_path(Object), SE_FILE_OBJECT, Computer, Owner);
	}

	bool reset_file_security(string_view const Object)
	{
		return security::reset_security(nt_path(Object), SE_FILE_OBJECT);
	}

	bool move_to_recycle_bin(string_view const Object)
	{
		if (low::move_to_recycle_bin(Object))
			return true;

		if (ElevationRequired(ELEVATION_MODIFY_REQUEST, false)) // ShellAPI doesn't set LastNtStatus
			return elevation::instance().fMoveToRecycleBin(Object);

		return false;
	}

	bool set_volume_label(string_view const Object, string const& Label)
	{
		const auto NtObject = nt_path(Object);

		if (low::set_volume_label(NtObject.c_str(), Label.c_str()))
			return true;

		if (ElevationRequired(ELEVATION_MODIFY_REQUEST))
			return elevation::instance().set_volume_label(NtObject, Label);

		return false;
	}

	bool get_disk_size(const string_view Path, unsigned long long* const UserTotal, unsigned long long* const TotalFree, unsigned long long* const UserFree)
	{
		auto strPath = nt_path(Path);
		AddEndSlash(strPath);

		if (low::get_disk_free_space(strPath.c_str(), UserFree, UserTotal, TotalFree))
			return true;

		if (ElevationRequired(ELEVATION_READ_REQUEST))
			return elevation::instance().get_disk_free_space(strPath, UserFree, UserTotal, TotalFree);

		return false;
	}

#else
	bool create_directory(string_view const TemplateDirectory, string_view const NewDirectory, SECURITY_ATTRIBUTES* const SecurityAttributes)
	{
		if (!check_security_attributes(SecurityAttributes))
			return false;

		mode_t Mode = 0777;

		if (struct statx Status; !TemplateDirectory.empty() && get_status(AT_FDCWD, native_path(TemplateDirectory).c_str(), 0, Status) && S_ISDIR(Status.stx_mode))
			Mode = Status.stx_mode & 0777;

		return mkdir(native_path(NewDirectory).c_str(), Mode) == 0;
	}

	bool remove_directory(string_view const DirName)
	{
		const auto Path = native_path(DirName);
		if (Path.empty())
		{
			errno = EINVAL;
			return false;
		}

#ifdef __APPLE__
		if (!check_trailing_slash(Path, false))
			return errno == ENOENT;
#endif

		if (rmdir(Path.c_str()) == 0)
			return true;

		// Someone deleted it already,
		// but the job is done, no need to report the error.
		if (errno == ENOENT)
			return true;

		// A link to a directory has FILE_ATTRIBUTE_DIRECTORY, so it must be possible to delete it as such
		if (errno == ENOTDIR)
		{
			if (is_directory_reparse_point(get_file_attributes(DirName)))
				return unlink(Path.c_str()) == 0;

			errno = ENOTDIR;
		}

		return false;
	}

	bool delete_file(string_view const FileName)
	{
		const auto Path = native_path(FileName);
		if (Path.empty())
		{
			errno = EINVAL;
			return false;
		}

#ifdef __APPLE__
		if (!check_trailing_slash(Path, false))
			return errno == ENOENT;
#endif

		// See remove_directory
		return unlink(Path.c_str()) == 0 || errno == ENOENT;
	}

	// Write is a parameter only to make the rare results testable
	static bool write_all(int const Descriptor, std::string_view Data, auto const& Write)
	{
		while (!Data.empty())
		{
			const auto Written = Write(Descriptor, Data.data(), Data.size());
			if (Written == -1)
			{
				if (errno == EINTR)
					continue;

				return false;
			}

			// No error and no progress: trying again could take forever
			if (!Written)
			{
				errno = EIO;
				return false;
			}

			Data.remove_prefix(Written);
		}

		return true;
	}

	// Whatever is done after this must not reach the disk before the data
	static bool sync_data(int const Descriptor)
	{
#ifdef __APPLE__
		// fsync does not guarantee the order. Not all file systems support this.
		if (fcntl(Descriptor, F_BARRIERFSYNC) != -1)
			return true;
#endif
		return fsync(Descriptor) == 0;
	}

#ifdef __APPLE__
	static ssize_t list_extended_attributes(int const Descriptor, char* const Names, size_t const Size)
	{
		return flistxattr(Descriptor, Names, Size, 0);
	}

	static ssize_t get_extended_attribute(int const Descriptor, const char* const Name, void* const Value, size_t const Size)
	{
		return fgetxattr(Descriptor, Name, Value, Size, 0, 0);
	}

	static int set_extended_attribute(int const Descriptor, const char* const Name, const void* const Value, size_t const Size)
	{
		return fsetxattr(Descriptor, Name, Value, Size, 0, 0);
	}

	static bool is_copyable_attribute(std::string_view const Name)
	{
		// The rest is managed by the system
		return !Name.starts_with("com.apple.system."sv) && !any_of(Name, "com.apple.macl"sv, "com.apple.provenance"sv, "com.apple.rootless"sv);
	}

	static bool copy_acl(int const From, int const To)
	{
		struct acl_deleter
		{
			void operator()(acl_t const Acl) const noexcept { acl_free(Acl); }
		};

		using acl_ptr = std::unique_ptr<std::remove_pointer_t<acl_t>, acl_deleter>;

		const auto get = [](int const Descriptor, acl_ptr& Acl)
		{
			Acl.reset(acl_get_fd_np(Descriptor, ACL_TYPE_EXTENDED));
			// ENOENT: there is no ACL
			return Acl != nullptr || any_of(errno, ENOENT, ENOTSUP, EOPNOTSUPP);
		};

		acl_ptr FromAcl, ToAcl;
		if (!get(From, FromAcl) || !get(To, ToAcl))
			return false;

		if (!FromAcl)
		{
			if (!ToAcl)
				return true;

			// It could have been inherited from the directory
			FromAcl.reset(acl_init(0));
			if (!FromAcl)
				return false;
		}

		return acl_set_fd_np(To, FromAcl.get(), ACL_TYPE_EXTENDED) == 0;
	}
#else
	static constexpr auto AclName = "system.posix_acl_access";

	static ssize_t list_extended_attributes(int const Descriptor, char* const Names, size_t const Size)
	{
		return flistxattr(Descriptor, Names, Size);
	}

	static ssize_t get_extended_attribute(int const Descriptor, const char* const Name, void* const Value, size_t const Size)
	{
		return fgetxattr(Descriptor, Name, Value, Size);
	}

	static int set_extended_attribute(int const Descriptor, const char* const Name, const void* const Value, size_t const Size)
	{
		return fsetxattr(Descriptor, Name, Value, Size, 0);
	}

	static bool is_copyable_attribute(std::string_view const Name)
	{
		// The rest is managed by the system
		return Name == AclName || Name.starts_with("user."sv);
	}
#endif

	// For replacing a file with another one: the access to it must not change
	static bool copy_access(int const From, struct stat const& FromStatus, int const To)
	{
		struct stat ToStatus;
		if (fstat(To, &ToStatus) != 0)
			return false;

		if ((FromStatus.st_uid != ToStatus.st_uid || FromStatus.st_gid != ToStatus.st_gid) && fchown(To, FromStatus.st_uid, FromStatus.st_gid) != 0)
			return false;

#ifndef __APPLE__
		// It could have been inherited from the directory
		if (fremovexattr(To, AclName) != 0 && errno != ENODATA && errno != ENOTSUP)
			return false;
#endif

		const auto NamesSize = list_extended_attributes(From, nullptr, 0);
		if (NamesSize == -1 && errno != ENOTSUP)
			return false;

		if (NamesSize > 0)
		{
			std::string Names(NamesSize, '\0');
			const auto RealNamesSize = list_extended_attributes(From, Names.data(), Names.size());
			if (RealNamesSize == -1)
				return false;

			Names.resize(RealNamesSize);

			for (size_t Pos = 0; Pos < Names.size();)
			{
				const std::string Name = Names.c_str() + Pos;
				Pos += Name.size() + 1;

				if (!is_copyable_attribute(Name))
					continue;

				const auto Size = get_extended_attribute(From, Name.c_str(), nullptr, 0);
				if (Size == -1)
					return false;

				std::vector<char> Value(Size);
				const auto RealSize = get_extended_attribute(From, Name.c_str(), Value.data(), Value.size());
				if (RealSize == -1 || set_extended_attribute(To, Name.c_str(), Value.data(), RealSize) != 0)
					return false;
			}
		}

		if (fstat(To, &ToStatus) != 0)
			return false;

		// No set-user-ID and set-group-ID: writing to the file would have removed them too
		const auto Mode = FromStatus.st_mode & 0777;
		if ((ToStatus.st_mode & 07777) != Mode && fchmod(To, Mode) != 0)
			return false;

#ifdef __APPLE__
		// The last one, because it can forbid everything above
		return copy_acl(From, To);
#else
		return true;
#endif
	}

	static bool same_object(struct stat const& a, struct stat const& b)
	{
		return a.st_dev == b.st_dev && a.st_ino == b.st_ino;
	}

	bool copy_file(string_view const ExistingFileName, string_view const NewFileName, progress_routine const ProgressRoutine, DWORD const CopyFlags)
	{
		if (CopyFlags)
		{
			errno = ENOTSUP;
			return false;
		}

		return copy_file(ExistingFileName, NewFileName, ProgressRoutine, copy_disposition::follow_target);
	}

	bool copy_file(string_view const ExistingFileName, string_view const NewFileName, progress_routine const ProgressRoutine, copy_disposition const Disposition)
	{
		const auto Append = Disposition == copy_disposition::append;
		const auto Follow = Disposition == copy_disposition::follow_target;
		const auto Create = Disposition == copy_disposition::create;

		const auto close_descriptor = [](int const Descriptor)
		{
			const auto Error = errno;
			close(Descriptor);
			errno = Error;
		};

		// O_NONBLOCK: do not wait for the other side if it is a FIFO
		const auto From = native_path(ExistingFileName);
		auto To = native_path(NewFileName);
		if (!Follow)
		{
			// Avoid opening device nodes. Verify the opened descriptors below too.
			struct stat Status;
			if (stat(From.c_str(), &Status))
				return false;
			if (!S_ISREG(Status.st_mode) || (!Create && !lstat(To.c_str(), &Status) && !S_ISREG(Status.st_mode)))
			{
				errno = ENOTSUP;
				return false;
			}
		}

		const auto Source = open(From.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
		if (Source == -1)
			return false;

		SCOPE_EXIT{ close_descriptor(Source); };

		struct stat SourceStatus;
		if (fstat(Source, &SourceStatus) != 0)
			return false;

		if (!S_ISREG(SourceStatus.st_mode))
		{
			errno = S_ISDIR(SourceStatus.st_mode)? EISDIR : ENOTSUP;
			return false;
		}

		// Nothing is ever written to the existing file, this is to make sure that we are allowed to.
		// It also stays open until the end: otherwise its inode number could be reused and same_object would be wrong.
		const auto Previous = Create? -1 : open(To.c_str(), (Append? O_RDWR : O_WRONLY) | O_CLOEXEC | O_NONBLOCK | (Follow? 0 : O_NOFOLLOW));
		if (!Create && Previous == -1 && (!Follow || errno != ENOENT))
			return false;

		const auto Replace = Previous != -1;
		SCOPE_EXIT{ if (Replace) close_descriptor(Previous); };

		struct stat PreviousStatus{};
		if (Replace)
		{
			if (fstat(Previous, &PreviousStatus) != 0)
				return false;

			if (!S_ISREG(PreviousStatus.st_mode))
			{
				errno = ENOTSUP;
				return false;
			}

			if (same_object(SourceStatus, PreviousStatus))
			{
				errno = EINVAL;
				return false;
			}

			if (!Follow && !(PreviousStatus.st_mode & 0222))
			{
				errno = EACCES;
				return false;
			}
		}

		if (Replace && Follow)
		{
			// The target must be replaced, not the link to it
			const auto RealPath = realpath(To.c_str(), nullptr);
			if (!RealPath)
				return false;

			SCOPE_EXIT{ free(RealPath); };
			To = RealPath;
		}

		const auto NamePos = To.rfind('/') + 1;
		const auto Name = To.substr(NamePos);
		if (Name.empty())
		{
			errno = To.empty()? ENOENT : EISDIR;
			return false;
		}

		// The directory itself can be renamed while we are copying
#ifndef __APPLE__
		constexpr auto DirectoryAccess = O_PATH;
#elif defined O_SEARCH
		constexpr auto DirectoryAccess = O_SEARCH;
#else
		constexpr auto DirectoryAccess = O_RDONLY;
#endif
		const auto Directory = open(NamePos? To.substr(0, NamePos).c_str() : ".", DirectoryAccess | O_DIRECTORY | O_CLOEXEC);
		if (Directory == -1)
			return false;

		SCOPE_EXIT{ close_descriptor(Directory); };

		const auto is_still = [&](std::string const& ObjectName, struct stat const& ObjectStatus)
		{
			struct stat Status;
			return fstatat(Directory, ObjectName.c_str(), &Status, AT_SYMLINK_NOFOLLOW) == 0 && same_object(Status, ObjectStatus);
		};

		auto OutputName = Name;
		auto Output = -1;

		if (Replace)
		{
			// The existing file is replaced only when the new one is ready
			static std::atomic<unsigned> Counter;

			do
			{
				OutputName = ".far-" + std::to_string(getpid()) + '-' + std::to_string(Counter++) + ".tmp";
				Output = openat(Directory, OutputName.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
			}
			while (Output == -1 && errno == EEXIST);
		}
		else
		{
			// The copy is never more accessible than the source
			Output = openat(Directory, OutputName.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, SourceStatus.st_mode & 0777);
		}

		if (Output == -1)
			return false;

		SCOPE_EXIT{ if (Output != -1) close_descriptor(Output); };

		struct stat OutputStatus;
		if (fstat(Output, &OutputStatus) != 0)
			return false;

		auto RemoveOutput = true;

		// Also if ProgressRoutine throws.
		// It can rename or replace anything, so the name alone is not enough.
		SCOPE_EXIT
		{
			if (!RemoveOutput)
				return;

			const auto Error = errno;

			if (is_still(OutputName, OutputStatus))
				unlinkat(Directory, OutputName.c_str(), 0);

			errno = Error;
		};

		if (Replace && !copy_access(Previous, PreviousStatus, Output))
			return false;

		auto Stopped = false;

		const auto transfer = [&]
		{
			const uint64_t TotalSize = SourceStatus.st_size;
			uint64_t Transferred = 0;
			auto Quiet = !ProgressRoutine;

			const auto report = [&](DWORD const Reason)
			{
				if (Quiet)
					return true;

				// The size can change while we are copying
				const auto Size = std::max(TotalSize, Transferred);

				switch (ProgressRoutine(Size, Transferred, Size, Transferred, 1, Reason))
				{
				case PROGRESS_CONTINUE:
					return true;

				case PROGRESS_QUIET:
					Quiet = true;
					return true;

				case PROGRESS_STOP:
					Stopped = Follow;
					[[fallthrough]];
				case PROGRESS_CANCEL:
				default:
					errno = ECANCELED;
					return false;
				}
			};

			if (!report(CALLBACK_STREAM_SWITCH))
				return false;

			std::vector<char> Buffer(1024 * 1024);

			// Build old + new in the private output. Never truncate the destination
			// to roll back an interrupted append.
			if (Append)
			{
				for (auto Remaining = PreviousStatus.st_size; Remaining > 0;)
				{
					const auto Size = read(Previous, Buffer.data(), std::min<off_t>(Remaining, Buffer.size()));
					if (Size == -1 && errno == EINTR)
						continue;
					if (!Size)
						errno = EIO;
					if (Size <= 0 || !write_all(Output, { Buffer.data(), static_cast<size_t>(Size) }, write))
						return false;
					Remaining -= Size;
					if (!report(CALLBACK_CHUNK_FINISHED))
						return false;
				}
			}

			for (;;)
			{
				const auto Size = read(Source, Buffer.data(), Buffer.size());
				if (Size == -1)
				{
					if (errno == EINTR)
						continue;

					return false;
				}

				if (!Size)
					break;

				if (!write_all(Output, { Buffer.data(), static_cast<size_t>(Size) }, write))
					return false;

				Transferred += Size;

				if (!report(CALLBACK_CHUNK_FINISHED))
					return false;
			}

			// Not all file systems allow that
			const timespec Times[]{ SourceStatus.st_atim, SourceStatus.st_mtim };
			return futimens(Output, Times) == 0 || errno == EPERM;
		};

		// Only the legacy API keeps a partial copy on PROGRESS_STOP. A panel
		// append may still be copying the prefix from the previous file.
		if (!transfer() && !Stopped)
			return false;

		// Otherwise a system crash could leave neither the old data nor the new
		if ((Replace || !Follow) && !sync_data(Output))
			return false;

		// Some file systems report write errors only here
		if (close(std::exchange(Output, -1)) != 0)
			return false;

		// Something else has taken the place, and nobody asked to overwrite that
		if (!is_still(OutputName, OutputStatus) || (Replace && !is_still(Name, PreviousStatus)))
		{
			errno = EBUSY;
			return false;
		}

		// During a panel copy the callback can pause for user input. Do
		// not commit stale data if either file changed in the meantime.
		const auto unchanged = [](int const Fd, struct stat const& Before)
		{
			struct stat Current;
			if (fstat(Fd, &Current))
				return false;
			return Current.st_size == Before.st_size &&
				Current.st_ctim.tv_sec == Before.st_ctim.tv_sec &&
				Current.st_ctim.tv_nsec == Before.st_ctim.tv_nsec;
		};
		if (!Follow && (!unchanged(Source, SourceStatus) || (Replace && !unchanged(Previous, PreviousStatus))))
		{
			errno = EBUSY;
			return false;
		}

		if (Replace && renameat(Directory, OutputName.c_str(), Directory, Name.c_str()) != 0)
			return false;

		RemoveOutput = false;

		if (Stopped)
		{
			errno = ECANCELED;
			return false;
		}

		return true;
	}

	// Fails if the new name exists
	static int rename_no_replace(const char* const From, const char* const To)
	{
#ifdef __APPLE__
		return renamex_np(From, To, RENAME_EXCL);
#else
		return renameat2(AT_FDCWD, From, AT_FDCWD, To, RENAME_NOREPLACE);
#endif
	}

	static int rename_exchange(const char* const Name1, const char* const Name2)
	{
#ifdef __APPLE__
		return renamex_np(Name1, Name2, RENAME_SWAP);
#else
		return renameat2(AT_FDCWD, Name1, AT_FDCWD, Name2, RENAME_EXCHANGE);
#endif
	}

#ifdef __APPLE__
	// File systems are usually case-insensitive, so if only the case is different, the new name "exists".
	// The intermediate name is to never replace anything, even if something changes in the meantime.
	static bool rename_case(std::string const& From, std::string const& To)
	{
		struct stat FromStatus, ToStatus;
		if (
			From == To ||
			lstat(From.c_str(), &FromStatus) != 0 ||
			lstat(To.c_str(), &ToStatus) != 0 ||
			!same_object(FromStatus, ToStatus) ||
			// Could be just another hard link
			(!S_ISDIR(FromStatus.st_mode) && FromStatus.st_nlink != 1)
		)
		{
			errno = EEXIST;
			return false;
		}

		static std::atomic<unsigned> Counter;
		const auto Temp = From.substr(0, From.rfind('/') + 1) + ".far-" + std::to_string(getpid()) + "-case-" + std::to_string(Counter++) + ".tmp";

		if (rename_no_replace(From.c_str(), Temp.c_str()) != 0)
			return false;

		if (rename_no_replace(Temp.c_str(), To.c_str()) == 0)
			return true;

		const last_error_guard ErrorGuard;
		(void)rename_no_replace(Temp.c_str(), From.c_str());
		return false;
	}
#endif

	bool move_file(string_view const ExistingFileName, string_view const NewFileName, DWORD const Flags)
	{
		// If it is not possible to rename, it fails with EXDEV regardless of MOVEFILE_COPY_ALLOWED
		if (Flags & ~(MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED))
		{
			errno = ENOTSUP;
			return false;
		}

		const auto From = full_path(ExistingFileName);
		auto To = full_path(NewFileName);

		// Into the directory
		if (To.ends_with(L'/'))
			To += name_part(From);

		// No fallback for the file systems without RENAME_NOREPLACE: "check, then rename" can destroy someone's data
		auto NativeFrom = to_native(From);
		const auto NativeTo = to_native(To);

#ifdef __APPLE__
		if (!check_trailing_slash(NativeFrom, false))
			return false;

		// Already verified
		if (has_trailing_slash(NativeFrom))
			NativeFrom = remove_trailing_slashes(NativeFrom);
#endif

		if (Flags & MOVEFILE_REPLACE_EXISTING)
			return rename(NativeFrom.c_str(), NativeTo.c_str()) == 0;

		if (rename_no_replace(NativeFrom.c_str(), NativeTo.c_str()) == 0)
			return true;

#ifdef __APPLE__
		if (errno == EEXIST)
			return rename_case(NativeFrom, NativeTo);
#endif

		return false;
	}

	bool is_executable(string_view const FileName)
	{
		const auto Path = native_path(FileName);
		struct stat Status;
		return stat(Path.c_str(), &Status) == 0 && S_ISREG(Status.st_mode) && faccessat(AT_FDCWD, Path.c_str(), X_OK, AT_EACCESS) == 0;
	}

	bool is_sequential(string_view const FileName)
	{
		struct stat Status;
		return stat(native_path(FileName).c_str(), &Status) == 0 && (S_ISFIFO(Status.st_mode) || S_ISCHR(Status.st_mode));
	}

	bool read_symbolic_link(string_view const FileName, string& Target)
	{
		return read_link(native_path(FileName).c_str(), Target);
	}

	// The directory with the trailing slash and the name
	static std::pair<std::string, std::string> split_native(std::string const& Path)
	{
		const auto NamePos = Path.rfind('/') + 1;
		return { Path.substr(0, NamePos), Path.substr(NamePos) };
	}

	static bool belongs_to_group(gid_t const Group)
	{
		if (Group == getegid())
			return true;

		const auto Size = getgroups(0, nullptr);
		if (Size <= 0)
			return false;

		std::vector<gid_t> Groups(Size);
		const auto RealSize = getgroups(Size, Groups.data());
		return RealSize > 0 && std::ranges::contains(std::span(Groups.data(), RealSize), Group);
	}

	bool can_replace_file(string_view const FileName)
	{
		const auto Path = native_path(FileName);

		struct statx Status;
		if (!get_link_status(Path, Status) || !S_ISREG(Status.stx_mode))
			return false;

#ifndef __APPLE__ // Files cannot be mount points there
		if (Status.stx_attributes & STATX_ATTR_MOUNT_ROOT)
			return false;
#endif

		if (const auto User = geteuid(); User && (Status.stx_uid != User || !belongs_to_group(Status.stx_gid)))
			return false;

		const auto Directory = split_native(Path).first;
		return faccessat(AT_FDCWD, Directory.c_str(), W_OK | X_OK, AT_EACCESS) == 0;
	}

	// The name itself, not what it links to
	static bool is_still(std::string const& Path, struct stat const& ObjectStatus)
	{
		struct stat Status;
		return lstat(Path.c_str(), &Status) == 0 && same_object(Status, ObjectStatus);
	}

	// The backup must be a name that has nothing to do with the other two, otherwise it would destroy one of them.
	// The names can be different and still refer to the same file, so the files are compared.
	static bool is_valid_backup(std::string const& Backup, struct stat const& PreviousStatus, struct stat const& NewStatus)
	{
		struct stat Status;
		if (lstat(Backup.c_str(), &Status) != 0)
			return errno == ENOENT;

		if (S_ISDIR(Status.st_mode))
		{
			errno = EISDIR;
			return false;
		}

		const auto is_alias = [&]{ return same_object(Status, PreviousStatus) || same_object(Status, NewStatus); };

		if (
			!(S_ISREG(Status.st_mode) || S_ISLNK(Status.st_mode)) ||
			is_alias() ||
			(S_ISLNK(Status.st_mode) && stat(Backup.c_str(), &Status) == 0 && is_alias())
		)
		{
			errno = EINVAL;
			return false;
		}

		return true;
	}

	// These are parameters only to make the failures and the file systems without some of them testable
	struct replace_operations
	{
		int (*Exchange)(const char*, const char*) = rename_exchange;
		// Fails if the new name exists
		int (*Link)(const char*, const char*) = link;
		// Fails if the new name exists
		int (*Move)(const char*, const char*) = rename_no_replace;
		// Replaces the new name
		int (*Rename)(const char*, const char*) = rename;
	};

	// The previous backup is replaced last, when nothing else can fail.
	// On failure everything is returned to its place. If even that fails, there are still names for both the old and the new data.
	static bool replace_with_backup(std::string const& To, std::string const& From, std::string const& Backup, struct stat const& PreviousStatus, struct stat const& NewStatus, replace_operations const& Do = {})
	{
		if (Do.Exchange(From.c_str(), To.c_str()) == 0)
		{
			// Unlike with everything else, here we know for sure what has been replaced
			if (!is_still(From, PreviousStatus) || !is_still(To, NewStatus))
				errno = EBUSY;
			else if (is_valid_backup(Backup, PreviousStatus, NewStatus) && Do.Rename(From.c_str(), Backup.c_str()) == 0)
				return true;

			const last_error_guard ErrorGuard;
			(void)Do.Exchange(From.c_str(), To.c_str());
			return false;
		}

		if (!any_of(errno, EINVAL, ENOTSUP, ENOSYS))
			return false;

		static std::atomic<unsigned> Counter;
		std::string Temp;

		// Another name for the previous file: a link or, if there are no links, the only name.
		// In the latter case for a moment there is no file under its own name.
		// Neither can replace anything, so there is no need to check if the name is free.
		const auto set_aside = [&]() -> std::optional<bool>
		{
			// The names are almost unique. If all of these exist, something is wrong, and trying forever will not help.
			for ([[maybe_unused]] const auto i: std::views::iota(0, 100))
			{
				Temp = split_native(To).first + ".far-" + std::to_string(getpid()) + "-backup-" + std::to_string(Counter++) + ".tmp";

				if (Do.Link(To.c_str(), Temp.c_str()) == 0)
					return true;

				if (errno == EEXIST)
					continue;

				if (!any_of(errno, EPERM, ENOTSUP, EMLINK, ENOSYS))
					return {};

				if (Do.Move(To.c_str(), Temp.c_str()) == 0)
					return false;

				if (errno == EEXIST)
					continue;

				// There is no safe way to do it on this file system
				if (any_of(errno, EINVAL, ENOSYS))
					errno = ENOTSUP;

				return {};
			}

			errno = EEXIST;
			return {};
		};

		const auto IsLinkedResult = set_aside();
		if (!IsLinkedResult)
			return false;

		const auto IsLinked = *IsLinkedResult;

		// Before the new file is in place. If To is something else already, Temp can be the last name of the previous file and stays.
		const auto return_previous = [&]
		{
			if (!IsLinked)
			{
				(void)Do.Move(Temp.c_str(), To.c_str());
				return;
			}

			struct stat Status;
			if ((lstat(To.c_str(), &Status) == 0 && is_still(Temp, Status)) || Do.Link(Temp.c_str(), To.c_str()) == 0)
				unlink(Temp.c_str());
		};

		// If it is linked, To still exists and is about to be replaced, so it must be what we expect.
		// Otherwise it must not exist, and Move makes sure of that.
		if (!is_still(Temp, PreviousStatus) || !is_still(From, NewStatus) || (IsLinked && !is_still(To, PreviousStatus)))
		{
			errno = EBUSY;
			const last_error_guard ErrorGuard;
			return_previous();
			return false;
		}

		if ((IsLinked? Do.Rename : Do.Move)(From.c_str(), To.c_str()) != 0)
		{
			if (!IsLinked && errno == EEXIST)
				errno = EBUSY;

			const last_error_guard ErrorGuard;
			return_previous();
			return false;
		}

		if (is_valid_backup(Backup, PreviousStatus, NewStatus) && Do.Rename(Temp.c_str(), Backup.c_str()) == 0)
			return true;

		const last_error_guard ErrorGuard;

		// Someone else has replaced it again, so there is nothing to return
		if (!is_still(To, NewStatus))
			return false;

		if (IsLinked)
		{
			if (Do.Link(To.c_str(), From.c_str()) != 0)
				return false;

			// If it is not possible, the new file stays and must not have the second name
			if (!(is_still(To, NewStatus) && Do.Rename(Temp.c_str(), To.c_str()) == 0) && is_still(To, NewStatus))
				unlink(From.c_str());
		}
		else if (Do.Move(To.c_str(), From.c_str()) == 0 && Do.Move(Temp.c_str(), To.c_str()) != 0)
		{
			// Something is better than nothing
			(void)Do.Move(From.c_str(), To.c_str());
		}

		return false;
	}

	bool replace_file(string_view const ReplacedFileName, string_view const ReplacementFileName, string_view const BackupFileName)
	{
		const auto To = native_path(ReplacedFileName), From = native_path(ReplacementFileName);
		const auto Backup = BackupFileName.empty()? std::string{} : native_path(BackupFileName);

		// See to_native
		if (!BackupFileName.empty() && Backup.empty())
		{
			errno = EINVAL;
			return false;
		}

		// Nothing is ever written to the existing file, this is to make sure that we are allowed to
		const detail::file_descriptor Previous(open(To.c_str(), O_WRONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW));
		if (!Previous)
			return false;

		const detail::file_descriptor New(open(From.c_str(), O_RDWR | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW));
		if (!New)
			return false;

		struct stat PreviousStatus, NewStatus;
		if (fstat(Previous.native_handle(), &PreviousStatus) != 0 || fstat(New.native_handle(), &NewStatus) != 0)
			return false;

		if (!S_ISREG(PreviousStatus.st_mode) || !S_ISREG(NewStatus.st_mode) || same_object(PreviousStatus, NewStatus))
		{
			errno = EINVAL;
			return false;
		}

		// Its access is about to change, and its other names have nothing to do with us
		if (NewStatus.st_nlink != 1)
		{
			errno = EINVAL;
			return false;
		}

		if (!Backup.empty() && !is_valid_backup(Backup, PreviousStatus, NewStatus))
			return false;

		if (!copy_access(Previous.native_handle(), PreviousStatus, New.native_handle()))
			return false;

		// Otherwise a system crash could leave neither the old data nor the new
		if (!sync_data(New.native_handle()))
			return false;

		// Something else has taken the place, and nobody asked to overwrite that
		if (!is_still(To, PreviousStatus) || !is_still(From, NewStatus))
		{
			errno = EBUSY;
			return false;
		}

		// It could have been created while we were waiting for the disk
		if (!Backup.empty() && !is_valid_backup(Backup, PreviousStatus, NewStatus))
			return false;

		if (!(Backup.empty()? rename(From.c_str(), To.c_str()) == 0 : replace_with_backup(To, From, Backup, PreviousStatus, NewStatus)))
			return false;

		// It is replaced anyway. Not all file systems support that for directories.
		const last_error_guard ErrorGuard;
		if (const detail::file_descriptor Directory(open(split_native(To).first.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)); Directory)
			fsync(Directory.native_handle());

		return true;
	}

	// https://specifications.freedesktop.org/trash-spec/latest/
	namespace
	{
		struct trash_directory
		{
			std::string Path;
			// The paths of the deleted objects are relative to it. Empty if they are absolute.
			std::string Top;
		};

		struct trash_object
		{
			// With real path of the directory. The object itself can be a link.
			std::string Directory;
			std::string Name;

			std::string path() const { return Directory + (Directory.ends_with('/')? "" : "/") + Name; }
		};
	}

	static bool get_trash_object(string_view const Object, trash_object& Result)
	{
#ifdef __APPLE__
		// Reject ambiguous destructive paths before removing trailing separators.
		const auto Native = native_path(Object);
		if (Native.empty() || Native.find('\0') != Native.npos)
		{
			errno = EINVAL;
			return false;
		}
		if (!check_trailing_slash(Native, false))
			return false;
#endif
		const auto [Directory, Name] = split_native(to_native(without_trailing_slashes(full_path(Object))));

		if (Name.empty() || Name == "." || Name == "..")
		{
			errno = EINVAL;
			return false;
		}

		struct stat Status;
		if (lstat((Directory + Name).c_str(), &Status) != 0)
			return false;

		string RealDirectory;
		if (!get_real_path(from_native(Directory), RealDirectory))
			return false;

		Result = { to_native(RealDirectory), Name };
		return true;
	}

#ifndef __APPLE__
	static bool is_inside(std::string_view const Path, std::string_view const Directory)
	{
		return Path.starts_with(Directory) && (Directory.ends_with('/') || Path.size() == Directory.size() || Path[Directory.size()] == '/');
	}

	// Without links, someone else's directories and other surprises
	static bool is_own_directory(std::string const& Path)
	{
		struct stat Status;
		if (lstat(Path.c_str(), &Status) != 0)
			return false;

		if (S_ISDIR(Status.st_mode) && Status.st_uid == geteuid())
			return true;

		errno = EPERM;
		return false;
	}

	static bool is_shared_trash(std::string const& Path)
	{
		struct stat Status;
		return lstat(Path.c_str(), &Status) == 0 && S_ISDIR(Status.st_mode) && Status.st_mode & S_ISVTX;
	}

	static std::string existing_parent(std::string Path)
	{
		while (Path.size() > 1 && access(Path.c_str(), F_OK) != 0)
		{
			Path.resize(Path.rfind('/'));
			if (Path.empty())
				Path = "/";
		}

		return Path;
	}

	static std::string home_trash()
	{
		const auto get = [](const char* const Name)
		{
			const auto Value = getenv(Name);
			return Value && *Value == '/'? std::string(Value) : std::string{};
		};

		if (const auto Data = get("XDG_DATA_HOME"); !Data.empty())
			return Data + "/Trash";

		if (const auto Home = get("HOME"); !Home.empty())
			return Home + "/.local/share/Trash";

		return {};
	}

	// Objects are only renamed, never copied, so it must be the same mount
	static std::vector<trash_directory> find_trash(trash_object const& Object)
	{
		std::vector<mount> Mounts;
		if (!get_mounts(Mounts))
			return {};

		const auto Mount = find_mount(Mounts, from_native(Object.Directory));
		if (!Mount)
			return {};

		const auto is_same_mount = [&](string_view const Path){ return find_mount(Mounts, Path) == Mount; };

		std::vector<trash_directory> Result;

		if (const auto Home = home_trash(); !Home.empty())
		{
			const auto Parent = existing_parent(Home);
			if (string RealPath; get_real_path(from_native(Parent), RealPath) && is_same_mount(RealPath))
			{
				auto Path = to_native(RealPath);
				if (const auto Rest = Home.substr(Parent.size()); !Rest.empty())
					Path += Path.ends_with('/') && Rest.starts_with('/')? Rest.substr(1) : Rest;
				Result.push_back({ std::move(Path), {} });
			}
		}

		const auto Top = to_native(Mount->Path);
		const auto Prefix = Top.ends_with('/')? Top : Top + '/';
		const auto User = std::to_string(geteuid());

		if (is_shared_trash(Prefix + ".Trash"))
			Result.push_back({ Prefix + ".Trash/" + User, Top });

		Result.push_back({ Prefix + ".Trash-" + User, Top });

		return Result;
	}

	static bool is_trash_usable(trash_object const& Object, trash_directory const& Trash)
	{
		// From the trash it can be only deleted
		if (is_inside(Object.path(), Trash.Path) || is_inside(Trash.Path, Object.path()))
			return false;

		const auto Parent = existing_parent(Trash.Path);

		struct stat ObjectStatus, TrashStatus;
		return
			lstat(Object.path().c_str(), &ObjectStatus) == 0 &&
			stat(Parent.c_str(), &TrashStatus) == 0 &&
			ObjectStatus.st_dev == TrashStatus.st_dev &&
			faccessat(AT_FDCWD, Parent.c_str(), W_OK | X_OK, AT_EACCESS) == 0 &&
			(Parent != Trash.Path || is_own_directory(Parent));
	}

	static bool create_trash_directories(std::string const& Path)
	{
		for (auto Pos = Path.find('/', 1); Pos != Path.npos; Pos = Path.find('/', Pos + 1))
		{
			if (mkdir(Path.substr(0, Pos).c_str(), 0700) != 0 && !any_of(errno, EEXIST, EROFS, EACCES))
				return false;
		}

		for (const auto& i: { "", "/info", "/files" })

		{
			const auto Directory = Path + i;
			if (mkdir(Directory.c_str(), 0700) != 0 && errno != EEXIST)
				return false;

			if (!is_own_directory(Directory))
				return false;
		}

		return true;
	}

	// The name in the trash does not have to be the same, but must be valid
	static void limit_name_size(std::string& Name, size_t const MaxSize)
	{
		if (Name.size() <= MaxSize)
			return;

		auto Size = MaxSize;
		while (Size > 1 && (Name[Size] & 0xC0) == 0x80)
			--Size;
		Name.resize(Size);
	}

	static std::string encode_trash_path(std::string_view const Path)
	{
		std::string Result;

		for (const auto Char: Path)
		{
			if (in_closed_range('a', Char, 'z') || in_closed_range('A', Char, 'Z') || in_closed_range('0', Char, '9') || "/-._~"sv.contains(Char))
			{
				Result.push_back(Char);
				continue;
			}

			const auto Code = static_cast<unsigned char>(Char);
			Result += { '%', "0123456789ABCDEF"[Code >> 4], "0123456789ABCDEF"[Code & 0xF] };
		}

		return Result;
	}

	static bool move_to_trash(trash_object const& Object, trash_directory const& Trash)
	{
		if (is_inside(Object.path(), Trash.Path))
		{
			errno = ENOTSUP;
			return false;
		}

		if (!create_trash_directories(Trash.Path))
			return false;

		auto OriginalPath = Object.path();
		if (!Trash.Top.empty())
			OriginalPath.erase(0, Trash.Top.size() + !Trash.Top.ends_with('/'));

		const auto Time = time({});
		tm LocalTime;
		char Date[32];
		if (!localtime_r(&Time, &LocalTime) || !strftime(Date, std::size(Date), "%Y-%m-%dT%H:%M:%S", &LocalTime))
			return false;

		const auto Info = "[Trash Info]\nPath=" + encode_trash_path(OriginalPath) + "\nDeletionDate=" + Date + '\n';
		const auto Suffix = ".trashinfo"s;

		for (unsigned Number = 1; Number; ++Number)
		{
			const auto NumberSuffix = Number == 1? ""s : '.' + std::to_string(Number);

			auto Base = Object.Name;
			limit_name_size(Base, NAME_MAX - Suffix.size() - NumberSuffix.size());

			const auto Name = Base + NumberSuffix;
			const auto InfoPath = Trash.Path + "/info/" + Name + Suffix;

			// This is what reserves the name
			detail::file_descriptor InfoFile(open(InfoPath.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
			if (!InfoFile)
			{
				if (errno == EEXIST)
					continue;

				return false;
			}

			if (
				write_all(InfoFile.native_handle(), Info, write) &&
				rename_no_replace(Object.path().c_str(), (Trash.Path + "/files/" + Name).c_str()) == 0
			)
				return true;

			const auto Error = errno;
			unlink(InfoPath.c_str());
			errno = Error;

			// An orphan without the information about it
			if (Error != EEXIST)
				return false;
		}

		errno = EEXIST;
		return false;
	}

#endif

	bool move_to_recycle_bin(string_view const Object)
	{
		trash_object TrashObject;
		if (!get_trash_object(Object, TrashObject))
			return false;

#ifdef __APPLE__
		return macos::trash(TrashObject.path());
#else
		for (const auto& i: find_trash(TrashObject))
		{
			if (is_trash_usable(TrashObject, i))
				return move_to_trash(TrashObject, i);
		}

		errno = ENOTSUP;
		return false;
#endif
	}

	attributes get_file_attributes(string_view const FileName)
	{
		const auto Path = full_path(FileName);
		const auto NativePath = to_native(Path);

		struct statx Status;
		if (!get_link_status(NativePath, Status))
			return INVALID_FILE_ATTRIBUTES;

		return get_attributes(AT_FDCWD, NativePath.c_str(), name_part(Path), Status);
	}

	bool set_file_attributes(string_view const FileName, attributes const Attributes)
	{
		const auto Path = full_path(FileName);
		const auto NativePath = to_native(Path);

#ifdef __APPLE__
		if (NativePath.empty() || NativePath.find('\0') != NativePath.npos)
		{
			errno = EINVAL;
			return false;
		}
		if (!check_trailing_slash(NativePath, false))
			return false;
#endif

		struct statx Status;
		if (!get_link_status(NativePath, Status))
			return false;

#ifdef __APPLE__
		// A no-follow descriptor pins the object while preserving unrelated BSD flags.
		detail::file_descriptor Descriptor(open(NativePath.c_str(), O_EVTONLY | O_SYMLINK | O_CLOEXEC));
		if (!Descriptor)
			return false;
		struct stat NativeStatus;
		if (fstat(Descriptor.native_handle(), &NativeStatus) != 0)
			return false;
		from_stat(NativeStatus, Status);
#endif

		const auto Current = get_attributes(AT_FDCWD, NativePath.c_str(), name_part(Path), Status);

		constexpr auto Mutable = FILE_ATTRIBUTE_READONLY
#ifdef __APPLE__
			| FILE_ATTRIBUTE_HIDDEN
#endif
			;
		if (Attributes & ~(Current | Mutable | FILE_ATTRIBUTE_NORMAL))
		{
			errno = ENOTSUP;
			return false;
		}

#ifdef __APPLE__
		if (S_ISLNK(NativeStatus.st_mode) && ((Attributes ^ Current) & FILE_ATTRIBUTE_READONLY))
		{
			errno = ENOTSUP;
			return false;
		}
		// Dot names remain hidden even after UF_HIDDEN is cleared; never rename them.
		const auto Flags = Attributes & FILE_ATTRIBUTE_HIDDEN? NativeStatus.st_flags | UF_HIDDEN : NativeStatus.st_flags & ~UF_HIDDEN;
		if (Flags != NativeStatus.st_flags && fchflags(Descriptor.native_handle(), Flags) != 0)
			return false;
#endif
		if (!((Attributes ^ Current) & FILE_ATTRIBUTE_READONLY))
			return true;

		const mode_t Mode = Status.stx_mode & 07777;
		const mode_t NewMode = Attributes & FILE_ATTRIBUTE_READONLY? Mode & ~(S_IWUSR | S_IWGRP | S_IWOTH) : Mode | S_IWUSR;
#ifdef __APPLE__
		return fchmod(Descriptor.native_handle(), NewMode) == 0;
#else
		return fchmodat(AT_FDCWD, NativePath.c_str(), NewMode, AT_SYMLINK_NOFOLLOW) == 0;
#endif
	}

	bool GetTempPath(string& strBuffer)
	{
		const auto Variable = getenv("TMPDIR");
		strBuffer = Variable && *Variable == '/'? from_native(Variable) : L"/tmp"s;

		if (strBuffer.back() != L'/')
			strBuffer += L'/';

		return true;
	}

	string get_current_process_file_name()
	{
#ifdef __APPLE__
		char FileName[PROC_PIDPATHINFO_MAXSIZE];
		const auto Size = proc_pidpath(getpid(), FileName, sizeof(FileName));
		if (Size <= 0)
			throw far_fatal_exception(L"get_current_process_file_name"sv);

		return from_native({ FileName, static_cast<size_t>(Size) });
#else
		string FileName;
		if (!read_link("/proc/self/exe", FileName))
			throw far_fatal_exception(L"get_current_process_file_name"sv);

		return FileName;
#endif
	}

	bool get_disk_size(string_view const Path, unsigned long long* const UserTotal, unsigned long long* const TotalFree, unsigned long long* const UserFree)
	{
#ifdef __APPLE__
		// The counters in statvfs are only 32-bit
		struct statfs Status;
		if (statfs(native_path(Path).c_str(), &Status) != 0)
			return false;

		const unsigned long long BlockSize = Status.f_bsize;
#else
		struct statvfs Status;
		if (statvfs(native_path(Path).c_str(), &Status) != 0)
			return false;

		const unsigned long long BlockSize = Status.f_frsize;
#endif

		const auto SetOpt = [&](unsigned long long const Blocks, unsigned long long* const To)
		{
			if (To)
				*To = Blocks * BlockSize;
		};

		// The reserved blocks are not available to the user
		SetOpt(Status.f_blocks - (Status.f_bfree - Status.f_bavail), UserTotal);
		SetOpt(Status.f_bfree, TotalFree);
		SetOpt(Status.f_bavail, UserFree);

		return true;
	}

	bool get_cluster_size(string_view const Path, DWORD& Size)
	{
		struct statvfs Status;
		if (statvfs(native_path(Path).c_str(), &Status) != 0)
			return false;

		Size = static_cast<DWORD>(Status.f_frsize);
		return true;
	}

	bool get_file_system_id(string_view const Path, unsigned long long& Id)
	{
		struct statvfs Status;
		if (statvfs(native_path(Path).c_str(), &Status) != 0)
			return false;

		Id = Status.f_fsid;
		return true;
	}

	bool GetVolumeInformation(string_view const RootPathName, string* const VolumeName, DWORD* const VolumeSerialNumber, DWORD* const MaximumComponentLength, DWORD* const FileSystemFlags, string* const FileSystemName)
	{
		if (VolumeSerialNumber)
		{
			errno = ENOTSUP;
			return false;
		}

		mount Mount;
		if (!get_mount(RootPathName, Mount))
			return false;

		if (MaximumComponentLength)
		{
			struct statvfs Status;
			if (statvfs(native_path(RootPathName).c_str(), &Status) != 0)
				return false;

			*MaximumComponentLength = static_cast<DWORD>(Status.f_namemax);
		}

		if (FileSystemFlags)
		{
#ifdef __APPLE__
			*FileSystemFlags = is_hard_links_supported(Mount)? FILE_SUPPORTS_HARD_LINKS : 0;
#else
			// There is no way to ask the system
			*FileSystemFlags = any_of(Mount.FileSystem, L"vfat"sv, L"msdos"sv, L"exfat"sv, L"fuseblk.exfat"sv)? 0 : FILE_SUPPORTS_HARD_LINKS;
#endif
		}

		if (VolumeName)
			*VolumeName = get_volume_label(Mount);

		if (FileSystemName)
			*FileSystemName = Mount.FileSystem;

		return true;
	}

	bool get_file_owner(string_view const Object, string const& Computer, string& Owner)
	{
		// Network file systems are mounted, so there are no other computers
		if (!Computer.empty())
		{
			errno = ENOTSUP;
			return false;
		}

		struct statx Status;
		if (!get_link_status(native_path(Object), Status))
			return false;

		for (std::vector<char> Buffer(1024);; Buffer.resize(Buffer.size() * 2))
		{
			passwd Data, *User{};
			const auto Result = getpwuid_r(Status.stx_uid, &Data, Buffer.data(), Buffer.size(), &User);

			if (Result == ERANGE)
				continue;

			// Files can belong to users that do not exist (any more or on this computer)
			Owner = User? from_native(User->pw_name) : std::to_wstring(Status.stx_uid);
			return true;
		}
	}
	bool set_file_owner(string_view const Object, string const& Computer, string const& Owner)
	{
		if (!Computer.empty())
		{
			errno = ENOTSUP;
			return false;
		}

		const auto Name = to_native(Owner);
		if (Name.empty())
		{
			errno = EINVAL;
			return false;
		}

		uid_t Uid{};
		for (std::vector<char> Buffer(1024);; Buffer.resize(Buffer.size() * 2))
		{
			passwd Data, *User{};
			const auto Result = getpwnam_r(Name.c_str(), &Data, Buffer.data(), Buffer.size(), &User);
			if (Result == ERANGE)
				continue;

			if (Result)
			{
				errno = Result;
				return false;
			}

			if (User)
				Uid = User->pw_uid;
			else
			{
				// get_file_owner returns the decimal UID for an unknown account.
				const auto End = Name.data() + Name.size();
				const auto Parsed = std::from_chars(Name.data(), End, Uid);
				if (Parsed.ec != std::errc{} || Parsed.ptr != End || Uid == static_cast<uid_t>(-1))
				{
					errno = EINVAL;
					return false;
				}
			}
			break;
		}

		const auto Path = native_path(Object);
		struct statx Status;
		if (!get_link_status(Path, Status))
			return false;

		// Avoid clearing set-ID bits or capabilities on a no-op chown.
		return Status.stx_uid == Uid || lchown(Path.c_str(), Uid, static_cast<gid_t>(-1)) == 0;
	}
#endif

	bool GetFileTimeSimple(const string_view FileName, chrono::time_point* const CreationTime, chrono::time_point* const LastAccessTime, chrono::time_point* const LastWriteTime, chrono::time_point* const ChangeTime)
	{
#ifdef __APPLE__
		// Opening requires a permission for the file itself, this does not
		struct statx Status;
		if (!get_status(AT_FDCWD, native_path(FileName).c_str(), 0, Status))
			return false;

		get_times(Status, CreationTime, LastAccessTime, LastWriteTime, ChangeTime);
		return true;
#else
		file File;
		return File.Open(FileName, FILE_READ_ATTRIBUTES, file_share_all, nullptr, OPEN_EXISTING) && File.GetTime(CreationTime, LastAccessTime, LastWriteTime, ChangeTime);
#endif
	}

#ifdef _WIN32
	bool get_find_data(string_view const FileName, find_data& FindData, bool ScanSymLink)
	{
		auto Find = enum_files(FileName, ScanSymLink);
		auto ItemIterator = Find.begin();
		if (ItemIterator != Find.end())
		{
			FindData = std::move(*ItemIterator);
			return true;
		}

		FindData = {};
		FindData.Attributes = INVALID_FILE_ATTRIBUTES;

		size_t DirOffset = 0;
		ParsePath(FileName, &DirOffset);
		if (FileName.find_first_of(L"*?"sv, DirOffset) != string::npos)
			return false;

		if ((FindData.Attributes = get_file_attributes(FileName)) == INVALID_FILE_ATTRIBUTES)
			return false;

		// Ага, значит файл таки есть. Заполним структуру ручками.
		if (const auto File = file(FileName, FILE_READ_ATTRIBUTES, file_share_all, nullptr, OPEN_EXISTING))
		{
			if (!File.GetTime(&FindData.CreationTime, &FindData.LastAccessTime, &FindData.LastWriteTime, &FindData.ChangeTime))
				return false;

			if (!File.GetSize(FindData.FileSize))
				return false;
		}

		if (FindData.Attributes & FILE_ATTRIBUTE_REPARSE_POINT)
		{
			string strTmp;
			const DWORD ReparseTag{};
			if (GetReparsePointInfo(FileName, strTmp, &FindData.ReparseTag))
				FindData.ReparseTag = ReparseTag;
		}

		FindData.FileName = PointToName(FileName);
		FindData.SetAlternateFileName(ConvertNameToShort(FileName));
		return true;
	}

	bool IsDiskInDrive(string_view const Root)
	{
		string strDrive(Root);
		AddEndSlash(strDrive);
		return os::fs::GetVolumeInformation(strDrive, {}, {}, {}, {}, {});
	}

	bool create_hard_link(string_view const FileName, string_view const ExistingFileName, SECURITY_ATTRIBUTES* SecurityAttributes)
	{
		const auto Create = [SecurityAttributes](const string& Object, const string& Target)
		{
			if (low::create_hard_link(Object.c_str(), Target.c_str(), SecurityAttributes))
				return true;

			if (ElevationRequired(ELEVATION_MODIFY_REQUEST))
				return elevation::instance().create_hard_link(Object, Target, SecurityAttributes);

			return false;
		};

		if (Create(nt_path(FileName), nt_path(ExistingFileName)))
			return true;

		// win2k bug: \\?\ fails
		if (!IsWindowsXPOrGreater())
			return Create(ConvertNameToFull(FileName), ConvertNameToFull(ExistingFileName));

		return false;
	}

	bool CreateSymbolicLink(string_view const SymlinkFileName, string_view const TargetFileName, DWORD Flags)
	{
		const auto NtSymlinkFileName = nt_path(SymlinkFileName);

		if (CreateSymbolicLinkInternal(NtSymlinkFileName, TargetFileName, Flags))
			return true;

		if (ElevationRequired(ELEVATION_MODIFY_REQUEST))
			return elevation::instance().fCreateSymbolicLink(NtSymlinkFileName, TargetFileName, Flags);

		return false;
	}

	bool set_file_encryption(const string_view FileName, const bool Encrypt)
	{
		const auto NtName = nt_path(FileName);

		if (low::set_file_encryption(NtName.c_str(), Encrypt))
			return true;

		if (ElevationRequired(ELEVATION_MODIFY_REQUEST, false)) // Encryption implemented in adv32, NtStatus is not affected
			return elevation::instance().set_file_encryption(NtName, Encrypt);

		return false;
	}

	bool detach_virtual_disk(const string_view Object, VIRTUAL_STORAGE_TYPE& VirtualStorageType)
	{
		const auto NtObject = nt_path(Object);

		if (low::detach_virtual_disk(NtObject.c_str(), VirtualStorageType))
			return true;

		if (ElevationRequired(ELEVATION_MODIFY_REQUEST))
			return elevation::instance().detach_virtual_disk(NtObject, VirtualStorageType);

		return false;
	}

#else
	bool get_find_data(string_view const FileName, find_data& FindData, bool /*ScanSymLink*/)
	{
		const auto Path = full_path(FileName);
		const auto Name = name_part(Path);

		// '*' and '?' are valid in names, so try it as is first
		if (fill_find_data(AT_FDCWD, to_native(Path).c_str(), Name, FindData))
			return true;

		if (has_wildcards(Name))
		{
			auto Find = enum_files(Path);
			if (const auto ItemIterator = Find.begin(); ItemIterator != Find.end())
			{
				FindData = std::move(*ItemIterator);
				return true;
			}
		}

		FindData = {};
		return false;
	}

	bool create_hard_link(string_view const FileName, string_view const ExistingFileName, SECURITY_ATTRIBUTES* const SecurityAttributes)
	{
		if (!check_security_attributes(SecurityAttributes))
			return false;

		const auto From = native_path(ExistingFileName), To = native_path(FileName);

#ifdef __APPLE__
		if (!check_trailing_slash(From, true) || !check_trailing_slash(To, true))
			return false;

		// Unlike Linux, link() follows symbolic links
		return linkat(AT_FDCWD, From.c_str(), AT_FDCWD, To.c_str(), 0) == 0;
#else
		return link(From.c_str(), To.c_str()) == 0;
#endif
	}

	bool CreateSymbolicLink(string_view const SymlinkFileName, string_view const TargetFileName, DWORD /*Flags*/)
	{
		// The target is stored as is. There is no difference between links to files and directories.
		const auto Path = native_path(SymlinkFileName);

#ifdef __APPLE__
		if (!check_trailing_slash(Path, true))
			return false;
#endif

		return symlink(to_native(TargetFileName).c_str(), Path.c_str()) == 0;
	}
#endif

	bool is_directory_reparse_point(attributes const Attributes)
	{
		return Attributes != INVALID_FILE_ATTRIBUTES && flags::check_all(Attributes, FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT);
	}

	bool is_directory_symbolic_link(const find_data& Data)
	{
		return is_directory_reparse_point(Data.Attributes) && (Data.ReparseTag == IO_REPARSE_TAG_MOUNT_POINT || Data.ReparseTag == IO_REPARSE_TAG_SYMLINK);
	}

	bool can_create_file_in(string_view const DirectoryName)
	{
#ifdef _WIN32
		return
			// without a temporary file, see https://devblogs.microsoft.com/oldnewthing/20251203-00/?p=111836
			create_file(DirectoryName, FILE_ADD_FILE, file_share_all, nullptr, OPEN_EXISTING) ||
			// just in case, with a temporary file, for non-trivial setups like gh-1070
			create_file(path::join(DirectoryName, ::uuid::str(uuid::generate())), GENERIC_WRITE, file_share_all, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE);
#else
		const auto Path = native_path(DirectoryName);

		struct statx Status;
		if (!get_status(AT_FDCWD, Path.c_str(), 0, Status))
			return false;

		if (!S_ISDIR(Status.stx_mode))
		{
			errno = ENOTDIR;
			return false;
		}

		return faccessat(AT_FDCWD, Path.c_str(), W_OK | X_OK, AT_EACCESS) == 0;
#endif
	}

#ifdef _WIN32
	bool CreateSymbolicLinkInternal(string_view const Object, string_view const Target, DWORD Flags)
	{
		if (!imports.CreateSymbolicLinkW)
			return CreateReparsePoint(Target, Object, Flags & SYMBOLIC_LINK_FLAG_DIRECTORY? RP_SYMLINKDIR : RP_SYMLINKFILE);

		static const DWORD unpriv_flag = version::is_win10_1703_or_later()? SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE : 0;

		return imports.CreateSymbolicLinkW(null_terminated(Object).c_str(), null_terminated(Target).c_str(), Flags | unpriv_flag) != FALSE;
	}

	drives_set allowed_drives_mask()
	{
		// It's good enough to read it once.
		static const auto AllowedDrivesMask = []
		{
			for (const auto& i: { &reg::key::local_machine, &reg::key::current_user })
			{
				if (const auto NoDrives = i->get_dword(L"Software\\Microsoft\\Windows\\CurrentVersion\\Policies\\Explorer"sv, L"NoDrives"sv))
					return ~*NoDrives;
			}

			return ~0u;
		}();

		return AllowedDrivesMask;
	}
#endif

	bool is_valid_path_char(wchar_t const Char)
	{
#ifdef _WIN32
		switch (Char)
		{
		case L'"':
		case L'*':
		case L'/':
		case L':':
		case L'<':
		case L'>':
		case L'?':
		case L'\\':
		case L'|':
			return false;

		default:
			return Char >= L' ';
		}
#else
		return Char && Char != L'/';
#endif
	}

	file_ptr open_stream(string_view const FileName, bool const Write)
	{
#ifdef _WIN32
		return file_ptr(_wfsopen(nt_path(FileName).c_str(), Write? L"wb" : L"rb", _SH_DENYWR));
#else
		// There are no mandatory locks
		return file_ptr(fopen(native_path(FileName).c_str(), Write? "wbe" : "rbe"));
#endif
	}
}

#ifdef ENABLE_TESTS

#include "testing.hpp"

// TODO: it only needs upper() from string_utils.cpp, which is not ported yet
#ifdef _WIN32
TEST_CASE("drives")
{
	static const struct
	{
		wchar_t DriveLetter;
		string_view DriveDevicePath, Win32NtDriveDevicePath, DriveRootDirectory, Win32NtDriveRootDirectory;
		std::optional<size_t> Number;
	}
	Tests[]
	{
		{ L'A', L"A:"sv, L"\\\\?\\A:"sv, L"A:\\"sv, L"\\\\?\\A:\\"sv, 0,  },
		{ L'B', L"B:"sv, L"\\\\?\\B:"sv, L"B:\\"sv, L"\\\\?\\B:\\"sv, 1,  },
		{ L'C', L"C:"sv, L"\\\\?\\C:"sv, L"C:\\"sv, L"\\\\?\\C:\\"sv, 2,  },
		{ L'Z', L"Z:"sv, L"\\\\?\\Z:"sv, L"Z:\\"sv, L"\\\\?\\Z:\\"sv, 25, },
		{ L'1', L"1:"sv, L"\\\\?\\1:"sv, L"1:\\"sv, L"\\\\?\\1:\\"sv, {}, },
		{ L'λ', L"λ:"sv, L"\\\\?\\λ:"sv, L"λ:\\"sv, L"\\\\?\\λ:\\"sv, {}, },
	};

	for (const auto& i: Tests)
	{
		namespace osd = os::fs::drive;

		REQUIRE(osd::get_device_path(i.DriveLetter) == i.DriveDevicePath);
		REQUIRE(osd::get_win32nt_device_path(i.DriveLetter) == i.Win32NtDriveDevicePath);
		REQUIRE(osd::get_root_directory(i.DriveLetter) == i.DriveRootDirectory);
		REQUIRE(osd::get_win32nt_root_directory(i.DriveLetter) == i.Win32NtDriveRootDirectory);
		REQUIRE(osd::is_standard_letter(i.DriveLetter) == i.Number.has_value());

		if (i.Number)
		{
			REQUIRE(osd::get_number(i.DriveLetter) == i.Number);
			REQUIRE(osd::get_letter(*i.Number) == i.DriveLetter);
		}
	}
}
#else

#include <filesystem>

#include <signal.h>
#include <sys/resource.h>

namespace
{
	// Everything is created in TMPDIR and deleted at the end
	class temp_directory
	{
	public:
		NONCOPYABLE(temp_directory);

		temp_directory()
		{
			string Temp;
			REQUIRE(os::fs::GetTempPath(Temp));
			REQUIRE(Temp.ends_with(L'/'));

			m_Native = os::fs::to_native(Temp + L"far_fs_test_XXXXXX"sv);
			REQUIRE(mkdtemp(m_Native.data()));
			m_Path = os::fs::from_native(m_Native);
		}

		~temp_directory()
		{
			std::error_code Error;
			std::filesystem::remove_all(m_Native, Error);
		}

		string operator/(string_view const Name) const { return m_Path + L'/' + Name; }
		std::string native(std::string_view const Name) const { return m_Native + '/' + std::string(Name); }
		const string& path() const { return m_Path; }

	private:
		std::string m_Native;
		string m_Path;
	};

	bool create(string_view const Name, std::string_view const Data = {})
	{
		const os::fs::file File(Name, GENERIC_WRITE, os::fs::file_share_all, nullptr, CREATE_NEW);
		return File && File.Write(Data.data(), Data.size());
	}

	std::set<string> names(string_view const Mask)
	{
		std::set<string> Result;
		for (const auto& i: os::fs::enum_files(Mask))
			REQUIRE(Result.emplace(i.FileName).second);

		return Result;
	}

	std::string contents(string_view const Name)
	{
		const auto Stream = os::fs::open_stream(Name, false);
		REQUIRE(Stream);
		std::string Result(4 * 1024 * 1024, '\0');
		Result.resize(fread(Result.data(), 1, Result.size(), Stream.get()));
		return Result;
	}
}

TEST_CASE("fs.posix.names")
{
	static const struct
	{
		std::string_view Native;
		string_view Name;
	}
	Tests[]
	{
		{ "a"sv,                 L"a"sv },
		{ "\\:"sv,               L"\\:"sv },
		{ "\xCE\xBB"sv,          L"\x3BB"sv },
		{ "\xE2\x82\xAC"sv,      L"\x20AC"sv },
		{ "\xF0\x9F\x98\x80"sv,  L"\x1F600"sv },
		{ "\xFF"sv,              L"\xDCFF"sv },                   // Invalid
		{ "\xCE"sv,              L"\xDCCE"sv },                   // Truncated
		{ "\xC0\xAF"sv,          L"\xDCC0\xDCAF"sv },             // Overlong
		{ "\xED\xA0\x80"sv,      L"\xDCED\xDCA0\xDC80"sv },       // Surrogate
		{ "\xF4\x90\x80\x80"sv,  L"\xDCF4\xDC90\xDC80\xDC80"sv }, // Out of range
	};

	for (const auto& i: Tests)
	{
		REQUIRE((os::fs::from_native(i.Native) == i.Name));
		REQUIRE((os::fs::to_native(i.Name) == i.Native));
	}

	REQUIRE(os::fs::to_native(L"a\0b"sv).empty());
	REQUIRE(os::fs::to_native(L"\xD800"sv).empty());

	// All of them must be usable as real names
	temp_directory const Dir;
	for (const auto& i: Tests)
	{
		const auto Path = Dir / i.Name;
		if (!create(Path))
		{
			const auto Error = errno;
			CAPTURE(&i - Tests);

			// Some file systems can be configured to reject invalid UTF-8, e.g. ZFS with utf8only=on
			REQUIRE(Error == EILSEQ);
			REQUIRE(std::ranges::any_of(i.Name, [](wchar_t const Char){ return in_closed_range(L'\xDC80', Char, L'\xDCFF'); }));
			WARN("The file system does not support invalid UTF-8 in names, skipping test " << &i - Tests);
			continue;
		}

		REQUIRE(access(Dir.native(i.Native).c_str(), F_OK) == 0);
		REQUIRE(names(Dir / L"*"sv) == std::set{ string(i.Name) });
		REQUIRE(os::fs::delete_file(Path));
		REQUIRE(access(Dir.native(i.Native).c_str(), F_OK) != 0);
	}

	// A truncated name is someone else's name
	REQUIRE(create(Dir / L"a"sv));
	REQUIRE(!os::fs::delete_file(Dir / L"a\0b"sv));
	REQUIRE(!os::fs::delete_file({}));
	REQUIRE(os::fs::is_file(Dir / L"a"sv));
}

TEST_CASE("fs.posix.open_stream")
{
	temp_directory const Dir;
	const auto Name = Dir / L"a\\b:\x1F600"sv;

	errno = 0;
	REQUIRE(!os::fs::open_stream(Name, false));
	REQUIRE(errno == ENOENT);

	// The second pass must truncate
	for (const auto& Data: { "12\r\n34"sv, "5\n"sv })
	{
		{
			const auto Stream = os::fs::open_stream(Name, true);
			REQUIRE(Stream);
			REQUIRE(fcntl(fileno(Stream.get()), F_GETFD) & FD_CLOEXEC);
			REQUIRE(fwrite(Data.data(), 1, Data.size(), Stream.get()) == Data.size());
		}

		const auto Stream = os::fs::open_stream(Name, false);
		REQUIRE(Stream);
		char Buffer[16];
		REQUIRE((std::string_view(Buffer, fread(Buffer, 1, std::size(Buffer), Stream.get())) == Data));
	}

	REQUIRE(names(Dir / L"*"sv) == std::set<string>{ L"a\\b:\x1F600"s });
	REQUIRE(!os::fs::open_stream(Dir / L"missing/a"sv, true));
	REQUIRE(!os::fs::open_stream({}, false));
}

TEST_CASE("fs.posix.copy_file")
{
	temp_directory const Dir;

	const auto read_all = [&](string_view const Name){ return contents(Dir / Name); };

	// More than one block
	std::string Data(2 * 1024 * 1024 + 123, '\0');
	for (size_t i = 0; i != Data.size(); ++i)
		Data[i] = static_cast<char>(i * 7 + i / 4096);

	const auto Source = Dir / L"source\\1"sv;
	REQUIRE(create(Source, Data));
	REQUIRE(chmod(Dir.native("source\\1").c_str(), 0400) == 0);
	const timespec Times[]{ { 1000000000, 0 }, { 1100000000, 0 } };
	REQUIRE(utimensat(AT_FDCWD, Dir.native("source\\1").c_str(), Times, 0) == 0);

	REQUIRE(os::fs::copy_file(Source, Dir / L"copy"sv, nullptr, 0));
	REQUIRE((read_all(L"copy"sv) == Data));

	struct stat Status;
	REQUIRE(stat(Dir.native("copy").c_str(), &Status) == 0);
	REQUIRE((Status.st_mode & 0777) == 0400);
	REQUIRE(Status.st_mtim.tv_sec == 1100000000);

	// Overwriting, also through a link
	REQUIRE(create(Dir / L"other"sv, std::string(3 * 1024 * 1024, 'x')));
	REQUIRE(symlink("other", Dir.native("link").c_str()) == 0);
	REQUIRE(os::fs::copy_file(Source, Dir / L"link"sv, nullptr, 0));
	REQUIRE((read_all(L"other"sv) == Data));
	REQUIRE(lstat(Dir.native("link").c_str(), &Status) == 0);
	REQUIRE(S_ISLNK(Status.st_mode));

	// Copying to itself must not destroy the data
	REQUIRE(!os::fs::copy_file(Dir / L"other"sv, Dir / L"link"sv, nullptr, 0));
	REQUIRE(errno == EINVAL);
	REQUIRE((read_all(L"other"sv) == Data));

	// Progress
	{
		uint64_t Last = 0;
		size_t Calls = 0;
		const auto Progress = [&](uint64_t const Total, uint64_t const Transferred, uint64_t, uint64_t, DWORD, DWORD const Reason) -> DWORD
		{
			REQUIRE(Total == Data.size());
			REQUIRE(Transferred >= Last);
			REQUIRE(Reason == (Calls? CALLBACK_CHUNK_FINISHED : CALLBACK_STREAM_SWITCH));
			Last = Transferred;
			++Calls;
			return PROGRESS_CONTINUE;
		};
		REQUIRE(os::fs::copy_file(Source, Dir / L"progress"sv, Progress, 0));
		REQUIRE(Last == Data.size());
		REQUIRE(Calls > 2u);
	}

	for (const auto Result: { PROGRESS_CANCEL, PROGRESS_STOP, PROGRESS_QUIET })
	{
		size_t Calls = 0;
		const auto Progress = [&](uint64_t, uint64_t const Transferred, uint64_t, uint64_t, DWORD, DWORD) -> DWORD
		{
			++Calls;
			return Transferred? Result : PROGRESS_CONTINUE;
		};

		const auto Name = Dir / L"interrupted"sv;
		REQUIRE(os::fs::copy_file(Source, Name, Progress, 0) == (Result == PROGRESS_QUIET));
		if (Result != PROGRESS_QUIET)
			REQUIRE(errno == ECANCELED);

		REQUIRE(Calls == 2u);
		REQUIRE(os::fs::exists(Name) == (Result != PROGRESS_CANCEL));
		REQUIRE(os::fs::delete_file(Name));
	}

	// Errors
	REQUIRE(!os::fs::copy_file(Dir / L"missing"sv, Dir / L"new"sv, nullptr, 0));
	REQUIRE(errno == ENOENT);
	REQUIRE(!os::fs::copy_file(Dir.path(), Dir / L"new"sv, nullptr, 0));
	REQUIRE(errno == EISDIR);
	REQUIRE(!os::fs::copy_file(Source, Dir.path(), nullptr, 0));
	REQUIRE(mkfifo(Dir.native("fifo").c_str(), 0600) == 0);
	REQUIRE(!os::fs::copy_file(Dir / L"fifo"sv, Dir / L"new"sv, nullptr, 0));
	REQUIRE(errno == ENOTSUP);
	REQUIRE(!os::fs::copy_file(Source, Dir / L"new"sv, nullptr, 1));
	REQUIRE(errno == ENOTSUP);
	REQUIRE(!os::fs::exists(Dir / L"new"sv));
}

TEST_CASE("fs.posix.copy_disposition")
{
	using enum os::fs::copy_disposition;
	temp_directory const Dir;
	const auto From = Dir / L"ż:src"sv, To = Dir / L"dst"sv;
	REQUIRE(::create(From, "source"sv));
	const auto Large = Dir / L"prefix"sv;
	const std::string Prefix(1024 * 1024 + 1, 'p');
	REQUIRE(::create(Large, Prefix));
	for (const DWORD StopAt: { CALLBACK_STREAM_SWITCH, CALLBACK_CHUNK_FINISHED })
	{
		const auto Stop = [=](uint64_t, uint64_t, uint64_t, uint64_t, DWORD, DWORD const Reason){ return Reason == StopAt? PROGRESS_STOP : PROGRESS_CONTINUE; };
		REQUIRE_FALSE(os::fs::copy_file(From, Large, Stop, append));
		REQUIRE(errno == ECANCELED);
		REQUIRE(contents(Large) == Prefix);
	}
	REQUIRE(!mkfifo(Dir.native("fifo").c_str(), 0600));
	REQUIRE_FALSE(os::fs::copy_file(From, Dir / L"fifo"sv, nullptr, replace));
	REQUIRE_FALSE(os::fs::copy_file(Dir / L"fifo"sv, To, nullptr, create));

	REQUIRE(os::fs::copy_file(From, To, nullptr, create));
	REQUIRE_FALSE(os::fs::copy_file(From, To, nullptr, create));
	REQUIRE(errno == EEXIST);
	REQUIRE(os::fs::copy_file(From, To, nullptr, append));
	REQUIRE(contents(To) == "sourcesource"sv);

	for (const auto Mode: { replace, append })
	{
		const auto Cancel = [](uint64_t, uint64_t const Copied, uint64_t, uint64_t, DWORD, DWORD){ return Copied? PROGRESS_CANCEL : PROGRESS_CONTINUE; };
		REQUIRE_FALSE(os::fs::copy_file(From, To, Cancel, Mode));
		REQUIRE(errno == ECANCELED);
		REQUIRE(contents(To) == "sourcesource"sv);
		REQUIRE_FALSE(os::fs::copy_file(From, From, nullptr, Mode));
		REQUIRE_FALSE(os::fs::copy_file(From, Dir / L"missing"sv, nullptr, Mode));
	}

	REQUIRE(!symlink("dst", Dir.native("link").c_str()));
	for (const auto Mode: { create, replace, append })
		REQUIRE_FALSE(os::fs::copy_file(From, Dir / L"link"sv, nullptr, Mode));
	REQUIRE(contents(To) == "sourcesource"sv);

	REQUIRE(os::fs::copy_file(From, To, nullptr, replace));
	REQUIRE(contents(To) == "source"sv);

	REQUIRE(!chmod(Dir.native("dst").c_str(), 0444));
	for (const auto Mode: { replace, append })
		REQUIRE_FALSE(os::fs::copy_file(From, To, nullptr, Mode));
	REQUIRE(contents(To) == "source"sv);
	REQUIRE(!chmod(Dir.native("dst").c_str(), 0600));

	const auto Change = [&](uint64_t, uint64_t const Copied, uint64_t, uint64_t, DWORD, DWORD)
	{
		if (Copied)
			REQUIRE(!truncate(Dir.native("dst").c_str(), 3));
		return PROGRESS_CONTINUE;
	};
	REQUIRE_FALSE(os::fs::copy_file(From, To, Change, append));
	REQUIRE(errno == EBUSY);
	REQUIRE(contents(To) == "sou"sv);
	REQUIRE(contents(From) == "source"sv);
}

TEST_CASE("fs.posix.write_all")
{
	std::string Result;
	size_t Calls = 0;

	REQUIRE(os::fs::write_all(-1, "12345"sv, [&](int, const char* const Data, size_t const Size) -> ssize_t
	{
		if (!Calls++)
		{
			errno = EINTR;
			return -1;
		}

		const auto Written = std::min(Size, size_t{ 2 });
		Result.append(Data, Written);
		return Written;
	}));
	REQUIRE(Result == "12345"sv);
	REQUIRE(Calls == 4u);

	Calls = 0;
	errno = 0;
	REQUIRE(!os::fs::write_all(-1, "12345"sv, [&](int, const char*, size_t) -> ssize_t { ++Calls; return 0; }));
	REQUIRE(errno == EIO);
	REQUIRE(Calls == 1u);
}

TEST_CASE("fs.posix.copy_file.data_safety")
{
	const std::string Data(2400000, 'n');

	struct test_exception {};

	enum class action { cancel, except, write_error };
	enum class target { file, symlink, hardlink, none };

	for (const auto Action: { action::cancel, action::except, action::write_error })
	for (const auto Target: { target::file, target::symlink, target::hardlink, target::none })
	for (const auto AfterFirstChunk: { false, true })
	{
		CAPTURE(static_cast<int>(Action), static_cast<int>(Target), AfterFirstChunk);

		temp_directory const Dir;
		REQUIRE(create(Dir / L"source"sv, Data));

		struct stat Before{};
		if (Target != target::none)
		{
			REQUIRE(create(Dir / L"file"sv, "previous"sv));
			REQUIRE(chmod(Dir.native("file").c_str(), 0640) == 0);
			REQUIRE(link(Dir.native("file").c_str(), Dir.native("hardlink").c_str()) == 0);
			REQUIRE(mkdir(Dir.native("sub").c_str(), 0700) == 0);
			REQUIRE(symlink("../file", Dir.native("sub/symlink").c_str()) == 0);
			REQUIRE(stat(Dir.native("file").c_str(), &Before) == 0);
		}

		const auto NamesBefore = names(Dir / L"*"sv);

		const auto Progress = [&](uint64_t, uint64_t const Transferred, uint64_t, uint64_t, DWORD, DWORD) -> DWORD
		{
			if (Action == action::write_error || (AfterFirstChunk && !Transferred))
				return PROGRESS_CONTINUE;

			if (Action == action::except)
				throw test_exception{};

			return PROGRESS_CANCEL;
		};

		const auto Name = Dir / (Target == target::symlink? L"sub/symlink"sv : Target == target::hardlink? L"hardlink"sv : L"file"sv);

		auto Result = false;
		auto Thrown = false;
		auto Error = 0;

		{
			rlimit OldLimit;
			REQUIRE(getrlimit(RLIMIT_FSIZE, &OldLimit) == 0);
			const auto OldHandler = signal(SIGXFSZ, SIG_IGN);

			SCOPE_EXIT
			{
				setrlimit(RLIMIT_FSIZE, &OldLimit);
				signal(SIGXFSZ, OldHandler);
			};

			if (Action == action::write_error)
			{
				auto Limit = OldLimit;
				Limit.rlim_cur = AfterFirstChunk? 1500000 : 0;
				REQUIRE(setrlimit(RLIMIT_FSIZE, &Limit) == 0);
			}

			try
			{
				Result = os::fs::copy_file(Dir / L"source"sv, Name, Progress, 0);
				Error = errno;
			}
			catch (test_exception const&)
			{
				Thrown = true;
			}
		}

		REQUIRE(!Result);
		REQUIRE(Thrown == (Action == action::except));
		if (!Thrown)
			REQUIRE(Error == (Action == action::cancel? ECANCELED : EFBIG));

		// Neither the temporary file nor the incomplete copy
		REQUIRE(names(Dir / L"*"sv) == NamesBefore);

		if (Target == target::none)
			continue;

		REQUIRE(names(Dir / L"sub/*"sv) == std::set<string>{ L"symlink"s });

		for (const auto& i: { "file"sv, "hardlink"sv, "sub/symlink"sv })
		{
			struct stat After;
			REQUIRE(stat(Dir.native(i).c_str(), &After) == 0);
			REQUIRE(After.st_ino == Before.st_ino);
			REQUIRE(After.st_mode == Before.st_mode);
			REQUIRE(After.st_mtim.tv_sec == Before.st_mtim.tv_sec);
			REQUIRE(After.st_mtim.tv_nsec == Before.st_mtim.tv_nsec);
		}

		REQUIRE(contents(Dir / L"file"sv) == "previous"sv);

		struct stat Link;
		REQUIRE(lstat(Dir.native("sub/symlink").c_str(), &Link) == 0);
		REQUIRE(S_ISLNK(Link.st_mode));
	}
}

TEST_CASE("fs.posix.copy_file.replace")
{
	const std::string Data(2400000, 'n');

	for (const auto Stop: { false, true })
	{
		temp_directory const Dir;
		REQUIRE(create(Dir / L"source"sv, Data));
		REQUIRE(create(Dir / L"file"sv, "previous"sv));
		REQUIRE(chmod(Dir.native("file").c_str(), 0640) == 0);
		REQUIRE(link(Dir.native("file").c_str(), Dir.native("hardlink").c_str()) == 0);
		REQUIRE(mkdir(Dir.native("sub").c_str(), 0700) == 0);
		REQUIRE(symlink("../file", Dir.native("sub/symlink").c_str()) == 0);

#ifdef __APPLE__
		const auto HasAttributes = setxattr(Dir.native("file").c_str(), "user.far", "42", 2, 0, 0) == 0;
#else
		const auto HasAttributes = setxattr(Dir.native("file").c_str(), "user.far", "42", 2, 0) == 0;
#endif
		if (!HasAttributes)
			REQUIRE(errno == ENOTSUP);

		const auto NamesBefore = names(Dir / L"*"sv);

		const auto Progress = [&](uint64_t, uint64_t const Transferred, uint64_t, uint64_t, DWORD, DWORD) -> DWORD
		{
			return Stop && Transferred? PROGRESS_STOP : PROGRESS_CONTINUE;
		};

		REQUIRE(os::fs::copy_file(Dir / L"source"sv, Dir / L"sub/symlink"sv, Progress, 0) == !Stop);
		if (Stop)
			REQUIRE(errno == ECANCELED);

		const auto Result = contents(Dir / L"file"sv);
		REQUIRE(!Result.empty());
		REQUIRE((Result.size() < Data.size()) == Stop);
		REQUIRE(Data.starts_with(Result));

		struct stat Status;
		REQUIRE(lstat(Dir.native("sub/symlink").c_str(), &Status) == 0);
		REQUIRE(S_ISLNK(Status.st_mode));
		REQUIRE(stat(Dir.native("file").c_str(), &Status) == 0);
		REQUIRE((Status.st_mode & 07777) == 0640);

		if (HasAttributes)
		{
			char Value[2];
#ifdef __APPLE__
			REQUIRE(getxattr(Dir.native("file").c_str(), "user.far", Value, std::size(Value), 0, 0) == 2);
#else
			REQUIRE(getxattr(Dir.native("file").c_str(), "user.far", Value, std::size(Value)) == 2);
#endif
			REQUIRE(std::string_view(Value, std::size(Value)) == "42"sv);
		}

		// The file is replaced, not rewritten
		REQUIRE(contents(Dir / L"hardlink"sv) == "previous"sv);

		REQUIRE(names(Dir / L"*"sv) == NamesBefore);
		REQUIRE(names(Dir / L"sub/*"sv) == std::set<string>{ L"symlink"s });
	}

	temp_directory const Dir;
	REQUIRE(create(Dir / L"source"sv, Data));

	// Being able to replace a file does not mean being allowed to change it
	if (geteuid() != 0)
	{
		REQUIRE(create(Dir / L"readonly"sv, "previous"sv));
		REQUIRE(chmod(Dir.native("readonly").c_str(), 0400) == 0);
		REQUIRE(!os::fs::copy_file(Dir / L"source"sv, Dir / L"readonly"sv, nullptr, 0));
		REQUIRE(errno == EACCES);
		REQUIRE(contents(Dir / L"readonly"sv) == "previous"sv);
	}

	REQUIRE(symlink("missing", Dir.native("broken").c_str()) == 0);
	REQUIRE(!os::fs::copy_file(Dir / L"source"sv, Dir / L"broken"sv, nullptr, 0));
	REQUIRE(!os::fs::copy_file(Dir / L"source"sv, Dir / L"missing/"sv, nullptr, 0));
	REQUIRE(!os::fs::exists(Dir / L"missing"sv));
}

TEST_CASE("fs.posix.copy_file.interference")
{
	const std::string Data(2400000, 'n');

	// The progress routine moves the destination away and optionally puts something else there
	for (const auto Existing: { false, true })
	for (const auto Occupy: { false, true })
	for (const auto Result: { PROGRESS_CONTINUE, PROGRESS_CANCEL, PROGRESS_STOP })
	{
		CAPTURE(Existing, Occupy, Result);

		temp_directory const Dir;
		REQUIRE(create(Dir / L"source"sv, Data));
		if (Existing)
			REQUIRE(create(Dir / L"file"sv, "previous"sv));

		auto Done = false;
		const auto Progress = [&](uint64_t, uint64_t const Transferred, uint64_t, uint64_t, DWORD, DWORD) -> DWORD
		{
			if (!Transferred)
				return PROGRESS_CONTINUE;

			if (!std::exchange(Done, true))
			{
				REQUIRE(rename(Dir.native("file").c_str(), Dir.native("moved").c_str()) == 0);
				if (Occupy)
					REQUIRE(create(Dir / L"file"sv, "other"sv));
			}

			return Result;
		};

		REQUIRE(!os::fs::copy_file(Dir / L"source"sv, Dir / L"file"sv, Progress, 0));
		REQUIRE(errno == (Result == PROGRESS_CANCEL? ECANCELED : EBUSY));

		std::set<string> Expected{ L"source"s, L"moved"s };
		if (Occupy)
			Expected.emplace(L"file"s);

		REQUIRE(names(Dir / L"*"sv) == Expected);

		if (Occupy)
			REQUIRE(contents(Dir / L"file"sv) == "other"sv);

		if (Existing)
			REQUIRE(contents(Dir / L"moved"sv) == "previous"sv);
	}
}

TEST_CASE("fs.posix.attributes")
{
	temp_directory const Dir;

	const auto File = Dir / L"file"sv, Hidden = Dir / L".hidden"sv, SubDir = Dir / L"dir"sv, Missing = Dir / L"missing"sv, Fifo = Dir / L"fifo"sv;

	REQUIRE(create(File, "12345"sv));
	REQUIRE(create(Hidden));
	REQUIRE(os::fs::create_directory(SubDir));
	REQUIRE(mkfifo(Dir.native("fifo").c_str(), 0600) == 0);

	REQUIRE(os::fs::get_file_attributes(File) == FILE_ATTRIBUTE_NORMAL);
	REQUIRE(os::fs::get_file_attributes(Hidden) == FILE_ATTRIBUTE_HIDDEN);
	REQUIRE(os::fs::get_file_attributes(SubDir) == FILE_ATTRIBUTE_DIRECTORY);
	REQUIRE(os::fs::get_file_attributes(Fifo) == FILE_ATTRIBUTE_DEVICE);
	REQUIRE(os::fs::get_file_attributes(Missing) == INVALID_FILE_ATTRIBUTES);
	REQUIRE(os::fs::get_file_attributes(L"/"sv) != INVALID_FILE_ATTRIBUTES);

	REQUIRE(os::fs::exists(File));
	REQUIRE(os::fs::is_file(File));
	REQUIRE(!os::fs::is_directory(File));
	REQUIRE(os::fs::is_directory(SubDir));
	REQUIRE(!os::fs::is_file(SubDir));
	REQUIRE(!os::fs::exists(Missing));

	REQUIRE(os::fs::set_file_attributes(File, FILE_ATTRIBUTE_READONLY));
	REQUIRE(os::fs::get_file_attributes(File) == FILE_ATTRIBUTE_READONLY);

	struct stat Status;
	REQUIRE(stat(Dir.native("file").c_str(), &Status) == 0);
	REQUIRE(!(Status.st_mode & 0222));

	// Unsupported attributes are not silently ignored
	REQUIRE(!os::fs::set_file_attributes(File, FILE_ATTRIBUTE_SYSTEM));
	REQUIRE(errno == ENOTSUP);
#ifdef __APPLE__
	REQUIRE(os::fs::set_file_attributes(File, FILE_ATTRIBUTE_HIDDEN));
	REQUIRE(os::fs::get_file_attributes(File) == FILE_ATTRIBUTE_HIDDEN);
#else
	REQUIRE(!os::fs::set_file_attributes(File, FILE_ATTRIBUTE_HIDDEN));
	REQUIRE(os::fs::get_file_attributes(File) == FILE_ATTRIBUTE_READONLY);
#endif

	REQUIRE(os::fs::set_file_attributes(File, FILE_ATTRIBUTE_NORMAL));
	REQUIRE(os::fs::get_file_attributes(File) == FILE_ATTRIBUTE_NORMAL);
	REQUIRE(os::fs::set_file_attributes(Hidden, FILE_ATTRIBUTE_NORMAL));
	REQUIRE(!os::fs::set_file_attributes(Missing, FILE_ATTRIBUTE_NORMAL));

	os::fs::find_data Data;
	REQUIRE(os::fs::get_find_data(File, Data));
	REQUIRE((Data.FileName == L"file"sv));
	REQUIRE(Data.FileSize == 5);
	REQUIRE(Data.FileId == Status.st_ino);
	REQUIRE(Data.Attributes == FILE_ATTRIBUTE_NORMAL);
	REQUIRE(!Data.ReparseTag);
	REQUIRE(!Data.HasAlternateFileName());

	REQUIRE(!os::fs::get_find_data(Missing, Data));
	REQUIRE(Data.Attributes == INVALID_FILE_ATTRIBUTES);
}

TEST_CASE("fs.posix.links")
{
	temp_directory const Dir;

	const auto File = Dir / L"file"sv, SubDir = Dir / L"dir"sv, FileLink = Dir / L"file_link"sv, DirLink = Dir / L"dir_link"sv, Dangling = Dir / L"dangling"sv, Hard = Dir / L"hard"sv;

	REQUIRE(create(File, "12345"sv));
	REQUIRE(os::fs::create_directory(SubDir));
	REQUIRE(create(SubDir + L"/inner"sv));

	REQUIRE(os::fs::CreateSymbolicLink(FileLink, L"file"sv, 0));
	REQUIRE(os::fs::CreateSymbolicLink(DirLink, SubDir, SYMBOLIC_LINK_FLAG_DIRECTORY));
	REQUIRE(os::fs::CreateSymbolicLink(Dangling, L"nowhere"sv, 0));
	REQUIRE(!os::fs::CreateSymbolicLink(Dangling, L"nowhere"sv, 0));
	REQUIRE(errno == EEXIST);

	string Target;
	REQUIRE(os::fs::read_link(Dir.native("file_link").c_str(), Target));
	REQUIRE((Target == L"file"sv));

	REQUIRE(os::fs::get_file_attributes(FileLink) == FILE_ATTRIBUTE_REPARSE_POINT);
	REQUIRE(os::fs::get_file_attributes(DirLink) == (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY));
	REQUIRE(os::fs::get_file_attributes(Dangling) == FILE_ATTRIBUTE_REPARSE_POINT);

	os::fs::find_data Data;
	REQUIRE(os::fs::get_find_data(DirLink, Data));
	REQUIRE(Data.ReparseTag == IO_REPARSE_TAG_SYMLINK);
	REQUIRE(os::fs::is_directory_symbolic_link(Data));
	REQUIRE(os::fs::get_find_data(FileLink, Data));
	REQUIRE(Data.ReparseTag == IO_REPARSE_TAG_SYMLINK);
	REQUIRE(!os::fs::is_directory_symbolic_link(Data));

	// Through the link
	unsigned long long Size;
	REQUIRE(os::fs::file(FileLink, GENERIC_READ, os::fs::file_share_all, nullptr, OPEN_EXISTING).GetSize(Size));
	REQUIRE(Size == 5);
	REQUIRE(names(DirLink + L"/*"sv) == std::set{ L"inner"s });

	REQUIRE(os::fs::create_hard_link(Hard, File, nullptr));
	os::fs::find_data HardData;
	REQUIRE(os::fs::get_find_data(File, Data));
	REQUIRE(os::fs::get_find_data(Hard, HardData));
	REQUIRE(Data.FileId == HardData.FileId);

	// The link, not the target
	REQUIRE(os::fs::remove_directory(DirLink));
	REQUIRE(!os::fs::exists(DirLink));
	REQUIRE(os::fs::is_file(SubDir + L"/inner"sv));
	REQUIRE(os::fs::delete_file(FileLink));
	REQUIRE(os::fs::is_file(File));
	REQUIRE(!os::fs::remove_directory(File));
	REQUIRE(os::fs::is_file(File));
}

TEST_CASE("fs.posix.enum")
{
	temp_directory const Dir;

	REQUIRE(!os::fs::is_not_empty_directory(Dir.path()));
	REQUIRE(names(Dir / L"*"sv).empty());

	for (const auto& i: { L"a.txt"sv, L"b.txt"sv, L"c"sv, L".d"sv, L"[e]"sv })
		REQUIRE(create(Dir / i));

	REQUIRE(os::fs::create_directory(Dir / L"sub"sv));

	REQUIRE(os::fs::is_not_empty_directory(Dir.path()));
	REQUIRE(names(Dir / L"*"sv) == std::set{ L"a.txt"s, L"b.txt"s, L"c"s, L".d"s, L"[e]"s, L"sub"s });
	REQUIRE(names(Dir / L"*.txt"sv) == std::set{ L"a.txt"s, L"b.txt"s });
	REQUIRE(names(Dir / L"?"sv) == std::set{ L"c"s });
	REQUIRE(names(Dir / L"[*"sv) == std::set{ L"[e]"s });
	REQUIRE(names(Dir / L"c"sv) == std::set{ L"c"s });
	REQUIRE(names(Dir / L"C"sv).empty());
	REQUIRE(names(Dir / L"missing/*"sv).empty());

	// The only way to tell the end from an error, FileList uses it
	const auto enum_error = [](string_view const Object)
	{
		errno = EINVAL;
		for ([[maybe_unused]] const auto& i: os::fs::enum_files(Object))
			errno = EINVAL;
		return errno;
	};
	REQUIRE(enum_error(Dir / L"*"sv) == 0);
	REQUIRE(enum_error(Dir / L"sub/*"sv) == 0);
	REQUIRE(enum_error(Dir / L"missing/*"sv) == ENOENT);
	REQUIRE(enum_error(Dir / L"c/*"sv) == ENOTDIR);

	// Wildcards in names are valid
	REQUIRE(create(Dir / L"?"sv));
	os::fs::find_data Data;
	REQUIRE(os::fs::get_find_data(Dir / L"?"sv, Data));
	REQUIRE((Data.FileName == L"?"sv));
	REQUIRE(os::fs::get_find_data(Dir / L"a*"sv, Data));
	REQUIRE((Data.FileName == L"a.txt"sv));

	// Can be restarted
	const auto Files = os::fs::enum_files(Dir / L"*.txt"sv);
	REQUIRE(std::distance(Files.begin(), Files.end()) == 2);
	REQUIRE(std::distance(Files.begin(), Files.end()) == 2);
}

TEST_CASE("fs.posix.create_file")
{
	temp_directory const Dir;
	const auto Name = Dir / L"file"sv;
	REQUIRE_FALSE(os::fs::create_file(Name, GENERIC_READ, 0, nullptr, OPEN_EXISTING));
	REQUIRE(errno == ENOENT);

	auto File = os::fs::create_file(Name, GENERIC_WRITE, 0, nullptr, CREATE_NEW);
	REQUIRE(File);
	const auto Descriptor = os::terminal::to_descriptor(File.native_handle());
	REQUIRE(write(Descriptor, "x", 1) == 1);
	REQUIRE_FALSE(os::fs::create_file(Name, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr, true));
	REQUIRE(errno == ENOTSUP);
	REQUIRE(lseek(Descriptor, 0, SEEK_END) == 1);
	REQUIRE_FALSE(os::fs::create_file(Name, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, File.native_handle()));
	REQUIRE(errno == ENOTSUP);
	File.close();
	REQUIRE(fcntl(Descriptor, F_GETFD) == -1);
	REQUIRE(errno == EBADF);
}

TEST_CASE("fs.posix.file")
{
	temp_directory const Dir;
	const auto Name = Dir / L"file"sv;

	{
		os::fs::file File;
		REQUIRE(!File);
		REQUIRE(!File.Open(Name, GENERIC_READ, os::fs::file_share_all, nullptr, OPEN_EXISTING));
		REQUIRE(errno == ENOENT);
		REQUIRE(File.Open(Name, GENERIC_READ | GENERIC_WRITE, os::fs::file_share_all, nullptr, CREATE_NEW));
		REQUIRE((File.GetName() == Name));
		REQUIRE(File.Write("0123456789", 10));
		REQUIRE(File.GetPointer() == 10);
		REQUIRE(File.Eof());

		REQUIRE(File.SetPointer(-6, nullptr, FILE_END));
		char Buffer[16];
		size_t Read;
		REQUIRE(File.Read(Buffer, 3, Read));
		REQUIRE(std::string_view(Buffer, Read) == "456"sv);
		REQUIRE(File.GetPointer() == 7);
		REQUIRE(!File.Eof());

		REQUIRE(File.SetPointer(2, nullptr, FILE_BEGIN));
		REQUIRE(File.Write("XY", 2));
		REQUIRE(File.SetPointer(1, nullptr, FILE_CURRENT));
		REQUIRE(File.SetEnd());

		unsigned long long Size;
		REQUIRE(File.GetSize(Size));
		REQUIRE(Size == 5);

		REQUIRE(File.SetPointer(0, nullptr, FILE_BEGIN));
		REQUIRE(File.Read(Buffer, sizeof(Buffer), Read));
		REQUIRE(std::string_view(Buffer, Read) == "01XY4"sv);
		REQUIRE(File.Read(Buffer, sizeof(Buffer), Read));
		REQUIRE(!Read);
		REQUIRE(File.FlushBuffers());

		string FinalPath;
		REQUIRE(File.GetFinalPathName(FinalPath));
		REQUIRE(FinalPath.ends_with(L"/file"sv));
		REQUIRE(os::fs::delete_file(Name));
		REQUIRE(!File.GetFinalPathName(FinalPath));

		auto Moved = std::move(File);
		REQUIRE(!File);
		REQUIRE(Moved);
		Moved.Close();
		REQUIRE(!Moved);
	}

	const auto open = [&](DWORD const Access, DWORD const Mode, DWORD const Flags = 0)
	{
		return os::fs::file(Name, Access, os::fs::file_share_all, nullptr, Mode, Flags);
	};

	const auto size = [&]
	{
		os::fs::find_data Data;
		REQUIRE(os::fs::get_find_data(Name, Data));
		return Data.FileSize;
	};

	REQUIRE(!open(GENERIC_WRITE, TRUNCATE_EXISTING));
	REQUIRE(open(GENERIC_WRITE, OPEN_ALWAYS).Write("123", 3));
	REQUIRE(size() == 3);
	REQUIRE(!open(GENERIC_WRITE, CREATE_NEW));
	REQUIRE(errno == EEXIST);
	REQUIRE(open(FILE_APPEND_DATA, OPEN_EXISTING).Write("45", 2));
	REQUIRE(size() == 5);
	REQUIRE(!open(GENERIC_READ, OPEN_EXISTING).Write("1", 1));
	REQUIRE(open(GENERIC_WRITE, CREATE_ALWAYS));
	REQUIRE(size() == 0);

	// Unsupported parameters are not silently ignored
	REQUIRE(!open(GENERIC_READ, 42));
	REQUIRE(errno == EINVAL);
	REQUIRE(!open(GENERIC_READ, OPEN_EXISTING, FILE_FLAG_DELETE_ON_CLOSE));
	REQUIRE(errno == ENOTSUP);
	REQUIRE(!open(GENERIC_READ | GENERIC_EXECUTE, OPEN_EXISTING));
	REQUIRE(errno == ENOTSUP);

	// 0 is a valid descriptor and must not be confused with an invalid handle
	const auto Stdin = fcntl(STDIN_FILENO, F_DUPFD_CLOEXEC, 3);
	::close(STDIN_FILENO);
	bool IsZeroUsed, IsZeroValid;
	{
		// Closes 0, so must be gone before the original one is back
		const auto Zero = open(GENERIC_READ, OPEN_EXISTING);
		IsZeroUsed = fcntl(STDIN_FILENO, F_GETFD) != -1;
		IsZeroValid = Zero.operator bool();
	}
	if (Stdin >= 0)
	{
		dup2(Stdin, STDIN_FILENO);
		::close(Stdin);
	}
	REQUIRE(IsZeroUsed);
	REQUIRE(IsZeroValid);
}

TEST_CASE("fs.posix.file.data_safety")
{
	temp_directory const Dir;
	const auto Name = Dir / L"file"sv;
	REQUIRE(create(Name, "abcdef"sv));

	// Not os::fs, so that a broken implementation cannot hide the damage
	const auto content = [&]
	{
		const auto Descriptor = ::open(Dir.native("file").c_str(), O_RDONLY | O_CLOEXEC);
		REQUIRE(Descriptor >= 0);
		char Buffer[64];
		const auto Size = ::read(Descriptor, Buffer, sizeof(Buffer));
		::close(Descriptor);
		REQUIRE(Size >= 0);
		return std::string(Buffer, Size);
	};

	const auto open = [&](DWORD const Access, DWORD const Mode)
	{
		return os::fs::file(Name, Access, os::fs::file_share_all, nullptr, Mode);
	};

	constexpr auto Max = std::numeric_limits<long long>::max();
	constexpr auto Min = std::numeric_limits<long long>::min();

	SECTION("invalid seeks")
	{
		static const struct
		{
			long long Distance;
			DWORD Method;
			int Error;
		}
		Tests[]
		{
			{ -1,  FILE_BEGIN,   EINVAL },
			{ Min, FILE_BEGIN,   EINVAL },
			{ -4,  FILE_CURRENT, EINVAL },
			{ Min, FILE_CURRENT, EINVAL },
			{ Max, FILE_CURRENT, EOVERFLOW },
			{ -7,  FILE_END,     EINVAL },
			{ Min, FILE_END,     EINVAL },
			{ Max, FILE_END,     EOVERFLOW },
			{ 0,   3,            EINVAL },
			{ 0,   0xFFFFFFFF,   EINVAL },
		};

		for (const auto& i: Tests)
		{
			CAPTURE(i.Distance, i.Method);

			auto File = open(GENERIC_READ | GENERIC_WRITE, OPEN_EXISTING);
			REQUIRE(File);
			REQUIRE(File.SetPointer(3, nullptr, FILE_BEGIN));

			unsigned long long NewPointer = 42;
			errno = 0;
			REQUIRE(!File.SetPointer(i.Distance, &NewPointer, i.Method));
			REQUIRE(errno == i.Error);
			REQUIRE(NewPointer == 42);
			REQUIRE(File.GetPointer() == 3);

			// The result of SetPointer could be ignored
			errno = 0;
			REQUIRE(!File.Write("Z", 1));
			REQUIRE(errno == i.Error);

			char Char;
			size_t Read = 42;
			REQUIRE(!File.Read(&Char, 1, Read));
			REQUIRE(!Read);
			REQUIRE(!File.SetEnd());
			REQUIRE(!File.SetPointer(0, nullptr, FILE_CURRENT));
			REQUIRE(!File.Write("Z", 1));
			REQUIRE(content() == "abcdef"sv);

			// The state survives a move
			auto Moved = std::move(File);
			REQUIRE(!Moved.Write("Z", 1));
			REQUIRE(content() == "abcdef"sv);

			// An absolute position fixes it
			REQUIRE(Moved.SetPointer(1, &NewPointer, FILE_BEGIN));
			REQUIRE(NewPointer == 1);
			REQUIRE(Moved.Read(&Char, 1, Read));
			REQUIRE(Read == 1);
			REQUIRE(Char == 'b');
			REQUIRE(Moved.GetPointer() == 2);
		}
	}

	SECTION("unseekable objects")
	{
		// The size is not available
		const os::fs::file Directory(Dir.path(), GENERIC_READ, os::fs::file_share_all, nullptr, OPEN_EXISTING);
		REQUIRE(Directory);
		REQUIRE(!Directory.SetPointer(0, nullptr, FILE_END));
		REQUIRE(errno == EISDIR);

		REQUIRE(mkfifo(Dir.native("fifo").c_str(), 0600) == 0);
		const os::fs::file Fifo(Dir / L"fifo"sv, GENERIC_READ | GENERIC_WRITE, os::fs::file_share_all, nullptr, OPEN_EXISTING);
		REQUIRE(Fifo);
		REQUIRE(Fifo.Write("12", 2));
		char Char;
		size_t Read;
		REQUIRE(Fifo.Read(&Char, 1, Read));
		REQUIRE(Char == '1');
		REQUIRE(!Fifo.SetPointer(0, nullptr, FILE_BEGIN));
		REQUIRE(errno == ESPIPE);
		REQUIRE(!Fifo.Read(&Char, 1, Read));
		REQUIRE(!Fifo.SetPointer(0, nullptr, FILE_END));
	}

	SECTION("closed")
	{
		auto File = open(GENERIC_READ | GENERIC_WRITE, OPEN_EXISTING);
		File.Close();
		char Char;
		size_t Read;
		REQUIRE(!File.SetPointer(0, nullptr, FILE_BEGIN));
		REQUIRE(errno == EBADF);
		REQUIRE(!File.Read(&Char, 1, Read));
		REQUIRE(!File.Write("Z", 1));
		REQUIRE(!File.Write("", 0));
		REQUIRE(!File.SetEnd());

		// The error belongs to the previous file
		REQUIRE(File.Open(Name, GENERIC_READ, os::fs::file_share_all, nullptr, OPEN_EXISTING));
		REQUIRE(File.Read(&Char, 1, Read));
		REQUIRE(Char == 'a');
	}

	SECTION("truncation requires write access")
	{
		for (const auto Mode: { TRUNCATE_EXISTING, CREATE_ALWAYS })
		{
			for (const DWORD Access: { DWORD{}, DWORD{ GENERIC_READ }, DWORD{ FILE_READ_DATA }, DWORD{ FILE_READ_ATTRIBUTES }, DWORD{ FILE_WRITE_ATTRIBUTES }, DWORD{ FILE_APPEND_DATA }, DWORD{ GENERIC_READ | FILE_APPEND_DATA } })
			{
				CAPTURE(Mode, Access);
				REQUIRE(!open(Access, Mode));
				REQUIRE(errno == EACCES);
				REQUIRE(content() == "abcdef"sv);
			}
		}

		REQUIRE(!os::fs::file(Dir / L"new"sv, GENERIC_READ, os::fs::file_share_all, nullptr, CREATE_ALWAYS));
		REQUIRE(!os::fs::exists(Dir / L"new"sv));

		REQUIRE(open(GENERIC_WRITE, TRUNCATE_EXISTING));
		REQUIRE(content().empty());
		REQUIRE(open(FILE_WRITE_DATA, CREATE_ALWAYS).Write("1", 1));
		REQUIRE(content() == "1"sv);
	}

	SECTION("access is not extended")
	{
		char Char;
		size_t Read;

		const auto verify_attributes_only = [&](const os::fs::file& File)
		{
			REQUIRE(File);
			REQUIRE(!File.Read(&Char, 1, Read));
			REQUIRE(!File.Write("Z", 1));
			os::chrono::time_point Time;
			REQUIRE(File.GetTime(nullptr, nullptr, &Time, nullptr));
		};

		verify_attributes_only(open(0, OPEN_EXISTING));
		verify_attributes_only(open(FILE_READ_ATTRIBUTES, OPEN_ALWAYS));
		verify_attributes_only(os::fs::file(Dir / L"new1"sv, 0, os::fs::file_share_all, nullptr, CREATE_NEW));
		verify_attributes_only(os::fs::file(Dir / L"new2"sv, 0, os::fs::file_share_all, nullptr, OPEN_ALWAYS));
		REQUIRE(os::fs::is_file(Dir / L"new1"sv));
		REQUIRE(os::fs::is_file(Dir / L"new2"sv));
		REQUIRE(!open(0, CREATE_NEW));
		REQUIRE(errno == EEXIST);

		auto ReadOnly = open(GENERIC_READ, OPEN_EXISTING);
		REQUIRE(!ReadOnly.Write("Z", 1));
		REQUIRE(!ReadOnly.SetEnd());
		REQUIRE(!open(GENERIC_WRITE, OPEN_EXISTING).Read(&Char, 1, Read));
		REQUIRE(content() == "abcdef"sv);
	}

	SECTION("append only")
	{
		auto File = open(FILE_APPEND_DATA | GENERIC_READ, OPEN_EXISTING);
		REQUIRE(File);

		// The position is 0 here
		REQUIRE(!File.SetEnd());
		REQUIRE(errno == EACCES);
		REQUIRE(content() == "abcdef"sv);

		REQUIRE(File.Write("gh", 2));
		REQUIRE(content() == "abcdefgh"sv);
		REQUIRE(File.GetPointer() == 8);

		REQUIRE(File.SetPointer(1, nullptr, FILE_BEGIN));
		char Char;
		size_t Read;
		REQUIRE(File.Read(&Char, 1, Read));
		REQUIRE(Char == 'b');
		REQUIRE(File.Write("i", 1));
		REQUIRE(content() == "abcdefghi"sv);
		REQUIRE(File.GetPointer() == 9);

		REQUIRE(!File.SetPointer(-1, nullptr, FILE_BEGIN));
		REQUIRE(!File.Write("Z", 1));
		REQUIRE(content() == "abcdefghi"sv);

		// With both rights it is an ordinary file
		auto Both = open(FILE_APPEND_DATA | FILE_WRITE_DATA, OPEN_EXISTING);
		REQUIRE(Both.Write("A", 1));
		REQUIRE(content() == "Abcdefghi"sv);
		REQUIRE(Both.GetPointer() == 1);
		REQUIRE(Both.SetEnd());
		REQUIRE(content() == "A"sv);
	}

	SECTION("zero length")
	{
		const auto File = open(GENERIC_READ | GENERIC_WRITE, OPEN_EXISTING);
		REQUIRE(File.Write("", 0));
		REQUIRE(!File.GetPointer());
		REQUIRE(content() == "abcdef"sv);
	}
}

TEST_CASE("fs.posix.time")
{
	using namespace os::chrono;

	temp_directory const Dir;
	const auto Name = Dir / L"file"sv;

	const auto Before = nt_clock::now();
	REQUIRE(create(Name));

	time_point Creation, Access, Write, Change;
	REQUIRE(os::fs::GetFileTimeSimple(Name, &Creation, &Access, &Write, &Change));
	// The resolution of the file system can be low, but not that low
	REQUIRE(Write + 5s > Before);
	REQUIRE(Write < Before + 1min);

	const auto
		NewAccess = nt_clock::from_time_t(1'000'000'000) + hectonanoseconds(1234567),
		NewWrite = nt_clock::from_time_t(-1) + hectonanoseconds(5'000'000); // Before 1970

	{
		// It should work without any access to the content
		const os::fs::file File(Name, FILE_WRITE_ATTRIBUTES, os::fs::file_share_all, nullptr, OPEN_EXISTING);
		REQUIRE(File);
		REQUIRE(File.SetTime({}, NewAccess, {}, {}));
		time_point SameWrite;
		REQUIRE(File.GetTime(nullptr, &Access, &SameWrite, nullptr));
		REQUIRE((Access == NewAccess));
		REQUIRE((SameWrite == Write));

		REQUIRE(File.SetTime({}, {}, NewWrite, {}));
		REQUIRE(!File.SetTime(NewAccess, {}, NewAccess, {}));
		REQUIRE(errno == ENOTSUP);
	}

	struct stat Status;
	REQUIRE(stat(Dir.native("file").c_str(), &Status) == 0);
	REQUIRE(Status.st_atim.tv_sec == 1'000'000'000);
	REQUIRE(Status.st_atim.tv_nsec == 123'456'700);
	REQUIRE(Status.st_mtim.tv_sec == -1);
	REQUIRE(Status.st_mtim.tv_nsec == 500'000'000);

	os::fs::find_data Data;
	REQUIRE(os::fs::get_find_data(Name, Data));
	REQUIRE((Data.LastWriteTime == NewWrite));

	// The link itself
	const auto Link = Dir / L"link"sv;
	REQUIRE(os::fs::CreateSymbolicLink(Link, L"file"sv, 0));
	REQUIRE(os::fs::file(Link, FILE_WRITE_ATTRIBUTES, os::fs::file_share_all, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT).SetTime({}, {}, NewAccess, {}));
	REQUIRE(os::fs::get_find_data(Link, Data));
	REQUIRE((Data.LastWriteTime == NewAccess));
	REQUIRE(os::fs::get_find_data(Name, Data));
	REQUIRE((Data.LastWriteTime == NewWrite));
}

TEST_CASE("fs.posix.move")
{
	temp_directory const Dir;
	const auto A = Dir / L"a"sv, B = Dir / L"b"sv, Sub = Dir / L"sub"sv;

	REQUIRE(create(A, "a"sv));
	REQUIRE(create(B, "bb"sv));
	REQUIRE(os::fs::create_directory(Sub));
	REQUIRE(!os::fs::create_directory(Sub));
	REQUIRE(errno == EEXIST);

	// Must not overwrite without an explicit request
	REQUIRE(!os::fs::move_file(A, B));
	REQUIRE(errno == EEXIST);
	REQUIRE(os::fs::is_file(A));

	REQUIRE(os::fs::move_file(A, B, MOVEFILE_REPLACE_EXISTING));
	REQUIRE(!os::fs::exists(A));
	os::fs::find_data Data;
	REQUIRE(os::fs::get_find_data(B, Data));
	REQUIRE(Data.FileSize == 1);

	REQUIRE(os::fs::move_file(B, Sub + L'/'));
	REQUIRE(os::fs::is_file(Sub + L"/b"sv));

	REQUIRE(!os::fs::remove_directory(Sub));
	REQUIRE(errno == ENOTEMPTY);
	REQUIRE(os::fs::delete_file(Sub + L"/b"sv));
	REQUIRE(os::fs::remove_directory(Sub));
	REQUIRE(!os::fs::exists(Sub));
}

TEST_CASE("fs.posix.trailing_slash")
{
	temp_directory const Dir;

	REQUIRE(create(Dir / L"plain"sv, "abcdef"sv));
	REQUIRE(create(Dir / L"other"sv, "other"sv));
	REQUIRE(::mkdir(Dir.native("dir").c_str(), 0700) == 0);
	REQUIRE(::mkdir(Dir.native("sub").c_str(), 0700) == 0);
	REQUIRE(create(Dir / L"dir/inner"sv, "inner"sv));
	REQUIRE(::symlink("plain", Dir.native("file_link").c_str()) == 0);
	REQUIRE(::symlink("dir", Dir.native("dir_link").c_str()) == 0);
	REQUIRE(::symlink("nowhere", Dir.native("dangling").c_str()) == 0);

	// All the checks below use the system directly, so that a broken implementation cannot hide the damage
	const auto status = [&](std::string_view const Name)
	{
		struct stat Status{};
		if (::lstat(Dir.native(Name).c_str(), &Status) != 0)
		{
			REQUIRE(errno == ENOENT);
			Status.st_mode = 0;
		}
		return Status;
	};

	const auto exists = [&](std::string_view const Name) { return status(Name).st_mode != 0; };

	const auto content = [&](std::string_view const Name)
	{
		const auto Descriptor = ::open(Dir.native(Name).c_str(), O_RDONLY | O_CLOEXEC);
		REQUIRE(Descriptor >= 0);
		char Buffer[64];
		const auto Size = ::read(Descriptor, Buffer, sizeof(Buffer));
		::close(Descriptor);
		REQUIRE(Size >= 0);
		return std::string(Buffer, Size);
	};

	static constexpr std::string_view Names[]{ "plain", "other", "dir", "sub", "file_link", "dir_link", "dangling", "dir/inner" };

	std::vector<struct stat> Before;
	for (const auto& i: Names)
		Before.emplace_back(status(i));

	const auto verify_intact = [&]
	{
		for (const auto& i: Names)
		{
			CAPTURE(i);
			const auto& Old = Before[&i - Names];
			const auto New = status(i);
			REQUIRE(New.st_ino == Old.st_ino);
			REQUIRE(New.st_mode == Old.st_mode);
			REQUIRE(New.st_nlink == Old.st_nlink);
			REQUIRE(New.st_size == Old.st_size);
		}

		REQUIRE(content("plain") == "abcdef"sv);
		REQUIRE(content("other") == "other"sv);
		REQUIRE(content("dir/inner") == "inner"sv);
		REQUIRE(!exists("new"));
		REQUIRE(!exists("nowhere"));
		REQUIRE(!exists("sub/plain"));
		REQUIRE(!exists("sub/file_link"));
		REQUIRE(!exists("sub/dir_link"));
		REQUIRE(!exists("sub/dangling"));
	};

	const auto try_open = [&](string const& Name)
	{
		for (const auto Mode: { CREATE_NEW, CREATE_ALWAYS, OPEN_EXISTING, OPEN_ALWAYS, TRUNCATE_EXISTING })
		{
			for (const DWORD Access: { DWORD{ GENERIC_WRITE }, DWORD{ GENERIC_READ | GENERIC_WRITE }, DWORD{ FILE_APPEND_DATA }, DWORD{ GENERIC_READ }, DWORD{ FILE_READ_ATTRIBUTES } })
			{
				for (const DWORD Flags: { DWORD{}, DWORD{ FILE_FLAG_OPEN_REPARSE_POINT } })
				{
					CAPTURE(Mode, Access, Flags);
					os::fs::file File;
					REQUIRE(!File.Open(Name, Access, os::fs::file_share_all, nullptr, Mode, Flags));
					verify_intact();
				}
			}
		}
	};

	SECTION("not a directory")
	{
		for (const auto& Name: { L"plain/"s, L"plain//"s, L"file_link/"s })
		{
			CAPTURE(os::fs::to_native(Name));
			const auto Path = Dir / Name;

			{
				os::fs::file File;
				REQUIRE(!File.Open(Path, GENERIC_WRITE, os::fs::file_share_all, nullptr, TRUNCATE_EXISTING));
				REQUIRE(errno == ENOTDIR);
				verify_intact();
			}

			try_open(Path);

			REQUIRE(!os::fs::delete_file(Path));
			REQUIRE(errno == ENOTDIR);
			verify_intact();

			REQUIRE(!os::fs::remove_directory(Path));
			REQUIRE(errno == ENOTDIR);
			verify_intact();

			for (const auto& To: { L"new"s, L"other"s, L"sub/"s })
			{
				for (const DWORD Flags: { 0, MOVEFILE_REPLACE_EXISTING })
				{
					REQUIRE(!os::fs::move_file(Path, Dir / To, Flags));
					verify_intact();
				}
			}

			// Not a directory to move into
			REQUIRE(!os::fs::move_file(Dir / L"other"sv, Path, MOVEFILE_REPLACE_EXISTING));
			REQUIRE(errno == ENOTDIR);
			verify_intact();

			REQUIRE(!os::fs::create_hard_link(Dir / L"new"sv, Path, nullptr));
			REQUIRE(!os::fs::create_hard_link(Path, Dir / L"other"sv, nullptr));
			REQUIRE(!os::fs::CreateSymbolicLink(Path, L"other"sv, 0));
			REQUIRE(!os::fs::create_directory(Path));
			verify_intact();

			REQUIRE(os::fs::get_file_attributes(Path) == INVALID_FILE_ATTRIBUTES);
			REQUIRE(errno == ENOTDIR);
			REQUIRE(!os::fs::set_file_attributes(Path, FILE_ATTRIBUTE_READONLY));
			verify_intact();

			os::fs::find_data Data;
			REQUIRE(!os::fs::get_find_data(Path, Data));
			REQUIRE(names(Path).empty());
			REQUIRE(!os::fs::exists(Path));
			REQUIRE(!os::fs::can_create_file_in(Path));
			REQUIRE(!os::fs::set_current_directory(Path));
		}
	}

	SECTION("relative")
	{
		os::fs::current_directory_guard const Guard(Dir.path());
		try_open(L"plain/"s);
		REQUIRE(!os::fs::delete_file(L"plain/"sv));
		REQUIRE(!os::fs::move_file(L"plain/"sv, L"new"sv));
		verify_intact();
	}

	SECTION("missing")
	{
		try_open(Dir / L"new/"sv);
		try_open(Dir / L"dangling/"sv);

		REQUIRE(!os::fs::CreateSymbolicLink(Dir / L"new/"sv, L"plain"sv, 0));
		REQUIRE(!os::fs::create_hard_link(Dir / L"new/"sv, Dir / L"plain"sv, nullptr));
		REQUIRE(!os::fs::move_file(Dir / L"plain"sv, Dir / L"new/"sv));
		REQUIRE(!os::fs::move_file(Dir / L"dangling/"sv, Dir / L"new"sv));
		REQUIRE(!os::fs::delete_file(Dir / L"dangling/"sv));
		verify_intact();

		REQUIRE(os::fs::create_directory(Dir / L"new/"sv));
		REQUIRE(S_ISDIR(status("new").st_mode));
	}

	SECTION("directory")
	{
		const auto Path = Dir / L"dir/"sv;

		REQUIRE(os::fs::get_file_attributes(Path) == FILE_ATTRIBUTE_DIRECTORY);
		os::fs::find_data Data;
		REQUIRE(os::fs::get_find_data(Path, Data));
		REQUIRE((Data.FileName == L"dir"sv));
		REQUIRE(os::fs::file(Path, GENERIC_READ, os::fs::file_share_all, nullptr, OPEN_EXISTING));
		REQUIRE(!os::fs::delete_file(Path));
		REQUIRE(!os::fs::remove_directory(Path));
		REQUIRE(errno == ENOTEMPTY);
		verify_intact();

		REQUIRE(names(Dir / L"*/"sv) == std::set{ L"dir"s, L"sub"s, L"dir_link"s });

		REQUIRE(os::fs::set_file_attributes(Path, FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_READONLY));
		REQUIRE(!(status("dir").st_mode & 0222));
		REQUIRE(os::fs::set_file_attributes(Path, FILE_ATTRIBUTE_DIRECTORY));

		REQUIRE(os::fs::move_file(Path, Dir / L"new"sv));
		REQUIRE(!exists("dir"));
		REQUIRE(content("new/inner") == "inner"sv);

		REQUIRE(os::fs::move_file(Dir / L"new/"sv, Dir / L"sub/"sv));
		REQUIRE(!exists("new"));
		REQUIRE(content("sub/new/inner") == "inner"sv);

		REQUIRE(os::fs::delete_file(Dir / L"sub/new/inner"sv));
		REQUIRE(os::fs::remove_directory(Dir / L"sub/new/"sv));
		REQUIRE(!exists("sub/new"));
	}

	SECTION("link to a directory")
	{
		const auto Path = Dir / L"dir_link/"sv;

		// The target
		REQUIRE(os::fs::get_file_attributes(Path) == FILE_ATTRIBUTE_DIRECTORY);
		REQUIRE(os::fs::file(Path, GENERIC_READ, os::fs::file_share_all, nullptr, OPEN_EXISTING));
		REQUIRE(names(Path + L'*') == std::set{ L"inner"s });

		// Neither the link nor the target
		REQUIRE(!os::fs::delete_file(Path));
		REQUIRE(!os::fs::remove_directory(Path));
		REQUIRE(errno == ENOTDIR);
		REQUIRE(!os::fs::move_file(Path, Dir / L"new"sv));
		REQUIRE(!os::fs::move_file(Path, Dir / L"sub/"sv));
		verify_intact();

		REQUIRE(os::fs::move_file(Dir / L"plain"sv, Path));
		REQUIRE(!exists("plain"));
		REQUIRE(content("dir/plain") == "abcdef"sv);

		// Must not overwrite inside either
		REQUIRE(create(Dir / L"plain"sv, "new"sv));
		REQUIRE(!os::fs::move_file(Dir / L"plain"sv, Path));
		REQUIRE(errno == EEXIST);
		REQUIRE(content("plain") == "new"sv);
		REQUIRE(content("dir/plain") == "abcdef"sv);

		// The link itself
		REQUIRE(os::fs::move_file(Dir / L"dir_link"sv, Dir / L"new"sv));
		REQUIRE(S_ISLNK(status("new").st_mode));
		REQUIRE(os::fs::remove_directory(Dir / L"new"sv));
		REQUIRE(!exists("new"));
		REQUIRE(content("dir/inner") == "inner"sv);
	}
}

TEST_CASE("fs.posix.current_directory")
{
	temp_directory const Dir;
	REQUIRE(os::fs::create_directory(Dir / L"sub"sv));
	REQUIRE(create(Dir / L"sub/file"sv));

	string Real;
	REQUIRE(os::fs::GetProcessRealCurrentDirectory(Real));

	{
		os::fs::current_directory_guard const Guard(Dir.path() + L'/');
		REQUIRE((os::fs::get_current_directory() == Dir.path()));
		REQUIRE(os::fs::is_directory(L"sub"sv));
		REQUIRE(names(L"*"sv) == std::set{ L"sub"s });

		REQUIRE(os::fs::set_current_directory(L"sub"sv));
		REQUIRE((os::fs::get_current_directory() == Dir / L"sub"sv));
		REQUIRE(os::fs::is_file(L"file"sv));

		REQUIRE(!os::fs::set_current_directory(L"missing"sv));
		REQUIRE(!os::fs::set_current_directory(L"file"sv));
		REQUIRE((os::fs::get_current_directory() == Dir / L"sub"sv));

		// The same path must be validated too
		const auto verify_current = [&](bool const Expected, int const Error = 0)
		{
			REQUIRE(os::fs::set_current_directory(os::fs::get_current_directory(), true) == Expected);
			if (!Expected)
				REQUIRE(errno == Error);

			REQUIRE((os::fs::get_current_directory() == Dir / L"ref"sv));
			REQUIRE(os::fs::set_current_directory(os::fs::get_current_directory(), false));
		};

		REQUIRE(symlink("sub", Dir.native("ref").c_str()) == 0);
		REQUIRE(os::fs::set_current_directory(Dir / L"ref"sv));
		verify_current(true);

		REQUIRE(unlink(Dir.native("ref").c_str()) == 0);
		verify_current(false, ENOENT);

		REQUIRE(create(Dir / L"ref"sv));
		verify_current(false, ENOTDIR);

		REQUIRE(unlink(Dir.native("ref").c_str()) == 0);
		REQUIRE(os::fs::create_directory(Dir / L"ref"sv));
		verify_current(true);

		// It is logical, the process directory must stay the same
		string Current;
		REQUIRE(os::fs::GetProcessRealCurrentDirectory(Current));
		REQUIRE((Current == Real));
	}

	{
		os::fs::process_current_directory_guard const Guard(Dir / L"sub"sv);
		REQUIRE(access("file", F_OK) == 0);
	}

	string Current;
	REQUIRE(os::fs::GetProcessRealCurrentDirectory(Current));
	REQUIRE((Current == Real));
}

TEST_CASE("fs.posix.sparse")
{
	temp_directory const Dir;
	const auto Name = Dir / L"sparse"sv;
	constexpr auto BlockSize = 65536u, Blocks = 64u;
	constexpr auto DataOffset = 16ull * BlockSize;

	{
		os::fs::file File(Name, GENERIC_WRITE, os::fs::file_share_all, nullptr, CREATE_NEW);
		const std::vector<char> Data(BlockSize, 'x');
		REQUIRE(File.SetPointer(DataOffset, nullptr, FILE_BEGIN));
		REQUIRE(File.Write(Data.data(), Data.size()));
		REQUIRE(File.SetPointer(BlockSize * Blocks, nullptr, FILE_BEGIN));
		REQUIRE(File.SetEnd());
		REQUIRE(File.FlushBuffers());
	}

	os::fs::file_walker Walker;
	REQUIRE(Walker.Open(Name, GENERIC_READ, os::fs::file_share_all, nullptr, OPEN_EXISTING));
	REQUIRE(Walker.InitWalk(BlockSize));
	REQUIRE(Walker.GetPointer() == 0);

	// Not all file systems support holes, but the data must be found anyway
	auto Found = false;
	do
	{
		if (Walker.GetChunkOffset() <= DataOffset && DataOffset < Walker.GetChunkOffset() + Walker.GetChunkSize())
			Found = true;
	}
	while (Walker.Step());

	REQUIRE(Found);

	// The walker queries the system and moves the real pointer, it must not affect reading
	REQUIRE(Walker.SetPointer(DataOffset, nullptr, FILE_BEGIN));
	char Char;
	size_t Read;
	REQUIRE(Walker.Read(&Char, 1, Read));
	REQUIRE(Read == 1);
	REQUIRE(Char == 'x');
}

TEST_CASE("fs.posix.disk")
{
	temp_directory const Dir;

	unsigned long long Total{}, TotalFree{}, UserFree{};
	REQUIRE(os::fs::get_disk_size(Dir.path(), &Total, &TotalFree, &UserFree));
	REQUIRE(Total >= UserFree);
	REQUIRE(TotalFree >= UserFree);
	REQUIRE(!os::fs::get_disk_size(Dir / L"missing"sv, &Total, &TotalFree, &UserFree));

	REQUIRE(os::fs::can_create_file_in(Dir.path()));
	REQUIRE(!os::fs::can_create_file_in(Dir / L"missing"sv));

	REQUIRE(os::fs::is_valid_path_char(L'\\'));
	REQUIRE(!os::fs::is_valid_path_char(L'/'));
}

TEST_CASE("fs.posix.parse_mounts")
{
	static const struct
	{
		std::string_view Line;
		bool Valid;
		string_view Path, FileSystem, Source;
	}
	Tests[]
	{
		{ "36 35 98:0 /mnt1 /mnt2 rw,noatime master:1 - ext3 /dev/root rw,errors=continue"sv, true, L"/mnt2"sv, L"ext3"sv, L"/dev/root"sv },
		{ "36 35 98:0 / / rw - ext3 /dev/root rw"sv, true, L"/"sv, L"ext3"sv, L"/dev/root"sv },
		{ "36 35 98:0 / /a rw shared:1 master:2 unbindable - ext3 /dev/root rw"sv, true, L"/a"sv, L"ext3"sv, L"/dev/root"sv },
		// Escaping
		{ "36 35 98:0 / /a\\040b\\011c\\012d\\134e rw - ext3 /dev/my\\040disk rw"sv, true, L"/a b\tc\nd\\e"sv, L"ext3"sv, L"/dev/my disk"sv },
		{ "36 35 98:0 / /\\134040 rw - ext3 x rw"sv, true, L"/\\040"sv, L"ext3"sv, L"x"sv },
		{ "36 35 98:0 / /\\0401 rw - ext3 x rw"sv, true, L"/ 1"sv, L"ext3"sv, L"x"sv },
		{ "36 35 98:0 / /\\305\\202 rw - ext3 x rw"sv, true, L"/\x142"sv, L"ext3"sv, L"x"sv },
		{ "36 35 98:0 / /\xC5\x82 rw - ext3 x rw"sv, true, L"/\x142"sv, L"ext3"sv, L"x"sv },
		{ "36 35 98:0 / /\xFF rw - ext3 x rw"sv, true, L"/\xDCFF"sv, L"ext3"sv, L"x"sv },
		// Not a path that could be used
		{ "36 35 98:0 / /a\\ rw - ext3 x rw"sv },
		{ "36 35 98:0 / /a\\04 rw - ext3 x rw"sv },
		{ "36 35 98:0 / /a\\048 rw - ext3 x rw"sv },
		{ "36 35 98:0 / /a\\400 rw - ext3 x rw"sv },
		{ "36 35 98:0 / /a\\000b rw - ext3 x rw"sv },
		{ "36 35 98:0 / /a\\x20 rw - ext3 x rw"sv },
		{ "36 35 98:0 / a rw - ext3 x rw"sv },
		{ "36 35 98:0 /  rw - ext3 x rw"sv },
		// The source can be anything
		{ "36 35 98:0 / /a rw - ext3 a\\b rw"sv, true, L"/a"sv, L"ext3"sv, L"a\\b"sv },
		{ "36 35 98:0 / /a rw - ext3  rw"sv, true, L"/a"sv, L"ext3"sv, {} },
		{ "36 35 98:0 / /a rw - ext3"sv, true, L"/a"sv, L"ext3"sv, {} },
		// Malformed
		{ ""sv },
		{ "36"sv },
		{ "36 35 98:0 / /a"sv },
		{ "36 35 98:0 / /a rw"sv },
		{ "36 35 98:0 / /a rw shared:1 ext3 x rw"sv },
		{ "36 35 98:0 / /a rw -"sv },
		{ "36 35 98:0 / /a rw -  x rw"sv },
		{ "x 35 98:0 / /a rw - ext3 x rw"sv },
		{ "36 35x 98:0 / /a rw - ext3 x rw"sv },
		{ "-1 35 98:0 / /a rw - ext3 x rw"sv },
		{ "99999999999 35 98:0 / /a rw - ext3 x rw"sv },
		{ "36 35 98 / /a rw - ext3 x rw"sv },
		{ "36 35 98: / /a rw - ext3 x rw"sv },
		{ " 36 35 98:0 / /a rw - ext3 x rw"sv },
	};

	for (const auto& i: Tests)
	{
		CAPTURE(i.Line);

		const auto check = [&](std::vector<os::fs::mount> const& Mounts)
		{
			REQUIRE(Mounts.size() == (i.Valid? 2 : 1));
			REQUIRE(Mounts.back().Path == L"/last"sv);

			if (!i.Valid)
				return;

			REQUIRE(Mounts[0].Id == 36);
			REQUIRE(Mounts[0].ParentId == 35);
			REQUIRE(Mounts[0].Major == 98);
			REQUIRE(Mounts[0].Minor == 0);
			REQUIRE(Mounts[0].Path == i.Path);
			REQUIRE(Mounts[0].FileSystem == i.FileSystem);
			REQUIRE(Mounts[0].Source == i.Source);
		};

		// A wrong line does not affect the next one, the last line break is optional
		const auto Data = std::string(i.Line) + "\n37 36 0:1 / /last rw - tmpfs tmpfs rw"s;
		check(os::fs::parse_mounts(Data));
		check(os::fs::parse_mounts(Data + '\n'));
	}

	REQUIRE(os::fs::parse_mounts({}).empty());

	const auto Duplicates = os::fs::parse_mounts(
		"1 0 0:1 / /a rw - tmpfs first rw\n"
		"1 0 0:1 / /a rw - tmpfs second rw\n"
		"2 0 0:1 / /a rw - tmpfs third rw\n"sv
	);
	REQUIRE(Duplicates.size() == 2u);
	REQUIRE(Duplicates[0].Source == L"first"sv);
	REQUIRE(Duplicates[1].Source == L"third"sv);
}

TEST_CASE("fs.posix.find_mount")
{
	const auto find_id = [](std::vector<os::fs::mount> const& Mounts, string_view const Path)
	{
		const auto Mount = os::fs::find_mount(Mounts, Path);
		return Mount? Mount->Id : 0;
	};

	{
		const auto Mounts = os::fs::parse_mounts(
			"11 10 0:1 / /mnt/a rw - ext4 a rw\n"
			"10 1 0:2 / / rw - ext4 root rw\n"
			"12 11 0:3 / /mnt/a/b\\040c rw - ext4 b rw\n"
			// Two on the same directory, the second one is visible
			"13 10 0:4 / /stack rw - ext4 lower rw\n"
			"14 13 0:5 / /stack rw - ext4 upper rw\n"
			// Hidden by its parent directory, which is mounted later
			"15 10 0:6 / /top/hidden rw - ext4 hidden rw\n"
			"16 10 0:7 / /top rw - ext4 top rw\n"
			"17 16 0:8 / /top/visible rw - ext4 visible rw\n"sv
		);
		REQUIRE(Mounts.size() == 8u);

		static const struct
		{
			string_view Path;
			unsigned Id;
		}
		Tests[]
		{
			{ L"/"sv,                10 },
			{ L"/mnt"sv,             10 },
			{ L"/mnt/a"sv,           11 },
			{ L"/mnt/a/"sv,          11 },
			{ L"/mnt/a/x/y"sv,       11 },
			{ L"/mnt/ab"sv,          10 },
			{ L"/mnt/A"sv,           10 },
			{ L"/mnt/a/b"sv,         11 },
			{ L"/mnt/a/b c"sv,       12 },
			{ L"/mnt/a/b c/d"sv,     12 },
			{ L"/mnt/a/b cd"sv,      11 },
			{ L"/stack"sv,           14 },
			{ L"/stack/x"sv,         14 },
			{ L"/top/hidden"sv,      16 },
			{ L"/top/hidden/x"sv,    16 },
			{ L"/top/visible/x"sv,   17 },
			{ L""sv,                  0 },
			{ L"mnt/a"sv,             0 },
		};

		for (const auto& i: Tests)
		{
			CAPTURE(&i - Tests);
			REQUIRE(find_id(Mounts, i.Path) == i.Id);
		}
	}

	{
		// chroot: the root itself is not a mount
		const auto Mounts = os::fs::parse_mounts(
			"11 10 0:1 / /proc rw - proc proc rw\n"
			"12 10 0:2 / /data rw - ext4 data rw\n"sv
		);
		REQUIRE(find_id(Mounts, L"/"sv) == 0);
		REQUIRE(find_id(Mounts, L"/etc"sv) == 0);
		REQUIRE(find_id(Mounts, L"/data/x"sv) == 12);
	}

	{
		// Its own parent
		const auto Mounts = os::fs::parse_mounts("1 1 0:1 / / rw - rootfs rootfs rw\n2 1 0:2 / /a rw - ext4 a rw\n"sv);
		REQUIRE(find_id(Mounts, L"/"sv) == 1);
		REQUIRE(find_id(Mounts, L"/a/b"sv) == 2);
	}

	{
		// Impossible, but must not hang
		const auto Mounts = os::fs::parse_mounts("1 2 0:1 / / rw - ext4 a rw\n2 1 0:2 / / rw - ext4 b rw\n3 3 0:3 / / rw - ext4 c rw\n4 3 0:4 / / rw - ext4 d rw\n"sv);
		REQUIRE(find_id(Mounts, L"/a/b"sv) == 4);
		REQUIRE(find_id({ Mounts[0], Mounts[1] }, L"/a/b"sv) == 0);
	}

	REQUIRE(!os::fs::find_mount({}, L"/"sv));
}

TEST_CASE("fs.posix.mounts.system")
{
	std::vector<os::fs::mount> Mounts;
	REQUIRE(os::fs::get_mounts(Mounts));
	REQUIRE(!Mounts.empty());

	temp_directory const Dir;
	string Real;
	REQUIRE(os::fs::get_real_path(Dir.path(), Real));
	REQUIRE(!os::fs::get_real_path(Dir / L"missing"sv, Real));
	REQUIRE(errno == ENOENT);

	// The system knows better
#ifdef __APPLE__
	// The volumes behind firmlinks are not visible in the paths, so not for everything
	for (const auto& i: { L"/"s, L"/dev"s, L"/dev/null"s, L"/System/Volumes/Data"s, L"/System/Volumes/Data/Users"s })
	{
		CAPTURE(os::fs::to_native(i));

		struct statfs Status;
		if (statfs(os::fs::to_native(i).c_str(), &Status) != 0)
			continue;

		const auto Mount = os::fs::find_mount(Mounts, i);
		REQUIRE(Mount);
		REQUIRE(Mount->Path == os::fs::from_native(Status.f_mntonname));
	}
#else
	for (const auto& i: { L"/"s, L"/proc"s, L"/proc/self/fd"s, L"/sys"s, L"/dev"s, L"/dev/pts"s, L"/dev/shm"s, L"/run"s, L"/usr/bin"s, L"/tmp"s, L"/home"s, Real })
	{
		CAPTURE(os::fs::to_native(i));

		string Path;
		struct statx Status;
		if (!os::fs::get_real_path(i, Path) || statx(AT_FDCWD, os::fs::to_native(Path).c_str(), AT_NO_AUTOMOUNT, STATX_MNT_ID, &Status) != 0 || !(Status.stx_mask & STATX_MNT_ID))
			continue;

		const auto Mount = os::fs::find_mount(Mounts, Path);
		REQUIRE(Mount);
		REQUIRE(Mount->Id == Status.stx_mnt_id);
	}
#endif
}

TEST_CASE("fs.posix.drive_type")
{
	const auto type = [](string_view const FileSystem, unsigned const Major = 0)
	{
		os::fs::mount Mount;
		Mount.FileSystem = FileSystem;
		Mount.Major = Major;
		return os::fs::drive::get_type(Mount);
	};

	REQUIRE(type(L"ext4"sv) == DRIVE_FIXED);
	REQUIRE(type(L"nfs4"sv) == DRIVE_REMOTE);
	REQUIRE(type(L"cifs"sv) == DRIVE_REMOTE);
	REQUIRE(type(L"fuse.sshfs"sv) == DRIVE_REMOTE);
	REQUIRE(type(L"tmpfs"sv) == DRIVE_RAMDISK);
	REQUIRE(type(L"iso9660"sv, 11) == DRIVE_CDROM);

	temp_directory const Dir;
	REQUIRE(create(Dir / L"file"sv));
	REQUIRE(os::fs::drive::get_type(L"/"sv) != DRIVE_NO_ROOT_DIR);
	REQUIRE(os::fs::drive::get_type(Dir / L"file"sv) == DRIVE_NO_ROOT_DIR);
	REQUIRE(os::fs::drive::get_type(Dir / L"missing"sv) == DRIVE_NO_ROOT_DIR);
}

TEST_CASE("fs.posix.volume")
{
#ifndef __APPLE__
	REQUIRE(os::fs::unescape_label("My\\x20Disk"sv) == L"My Disk"sv);
	REQUIRE(os::fs::unescape_label("a\\x2fb\\x5cx20"sv) == L"a/b\\x20"sv);
	REQUIRE(os::fs::unescape_label("\\xc5\\x82"sv) == L"\x142"sv);
	REQUIRE(os::fs::unescape_label("\\x"sv) == L"\\x"sv);
	REQUIRE(os::fs::unescape_label("\\x2"sv) == L"\\x2"sv);
	REQUIRE(os::fs::unescape_label("\\x2g"sv) == L"\\x2g"sv);
	REQUIRE(os::fs::unescape_label("\\x00"sv) == L"\\x00"sv);
	REQUIRE(os::fs::unescape_label({}).empty());
#endif

	temp_directory const Dir;
	string Label, FileSystem;
	DWORD Length{}, Flags{}, Serial{};
	REQUIRE(os::fs::GetVolumeInformation(Dir.path(), &Label, {}, &Length, &Flags, &FileSystem));
	REQUIRE(Length > 0u);
	REQUIRE(!FileSystem.empty());

	REQUIRE(!os::fs::GetVolumeInformation(Dir.path(), {}, &Serial, {}, {}, {}));
	REQUIRE(errno == ENOTSUP);
	REQUIRE(!os::fs::GetVolumeInformation(Dir / L"missing"sv, &Label, {}, {}, {}, {}));
	REQUIRE(errno == ENOENT);
}

TEST_CASE("fs.posix.owner")
{
	temp_directory const Dir;
	string Owner, LinkOwner;
	REQUIRE(os::fs::get_file_owner(Dir.path(), {}, Owner));

	const auto User = getpwuid(geteuid());
	REQUIRE(Owner == (User? os::fs::from_native(User->pw_name) : std::to_wstring(geteuid())));

	// The link, not the target
	REQUIRE(symlink("missing", os::fs::to_native(Dir / L"link"sv).c_str()) == 0);
	REQUIRE(os::fs::get_file_owner(Dir / L"link"sv, {}, LinkOwner));
	REQUIRE(LinkOwner == Owner);
	REQUIRE(os::fs::set_file_owner(Dir / L"link"sv, {}, LinkOwner));
	REQUIRE(os::fs::set_file_owner(Dir.path(), {}, std::to_wstring(geteuid())));
	REQUIRE_FALSE(os::fs::set_file_owner(Dir.path(), {}, L""s));
	REQUIRE(errno == EINVAL);
	REQUIRE_FALSE(os::fs::set_file_owner(Dir.path(), L"computer"s, Owner));
	REQUIRE(errno == ENOTSUP);
	REQUIRE_FALSE(os::fs::set_file_owner(Dir / L"missing"sv, {}, Owner));
	REQUIRE(errno == ENOENT);

	REQUIRE(!os::fs::get_file_owner(Dir / L"missing"sv, {}, Owner));
	REQUIRE(errno == ENOENT);
	REQUIRE(!os::fs::get_file_owner(Dir.path(), L"computer"s, Owner));
	REQUIRE(errno == ENOTSUP);
}

TEST_CASE("fs.posix.kind")
{
	temp_directory const Dir;
	const auto File = Dir / L"file"sv, Pipe = Dir / L"pipe"sv, Link = Dir / L"link"sv;
	REQUIRE(create(File));
	REQUIRE(mkfifo(Dir.native("pipe").c_str(), 0600) == 0);
	REQUIRE(symlink("pipe", Dir.native("link").c_str()) == 0);

	REQUIRE(os::fs::is_sequential(Pipe));
	REQUIRE(os::fs::is_sequential(Link));
	REQUIRE(os::fs::is_sequential(L"/dev/null"sv));
	REQUIRE(!os::fs::is_sequential(File));
	REQUIRE(!os::fs::is_sequential(Dir.path()));
	REQUIRE(!os::fs::is_sequential(Dir / L"missing"sv));

	REQUIRE(os::fs::is_executable(L"/bin/sh"sv));
	REQUIRE(chmod(Dir.native("file").c_str(), 0600) == 0);
	REQUIRE(!os::fs::is_executable(File));
	REQUIRE(chmod(Dir.native("file").c_str(), 0700) == 0);
	REQUIRE(os::fs::is_executable(File));
	REQUIRE(!os::fs::is_executable(Dir.path()));
	REQUIRE(!os::fs::is_executable(Dir / L"missing"sv));

	// As is, not resolved
	string Target;
	REQUIRE(os::fs::read_symbolic_link(Link, Target));
	REQUIRE(Target == L"pipe"sv);
	REQUIRE(!os::fs::read_symbolic_link(File, Target));
	REQUIRE(errno == EINVAL);

	DWORD Size{};
	REQUIRE(os::fs::get_cluster_size(Dir.path(), Size));
	REQUIRE(Size > 0u);
	REQUIRE(!os::fs::get_cluster_size(Dir / L"missing"sv, Size));

	unsigned long long Id1{}, Id2{};
	REQUIRE(os::fs::get_file_system_id(Dir.path(), Id1));
	REQUIRE(os::fs::get_file_system_id(File, Id2));
	REQUIRE(Id1 == Id2);
	REQUIRE(!os::fs::get_file_system_id(Dir / L"missing"sv, Id1));

	os::fs::find_data Data;
	struct stat Status;
	REQUIRE(os::fs::get_find_data(File, Data));
	REQUIRE(stat(Dir.native("file").c_str(), &Status) == 0);
	REQUIRE(Data.DeviceId == Status.st_dev);
	REQUIRE(Data.FileId == Status.st_ino);
}

TEST_CASE("fs.posix.temporary")
{
	temp_directory const Dir;
	const auto Name = Dir / L"file"sv;

	const auto open_with = [&](DWORD const Disposition, DWORD const Flags)
	{
		return os::fs::file(Name, GENERIC_READ | GENERIC_WRITE, os::fs::file_share_all, nullptr, Disposition, Flags);
	};

	{
		const auto File = open_with(CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY);
		REQUIRE(File);
		struct stat Status;
		REQUIRE(stat(Dir.native("file").c_str(), &Status) == 0);
		REQUIRE((Status.st_mode & 07777) == 0600u);
	}

	// Someone else's file must not be deleted
	REQUIRE(!open_with(CREATE_NEW, FILE_FLAG_DELETE_ON_CLOSE));
	REQUIRE(errno == EEXIST);
	REQUIRE(!open_with(OPEN_EXISTING, FILE_FLAG_DELETE_ON_CLOSE));
	REQUIRE(errno == ENOTSUP);
	REQUIRE(os::fs::is_file(Name));
	REQUIRE(os::fs::delete_file(Name));

	const auto File = open_with(CREATE_NEW, FILE_FLAG_DELETE_ON_CLOSE);
	REQUIRE(File);
	REQUIRE(names(Dir / L"*"sv).empty());
	REQUIRE(File.Write("data", 4));
	unsigned long long Size{};
	REQUIRE(File.GetSize(Size));
	REQUIRE(Size == 4u);
}

TEST_CASE("fs.posix.replace_file")
{
	temp_directory const Dir;
	const auto Old = Dir / L"old"sv, New = Dir / L"new"sv, Backup = Dir / L"backup"sv;

	REQUIRE(create(Old, "old"));
	REQUIRE(chmod(Dir.native("old").c_str(), 0640) == 0);
	REQUIRE(create(New, "new"));
	REQUIRE(os::fs::can_replace_file(Old));

	REQUIRE(os::fs::replace_file(Old, New, {}));
	REQUIRE(contents(Old) == "new");
	REQUIRE(names(Dir / L"*"sv) == std::set{ L"old"s });

	struct stat Status;
	REQUIRE(stat(Dir.native("old").c_str(), &Status) == 0);
	REQUIRE((Status.st_mode & 07777) == 0640u);

	// The previous backup is replaced too
	REQUIRE(create(Backup, "ancient"));
	REQUIRE(create(New, "newer"));
	REQUIRE(os::fs::replace_file(Old, New, Backup));
	REQUIRE(contents(Old) == "newer");
	REQUIRE(contents(Backup) == "new");
	REQUIRE(names(Dir / L"*"sv) == std::set{ L"old"s, L"backup"s });

	// Nothing is touched on failure
	REQUIRE(create(New, "newest"));
	REQUIRE(mkdir(Dir.native("directory").c_str(), 0700) == 0);
	REQUIRE(!os::fs::replace_file(Old, New, Dir / L"directory"sv));
	REQUIRE(!os::fs::replace_file(Old, Dir / L"missing"sv, Backup));
	REQUIRE(!os::fs::replace_file(Dir / L"missing"sv, New, Backup));
	REQUIRE(!os::fs::replace_file(Old, Old, Backup));
	REQUIRE(contents(Old) == "newer");
	REQUIRE(contents(New) == "newest");
	REQUIRE(contents(Backup) == "new");
	REQUIRE(names(Dir / L"*"sv) == std::set{ L"old"s, L"new"s, L"backup"s, L"directory"s });

	// Neither the link nor the pipe is a file that can be replaced
	REQUIRE(symlink("old", Dir.native("link").c_str()) == 0);
	REQUIRE(mkfifo(Dir.native("pipe").c_str(), 0600) == 0);
	for (const auto& i: { L"link"sv, L"pipe"sv, L"directory"sv, L"missing"sv })
	{
		REQUIRE(!os::fs::can_replace_file(Dir / i));
		REQUIRE(!os::fs::replace_file(Dir / i, New, {}));
	}
	REQUIRE(std::filesystem::is_symlink(Dir.native("link")));
	REQUIRE(contents(Old) == "newer");
	REQUIRE(contents(New) == "newest");
}

TEST_CASE("fs.posix.replace_file.backup_alias")
{
	temp_directory const Dir;
	REQUIRE(mkdir(Dir.native("directory").c_str(), 0700) == 0);

	const auto Old = Dir / L"old"sv, New = Dir / L"new"sv;
	REQUIRE(create(Old, "old"));
	REQUIRE(create(New, "new"));
	REQUIRE(chmod(Dir.native("old").c_str(), 0640) == 0);
	REQUIRE(chmod(Dir.native("new").c_str(), 0600) == 0);

	const auto check = [&](string_view const Backup)
	{
		const auto Names = names(Dir / L"*"sv);

		REQUIRE(!os::fs::replace_file(Old, New, Backup));
		REQUIRE(errno == EINVAL);

		REQUIRE(contents(Old) == "old");
		REQUIRE(contents(New) == "new");
		REQUIRE(names(Dir / L"*"sv) == Names);

		// The check is before any changes
		struct stat Status;
		REQUIRE(stat(Dir.native("new").c_str(), &Status) == 0);
		REQUIRE((Status.st_mode & 07777) == 0600u);
	};

	check(New);
	check(Old);
	check(Dir / L"./new"sv);
	check(Dir / L"./old"sv);
	check(Dir / L"directory/../new"sv);
	check(Dir / L"directory/../old"sv);

	// The same directory
	REQUIRE(symlink(".", Dir.native("same").c_str()) == 0);
	check(Dir / L"same/new"sv);
	check(Dir / L"same/old"sv);

	// Links to the files
	REQUIRE(symlink("new", Dir.native("new_link").c_str()) == 0);
	REQUIRE(symlink("old", Dir.native("old_link").c_str()) == 0);
	check(Dir / L"new_link"sv);
	check(Dir / L"old_link"sv);

	REQUIRE(link(Dir.native("old").c_str(), Dir.native("old_hard").c_str()) == 0);
	check(Dir / L"old_hard"sv);
	REQUIRE(unlink(Dir.native("old_hard").c_str()) == 0);

	// The replacement is known under other names, whether it is the backup or not
	REQUIRE(link(Dir.native("new").c_str(), Dir.native("new_hard").c_str()) == 0);
	check(Dir / L"new_hard"sv);
	check(Dir / L"backup"sv);
	check({});
	REQUIRE(unlink(Dir.native("new_hard").c_str()) == 0);

	// Not a name at all, it must not be taken for "no backup"
	check(L"a\0b"sv);

	REQUIRE(mkfifo(Dir.native("pipe").c_str(), 0600) == 0);
	check(Dir / L"pipe"sv);

	// Relative names
	const auto Current = os::fs::get_current_directory();
	REQUIRE(os::fs::set_current_directory(Dir.path()));
	SCOPE_EXIT{ (void)os::fs::set_current_directory(Current); };
	REQUIRE(!os::fs::replace_file(L"old"sv, L"new"sv, L"new"sv));
	REQUIRE(!os::fs::replace_file(L"old"sv, L"new"sv, L"./new"sv));
	REQUIRE(!os::fs::replace_file(L"./old"sv, L"new"sv, L"old"sv));
	REQUIRE(contents(Old) == "old");
	REQUIRE(contents(New) == "new");

	// Nothing wrong with this one
	REQUIRE(os::fs::replace_file(L"old"sv, L"new"sv, L"old.bak"sv));
	REQUIRE(contents(Old) == "new");
	REQUIRE(contents(Dir / L"old.bak"sv) == "old");

	// The backup must not be the same file, otherwise the next direct write would destroy it
	struct stat Status;
	REQUIRE(stat(Dir.native("old").c_str(), &Status) == 0);
	REQUIRE(Status.st_nlink == 1u);
}

TEST_CASE("fs.posix.replace_file.failures")
{
	static std::set<int> FailedSteps;
	static int StepsCount;

	static const auto is_failed = []
	{
		if (!FailedSteps.contains(StepsCount++))
			return false;

		errno = EIO;
		return true;
	};

	using operations = os::fs::replace_operations;
	static const operations System;

	operations Exchange;
	Exchange.Link = [](const char* const From, const char* const To){ return is_failed()? -1 : System.Link(From, To); };
	Exchange.Move = [](const char* const From, const char* const To){ return is_failed()? -1 : System.Move(From, To); };
	Exchange.Rename = [](const char* const From, const char* const To){ return is_failed()? -1 : System.Rename(From, To); };

	auto Links = Exchange;
	Links.Exchange = [](const char*, const char*){ errno = EINVAL; return -1; };

	auto Renames = Links;
	Renames.Link = [](const char*, const char*){ errno = EPERM; return -1; };

	const struct
	{
		operations Operations;
		std::set<int> FailedSteps;
		bool Result;
		std::string_view Old, New, Backup;
	}
	Tests[]
	{
		{ Exchange, {},        true,  "new"sv, {},       "old"sv },
		{ Exchange, { 0 },     false, "old"sv, "new"sv,  "ancient"sv },

		{ Links,    {},        true,  "new"sv, {},       "old"sv },
		{ Links,    { 0 },     false, "old"sv, "new"sv,  "ancient"sv },
		{ Links,    { 1 },     false, "old"sv, "new"sv,  "ancient"sv },
		{ Links,    { 2 },     false, "old"sv, "new"sv,  "ancient"sv },
		// The previous file cannot be returned, so it stays in the temporary one
		{ Links,    { 2, 3 },  false, "new"sv, {},       "ancient"sv },
		{ Links,    { 2, 4 },  false, "new"sv, {},       "ancient"sv },

		{ Renames,  {},        true,  "new"sv, {},       "old"sv },
		{ Renames,  { 0 },     false, "old"sv, "new"sv,  "ancient"sv },
		{ Renames,  { 1 },     false, "old"sv, "new"sv,  "ancient"sv },
		{ Renames,  { 2 },     false, "old"sv, "new"sv,  "ancient"sv },
		// Same
		{ Renames,  { 2, 3 },  false, "new"sv, {},       "ancient"sv },
		{ Renames,  { 2, 4 },  false, "new"sv, {},       "ancient"sv },
		{ Renames,  { 1, 2 },  false, {},      "new"sv,  "ancient"sv },
		{ Renames,  { 2, 4, 5 }, false, {},    "new"sv,  "ancient"sv },
	};

	for (const auto& i: Tests)
	{
		CAPTURE(&i - Tests);

		temp_directory const Dir;
		REQUIRE(create(Dir / L"old"sv, "old"));
		REQUIRE(create(Dir / L"new"sv, "new"));
		REQUIRE(create(Dir / L"backup"sv, "ancient"));

		struct stat PreviousStatus, NewStatus;
		REQUIRE(stat(Dir.native("old").c_str(), &PreviousStatus) == 0);
		REQUIRE(stat(Dir.native("new").c_str(), &NewStatus) == 0);

		FailedSteps = i.FailedSteps;
		StepsCount = 0;
		REQUIRE(os::fs::replace_with_backup(Dir.native("old"), Dir.native("new"), Dir.native("backup"), PreviousStatus, NewStatus, i.Operations) == i.Result);
		if (!i.Result)
			REQUIRE(errno == EIO);

		auto Names = names(Dir / L"*"sv);

		const auto check = [&](string_view const Name, std::string_view const Data)
		{
			REQUIRE(Names.erase(string(Name)) == !Data.empty());
			if (!Data.empty())
				REQUIRE(contents(Dir / Name) == Data);
		};

		check(L"old"sv, i.Old);
		check(L"new"sv, i.New);
		check(L"backup"sv, i.Backup);

		if (i.Old == "old"sv || i.Backup == "old"sv)
		{
			REQUIRE(Names.empty());
		}
		else
		{
			REQUIRE(Names.size() == 1u);
			REQUIRE(contents(Dir / *Names.begin()) == "old");
		}
	}

	// Someone else has replaced the file at the last moment
	for (const auto& i: { Exchange, Links, Renames })
	{
		temp_directory const Dir;
		REQUIRE(create(Dir / L"old"sv, "old"));
		REQUIRE(create(Dir / L"new"sv, "new"));
		REQUIRE(create(Dir / L"backup"sv, "ancient"));
		REQUIRE(create(Dir / L"other"sv, "other"));

		struct stat PreviousStatus, NewStatus;
		REQUIRE(stat(Dir.native("old").c_str(), &PreviousStatus) == 0);
		REQUIRE(stat(Dir.native("new").c_str(), &NewStatus) == 0);

		// Keep the inode number
		REQUIRE(rename(Dir.native("old").c_str(), Dir.native("moved").c_str()) == 0);
		REQUIRE(rename(Dir.native("other").c_str(), Dir.native("old").c_str()) == 0);

		FailedSteps.clear();
		StepsCount = 0;
		REQUIRE(!os::fs::replace_with_backup(Dir.native("old"), Dir.native("new"), Dir.native("backup"), PreviousStatus, NewStatus, i));
		REQUIRE(errno == EBUSY);
		REQUIRE(contents(Dir / L"old"sv) == "other");
		REQUIRE(contents(Dir / L"new"sv) == "new");
		REQUIRE(contents(Dir / L"backup"sv) == "ancient");
		REQUIRE(names(Dir / L"*"sv) == std::set{ L"old"s, L"new"s, L"backup"s, L"moved"s });
	}
}

TEST_CASE("fs.posix.replace_file.fallback")
{
	using operations = os::fs::replace_operations;
	static const operations System;
	static int Count, LinkError, MoveError;
	static std::string Old, New, Backup, Other, Taken;

	temp_directory const Dir;
	Old = Dir.native("old");
	New = Dir.native("new");
	Backup = Dir.native("backup");
	Other = Dir.native("other");
	Taken.clear();
	Count = 0;

	REQUIRE(create(Dir / L"old"sv, "old"));
	REQUIRE(create(Dir / L"new"sv, "new"));
	REQUIRE(create(Dir / L"backup"sv, "ancient"));
	REQUIRE(create(Dir / L"other"sv, "other"));

	struct stat PreviousStatus, NewStatus;
	REQUIRE(stat(Old.c_str(), &PreviousStatus) == 0);
	REQUIRE(stat(New.c_str(), &NewStatus) == 0);

	const auto replace = [&](operations const& Operations)
	{
		return os::fs::replace_with_backup(Old, New, Backup, PreviousStatus, NewStatus, Operations);
	};

	const auto is_intact = [&]
	{
		return
			contents(Dir / L"old"sv) == "old" &&
			contents(Dir / L"new"sv) == "new" &&
			contents(Dir / L"backup"sv) == "ancient" &&
			contents(Dir / L"other"sv) == "other" &&
			names(Dir / L"*"sv).size() == 4;
	};

	// The only one that is not old, new or backup
	const auto temporary = [&]
	{
		auto Names = names(Dir / L"*"sv);
		for (const auto& i: { L"old"s, L"new"s, L"backup"s, L"other"s })
			Names.erase(i);

		REQUIRE(Names.size() == 1u);
		return contents(Dir / *Names.begin());
	};

	operations Operations;
	Operations.Exchange = [](const char*, const char*){ errno = EINVAL; return -1; };

	SECTION("persistent errors")
	{
		Operations.Link = [](const char*, const char*){ ++Count; errno = LinkError; return -1; };
		Operations.Move = [](const char*, const char*){ ++Count; errno = MoveError; return -1; };

		static const struct
		{
			int LinkError, MoveError, Result, Count;
		}
		Tests[]
		{
			{ ENAMETOOLONG, 0,            ENAMETOOLONG, 1 },
			{ EACCES,       0,            EACCES,       1 },
			{ EROFS,        0,            EROFS,        1 },
			{ EPERM,        ENAMETOOLONG, ENAMETOOLONG, 2 },
			{ EPERM,        EACCES,       EACCES,       2 },
			// Neither links nor RENAME_NOREPLACE
			{ EPERM,        EINVAL,       ENOTSUP,      2 },
			{ ENOTSUP,      ENOSYS,       ENOTSUP,      2 },
			// All the names are taken
			{ EEXIST,       0,            EEXIST,       100 },
			{ EPERM,        EEXIST,       EEXIST,       200 },
		};

		for (const auto& i: Tests)
		{
			CAPTURE(&i - Tests);
			LinkError = i.LinkError;
			MoveError = i.MoveError;
			Count = 0;
			REQUIRE(!replace(Operations));
			REQUIRE(errno == i.Result);
			REQUIRE(Count == i.Count);
			REQUIRE(is_intact());
		}
	}

	SECTION("the temporary name is taken")
	{
		// Created by someone else at the last moment
		static const auto take = [](const char* const Name)
		{
			if (Taken.empty())
			{
				Taken = Name;
				(void)System.Link(Other.c_str(), Name);
			}
		};

		const auto check = [&]
		{
			REQUIRE(replace(Operations));
			REQUIRE(contents(Dir / L"old"sv) == "new");
			REQUIRE(contents(Dir / L"backup"sv) == "old");
			REQUIRE(contents(os::fs::from_native(Taken)) == "other");
			REQUIRE(temporary() == "other");
		};

		SECTION("links")
		{
			Operations.Link = [](const char* const From, const char* const To){ take(To); return System.Link(From, To); };
			check();
		}

		SECTION("no links")
		{
			Operations.Link = [](const char*, const char*){ errno = EPERM; return -1; };
			Operations.Move = [](const char* const From, const char* const To){ take(To); return System.Move(From, To); };
			check();
		}
	}

	SECTION("the file is replaced after it has been set aside")
	{
		const auto check = [&]
		{
			REQUIRE(!replace(Operations));
			REQUIRE(errno == EBUSY);
			REQUIRE(contents(Dir / L"old"sv) == "other");
			REQUIRE(contents(Dir / L"new"sv) == "new");
			REQUIRE(contents(Dir / L"backup"sv) == "ancient");
			REQUIRE(temporary() == "old");
		};

		SECTION("links")
		{
			Operations.Link = [](const char* const From, const char* const To)
			{
				const auto Result = System.Link(From, To);
				if (!Count++)
					(void)rename(Other.c_str(), Old.c_str());
				return Result;
			};
			check();
		}

		SECTION("no links")
		{
			Operations.Link = [](const char*, const char*){ errno = EPERM; return -1; };
			Operations.Move = [](const char* const From, const char* const To)
			{
				const auto Result = System.Move(From, To);
				if (!Count++)
					(void)rename(Other.c_str(), Old.c_str());
				return Result;
			};
			check();
		}
	}

	SECTION("the file is replaced again before the rollback")
	{
		Operations.Rename = [](const char* const From, const char* const To)
		{
			if (To != Backup)
				return System.Rename(From, To);

			(void)rename(Other.c_str(), Old.c_str());
			errno = EIO;
			return -1;
		};

		const auto check = [&]
		{
			REQUIRE(!replace(Operations));
			REQUIRE(errno == EIO);
			REQUIRE(contents(Dir / L"old"sv) == "other");
			REQUIRE(contents(Dir / L"backup"sv) == "ancient");
			REQUIRE(temporary() == "old");
		};

		SECTION("links")
		{
			check();
		}

		SECTION("no links")
		{
			Operations.Link = [](const char*, const char*){ errno = EPERM; return -1; };
			check();
		}
	}

	SECTION("the backup becomes an alias")
	{
		// Of the new file, when everything else is already checked
		static const auto make_alias = []
		{
			if (!Count++)
			{
				unlink(Backup.c_str());
				(void)System.Link(New.c_str(), Backup.c_str());
			}
		};

		const auto check = [&]
		{
			REQUIRE(!replace(Operations));
			REQUIRE(errno == EINVAL);
			REQUIRE(contents(Dir / L"old"sv) == "old");
			REQUIRE(contents(Dir / L"new"sv) == "new");
			REQUIRE(contents(Dir / L"backup"sv) == "new");
			REQUIRE(names(Dir / L"*"sv).size() == 4u);
		};

		SECTION("exchange")
		{
			Operations.Exchange = [](const char* const From, const char* const To){ make_alias(); return System.Exchange(From, To); };
			check();
		}

		SECTION("links")
		{
			Operations.Link = [](const char* const From, const char* const To){ make_alias(); return System.Link(From, To); };
			check();
		}

		SECTION("no links")
		{
			Operations.Link = [](const char*, const char*){ make_alias(); errno = EPERM; return -1; };
			check();
		}
	}
}

#ifdef __APPLE__
TEST_CASE("fs.posix.move.case")
{
	temp_directory const Dir;
	REQUIRE(create(Dir / L"name"sv, "1"));
	REQUIRE(os::fs::move_file(Dir / L"name"sv, Dir / L"NAME"sv));
	REQUIRE(names(Dir / L"*"sv) == std::set{ L"NAME"s });
	REQUIRE(contents(Dir / L"NAME"sv) == "1");

	// Another name of the same file
	REQUIRE(os::fs::create_hard_link(Dir / L"hard"sv, Dir / L"NAME"sv, nullptr));
	REQUIRE(!os::fs::move_file(Dir / L"NAME"sv, Dir / L"hard"sv));
	REQUIRE(errno == EEXIST);
}

TEST_CASE("fs.macos.hidden")
{
	temp_directory const Dir;
	REQUIRE(create(Dir / L"file"sv));
	REQUIRE(create(Dir / L".dot"sv));
	REQUIRE(os::fs::create_directory(Dir / L"directory"sv));
	REQUIRE(symlink("file", Dir.native("link").c_str()) == 0);
	REQUIRE(symlink("missing", Dir.native("dangling").c_str()) == 0);
	for (const auto Name: { "file", ".dot", "directory", "link", "dangling" })
	{
		const auto Path = Dir / os::fs::from_native(Name);
		const auto Native = Dir.native(Name);
		struct stat Before, After;
		REQUIRE(lstat(Native.c_str(), &Before) == 0);
		REQUIRE(lchflags(Native.c_str(), Before.st_flags | UF_NODUMP) == 0);
		const auto Attributes = os::fs::get_file_attributes(Path);
		REQUIRE(os::fs::set_file_attributes(Path, Attributes | FILE_ATTRIBUTE_HIDDEN));
		REQUIRE(os::fs::get_file_attributes(Path) & FILE_ATTRIBUTE_HIDDEN);
		os::fs::find_data Data;
		REQUIRE(os::fs::get_find_data(Path, Data));
		REQUIRE(Data.Attributes & FILE_ATTRIBUTE_HIDDEN);
		bool Found = false;
		for (const auto& Entry: os::fs::enum_files(Dir / L"*"sv))
			if (Entry.FileName == os::fs::from_native(Name))
			{
				Found = true;
				REQUIRE(Entry.Attributes & FILE_ATTRIBUTE_HIDDEN);
			}
		REQUIRE(Found);
		REQUIRE(os::fs::set_file_attributes(Path, Attributes & ~FILE_ATTRIBUTE_HIDDEN));
		REQUIRE(lstat(Native.c_str(), &After) == 0);
		REQUIRE(After.st_flags == (Before.st_flags | UF_NODUMP));
		REQUIRE(!!(os::fs::get_file_attributes(Path) & FILE_ATTRIBUTE_HIDDEN) == (Name == ".dot"sv));
		REQUIRE(lchflags(Native.c_str(), Before.st_flags) == 0);
	}
}

TEST_CASE("fs.macos.trash.paths")
{
	temp_directory const Dir;
	REQUIRE(create(Dir / L"file"sv));
	REQUIRE(symlink("file", Dir.native("link").c_str()) == 0);
	os::fs::trash_object Object;
	REQUIRE(os::fs::get_trash_object(Dir / L"link"sv, Object));
	REQUIRE(Object.Name == "link");
	REQUIRE(!os::fs::get_trash_object(Dir / L"link/"sv, Object));
	REQUIRE(errno == ENOTDIR);
	REQUIRE(!os::fs::get_trash_object(Dir / L"."sv, Object));
	REQUIRE(!os::fs::get_trash_object(L"/"sv, Object));
	REQUIRE(!os::fs::get_trash_object(L""sv, Object));
	REQUIRE(!os::fs::get_trash_object(Dir / L"missing"sv, Object));
	REQUIRE(errno == ENOENT);
}

#else
TEST_CASE("fs.posix.trash")
{
	temp_directory const Dir;

	// Never the real one
	const auto Previous = getenv("XDG_DATA_HOME");
	const auto PreviousValue = Previous? std::optional<std::string>(Previous) : std::nullopt;
	REQUIRE(setenv("XDG_DATA_HOME", Dir.native("data").c_str(), 1) == 0);
	SCOPE_EXIT
	{
		if (PreviousValue)
			setenv("XDG_DATA_HOME", PreviousValue->c_str(), 1);
		else
			unsetenv("XDG_DATA_HOME");
	};

	const auto Files = Dir / L"data/Trash/files/"sv, Info = Dir / L"data/Trash/info/"sv;
	const auto Name = L"a b%\x142"sv;

	REQUIRE(create(Dir / Name, "1"));
	REQUIRE(os::fs::move_to_recycle_bin(Dir / Name));
	REQUIRE(!os::fs::exists(Dir / Name));
	REQUIRE(contents(Files + Name) == "1");

	string RealDir;
	REQUIRE(os::fs::get_real_path(Dir.path(), RealDir));
	const auto InfoData = contents(Info + Name + L".trashinfo"sv);
	const auto Prefix = "[Trash Info]\nPath=" + os::fs::encode_trash_path(os::fs::to_native(RealDir)) + "/a%20b%25%C5%82\nDeletionDate=";
	REQUIRE(InfoData.starts_with(Prefix));
	REQUIRE(InfoData.size() == Prefix.size() + "2000-01-01T00:00:00\n"sv.size());

	struct stat Status;
	REQUIRE(stat(Dir.native("data/Trash").c_str(), &Status) == 0);
	REQUIRE((Status.st_mode & 07777) == 0700u);

	// The same name again
	REQUIRE(create(Dir / Name, "2"));
	REQUIRE(os::fs::move_to_recycle_bin(Dir / Name));
	REQUIRE(contents(Files + Name) == "1");
	REQUIRE(contents(Files + Name + L".2"sv) == "2");
	REQUIRE(names(Info + L"*"sv).size() == 2u);

	// The link, not the target
	REQUIRE(mkdir(Dir.native("directory").c_str(), 0700) == 0);
	REQUIRE(create(Dir / L"directory/file"sv, "3"));
	REQUIRE(symlink(Dir.native("directory").c_str(), Dir.native("link").c_str()) == 0);
	REQUIRE(os::fs::move_to_recycle_bin(Dir / L"link"sv));
	REQUIRE(std::filesystem::is_symlink(Dir.native("data/Trash/files/link")));
	REQUIRE(contents(Dir / L"directory/file"sv) == "3");

	// Everything at once
	REQUIRE(os::fs::move_to_recycle_bin(Dir / L"directory/"sv));
	REQUIRE(!os::fs::exists(Dir / L"directory"sv));
	REQUIRE(contents(Files + L"directory/file"sv) == "3");

	// The trash cannot be moved to itself, nor anything from it
	for (const auto& i: { Files + Name, Dir / L"data/Trash"sv, Dir / L"data"sv })
	{
		const os::fs::trash_directory Trash{ os::fs::to_native(RealDir) + "/data/Trash", {} };
		os::fs::trash_object Object;
		REQUIRE(os::fs::get_trash_object(i, Object));
		REQUIRE(!os::fs::is_trash_usable(Object, Trash));
	}

	REQUIRE(!os::fs::move_to_recycle_bin(Dir / L"missing"sv));
	REQUIRE(errno == ENOENT);
	REQUIRE(names(Info + L"*"sv).size() == 4u);

	// On other file systems the paths are relative to the top directory
	REQUIRE(mkdir(Dir.native("top").c_str(), 0700) == 0);
	REQUIRE(create(Dir / L"top/file"sv, "4"));
	const auto Top = os::fs::to_native(RealDir) + "/top";
	os::fs::trash_object Object;
	REQUIRE(os::fs::get_trash_object(Dir / L"top/file"sv, Object));
	REQUIRE(os::fs::move_to_trash(Object, { Top + "/.Trash-1", Top }));
	REQUIRE(contents(Dir / L"top/.Trash-1/files/file"sv) == "4");
	REQUIRE(contents(Dir / L"top/.Trash-1/info/file.trashinfo"sv).starts_with("[Trash Info]\nPath=file\n"));

	// A planted link instead of the trash
	REQUIRE(create(Dir / L"top/file"sv, "5"));
	REQUIRE(symlink(Dir.native("data").c_str(),Dir.native("top/.Trash-2").c_str()) == 0);
	REQUIRE(!os::fs::is_trash_usable(Object, { Top + "/.Trash-2", Top }));
	REQUIRE(!os::fs::move_to_trash(Object, { Top + "/.Trash-2", Top }));
	REQUIRE(contents(Dir / L"top/file"sv) == "5");
}
#endif
#endif
#endif
