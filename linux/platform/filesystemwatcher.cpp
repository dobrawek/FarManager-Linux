#include "filesystemwatcher.hpp"
#include "platform.fs.hpp"

#include <cerrno>
#include <cstring>
#include <utility>
#include <sys/inotify.h>
#include <unistd.h>

FileSystemWatcher::FileSystemWatcher(string_view, const string_view Directory)
{
	try
	{
		m_Directory = os::fs::native_path(Directory);
	}
	catch (const std::filesystem::filesystem_error&)
	{
		// Not representable, so can't be monitored. The empty path is always rejected by start().
		return;
	}
	start();
}

FileSystemWatcher::~FileSystemWatcher()
{
	stop();
}

void FileSystemWatcher::restart_if_needed()
{
	if (m_Handle == -1 && start())
		m_Restarted = true;
}

bool FileSystemWatcher::changed()
{
	auto Result = std::exchange(m_Restarted, false);

	// The limit is to not get stuck here if events arrive faster than we read them.
	// Whatever is left will be picked up by the next call.
	for (int Pass = 0; m_Handle != -1 && Pass < 64; ++Pass)
	{
		alignas(inotify_event) char Buffer[16384];
		const auto Size = read(m_Handle, Buffer, sizeof(Buffer));
		if (Size < 0 && errno == EINTR)
			continue;
		if (Size < 0 && errno == EAGAIN)
			break;

		// Individual events don't matter.
		Result = true;

		if (Size <= 0)
		{
			stop();
			break;
		}

		for (size_t Offset = 0; Offset < static_cast<size_t>(Size);)
		{
			inotify_event Event;
			std::memcpy(&Event, Buffer + Offset, sizeof(Event));
			Offset += sizeof(Event) + Event.len;

			// The lost events could include IN_DELETE_SELF or IN_MOVE_SELF,
			// so the watch might be stale. Reattach to whatever is at the path now.
			if (Event.mask & IN_Q_OVERFLOW)
			{
				stop();
				start();
				return true;
			}

			// The path no longer refers to the watched directory.
			if (Event.mask & (IN_DELETE_SELF | IN_MOVE_SELF | IN_UNMOUNT | IN_IGNORED))
			{
				stop();
				break;
			}
		}
	}

	return Result;
}

bool FileSystemWatcher::start()
{
	m_Handle = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	if (m_Handle == -1)
		return false;

	if (inotify_add_watch(m_Handle, m_Directory.c_str(),
		IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO | IN_MODIFY | IN_ATTRIB |
		IN_DELETE_SELF | IN_MOVE_SELF | IN_ONLYDIR) != -1)
		return true;

	stop();
	return false;
}

void FileSystemWatcher::stop()
{
	if (m_Handle != -1)
		close(std::exchange(m_Handle, -1));
}
