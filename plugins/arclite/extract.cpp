#include "msg.hpp"
#include "utils.hpp"
#include "sysutils.hpp"
#include "farutils.hpp"
#include "common.hpp"
#include "ui.hpp"
#include "archive.hpp"
#include "options.hpp"
#ifndef _WIN32
#include "posix_extract.hpp"

#include <sys/stat.h>

// It must not be deleted from the archive after the extraction. The directories it is in, too.
static void mark_as_skipped(const Archive& archive, std::set<UInt32>* indices, UInt32 index)
{
	if (!indices)
		return;
	for (; index != c_root_index && index != c_dup_index; index = archive.file_list[index].parent)
		indices->insert(index);
}
#endif

ExtractOptions::ExtractOptions():
	ignore_errors(false),
	overwrite(oaOverwrite),
	move_files(triUndef),
	separate_dir(triFalse),
	delete_archive(false),
	disable_delete_archive(false),
	open_dir(triFalse)
{
}

static string get_progress_bar_str(unsigned width, unsigned percent1, unsigned percent2)
{
	const wchar_t c_pb_black = 9608;
	const wchar_t c_pb_gray = 9619;
	const wchar_t c_pb_white = 9617;
	unsigned len1 = al_round(static_cast<double>(percent1) / 100 * width);
	if (len1 > width)
		len1 = width;
	unsigned len2 = al_round(static_cast<double>(percent2) / 100 * width);
	if (len2 > width)
		len2 = width;
	if (len2 > len1)
		len2 -= len1;
	else
		len2 = 0;
	unsigned len3 = width - (len1 + len2);
	string result;
	result.append(len1, c_pb_black);
	result.append(len2, c_pb_gray);
	result.append(len3, c_pb_white);
	return result;
}

class ExtractProgress: public ProgressMonitor
{
public:
	explicit ExtractProgress(const string_view arc_path):
		ProgressMonitor(Far::get_msg(MSG_PROGRESS_EXTRACT)),
		arc_path(arc_path)
	{
	}

	void update_extract_file(const string_view file_path_value)
	{
		CriticalSectionLock lock(GetSync());
		file_path = file_path_value;
		update_ui();
	}

	void set_extract_total(UInt64 size)
	{
		CriticalSectionLock lock(GetSync());
		total = size;
	}

	void update_extract_completed(UInt64 size)
	{
		CriticalSectionLock lock(GetSync());
		completed = size;
		update_ui();
	}

	void update_cache_file(const string_view file_path_value)
	{
		CriticalSectionLock lock(GetSync());
		cache_file_path = file_path_value;
		update_ui();
	}

	void set_cache_total(UInt64 size)
	{
		CriticalSectionLock lock(GetSync());
		cache_total = size;
	}

	void update_cache_stored(UInt64 size)
	{
		CriticalSectionLock lock(GetSync());
		cache_stored += size;
		update_ui();
	}

	void update_cache_written(UInt64 size)
	{
		CriticalSectionLock lock(GetSync());
		cache_written += size;
		update_ui();
	}

	void reset_cache_stats()
	{
		cache_stored = 0;
		cache_written = 0;
	}

private:
	void do_update_ui() override
	{
		const unsigned c_width = 60;

		percent_done = calc_percent(completed, total);

		UInt64 speed;
		if (time_elapsed() == 0s)
			speed = 0;
		else
			speed = al_round(static_cast<double>(completed) / std::chrono::duration<double>(time_elapsed()).count());

		if (total && cache_total > total)
			cache_total = total;

		unsigned cache_stored_percent = calc_percent(cache_stored, cache_total);
		unsigned cache_written_percent = calc_percent(cache_written, cache_total);

		std::wostringstream st;
		st << fit_str(arc_path, c_width) << L'\n';
		st << L"\x1\n"sv;
		st << fit_str(file_path, c_width) << L'\n';
		st << std::setw(7) << format_data_size(completed, get_size_suffixes()) << L" / "sv << format_data_size(total, get_size_suffixes()) << L" @ "sv << std::setw(9) << format_data_size(speed, get_speed_suffixes()) << L'\n';
		st << Far::get_progress_bar_str(c_width, percent_done, 100) << L'\n';
		st << L"\x1\n"sv;
		st << fit_str(cache_file_path, c_width) << L'\n';
		st << L"("sv << format_data_size(cache_stored, get_size_suffixes()) << L" - "sv << format_data_size(cache_written, get_size_suffixes()) << L") / "sv << format_data_size(cache_total, get_size_suffixes()) << L'\n';
		st << get_progress_bar_str(c_width, cache_written_percent, cache_stored_percent) << L'\n';
		progress_text = st.str();
	}

