/*
The system libarchive behind the interfaces of 7z.dll.

Everything above these interfaces is the original code of ArcLite: detection, panels, extraction, update, dialogs.

libarchive is a streaming library, so:
- Open reads all the headers and remembers them, the index of an item is its position in the archive;
- Extract and UpdateItems read the archive again from the beginning;
- an update writes a new archive, the unchanged items are copied from the old one. Whatever cannot be copied
  without loss (encrypted items, comments, damaged archives...) is an error, the old archive stays intact.
*/

#include "utils.hpp"
#include "sysutils.hpp"
#include "farutils.hpp"
#include "common.hpp"
#include "posix_archive.hpp"

#include <string_utils.hpp>
#include <posix/native_name.hpp>

#include <unordered_map>

#include <archive.h>
#include <archive_entry.h>

#include <sys/stat.h>
#ifdef __APPLE__
#include <xlocale.h>
#endif

using posix::from_native;
using posix::to_native;

namespace
{

// A path in the archive is a recursion depth here. No system accepts longer ones at once.
constexpr size_t c_max_path = 4096;
constexpr size_t c_buffer_size = 256 * 1024;

[[noreturn]] void fail(const string_view message)
{
	throw Error(message, __FILE__, __LINE__);
}

// libarchive converts names with the locale of the thread
class LocaleScope: NonCopyable
{
public:
	LocaleScope(): saved(uselocale(get_ctype_locale())) {}
	~LocaleScope() { uselocale(saved); }

private:
	locale_t saved;
};

#define CHECK_CALLBACK(code) do { if (const HRESULT result_ = (code); FAILED(result_)) throw CallbackError{ result_ }; } while(false)

// The details are already in g_com_error
struct CallbackError
{
	HRESULT code;
};

#define ADAPTER_BEGIN \
	COM_ERROR_HANDLER_BEGIN \
		const LocaleScope locale_scope; \
		try \
		{

#define ADAPTER_END \
		} \
		catch (const CallbackError& e) \
		{ \
			return e.code; \
		} \
	COM_ERROR_HANDLER_END

//----------------------------------------------------------------------------- Formats

enum class Kind
{
	container,
	single, // one compressed file without a name
	split,  // volumes
};

using Setup = int(*)(archive*);

struct Format
{
	Byte id;
	string_view name;
	string_view extensions;
	std::vector<std::string_view> signatures;
	UInt32 signature_offset;
	UInt32 flags;
	Kind kind;
	Setup read_format;
	Setup read_filter;
	int filter_code;
	Setup write_format;
	Setup write_filter;
	bool updatable;
};

struct Compression
{
	string_view name;
	std::vector<string_view> tar_extensions;
	int code;
	Setup read;
	Setup write;
};

const std::vector<Compression>& compressions()
{
	static const std::vector<Compression> list
	{
		{ L"gzip"sv,     { L".gz"sv, L".tgz"sv },                 ARCHIVE_FILTER_GZIP,     archive_read_support_filter_gzip,     archive_write_add_filter_gzip },
		{ L"bzip2"sv,    { L".bz2"sv, L".tbz2"sv, L".tbz"sv },    ARCHIVE_FILTER_BZIP2,    archive_read_support_filter_bzip2,    archive_write_add_filter_bzip2 },
		{ L"xz"sv,       { L".xz"sv, L".txz"sv },                 ARCHIVE_FILTER_XZ,       archive_read_support_filter_xz,       archive_write_add_filter_xz },
		{ L"zstd"sv,     { L".zst"sv, L".tzst"sv },               ARCHIVE_FILTER_ZSTD,     archive_read_support_filter_zstd,     archive_write_add_filter_zstd },
		{ L"lzma"sv,     { L".lzma"sv, L".tlz"sv },               ARCHIVE_FILTER_LZMA,     archive_read_support_filter_lzma,     archive_write_add_filter_lzma },
		{ L"lzip"sv,     { L".lz"sv },                            ARCHIVE_FILTER_LZIP,     archive_read_support_filter_lzip,     archive_write_add_filter_lzip },
		{ L"lz4"sv,      { L".lz4"sv },                           ARCHIVE_FILTER_LZ4,      archive_read_support_filter_lz4,      archive_write_add_filter_lz4 },
		{ L"compress"sv, { L".z"sv, L".taz"sv },                  ARCHIVE_FILTER_COMPRESS, archive_read_support_filter_compress, archive_write_add_filter_compress },
	};
	return list;
}

// ARCHIVE_WARN means that an external program would be used instead of a library. Never run anything.
bool is_available(const Setup setup, archive*(*create)(), int(*destroy)(archive*))
{
	const std::unique_ptr<archive, decltype(destroy)> handle(create(), destroy);
	return handle && setup(handle.get()) == ARCHIVE_OK;
}

bool can_read(const Setup setup)
{
	return is_available(setup, archive_read_new, archive_read_free);
}

bool can_write(const Setup setup)
{
	return is_available(setup, archive_write_new, archive_write_free);
}

int read_all_filters(archive* a)
{
	static const auto available = []
	{
		std::vector<Setup> result;
		for (const auto& i: compressions())
		{
			if (can_read(i.read))
				result.push_back(i.read);
		}
		return result;
	}();

	for (const auto& i: available)
	{
		if (i(a) != ARCHIVE_OK)
			return ARCHIVE_FATAL;
	}
	return ARCHIVE_OK;
}

int read_rpm_filters(archive* a)
{
	const auto result = archive_read_support_filter_rpm(a);
	return result == ARCHIVE_OK? read_all_filters(a) : result;
}

const std::vector<Format>& formats()
{
	static const auto list = []
	{
		using namespace NArcInfoFlags;
		constexpr auto container = Kind::container;

		const std::vector<Format> known
		{
			{ 0x07, L"7z"sv,    L"7z"sv, { "7z\xBC\xAF\x27\x1C"sv }, 0, kFindSignature, container, archive_read_support_format_7zip, {}, 0, archive_write_set_format_7zip, {}, true },
			{ 0x01, L"zip"sv,   L"zip zipx jar xpi odt ods docx xlsx pptx epub apk ipa"sv, { "PK\x03\x04"sv, "PK\x05\x06"sv }, 0, kFindSignature, container, archive_read_support_format_zip, {}, 0, archive_write_set_format_zip, {}, true },
			{ 0xEE, L"tar"sv,   L"tar tgz tbz2 tbz txz tzst tlz taz ova"sv, { "ustar"sv }, 257, kSymLinks | kHardLinks, container, archive_read_support_format_tar, read_all_filters, 0, archive_write_set_format_pax, {}, true },
			{ 0xE7, L"Iso"sv,   L"iso img"sv, { "CD001"sv }, 0x8001, kSymLinks, container, archive_read_support_format_iso9660, {}, 0, {}, {}, false },
			{ 0x03, L"Rar"sv,   L"rar r00"sv, { "Rar!\x1A\x07\x00"sv }, 0, kFindSignature, container, archive_read_support_format_rar, {}, 0, {}, {}, false },
			{ 0xCC, L"Rar5"sv,  L"rar r00"sv, { "Rar!\x1A\x07\x01\x00"sv }, 0, kFindSignature, container, archive_read_support_format_rar5, {}, 0, {}, {}, false },
			{ 0x08, L"Cab"sv,   L"cab"sv, { "MSCF\x00\x00\x00\x00"sv }, 0, kFindSignature, container, archive_read_support_format_cab, {}, 0, {}, {}, false },
			{ 0x06, L"Lzh"sv,   L"lzh lha"sv, { "-lh"sv }, 2, 0, container, archive_read_support_format_lha, {}, 0, {}, {}, false },
			{ 0xEC, L"Ar"sv,    L"ar a deb"sv, { "!<arch>\n"sv }, 0, 0, container, archive_read_support_format_ar, {}, 0, {}, {}, false },
			{ 0xED, L"Cpio"sv,  L"cpio"sv, { "070701"sv, "070702"sv, "070707"sv }, 0, kSymLinks | kHardLinks, container, archive_read_support_format_cpio, read_all_filters, 0, {}, {}, false },
			{ 0xEB, L"Rpm"sv,   L"rpm"sv, { "\xED\xAB\xEE\xDB"sv }, 0, 0, container, archive_read_support_format_cpio, read_rpm_filters, ARCHIVE_FILTER_RPM, {}, {}, false },
			{ 0xE1, L"Xar"sv,   L"xar pkg xip"sv, { "xar!\x00\x1C"sv }, 0, 0, container, archive_read_support_format_xar, {}, 0, {}, {}, false },

			{ 0xEF, L"gzip"sv,  L"gz gzip"sv, { "\x1F\x8B\x08"sv }, 0, kKeepName, Kind::single, {}, archive_read_support_filter_gzip, ARCHIVE_FILTER_GZIP, {}, archive_write_add_filter_gzip, true },
			{ 0x02, L"bzip2"sv, L"bz2 bzip2"sv, { "BZh"sv }, 0, kKeepName, Kind::single, {}, archive_read_support_filter_bzip2, ARCHIVE_FILTER_BZIP2, {}, archive_write_add_filter_bzip2, true },
			{ 0x0C, L"xz"sv,    L"xz"sv, { "\xFD\x37zXZ\x00"sv }, 0, kKeepName, Kind::single, {}, archive_read_support_filter_xz, ARCHIVE_FILTER_XZ, {}, archive_write_add_filter_xz, true },
			{ 0x0E, L"zstd"sv,  L"zst"sv, { "\x28\xB5\x2F\xFD"sv }, 0, kKeepName, Kind::single, {}, archive_read_support_filter_zstd, ARCHIVE_FILTER_ZSTD, {}, {}, false },
			{ 0x0A, L"lzma"sv,  L"lzma"sv, {}, 0, kKeepName | kByExtOnlyOpen, Kind::single, {}, archive_read_support_filter_lzma, ARCHIVE_FILTER_LZMA, {}, {}, false },
			{ 0x05, L"Z"sv,     L"z"sv, { "\x1F\x9D"sv }, 0, kKeepName, Kind::single, {}, archive_read_support_filter_compress, ARCHIVE_FILTER_COMPRESS, {}, {}, false },

			{ 0xEA, L"Split"sv, L"001"sv, {}, 0, kByExtOnlyOpen, Kind::split, {}, {}, 0, {}, {}, false },
		};

		std::vector<Format> result;
		for (auto format: known)
		{
			if (format.read_format && !can_read(format.read_format))
				continue;
			if (format.read_filter && !can_read(format.read_filter))
				continue;
			format.updatable = format.updatable && (!format.write_format || can_write(format.write_format)) && (!format.write_filter || can_write(format.write_filter));
			result.push_back(std::move(format));
		}
		return result;
	}();
	return list;
}

ByteVector get_class_id(Byte id)
{
	auto result = c_7z;
	result[13] = id;
	return result;
}

//----------------------------------------------------------------------------- Reading

UInt64 get_stream_size(IInStream* stream)
{
	UInt64 size = 0;
	CHECK_CALLBACK(stream->Seek(0, STREAM_SEEK_END, &size));
	return size;
}

// Reads exactly this range
ByteVector read_range(IInStream* stream, UInt64 offset, size_t size)
{
	ByteVector result(size);
	CHECK_CALLBACK(stream->Seek(static_cast<Int64>(offset), STREAM_SEEK_SET, {}));
	for (size_t pos = 0; pos != size;)
	{
		UInt32 size_read = 0;
		CHECK_CALLBACK(stream->Read(result.data() + pos, static_cast<UInt32>(std::min(size - pos, c_buffer_size)), &size_read));
		if (!size_read)
			FAIL(HRESULT_FROM_WIN32(EIO));
		pos += size_read;
	}
	return result;
}

string get_error_text(archive* a)
{
	const auto text = archive_error_string(a);
	return text? from_native(text) : L"libarchive: unknown error"s;
}

class Reader: NonCopyable
{
public:
	Reader(const Format& format, IInStream* stream, ICryptoGetTextPassword* password_source):
		stream(stream),
		password_source(password_source),
		buffer(c_buffer_size),
		handle(archive_read_new(), archive_read_free)
	{
		if (!handle)
			FAIL(E_OUTOFMEMORY);

		check(format.read_filter? format.read_filter(get()) : ARCHIVE_OK);
		if (format.kind == Kind::single)
		{
			check(archive_read_support_format_raw(get()));
			check(archive_read_support_format_empty(get()));
		}
		else
			check(format.read_format(get()));
	}

