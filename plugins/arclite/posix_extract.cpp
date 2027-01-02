#include "utils.hpp"
#include "sysutils.hpp"
#include "error.hpp"
#include "posix_extract.hpp"

#include <string_utils.hpp>
#include <posix/native_name.hpp>

#include <random>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

using posix::from_native;
using posix::to_native;

static constexpr int c_dir_flags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;

[[noreturn]] static void fail_path(int error, const string_view path)
{
	throw Error(HRESULT_FROM_WIN32(static_cast<DWORD>(error)), path, __FILE__, __LINE__);
}

#define CHECK_PATH(code, path) do { if (!(code)) fail_path(errno, path); } while(false)

static mode_t get_umask()
{
	static const auto mask = []
	{
		const auto result = umask(077);
		umask(result);
		return result;
	}();
	return mask;
}

static std::string get_temp_name()
{
	static constexpr char digits[] = "0123456789abcdef";
	std::random_device device;
	std::string result = ".arclite-";
	for (size_t i = 0; i != 16; ++i)
		result += digits[device() % 16];
	return result;
}

static std::vector<string_view> split_path(const string_view path)
{
	std::vector<string_view> result;
	for (size_t pos = 0; pos < path.size();)
	{
		const auto end = std::min(path.find(L'/', pos), path.size());
		if (end != pos)
			result.push_back(path.substr(pos, end - pos));
		pos = end + 1;
	}
	return result;
}

struct ExtractRoot::Parent
{
	explicit Parent(int fd): fd(fd) {}
	Parent(Parent&& rhs) noexcept: fd(rhs.release()), depth(rhs.depth), name(std::move(rhs.name)) {}
	Parent& operator=(Parent&&) = delete;
	~Parent()
	{
		const auto saved_errno = errno;
		if (fd != -1)
			::close(fd);
		errno = saved_errno;
	}

	void reset(int new_fd)
	{
		::close(fd);
		fd = new_fd;
	}

	int release()
	{
		return std::exchange(fd, -1);
	}

	int fd;
	size_t depth{};
	std::string name;
};

ExtractRoot::ExtractRoot(const string_view dst_dir):
	prefix(add_trailing_slash(dst_dir)),
	root_fd(::open(dst_dir.empty()? "." : to_native(dst_dir).c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC))
{
	CHECK_PATH(root_fd != -1, dst_dir);
}

ExtractRoot::~ExtractRoot()
{
	::close(root_fd);
}

ExtractRoot::Parent ExtractRoot::open_parent(const string_view path) const
{
	if (!path.starts_with(prefix))
		fail_path(EINVAL, path);

	const auto parts = split_path(path.substr(prefix.size()));
	if (parts.empty())
		fail_path(EINVAL, path);

	std::vector<std::string> names;
	for (const auto& part: parts)
	{
		auto name = to_native(part);
		// See correct_filename. to_native returns nothing if the name cannot be represented.
		if (name.empty() || name == "." || name == ".." || name.find('/') != name.npos)
			fail_path(EINVAL, path);
		names.push_back(std::move(name));
	}

	Parent parent(fcntl(root_fd, F_DUPFD_CLOEXEC, 0));
	CHECK_PATH(parent.fd != -1, path);

	for (const auto& name: std::span(names).first(names.size() - 1))
	{
		const auto fd = openat(parent.fd, name.c_str(), c_dir_flags);
		CHECK_PATH(fd != -1, path);
		parent.reset(fd);
		++parent.depth;
	}
	parent.name = std::move(names.back());
	return parent;
}

bool ExtractRoot::get_find_data_nt(const string_view path, FindData& data) const
{
	try
	{
		const auto parent = open_parent(path);
		return get_find_data_at(parent.fd, parent.name.c_str(), data);
	}
	catch (const Error&)
	{
		// It will be reported when the file is created
		return false;
	}
}

void ExtractRoot::create_dir(const string_view path)
{
	const auto parent = open_parent(path);
	if (!mkdirat(parent.fd, parent.name.c_str(), 0777))
	{
		created_dirs.emplace(path);
		return;
	}

	const auto error = errno;
	struct stat st;
	if (error != EEXIST || fstatat(parent.fd, parent.name.c_str(), &st, AT_SYMLINK_NOFOLLOW) || !S_ISDIR(st.st_mode))
		fail_path(error, path);
}

void ExtractRoot::set_dir_attr(const string_view path, unsigned mode, const FILETIME& atime, const FILETIME& mtime) const
{
	if (!created_dirs.contains(string(path)))
		return;

	const auto parent = open_parent(path);
	const Parent dir(openat(parent.fd, parent.name.c_str(), c_dir_flags));
	CHECK_PATH(dir.fd != -1, path);
	CHECK_PATH(set_fd_time(dir.fd, atime, mtime), path);
	if (mode)
		CHECK_PATH(!fchmod(dir.fd, mode & 0777 & ~get_umask()), path);
}

