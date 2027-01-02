#ifndef PLATFORM_FS_HPP_1094D8B6_7681_46C8_9C08_C5253376E988
#define PLATFORM_FS_HPP_1094D8B6_7681_46C8_9C08_C5253376E988
#pragma once

/*
platform.fs.hpp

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

// Internal:

// Platform:
#include "platform.hpp"
#include "platform.chrono.hpp"
#include "platform.fwd.hpp"
#include "platform.security.hpp"

// Common:
#include "common/enumerator.hpp"
#include "common/function_ref.hpp"
#include "common/smart_ptr.hpp"

// External:

//----------------------------------------------------------------------------

namespace os::fs
{
	// Everything that is declared here for a platform is implemented for that platform.
	// What is not ported yet is under _WIN32, so that an attempt to use it remains a compilation error.
	//
	// Notes on the POSIX implementation:
	// - The error code is in errno.
	// - Paths use '/'. Relative ones are resolved against get_current_directory(), same as in Windows.
	// - Names are not necessarily valid UTF-8. An invalid byte XX is represented as U+DCXX, which is lossless.

	namespace detail
	{
#ifdef _WIN32
		struct find_handle_closer
		{
			void operator()(HANDLE Handle) const noexcept;
		};

		struct find_file_handle_closer
		{
			void operator()(HANDLE Handle) const noexcept;
		};

		struct find_volume_handle_closer
		{
			void operator()(HANDLE Handle) const noexcept;
		};
#else
		struct directory_closer
		{
			void operator()(DIR* Directory) const noexcept;
		};

		// Owns a raw POSIX descriptor, including 0.
		class file_descriptor
		{
		public:
			NONCOPYABLE(file_descriptor);

			file_descriptor() = default;
			explicit file_descriptor(int Descriptor);
			file_descriptor(file_descriptor&& rhs) noexcept;
			file_descriptor& operator=(file_descriptor&& rhs) noexcept;
			~file_descriptor();

			[[nodiscard]]
			explicit operator bool() const noexcept;

			[[nodiscard]]
			int native_handle() const;

			[[nodiscard]]
			int release() noexcept;

			void close();

		private:
			int m_Descriptor{ -1 };
		};
#endif
	}

	namespace state
	{
		void set_current_directory_syncronisation(bool Value);
	}

#ifdef _WIN32
	using find_handle = os::detail::handle_t<detail::find_handle_closer>;
	using find_file_handle = os::detail::handle_t<detail::find_file_handle_closer>;
	using find_volume_handle = os::detail::handle_t<detail::find_volume_handle_closer>;
#endif

	using drives_set = std::bitset<'Z' - 'A' + 1>;

#ifdef _WIN32
	using security_descriptor = block_ptr<SECURITY_DESCRIPTOR, default_buffer_size>;
#else
	// The name conversion described above.
	// It is also used for everything else that can contain names, e.g. command line arguments and environment variables.

	// Returns an empty string if Str contains something that cannot be a part of a name
	[[nodiscard]]
	std::string to_native(string_view Str);

	[[nodiscard]]
	string from_native(std::string_view Str);

	// A mounted file system. Together they are what the drives are in Windows.
	struct mount
	{
		unsigned Id{};
		unsigned ParentId{};
		// Of the device. Major is 0 if there is no real one behind it.
		unsigned Major{};
		unsigned Minor{};
		// Where it is
		string Path;
		// What it is, e.g. ext4
		string FileSystem;
		// A device, network resource etc. Can be anything, including an empty string.
		string Source;
	};

	// The format of /proc/self/mountinfo. Malformed lines are skipped.
	[[nodiscard]]
	std::vector<mount> parse_mounts(std::string_view Data);

	[[nodiscard]]
	bool get_mounts(std::vector<mount>& Mounts);

	// Returns the mount that the system uses for Path, or nullptr if it is unknown.
	// Path must be absolute, without links and dots. It is not accessed.
	[[nodiscard]]
	const mount* find_mount(std::span<mount const> Mounts, string_view Path);

	// Returns false if it does not exist or not accessible
	[[nodiscard]]
	bool get_real_path(string_view Path, string& RealPath);
#endif

	using attributes = DWORD;

	struct find_data
	{
	public:
		string FileName;
	private:
		string AlternateFileNameData;
	public:
		chrono::time_point CreationTime;
		chrono::time_point LastAccessTime;
		chrono::time_point LastWriteTime;
		chrono::time_point ChangeTime;
		unsigned long long FileSize{};
		mutable unsigned long long AllocationSizeRaw{};
		unsigned long long FileId{};
#ifndef _WIN32
		// FileId is unique only within a file system, and there can be many of them in the same tree
		unsigned long long DeviceId{};
#endif
		attributes Attributes{ INVALID_FILE_ATTRIBUTES };
		DWORD ReparseTag{};

		[[nodiscard]]
		const string& AlternateFileName() const;
		void SetAlternateFileName(string_view Name);
		[[nodiscard]]
		bool HasAlternateFileName() const;
	};

	namespace drive
	{
		[[nodiscard]]
		bool is_standard_letter(wchar_t Letter);

		[[nodiscard]]
		size_t get_number(wchar_t Letter);

		[[nodiscard]]
		wchar_t get_letter(size_t Number);

		[[nodiscard]]
		string get_device_path(wchar_t Letter);

		[[nodiscard]]
		string get_win32nt_device_path(wchar_t Letter);

		[[nodiscard]]
		string get_root_directory(wchar_t Letter);

		[[nodiscard]]
		string get_win32nt_root_directory(wchar_t Letter);

		// Returns DRIVE_*
		unsigned get_type(string_view Path);

#ifndef _WIN32
		// Does not access the file system, so it cannot hang if the server is not available
		[[nodiscard]]
		unsigned get_type(mount const& Mount);
#endif
	}

	class [[nodiscard]] enum_drives: public enumerator<enum_drives, wchar_t>
	{
		IMPLEMENTS_ENUMERATOR(enum_drives);

	public:
		explicit enum_drives(drives_set Drives);

	private:
		[[nodiscard]]
		bool get(bool Reset, wchar_t& Value) const;

		drives_set m_Drives;
		mutable size_t m_CurrentIndex{};
	};

	class [[nodiscard]] enum_files: public enumerator<enum_files, find_data>
	{
		IMPLEMENTS_ENUMERATOR(enum_files);

	public:
		explicit enum_files(string_view Object, bool ScanSymlink = true);

	private:
		[[nodiscard]]
		bool get(bool Reset, find_data& Value) const;

		string m_Object;
#ifdef _WIN32
		bool m_ScanSymlink;
		mutable find_file_handle m_Handle;
#else
		mutable std::unique_ptr<DIR, detail::directory_closer> m_Directory;
#endif
	};

#ifdef _WIN32
	class [[nodiscard]] enum_names: public enumerator<enum_names, string>
	{
		IMPLEMENTS_ENUMERATOR(enum_names);

	public:
		explicit enum_names(string_view Object);

	private:
		[[nodiscard]]
		bool get(bool Reset, string& Value) const;

		string m_Object;
		mutable find_handle m_Handle;
	};

	class [[nodiscard]] enum_streams: public enumerator<enum_streams, WIN32_FIND_STREAM_DATA>
	{
		IMPLEMENTS_ENUMERATOR(enum_streams);

	public:
		explicit enum_streams(string_view Object);

	private:
		[[nodiscard]]
		bool get(bool Reset, WIN32_FIND_STREAM_DATA& Value) const;

		string m_Object;
		mutable find_file_handle m_Handle;
	};

	class [[nodiscard]] enum_volumes: public enumerator<enum_volumes, string>
	{
		IMPLEMENTS_ENUMERATOR(enum_volumes);

	public:
		enum_volumes();

	private:
		[[nodiscard]]
		bool get(bool Reset, string& Value) const;

		string m_Object;
		mutable find_volume_handle m_Handle;
	};

	class [[nodiscard]] enum_devices: public enumerator<enum_devices, string_view>
	{
		IMPLEMENTS_ENUMERATOR(enum_devices);

	public:
		explicit enum_devices(string_view Object);

	private:
		[[nodiscard]]
		bool get(bool Reset, string_view& Value) const;

		UNICODE_STRING m_Object;
		mutable nt_handle m_Handle;
		mutable char_ptr m_Buffer;
		mutable std::optional<size_t> m_Index{};
		mutable ULONG m_Context{};
	};
#endif

	class file
	{
	public:
		NONCOPYABLE(file);
		MOVABLE(file);

		file();

#ifdef _WIN32
		explicit file(handle&& Handle);
#endif

		explicit file(auto&&... Args)
		{
			(void)Open(FWD(Args)...);
		}

		explicit operator bool() const noexcept;
		// TODO: half of these should be free functions

		[[nodiscard]]
		bool Open(string_view Object, DWORD DesiredAccess, DWORD ShareMode, SECURITY_ATTRIBUTES* SecurityAttributes, DWORD CreationDistribution, attributes FlagsAndAttributes = {}, const file* TemplateFile = nullptr, bool ForceElevation = false);
		// TODO: async overloads when needed

		[[nodiscard]]
		bool Read(void* Buffer, size_t NumberOfBytesToRead, size_t& NumberOfBytesRead) const;

		[[nodiscard]]
		bool Write(const void* Buffer, size_t NumberOfBytesToWrite) const;

		[[nodiscard]]
		unsigned long long GetPointer() const;

		bool SetPointer(long long DistanceToMove, unsigned long long* NewFilePointer, DWORD MoveMethod) const;

		bool SetEnd();

		[[nodiscard]]
		bool GetTime(
			chrono::time_point* CreationTime,
			chrono::time_point* LastAccessTime,
			chrono::time_point* LastWriteTime,
			chrono::time_point* ChangeTime
		) const;

		bool SetTime(
			chrono::time_point CreationTime,
			chrono::time_point LastAccessTime,
			chrono::time_point LastWriteTime,
			chrono::time_point ChangeTime
		) const;

		[[nodiscard]]
		bool GetSize(unsigned long long& Size) const;

		bool FlushBuffers() const;

#ifdef _WIN32
		[[nodiscard]]
		bool GetInformation(BY_HANDLE_FILE_INFORMATION& info) const;

		[[nodiscard]]
		bool IoControl(DWORD IoControlCode, void* InBuffer, DWORD InBufferSize, void* OutBuffer, DWORD OutBufferSize, DWORD* BytesReturned = nullptr, OVERLAPPED* Overlapped = nullptr) const;

		[[nodiscard]]
		bool GetStorageDependencyInformation(GET_STORAGE_DEPENDENCY_FLAG Flags, ULONG StorageDependencyInfoSize, PSTORAGE_DEPENDENCY_INFO StorageDependencyInfo, PULONG SizeUsed) const;

		[[nodiscard]]
		bool NtQueryDirectoryFile(void* FileInformation, size_t Length, FILE_INFORMATION_CLASS FileInformationClass, bool ReturnSingleEntry, string_view FileName, bool RestartScan, NTSTATUS* Status = nullptr) const;

		[[nodiscard]]
		bool NtQueryInformationFile(void* FileInformation, size_t Length, FILE_INFORMATION_CLASS FileInformationClass, NTSTATUS* Status = nullptr) const;
#else
		[[nodiscard]]
		bool IsSparse() const;

		// The first range with data at or after Offset. Returns false and sets ENXIO if there are no more.
		[[nodiscard]]
		bool GetAllocatedRange(unsigned long long Offset, unsigned long long& Begin, unsigned long long& End) const;
#endif

		[[nodiscard]]
		bool GetFinalPathName(string& FinalFilePath) const;

		void Close();

		[[nodiscard]]
		bool Eof() const;

		[[nodiscard]]
		const string& GetName() const;

#ifdef _WIN32
		[[nodiscard]]
		const handle& get() const;
#endif

	private:
#ifdef _WIN32
		void SyncPointer() const;

		handle m_Handle;
#else
		// Nothing can be read, written or truncated if it fails
		[[nodiscard]]
		bool SyncPointer() const;

		detail::file_descriptor m_Handle;
		// The result of SetPointer is often ignored. If it fails, the position is not what the caller thinks it is,
		// so all the operations that depend on it fail with this error until the next successful absolute SetPointer.
		mutable int m_PointerError{};
		bool m_AppendOnly{};
#endif
		mutable unsigned long long m_Pointer;
		mutable bool m_NeedSyncPointer;
		string m_Name;
		DWORD m_ShareMode;
	};

	class file_walker: public file
	{
	public:
		file_walker();
		~file_walker();

		[[nodiscard]]
		bool InitWalk(size_t BlockSize);

		[[nodiscard]]
		bool Step();

		[[nodiscard]]
		unsigned long long GetChunkOffset() const;

		[[nodiscard]]
		DWORD GetChunkSize() const;

		[[nodiscard]]
		int GetPercent() const;

	private:
		struct Chunk;
		std::vector<Chunk> m_ChunkList;
		unsigned long long m_FileSize{};
		unsigned long long m_AllocSize{};
		unsigned long long m_ProcessedSize{};
		std::vector<Chunk>::iterator m_CurrentChunk{};
		DWORD m_ChunkSize{};
		bool m_IsSparse{};
	};

	class filebuf final: public std::streambuf
	{
	public:
		NONCOPYABLE(filebuf);

		filebuf(const file& File, std::ios::openmode Mode, size_t BufferSize = 65536);

	protected:
		int_type underflow() override;
		int_type overflow(int_type Ch) override;
		int sync() override;
		pos_type seekoff(off_type Offset, std::ios::seekdir Way, std::ios::openmode Which) override;
		pos_type seekpos(pos_type Pos, std::ios::openmode Which) override;
		int_type pbackfail(int_type Ch) override;

	private:
		void reset_get_area();
		void reset_put_area();
		bool adjust_pos_in_cache(std::streamoff Offset);
		unsigned long long set_pointer(unsigned long long Value, int Way);

		const file& m_File;
		std::ios::openmode m_Mode;
		std::vector<char> m_Buffer;
	};

	class file_status
	{
	public:
		file_status();
		explicit file_status(string_view Object);

		[[nodiscard]]
		bool check(DWORD Data) const;

	private:
		DWORD m_Data;
	};

	[[nodiscard]]
	bool exists(file_status Status);

	[[nodiscard]]
	bool exists(string_view Object);

	[[nodiscard]]
	bool is_file(file_status Status);

	[[nodiscard]]
	bool is_file(string_view Object);

	[[nodiscard]]
	bool is_file(find_data const& Data);

	[[nodiscard]]
	bool is_file(attributes Attributes);

	[[nodiscard]]
	bool is_directory(file_status Status);

	[[nodiscard]]
	bool is_directory(string_view Object);

	[[nodiscard]]
	bool is_directory(find_data const& Data);

	[[nodiscard]]
	bool is_directory(attributes Attributes);

	[[nodiscard]]
	bool is_not_empty_directory(string_view Object);

#ifdef _WIN32
	bool is_file_name_too_long(string_view LongName);
	bool is_directory_name_too_long(string_view LongName);

	bool shorten(string_view Name, string& ShortName, function_ref<bool(string_view)> IsTooLong);

	[[nodiscard]]
	bool resolve_kernel_link(string_view DevicePath, string& TargetDevicePath);
#endif

	class current_directory_guard
	{
	public:
		NONCOPYABLE(current_directory_guard);

		explicit current_directory_guard(string_view Directory);
		~current_directory_guard();

	private:
		string m_Directory;
		bool m_Active;
	};

	class process_current_directory_guard
	{
	public:
		NONCOPYABLE(process_current_directory_guard);

		explicit process_current_directory_guard(string_view Directory);
		~process_current_directory_guard();

	private:
		string m_Directory;
		bool m_Active;
	};


	constexpr DWORD
		// Usually there is no reason to forbid external deletion while reading
		file_share_read = FILE_SHARE_READ | FILE_SHARE_DELETE,
		file_share_all = file_share_read | FILE_SHARE_WRITE;

#ifdef _WIN32
	namespace low
	{
		[[nodiscard]]
		HANDLE create_file(const wchar_t* FileName, DWORD DesiredAccess, DWORD ShareMode, SECURITY_ATTRIBUTES* SecurityAttributes, DWORD CreationDistribution, DWORD FlagsAndAttributes, HANDLE TemplateFile);

		[[nodiscard]]
		bool create_directory(const wchar_t* TemplateDirectory, const wchar_t* NewDirectory, SECURITY_ATTRIBUTES* SecurityAttributes);

		[[nodiscard]]
		bool remove_directory(const wchar_t* PathName);

		[[nodiscard]]
		bool delete_file(const wchar_t* FileName);

		[[nodiscard]]
		attributes get_file_attributes(const wchar_t* FileName);

		[[nodiscard]]
		bool set_file_attributes(const wchar_t* FileName, attributes Attributes);

		[[nodiscard]]
		bool create_hard_link(const wchar_t* FileName, const wchar_t* ExistingFileName, SECURITY_ATTRIBUTES* SecurityAttributes);

		[[nodiscard]]
		bool copy_file(const wchar_t* ExistingFileName, const wchar_t* NewFileName, progress_routine ProgressRoutine, void* Data, DWORD CopyFlags);

		[[nodiscard]]
		bool move_file(const wchar_t* ExistingFileName, const wchar_t* NewFileName, DWORD Flags);

		[[nodiscard]]
		bool replace_file(const wchar_t* ReplacedFileName, const wchar_t* ReplacementFileName, const wchar_t* BackupFileName, DWORD ReplaceFlags);

		[[nodiscard]]
		bool detach_virtual_disk(const wchar_t* Object, VIRTUAL_STORAGE_TYPE& VirtualStorageType);

		[[nodiscard]]
		bool get_disk_free_space(const wchar_t* DirectoryName, unsigned long long* FreeBytesAvailableToCaller, unsigned long long* TotalNumberOfBytes, unsigned long long* TotalNumberOfFreeBytes);

		[[nodiscard]]
		bool set_file_encryption(const wchar_t* FileName, bool Encrypt);

		[[nodiscard]]
		bool move_to_recycle_bin(string_view Object);

		[[nodiscard]]
		bool set_volume_label(const wchar_t* Object, const wchar_t* Label);
	}
#endif

	[[nodiscard]]
	bool GetProcessRealCurrentDirectory(string& Directory);

	bool SetProcessRealCurrentDirectory(string_view Directory);

	void InitCurrentDirectory();

	[[nodiscard]]
	const string& get_current_directory();

	bool set_current_directory(string_view PathName, bool Validate = true);

	[[nodiscard]]
	bool create_directory(string_view PathName, SECURITY_ATTRIBUTES* SecurityAttributes = nullptr);

	[[nodiscard]]
	bool create_directory(string_view TemplateDirectory, string_view NewDirectory, SECURITY_ATTRIBUTES* SecurityAttributes = nullptr);

	[[nodiscard]]
	bool remove_directory(string_view DirName);

	// On POSIX, ShareMode has no effect. Templates, elevation and unsupported
	// access or attribute flags fail with ENOTSUP, as in file::Open.
	[[nodiscard]]
	handle create_file(string_view Object, DWORD DesiredAccess, DWORD ShareMode, SECURITY_ATTRIBUTES* SecurityAttributes, DWORD CreationDistribution, DWORD FlagsAndAttributes = 0, HANDLE TemplateFile = nullptr, bool ForceElevation = false);

	[[nodiscard]]
	bool delete_file(string_view FileName);

	using progress_routine = function_ref<DWORD(
		uint64_t TotalFileSize,
		uint64_t TotalBytesTransferred,
		uint64_t StreamSize,
		uint64_t StreamBytesTransferred,
		DWORD StreamNumber,
		DWORD CallbackReason
	)>;

	[[nodiscard]]
	bool copy_file(string_view ExistingFileName, string_view NewFileName, progress_routine ProgressRoutine, DWORD CopyFlags);

#ifndef _WIN32
	// Panel operations never follow a destination symlink. The original
	// four-argument overload retains its follow-target semantics.
	enum class copy_disposition { follow_target, create, replace, append };
	[[nodiscard]]
	bool copy_file(string_view ExistingFileName, string_view NewFileName, progress_routine ProgressRoutine, copy_disposition Disposition);
#endif

	[[nodiscard]]
	bool move_file(string_view ExistingFileName, string_view NewFileName, DWORD Flags = 0);

#ifdef _WIN32
	[[nodiscard]]
	bool replace_file(string_view ReplacedFileName, string_view ReplacementFileName, string_view BackupFileName, DWORD Flags = 0);
#else
	// The owner, permissions and user attributes are preserved, otherwise it fails.
	// Atomic, except when a backup is needed and the file system supports neither exchanging nor hard links.
	// An existing backup is replaced. It cannot be any of the other two files, and the replacement cannot have other hard links.
	// On failure the files are returned to their places. If that fails too, the replacement can contain the old data,
	// so make sure that it is still the same file before deleting it.
	[[nodiscard]]
	bool replace_file(string_view ReplacedFileName, string_view ReplacementFileName, string_view BackupFileName);

	// Whether we are allowed to do that, e.g. only root can create files that belong to others
	[[nodiscard]]
	bool can_replace_file(string_view FileName);

	// Whether the current user is allowed to execute it
	[[nodiscard]]
	bool is_executable(string_view FileName);

	// A pipe or a character device, e.g. a terminal. Opening can block, and whatever is read is gone
	[[nodiscard]]
	bool is_sequential(string_view FileName);

	// Fails with EINVAL if it is something else
	[[nodiscard]]
	bool read_symbolic_link(string_view FileName, string& Target);

	// The unit of allocation
	[[nodiscard]]
	bool get_cluster_size(string_view Path, DWORD& Size);

	// Unlike find_data::DeviceId, usually the same after remounting, but not guaranteed to be unique.
	// 0 if the file system does not have it.
	[[nodiscard]]
	bool get_file_system_id(string_view Path, unsigned long long& Id);

	// System Trash on macOS; freedesktop.org Trash on other POSIX systems.
	// macOS delegates naming and placement to NSFileManager; Put Back is not guaranteed.
	// ENOTSUP if there is no suitable one.
	[[nodiscard]]
	bool move_to_recycle_bin(string_view Object);
#endif

	[[nodiscard]]
	attributes get_file_attributes(string_view FileName);

	[[nodiscard]]
	bool set_file_attributes(string_view FileName, attributes Attributes);

#ifdef _WIN32
	[[nodiscard]]
	bool GetLongPathName(string_view ShortPath, string& LongPath);

	[[nodiscard]]
	bool GetShortPathName(string_view LongPath, string& ShortPath);
#endif

	// In POSIX RootPathName can be any existing path, serial numbers are not supported
	[[nodiscard]]
	bool GetVolumeInformation(string_view RootPathName, string *VolumeName, DWORD* VolumeSerialNumber, DWORD* MaximumComponentLength, DWORD* FileSystemFlags, string* FileSystemName);

#ifdef _WIN32
	[[nodiscard]]
	bool GetVolumeNameForVolumeMountPoint(string_view VolumeMountPoint, string& VolumeName);

	[[nodiscard]]
	bool GetVolumePathNamesForVolumeName(const string& VolumeName, string& VolumePathNames);

	[[nodiscard]]
	bool QueryDosDevice(string_view DeviceName, string& Path);

	[[nodiscard]]
	bool SearchPath(const wchar_t* Path, string_view FileName, const wchar_t* Extension, string& strDest);

#endif

	[[nodiscard]]
	bool GetTempPath(string& strBuffer);

#ifdef _WIN32
	[[nodiscard]]
	bool get_module_file_name(HANDLE hProcess, HMODULE hModule, string& strFileName);
#endif

	[[nodiscard]]
	string get_current_process_file_name();

#ifdef _WIN32
	[[nodiscard]]
	security::descriptor get_file_security(string_view Object, SECURITY_INFORMATION RequestedInformation);
#endif

	// In POSIX Computer must be empty
	[[nodiscard]]
	bool get_file_owner(string_view Object, string const& Computer, string& Owner);

	[[nodiscard]]
	bool set_file_owner(string_view Object, string const& Computer, string const& Owner);

#ifdef _WIN32
	[[nodiscard]]
	bool set_file_security(string_view Object, SECURITY_INFORMATION RequestedInformation, const security::descriptor& SecurityDescriptor);

	[[nodiscard]]
	bool reset_file_security(string_view Object);

	[[nodiscard]]
	bool move_to_recycle_bin(string_view Object);

	[[nodiscard]]
	bool set_volume_label(string_view Object, string const& Label);
#endif

	[[nodiscard]]
	bool get_disk_size(string_view Path, unsigned long long* UserTotal, unsigned long long* TotalFree, unsigned long long* UserFree);

	[[nodiscard]]
	bool GetFileTimeSimple(string_view FileName, chrono::time_point* CreationTime, chrono::time_point* LastAccessTime, chrono::time_point* LastWriteTime, chrono::time_point* ChangeTime);

	[[nodiscard]]
	bool get_find_data(string_view FileName, find_data& FindData, bool ScanSymLink = true);

#ifdef _WIN32
	[[nodiscard]]
	bool IsDiskInDrive(string_view Root);
#endif

	[[nodiscard]]
	bool create_hard_link(string_view FileName, string_view ExistingFileName, SECURITY_ATTRIBUTES* SecurityAttributes);

	[[nodiscard]]
	bool CreateSymbolicLink(string_view SymlinkFileName, string_view TargetFileName, DWORD Flags);

#ifdef _WIN32
	[[nodiscard]]
	bool set_file_encryption(string_view FileName, bool Encrypt);

	[[nodiscard]]
	bool detach_virtual_disk(string_view Object, VIRTUAL_STORAGE_TYPE& VirtualStorageType);
#endif

	[[nodiscard]]
	bool is_directory_reparse_point(attributes Attributes);

	[[nodiscard]]
	bool is_directory_symbolic_link(const find_data& Data);

	[[nodiscard]]
	bool can_create_file_in(string_view DirectoryName);

#ifdef _WIN32

	[[nodiscard]]
	bool CreateSymbolicLinkInternal(string_view Object, string_view Target, DWORD Flags);

	[[nodiscard]]
	drives_set allowed_drives_mask();
#endif

	bool is_allocation_size_read(find_data const& FindData);
	bool get_allocation_size(string_view FileName, unsigned long long& AllocationSize);

	bool is_valid_path_char(wchar_t Char);

	// For the libraries that work only with FILE*. The mode is always binary, the error code is in errno.
	// Write creates a new file or truncates the existing one.
	[[nodiscard]]
	file_ptr open_stream(string_view FileName, bool Write);
}

#endif // PLATFORM_FS_HPP_1094D8B6_7681_46C8_9C08_C5253376E988