	// Anything, only decompressed
	explicit Reader(IInStream* stream):
		stream(stream),
		buffer(c_buffer_size),
		handle(archive_read_new(), archive_read_free)
	{
		if (!handle)
			FAIL(E_OUTOFMEMORY);

		check(read_all_filters(get()));
		check(archive_read_support_format_raw(get()));
		check(archive_read_support_format_empty(get()));
	}

	archive* get() const
	{
		return handle.get();
	}

	// ARCHIVE_OK, ARCHIVE_WARN or an error
	int open()
	{
		size = get_stream_size(stream);
		CHECK_CALLBACK(stream->Seek(0, STREAM_SEEK_SET, {}));
		check(archive_read_set_read_callback(get(), read_callback));
		check(archive_read_set_seek_callback(get(), seek_callback));
		check(archive_read_set_skip_callback(get(), skip_callback));
		check(archive_read_set_callback_data(get(), this));
		if (password_source)
			check(archive_read_set_passphrase_callback(get(), this, password_callback));
		return verify(archive_read_open1(get()));
	}

	int next(archive_entry*& entry)
	{
		return verify(archive_read_next_header(get(), &entry));
	}

	la_ssize_t read(void* data, size_t data_size)
	{
		const auto result = archive_read_data(get(), data, data_size);
		verify(result < 0? static_cast<int>(result) : ARCHIVE_OK);
		return result;
	}

	UInt64 position() const
	{
		return pos;
	}

	UInt64 stream_size() const
	{
		return size;
	}

private:
	void check(int result)
	{
		if (result != ARCHIVE_OK)
			fail(get_error_text(get()));
	}

	// An error in our stream or a cancelled password dialog is not an error in the archive
	int verify(int result) const
	{
		if (FAILED(callback_error))
			throw CallbackError{ callback_error };
		return result;
	}

	static la_ssize_t read_callback(archive* a, void* data, const void** result)
	{
		const auto self = static_cast<Reader*>(data);
		UInt32 size_read = 0;
		self->callback_error = self->stream->Read(self->buffer.data(), static_cast<UInt32>(self->buffer.size()), &size_read);
		if (FAILED(self->callback_error))
		{
			archive_set_error(a, EIO, "Read error");
			return -1;
		}
		self->pos += size_read;
		*result = self->buffer.data();
		return size_read;
	}

	static la_int64_t seek_callback(archive* a, void* data, la_int64_t offset, int whence)
	{
		const auto self = static_cast<Reader*>(data);
		UInt64 new_pos = 0;
		const auto origin = whence == SEEK_SET? STREAM_SEEK_SET : whence == SEEK_CUR? STREAM_SEEK_CUR : STREAM_SEEK_END;
		self->callback_error = self->stream->Seek(offset, origin, &new_pos);
		if (FAILED(self->callback_error))
		{
			archive_set_error(a, EIO, "Seek error");
			return ARCHIVE_FATAL;
		}
		self->pos = new_pos;
		return static_cast<la_int64_t>(new_pos);
	}

	static la_int64_t skip_callback(archive* a, void* data, la_int64_t request)
	{
		const auto self = static_cast<Reader*>(data);
		// Do not skip the end of a truncated archive
		const auto available = self->size > self->pos? self->size - self->pos : 0;
		const auto distance = std::min(static_cast<UInt64>(std::max<la_int64_t>(request, 0)), available);
		const auto old_pos = self->pos;
		if (!distance)
			return 0;
		if (seek_callback(a, data, static_cast<la_int64_t>(old_pos + distance), SEEK_SET) < 0)
			return 0;
		return static_cast<la_int64_t>(distance);
	}

	// libarchive asks again if the password is wrong
	static const char* password_callback(archive*, void* data)
	{
		const auto self = static_cast<Reader*>(data);
		if (self->password_asked)
			return {};
		self->password_asked = true;

		BSTR value{};
		self->callback_error = self->password_source->CryptoGetTextPassword(&value);
		if (FAILED(self->callback_error))
			return {};

		try
		{
			self->password = to_native({ value, SysStringLen(value) });
		}
		catch (const std::bad_alloc&)
		{
			self->callback_error = E_OUTOFMEMORY;
		}
		SysFreeString(value);
		return self->password.empty()? nullptr : self->password.c_str();
	}

	ComObject<IInStream> stream;
	ComObject<ICryptoGetTextPassword> password_source;
	Buffer<unsigned char> buffer;
	std::unique_ptr<archive, int(*)(archive*)> handle;
	UInt64 pos{};
	UInt64 size{};
	HRESULT callback_error{ S_OK };
	bool password_asked{};
	std::string password;
};

constexpr auto c_no_target = static_cast<UInt32>(-1);

struct Item
{
	string path;
	std::optional<UInt64> size;
	FILETIME mtime{}, atime{}, ctime{}, btime{};
	unsigned mode{};
	std::string symlink;
	std::string hardlink;
	UInt32 hardlink_target{ c_no_target }; // the named item
	UInt32 data_source{ c_no_target };     // the item with the data, if it is not this one
	string user, group;
	std::optional<UInt64> uid, gid;
	bool encrypted{};

