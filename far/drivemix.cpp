/*
drivemix.cpp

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

// BUGBUG
#include "platform.headers.hpp"

// Self:
#include "drivemix.hpp"

// Internal:
#include "config.hpp"
#include "notification.hpp"
#include "global.hpp"
#ifndef _WIN32
#include "pathmix.hpp"
#endif

// Platform:
#include "platform.fs.hpp"
#ifndef _WIN32
#include "platform.env.hpp"
#endif

// Common:
#ifndef _WIN32
#include "common/algorithm.hpp"
#include "common/function_ref.hpp"
#endif

// External:

//----------------------------------------------------------------------------

#ifdef _WIN32
static std::optional<os::fs::drives_set> SavedLogicalDrives;

void UpdateSavedDrives(const std::any& Payload)
{
	if (!SavedLogicalDrives)
		return;

	const auto& Message = std::any_cast<const update_devices_message&>(Payload);
	if (Message.Media)
		return;

	flags::change(*SavedLogicalDrives, Message.Drives, Message.Arrival);
}

os::fs::drives_set allowed_drives_mask()
{
	return Global->Opt->Policies.ShowHiddenDrives?
		os::fs::drives_set{}.set() :
		os::fs::allowed_drives_mask();
}

os::fs::drives_set os::fs::get_logical_drives()
{
	if (!SavedLogicalDrives || !(Global && Global->Opt && Global->Opt->RememberLogicalDrives))
	{
		SavedLogicalDrives = GetLogicalDrives();
	}

	return *SavedLogicalDrives;
}
#else
// There is nothing in them that could be interesting in a file manager
static bool is_kernel_interface(string_view const FileSystem)
{
	return any_of(FileSystem,
#ifdef __APPLE__
		L"devfs"sv,
#endif
		L"autofs"sv, L"binder"sv, L"binfmt_misc"sv, L"bpf"sv, L"cgroup"sv, L"cgroup2"sv, L"configfs"sv, L"cpuset"sv, L"debugfs"sv,
		L"devpts"sv, L"devtmpfs"sv, L"efivarfs"sv, L"fuse.gvfsd-fuse"sv, L"fuse.lxcfs"sv, L"fuse.portal"sv, L"fusectl"sv,
		L"hugetlbfs"sv, L"mqueue"sv, L"nfsd"sv, L"nsfs"sv, L"proc"sv, L"pstore"sv, L"resctrl"sv, L"rpc_pipefs"sv,
		L"securityfs"sv, L"selinuxfs"sv, L"smackfs"sv, L"sysfs"sv, L"tracefs"sv);
}

// Real, but most likely it is not what the user has mounted
static bool is_system_location(string_view const Path)
{
	// Removable media
	if (PathStartsWith(Path, L"/run/media"sv))
		return false;

	static constexpr string_view Directories[]
	{
#ifdef __APPLE__
		L"/System"sv, L"/private"sv,
#endif
		L"/boot"sv, L"/dev"sv, L"/etc"sv, L"/proc"sv, L"/run"sv, L"/snap"sv, L"/sys"sv, L"/usr"sv, L"/var"sv,
	};

	return std::ranges::any_of(Directories, [&](string_view const i){ return PathStartsWith(Path, i); });
}

static std::vector<drive_location> make_drive_locations(
	std::span<os::fs::mount const> const Mounts,
	string_view const Home,
	bool const All,
	// Returns false if it is not an accessible directory
	function_ref<bool(string_view Path, string& RealPath)> const ResolveDirectory
)
{
	std::vector<drive_location> Result;

	const auto add = [&](string_view const Path, os::fs::mount const* const Mount)
	{
		if (std::ranges::find(Result, Path, &drive_location::Path) != Result.cend())
			return;

		Result.emplace_back(
			string(Path),
			Mount? Mount->Source : L""s,
			Mount? os::fs::drive::get_type(*Mount) : DRIVE_UNKNOWN
		);
	};

	// There is always a root
	add(L"/"sv, os::fs::find_mount(Mounts, L"/"sv));

	for (const auto& i: { DeleteEndSlash(Home),
#ifdef __APPLE__
		L"/Volumes"sv,
#endif
		L"/media"sv, L"/mnt"sv, L"/run/media"sv })
	{
		if (i.empty())
			continue;

		// Same as below: do not touch the network
		if (const auto Mount = os::fs::find_mount(Mounts, i); Mount && os::fs::drive::get_type(*Mount) == DRIVE_REMOTE)
			add(i, Mount);
		else if (string RealPath; ResolveDirectory(i, RealPath))
			add(i, os::fs::find_mount(Mounts, RealPath));
	}

	std::vector<os::fs::mount const*> Other;

	for (const auto& i: Mounts)
	{
		if (is_kernel_interface(i.FileSystem) || (!All && is_system_location(i.Path)))
			continue;

		// Something else is mounted above it
		if (os::fs::find_mount(Mounts, i.Path) != &i)
			continue;

		// Files can be mount points too.
		// Network ones are not checked: if the server is not available, it can take minutes.
		if (string RealPath; os::fs::drive::get_type(i) != DRIVE_REMOTE && !ResolveDirectory(i.Path, RealPath))
			continue;

		Other.emplace_back(&i);
	}

	std::ranges::sort(Other, {}, &os::fs::mount::Path);

	for (const auto& i: Other)
		add(i->Path, i);

	return Result;
}

std::vector<drive_location> get_drive_locations(bool const All)
{
	std::vector<os::fs::mount> Mounts;
	// The well-known directories remain available if mount enumeration fails.
	(void)os::fs::get_mounts(Mounts);

	return make_drive_locations(Mounts, os::env::get_home_directory(), All, [](string_view const Path, string& RealPath)
	{
		return os::fs::is_directory(Path) && os::fs::get_real_path(Path, RealPath);
	});
}

size_t find_drive_location(std::span<drive_location const> const Locations, string_view const Path)
{
	size_t Result = 0, Size = 0;

	for (const auto& i: Locations)
	{
		if (i.Path.size() > Size && PathStartsWith(Path, i.Path))
		{
			Result = &i - Locations.data();
			Size = i.Path.size();
		}
	}

	return Result;
}
#endif

#if defined ENABLE_TESTS && !defined _WIN32

#include "testing.hpp"

static std::vector<string> location_paths(std::span<drive_location const> const Locations)
{
	std::vector<string> Result;
	std::ranges::transform(Locations, std::back_inserter(Result), &drive_location::Path);
	return Result;
}

TEST_CASE("drivemix.posix.locations")
{
	// A typical desktop
	const auto Mounts = os::fs::parse_mounts(
		"24 30 0:22 / /sys rw - sysfs sysfs rw\n"
		"25 30 0:23 / /proc rw - proc proc rw\n"
		"26 30 0:5 / /dev rw - devtmpfs udev rw\n"
		"27 26 0:24 / /dev/pts rw - devpts devpts rw\n"
		"28 30 0:25 / /run rw - tmpfs tmpfs rw\n"
		"30 1 0:1 / / rw - ext4 /dev/root rw\n"
		"31 24 0:6 / /sys/kernel/security rw - securityfs securityfs rw\n"
		"32 26 0:26 / /dev/shm rw - tmpfs tmpfs rw\n"
		"33 30 7:0 / /snap/core/1 ro - squashfs /dev/loop0 ro\n"
		"34 30 0:33 / /boot/efi rw - vfat /dev/sda1 rw\n"
		"35 30 0:34 / /var/lib/docker/overlay2/1/merged rw - overlay overlay rw\n"
		"36 30 0:35 / /home rw - ext4 /dev/sdb1 rw\n"
		"37 30 0:36 / /tmp rw - tmpfs tmpfs rw\n"
		"38 30 11:0 / /media/user/My\\040CD ro - iso9660 /dev/sr0 ro\n"
		"39 30 0:37 / /mnt/server rw - nfs4 server:/export rw\n"
		"40 30 0:38 / /mnt/server\\0402 rw - ext4 /dev/sdc1 rw\n"
		"41 28 0:39 / /run/media/user/USB rw - vfat /dev/sdd1 rw\n"
		"42 28 0:40 / /run/user/1000/gvfs rw - fuse.gvfsd-fuse gvfsd-fuse rw\n"
		"43 30 0:41 / /srv/hidden rw - ext4 /dev/sde1 rw\n"
		"44 30 0:42 / /srv rw - ext4 /dev/sde2 rw\n"
		"45 30 0:1 / /data/file rw - ext4 /dev/root rw\n"
		"46 36 0:43 / /home/user rw - ext4 /dev/sdf1 rw\n"
		"47 30 0:44 / /auto rw - autofs systemd-1 rw\n"
		"48 47 0:45 / /auto rw - ext4 /dev/sdg1 rw\n"sv
	);

	REQUIRE(Mounts.size() == 24);

	std::vector<string> Resolved;
	string LinkTarget;
	const auto Resolve = [&](string_view const Path, string& RealPath)
	{
		Resolved.emplace_back(Path);
		RealPath = Path == L"/link"sv? LinkTarget : string(Path);
		return Path != L"/data/file"sv && Path != L"/missing"sv;
	};

	const auto Locations = make_drive_locations(Mounts, L"/home/user/"sv, false, Resolve);

	REQUIRE(location_paths(Locations) == std::vector<string>
	{
		L"/"s,
		L"/home/user"s,
		L"/media"s,
		L"/mnt"s,
		L"/run/media"s,
		L"/auto"s,
		L"/home"s,
		L"/media/user/My CD"s,
		L"/mnt/server"s,
		L"/mnt/server 2"s,
		L"/run/media/user/USB"s,
		L"/srv"s,
		L"/tmp"s,
	});

	const auto check = [&](string_view const Path, unsigned const Type, string_view const Source)
	{
		const auto Location = std::ranges::find(Locations, Path, &drive_location::Path);
		REQUIRE(Location != Locations.cend());
		REQUIRE(Location->DriveType == Type);
		REQUIRE(Location->Source == Source);
	};

	check(L"/"sv, DRIVE_FIXED, L"/dev/root"sv);
	check(L"/home/user"sv, DRIVE_FIXED, L"/dev/sdf1"sv);
	// Just a directory
	check(L"/media"sv, DRIVE_FIXED, L"/dev/root"sv);
	check(L"/auto"sv, DRIVE_FIXED, L"/dev/sdg1"sv);
	check(L"/media/user/My CD"sv, DRIVE_CDROM, L"/dev/sr0"sv);
	check(L"/mnt/server"sv, DRIVE_REMOTE, L"server:/export"sv);
	check(L"/tmp"sv, DRIVE_RAMDISK, L"tmpfs"sv);

	// Nothing that can hang
	REQUIRE(!std::ranges::contains(Resolved,L"/mnt/server"s));

	// Ctrl+H
	const auto All = location_paths(make_drive_locations(Mounts, L"/home/user"sv, true, Resolve));
	REQUIRE(All.size() == Locations.size() + 5);
	for (const auto& i: { L"/run"s, L"/dev/shm"s, L"/snap/core/1"s, L"/boot/efi"s, L"/var/lib/docker/overlay2/1/merged"s })
		REQUIRE(std::ranges::contains(All, i));

	// The home directory can be anything
	REQUIRE(location_paths(make_drive_locations(Mounts, {}, false, Resolve))[1] == L"/media"sv);
	REQUIRE(location_paths(make_drive_locations(Mounts, L"/missing"sv, false, Resolve))[1] == L"/media"sv);
	REQUIRE(location_paths(make_drive_locations(Mounts, L"/"sv, false, Resolve))[1] == L"/media"sv);

	LinkTarget = L"/mnt/server/user"s;
	const auto Link = make_drive_locations(Mounts, L"/link"sv, false, Resolve);
	REQUIRE(Link[1].Path == L"/link"sv);
	REQUIRE(Link[1].Source == L"server:/export"sv);

	// The well-known directories can be remote too
	{
		const auto Remote = os::fs::parse_mounts("1 0 0:1 / / rw - ext4 /dev/root rw\n2 1 0:2 / /mnt rw - nfs server:/mnt rw\n3 1 0:3 / /home rw - nfs server:/home rw\n"sv);
		Resolved.clear();
		const auto RemoteLocations = make_drive_locations(Remote, L"/home/user"sv, false, Resolve);
		REQUIRE(location_paths(RemoteLocations) == std::vector<string>{ L"/"s, L"/home/user"s, L"/media"s, L"/mnt"s, L"/run/media"s, L"/home"s });
		REQUIRE(RemoteLocations[1].DriveType == DRIVE_REMOTE);
		REQUIRE(RemoteLocations[3].DriveType == DRIVE_REMOTE);
		REQUIRE(Resolved == std::vector<string>{ L"/media"s, L"/run/media"s, L"/"s });
	}

	// No /proc
	const auto NoMounts = make_drive_locations({}, L"/home/user"sv, false, Resolve);
	REQUIRE(location_paths(NoMounts) == std::vector<string>{ L"/"s, L"/home/user"s, L"/media"s, L"/mnt"s, L"/run/media"s });
	REQUIRE(NoMounts[0].DriveType == DRIVE_UNKNOWN);

	static const struct
	{
		string_view Directory, Location;
	}
	Tests[]
	{
		{ L"/"sv,                     L"/"sv },
		{ L"/opt/dir"sv,              L"/"sv },
		{ L"/home"sv,                 L"/home"sv },
		{ L"/home/user"sv,            L"/home/user"sv },
		{ L"/home/user/dir"sv,        L"/home/user"sv },
		{ L"/home/user2"sv,           L"/home"sv },
		{ L"/homes"sv,                L"/"sv },
		{ L"/mnt/server/dir"sv,       L"/mnt/server"sv },
		{ L"/mnt/server 2/dir"sv,     L"/mnt/server 2"sv },
		{ L"/mnt/server 23"sv,        L"/mnt"sv },
		{ L"/media/user/My CD/a"sv,   L"/media/user/My CD"sv },
		{ {},                         L"/"sv },
		{ L"plugin:dir"sv,            L"/"sv },
	};

	for (const auto& i: Tests)
	{
		CAPTURE(&i - Tests);
		REQUIRE(Locations[find_drive_location(Locations, i.Directory)].Path == i.Location);
	}

	REQUIRE(find_drive_location({}, L"/"sv) == 0);
}

TEST_CASE("drivemix.posix.system")
{
	const auto Visible = get_drive_locations(false), All = get_drive_locations(true);
	REQUIRE(!Visible.empty());
	REQUIRE(Visible[0].Path == L"/"sv);

	const auto VisiblePaths = location_paths(Visible), AllPaths = location_paths(All);

	for (const auto& i: VisiblePaths)
		REQUIRE(std::ranges::contains(AllPaths, i));

	REQUIRE(std::set(AllPaths.cbegin(), AllPaths.cend()).size() == AllPaths.size());

	for (const auto& i: All)
	{
		if (i.DriveType == DRIVE_REMOTE)
			continue;

		REQUIRE(os::fs::is_directory(i.Path));
		REQUIRE(os::fs::drive::get_type(i.Path) == i.DriveType);
	}

	for (const auto& i: { L"/proc"s, L"/sys"s, L"/dev"s, L"/dev/pts"s })
		REQUIRE(!std::ranges::contains(AllPaths, i));
}
#endif