	string arc_path;
	UInt64 completed{};
	UInt64 total{};
	string file_path;
	UInt64 cache_stored{};
	UInt64 cache_written{};
	UInt64 cache_total{};
	string cache_file_path;
};


class FileWriteCache
{
public:
#ifdef _WIN32
	FileWriteCache(const std::shared_ptr<Archive>& archive, const std::shared_ptr<bool>& ignore_errors, const std::shared_ptr<ErrorLog>& error_log, const std::shared_ptr<ExtractProgress>& progress):
#else
	FileWriteCache(const std::shared_ptr<Archive>& archive, const std::shared_ptr<bool>& ignore_errors, const std::shared_ptr<ErrorLog>& error_log, const std::shared_ptr<ExtractProgress>& progress, const std::shared_ptr<ExtractRoot>& root, const std::shared_ptr<std::set<UInt32>>& skipped_indices):
		root(root),
		skipped_indices(skipped_indices),
#endif
		archive(archive),
		buffer_size(get_max_cache_size()),
		ignore_errors(ignore_errors),
		error_log(error_log),
		progress(progress)
	{
		progress->set_cache_total(buffer_size);
#ifdef _WIN32
		buffer = static_cast<unsigned char*>(VirtualAlloc({}, buffer_size, MEM_RESERVE, PAGE_NOACCESS));
#else
		buffer = static_cast<unsigned char*>(std::malloc(buffer_size));
#endif
		CHECK_SYS(buffer);
	}
	~FileWriteCache()
	{
#ifdef _WIN32
		VirtualFree(buffer, 0, MEM_RELEASE);
		if (file.is_open())
		{
			file.close();
			File::delete_file_nt(current_rec.file_path);
		}
#else
		// An incomplete file is discarded by its destructor
		std::free(buffer);
#endif
	}
#ifndef _WIN32
	// The target is already checked by the user or there is nothing with this name
	void store_link(const string_view file_path, UInt32 file_id, OverwriteAction overwrite_action, const string& target)
	{
		store_file(file_path, file_id, overwrite_action);
		cache_records.back().link_target = target;
	}
	// The data of the last file is wrong
	void fail_file()
	{
		if (!cache_records.empty())
			cache_records.back().failed = true;
	}
	// Archives can have several items with the same name, the last one wins
	bool is_stored(const string& file_path) const
	{
		return stored_files.contains(file_path);
	}
#endif
	void store_file(const string_view file_path, UInt32 file_id, OverwriteAction overwrite_action)
	{
		CacheRecord rec;
		rec.file_path = file_path;
		rec.file_id = file_id;
		rec.overwrite = overwrite_action;
		rec.buffer_pos = buffer_pos;
		rec.buffer_size = 0;
		cache_records.push_back(rec);
#ifndef _WIN32
		if (overwrite_action != oaRename && overwrite_action != oaAppend)
			stored_files.emplace(file_path);
#endif
	}
	void store_data(const unsigned char* data, size_t size)
	{
		const auto full_buffer_cnt = size / buffer_size;
		for (size_t i = 0; i != full_buffer_cnt; ++i)
		{
			store(data + i * buffer_size, buffer_size);
		}
		store(data + full_buffer_cnt * buffer_size, size % buffer_size);
	}
	void finalize()
	{
		write();
		close_file();
	}

private:
	static const size_t c_min_cache_size = 10 * 1024 * 1024;
	static const size_t c_max_cache_size = 100 * 1024 * 1024;

	struct CacheRecord
	{
		string file_path;
		UInt32 file_id{};
		OverwriteAction overwrite{ OverwriteAction::oaAsk };
		size_t buffer_pos{};
		size_t buffer_size{};
#ifndef _WIN32
		string link_target;
		bool failed{};
#endif
	};