	bool is_dir() const { return S_ISDIR(mode); }
	bool is_link() const { return S_ISLNK(mode); }
	bool is_file() const { return S_ISREG(mode); }
	bool is_hardlink() const { return !hardlink.empty(); }
};

// The first one is in the encoding of the locale, which is UTF-8, and can have invalid characters
std::string get_text(archive_entry* entry, const char*(*get_native)(archive_entry*), const char*(*get_utf8)(archive_entry*))
{
	if (const auto text = get_native(entry))
		return text;
	if (const auto text = get_utf8(entry))
		return text;
	return {};
}

Item get_item(archive_entry* entry, const Format& format, size_t index)
{
	Item item;
	const auto convert_time = [](time_t seconds, long nanoseconds)
	{
		timespec time{};
		time.tv_sec = seconds;
		time.tv_nsec = nanoseconds;
		return to_filetime(time);
	};
	if (archive_entry_mtime_is_set(entry))
		item.mtime = convert_time(archive_entry_mtime(entry), archive_entry_mtime_nsec(entry));

	if (format.kind == Kind::single)
	{
		// The name is up to the caller, see Archive::get_default_name
		item.mode = S_IFREG;
		return item;
	}

	if (archive_entry_atime_is_set(entry))
		item.atime = convert_time(archive_entry_atime(entry), archive_entry_atime_nsec(entry));
	if (archive_entry_ctime_is_set(entry))
		item.ctime = convert_time(archive_entry_ctime(entry), archive_entry_ctime_nsec(entry));
	if (archive_entry_birthtime_is_set(entry))
		item.btime = convert_time(archive_entry_birthtime(entry), archive_entry_birthtime_nsec(entry));

	const auto path = get_text(entry, archive_entry_pathname, archive_entry_pathname_utf8);
	if (path.size() > c_max_path)
		fail(L"The archive has an item with a too long path"sv);
	item.path = path.empty()? L"item "s + uint_to_str(index) : from_native(path);

	item.hardlink = get_text(entry, archive_entry_hardlink, archive_entry_hardlink_utf8);
	item.symlink = get_text(entry, archive_entry_symlink, archive_entry_symlink_utf8);
	item.mode = archive_entry_mode(entry);
	if (!(item.mode & S_IFMT))
		item.mode |= S_IFREG;

	if (archive_entry_size_is_set(entry))
		item.size = static_cast<UInt64>(std::max<la_int64_t>(archive_entry_size(entry), 0));

	item.user = from_native(get_text(entry, archive_entry_uname, archive_entry_uname_utf8));
	item.group = from_native(get_text(entry, archive_entry_gname, archive_entry_gname_utf8));
	item.uid = static_cast<UInt64>(archive_entry_uid(entry));
	item.gid = static_cast<UInt64>(archive_entry_gid(entry));
	item.encrypted = archive_entry_is_encrypted(entry) != 0;
	return item;
}

Int32 get_operation_result(archive* a)
{
	using namespace NArchive::NExtract;

	const auto text = archive_error_string(a);
	const auto message = text? std::string_view(text) : std::string_view{};
	const auto has = [&](const std::string_view str){ return message.find(str) != message.npos; };

	if (has("Incorrect passphrase"sv) || has("Passphrase required"sv))
		return NOperationResult::kWrongPassword;
	if (has("CRC"sv) || has("hecksum"sv))
		return NOperationResult::kCRCError;
	if (has("nsupported"sv) || has("not supported"sv) || has("ncrypted"sv) || has("ncryption"sv))
		return NOperationResult::kUnsupportedMethod;
	if (has("runcated"sv))
		return NOperationResult::kUnexpectedEnd;
	return NOperationResult::kDataError;
}

//----------------------------------------------------------------------------- Checks before an update

UInt64 get_le(const Byte* data, size_t size)
{
	UInt64 result = 0;
	for (size_t i = size; i; --i)
		result = result << 8 | data[i - 1];
	return result;
}

// libarchive ignores the comments, so they would be lost
void check_zip_tail(IInStream* stream, UInt64 size)
{
	constexpr size_t eocd_size = 22, eocd64_size = 56, locator_size = 20, header_size = 46;
	const auto tail_size = static_cast<size_t>(std::min<UInt64>(size, eocd_size + 0xFFFF));
	const auto tail = read_range(stream, size - tail_size, tail_size);
	const auto has_signature = [](const Byte* data, const std::string_view signature)
	{
		return !std::memcmp(data, signature.data(), signature.size());
	};

	auto pos = tail_size;
	for (bool found = false; !found;)
	{
		if (pos < eocd_size)
			fail(L"The end of the archive is damaged or there is something after it, it cannot be updated"sv);
		--pos;
		found = pos + eocd_size <= tail_size && has_signature(&tail[pos], "PK\x05\x06"sv) && pos + eocd_size + get_le(&tail[pos + 20], 2) == tail_size;
		if (!found && !pos)
			fail(L"The end of the archive is damaged or there is something after it, it cannot be updated"sv);
	}

	const auto fail_comment = [] { fail(L"The archive has comments, which would be lost. It cannot be updated"sv); };
	if (pos + eocd_size != tail_size)
		fail_comment();
	if (get_le(&tail[pos + 4], 4))
		fail(L"Multi-volume archives cannot be updated"sv);

	auto count = get_le(&tail[pos + 10], 2);
	auto directory_size = get_le(&tail[pos + 12], 4);
	auto directory_end = size - tail_size + pos;
	if (pos >= locator_size && has_signature(&tail[pos - locator_size], "PK\x06\x07"sv))
	{
		const auto pos64 = pos - locator_size < eocd64_size? pos : pos - locator_size - eocd64_size;
		if (pos64 == pos || !has_signature(&tail[pos64], "PK\x06\x06"sv))
			fail(L"The archive has unknown data, which would be lost. It cannot be updated"sv);
		count = get_le(&tail[pos64 + 32], 8);
		directory_size = get_le(&tail[pos64 + 40], 8);
		directory_end = size - tail_size + pos64;
	}

	const auto fail_directory = [] { fail(L"The central directory of the archive is damaged, it cannot be updated"sv); };
	if (directory_size > directory_end || directory_size > (UInt64{ 1 } << 30))
		fail_directory();

	const auto directory = read_range(stream, directory_end - directory_size, static_cast<size_t>(directory_size));
	size_t offset = 0;
	for (UInt64 i = 0; i != count; ++i)
	{
		if (directory.size() - offset < header_size || !has_signature(&directory[offset], "PK\x01\x02"sv))
			fail_directory();
		if (get_le(&directory[offset + 32], 2))
			fail_comment();
		const auto item_size = header_size + static_cast<size_t>(get_le(&directory[offset + 28], 2) + get_le(&directory[offset + 30], 2));
		if (directory.size() - offset < item_size)
			fail_directory();
		offset += item_size;
	}
}

void check_7z_tail(IInStream* stream, UInt64 size)
{
	constexpr size_t header_size = 32;
	if (size >= header_size)
	{
		const auto header = read_range(stream, 0, header_size);
		const auto offset = get_le(&header[12], 8), next_size = get_le(&header[20], 8);
		const auto rest = size - header_size;
		if (offset <= rest && next_size == rest - offset)
			return;
	}
	fail(L"There is something after the end of the archive, it cannot be updated"sv);
}

// Does nothing but zeros follow?
bool is_zero_tail(IInStream* stream, UInt64 offset, UInt64 size)
{
	while (offset < size)
	{
		const auto data = read_range(stream, offset, static_cast<size_t>(std::min<UInt64>(size - offset, c_buffer_size)));
		if (std::ranges::any_of(data, [](Byte i){ return i != 0; }))
			return false;
		offset += data.size();
	}
	return true;
}

// libarchive takes anything that begins with zeros for an empty tar
bool is_empty_tar(IInStream* stream)
{
	Reader reader(stream);
	archive_entry* entry;
	if (reader.open() != ARCHIVE_OK || reader.next(entry) != ARCHIVE_OK)
		return false;

	constexpr size_t max_size = 1024 * 1024;
	std::vector<char> data(max_size + 1);
	size_t size = 0;
	while (size != data.size())
	{
		const auto size_read = reader.read(data.data() + size, data.size() - size);
		if (size_read < 0)
			return false;
		if (!size_read)
			break;
		size += static_cast<size_t>(size_read);
	}
	return size >= 1024 && size <= max_size && std::all_of(data.begin(), data.begin() + static_cast<ptrdiff_t>(size), [](char i){ return !i; });
}

//----------------------------------------------------------------------------- Writing

bool has_raw_bytes(const string_view name)
{
	return std::ranges::any_of(name, [](const wchar_t i){ return i >= 0xDC80 && i <= 0xDCFF; });
}

class Writer: NonCopyable
{
public:
	Writer(const Format& format, ISequentialOutStream* stream):
		format(format),
		stream(stream),
		handle(archive_write_new(), archive_write_free)
	{
		if (!handle)
			FAIL(E_OUTOFMEMORY);
		check(format.kind == Kind::single? archive_write_set_format_raw(get()) : format.write_format(get()));
		if (format.write_filter)
			check(format.write_filter(get()));
	}

	archive* get() const
	{
		return handle.get();
	}

	void add_filter(const Setup filter)
	{
		check(filter(get()));
		filtered = true;
	}

	void set_option(bool filter, const char* name, const std::string& value)
	{
		const auto result = filter?
			archive_write_set_filter_option(get(), {}, name, value.c_str()) :
			archive_write_set_format_option(get(), {}, name, value.c_str());
		if (result != ARCHIVE_OK)
			fail(L"This version of libarchive does not support "sv + from_native(name) + L'=' + from_native(value));
	}

	void set_password(const std::string& password)
	{
		check(archive_write_set_passphrase(get(), password.c_str()));
	}

	void open()
	{
		// Only tar is padded
		if (format.id != 0xEE || filtered)
			check(archive_write_set_bytes_in_last_block(get(), 1));
		check(archive_write_open2(get(), this, {}, write_callback, {}, {}));
	}

	void write_header(archive_entry* entry, const string_view path)
	{
		const auto link = archive_entry_symlink(entry)? archive_entry_symlink(entry) : archive_entry_hardlink(entry);
		const auto raw_bytes = has_raw_bytes(path) || (link && has_raw_bytes(from_native(link)));
		if (raw_bytes && format.kind == Kind::container && format.id != 0xEE)
			fail(path + L"\nThe name is not valid in UTF-8, this format cannot store it"sv);

		// tar stores such names as is, but warns
		const auto result = verify(archive_write_header(get(), entry));
		if (result != ARCHIVE_OK && !(result == ARCHIVE_WARN && raw_bytes))
			fail(path + L'\n' + get_error_text(get()));
	}

	void write_data(const void* data, size_t size)
	{
		for (size_t pos = 0; pos != size;)
		{
			const auto result = archive_write_data(get(), static_cast<const char*>(data) + pos, size - pos);
			verify(result < 0? static_cast<int>(result) : ARCHIVE_OK);
			if (result <= 0)
				fail(get_error_text(get()));
			pos += static_cast<size_t>(result);
		}
	}

	void finish_entry()
	{
		check(archive_write_finish_entry(get()));
	}

	void close()
	{
		check(archive_write_close(get()));
	}

private:
	int verify(int result) const
	{
		if (FAILED(callback_error))
			throw CallbackError{ callback_error };
		return result;
	}

	void check(int result) const
	{
		if (verify(result) != ARCHIVE_OK)
			fail(get_error_text(get()));
	}

