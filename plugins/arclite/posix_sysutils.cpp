// sysutils.hpp for non-Windows platforms

#include "utils.hpp"
#include "farutils.hpp"
#include "sysutils.hpp"
#include "error.hpp"

#include <string_utils.hpp>
#include <posix/native_name.hpp>
#include <posix/mac_stat.hpp>

#include <random>
#include <system_error>

#include <dirent.h>
#include <fcntl.h>
#include <grp.h>
#include <locale.h>
#include <pwd.h>
#include <sys/stat.h>
#ifdef __linux__
#include <sys/sysmacros.h>
#endif
#include <unistd.h>
#include <wctype.h>
#ifdef __APPLE__
#include <stdio.h>
#include <xlocale.h>
#endif

using posix::from_native;
using posix::to_native;

string get_system_message(HRESULT hr, DWORD)
{
	int code = 0;
	if (HRESULT_FACILITY(hr) == FACILITY_ERRNO)
		code = static_cast<int>(HRESULT_CODE(hr));
	else if (hr == E_OUTOFMEMORY)
		code = ENOMEM;
	else if (hr == E_INVALIDARG)
		code = EINVAL;
	else if (hr == E_NOTIMPL)
		code = ENOSYS;
	else if (hr == E_ABORT)
		code = ECANCELED;

	std::wostringstream st;
	if (code)
		st << from_native(std::generic_category().message(code)) << L" (0x"sv << std::hex << std::uppercase << std::setw(8) << std::setfill(L'0') << hr << L')';
	else
		st << L"HRESULT: 0x"sv << std::hex << std::uppercase << std::setw(8) << std::setfill(L'0') << hr;
	return st.str();
}

string ansi_to_unicode(const std::string_view str, unsigned code_page)
{
	if (code_page != CP_ACP && code_page != CP_UTF8)
		FAIL(HRESULT_FROM_WIN32(EINVAL));

	return from_native(str);
}

std::string unicode_to_ansi(const string_view str, unsigned code_page)
{
	if (code_page != CP_ACP && code_page != CP_UTF8)
		FAIL(HRESULT_FROM_WIN32(EINVAL));

	auto result = to_native(str);
	if (result.empty() && !str.empty())
		FAIL(HRESULT_FROM_WIN32(EILSEQ));
	return result;
}

// %NAME%, as in Windows: unknown names are left as is
string expand_env_vars(const string& str)
{
	string result;
	size_t pos = 0;
	while (true)
	{
		const auto begin = str.find(L'%', pos);
		const auto end = begin == str.npos? str.npos : str.find(L'%', begin + 1);
		if (end == str.npos)
			return result.append(str, pos);

		const auto name = to_native(string_view(str).substr(begin + 1, end - begin - 1));
		if (const auto value = name.empty()? nullptr : std::getenv(name.c_str()))
		{
			result.append(str, pos, begin - pos);
			result += from_native(value);
			pos = end + 1;
		}
		else
		{
			result.append(str, pos, end - pos);
			pos = end;
		}
	}
}

string get_current_directory()
{
	for (std::vector<char> buf(1024); ; buf.resize(buf.size() * 2))
	{
		if (getcwd(buf.data(), buf.size()))
			return from_native(buf.data());

		if (errno != ERANGE)
			FAIL(HRESULT_FROM_WIN32(GetLastError()));
	}
}

string get_full_path_name(const string& path)
{
	const auto full_path = path.starts_with(L'/')? path : add_trailing_slash(get_current_directory()) + path;
	std::vector<string_view> parts;
	for (size_t pos = 0; pos < full_path.size();)
	{
		const auto end = std::min(full_path.find(L'/', pos), full_path.size());
		const auto part = string_view(full_path).substr(pos, end - pos);
		if (part == L".."sv)
		{
			if (!parts.empty())
				parts.pop_back();
		}
		else if (!part.empty() && part != L"."sv)
			parts.push_back(part);
		pos = end + 1;
	}

	string result;
	for (const auto& part: parts)
		result.append(1, L'/').append(part);
	return result.empty()? L"/"s : result;
}

//-----------------------------------------------------------------------------

static const uint64_t c_unix_epoch = 11644473600ULL;
static const uint64_t c_ticks = 10000000ULL;