	size_t get_max_cache_size() const
	{
#ifndef _WIN32
		return c_min_cache_size;
	}
	void create_file()
	{
		file_path = current_rec.file_path;
		RETRY_OR_IGNORE_BEGIN
			if (current_rec.overwrite == oaRename)
				file_path = auto_rename(current_rec.file_path);
			if (!current_rec.link_target.empty())
			{
				if (current_rec.overwrite == oaAppend)
					FAIL(HRESULT_FROM_WIN32(EINVAL));
				root->create_symlink(file_path, current_rec.link_target, can_overwrite());
				written_files.insert(file_path);
			}
			else if (current_rec.overwrite == oaAppend)
				file.append(*root, file_path);
			else
				file.create(*root, file_path);
		RETRY_OR_IGNORE_END(*ignore_errors, *error_log, *progress)
		if (error_ignored) set_error();
		progress->update_cache_file(current_rec.file_path);
	}
	// The size in the archive is not trusted
	void allocate_file()
	{
	}
	bool can_overwrite() const
	{
		return current_rec.overwrite == oaOverwrite || current_rec.overwrite == oaOverwriteCase || written_files.contains(file_path);
	}
	void set_error()
	{
		error_state = true;
		mark_as_skipped(*archive, skipped_indices.get(), current_rec.file_id);
	}
	void close_file()
	{
		if (!file.is_open())
			return;
		// The error is already reported
		if (current_rec.failed)
			set_error();
		if (!error_state)
		{
			RETRY_OR_IGNORE_BEGIN
				file.commit(can_overwrite(), archive->get_mode(current_rec.file_id), archive->get_atime(current_rec.file_id), archive->get_mtime(current_rec.file_id));
				written_files.insert(file_path);
			RETRY_OR_IGNORE_END(*ignore_errors, *error_log, *progress)
			if (error_ignored) set_error();
		}
		file.discard();
	}
#else
		MEMORYSTATUSEX mem_st{ sizeof(mem_st) };
		GlobalMemoryStatusEx(&mem_st);
		auto size = mem_st.ullAvailPhys;
		if (size < c_min_cache_size)
			size = c_min_cache_size;
		if (size > c_max_cache_size)
			size = c_max_cache_size;
		return size;
	}
	// create new file
	void create_file()
	{
		const auto file_path = current_rec.overwrite == oaRename?
			auto_rename(current_rec.file_path) :
			current_rec.file_path;

		if (current_rec.overwrite == oaOverwrite || current_rec.overwrite == oaOverwriteCase || current_rec.overwrite == oaAppend)
			File::set_attr_nt(file_path, FILE_ATTRIBUTE_NORMAL);
		RETRY_OR_IGNORE_BEGIN
			const DWORD access = FILE_WRITE_DATA | FILE_WRITE_ATTRIBUTES;
			const DWORD shares = FILE_SHARE_READ;
			const DWORD attrib = FILE_ATTRIBUTE_TEMPORARY;
			if (current_rec.overwrite == oaAppend)
			{
				file.open(file_path, access, shares, OPEN_EXISTING, attrib);
			}
			else
			{
				bool opened = current_rec.overwrite != oaOverwriteCase && file.open_nt(file_path, access, shares, CREATE_ALWAYS, attrib);
				if (!opened)
				{
					File::delete_file_nt(file_path); // sometimes can help
					file.open(file_path, access, shares, CREATE_ALWAYS, attrib);
				}
			}
		RETRY_OR_IGNORE_END(*ignore_errors, *error_log, *progress)
		if (error_ignored) error_state = true;
		progress->update_cache_file(current_rec.file_path);
	}
	// allocate file
	void allocate_file()
	{
		if (error_state) return;
		if (archive->get_size(current_rec.file_id) == 0) return;
		UInt64 size;
		if (current_rec.overwrite == oaAppend)
			size = file.size();
		else
			size = 0;
		RETRY_OR_IGNORE_BEGIN
			file.set_pos(size + archive->get_size(current_rec.file_id), FILE_BEGIN);
			file.set_end();
			file.set_pos(size, FILE_BEGIN);
		RETRY_OR_IGNORE_END(*ignore_errors, *error_log, *progress)
		if (error_ignored) error_state = true;
	}
#endif
	// write file using 1 MB blocks
	void write_file()
	{
		if (error_state) return;
		const unsigned c_block_size = 1 * 1024 * 1024;
		size_t pos = 0;
		while (pos < current_rec.buffer_size)
		{
			DWORD size;
			if (pos + c_block_size > current_rec.buffer_size)
				size = static_cast<DWORD>(current_rec.buffer_size - pos);
			else
				size = c_block_size;
			size_t size_written = 0;
			RETRY_OR_IGNORE_BEGIN
#ifdef _WIN32
				size_written = file.write(buffer + current_rec.buffer_pos + pos, size);
#else
				file.write(buffer + current_rec.buffer_pos + pos, size);
				size_written = size;
#endif
			RETRY_OR_IGNORE_END(*ignore_errors, *error_log, *progress)
			if (error_ignored)
			{
#ifdef _WIN32
				error_state = true;
#else
				set_error();
#endif
				return;
			}
			pos += size_written;
			progress->update_cache_written(size_written);
		}
	}
#ifdef _WIN32
	void close_file()
	{
		if (file.is_open())
		{
			if (!error_state)
			{
				RETRY_OR_IGNORE_BEGIN
					file.set_end(); // ensure end of file is set correctly
					File::set_attr_nt(current_rec.file_path, archive->get_attr(current_rec.file_id));
					file.set_time_nt(archive->get_ctime(current_rec.file_id), archive->get_atime(current_rec.file_id), archive->get_mtime(current_rec.file_id), archive->get_chtime(current_rec.file_id));
				IGNORE_END(*ignore_errors, *error_log, *progress)
				if (error_ignored) error_state = true;
			}
			file.close();
			if (error_state)
				File::delete_file_nt(current_rec.file_path);
		}
	}