	static la_ssize_t write_callback(archive* a, void* data, const void* buffer, size_t size)
	{
		const auto self = static_cast<Writer*>(data);
		if (FAILED(self->callback_error))
			return -1;

		const auto portion = static_cast<UInt32>(std::min<size_t>(size, 1 << 30));
		UInt32 size_written = 0;
		self->callback_error = self->stream->Write(buffer, portion, &size_written);
		if (SUCCEEDED(self->callback_error) && !size_written && size)
			self->callback_error = E_FAIL;
		if (FAILED(self->callback_error))
		{
			archive_set_error(a, EIO, "Write error");
			return -1;
		}
		return size_written;
	}

	const Format& format;
	ComObject<ISequentialOutStream> stream;
	// The destructor of the handle calls write_callback
	HRESULT callback_error{ S_OK };
	bool filtered{};
	std::unique_ptr<archive, int(*)(archive*)> handle;
};

struct Settings
{
	std::optional<UInt32> level;
	string method;
	string encryption;
	string filter;
};

bool is_true(const PROPVARIANT& value)
{
	const PropVariant prop(value);
	return
		prop.is_bool()? prop.get_bool() :
		prop.is_str()? !equal_icase(prop.get_str(), L"off"sv) && prop.get_str() != L"-"sv :
		prop.is_uint()? prop.get_uint() != 0 :
		true;
}

//----------------------------------------------------------------------------- Handler

struct PropertyInfo
{
	PROPID id;
	VARTYPE type;
};

constexpr PropertyInfo c_item_properties[]
{
	{ kpidPath, VT_BSTR },
	{ kpidIsDir, VT_BOOL },
	{ kpidSize, VT_UI8 },
	{ kpidMTime, VT_FILETIME },
	{ kpidCTime, VT_FILETIME },
	{ kpidATime, VT_FILETIME },
	{ kpidChangeTime, VT_FILETIME },
	{ kpidAttrib, VT_UI4 },
	{ kpidEncrypted, VT_BOOL },
	{ kpidUser, VT_BSTR },
	{ kpidGroup, VT_BSTR },
	{ kpidSymLink, VT_BSTR },
	{ kpidHardLink, VT_BSTR },
};

constexpr PropertyInfo c_archive_properties[]
{
	{ kpidMethod, VT_BSTR },
	{ kpidPhySize, VT_UI8 },
};

HRESULT get_property_info(const std::span<const PropertyInfo> properties, UInt32 index, BSTR* name, PROPID* id, VARTYPE* type)
{
	if (index >= properties.size())
		return E_INVALIDARG;
	*name = {};
	*id = properties[index].id;
	*type = properties[index].type;
	return S_OK;
}

class Handler: public IInArchive, public IOutArchive, public ISetProperties, public ComBase
{
public:
	explicit Handler(const Format& format): format(format) {}

	UNKNOWN_IMPL_BEGIN
		UNKNOWN_IMPL_ITF(IInArchive)
		UNKNOWN_IMPL_ITF(ISetProperties)
		if (format.updatable)
		{
			UNKNOWN_IMPL_ITF(IOutArchive)
		}
	UNKNOWN_IMPL_END

	STDMETHODIMP Open(IInStream* new_stream, const UInt64*, IArchiveOpenCallback* callback) noexcept override
	{
		ADAPTER_BEGIN
			reset();
			const ComObject<IInStream> owner(new_stream);
			if (!read_items(new_stream, callback))
			{
				reset();
				return S_FALSE;
			}
			stream = new_stream;
			return S_OK;
		ADAPTER_END
	}

	STDMETHODIMP Close() noexcept override
	{
		reset();
		return S_OK;
	}

	STDMETHODIMP GetNumberOfItems(UInt32* count) noexcept override
	{
		*count = static_cast<UInt32>(items.size());
		return S_OK;
	}

	STDMETHODIMP GetProperty(UInt32 index, PROPID id, PROPVARIANT* value) noexcept override
	{
		COM_ERROR_HANDLER_BEGIN
			if (index >= items.size())
				return E_INVALIDARG;

			const auto& item = items[index];
			PropVariant prop;
			const auto set_text = [&](const string_view text)
			{
				if (!text.empty())
					prop = text;
			};
			const auto set_time = [&](const FILETIME& time)
			{
				if (filetime_to_uint(time))
					prop = time;
			};
			switch (id)
			{
			case kpidPath: set_text(item.path); break;
			case kpidIsDir: prop = item.is_dir(); break;
			case kpidSize: if (item.size) prop = *item.size; break;
			case kpidMTime: set_time(item.mtime); break;
			case kpidCTime: set_time(item.btime); break;
			case kpidATime: set_time(item.atime); break;
			case kpidChangeTime: set_time(item.ctime); break;
			case kpidEncrypted: prop = item.encrypted; break;
			case kpidUser: set_text(item.user.empty() && item.uid? uint_to_str(*item.uid) : item.user); break;
			case kpidGroup: set_text(item.group.empty() && item.gid? uint_to_str(*item.gid) : item.group); break;
			case kpidSymLink: if (item.is_link()) set_text(from_native(item.symlink)); break;
			case kpidHardLink: set_text(from_native(item.hardlink)); break;
			case kpidPosixAttrib:
				if (format.kind != Kind::single)
					prop = static_cast<UInt32>(item.mode);
				break;
			case kpidAttrib:
				if (format.kind != Kind::single)
				{
					prop = static_cast<UInt32>(
						static_cast<UInt32>(item.mode) << 16 |
						(item.is_dir()? FILE_ATTRIBUTE_DIRECTORY : 0) |
						(item.is_link()? FILE_ATTRIBUTE_REPARSE_POINT : 0) |
						(!item.is_dir() && !item.is_link() && !item.is_file()? FILE_ATTRIBUTE_DEVICE : 0) |
						(!item.is_link() && !(item.mode & 0222)? FILE_ATTRIBUTE_READONLY : 0) |
						(extract_file_name(del_trailing_slash(item.path)).starts_with(L'.')? FILE_ATTRIBUTE_HIDDEN : 0));
				}
				break;
			}
			prop.detach(value);
			return S_OK;
		COM_ERROR_HANDLER_END
	}

	STDMETHODIMP Extract(const UInt32* indices, UInt32 count, Int32 test_mode, IArchiveExtractCallback* callback) noexcept override
	{
		ADAPTER_BEGIN
			extract(indices, count, test_mode != 0, callback);
			return S_OK;
		ADAPTER_END
	}

	STDMETHODIMP GetArchiveProperty(PROPID id, PROPVARIANT* value) noexcept override
	{
		COM_ERROR_HANDLER_BEGIN
			PropVariant prop;
			switch (id)
			{
			case kpidPhySize:
				prop = size; break;
			case kpidMethod:
				if (!method.empty()) prop = method;
				break;
			case kpidErrorFlags:
				if (!error_text.empty()) prop = kpv_ErrorFlags_HeadersError;
				break;
			case kpidError:
				if (!error_text.empty()) prop = error_text;
				break;
			case kpidWarning:
				if (!warning_text.empty()) prop = warning_text;
				break;
			}
			prop.detach(value);
			return S_OK;
		COM_ERROR_HANDLER_END
	}

	STDMETHODIMP GetNumberOfProperties(UInt32* count) noexcept override
	{
		*count = static_cast<UInt32>(std::size(c_item_properties));
		return S_OK;
	}

	STDMETHODIMP GetPropertyInfo(UInt32 index, BSTR* name, PROPID* id, VARTYPE* type) noexcept override
	{
		return get_property_info(c_item_properties, index, name, id, type);
	}

	STDMETHODIMP GetNumberOfArchiveProperties(UInt32* count) noexcept override
	{
		*count = static_cast<UInt32>(std::size(c_archive_properties));
		return S_OK;
	}

	STDMETHODIMP GetArchivePropertyInfo(UInt32 index, BSTR* name, PROPID* id, VARTYPE* type) noexcept override
	{
		return get_property_info(c_archive_properties, index, name, id, type);
	}

	STDMETHODIMP UpdateItems(ISequentialOutStream* out_stream, UInt32 count, IArchiveUpdateCallback* callback) noexcept override
	{
		ADAPTER_BEGIN
			update(out_stream, count, callback);
			return S_OK;
		ADAPTER_END
	}

	STDMETHODIMP GetFileTimeType(UInt32* type) noexcept override
	{
		*type = NFileTimeType::kWindows;
		return S_OK;
	}

	STDMETHODIMP SetProperties(const wchar_t* const* names, const PROPVARIANT* values, UInt32 count) noexcept override
	{
		COM_ERROR_HANDLER_BEGIN
			settings = {};
			for (UInt32 i = 0; i != count; ++i)
			{
				const string name = names[i];
				const PropVariant value(values[i]);
				if (equal_icase(name, L"x"sv))
				{
					if (!value.is_size())
						fail(L"Wrong compression level"sv);
					settings.level = static_cast<UInt32>(std::min<UInt64>(value.get_size(), 9));
				}
				else if (name == L"0"sv || equal_icase(name, L"m"sv))
				{
					if (value.is_str())
						settings.method = value.get_str();
				}
				else if (equal_icase(name, L"em"sv) && value.is_str())
					settings.encryption = value.get_str();
				else if (name == L"filter"sv && value.is_str())
					settings.filter = value.get_str();
				else if (equal_icase(name, L"he"sv))
				{
					if (is_true(values[i]))
						fail(L"libarchive cannot encrypt the names of files"sv);
				}
				else if (equal_icase(name, L"s"sv) || equal_icase(name, L"qs"sv) || equal_icase(name, L"mt"sv))
				{
					// Only the speed and the size depend on these. 7z archives are always solid here.
				}
				else
					fail(L"This parameter is not supported by libarchive: "sv + name);
			}
			return S_OK;
		COM_ERROR_HANDLER_END
	}

private:
	void reset()
	{
		stream.Release();
		items.clear();
		method.clear();
		error_text.clear();
		warning_text.clear();
		size = 0;
		filter_code = ARCHIVE_FILTER_NONE;
		filter_count = 0;
	}