FILETIME to_filetime(const timespec& time)
{
	const auto seconds = static_cast<int64_t>(time.tv_sec) + static_cast<int64_t>(c_unix_epoch);
	if (seconds < 0 || static_cast<uint64_t>(seconds) > std::numeric_limits<uint64_t>::max() / c_ticks - 1)
		return {};

	const auto value = static_cast<uint64_t>(seconds) * c_ticks + static_cast<uint64_t>(time.tv_nsec) / 100;
	return { static_cast<DWORD>(value), static_cast<DWORD>(value >> 32) };
}

timespec to_timespec(const FILETIME& time)
{
	const auto value = filetime_to_uint(time);
	timespec result{};
	result.tv_sec = static_cast<time_t>(static_cast<int64_t>(value / c_ticks) - static_cast<int64_t>(c_unix_epoch));
	result.tv_nsec = static_cast<long>(value % c_ticks * 100);
	return result;
}

// Not a link target: links are not followed anywhere in this file, except for the archives themselves
static bool read_status(int dir, const char* name, FindData& data) noexcept
{
	timespec mtime, atime, chtime, btime;
#ifdef __APPLE__
	posix::mac_file_status st;
	if (posix::mac_read_status(dir, name, st))
		return false;
	mtime = st.stx_mtime;
	atime = st.stx_atime;
	chtime = st.stx_ctime;
	btime = st.stx_btime;
	struct stat ids;
	if (fstatat(dir, name, &ids, AT_SYMLINK_NOFOLLOW))
		return false;
	data.uid = ids.st_uid;
	data.gid = ids.st_gid;
#else
	struct statx st;
	if (statx(dir, name, AT_SYMLINK_NOFOLLOW | AT_NO_AUTOMOUNT, STATX_BASIC_STATS | STATX_BTIME, &st))
		return false;
	const auto convert = [](const statx_timestamp& time)
	{
		timespec result{};
		result.tv_sec = time.tv_sec;
		result.tv_nsec = time.tv_nsec;
		return result;
	};
	mtime = convert(st.stx_mtime);
	atime = convert(st.stx_atime);
	chtime = convert(st.stx_ctime);
	btime = st.stx_mask & STATX_BTIME? convert(st.stx_btime) : mtime;
	data.uid = st.stx_uid;
	data.gid = st.stx_gid;
#endif
	const mode_t mode = st.stx_mode;
	data.mode = mode;
	data.ftLastWriteTime = to_filetime(mtime);
	data.ftLastAccessTime = to_filetime(atime);
	data.ftChangeTime = to_filetime(chtime);
	data.ftCreationTime = to_filetime(btime);
	data.set_size(S_ISREG(mode)? static_cast<uint64_t>(st.stx_size) : 0);
	data.dwFileAttributes =
		(S_ISDIR(mode)? FILE_ATTRIBUTE_DIRECTORY : 0u) |
		(S_ISLNK(mode)? FILE_ATTRIBUTE_REPARSE_POINT : 0u) |
		(!S_ISREG(mode) && !S_ISDIR(mode) && !S_ISLNK(mode)? FILE_ATTRIBUTE_DEVICE : 0u) |
		(!S_ISLNK(mode) && !(mode & (S_IWUSR | S_IWGRP | S_IWOTH))? FILE_ATTRIBUTE_READONLY : 0u);
	return true;
}

static void set_name(FindData& data, string&& name)
{
	if (name.starts_with(L'.'))
		data.dwFileAttributes |= FILE_ATTRIBUTE_HIDDEN;
	if (!data.dwFileAttributes)
		data.dwFileAttributes = FILE_ATTRIBUTE_NORMAL;
	data.cFileName = std::move(name);
}

bool get_find_data_at(int dir, const char* name, FindData& data) noexcept
{
	if (!read_status(dir, name, data))
		return false;
	set_name(data, from_native(name));
	return true;
}

[[noreturn]] static void fail_file(int error, const string_view path)
{
	throw Error(HRESULT_FROM_WIN32(static_cast<DWORD>(error)), path, __FILE__, __LINE__);
}

#define CHECK_FILE(code, path) do { if (!(code)) fail_file(errno, path); } while(false)

static void close_fd(int& fd) noexcept
{
	if (fd == -1)
		return;

	const auto saved_errno = errno;
	::close(fd);
	errno = saved_errno;
	fd = -1;
}

File::File() noexcept: h_file(-1)
{
}

File::~File() noexcept
{
	close();
}

File::File(const string_view file_path, DWORD desired_access, DWORD share_mode, DWORD creation_disposition, DWORD flags_and_attributes):
	h_file(-1)
{
	open(file_path, desired_access, share_mode, creation_disposition, flags_and_attributes);
}