#endif
	void write()
	{
		for (const CacheRecord& rec: cache_records)
		{
			if (continue_file)
			{
				continue_file = false;
				current_rec = rec;
			}
			else
			{
				close_file();
				error_state = false; // reset error flag on each file
				current_rec = rec;
				create_file();
				allocate_file();
			}
			write_file();
		}
		// leave only last file record in cache
		if (!cache_records.empty())
		{
			current_rec = cache_records.back();
			current_rec.buffer_pos = 0;
			current_rec.buffer_size = 0;
			cache_records.assign(1, current_rec);
			continue_file = true; // last file is not written in its entirety (possibly)
		}
		buffer_pos = 0;
		progress->reset_cache_stats();
	}
	void store(const unsigned char* data, size_t size)
	{
		assert(!cache_records.empty());
		assert(size <= buffer_size);
		if (buffer_pos + size > buffer_size)
		{
			write();
		}
		CacheRecord& rec = cache_records.back();
#ifdef _WIN32
		size_t new_size = buffer_pos + size;
		if (new_size > commit_size)
		{
			CHECK_SYS(VirtualAlloc(buffer + commit_size, new_size - commit_size, MEM_COMMIT, PAGE_READWRITE));
			commit_size = new_size;
		}
#endif
		std::memcpy(buffer + buffer_pos, data, size);
		rec.buffer_size += size;
		buffer_pos += size;
		progress->update_cache_stored(size);
	}

#ifndef _WIN32
	std::shared_ptr<ExtractRoot> root;
	std::shared_ptr<std::set<UInt32>> skipped_indices;
	std::set<string> stored_files;
	std::set<string> written_files;
	string file_path;
#endif
	std::shared_ptr<Archive> archive;
	unsigned char* buffer;
	size_t buffer_size;
#ifdef _WIN32
	size_t commit_size{};
#endif
	size_t buffer_pos{};
	std::list<CacheRecord> cache_records;
#ifdef _WIN32
	File file;
#else
	ExtractFile file;
#endif
	CacheRecord current_rec;
	bool continue_file{};
	bool error_state{};
	std::shared_ptr<bool> ignore_errors;
	std::shared_ptr<ErrorLog> error_log;
	std::shared_ptr<ExtractProgress> progress;
};


class CachedFileExtractStream: public ISequentialOutStream, public ComBase
{
public:
	explicit CachedFileExtractStream(const std::shared_ptr<FileWriteCache>& cache):
		cache(cache)
	{
	}

	UNKNOWN_IMPL_BEGIN
		UNKNOWN_IMPL_ITF(ISequentialOutStream)
	UNKNOWN_IMPL_END

	STDMETHODIMP Write(const void* data, UInt32 size, UInt32* processedSize) noexcept override
	{
		COM_ERROR_HANDLER_BEGIN
			if (processedSize)
				*processedSize = 0;
			cache->store_data(static_cast<const unsigned char*>(data), size);
			if (processedSize)
				*processedSize = size;
			return S_OK;
		COM_ERROR_HANDLER_END
	}

private:
	std::shared_ptr<FileWriteCache> cache;
};


class ArchiveExtractor: public IArchiveExtractCallback, public ICryptoGetTextPassword, public ComBase
{
public:
	ArchiveExtractor(
		UInt32 src_dir_index,
		const string_view dst_dir,
		const std::shared_ptr<Archive>& archive,
		const std::shared_ptr<OverwriteAction>& overwrite_action,
		const std::shared_ptr<bool>& ignore_errors,
		const std::shared_ptr<ErrorLog>& error_log,
		const std::shared_ptr<FileWriteCache>& cache,
		const std::shared_ptr<ExtractProgress>& progress,
#ifndef _WIN32
		const std::shared_ptr<ExtractRoot>& root,
#endif
		const std::shared_ptr<std::set<UInt32>>& skipped_indices
	):
#ifndef _WIN32
		root(root),
#endif
		src_dir_index(src_dir_index),
		dst_dir(dst_dir),
		archive(archive),
		overwrite_action(overwrite_action),
		ignore_errors(ignore_errors),
		error_log(error_log),
		cache(cache),
		progress(progress),
		skipped_indices(skipped_indices)
	{
	}

	UNKNOWN_IMPL_BEGIN
		UNKNOWN_IMPL_ITF(IProgress)
		UNKNOWN_IMPL_ITF(IArchiveExtractCallback)
		UNKNOWN_IMPL_ITF(ICryptoGetTextPassword)
	UNKNOWN_IMPL_END

