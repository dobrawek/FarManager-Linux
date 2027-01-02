#pragma once

#include "sysutils.hpp"

/*
Extraction that cannot leave the destination directory.

Names and links in an archive are not trusted. All the components of a path below the destination are opened
one by one and links are never followed, neither those from the archive nor those that were there before.
The destination itself is chosen by the user and can be a link.
*/
class ExtractRoot: NonCopyable
{
public:
	explicit ExtractRoot(string_view dst_dir);
	~ExtractRoot();

	// All the paths are full, i.e. they begin with dst_dir
	bool get_find_data_nt(string_view path, FindData& data) const;
	// An existing directory is not an error, an existing link to a directory is
	void create_dir(string_view path);
	// Only for the directories created here: the attributes of others belong to the user
	void set_dir_attr(string_view path, unsigned mode, const FILETIME& atime, const FILETIME& mtime) const;
	// Fails if the target is outside of the destination
	void create_symlink(string_view path, string_view target, bool overwrite) const;
	void delete_file(string_view path) const;
	void remove_dir(string_view path) const;

private:
	friend class ExtractFile;

	struct Parent;
	Parent open_parent(string_view path) const;

	string prefix;
	int root_fd;
	std::set<string> created_dirs;
};

// The file appears under its name only when it is complete. Until then an existing one stays intact.
class ExtractFile: NonCopyable
{
public:
	~ExtractFile();

	bool is_open() const { return fd != -1; }
	void create(const ExtractRoot& root, string_view file_path);
	void append(const ExtractRoot& root, string_view file_path);
	void write(const void* data, size_t size) const;
	// Can be repeated after an error
	void commit(bool overwrite, unsigned mode, const FILETIME& atime, const FILETIME& mtime);
	void discard() noexcept;

private:
	void close() noexcept;

	string path;
	int dir_fd{ -1 };
	int fd{ -1 };
	std::string name;
	std::string temp_name; // empty if appending
	uint64_t original_size{};
};