	bool read_items(IInStream* new_stream, IArchiveOpenCallback* callback)
	{
		ComObject<ICryptoGetTextPassword> password_source;
		if (callback)
			callback->QueryInterface(IID_ICryptoGetTextPassword, reinterpret_cast<void**>(password_source.ref()));

		Reader reader(format, new_stream, password_source);
		const auto open_result = reader.open();
		size = reader.stream_size();
		if (open_result != ARCHIVE_OK && open_result != ARCHIVE_WARN)
			return false;

		const auto report = [&]
		{
			if (!callback)
				return;
			const UInt64 files = items.size(), bytes = std::min(reader.position(), size);
			CHECK_CALLBACK(callback->SetCompleted(&files, &bytes));
		};
		if (callback)
			CHECK_CALLBACK(callback->SetTotal({}, &size));

		std::unordered_map<std::string, UInt32> files;
		archive_entry* entry{};
		while (true)
		{
			const auto result = reader.next(entry);

			if (items.empty())
			{
				filter_code = archive_filter_code(reader.get(), 0);
				if (format.filter_code && !has_filter(reader.get()))
					return false;
			}

			if (result == ARCHIVE_EOF)
				break;
			if (result == ARCHIVE_RETRY)
				continue;
			if (result != ARCHIVE_OK && result != ARCHIVE_WARN)
			{
				if (items.empty())
				{
					// The format is right, but the headers are encrypted
					if (archive_read_has_encrypted_entries(reader.get()) > 0)
						fail(get_error_text(reader.get()));
					return false;
				}
				error_text = get_error_text(reader.get());
				break;
			}
			if (result == ARCHIVE_WARN && warning_text.empty())
				warning_text = get_error_text(reader.get());

			if (items.size() == c_dup_index)
				fail(L"Too many items in the archive"sv);

			const auto index = static_cast<UInt32>(items.size());
			auto item = get_item(entry, format, index);
			if (format.id == 0x01 && item.is_file() && item.size.value_or(1))
				update_zip_method(reader.get());
			if (format.kind == Kind::container)
			{
				if (item.is_hardlink())
				{
					if (const auto target = files.find(item.hardlink); target != files.end())
					{
						item.hardlink_target = target->second;
						auto& target_item = items[target->second];
						if (!item.size.value_or(0))
							item.data_source = target->second;
						else if (target_item.is_file() && !target_item.size.value_or(0))
							target_item.data_source = index; // cpio keeps the data in the last link
					}
				}
				if (!item.is_dir())
					files[get_text(entry, archive_entry_pathname, archive_entry_pathname_utf8)] = index;
			}
			items.push_back(std::move(item));
			report();

			if (format.kind == Kind::single)
				break;
		}

		// Links refer to previous items, which are already resolved, or to an item with data
		for (auto& item: items)
		{
			if (item.data_source == c_no_target)
				continue;
			while (items[item.data_source].data_source != c_no_target)
				item.data_source = items[item.data_source].data_source;
			item.size = items[item.data_source].size;
		}

		if (format.kind == Kind::single)
		{
			if (items.empty())
			{
				// An empty file, compressed
				Item item;
				item.mode = S_IFREG;
				item.size = 0;
				items.push_back(std::move(item));
			}
			else if (is_tar(new_stream))
			{
				// Let it be opened as tar, without an intermediate level
				return false;
			}
		}
		else if (format.id == 0xEE && items.empty() && !is_empty_tar(new_stream))
			return false;

		for (int i = 0, count = archive_filter_count(reader.get()); i < count; ++i)
		{
			if (archive_filter_code(reader.get(), i) == ARCHIVE_FILTER_NONE)
				continue;
			++filter_count;
			if (format.id == 0x01)
				continue;
			if (!method.empty())
				method += L' ';
			method += from_native(archive_filter_name(reader.get(), i));
		}
		if (format.kind == Kind::container && format.id != 0x01)
		{
			if (const auto name = archive_format_name(reader.get()))
				method += (method.empty()? L""sv : L" "sv) + from_native(name);
		}
		return true;
	}

	// The first compression used in the archive, it is also used for new files. See Archive::load_update_props.
	void update_zip_method(archive* a)
	{
		if (!method.empty() && method != L"Copy"sv)
			return;

		// "ZIP 2.0 (deflation)"
		static constexpr std::pair<std::string_view, string_view> methods[]
		{
			{ "(uncompressed)"sv, L"Copy"sv },
			{ "(deflation)"sv, L"Deflate"sv },
			{ "(deflation-64-bit)"sv, L"Deflate64"sv },
			{ "(bzip)"sv, L"BZip2"sv },
			{ "(lzma)"sv, L"LZMA"sv },
			{ "(ppmd-1)"sv, L"PPMd"sv },
			{ "(zstd)"sv, L"ZSTD"sv },
			{ "(xz)"sv, L"XZ"sv },
		};
		const auto text = archive_format_name(a);
		const auto format_name = text? std::string_view(text) : std::string_view{};
		for (const auto& [name, value]: methods)
		{
			if (format_name.find(name) != format_name.npos)
				method = value;
		}
	}

	bool has_filter(archive* a) const
	{
		for (int i = 0, count = archive_filter_count(a); i < count; ++i)
		{
			if (archive_filter_code(a, i) == format.filter_code)
				return true;
		}
		return false;
	}

	static bool is_tar(IInStream* stream)
	{
		const auto tar = std::ranges::find(formats(), 0xEE, &Format::id);
		if (tar == formats().end())
			return false;
		Reader reader(*tar, stream, {});
		archive_entry* entry;
		const auto result = reader.open();
		if (result != ARCHIVE_OK && result != ARCHIVE_WARN)
			return false;
		const auto next = reader.next(entry);
		return next == ARCHIVE_OK || next == ARCHIVE_WARN || (next == ARCHIVE_EOF && is_empty_tar(stream));
	}

	//------------------------------------------------------------------------- Extraction

	struct ExtractState
	{
		IArchiveExtractCallback* callback;
		Int32 mode;
		UInt64 completed;
	};

	void copy_data(Reader& reader, const Item& item, ISequentialOutStream* out_stream, ExtractState& state, Int32& result)
	{
		Buffer<char> buffer(c_buffer_size);
		UInt64 total = 0;
		while (true)
		{
			const auto size_read = reader.read(buffer.data(), buffer.size());
			if (size_read == ARCHIVE_RETRY)
				continue;
			if (size_read < 0)
			{
				result = get_operation_result(reader.get());
				return;
			}
			if (!size_read)
				break;

			for (UInt32 pos = 0; out_stream && pos != static_cast<UInt32>(size_read);)
			{
				UInt32 size_written = 0;
				CHECK_CALLBACK(out_stream->Write(buffer.data() + pos, static_cast<UInt32>(size_read) - pos, &size_written));
				if (!size_written)
					FAIL(E_FAIL);
				pos += size_written;
			}
			total += static_cast<UInt64>(size_read);
			state.completed += static_cast<UInt64>(size_read);
			CHECK_CALLBACK(state.callback->SetCompleted(&state.completed));
		}
		if (item.size && total != *item.size)
			result = NArchive::NExtract::NOperationResult::kUnexpectedEnd;
	}

	// The reader is at the data
	void extract_item(Reader& reader, UInt32 index, bool has_data, ExtractState& state)
	{
		const auto& item = items[index];
		ComObject<ISequentialOutStream> out_stream;
		CHECK_CALLBACK(state.callback->GetStream(index, out_stream.ref(), state.mode));
		if (!out_stream && state.mode == NArchive::NExtract::NAskMode::kExtract)
			return;

		CHECK_CALLBACK(state.callback->PrepareOperation(state.mode));
		Int32 result = NArchive::NExtract::NOperationResult::kOK;
		if (!has_data)
			result = NArchive::NExtract::NOperationResult::kUnavailable;
		else if (item.is_file())
			copy_data(reader, item, out_stream, state, result);
		else if (out_stream) // a device, a socket...
			result = NArchive::NExtract::NOperationResult::kUnsupportedMethod;
		out_stream.Release();
		CHECK_CALLBACK(state.callback->SetOperationResult(result));
	}