	STDMETHODIMP SetTotal(UInt64 total) noexcept override
	{
		CriticalSectionLock lock(GetSync());
		COM_ERROR_HANDLER_BEGIN
			progress->set_extract_total(total);
			return S_OK;
		COM_ERROR_HANDLER_END
	}
	STDMETHODIMP SetCompleted(const UInt64* completeValue) noexcept override
	{
		CriticalSectionLock lock(GetSync());
		COM_ERROR_HANDLER_BEGIN
			if (completeValue)
				progress->update_extract_completed(*completeValue);
			return S_OK;
		COM_ERROR_HANDLER_END
	}

	STDMETHODIMP GetStream(UInt32 index, ISequentialOutStream** outStream, Int32 askExtractMode) noexcept override
	{
		COM_ERROR_HANDLER_BEGIN
			*outStream = {};
			file_info = archive->file_list[index];
			if (file_info.is_dir)
				return S_OK;

			const auto cmode = static_cast<int>(g_options.correct_name_mode);
			file_path = correct_filename(file_info.name, cmode, file_info.is_altstream);
			UInt32 parent_index = file_info.parent;
			while (parent_index != src_dir_index && parent_index != c_root_index)
			{
				const ArcFileInfo& parent_file_info = archive->file_list[parent_index];
				file_path.insert(0, 1, c_path_sep).insert(0, correct_filename(parent_file_info.name, cmode & ~(0x10 | 0x40), false));
				parent_index = parent_file_info.parent;
			}
			file_path.insert(0, add_trailing_slash(dst_dir));

			if (askExtractMode != NArchive::NExtract::NAskMode::kExtract)
				return S_OK;

#ifndef _WIN32
			// A link can have no data, so there will be no other errors about it
			if (S_ISLNK(archive->get_mode(index)) && archive->get_symlink(index).empty())
				mark_as_skipped(*archive, skipped_indices.get(), index);
			if (S_ISLNK(archive->get_mode(index)) && archive->get_symlink(index).empty())
				return SetOperationResult(NArchive::NExtract::NOperationResult::kUnavailable);
#endif

			FindData dst_file_info;
			OverwriteAction overwrite;
#ifdef _WIN32
			if (File::get_find_data_nt(file_path, dst_file_info))
#else
			// With oaAsk nothing but the files written by us can be replaced
			if (!cache->is_stored(file_path) && root->get_find_data_nt(file_path, dst_file_info))
#endif
			{
				if (*overwrite_action == oaAsk)
				{
					OverwriteFileInfo src_ov_info, dst_ov_info;
					src_ov_info.is_dir = file_info.is_dir;
					src_ov_info.size = archive->get_size(index);
					src_ov_info.mtime = archive->get_mtime(index);
					dst_ov_info.is_dir = dst_file_info.is_dir();
					dst_ov_info.size = dst_file_info.size();
					dst_ov_info.mtime = dst_file_info.ftLastWriteTime;
					ProgressSuspend ps(*progress);
					OverwriteOptions ov_options;
					if (!overwrite_dialog(file_path, src_ov_info, dst_ov_info, odkExtract, ov_options))
						return E_ABORT;
#ifdef _WIN32
					if (g_options.strict_case && ov_options.action == oaOverwrite)
					{
						auto dst_len = std::wcslen(dst_file_info.cFileName);
						if (file_path.size() > dst_len && file_path.substr(file_path.size() - dst_len) != dst_file_info.cFileName)
							ov_options.action = oaOverwriteCase;
					}
#endif
					overwrite = ov_options.action;
					if (ov_options.all)
						*overwrite_action = ov_options.action;
				}
				else
					overwrite = *overwrite_action;
				if (overwrite == oaSkip)
				{
					if (skipped_indices)
					{
						skipped_indices->insert(index);
						for (UInt32 idx = file_info.parent; idx != c_root_index; idx = archive->file_list[idx].parent)
						{
							skipped_indices->insert(idx);
						}
					}
					return S_OK;
				}
			}
			else
				overwrite = oaAsk;

			if (archive->get_anti(index))
			{
#ifdef _WIN32
				if (File::exists(file_path)) File::delete_file(file_path);
#else
				if (root->get_find_data_nt(file_path, dst_file_info)) root->delete_file(file_path);
#endif
				return S_OK;
			}

			progress->update_extract_file(file_path);
#ifndef _WIN32
			if (const auto link_target = archive->get_symlink(index); !link_target.empty())
			{
				cache->store_link(file_path, index, overwrite, link_target);
				return S_OK;
			}
			file_index = index;
#endif
			cache->store_file(file_path, index, overwrite);
			ComObject<ISequentialOutStream> out_stream(new CachedFileExtractStream(cache));
			out_stream.detach(outStream);

			return S_OK;
		COM_ERROR_HANDLER_END
	}
	STDMETHODIMP PrepareOperation(Int32 askExtractMode) noexcept override
	{
		CriticalSectionLock lock(GetSync());
		COM_ERROR_HANDLER_BEGIN
			return S_OK;
		COM_ERROR_HANDLER_END
	}
	STDMETHODIMP SetOperationResult(Int32 resultEOperationResult) noexcept override
	{
		CriticalSectionLock lock(GetSync());
		COM_ERROR_HANDLER_BEGIN
#ifndef _WIN32
			if (resultEOperationResult != NArchive::NExtract::NOperationResult::kOK && resultEOperationResult != NArchive::NExtract::NOperationResult::kDataAfterEnd)
			{
				// Neither leave a damaged file nor delete it from the archive
				if (file_index != c_root_index)
					cache->fail_file();
				mark_as_skipped(*archive, skipped_indices.get(), file_index);
			}
			file_index = c_root_index;
#endif
			RETRY_OR_IGNORE_BEGIN
				bool encrypted = !archive->m_password.empty();
				Error error;
				switch (resultEOperationResult)
				{
				case NArchive::NExtract::NOperationResult::kOK:
				case NArchive::NExtract::NOperationResult::kDataAfterEnd:
					return S_OK;
				case NArchive::NExtract::NOperationResult::kUnsupportedMethod:
					error.messages.emplace_back(Far::get_msg(MSG_ERROR_EXTRACT_UNSUPPORTED_METHOD));
					break;
				case NArchive::NExtract::NOperationResult::kDataError:
					archive->m_password.clear();
					error.messages.emplace_back(Far::get_msg(encrypted? MSG_ERROR_EXTRACT_DATA_ERROR_ENCRYPTED : MSG_ERROR_EXTRACT_DATA_ERROR));
					break;
				case NArchive::NExtract::NOperationResult::kCRCError:
					archive->m_password.clear();
					error.messages.emplace_back(Far::get_msg(encrypted? MSG_ERROR_EXTRACT_CRC_ERROR_ENCRYPTED : MSG_ERROR_EXTRACT_CRC_ERROR));
					break;
				case NArchive::NExtract::NOperationResult::kUnavailable:
					error.messages.emplace_back(Far::get_msg(MSG_ERROR_EXTRACT_UNAVAILABLE_DATA));
					break;
				case NArchive::NExtract::NOperationResult::kUnexpectedEnd:
					error.messages.emplace_back(Far::get_msg(MSG_ERROR_EXTRACT_UNEXPECTED_END_DATA));
					break;
					//case NArchive::NExtract::NOperationResult::kDataAfterEnd:
					//  error.messages.emplace_back(Far::get_msg(MSG_ERROR_EXTRACT_DATA_AFTER_END));
					//  break;
				case NArchive::NExtract::NOperationResult::kIsNotArc:
					error.messages.emplace_back(Far::get_msg(MSG_ERROR_EXTRACT_IS_NOT_ARCHIVE));
					break;
				case NArchive::NExtract::NOperationResult::kHeadersError:
					error.messages.emplace_back(Far::get_msg(MSG_ERROR_EXTRACT_HEADERS_ERROR));
					break;
				case NArchive::NExtract::NOperationResult::kWrongPassword:
					error.messages.emplace_back(Far::get_msg(MSG_ERROR_EXTRACT_WRONG_PASSWORD));
					break;
				default:
					error.messages.emplace_back(Far::get_msg(MSG_ERROR_EXTRACT_UNKNOWN));
					break;
				}
				error.code = E_MESSAGE;
				error.messages.emplace_back(file_path);
				error.messages.emplace_back(archive->arc_path);
				throw error;
			IGNORE_END(*ignore_errors, *error_log, *progress)
		COM_ERROR_HANDLER_END
	}

