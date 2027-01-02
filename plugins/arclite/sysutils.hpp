#pragma once

#include "utils.hpp"

#ifdef DEBUG
#define DEBUG_OUTPUT(msg) OutputDebugString(((msg) + L'\n').c_str())
#else
#define DEBUG_OUTPUT(msg)
#endif

#ifdef _WIN32
extern HINSTANCE g_h_instance;
#else
#include <locale.h>

using CRITICAL_SECTION = std::recursive_mutex;
#endif

string get_system_message(HRESULT hr, DWORD lang_id = 0);
#ifdef _WIN32
string get_console_title();
bool wait_for_single_object(HANDLE handle, DWORD timeout);
#endif
string ansi_to_unicode(std::string_view str, unsigned code_page);
std::string unicode_to_ansi(string_view str, unsigned code_page);
string expand_env_vars(const string& str);
string get_full_path_name(const string& path);
string get_current_directory();

class CriticalSection: NonCopyable, CRITICAL_SECTION
{
public:
	CriticalSection()
	{
#ifdef _WIN32
		InitializeCriticalSection(this);
#endif
	}

	virtual ~CriticalSection()
	{
#ifdef _WIN32
		DeleteCriticalSection(this);
#endif
	}

	friend class CriticalSectionLock;
};

CriticalSection& GetSync();
CriticalSection& GetExportSync();

class CriticalSectionLock: NonCopyable
{
public:
	explicit CriticalSectionLock(CriticalSection& cs):
		m_cs(cs)
	{
#ifdef _WIN32
		EnterCriticalSection(&m_cs);
#else
		m_cs.lock();
#endif
	}

	~CriticalSectionLock()
	{
#ifdef _WIN32
		LeaveCriticalSection(&m_cs);
#else
		m_cs.unlock();
#endif
	}

private:
	CriticalSection& m_cs;
};

#ifndef _WIN32
// A name of any length and the native metadata. A link is never a directory here, regardless of its target.
struct WIN32_FIND_DATAW
{
	DWORD dwFileAttributes{};
	FILETIME ftCreationTime{};
	FILETIME ftLastAccessTime{};
	FILETIME ftLastWriteTime{};
	DWORD nFileSizeHigh{};
	DWORD nFileSizeLow{};
	string cFileName;
	unsigned mode{}; // st_mode, 0 if it is not known
	unsigned uid{};
	unsigned gid{};
};
#endif