	void extract(const UInt32* indices, UInt32 count, bool test_mode, IArchiveExtractCallback* callback)
	{
		if (!stream)
			FAIL(E_FAIL);

		std::vector<bool> requested(items.size(), count == static_cast<UInt32>(-1));
		if (count != static_cast<UInt32>(-1))
		{
			for (UInt32 i = 0; i != count; ++i)
			{
				if (indices[i] >= items.size())
					FAIL(E_INVALIDARG);
				requested[indices[i]] = true;
			}
		}

		// A hard link without data is a copy of its target. There is one stream at a time, so copies need their own passes.
		std::map<UInt32, std::list<UInt32>> copies;
		size_t left = 0;
		UInt64 total = 0;
		for (UInt32 i = 0; i != items.size(); ++i)
		{
			if (!requested[i])
				continue;
			total += items[i].size.value_or(0);
			if (items[i].data_source != c_no_target)
			{
				copies[items[i].data_source].push_back(i);
				requested[i] = false;
			}
			else
				++left;
		}
		CHECK_CALLBACK(callback->SetTotal(total));

		ComObject<ICryptoGetTextPassword> password_source;
		callback->QueryInterface(IID_ICryptoGetTextPassword, reinterpret_cast<void**>(password_source.ref()));

		using namespace NArchive::NExtract;
		ExtractState state{ callback, test_mode? NAskMode::kTest : NAskMode::kExtract, 0 };

		for (bool first_pass = true; left || !copies.empty(); first_pass = false)
		{
			if (!first_pass)
				left = copies.size();

			Reader reader(format, stream, password_source);
			const auto open_result = reader.open();
			if (open_result != ARCHIVE_OK && open_result != ARCHIVE_WARN)
				fail(get_error_text(reader.get()));

			for (UInt32 index = 0; left; ++index)
			{
				archive_entry* entry;
				const auto result = reader.next(entry);
				if (result == ARCHIVE_RETRY)
				{
					--index;
					continue;
				}

				if (result == ARCHIVE_EOF && format.kind == Kind::single && !index)
				{
					// An empty file, compressed
					extract_item(reader, 0, true, state);
					left = 0;
					break;
				}

				if (result != ARCHIVE_OK && result != ARCHIVE_WARN)
					fail(result == ARCHIVE_EOF? L"The archive has been changed"s : get_error_text(reader.get()));
				if (index >= items.size())
					fail(L"The archive has been changed"sv);

				if (first_pass)
				{
					if (!requested[index])
						continue;
					const auto& item = items[index];
					// The target is not in the archive
					extract_item(reader, index, !item.is_hardlink() || item.size.value_or(0), state);
					--left;
				}
				else if (const auto target = copies.find(index); target != copies.end())
				{
					// Nothing but files can be copied
					extract_item(reader, target->second.front(), items[index].is_file(), state);
					target->second.pop_front();
					if (target->second.empty())
						copies.erase(target);
					--left;
				}
			}
		}
	}

	//------------------------------------------------------------------------- Update

	struct NewItem
	{
		UInt32 index;
		bool new_data;
		bool new_properties;
	};

	static PropVariant get_new_property(IArchiveUpdateCallback* callback, UInt32 index, PROPID id)
	{
		PropVariant prop;
		CHECK_CALLBACK(callback->GetProperty(index, id, prop.ref()));
		return prop;
	}

	using Entry = std::unique_ptr<archive_entry, void(*)(archive_entry*)>;

	static Entry check_entry(archive_entry* entry)
	{
		if (!entry)
			FAIL(E_OUTOFMEMORY);
		return { entry, archive_entry_free };
	}

	static void set_properties(archive_entry* entry, IArchiveUpdateCallback* callback, UInt32 index, string& path)
	{
		const auto path_prop = get_new_property(callback, index, kpidPath);
		if (!path_prop.is_str())
			FAIL(E_INVALIDARG);
		path = path_prop.get_str();
		const auto native_path = to_native(path);
		if (native_path.empty())
			fail(path + L"\nWrong name"sv);
		archive_entry_set_pathname(entry, native_path.c_str());

		const auto is_dir_prop = get_new_property(callback, index, kpidIsDir);
		const bool is_dir = is_dir_prop.is_bool() && is_dir_prop.get_bool();
		const auto mode_prop = get_new_property(callback, index, kpidPosixAttrib);
		const auto mode = mode_prop.is_uint()? static_cast<mode_t>(mode_prop.get_uint()) : 0;
		archive_entry_set_mode(entry, mode & S_IFMT? mode : is_dir? S_IFDIR | 0755 : S_IFREG | 0644);

		const auto link = get_new_property(callback, index, kpidSymLink);
		if (link.is_str())
		{
			const auto target = to_native(link.get_str());
			if (target.empty())
				fail(path + L"\nWrong target of the link"sv);
			archive_entry_set_symlink(entry, target.c_str());
		}

		const auto set_time = [&](PROPID id, void(*set)(archive_entry*, time_t, long))
		{
			const auto prop = get_new_property(callback, index, id);
			if (!prop.is_filetime())
				return;
			const auto time = to_timespec(prop.get_filetime());
			set(entry, time.tv_sec, time.tv_nsec);
		};
		set_time(kpidMTime, archive_entry_set_mtime);
		set_time(kpidATime, archive_entry_set_atime);
		set_time(kpidChangeTime, archive_entry_set_ctime);

		const auto set_number = [&](PROPID id, void(*set)(archive_entry*, la_int64_t))
		{
			if (const auto prop = get_new_property(callback, index, id); prop.is_uint())
				set(entry, static_cast<la_int64_t>(prop.get_uint()));
		};
		set_number(kpidUserId, archive_entry_set_uid);
		set_number(kpidGroupId, archive_entry_set_gid);

		const auto set_name = [&](PROPID id, void(*set)(archive_entry*, const char*))
		{
			if (const auto prop = get_new_property(callback, index, id); prop.is_str())
				set(entry, to_native(prop.get_str()).c_str());
		};
		set_name(kpidUser, archive_entry_set_uname);
		set_name(kpidGroup, archive_entry_set_gname);
	}

	static void add_item(Writer& writer, IArchiveUpdateCallback* callback, UInt32 index, UInt64& completed)
	{
		const auto entry = check_entry(archive_entry_new2(writer.get()));
		string path;
		set_properties(entry.get(), callback, index, path);
		const bool is_file = archive_entry_filetype(entry.get()) == AE_IFREG;

		ComObject<ISequentialInStream> in_stream;
		if (is_file)
		{
			const auto result = callback->GetStream(index, in_stream.ref());
			CHECK_CALLBACK(result);
			if (result == S_FALSE) // the caller has reported it and decided to skip
				return;
			if (!in_stream)
				FAIL(E_FAIL);

			// It can differ from the size in the directory by now
			UInt64 file_size = 0;
			ComObject<IStreamGetSize> get_size;
			if (in_stream->QueryInterface(IID_IStreamGetSize, reinterpret_cast<void**>(get_size.ref())) == S_OK)
				CHECK_CALLBACK(get_size->GetSize(&file_size));
			else if (const auto prop = get_new_property(callback, index, kpidSize); prop.is_size())
				file_size = prop.get_size();
			archive_entry_set_size(entry.get(), static_cast<la_int64_t>(file_size));
		}
		else
			archive_entry_set_size(entry.get(), 0);

		writer.write_header(entry.get(), path);

		if (is_file)
		{
			Buffer<char> buffer(c_buffer_size);
			const auto file_size = static_cast<UInt64>(archive_entry_size(entry.get()));
			UInt64 total = 0;
			while (true)
			{
				UInt32 size_read = 0;
				CHECK_CALLBACK(in_stream->Read(buffer.data(), static_cast<UInt32>(buffer.size()), &size_read));
				total += size_read;
				// The size has been already written. Neither cut nor pad the file silently.
				if (total > file_size || (!size_read && total != file_size))
					fail(path + L"\nThe file has been changed while it was being read"sv);
				if (!size_read)
					break;
				writer.write_data(buffer.data(), size_read);
				completed += size_read;
				CHECK_CALLBACK(callback->SetCompleted(&completed));
			}
			in_stream.Release();
		}
		writer.finish_entry();
		CHECK_CALLBACK(callback->SetOperationResult(NArchive::NUpdate::NOperationResult::kOK));
	}

	static void copy_item(Reader& reader, Writer& writer, archive_entry* source, const Item& item, IArchiveUpdateCallback* callback, const NewItem& new_item, UInt64& completed)
	{
		const auto entry = check_entry(archive_entry_clone(source));
		// The data is read without holes
		archive_entry_sparse_clear(entry.get());

		auto path = item.path;
		if (new_item.new_properties)
			set_properties(entry.get(), callback, new_item.index, path);

		const bool has_data = archive_entry_size_is_set(source) && archive_entry_size(source) > 0;
		if (!archive_entry_size_is_set(source) && item.is_file() && !item.is_hardlink())
			fail(path + L"\nThe size of the item is unknown, it cannot be copied to the new archive"sv);

		writer.write_header(entry.get(), path);
		if (has_data && !item.is_link())
		{
			Buffer<char> buffer(c_buffer_size);
			UInt64 total = 0;
			while (true)
			{
				const auto size_read = reader.read(buffer.data(), buffer.size());
				if (size_read == ARCHIVE_RETRY)
					continue;
				if (size_read < 0)
					fail(path + L'\n' + get_error_text(reader.get()));
				if (!size_read)
					break;
				writer.write_data(buffer.data(), static_cast<size_t>(size_read));
				total += static_cast<UInt64>(size_read);
				completed += static_cast<UInt64>(size_read);
				CHECK_CALLBACK(callback->SetCompleted(&completed));
			}
			if (total != static_cast<UInt64>(archive_entry_size(source)))
				fail(path + L"\nUnexpected end of data"sv);
		}
		writer.finish_entry();
	}

	// Is it possible to write the rest of the archive as it is?
	void check_source(const std::map<UInt32, NewItem>& copied)
	{
		if (!error_text.empty())
			fail(L"The archive is damaged, it cannot be updated\n"sv + error_text);
		if (!warning_text.empty())
			fail(L"The archive cannot be updated without loss\n"sv + warning_text);
		if (format.kind == Kind::container && filter_count > 1)
			fail(L"The archive is compressed more than once, it cannot be updated"sv);

		if (format.id == 0x01)
			check_zip_tail(stream, size);
		else if (format.id == 0x07)
			check_7z_tail(stream, size);

		for (const auto& [index, new_item]: copied)
		{
			const auto& item = items[index];
			if (item.encrypted)
				fail(item.path + L"\nArchives with encrypted items cannot be updated by libarchive"sv);
			if (item.is_hardlink())
			{
				if (item.hardlink_target == c_no_target)
					continue; // as broken as it was
				const auto target = copied.find(item.hardlink_target);
				if (target == copied.end() || target->second.new_properties)
					fail(item.path + L"\nIt is a hard link to an item that would be replaced or deleted"sv);
			}
		}
	}