	STDMETHODIMP CryptoGetTextPassword(BSTR* password) noexcept override
	{
		CriticalSectionLock lock(GetSync());
		COM_ERROR_HANDLER_BEGIN
			if (archive->m_password.empty())
			{
				ProgressSuspend ps(*progress);
				if (!password_dialog(archive->m_password, archive->arc_path))
					FAIL(E_ABORT);
			}
			*password = BStr(archive->m_password).release();
			return S_OK;
		COM_ERROR_HANDLER_END
	}

private:
	string file_path;
	ArcFileInfo file_info;
#ifndef _WIN32
	std::shared_ptr<ExtractRoot> root;
	UInt32 file_index{ c_root_index }; // the file being written
#endif
	UInt32 src_dir_index;
	string dst_dir;
	std::shared_ptr<Archive> archive;
	std::shared_ptr<OverwriteAction> overwrite_action;
	std::shared_ptr<bool> ignore_errors;
	std::shared_ptr<ErrorLog> error_log;
	std::shared_ptr<FileWriteCache> cache;
	std::shared_ptr<ExtractProgress> progress;
	std::shared_ptr<std::set<UInt32>> skipped_indices;
};

void Archive::prepare_dst_dir(const string_view path)
{
	if (!is_root_path(path))
	{
		prepare_dst_dir(extract_file_path(path));
		File::create_dir_nt(path);
	}
}