void File::open(const string_view file_path, DWORD desired_access, DWORD share_mode, DWORD creation_disposition, DWORD flags_and_attributes)
{
	CHECK_FILE(open_nt(file_path, desired_access, share_mode, creation_disposition, flags_and_attributes), file_path);
}

bool File::open_nt(const string_view file_path, DWORD desired_access, DWORD, DWORD creation_disposition, DWORD flags_and_attributes) noexcept
{
	close();
	m_file_path = file_path;

	const bool can_read = (desired_access & (GENERIC_READ | FILE_READ_DATA)) != 0;
	const bool can_write = (desired_access & (GENERIC_WRITE | FILE_WRITE_DATA | FILE_APPEND_DATA)) != 0;

	// O_NONBLOCK: do not hang if it is a FIFO
	int flags = O_CLOEXEC | O_NOCTTY | O_NONBLOCK | (can_write? can_read? O_RDWR : O_WRONLY : O_RDONLY);
	switch (creation_disposition)
	{
	case CREATE_NEW:
		flags |= O_CREAT | O_EXCL; break;
	case CREATE_ALWAYS:
		flags |= O_CREAT | O_TRUNC; break;
	case OPEN_ALWAYS:
		flags |= O_CREAT; break;
	case TRUNCATE_EXISTING:
		flags |= O_TRUNC; break;
	}

	// A temporary file gets its final mode when it is complete, see File::replace
	const mode_t mode = flags_and_attributes & FILE_ATTRIBUTE_TEMPORARY? 0600 : 0666;

	do
		h_file = ::open(to_native(file_path).c_str(), flags, mode);
	while (h_file == -1 && errno == EINTR);

	if (h_file == -1)
		return false;

	struct stat st;
	if (fstat(h_file, &st))
	{
		close_fd(h_file);
		return false;
	}

	if (!S_ISREG(st.st_mode) && !S_ISBLK(st.st_mode))
	{
		close_fd(h_file);
		errno = S_ISDIR(st.st_mode)? EISDIR : ENOTSUP;
		return false;
	}

	return true;
}

void File::close() noexcept
{
	close_fd(h_file);
}

uint64_t File::size() const
{
	uint64_t file_size;
	CHECK_FILE(size_nt(file_size), m_file_path);
	return file_size;
}

bool File::size_nt(uint64_t& file_size) const noexcept
{
	struct stat st;
	if (fstat(h_file, &st))
		return false;

	if (S_ISREG(st.st_mode))
	{
		file_size = static_cast<uint64_t>(st.st_size);
		return true;
	}

	// Block device
	const auto pos = lseek(h_file, 0, SEEK_CUR);
	const auto end = pos == -1? -1 : lseek(h_file, 0, SEEK_END);
	if (end == -1 || lseek(h_file, pos, SEEK_SET) == -1)
		return false;

	file_size = static_cast<uint64_t>(end);
	return true;
}

size_t File::read(void* data, size_t size) const
{
	size_t size_read;
	CHECK_FILE(read_nt(data, size, size_read), m_file_path);
	return size_read;
}

// As in Windows, less than requested means the end of the file
bool File::read_nt(void* data, size_t size, size_t& size_read) const noexcept
{
	size_read = 0;
	while (size_read != size)
	{
		const auto result = ::read(h_file, static_cast<char*>(data) + size_read, std::min(size - size_read, size_t{ 1 } << 30));
		if (!result)
			break;
		if (result > 0)
			size_read += static_cast<size_t>(result);
		else if (errno != EINTR)
			return false;
	}
	return true;
}

size_t File::write(const void* data, size_t size) const
{
	size_t size_written;
	CHECK_FILE(write_nt(data, size, size_written), m_file_path);
	return size_written;
}

// All or nothing. After an error the position is restored, so the call can be repeated.
bool File::write_nt(const void* data, size_t size, size_t& size_written) const noexcept
{
	size_written = 0;
	while (size_written != size)
	{
		const auto result = ::write(h_file, static_cast<const char*>(data) + size_written, std::min(size - size_written, size_t{ 1 } << 30));
		if (result > 0)
		{
			size_written += static_cast<size_t>(result);
		}
		else if (!result || errno != EINTR)
		{
			const auto saved_errno = result? errno : EIO;
			lseek(h_file, -static_cast<off_t>(size_written), SEEK_CUR);
			size_written = 0;
			errno = saved_errno;
			return false;
		}
	}
	return true;
}