	void setup_writer(Writer& writer, const std::string& password) const
	{
		const auto level = settings.level;
		const auto level_text = std::to_string(level.value_or(5));

		if (format.kind == Kind::single)
		{
			if (level)
				writer.set_option(true, "compression-level", level_text);
		}
		else if (format.id == 0xEE)
		{
			// An existing archive keeps its compression
			const auto compression = std::ranges::find_if(compressions(), [&](const Compression& i)
			{
				return stream? i.code == filter_code : equal_icase(i.name, settings.filter);
			});
			if (compression != compressions().end())
			{
				if (!can_write(compression->write))
					fail(L"libarchive cannot write this compression: "sv + compression->name);
				writer.add_filter(compression->write);
				if (level && *level && compression->code != ARCHIVE_FILTER_COMPRESS)
					writer.set_option(true, "compression-level", level_text);
			}
			else if (stream? filter_code != ARCHIVE_FILTER_NONE : !settings.filter.empty())
				fail(L"libarchive cannot write this compression"sv);
		}
		else
		{
			const bool is_7z = format.id == 0x07;
			struct Method
			{
				string_view name;
				const char* name_7z;
				const char* name_zip;
			};
			static constexpr Method methods[]
			{
				{ L"Copy"sv,    "store",   "store" },
				{ L"Store"sv,   "store",   "store" },
				{ L"Deflate"sv, "deflate", "deflate" },
				{ L"BZip2"sv,   "bzip2",   "bzip2" },
				{ L"LZMA"sv,    "lzma1",   "lzma" },
				{ L"LZMA2"sv,   "lzma2",   {} },
				{ L"XZ"sv,      {},        "xz" },
				{ L"PPMD"sv,    "ppmd",    {} },
				{ L"ZSTD"sv,    "zstd",    "zstd" },
			};

			const auto store = level && !*level;
			if (store)
				writer.set_option(false, "compression", "store");
			else if (!settings.method.empty())
			{
				// Parameters after : are not supported
				const auto iter = std::ranges::find_if(methods, [&](const Method& i){ return equal_icase(i.name, settings.method); });
				const auto name = iter == std::end(methods)? nullptr : is_7z? iter->name_7z : iter->name_zip;
				if (!name)
					fail(L"This compression method is not supported by libarchive: "sv + settings.method);
				writer.set_option(false, "compression", name);
			}
			else
				writer.set_option(false, "compression", is_7z? "lzma2" : "deflate");

			if (!store && level)
				writer.set_option(false, "compression-level", level_text);

			if (!password.empty())
			{
				if (is_7z)
					fail(L"libarchive cannot encrypt 7z archives. Use zip"sv);

				const auto& name = settings.encryption;
				const auto encryption =
					name.empty() || equal_icase(name, L"AES256"sv)? "aes256" :
					equal_icase(name, L"AES128"sv)? "aes128" :
					equal_icase(name, L"ZipCrypto"sv)? "zipcrypt" :
					nullptr;
				if (!encryption)
					fail(L"This encryption method is not supported by libarchive: "sv + name);
				writer.set_option(false, "encryption", encryption);
				writer.set_password(password);
			}
		}

		if (!password.empty() && format.id != 0x01)
			fail(L"This format does not support encryption"sv);
	}

	static std::string get_new_password(IArchiveUpdateCallback* callback)
	{
		ComObject<ICryptoGetTextPassword2> source;
		if (callback->QueryInterface(IID_ICryptoGetTextPassword2, reinterpret_cast<void**>(source.ref())) != S_OK)
			return {};
		Int32 is_defined = 0;
		BSTR value{};
		CHECK_CALLBACK(source->CryptoGetTextPassword2(&is_defined, &value));
		GUARD(SysFreeString(value));
		if (!is_defined)
			return {};
		auto result = to_native({ value, SysStringLen(value) });
		if (result.empty())
			fail(L"Wrong password"sv);
		return result;
	}

	void update(ISequentialOutStream* out_stream, UInt32 count, IArchiveUpdateCallback* callback)
	{
		std::map<UInt32, NewItem> copied;
		std::vector<UInt32> added;
		UInt64 total = 0;
		for (UInt32 i = 0; i != count; ++i)
		{
			Int32 new_data = 0, new_properties = 0;
			UInt32 old_index = static_cast<UInt32>(-1);
			CHECK_CALLBACK(callback->GetUpdateItemInfo(i, &new_data, &new_properties, &old_index));
			if (new_data)
			{
				added.push_back(i);
				if (const auto prop = get_new_property(callback, i, kpidSize); prop.is_size())
					total += prop.get_size();
			}
			else
			{
				if (!stream || old_index >= items.size())
					FAIL(E_INVALIDARG);
				if (!copied.try_emplace(old_index, NewItem{ i, false, new_properties != 0 }).second)
					FAIL(E_INVALIDARG);
				if (!items[old_index].is_hardlink())
					total += items[old_index].size.value_or(0);
			}
		}
		CHECK_CALLBACK(callback->SetTotal(total));

		if (format.kind == Kind::single && copied.size() + added.size() != 1)
			fail(L"This format can store only one file"sv);

		if (stream)
			check_source(copied);

		if (format.kind == Kind::single && !copied.empty())
		{
			// Nothing has been changed
			for (UInt64 pos = 0; pos != size;)
			{
				const auto data = read_range(stream, pos, static_cast<size_t>(std::min<UInt64>(size - pos, c_buffer_size)));
				pos += data.size();
				for (size_t written = 0; written != data.size();)
				{
					UInt32 size_written = 0;
					CHECK_CALLBACK(out_stream->Write(data.data() + written, static_cast<UInt32>(data.size() - written), &size_written));
					if (!size_written)
						FAIL(E_FAIL);
					written += size_written;
				}
			}
			return;
		}

		const auto password = get_new_password(callback);
		if (!password.empty() && !copied.empty())
			fail(L"libarchive cannot encrypt only the added files. Create a new archive"sv);

		Writer writer(format, out_stream);
		setup_writer(writer, password);
		writer.open();

		UInt64 completed = 0;
		if (stream && format.kind == Kind::container)
		{
			Reader reader(format, stream, {});
			if (reader.open() != ARCHIVE_OK)
				fail(get_error_text(reader.get()));

			UInt32 index = 0;
			while (true)
			{
				archive_entry* entry;
				const auto result = reader.next(entry);
				if (result == ARCHIVE_EOF)
					break;
				if (result == ARCHIVE_RETRY)
					continue;
				if (result != ARCHIVE_OK)
					fail(get_error_text(reader.get()));
				if (index >= items.size())
					fail(L"The archive has been changed"sv);
				if (const auto iter = copied.find(index); iter != copied.end())
					copy_item(reader, writer, entry, items[index], callback, iter->second, completed);
				++index;
			}
			if (index != items.size())
				fail(L"The archive has been changed"sv);

			if (format.id == 0xEE && filter_code == ARCHIVE_FILTER_NONE)
			{
				const auto end = std::min(static_cast<UInt64>(archive_filter_bytes(reader.get(), 0)), size);
				if (!is_zero_tail(stream, end, size))
					fail(L"There is something after the end of the archive, it cannot be updated"sv);
			}
		}

		for (const auto& i: added)
			add_item(writer, callback, i, completed);

		writer.close();
	}

	const Format& format;
	ComObject<IInStream> stream;
	std::vector<Item> items;
	UInt64 size{};
	string method;
	string error_text;
	string warning_text;
	int filter_code{ ARCHIVE_FILTER_NONE };
	int filter_count{};
	Settings settings;
};

//----------------------------------------------------------------------------- Volumes

class VolumesStream: public IInStream, public ComBase
{
public:
	struct Volume
	{
		ComObject<IInStream> stream;
		UInt64 begin;
		UInt64 end;
	};

	explicit VolumesStream(const std::vector<Volume>& volumes): volumes(volumes) {}

	UNKNOWN_IMPL_BEGIN
		UNKNOWN_IMPL_ITF(ISequentialInStream)
		UNKNOWN_IMPL_ITF(IInStream)
	UNKNOWN_IMPL_END

	STDMETHODIMP Read(void* data, UInt32 size, UInt32* size_read) noexcept override
	{
		if (size_read)
			*size_read = 0;
		UInt32 total = 0;
		while (total != size)
		{
			const auto volume = std::ranges::find_if(volumes, [&](const Volume& i){ return pos >= i.begin && pos < i.end; });
			if (volume == volumes.end())
				break;
			if (const auto result = volume->stream->Seek(static_cast<Int64>(pos - volume->begin), STREAM_SEEK_SET, {}); FAILED(result))
				return result;
			UInt32 portion = 0;
			const auto result = volume->stream->Read(static_cast<char*>(data) + total, static_cast<UInt32>(std::min<UInt64>(size - total, volume->end - pos)), &portion);
			if (FAILED(result))
				return result;
			if (!portion)
				return HRESULT_FROM_WIN32(EIO);
			pos += portion;
			total += portion;
		}
		if (size_read)
			*size_read = total;
		return S_OK;
	}

	STDMETHODIMP Seek(Int64 offset, UInt32 origin, UInt64* new_position) noexcept override
	{
		const auto base = origin == STREAM_SEEK_SET? 0 : origin == STREAM_SEEK_CUR? static_cast<Int64>(pos) : static_cast<Int64>(volumes.back().end);
		if (offset < -base)
			return MY_E_ERROR_NEGATIVE_SEEK;
		pos = static_cast<UInt64>(base + offset);
		if (new_position)
			*new_position = pos;
		return S_OK;
	}

private:
	std::vector<Volume> volumes;
	UInt64 pos{};
};

class SplitHandler: public IInArchive, public IInArchiveGetStream, public ComBase
{
public:
	UNKNOWN_IMPL_BEGIN
		UNKNOWN_IMPL_ITF(IInArchive)
		UNKNOWN_IMPL_ITF(IInArchiveGetStream)
	UNKNOWN_IMPL_END