class PrepareExtract: public ProgressMonitor
{
public:
#ifdef _WIN32
	PrepareExtract(const FileIndexRange& index_range, const string_view parent_dir, Archive& archive, std::list<UInt32>& indices, bool& ignore_errors, ErrorLog& error_log): ProgressMonitor(Far::get_msg(MSG_PROGRESS_CREATE_DIRS), false), archive(archive), indices(indices), ignore_errors(ignore_errors), error_log(error_log)
#else
	PrepareExtract(const FileIndexRange& index_range, const string_view parent_dir, Archive& archive, std::list<UInt32>& indices, bool& ignore_errors, ErrorLog& error_log, ExtractRoot& root, std::set<UInt32>* skipped_indices): ProgressMonitor(Far::get_msg(MSG_PROGRESS_CREATE_DIRS), false), root(root), skipped_indices(skipped_indices), archive(archive), indices(indices), ignore_errors(ignore_errors), error_log(error_log)
#endif
	{
		prepare_extract(index_range, parent_dir);
	}

private:
	void do_update_ui() override
	{
		const unsigned c_width = 60;
		std::wostringstream st;
		st << std::left << std::setw(c_width) << fit_str(*file_path, c_width) << L'\n';
		progress_text = st.str();
	}

	void update_progress(const string& file_path_value)
	{
		CriticalSectionLock lock(GetSync());
		file_path = &file_path_value;
		update_ui();
	}

	void prepare_extract(const FileIndexRange& index_range, const string_view parent_dir)
	{
		const auto cmode = static_cast<int>(g_options.correct_name_mode);

		for (const auto& file_index: std::span(index_range.first, index_range.second))
		{
			const ArcFileInfo& file_info = archive.file_list[file_index];
			if (file_info.is_dir)
			{
				const auto dir_path = add_trailing_slash(parent_dir) + correct_filename(file_info.name, cmode, file_info.is_altstream);
				update_progress(dir_path);

				RETRY_OR_IGNORE_BEGIN
#ifdef _WIN32
					try
					{
						File::create_dir(dir_path);
					}
					catch (const Error& e)
					{
						if (e.code != HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS))
							throw;
					}
#else
					root.create_dir(dir_path);
#endif
				RETRY_OR_IGNORE_END(ignore_errors, error_log, *this)
#ifndef _WIN32
				if (error_ignored)
				{
					// Nothing can be written there, one error is enough
					mark_as_skipped(archive, skipped_indices, file_index);
					continue;
				}
#endif

				FileIndexRange dir_list = archive.get_dir_list(file_index);
				prepare_extract(dir_list, dir_path);
			}
			else
			{
				indices.push_back(file_index);
			}
		}
	}

#ifndef _WIN32
	ExtractRoot& root;
	std::set<UInt32>* skipped_indices;
#endif
	Archive& archive;
	std::list<UInt32>& indices;
	bool& ignore_errors;
	ErrorLog& error_log;
	const string* file_path{};
};


class SetDirAttr: public ProgressMonitor
{
public:
#ifdef _WIN32
	SetDirAttr(const FileIndexRange& index_range, const string_view parent_dir, Archive& archive, bool& ignore_errors, ErrorLog& error_log):
		ProgressMonitor(Far::get_msg(MSG_PROGRESS_SET_ATTR), false),
#else
	SetDirAttr(const FileIndexRange& index_range, const string_view parent_dir, Archive& archive, bool& ignore_errors, ErrorLog& error_log, ExtractRoot& root):
		ProgressMonitor(Far::get_msg(MSG_PROGRESS_SET_ATTR), false),
		root(root),
#endif
		archive(archive),
		ignore_errors(ignore_errors),
		error_log(error_log)
	{
		set_dir_attr(index_range, parent_dir);
	}

private:
	void do_update_ui() override
	{
		const unsigned c_width = 60;
		std::wostringstream st;
		st << std::left << std::setw(c_width) << fit_str(*m_file_path, c_width) << L'\n';
		progress_text = st.str();
	}

	void update_progress(const string& file_path_value)
	{
		CriticalSectionLock lock(GetSync());
		m_file_path = &file_path_value;
		update_ui();
	}