void ExtractRoot::create_symlink(const string_view path, const string_view target, bool overwrite) const
{
	const auto parent = open_parent(path);

	// The parent is a real directory, so leading ".." are its real parents.
	// After a name, which can be another link, the result of ".." is unpredictable.
	size_t up_count = 0;
	bool safe = !target.empty() && !target.starts_with(L'/');
	bool has_name = false;
	for (const auto& part: split_path(target))
	{
		if (part == L"."sv)
			continue;
		if (part != L".."sv)
			has_name = true;
		else if (has_name || ++up_count > parent.depth)
			safe = false;
	}
	const auto native_target = to_native(target);
	if (!safe || native_target.empty())
		throw Error(HRESULT_FROM_WIN32(EPERM), concat(path, L" -> "sv, target, L"\nThe link leads outside of the destination directory"sv), __FILE__, __LINE__);

	const auto temp_name = get_temp_name();
	CHECK_PATH(!symlinkat(native_target.c_str(), parent.fd, temp_name.c_str()), path);
	const auto renamed = overwrite?
		!renameat(parent.fd, temp_name.c_str(), parent.fd, parent.name.c_str()) :
		rename_no_replace(parent.fd, temp_name.c_str(), parent.fd, parent.name.c_str());
	if (!renamed)
	{
		const auto error = errno;
		unlinkat(parent.fd, temp_name.c_str(), 0);
		fail_path(error, path);
	}
}

void ExtractRoot::delete_file(const string_view path) const
{
	const auto parent = open_parent(path);
	CHECK_PATH(!unlinkat(parent.fd, parent.name.c_str(), 0), path);
}

void ExtractRoot::remove_dir(const string_view path) const
{
	const auto parent = open_parent(path);
	CHECK_PATH(!unlinkat(parent.fd, parent.name.c_str(), AT_REMOVEDIR), path);
}

//-----------------------------------------------------------------------------

ExtractFile::~ExtractFile()
{
	discard();
}

void ExtractFile::create(const ExtractRoot& root, const string_view file_path)
{
	discard();

	auto parent = root.open_parent(file_path);
	auto new_name = get_temp_name();
	const auto new_fd = openat(parent.fd, new_name.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
	CHECK_PATH(new_fd != -1, file_path);

	fd = new_fd;
	path = file_path;
	temp_name = std::move(new_name);
	name = std::move(parent.name);
	dir_fd = parent.release();
}

void ExtractFile::append(const ExtractRoot& root, const string_view file_path)
{
	discard();

	auto parent = root.open_parent(file_path);
	const auto new_fd = openat(parent.fd, parent.name.c_str(), O_WRONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
	CHECK_PATH(new_fd != -1, file_path);

	struct stat st;
	const auto end = fstat(new_fd, &st)? -1 : S_ISREG(st.st_mode)? lseek(new_fd, 0, SEEK_END) : (errno = EINVAL, -1);
	if (end == -1)
	{
		const auto error = errno;
		::close(new_fd);
		fail_path(error, file_path);
	}

	fd = new_fd;
	path = file_path;
	temp_name.clear();
	name = std::move(parent.name);
	dir_fd = parent.release();
	original_size = static_cast<uint64_t>(end);
}

void ExtractFile::write(const void* data, size_t size) const
{
	const auto start = lseek(fd, 0, SEEK_CUR);
	CHECK_PATH(start != -1, path);
	for (size_t pos = 0; pos != size;)
	{
		const auto result = ::write(fd, static_cast<const char*>(data) + pos, std::min(size - pos, size_t{ 1 } << 30));
		if (result > 0)
		{
			pos += static_cast<size_t>(result);
			continue;
		}
		if (result && errno == EINTR)
			continue;

		// The caller can repeat it
		const auto error = result? errno : EIO;
		lseek(fd, start, SEEK_SET);
		fail_path(error, path);
	}
}

void ExtractFile::commit(bool overwrite, unsigned mode, const FILETIME& atime, const FILETIME& mtime)
{
	if (!temp_name.empty())
	{
		// Neither setuid nor the owner are restored
		CHECK_PATH(!fchmod(fd, (mode? mode & 0777 : 0666) & ~get_umask()), path);
		CHECK_PATH(set_fd_time(fd, atime, mtime), path);
		CHECK_PATH(overwrite?
			!renameat(dir_fd, temp_name.c_str(), dir_fd, name.c_str()) :
			rename_no_replace(dir_fd, temp_name.c_str(), dir_fd, name.c_str()), path);
	}
	close();
}

void ExtractFile::discard() noexcept
{
	if (!is_open())
		return;

	if (temp_name.empty())
	{
		// There is nothing else to do if it fails
		[[maybe_unused]] const auto result = ftruncate(fd, static_cast<off_t>(original_size));
	}
	else
		unlinkat(dir_fd, temp_name.c_str(), 0);
	close();
}

void ExtractFile::close() noexcept
{
	::close(fd);
	::close(dir_fd);
	fd = dir_fd = -1;
}