void File::set_time(const FILETIME& ctime, const FILETIME& atime, const FILETIME& mtime, const FILETIME& chtime) const
{
	CHECK_FILE(set_time_nt(ctime, atime, mtime, chtime), m_file_path);
}

bool set_fd_time(int fd, const FILETIME& atime, const FILETIME& mtime) noexcept
{
	const auto convert = [](const FILETIME& time)
	{
		timespec result{};
		if (filetime_to_uint(time))
			result = to_timespec(time);
		else
			result.tv_nsec = UTIME_OMIT;
		return result;
	};
	const timespec times[]{ convert(atime), convert(mtime) };
	return futimens(fd, times) == 0;
}

// The creation and change times belong to the file system
bool File::set_time_nt(const FILETIME&, const FILETIME& atime, const FILETIME& mtime, const FILETIME&) const noexcept
{
	return set_fd_time(h_file, atime, mtime);
}

uint64_t File::set_pos(int64_t offset, DWORD method) const
{
	uint64_t new_pos;
	CHECK_FILE(set_pos_nt(offset, method, &new_pos), m_file_path);
	return new_pos;
}

bool File::set_pos_nt(int64_t offset, DWORD method, uint64_t* new_pos) const noexcept
{
	const auto pos = lseek(h_file, offset, method == FILE_BEGIN? SEEK_SET : method == FILE_CURRENT? SEEK_CUR : SEEK_END);
	if (pos == -1)
		return false;
	if (new_pos)
		*new_pos = static_cast<uint64_t>(pos);
	return true;
}

void File::set_end() const
{
	CHECK_FILE(set_end_nt(), m_file_path);
}

bool File::set_end_nt() const noexcept
{
	const auto pos = lseek(h_file, 0, SEEK_CUR);
	return pos != -1 && !ftruncate(h_file, pos);
}

bool File::get_info_nt(FindData& info) const noexcept
{
	// The name is set by the caller. The status is of the opened file, not of the link to it.
#ifdef __APPLE__
	struct stat st;
	if (fstat(h_file, &st))
		return false;
	info.mode = st.st_mode;
	info.uid = st.st_uid;
	info.gid = st.st_gid;
	info.ftLastWriteTime = to_filetime(st.st_mtimespec);
	info.ftLastAccessTime = to_filetime(st.st_atimespec);
	info.ftChangeTime = to_filetime(st.st_ctimespec);
	info.ftCreationTime = to_filetime(st.st_birthtimespec);
#else
	struct stat st;
	if (fstat(h_file, &st))
		return false;
	info.mode = st.st_mode;
	info.uid = st.st_uid;
	info.gid = st.st_gid;
	info.ftLastWriteTime = to_filetime(st.st_mtim);
	info.ftLastAccessTime = to_filetime(st.st_atim);
	info.ftChangeTime = to_filetime(st.st_ctim);
	info.ftCreationTime = info.ftLastWriteTime;
#endif
	uint64_t file_size;
	if (!size_nt(file_size))
		return false;
	info.set_size(file_size);
	info.dwFileAttributes = st.st_mode & (S_IWUSR | S_IWGRP | S_IWOTH)? FILE_ATTRIBUTE_NORMAL : FILE_ATTRIBUTE_READONLY;
	return true;
}

// A dangling link exists too: creating a file with its name fails or writes somewhere else
bool File::exists(const string_view file_path) noexcept
{
	return attributes(file_path) != INVALID_FILE_ATTRIBUTES;
}

DWORD File::attributes(const string_view file_path) noexcept
{
	FindData data;
	return get_find_data_nt(file_path, data)? data.dwFileAttributes : INVALID_FILE_ATTRIBUTES;
}

void File::delete_file(const string_view file_path)
{
	CHECK_FILE(delete_file_nt(file_path), file_path);
}

bool File::delete_file_nt(const string_view file_path) noexcept
{
	return !unlink(to_native(file_path).c_str());
}

void File::create_dir(const string_view dir_path)
{
	CHECK_FILE(create_dir_nt(dir_path), dir_path);
}

bool File::create_dir_nt(const string_view dir_path) noexcept
{
	return !mkdir(to_native(dir_path).c_str(), 0777);
}

void File::remove_dir(const string_view dir_path)
{
	CHECK_FILE(remove_dir_nt(dir_path), dir_path);
}

bool File::remove_dir_nt(const string_view dir_path) noexcept
{
	return !rmdir(to_native(dir_path).c_str());
}

void File::move_file(const string_view file_path, const string_view new_path, DWORD flags)
{
	CHECK_FILE(move_file_nt(file_path, new_path, flags), new_path);
}