	void set_dir_attr(const FileIndexRange& index_range, const string_view parent_dir)
	{
		const auto cmode = static_cast<int>(g_options.correct_name_mode);

		for (const auto& file_index: std::span(index_range.first, index_range.second))
		{
			const ArcFileInfo& file_info = archive.file_list[file_index];
			const auto file_path = add_trailing_slash(parent_dir) + correct_filename(file_info.name, cmode, file_info.is_altstream);
			update_progress(file_path);
			if (file_info.is_dir)
			{
				FileIndexRange dir_list = archive.get_dir_list(file_index);
				set_dir_attr(dir_list, file_path);
				RETRY_OR_IGNORE_BEGIN
					if (archive.get_anti(file_index))
					{
#ifdef _WIN32
						if (File::exists(file_path)) File::remove_dir(file_path);
#else
						if (FindData data; root.get_find_data_nt(file_path, data)) root.remove_dir(file_path);
#endif
					}
					else
					{
#ifndef _WIN32
						root.set_dir_attr(file_path, archive.get_mode(file_index), archive.get_atime(file_index), archive.get_mtime(file_index));
#else
						File::set_attr(file_path, FILE_ATTRIBUTE_NORMAL);
						File file(file_path, FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS);
						File::set_attr_nt(file_path, archive.get_attr(file_index));
						file.set_time_nt(archive.get_ctime(file_index), archive.get_atime(file_index), archive.get_mtime(file_index), archive.get_mtime(file_index));
#endif
					}
				RETRY_OR_IGNORE_END(ignore_errors, error_log, *this)
			}
		}
	}

#ifndef _WIN32
	ExtractRoot& root;
#endif
	Archive& archive;
	bool& ignore_errors;
	ErrorLog& error_log;
	const string* m_file_path{};
};


void Archive::extract(UInt32 src_dir_index, const std::vector<UInt32>& src_indices, const ExtractOptions& options, std::shared_ptr<ErrorLog> error_log, std::vector<UInt32>* extracted_indices)
{
#ifdef _WIN32
	DisableSleepMode dsm;
#endif

	const auto ignore_errors = std::make_shared<bool>(options.ignore_errors);
	const auto overwrite_action = std::make_shared<OverwriteAction>(options.overwrite);

	prepare_dst_dir(options.dst_dir);

	std::list<UInt32> file_indices;
#ifdef _WIN32
	PrepareExtract(FileIndexRange(src_indices.begin(), src_indices.end()), options.dst_dir, *this, file_indices, *ignore_errors, *error_log);
#else
	const auto root = std::make_shared<ExtractRoot>(options.dst_dir);
	const auto skipped_indices = extracted_indices? std::make_shared<std::set<UInt32>>() : nullptr;
	PrepareExtract(FileIndexRange(src_indices.begin(), src_indices.end()), options.dst_dir, *this, file_indices, *ignore_errors, *error_log, *root, skipped_indices.get());
#endif

	std::vector<UInt32> indices;
	indices.reserve(file_indices.size());
	std::ranges::copy(file_indices, std::back_inserter(indices));
	std::ranges::sort(indices);

	const auto progress = std::make_shared<ExtractProgress>(arc_path);
#ifdef _WIN32
	const auto cache = std::make_shared<FileWriteCache>(shared_from_this(), ignore_errors, error_log, progress);
	const auto skipped_indices = extracted_indices? std::make_shared<std::set<UInt32>>() : nullptr;
	ComObject<IArchiveExtractCallback> extractor(new ArchiveExtractor(src_dir_index, options.dst_dir, shared_from_this(), overwrite_action, ignore_errors, error_log, cache, progress, skipped_indices));
#else
	const auto cache = std::make_shared<FileWriteCache>(shared_from_this(), ignore_errors, error_log, progress, root, skipped_indices);
	ComObject<IArchiveExtractCallback> extractor(new ArchiveExtractor(src_dir_index, options.dst_dir, shared_from_this(), overwrite_action, ignore_errors, error_log, cache, progress, root, skipped_indices));
#endif
	COM_ERROR_CHECK(in_arc->Extract(indices.data(), static_cast<UInt32>(indices.size()), 0, extractor));
	cache->finalize();
	progress->clean();

#ifdef _WIN32
	SetDirAttr(FileIndexRange(src_indices.begin(), src_indices.end()), options.dst_dir, *this, *ignore_errors, *error_log);
#else
	SetDirAttr(FileIndexRange(src_indices.begin(), src_indices.end()), options.dst_dir, *this, *ignore_errors, *error_log, *root);
#endif

	if (extracted_indices)
	{
		auto sorted_src_indices = src_indices;
		std::ranges::sort(sorted_src_indices);
		extracted_indices->clear();
		extracted_indices->reserve(src_indices.size());
		std::ranges::set_difference(sorted_src_indices, *skipped_indices, std::back_inserter(*extracted_indices));
		extracted_indices->shrink_to_fit();
	}
}

void Archive::delete_archive() const
{
	File::delete_file_nt(arc_path);

	for (const auto& volume_name: volume_names)
		File::delete_file_nt(add_trailing_slash(arc_dir()) + volume_name);
}
