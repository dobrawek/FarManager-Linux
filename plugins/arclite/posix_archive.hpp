#pragma once

#include "archive.hpp"

// The system libarchive behind the interfaces of 7z.dll
ArcLib get_system_archive_lib();

// The compression of a tar archive with this name: gzip for name.tar.gz and name.tgz, empty for name.tar.
// It is the "filter" property of a new archive.
string get_tar_filter(string_view arc_path);
