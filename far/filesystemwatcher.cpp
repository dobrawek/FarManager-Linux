/*
filesystemwatcher.cpp

class FileSystemWatcher
*/
/*
Copyright © 2012 Far Group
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
#include "filesystemwatcher.hpp"

// Internal:
#include "elevation.hpp"
#include "exception_handler.hpp"
#include "pathmix.hpp"
#ifdef _WIN32
#include "log.hpp"
#endif
#include "notification.hpp"

// Platform:
#include "platform.hpp"
#include "platform.concurrency.hpp"
#include "platform.debug.hpp"
#include "platform.fs.hpp"
#include "platform.imports.hpp"

// Common:
#include "common/scope_exit.hpp"
#include "common/singleton.hpp"
#include "common/string_utils.hpp"

// External:
#ifndef _WIN32
#include "platform.terminal.hpp"

#include <fcntl.h>
#include <poll.h>
#ifdef __APPLE__
#include <sys/event.h>
#include <CoreServices/CoreServices.h>
#include <dispatch/dispatch.h>
#else
#include <sys/inotify.h>
#endif
#include <unistd.h>
#endif

//----------------------------------------------------------------------------

#ifdef _WIN32
class background_watcher: public singleton<background_watcher>
{
	IMPLEMENTS_SINGLETON;

public:
	void add(FileSystemWatcher* Client)
	{
		{
			SCOPED_ACTION(std::scoped_lock)(m_CS);

			m_Clients.emplace_back(Client);

			m_Synchronised.reset();
			m_Update.set();

			if (!m_Thread.joinable() || m_Thread.is_signaled())
			{
				m_Thread = os::thread(&background_watcher::process, this);
			}
		}

		m_Synchronised.wait();
	}

	void remove(const FileSystemWatcher* Client)
	{
		{
			SCOPED_ACTION(std::scoped_lock)(m_CS);

			std::erase(m_Clients, Client);
			m_OutdatedDirectoryHandles.emplace(Client->m_DirectoryHandle.native_handle());

			m_Synchronised.reset();
			m_Update.set();
		}

		// We have to ensure that the client event handle is no longer used by the watcher before letting the client go
		m_Synchronised.wait();
	}

private:
	void process()
	{
		os::debug::set_thread_name(L"FS watcher");

		std::vector Handles{ m_Update.native_handle() };
		HANDLE PendingHandle{};

		for (;;)
		{
			{
				SCOPED_ACTION(std::scoped_lock)(m_CS);

				if (!m_Synchronised.is_signaled())
				{
					SCOPE_EXIT{ m_Synchronised.set(); };

					auto PendingHandleCopy = std::exchange(PendingHandle, {});
					Handles.resize(1);
					std::ranges::transform(m_Clients, std::back_inserter(Handles), [&](FileSystemWatcher* const Client)
					{
						const auto Handle = Client->m_Event.native_handle();
						if (Handle == PendingHandleCopy)
						{
							Client->callback_notify();
						}
						return Handle;
					});

					while (!m_OutdatedDirectoryHandles.empty())
					{
						// "Continue monitoring..." read is issued by this thread, so CancelIo must come from it as well.
						CancelIo(m_OutdatedDirectoryHandles.front());
						m_OutdatedDirectoryHandles.pop();
					}
				}
			}

			const auto Result = os::handle::wait_any(Handles);

			if (Result == 0)
			{
				if (m_Exit)
				{
					LOGDEBUG(L"FS Watcher exit"sv);
					return;
				}

				continue;
			}

			{
				SCOPED_ACTION(std::scoped_lock)(m_CS);

				if (!m_Synchronised.is_signaled())
				{
					PendingHandle = Handles[Result];
					continue;
				}

				m_Clients[Result - 1]->callback_notify();

				for (auto& Client: m_Clients)
				{
					if (Client != m_Clients[Result - 1] && Client->m_Event.is_signaled())
						Client->callback_notify();
				}
			}

			// FS changes can occur at a high rate.
			// We don't care about individual events, so we wait a little here to let them collapse to one event per sec at most:
			(void)m_Update.is_signaled(1s);
		}
	}

	~background_watcher()
	{
		m_Exit = true;
		m_Update.set();
	}

	os::critical_section m_CS;
	os::event m_Update{ os::event::type::automatic, os::event::state::nonsignaled };
	os::event m_Synchronised{ os::event::type::manual, os::event::state::nonsignaled };
	std::vector<FileSystemWatcher*> m_Clients;
	std::atomic_bool m_Exit{};
	std::queue<HANDLE> m_OutdatedDirectoryHandles;
	os::thread m_Thread;
};

static os::handle open(const string_view Directory)
{
	SCOPED_ACTION(elevation::suppress);

	auto DirectoryHandle = os::fs::create_file(
		Directory,
		FILE_LIST_DIRECTORY,
		os::fs::file_share_all,
		{},
		OPEN_EXISTING,
		FILE_FLAG_OVERLAPPED
	);

	if (!DirectoryHandle)
		LOGERROR(L"create_file({}): {}"sv, Directory, os::last_error());

	return DirectoryHandle;
}

FileSystemWatcher::FileSystemWatcher(const string_view EventId, const string_view Directory):
	m_EventId(EventId),
	m_Directory(nt_path(Directory))
{
	m_Overlapped.hEvent = m_Event.native_handle();
	background_watcher::instance().add(this);

	if (open_directory())
		read_async();
}

FileSystemWatcher::~FileSystemWatcher()
{
	if (m_Overlapped.hEvent)
		background_watcher::instance().remove(this);

	{
		SCOPED_ACTION(std::scoped_lock)(m_CS);

		if (!m_DirectoryHandle)
			return;

		LOGDEBUG(L"Stop monitoring {}"sv, m_Directory);

		// CancelIoEx isn't really necessary as we issue CancelIo from the background thread too, but why not.
		if (const auto Handle = m_DirectoryHandle.native_handle(); os::imports.CancelIoEx? os::imports.CancelIoEx(Handle, &m_Overlapped) : CancelIo(Handle))
			(void)get_result();

		m_DirectoryHandle = {};

		switch (const auto Status = static_cast<NTSTATUS>(m_Overlapped.Internal))
		{
		case STATUS_NOTIFY_CLEANUP:
		case STATUS_NOTIFY_ENUM_DIR:
		case STATUS_CANCELLED:
			break;

		case STATUS_PENDING:
			(void)get_result();
			break;

		default:
			LOGDEBUG(L"Overlapped.Internal: {}"sv, os::error_state{ ERROR_SUCCESS, Status });
			break;
		}
	}
}

void FileSystemWatcher::restart_if_needed()
{
	SCOPED_ACTION(std::scoped_lock)(m_CS);

	if (m_DirectoryHandle)
		return;

	LOGINFO(L"Attempting to restart monitoring of {}"sv, m_Directory);

	if (open_directory())
		read_async();
}

bool FileSystemWatcher::open_directory()
{
	m_DirectoryHandle = open(m_Directory);
	return m_DirectoryHandle != nullptr;
}

void FileSystemWatcher::read_async()
{
	LOGDEBUG(L"Start monitoring {} directory"sv, m_Directory);

	if (!ReadDirectoryChangesW(
		m_DirectoryHandle.native_handle(),
		&Buffer,
		sizeof(Buffer),
		FALSE,
		FILE_NOTIFY_CHANGE_FILE_NAME |
		FILE_NOTIFY_CHANGE_DIR_NAME |
		FILE_NOTIFY_CHANGE_ATTRIBUTES |
		FILE_NOTIFY_CHANGE_SIZE |
		FILE_NOTIFY_CHANGE_LAST_WRITE |
		FILE_NOTIFY_CHANGE_LAST_ACCESS |
		FILE_NOTIFY_CHANGE_CREATION |
		FILE_NOTIFY_CHANGE_SECURITY,
		{},
		&m_Overlapped,
		{}
	))
	{
		LOGERROR(L"ReadDirectoryChangesW({}): {}"sv, m_Directory, os::last_error());
		m_DirectoryHandle = {};
	}
}

bool FileSystemWatcher::get_result() const
{
	if (DWORD BytesReturned; GetOverlappedResult(m_DirectoryHandle.native_handle(), &m_Overlapped, &BytesReturned, true))
		return true;

	switch (const auto LastError = os::last_error(); LastError.Win32Error)
	{
	case ERROR_NOTIFY_ENUM_DIR:
		// ReadDirectoryChangesW fails with ERROR_NOTIFY_ENUM_DIR
		// when the system was unable to record all the changes to the directory.
		// In this case, you should compute the changes
		// by enumerating the directory or subtree.

		// We don't care about individual events, so it's basically a success.
		return true;

	case ERROR_NOTIFY_CLEANUP:
	case ERROR_OPERATION_ABORTED:
		return false; // BAU, no need to make noise

	case ERROR_ACCESS_DENIED:
		if (LastError.NtError == STATUS_DELETE_PENDING)
			return false; // BAU, no need to make noise

		[[fallthrough]];

	default:
		// Something exotic, better to report
		LOGWARNING(L"GetOverlappedResult({}): {}"sv, m_Directory, LastError);
		return false;
	}
}

void FileSystemWatcher::callback_notify()
{
	{
		SCOPE_EXIT{ m_Event.reset(); };

		if (!m_DirectoryHandle)
			return;

		if (!get_result())
		{
			LOGWARNING(L"Stop monitoring {}"sv, m_Directory);
			m_DirectoryHandle = {};
			return;
		}
	}

	LOGDEBUG(L"Change event in {}"sv, m_Directory);

	LOGDEBUG(L"Notifying the listener {}"sv, m_EventId);
	message_manager::instance().notify(m_EventId);

	LOGDEBUG(L"Continue monitoring {}"sv, m_Directory);
	read_async();
}

#else

#ifdef __APPLE__
// One stream and directory descriptor per watcher, never one descriptor per file.
// The callback only wakes the worker; it never touches the listener or watcher.
struct FileSystemWatcher::mac_watch
{
	// These outlive the stream, including when worker creation throws.
	os::fs::detail::file_descriptor DirectoryHandle;
	os::handle QueueHandle;
	std::string Path;
	int Descriptor{};
	FSEventStreamRef Stream{};
	dispatch_queue_t Queue{};
	bool Started{};
	std::atomic_bool Invalidated{};

	~mac_watch()
	{
		if (Stream)
		{
			if (Started)
				FSEventStreamStop(Stream);
			FSEventStreamInvalidate(Stream);
			// Drain callbacks before freeing their context or closing the kqueue.
			dispatch_sync_f(Queue, nullptr, [](void*) {});
			FSEventStreamRelease(Stream);
		}
		if (Queue)
			dispatch_release(Queue);
	}

	static void callback(ConstFSEventStreamRef, void* Context, size_t Count, void* Paths,
		const FSEventStreamEventFlags Flags[], const FSEventStreamEventId[]) noexcept
	{
		auto& Watch = *static_cast<mac_watch*>(Context);
		bool Changed = false;
		for (size_t i = 0; i != Count; ++i)
		{
			const auto Flag = Flags[i];
			if (Flag & (kFSEventStreamEventFlagRootChanged | kFSEventStreamEventFlagUnmount))
			{
				Watch.Invalidated = true;
				Changed = true;
			}
			// Lost detail requires a refresh. Do not restart the stream and
			// replay the same event.
			if (Flag & (kFSEventStreamEventFlagUserDropped |
				kFSEventStreamEventFlagKernelDropped | kFSEventStreamEventFlagEventIdsWrapped))
				Changed = true;

			std::string_view Path(static_cast<char**>(Paths)[i]);
			while (Path.size() > 1 && Path.back() == '/')
				Path.remove_suffix(1);
			// A coalesced ancestor can hide a direct-child change, but a
			// coalesced descendant cannot change this panel.
			if ((Flag & kFSEventStreamEventFlagMustScanSubDirs) &&
				(Path == "/" || (Watch.Path.starts_with(Path) &&
				Watch.Path.size() > Path.size() && Watch.Path[Path.size()] == '/')))
				Changed = true;
			if (Path == Watch.Path)
				Changed = true;
			else if (Path.starts_with(Watch.Path))
			{
				Path.remove_prefix(Watch.Path.size());
				if (Watch.Path == "/" || (!Path.empty() && Path.front() == '/'))
				{
					if (Watch.Path != "/")
						Path.remove_prefix(1);
					// FSEvents is recursive; panel refreshes must not be.
					if (!Path.empty() && Path.find('/') == Path.npos)
						Changed = true;
				}
			}
		}
		if (Changed)
		{
			struct kevent Event;
			EV_SET(&Event, 0, EVFILT_USER, 0, NOTE_TRIGGER, 0, nullptr);
			while (kevent(Watch.Descriptor, &Event, 1, nullptr, 0, nullptr) == -1 && errno == EINTR) {}
		}
	}

	bool start(os::fs::detail::file_descriptor Directory, os::handle Handle)
	{
		DirectoryHandle = std::move(Directory);
		QueueHandle = std::move(Handle);
		char Buffer[PATH_MAX];
		if (fcntl(DirectoryHandle.native_handle(), F_GETPATH, Buffer) == -1)
			return false;
		// F_GETPATH resolves symlinks, including /tmp -> /private/tmp.
		Path = Buffer;
		Descriptor = os::terminal::to_descriptor(QueueHandle.native_handle());
		struct kevent Event;
		EV_SET(&Event, 0, EVFILT_USER, EV_ADD | EV_CLEAR, 0, 0, nullptr);
		if (kevent(Descriptor, &Event, 1, nullptr, 0, nullptr) == -1)
			return false;

		const auto Root = CFStringCreateWithFileSystemRepresentation(nullptr, Path.c_str());
		if (!Root)
			return false;
		SCOPE_EXIT{ CFRelease(Root); };
		const void* Roots[] = { Root };
		const auto Paths = CFArrayCreate(nullptr, Roots, 1, &kCFTypeArrayCallBacks);
		if (!Paths)
			return false;
		SCOPE_EXIT{ CFRelease(Paths); };
		Queue = dispatch_queue_create("far.filesystemwatcher", DISPATCH_QUEUE_SERIAL);
		if (!Queue)
			return false;
		FSEventStreamContext Context{ 0, this, nullptr, nullptr, nullptr };
		Stream = FSEventStreamCreate(nullptr, callback, &Context, Paths,
			kFSEventStreamEventIdSinceNow, 0.2,
			kFSEventStreamCreateFlagFileEvents | kFSEventStreamCreateFlagWatchRoot |
			kFSEventStreamCreateFlagNoDefer);
		if (!Stream)
			return false;
		FSEventStreamSetDispatchQueue(Stream, Queue);
		Started = FSEventStreamStart(Stream);
		return Started;
	}
};
#endif

FileSystemWatcher::FileSystemWatcher(const string_view EventId, const string_view Directory):
	m_EventId(EventId),
	m_Directory(Directory)
{
	restart_if_needed();
}

FileSystemWatcher::~FileSystemWatcher()
{
	m_Stop.set();
}

void FileSystemWatcher::restart_if_needed()
{
	SCOPED_ACTION(std::scoped_lock)(m_CS);

	if (m_Active)
		return;

	if (m_Thread.joinable())
		m_Thread.join();

	const auto Path = os::fs::to_native(m_Directory);
#ifdef __APPLE__
	// O_EVTONLY does not prevent unmounting
	os::fs::detail::file_descriptor Directory(open(Path.c_str(), O_EVTONLY | O_DIRECTORY | O_CLOEXEC));
	if (!Directory)
		return;

	auto Descriptor = kqueue();
	if (Descriptor != -1)
		(void)fcntl(Descriptor, F_SETFD, FD_CLOEXEC);
#else
	auto Descriptor = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
#endif
	if (Descriptor == -1)
		return;

	if (Descriptor <= STDERR_FILENO)
	{
		const auto Duplicate = fcntl(Descriptor, F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
		close(Descriptor);
		if (Duplicate == -1)
			return;

		Descriptor = Duplicate;
	}

	os::handle Handle(os::terminal::to_handle(Descriptor));
#ifdef __APPLE__
	// Keep vnode monitoring for prompt create / rename / delete and root invalidation.
	struct kevent Change;
	EV_SET(&Change, Directory.native_handle(), EVFILT_VNODE, EV_ADD | EV_CLEAR, NOTE_WRITE | NOTE_ATTRIB | NOTE_DELETE | NOTE_RENAME | NOTE_REVOKE, 0, nullptr);
	if (kevent(Descriptor, &Change, 1, nullptr, 0, nullptr) == -1)
		return;
	auto Watch = std::make_unique<mac_watch>();
	if (!Watch->start(std::move(Directory), std::move(Handle)))
		return;
#else
	constexpr auto Mask = IN_ONLYDIR | IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO |
		IN_ATTRIB | IN_MODIFY | IN_CLOSE_WRITE | IN_DELETE_SELF | IN_MOVE_SELF;
	if (inotify_add_watch(Descriptor, Path.c_str(), Mask) == -1)
		return;
#endif

	m_Active = true;
	SCOPE_FAIL{ m_Active = false; };
#ifdef __APPLE__
	// The context owns both descriptors until all callbacks have drained.
	m_Thread = os::thread([this, Watch = std::move(Watch)]() mutable
	{
		process(std::move(Watch));
	});
#else
	m_Thread = os::thread(&FileSystemWatcher::process, this, std::move(Handle));
#endif
}

#ifdef __APPLE__
void FileSystemWatcher::process(std::unique_ptr<mac_watch> Watch)
#else
void FileSystemWatcher::process(os::handle Handle)
#endif
{
#ifdef __APPLE__
	const auto Descriptor = Watch->Descriptor;
#else
	const auto Descriptor = os::terminal::to_descriptor(Handle.native_handle());
#endif
	pollfd Handles[] =
	{
		{ os::terminal::to_descriptor(m_Stop.native_handle()), POLLIN, 0 },
		{ Descriptor, POLLIN, 0 },
	};

	// Keep draining the queue during the notification interval so a rename or
	// deletion can invalidate the watch immediately, even during a burst.
	using clock = std::chrono::steady_clock;
	auto NextNotification = clock::now();
	bool Pending = false;
#ifndef __APPLE__
	char Buffer[4096];
#endif
	for (;;)
	{
		const auto Timeout = Pending?
			static_cast<int>(std::max(0ms, std::chrono::ceil<std::chrono::milliseconds>(NextNotification - clock::now())).count()) :
			-1;
		const auto Ready = poll(Handles, std::size(Handles), Timeout);
		if (Ready == -1 && errno == EINTR)
			continue;

		if (Handles[0].revents)
			return;

		if (Ready == -1 || (Ready && Handles[1].revents != POLLIN))
			break;

		bool Invalidated = false;
		// Bound each batch so a continuously busy directory cannot starve notifications.
		for (unsigned Batch = 0; Ready && Batch != 16; ++Batch)
		{
			if (m_Stop.is_signaled())
				return;

#ifdef __APPLE__
			struct kevent Event;
			const timespec NoWait{};
			const auto Count = kevent(Descriptor, nullptr, 0, &Event, 1, &NoWait);
			if (Count == -1 && errno == EINTR)
				continue;

			if (!Count)
				break;

			// A moved directory is still watched. Reopen the original path on the next refresh.
			if (Count == -1 || Event.flags & EV_ERROR || Watch->Invalidated ||
				(Event.filter == EVFILT_VNODE && Event.fflags & (NOTE_DELETE | NOTE_RENAME | NOTE_REVOKE)))
			{
				Invalidated = true;
				break;
			}

			Pending = true;
#else
			const auto Size = read(Descriptor, Buffer, sizeof(Buffer));
			if (Size == -1 && errno == EINTR)
				continue;

			if (Size == -1 && errno == EAGAIN)
				break;

			if (Size <= 0)
			{
				Invalidated = true;
				break;
			}

			Pending = true;
			// A moved directory retains its watch. Reopen the original path on the next refresh.
			for (ssize_t Offset = 0; Offset < Size;)
			{
				inotify_event Event;
				std::memcpy(&Event, Buffer + Offset, sizeof(Event));
				if (Event.mask & (IN_IGNORED | IN_DELETE_SELF | IN_MOVE_SELF | IN_UNMOUNT | IN_Q_OVERFLOW))
				{
					Invalidated = true;
					break;
				}
				Offset += sizeof(Event) + Event.len;
			}

			if (Invalidated)
				break;
#endif
		}

		if (Invalidated)
			break;

		if (Pending && clock::now() >= NextNotification)
		{
			if (m_Stop.is_signaled())
				return;

			message_manager::instance().notify(m_EventId);
			Pending = false;
			NextNotification = clock::now() + 1s;
		}
	}

#ifdef __APPLE__
	Watch.reset();
#else
	Handle = {};
#endif
	m_Active = false;
	if (!m_Stop.is_signaled())
		message_manager::instance().notify(m_EventId);
}
#endif

#if defined(ENABLE_TESTS) && !defined(_WIN32)

#include "testing.hpp"

#include <filesystem>

TEST_CASE("filesystemwatcher.posix.create_move_restart_teardown")
{
	string Temp;
	REQUIRE(os::fs::GetTempPath(Temp));
	auto Root = os::fs::to_native(Temp + L"far_watcher_XXXXXX"sv);
	REQUIRE(mkdtemp(Root.data()));
	SCOPE_EXIT
	{
		std::error_code Error;
		std::filesystem::remove_all(Root, Error);
	};

	const auto Directory = Root + "/watched";
	const auto Moved = Root + "/moved";
	REQUIRE(std::filesystem::create_directory(Directory));

	constexpr auto EventId = L"filesystemwatcher.posix.changed"sv;
	auto& Manager = message_manager::instance();
	unsigned Notifications = 0;
	listener Listener(EventId, [&]{ ++Notifications; });

	const auto CreateFile = [&](const char* Name)
	{
		// Read-only close avoids a second, independent IN_CLOSE_WRITE notification.
		const auto Descriptor = open((Directory + '/' + Name).c_str(), O_CREAT | O_EXCL | O_RDONLY | O_CLOEXEC, 0600);
		REQUIRE(Descriptor != -1);
		REQUIRE(close(Descriptor) == 0);
	};

	const auto WaitForChange = [&]
	{
		using clock = std::chrono::steady_clock;
		const auto Deadline = clock::now() + 5s;
		while (!Notifications && clock::now() < Deadline)
		{
			Manager.dispatch();
			if (!Notifications)
				std::this_thread::sleep_for(10ms);
		}
		REQUIRE(Notifications >= 1);
		// Vnode and FSEvents can report the same operation in separate batches.
		const auto QuietDeadline = clock::now() + 1500ms;
		while (clock::now() < QuietDeadline)
		{
			Manager.dispatch();
			std::this_thread::sleep_for(10ms);
		}
		Notifications = 0;
	};

	{
		FileSystemWatcher Watcher(EventId, os::fs::from_native(Directory));
		CreateFile("first");
		WaitForChange();

		std::filesystem::rename(Directory, Moved);
		REQUIRE(std::filesystem::create_directory(Directory));
		WaitForChange();

		Watcher.restart_if_needed();
		CreateFile("second");
		WaitForChange();
	}

	CreateFile("after_teardown");
	Manager.dispatch();
	CHECK(Notifications == 0);
}

#ifdef __APPLE__

#include <sys/stat.h>
#include <sys/xattr.h>

TEST_CASE("filesystemwatcher.macos.existing_file_changes")
{
	char Template[] = "/tmp/far_watcher_content_XXXXXX";
	const auto Root = mkdtemp(Template);
	REQUIRE(Root);
	SCOPE_EXIT
	{
		std::error_code Error;
		std::filesystem::remove_all(Root, Error);
	};
	const auto File = std::string(Root) + "/existing";
	const auto Write = [&](const std::string& Path)
	{
		const auto Descriptor = open(Path.c_str(), O_CREAT | O_WRONLY | O_TRUNC | O_CLOEXEC, 0600);
		REQUIRE(Descriptor != -1);
		SCOPE_EXIT{ close(Descriptor); };
		REQUIRE(write(Descriptor, "data", 4) == 4);
	};
	Write(File);
	const auto Nested = std::string(Root) + "/sub/deep";
	REQUIRE(std::filesystem::create_directories(Nested));
	Write(Nested + "/existing");

	constexpr auto EventId = L"filesystemwatcher.macos.content.changed"sv;
	unsigned Notifications = 0;
	listener Listener(EventId, [&]{ ++Notifications; });
	auto& Manager = message_manager::instance();
	const auto Drain = [&](auto Duration)
	{
		const auto End = std::chrono::steady_clock::now() + Duration;
		while (std::chrono::steady_clock::now() < End)
		{
			Manager.dispatch();
			std::this_thread::sleep_for(10ms);
		}
	};
	const auto ExpectChange = [&]
	{
		const auto End = std::chrono::steady_clock::now() + 5s;
		while (!Notifications && std::chrono::steady_clock::now() < End)
			Drain(10ms);
		REQUIRE(Notifications > 0);
		Drain(1500ms);
		Notifications = 0;
	};
	{
		FileSystemWatcher Watcher(EventId, os::fs::from_native(Root));
		Drain(1500ms);
		Notifications = 0;
		Write(File); // Same name, inode and size: directory vnode cannot detect this.
		ExpectChange();
		REQUIRE(chmod(File.c_str(), 0644) == 0);
		ExpectChange();
		REQUIRE(setxattr(File.c_str(), "user.far-watcher-test", "x", 1, 0, 0) == 0);
		ExpectChange();
		const timespec Times[] = { { 123456789, 0 }, { 123456789, 0 } };
		REQUIRE(utimensat(AT_FDCWD, File.c_str(), Times, 0) == 0);
		ExpectChange();
		for (unsigned i = 0; i != 100; ++i)
			Write(Nested + "/existing");
		Drain(2500ms);
		CHECK(Notifications == 0);
	}
	Write(File);
	Drain(1500ms);
	CHECK(Notifications == 0);
}
#endif

#endif
