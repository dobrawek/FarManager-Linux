#pragma once

// Metadata used by the POSIX plugins, obtained without following symlinks.
// Keep the field names shared with Linux statx at the call sites.
#ifdef __APPLE__
#include <fcntl.h>
#include <sys/stat.h>

namespace posix
{
struct mac_file_status
{
	mode_t stx_mode;
	off_t stx_size;
	blkcnt_t stx_blocks;
	timespec stx_btime, stx_mtime, stx_atime, stx_ctime;
};

inline int mac_read_status(int Directory, const char* Name, mac_file_status& Result)
{
	struct stat Status;
	if (fstatat(Directory, Name, &Status, AT_SYMLINK_NOFOLLOW))
		return -1;
	Result = { Status.st_mode, Status.st_size, Status.st_blocks,
		Status.st_birthtimespec, Status.st_mtimespec, Status.st_atimespec, Status.st_ctimespec };
	return 0;
}
}
#endif