bool rename_no_replace(int dir, const char* name, int new_dir, const char* new_name) noexcept
{
#ifdef __APPLE__
	if (!renameatx_np(dir, name, new_dir, new_name, RENAME_EXCL))
		return true;
	if (errno != ENOTSUP && errno != EINVAL)
		return false;
#else
	if (!renameat2(dir, name, new_dir, new_name, RENAME_NOREPLACE))
		return true;
	if (errno != EINVAL && errno != ENOSYS)
		return false;
#endif
	// The file system cannot do this. A link never replaces anything either.
	if (!linkat(dir, name, new_dir, new_name, 0))
		return !unlinkat(dir, name, 0);
	if (errno == EEXIST)
		return false;

	// No links too, e.g. FAT. All that is left is to check.
	struct stat st;
	if (!fstatat(new_dir, new_name, &st, AT_SYMLINK_NOFOLLOW))
	{
		errno = EEXIST;
		return false;
	}
	return errno == ENOENT && !renameat(dir, name, new_dir, new_name);
}

bool File::move_file_nt(const string_view file_path, const string_view new_path, DWORD flags) noexcept
{
	const auto source = to_native(file_path), target = to_native(new_path);
	return flags & MOVEFILE_REPLACE_EXISTING?
		!rename(source.c_str(), target.c_str()) :
		rename_no_replace(AT_FDCWD, source.c_str(), AT_FDCWD, target.c_str());
}

FindData File::get_find_data(const string_view file_path)
{
	FindData find_data;
	CHECK_FILE(get_find_data_nt(file_path, find_data), file_path);
	return find_data;
}

bool File::get_find_data_nt(const string_view file_path, FindData& find_data) noexcept
{
	if (!read_status(AT_FDCWD, to_native(file_path).c_str(), find_data))
		return false;
	set_name(find_data, extract_file_name(del_trailing_slash(file_path)));
	return true;
}

void File::replace(const string_view temp_path, const string_view file_path, bool overwrite)
{
	const auto native_path = to_native(file_path);

	// Replace the archive, not the link to it
	auto real_path = native_path;
	struct stat st;
	bool exists = false;
	if (overwrite && !lstat(native_path.c_str(), &st))
	{
		if (S_ISLNK(st.st_mode))
		{
			const std::unique_ptr<char, decltype(&std::free)> resolved(realpath(native_path.c_str(), nullptr), &std::free);
			CHECK_FILE(resolved, file_path);
			real_path = resolved.get();
			CHECK_FILE(!stat(real_path.c_str(), &st), file_path);
		}
		if (!S_ISREG(st.st_mode))
			fail_file(EINVAL, file_path);
		exists = true;
	}

	int fd = ::open(to_native(temp_path).c_str(), O_WRONLY | O_CLOEXEC | O_NOFOLLOW);
	CHECK_FILE(fd != -1, temp_path);
	GUARD(close_fd(fd));

	if (exists)
	{
		// The owner can be changed only by root, a different group is not a reason to fail
		if (fchown(fd, st.st_uid, st.st_gid) && errno != EPERM)
			fail_file(errno, temp_path);
		CHECK_FILE(!fchmod(fd, st.st_mode & 0777), temp_path);
	}
	else
	{
		const auto mask = umask(077);
		umask(mask);
		CHECK_FILE(!fchmod(fd, 0666 & ~mask), temp_path);
	}

	CHECK_FILE(!fsync(fd), temp_path);

	const auto native_temp = to_native(temp_path);
	if (overwrite)
		CHECK_FILE(!rename(native_temp.c_str(), real_path.c_str()), file_path);
	else
		CHECK_FILE(rename_no_replace(AT_FDCWD, native_temp.c_str(), AT_FDCWD, real_path.c_str()), file_path);
}

#undef CHECK_FILE

//-----------------------------------------------------------------------------

FileEnum::FileEnum(const string_view file_mask) noexcept:
	file_mask(file_mask)
{
}

FileEnum::~FileEnum()
{
	if (dir)
		closedir(static_cast<DIR*>(dir));
}

bool FileEnum::next()
{
	bool more;
	if (!next_nt(more))
		fail_file(errno, file_mask);
	return more;
}