struct FindData: WIN32_FIND_DATAW
{
	bool is_dir() const
	{
		return (dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
	}

	uint64_t size() const
	{
		return (static_cast<uint64_t>(nFileSizeHigh) << 32) | nFileSizeLow;
	}

	void set_size(uint64_t size)
	{
		nFileSizeLow = static_cast<DWORD>(size & 0xFFFFFFFF);
		nFileSizeHigh = static_cast<DWORD>(size >> 32);
	}

#ifndef _WIN32
	bool is_link() const
	{
		return (dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
	}

	bool is_special() const
	{
		return (dwFileAttributes & FILE_ATTRIBUTE_DEVICE) != 0;
	}
#endif

	FILETIME ftChangeTime;
};

class File: NonCopyable
{
public:
	File() noexcept;
	~File() noexcept;
	File(string_view file_path, DWORD desired_access, DWORD share_mode, DWORD creation_disposition, DWORD flags_and_attributes);
	void open(string_view file_path, DWORD desired_access, DWORD share_mode, DWORD creation_disposition, DWORD flags_and_attributes);
	bool open_nt(string_view file_path, DWORD desired_access, DWORD share_mode, DWORD creation_disposition, DWORD flags_and_attributes) noexcept;
	void close() noexcept;

	bool is_open() const noexcept
	{
#ifdef _WIN32
		return h_file != INVALID_HANDLE_VALUE;
#else
		return h_file != -1;
#endif
	}

#ifdef _WIN32
	HANDLE handle() const noexcept
	{
		return h_file;
	}
#endif

	const string& path() const noexcept
	{
		return m_file_path;
	}

	uint64_t size() const;
	bool size_nt(uint64_t& file_size) const noexcept;
	size_t read(void* data, size_t size) const;
	bool read_nt(void* data, size_t size, size_t& size_read) const noexcept;
	size_t write(const void* data, size_t size) const;
	bool write_nt(const void* data, size_t size, size_t& size_written) const noexcept;
	void set_time(const FILETIME& ctime, const FILETIME& atime, const FILETIME& mtime, const FILETIME& chtime) const;
	bool set_time_nt(const FILETIME& ctime, const FILETIME& atime, const FILETIME& mtime, const FILETIME& chtime) const noexcept;
#ifdef _WIN32
	bool copy_ctime_from(string_view source_file) const noexcept;
#endif
	uint64_t set_pos(int64_t offset, DWORD method = FILE_BEGIN) const;
	bool set_pos_nt(int64_t offset, DWORD method = FILE_BEGIN, uint64_t* new_pos = {}) const noexcept;
	void set_end() const;
	bool set_end_nt() const noexcept;
#ifdef _WIN32
	bool get_info_nt(BY_HANDLE_FILE_INFORMATION& info) const noexcept;

	template<typename Type> bool io_control_out_nt(DWORD code, Type& data) noexcept
	{
		DWORD size_ret;
		return DeviceIoControl(h_file, code, {}, 0, &data, sizeof(Type), &size_ret, {}) != 0;
	}
#else
	bool get_info_nt(FindData& info) const noexcept;
#endif

	static DWORD attributes(string_view file_path) noexcept;
	static bool exists(string_view file_path) noexcept;
#ifdef _WIN32
	static bool attributes_ex(string_view file_path, WIN32_FILE_ATTRIBUTE_DATA* ex_attrs) noexcept;
	static void set_attr(string_view file_path, DWORD attr);
	static bool set_attr_nt(string_view file_path, DWORD attr) noexcept;
#else
	// Replaces the archive only when the new one is completely on the disk
	static void replace(string_view temp_path, string_view file_path, bool overwrite);
#endif
	static void delete_file(string_view file_path);
	static bool delete_file_nt(string_view file_path) noexcept;
	static void create_dir(string_view dir_path);
	static bool create_dir_nt(string_view dir_path) noexcept;
	static void remove_dir(string_view dir_path);
	static bool remove_dir_nt(string_view dir_path) noexcept;
	static void move_file(string_view file_path, string_view new_path, DWORD flags);
	static bool move_file_nt(string_view file_path, string_view new_path, DWORD flags) noexcept;
	static FindData get_find_data(string_view file_path);
	static bool get_find_data_nt(string_view file_path, FindData& find_data) noexcept;

protected:
#ifdef _WIN32
	HANDLE h_file;
#else
	int h_file;
#endif
	string m_file_path;
};

#ifdef _WIN32
class Key: NonCopyable
{
public:
	Key() = default;
	~Key();
	Key(HKEY h_parent, LPCWSTR sub_key, REGSAM sam_desired, bool create);
	Key& open(HKEY h_parent, LPCWSTR sub_key, REGSAM sam_desired, bool create);
	bool open_nt(HKEY h_parent, LPCWSTR sub_key, REGSAM sam_desired, bool create) noexcept;
	void close() noexcept;
	bool query_bool(const wchar_t* name) const;
	bool query_bool_nt(bool& value, const wchar_t* name) const noexcept;
	unsigned query_int(const wchar_t* name) const;
	bool query_int_nt(unsigned& value, const wchar_t* name) const noexcept;
	string query_str(const wchar_t* name) const;
	bool query_str_nt(string& value, const wchar_t* name) const noexcept;
	ByteVector query_binary(const wchar_t* name) const;
	bool query_binary_nt(ByteVector& value, const wchar_t* name) const noexcept;
	void set_bool(const wchar_t* name, bool value) const;
	bool set_bool_nt(const wchar_t* name, bool value) const noexcept;
	void set_int(const wchar_t* name, unsigned value) const;
	bool set_int_nt(const wchar_t* name, unsigned value) const noexcept;
	void set_str(const wchar_t* name, const string& value) const;
	bool set_str_nt(const wchar_t* name, const string& value) const noexcept;
	void set_binary(const wchar_t* name, const unsigned char* value, unsigned size) const;
	bool set_binary_nt(const wchar_t* name, const unsigned char* value, unsigned size) const noexcept;
	void delete_value(const wchar_t* name) const;
	bool delete_value_nt(const wchar_t* name) const noexcept;
	std::vector<string> enum_sub_keys() const;
	bool enum_sub_keys_nt(std::vector<string>& names) const noexcept;
	void delete_sub_key(const wchar_t* name) const;
	bool delete_sub_key_nt(const wchar_t* name) const noexcept;

protected:
	HKEY h_key{};
};
#endif

class FileEnum: NonCopyable
{
public:
	// On non-Windows platforms it is exactly this file: the characters of masks are valid in names
	explicit FileEnum(string_view file_mask) noexcept;
	~FileEnum();

	bool next();
	bool next_nt(bool& more) noexcept;

	const FindData& data() const noexcept
	{
		return find_data;
	}

#ifdef _WIN32
	int far_enum_cb(const PluginPanelItem& item);
#endif

protected:
	string file_mask;
	FindData find_data{};
#ifdef _WIN32
	HANDLE h_find{ INVALID_HANDLE_VALUE };
	int n_far_items{-1};
	std::list<FindData> far_items;
#else
	void* dir{}; // DIR
	bool list_dir{};
	bool finished{};
#endif
};

class DirList: public FileEnum
{
public:
	explicit DirList(string_view dir_path) noexcept;
};

string get_temp_path();

class TempFile: NonCopyable
{
public:
	TempFile();
	~TempFile();

	string get_path() const
	{
		return path;
	}

private:
	string path;
};

string format_file_time(const FILETIME& file_time);
string upcase(string_view str);
string create_guid();
#ifdef _WIN32
void enable_lfh();
string search_path(const string& file_name);
#else
wchar_t upcase_char(wchar_t chr);

// Names are in UTF-8 regardless of the locale of the process
locale_t get_ctype_locale();

FILETIME to_filetime(const timespec& time);
timespec to_timespec(const FILETIME& time);

// The same relative to a directory descriptor, links are not followed
bool get_find_data_at(int dir, const char* name, FindData& data) noexcept;
bool rename_no_replace(int dir, const char* name, int new_dir, const char* new_name) noexcept;
bool set_fd_time(int fd, const FILETIME& atime, const FILETIME& mtime) noexcept;

string read_symlink(string_view path);
// Empty if there is no such user or group
string get_user_name(unsigned uid);
string get_group_name(unsigned gid);
#endif

#ifdef _WIN32
class DisableSleepMode
{
public:
	DisableSleepMode()
	{
		saved_state = SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED);
	}

	~DisableSleepMode()
	{
		if (saved_state)
		{
			SetThreadExecutionState(saved_state);
		}
	}

private:
	EXECUTION_STATE saved_state;
};

class Patch7zCP
{
public:
	static void SetCP(UINT oemCP, UINT ansiCP);
};
#endif

std::pair<DWORD, DWORD> get_posix_and_nt_attributes(DWORD RawAttributes);