	STDMETHODIMP Open(IInStream* stream, const UInt64*, IArchiveOpenCallback* callback) noexcept override
	{
		ADAPTER_BEGIN
			volumes.clear();
			ComObject<IArchiveOpenVolumeCallback> source;
			if (!callback || callback->QueryInterface(IID_IArchiveOpenVolumeCallback, reinterpret_cast<void**>(source.ref())) != S_OK)
				return S_FALSE;

			PropVariant prop;
			CHECK_CALLBACK(source->GetProperty(kpidName, prop.ref()));
			if (!prop.is_str())
				return S_FALSE;
			const auto first_name = prop.get_str();
			if (!first_name.ends_with(c_volume_ext) || first_name.size() == c_volume_ext.size())
				return S_FALSE;
			name = first_name.substr(0, first_name.size() - c_volume_ext.size());

			std::vector<VolumesStream::Volume> result;
			const auto add = [&](IInStream* volume)
			{
				const auto begin = result.empty()? 0 : result.back().end;
				result.emplace_back(ComObject<IInStream>(volume), begin, begin + get_stream_size(volume));
			};
			add(stream);
			while (true)
			{
				auto number = uint_to_str(result.size() + 1);
				if (number.size() < 3)
					number.insert(0, 3 - number.size(), L'0');
				ComObject<IInStream> volume;
				const auto status = source->GetStream((name + L'.' + number).c_str(), volume.ref());
				CHECK_CALLBACK(status);
				if (status != S_OK || !volume)
					break;
				add(volume);
			}
			if (result.size() < 2)
				return S_FALSE;
			volumes = std::move(result);
			return S_OK;
		ADAPTER_END
	}

	STDMETHODIMP Close() noexcept override
	{
		volumes.clear();
		return S_OK;
	}

	STDMETHODIMP GetNumberOfItems(UInt32* count) noexcept override
	{
		*count = volumes.empty()? 0 : 1;
		return S_OK;
	}

	STDMETHODIMP GetProperty(UInt32, PROPID id, PROPVARIANT* value) noexcept override
	{
		COM_ERROR_HANDLER_BEGIN
			PropVariant prop;
			if (id == kpidPath)
				prop = name;
			else if (id == kpidSize && !volumes.empty())
				prop = volumes.back().end;
			prop.detach(value);
			return S_OK;
		COM_ERROR_HANDLER_END
	}

	STDMETHODIMP Extract(const UInt32*, UInt32 count, Int32 test_mode, IArchiveExtractCallback* callback) noexcept override
	{
		ADAPTER_BEGIN
			if (!count || volumes.empty())
				return S_OK;

			using namespace NArchive::NExtract;
			const auto mode = test_mode? NAskMode::kTest : NAskMode::kExtract;
			CHECK_CALLBACK(callback->SetTotal(volumes.back().end));
			ComObject<ISequentialOutStream> out_stream;
			CHECK_CALLBACK(callback->GetStream(0, out_stream.ref(), mode));
			if (!out_stream && mode == NAskMode::kExtract)
				return S_OK;
			CHECK_CALLBACK(callback->PrepareOperation(mode));

			const ComObject<IInStream> in_stream(new VolumesStream(volumes));
			Buffer<char> buffer(c_buffer_size);
			UInt64 completed = 0;
			while (true)
			{
				UInt32 size_read = 0;
				CHECK_CALLBACK(in_stream->Read(buffer.data(), static_cast<UInt32>(buffer.size()), &size_read));
				if (!size_read)
					break;
				for (UInt32 pos = 0; out_stream && pos != size_read;)
				{
					UInt32 size_written = 0;
					CHECK_CALLBACK(out_stream->Write(buffer.data() + pos, size_read - pos, &size_written));
					if (!size_written)
						FAIL(E_FAIL);
					pos += size_written;
				}
				completed += size_read;
				CHECK_CALLBACK(callback->SetCompleted(&completed));
			}
			out_stream.Release();
			CHECK_CALLBACK(callback->SetOperationResult(NOperationResult::kOK));
			return S_OK;
		ADAPTER_END
	}

	STDMETHODIMP GetArchiveProperty(PROPID id, PROPVARIANT* value) noexcept override
	{
		COM_ERROR_HANDLER_BEGIN
			PropVariant prop;
			if (id == kpidMainSubfile)
				prop = UInt32{ 0 };
			else if (id == kpidNumVolumes)
				prop = static_cast<UInt32>(volumes.size());
			prop.detach(value);
			return S_OK;
		COM_ERROR_HANDLER_END
	}

	STDMETHODIMP GetNumberOfProperties(UInt32* count) noexcept override
	{
		*count = static_cast<UInt32>(std::size(c_properties));
		return S_OK;
	}

	STDMETHODIMP GetPropertyInfo(UInt32 index, BSTR* prop_name, PROPID* id, VARTYPE* type) noexcept override
	{
		return get_property_info(c_properties, index, prop_name, id, type);
	}

	STDMETHODIMP GetNumberOfArchiveProperties(UInt32* count) noexcept override
	{
		*count = static_cast<UInt32>(std::size(c_own_properties));
		return S_OK;
	}

	STDMETHODIMP GetArchivePropertyInfo(UInt32 index, BSTR* prop_name, PROPID* id, VARTYPE* type) noexcept override
	{
		return get_property_info(c_own_properties, index, prop_name, id, type);
	}

	STDMETHODIMP GetStream(UInt32 index, ISequentialInStream** stream) noexcept override
	{
		COM_ERROR_HANDLER_BEGIN
			*stream = {};
			if (index || volumes.empty())
				return E_INVALIDARG;
			ComObject<ISequentialInStream> result(new VolumesStream(volumes));
			result.detach(stream);
			return S_OK;
		COM_ERROR_HANDLER_END
	}

private:
	static constexpr PropertyInfo c_properties[]{ { kpidPath, VT_BSTR }, { kpidSize, VT_UI8 } };
	static constexpr PropertyInfo c_own_properties[]{ { kpidNumVolumes, VT_UI4 } };

	std::vector<VolumesStream::Volume> volumes;
	string name;
};

//----------------------------------------------------------------------------- Functions of the library

HRESULT WINAPI create_object(const GUID* class_id, const GUID* interface_id, void** object)
{
	COM_ERROR_HANDLER_BEGIN
		*object = {};
		const auto bytes = reinterpret_cast<const unsigned char*>(class_id);
		const ByteVector id(bytes, bytes + sizeof(*class_id));
		const auto format = std::ranges::find_if(formats(), [&](const Format& i){ return get_class_id(i.id) == id; });
		if (format == formats().end())
			return E_INVALIDARG;

		if (format->kind == Kind::split)
			return ComObject(new SplitHandler())->QueryInterface(*interface_id, object);
		return ComObject(new Handler(*format))->QueryInterface(*interface_id, object);
	COM_ERROR_HANDLER_END
}

HRESULT WINAPI get_number_of_formats(UInt32* count)
{
	COM_ERROR_HANDLER_BEGIN
		*count = static_cast<UInt32>(formats().size());
		return S_OK;
	COM_ERROR_HANDLER_END
}

HRESULT WINAPI get_handler_property(UInt32 index, PROPID id, PROPVARIANT* value)
{
	COM_ERROR_HANDLER_BEGIN
		if (index >= formats().size())
			return E_INVALIDARG;

		const auto& format = formats()[index];
		PropVariant prop;
		switch (id)
		{
		case NArchive::NHandlerPropID::kName:
			prop = format.name; break;
		case NArchive::NHandlerPropID::kClassID:
			{
				const auto class_id = get_class_id(format.id);
				prop.set_binary(class_id.data(), class_id.size());
			}
			break;
		case NArchive::NHandlerPropID::kExtension:
			prop = format.extensions; break;
		case NArchive::NHandlerPropID::kUpdate:
			prop = format.updatable; break;
		case NArchive::NHandlerPropID::kSignature:
			if (format.signatures.size() == 1)
				prop.set_binary(format.signatures.front().data(), format.signatures.front().size());
			break;
		case NArchive::NHandlerPropID::kMultiSignature:
			if (format.signatures.size() > 1)
			{
				std::string data;
				for (const auto& i: format.signatures)
					data.append(1, static_cast<char>(i.size())).append(i);
				prop.set_binary(data.data(), data.size());
			}
			break;
		case NArchive::NHandlerPropID::kSignatureOffset:
			prop = format.signature_offset; break;
		case NArchive::NHandlerPropID::kFlags:
			prop = format.flags | (format.signatures.size() > 1? NArcInfoFlags::kMultiSignature : 0); break;
		}
		prop.detach(value);
		return S_OK;
	COM_ERROR_HANDLER_END
}

} // namespace

ArcLib get_system_archive_lib()
{
	ArcLib lib{};
	const auto version = static_cast<UInt64>(archive_version_number()); // 3008005
	lib.version = (version / 1000000) << 48 | (version / 1000 % 1000) << 32 | (version % 1000) << 16;
	lib.module_path = from_native(archive_version_string());
	lib.CreateObject = create_object;
	lib.GetNumberOfFormats = get_number_of_formats;
	lib.GetHandlerProperty2 = get_handler_property;
	return lib;
}

string get_tar_filter(const string_view arc_path)
{
	const auto ext = extract_file_ext(arc_path);
	for (const auto& i: compressions())
	{
		if (std::ranges::any_of(i.tar_extensions, [&](const string_view tar_ext){ return equal_icase(tar_ext, ext); }))
			return string(i.name);
	}
	return {};
}