bool FileEnum::next_nt(bool& more) noexcept
{
	more = false;

	if (!list_dir)
	{
		if (finished)
			return true;
		if (!File::get_find_data_nt(file_mask, find_data))
			return false;
		finished = more = true;
		return true;
	}

	if (finished)
		return true;

	if (!dir)
	{
		// Do not follow a link if it has just replaced the directory
		auto fd = ::open(to_native(file_mask).c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		if (fd == -1)
			return false;
		dir = fdopendir(fd);
		if (!dir)
		{
			close_fd(fd);
			return false;
		}
	}

	const auto stream = static_cast<DIR*>(dir);
	while (true)
	{
		errno = 0;
		const auto entry = readdir(stream);
		if (!entry)
		{
			if (errno)
				return false;
			finished = true;
			return true;
		}

		const std::string_view name(entry->d_name);
		if (name == "."sv || name == ".."sv)
			continue;

		if (!get_find_data_at(dirfd(stream), entry->d_name, find_data))
		{
			if (errno == ENOENT) // deleted in the meantime
				continue;
			return false;
		}

		more = true;
		return true;
	}
}

DirList::DirList(const string_view dir_path) noexcept:
	FileEnum(dir_path)
{
	list_dir = true;
}

//-----------------------------------------------------------------------------

string get_temp_path()
{
	const auto path = std::getenv("TMPDIR");
	return path && *path == '/'? from_native(path) : L"/tmp"s;
}

TempFile::TempFile()
{
	auto name = to_native(add_trailing_slash(get_temp_path()) + L"arclite-XXXXXX"sv);
	auto fd = mkstemp(name.data());
	CHECK_SYS(fd != -1);
	close_fd(fd);
	path = from_native(name);
}

TempFile::~TempFile()
{
	File::delete_file_nt(path);
}

string read_symlink(const string_view path)
{
	const auto native_path = to_native(path);
	for (std::vector<char> buf(1024); ; buf.resize(buf.size() * 2))
	{
		const auto size = readlink(native_path.c_str(), buf.data(), buf.size());
		if (size == -1)
			fail_file(errno, path);
		if (static_cast<size_t>(size) < buf.size())
			return from_native({ buf.data(), static_cast<size_t>(size) });
	}
}

// The functions of the system are slow and the result is the same for most files
template<typename get_type>
static string get_cached_name(std::map<unsigned, string>& cache, unsigned id, const get_type& get)
{
	const auto [iter, inserted] = cache.try_emplace(id);
	if (inserted)
	{
		if (const auto data = get(id))
			iter->second = from_native(data);
	}
	return iter->second;
}

string get_user_name(unsigned uid)
{
	static std::map<unsigned, string> cache;
	return get_cached_name(cache, uid, [](unsigned id)
	{
		const auto data = getpwuid(id);
		return data? data->pw_name : nullptr;
	});
}

string get_group_name(unsigned gid)
{
	static std::map<unsigned, string> cache;
	return get_cached_name(cache, gid, [](unsigned id)
	{
		const auto data = getgrgid(id);
		return data? data->gr_name : nullptr;
	});
}

string format_file_time(const FILETIME& file_time)
{
	const auto time = to_timespec(file_time).tv_sec;
	tm local_time;
	CHECK_SYS(localtime_r(&time, &local_time));
	char buf[256];
	return from_native({ buf, strftime(buf, sizeof(buf), "%Y-%m-%d %X", &local_time) });
}

locale_t get_ctype_locale()
{
	static const auto locale = []
	{
		// Names and texts are in UTF-8 regardless of the locale of the process
		for (const auto name: { "C.UTF-8", "UTF-8", "en_US.UTF-8", "" })
		{
			if (const auto result = newlocale(LC_CTYPE_MASK, name, locale_t{}))
				return result;
		}
		FAIL(HRESULT_FROM_WIN32(GetLastError()));
	}();
	return locale;
}

wchar_t upcase_char(wchar_t chr)
{
	return static_cast<wchar_t>(towupper_l(static_cast<wint_t>(chr), get_ctype_locale()));
}

string upcase(const string_view str)
{
	string up_str{ str };
	for (auto& i: up_str)
		i = upcase_char(i);
	return up_str;
}

string create_guid()
{
	std::random_device device;
	std::wostringstream st;
	st << std::hex << std::uppercase << std::setfill(L'0');
	for (size_t i = 0; i != 4; ++i)
		st << std::setw(8) << (device() & 0xFFFFFFFFu);

	auto digits = st.str();
	// Version 4, variant 1
	digits[12] = L'4';
	digits[16] = L"89AB"[digits[16] % 4];
	for (const auto pos: { 20, 16, 12, 8 })
		digits.insert(pos, 1, L'-');
	return L'{' + digits + L'}';
}
