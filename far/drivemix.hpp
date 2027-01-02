#ifndef DRIVEMIX_HPP_55D4E32D_1B01_4FDB_879E_E5CB54401677
#define DRIVEMIX_HPP_55D4E32D_1B01_4FDB_879E_E5CB54401677
#pragma once

/*
drivemix.hpp

Misc functions for drive/disk info
*/
/*
Copyright © 1996 Eugene Roshal
Copyright © 2000 Far Group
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
#include "platform.fs.hpp"

// Common:

// External:

//----------------------------------------------------------------------------

#ifdef _WIN32
void UpdateSavedDrives(const std::any& Payload);

os::fs::drives_set allowed_drives_mask();

namespace os
{
	namespace fs
	{
		drives_set get_logical_drives();
	}
}
#else
// There are no drives in POSIX, so these are the directories that the user is likely to start from:
// the root, the home directory, the usual places for other file systems and the mounted file systems themselves.
struct drive_location
{
	string Path;
	// See os::fs::mount
	string Source;
	// DRIVE_*
	unsigned DriveType{};
};

// What the system mounts for itself, e.g. /run or /boot, is returned only if All is true.
// Interfaces of the kernel, e.g. /proc, are never returned.
[[nodiscard]]
std::vector<drive_location> get_drive_locations(bool All);

// Returns the index of the innermost location that contains Path, or 0
[[nodiscard]]
size_t find_drive_location(std::span<drive_location const> Locations, string_view Path);
#endif

#endif // DRIVEMIX_HPP_55D4E32D_1B01_4FDB_879E_E5CB54401677
