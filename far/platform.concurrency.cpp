/*
platform.concurrency.cpp

Threads, mutexes, events, critical sections etc.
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

// BUGBUG
#include "platform.headers.hpp"

// Self:
#include "platform.concurrency.hpp"

// Internal:
#include "exception.hpp"
#include "pathmix.hpp"
#ifdef _WIN32
#include "log.hpp"
#endif

// Platform:
#include "platform.hpp"
#include "platform.imports.hpp"
#ifndef _WIN32
#include "platform.fs.hpp"
#include "platform.terminal.hpp"
#endif

// Common:
#include "common.hpp"
#include "common/string_utils.hpp"

// External:
#include "format.hpp"

#ifdef _WIN32
#include <process.h>
#else
#include <future>
#include <shared_mutex>
#include <condition_variable>

#include <sys/file.h>

#ifdef __APPLE__
#include <sys/event.h>
#endif
#endif

//----------------------------------------------------------------------------

#ifdef __APPLE__
// See platform.cpp
namespace os::detail
{
	void set_event(int Descriptor);
	bool take_event(int Descriptor);
}
#endif

namespace os::concurrency
{
	string detail::make_name(string_view const Namespace, string_view const HashPart, string_view const TextPart)
	{
		auto Str = concat(Namespace, str(hash_range(HashPart)), L'_', TextPart);
		ReplaceBackslashToSlash(Str);
		return Str;
	}

#ifdef _WIN32
	critical_section::critical_section()
	{
		InitializeCriticalSection(&m_Object);
	}

	critical_section::~critical_section()
	{
		DeleteCriticalSection(&m_Object);
	}

	void critical_section::lock()
	{
		EnterCriticalSection(&m_Object);
	}

	void critical_section::unlock()
	{
		LeaveCriticalSection(&m_Object);
	}
#else
	critical_section::critical_section() = default;
	critical_section::~critical_section() = default;

	void critical_section::lock()
	{
		m_Object.lock();
	}

	void critical_section::unlock()
	{
		m_Object.unlock();
	}

	[[noreturn]]
	static void throw_errno(char const* const Function)
	{
		throw std::system_error(errno, std::generic_category(), Function);
	}
#endif

	// In POSIX what is under _WIN32 only is not ported yet. Any attempt to use it is a linker error.

	thread::~thread()
	{
		finalise();
	}

	void thread::finalise()
	{
		if (joinable())
			join();
	}

	thread& thread::operator=(thread&& rhs) noexcept
	{
		finalise();

		handle::operator=(std::move(rhs));
		m_ThreadId = std::exchange(rhs.m_ThreadId, 0);
#ifndef _WIN32
		m_Thread = std::move(rhs.m_Thread);
#endif

		return *this;
	}

	unsigned thread::get_id() const
	{
		return m_ThreadId;
	}

	bool thread::joinable() const
	{
		return *this != nullptr;
	}

	void thread::detach()
	{
		check_joinable();
#ifndef _WIN32
		m_Thread.detach();
#endif
		close();
		m_ThreadId = 0;
	}

	void thread::join()
	{
		check_joinable();
#ifdef _WIN32
		wait();
#else
		m_Thread.join();
#endif
		close();
		m_ThreadId = 0;
	}

	void thread::check_joinable() const
	{
		if (joinable())
			return;

#ifdef _WIN32
		throw far_fatal_exception(L"Thread is not joinable"sv);
#else
		errno = EINVAL;
		throw_errno("Thread is not joinable");
#endif
	}

#ifndef _WIN32
	namespace
	{
		class exit_notifier
		{
		public:
			NONCOPYABLE(exit_notifier);

			explicit exit_notifier(event&& Event):
				m_Event(std::move(Event))
			{
			}

			~exit_notifier()
			{
				m_Event.set();
			}

		private:
			event m_Event;
		};
	}
#endif

	void thread::starter_impl(proc_type Proc, void* Param)
	{
#ifdef _WIN32
		reset(std::bit_cast<HANDLE>(_beginthreadex(nullptr, 0, Proc, Param, 0, &m_ThreadId)));

		if (!*this)
			throw far_fatal_exception(L"Can't create thread"sv);
#else
		event ExitEvent(event::type::manual, event::state::nonsignaled);

		// The same event, but a separate descriptor: the thread can outlive ours and vice versa
		const auto Descriptor = fcntl(terminal::to_descriptor(ExitEvent.native_handle()), F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
		if (Descriptor < 0)
			throw_errno("fcntl");

		handle Handle(terminal::to_handle(Descriptor));

		std::promise<unsigned> IdPromise;
		auto Id = IdPromise.get_future();

		m_Thread = std::thread([Proc, Param, ExitEvent = std::move(ExitEvent), IdPromise = std::move(IdPromise)]() mutable
		{
			// The first thread_local object is destroyed after all the others, so the event means that they are gone too, same as in Windows
			thread_local exit_notifier const Notifier(std::move(ExitEvent));

			IdPromise.set_value(get_current_thread_id());
			Proc(Param);
		});

		// The thread owns Param now, so nothing is allowed to fail from here on
		m_ThreadId = Id.get();
		handle::operator=(std::move(Handle));
#endif
	}


#ifdef _WIN32
	mutex::mutex(string_view const Name):
		handle(CreateMutex(nullptr, false, EmptyToNull(null_terminated(Name))))
	{
	}

	void mutex::lock() const
	{
		wait();
	}

	void mutex::unlock() const
	{
		if (!ReleaseMutex(native_handle()))
			throw far_fatal_exception(L"ReleaseMutex failed"sv);
	}
#else
	namespace detail
	{
		// Threads of this process compete for m_Mutex, and only the winner competes with other processes for the file.
		// The system unlocks the file when the process dies, no matter how.
		// The lock belongs to the open file, so a forked process shares it until exec. It should not use the existing instances.
		class mutex_state
		{
		public:
			NONCOPYABLE(mutex_state);

			// Unnamed
			mutex_state() = default;

			explicit mutex_state(fs::detail::file_descriptor&& File):
				m_File(std::move(File))
			{
			}

			void lock()
			{
				const auto Id = get_current_thread_id();

				// Nobody else can set or reset our id
				if (m_Owner != Id)
				{
					std::unique_lock Lock(m_Mutex);
					lock_file(LOCK_EX);
					Lock.release();
					m_Owner = Id;
				}

				++m_Count;
			}

			void unlock()
			{
				if (m_Owner != get_current_thread_id())
				{
					errno = EPERM;
					throw_errno("mutex::unlock");
				}

				if (m_Count == 1)
				{
					lock_file(LOCK_UN);
					m_Count = 0;
					m_Owner = 0;
					m_Mutex.unlock();
					return;
				}

				--m_Count;
			}

		private:
			void lock_file(int const Operation) const
			{
				if (!m_File)
					return;

				while (flock(m_File.native_handle(), Operation) != 0)
				{
					if (errno != EINTR)
						throw_errno("flock");
				}
			}

			fs::detail::file_descriptor m_File;
			std::mutex m_Mutex;
			std::atomic<unsigned> m_Owner{};
			// Only for the owner
			size_t m_Count{};
		};
	}

	static std::string get_mutex_file_name(string_view const Name)
	{
		const auto NativeName = fs::to_native(Name);
		if (NativeName.empty())
		{
			errno = EINVAL;
			throw_errno("mutex name");
		}

		std::string Result;

		for (const auto Char: NativeName)
		{
			const auto Code = static_cast<unsigned char>(Char);

			if (Char == '/' || Char == '%' || Code < 0x20 || Code == 0x7F)
				Result += { '%', "0123456789ABCDEF"[Code >> 4], "0123456789ABCDEF"[Code & 0xF] };
			else
				Result += Char;
		}

		return Result + ".lock";
	}

	// Not from the environment: it can be different in different processes, and they must find the same files
	struct mutex_roots
	{
		std::string Runtime, Temporary;
	};

	// Only the tests replace it
#ifndef ENABLE_TESTS
	const
#endif
	static mutex_roots MutexRoots{ "/run/user", "/tmp" };

	// Otherwise others could replace the files or hold the locks
	static void check_private(fs::detail::file_descriptor const& Descriptor, mode_t const Type)
	{
		struct stat Status;
		if (fstat(Descriptor.native_handle(), &Status) != 0)
			throw_errno("fstat");

		if ((Status.st_mode & S_IFMT) != Type || Status.st_uid != geteuid() || Status.st_mode & (S_IRWXG | S_IRWXO))
		{
			errno = EPERM;
			throw_errno("mutex: unsafe path");
		}
	}

	static fs::detail::file_descriptor open_mutex_directory()
	{
#ifdef __APPLE__
		// There is no O_PATH. The directories are ours, so they are readable.
		constexpr auto Access = O_RDONLY;
#else
		constexpr auto Access = O_PATH;
#endif
		constexpr auto Flags = Access | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
		const auto User = std::to_string(geteuid());

		const fs::detail::file_descriptor Runtime(open((MutexRoots.Runtime + '/' + User).c_str(), Flags));
		if (Runtime)
			check_private(Runtime, S_IFDIR);
		else if (errno != ENOENT)
			throw_errno("open");

		const auto Parent = Runtime? Runtime.native_handle() : AT_FDCWD;
		const auto Path = Runtime? "far-manager-locks"s : MutexRoots.Temporary + "/far-manager-locks-" + User;

		if (mkdirat(Parent, Path.c_str(), 0700) != 0 && errno != EEXIST)
			throw_errno("mkdirat");

		fs::detail::file_descriptor Directory(openat(Parent, Path.c_str(), Flags));
		if (!Directory)
			throw_errno("openat");

		check_private(Directory, S_IFDIR);
		return Directory;
	}

	// The files are never deleted: someone could have already opened the old one and would lock it, while the others would lock the new one
	static fs::detail::file_descriptor open_mutex_file(string_view const Name)
	{
		const auto FileName = get_mutex_file_name(Name);
		const auto Directory = open_mutex_directory();

		fs::detail::file_descriptor File(openat(Directory.native_handle(), FileName.c_str(), O_RDWR | O_CREAT | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0600));
		if (!File)
			throw_errno("openat");

		check_private(File, S_IFREG);

		// The system periodically deletes old files from /tmp, so it should not look old while we use it
		if (futimens(File.native_handle(), {}) != 0)
			throw_errno("futimens");

		if (File.native_handle() > STDERR_FILENO)
			return File;

		fs::detail::file_descriptor Result(fcntl(File.native_handle(), F_DUPFD_CLOEXEC, STDERR_FILENO + 1));
		if (!Result)
			throw_errno("fcntl");

		return Result;
	}

	static std::shared_ptr<detail::mutex_state> get_mutex_state(string_view const Name)
	{
		if (Name.empty())
			return std::make_shared<detail::mutex_state>();

		static std::mutex Mutex;
		static std::unordered_map<string, std::weak_ptr<detail::mutex_state>> States;

		SCOPED_ACTION(std::scoped_lock)(Mutex);

		std::erase_if(States, [](auto const& i){ return i.second.expired(); });

		if (const auto Iterator = States.find(string(Name)); Iterator != States.cend())
		{
			if (auto State = Iterator->second.lock())
				return State;
		}

		auto State = std::make_shared<detail::mutex_state>(open_mutex_file(Name));
		States.insert_or_assign(string(Name), State);
		return State;
	}

	mutex::mutex(string_view const Name):
		m_State(get_mutex_state(Name))
	{
	}

	detail::mutex_state& mutex::state() const
	{
		if (!m_State)
		{
			// Moved away
			errno = EINVAL;
			throw_errno("mutex");
		}

		return *m_State;
	}

	void mutex::lock() const
	{
		state().lock();
	}

	void mutex::unlock() const
	{
		state().unlock();
	}
#endif

	string_view mutex::get_namespace()
	{
		return L"Far_Manager_Mutex"sv;
	}


	namespace detail
	{
		class i_shared_mutex
		{
		public:
			virtual ~i_shared_mutex() = default;
			virtual void lock() = 0;
			[[nodiscard]]
			virtual bool try_lock() = 0;
			virtual void unlock() = 0;
			virtual void lock_shared() = 0;
			[[nodiscard]]
			virtual bool try_lock_shared() = 0;
			virtual void unlock_shared() = 0;
		};

#ifdef _WIN32
		class shared_mutex_legacy final: public i_shared_mutex
		{
		public:
			NONCOPYABLE(shared_mutex_legacy);

			shared_mutex_legacy() { imports.RtlInitializeResource(&m_Lock); m_Lock.Flags |= RTL_RESOURCE_FLAG_LONG_TERM; }
			~shared_mutex_legacy() override { imports.RtlDeleteResource(&m_Lock); }

			void lock() override { imports.RtlAcquireResourceExclusive(&m_Lock, TRUE); }
			bool try_lock() override { return imports.RtlAcquireResourceExclusive(&m_Lock, FALSE) != FALSE; }
			void unlock() override { imports.RtlReleaseResource(&m_Lock); }
			void lock_shared() override { imports.RtlAcquireResourceShared(&m_Lock, TRUE); }
			bool try_lock_shared() override { return imports.RtlAcquireResourceShared(&m_Lock, FALSE) != FALSE; }
			void unlock_shared() override { imports.RtlReleaseResource(&m_Lock); }

		private:
			RTL_RESOURCE m_Lock{};
		};

		class shared_mutex_srw final: public i_shared_mutex
		{
		public:
			NONCOPYABLE(shared_mutex_srw);

			shared_mutex_srw() = default;

			void lock() override { imports.AcquireSRWLockExclusive(&m_Lock); }
			bool try_lock() override { return imports.TryAcquireSRWLockExclusive(&m_Lock) != FALSE; }
			void unlock() override { imports.ReleaseSRWLockExclusive(&m_Lock); }
			void lock_shared() override { imports.AcquireSRWLockShared(&m_Lock); }
			bool try_lock_shared() override { return imports.TryAcquireSRWLockShared(&m_Lock) != FALSE; }
			void unlock_shared() override { imports.ReleaseSRWLockShared(&m_Lock); }

		private:
			SRWLOCK m_Lock{};
		};
#else
		class shared_mutex_std final: public i_shared_mutex
		{
		public:
			NONCOPYABLE(shared_mutex_std);

			shared_mutex_std() = default;

			void lock() override { m_Lock.lock(); }
			bool try_lock() override { return m_Lock.try_lock(); }
			void unlock() override { m_Lock.unlock(); }
			void lock_shared() override { m_Lock.lock_shared(); }
			bool try_lock_shared() override { return m_Lock.try_lock_shared(); }
			void unlock_shared() override { m_Lock.unlock_shared(); }

		private:
			std::shared_mutex m_Lock;
		};
#endif
	}

	static std::unique_ptr<detail::i_shared_mutex> make_shared_mutex()
	{
#ifdef _WIN32
		// Windows 7 and above
		if (imports.TryAcquireSRWLockExclusive)
			return std::make_unique<detail::shared_mutex_srw>();

		return std::make_unique<detail::shared_mutex_legacy>();
#else
		return std::make_unique<detail::shared_mutex_std>();
#endif
	}


	shared_mutex::shared_mutex():
		m_Impl(make_shared_mutex())
	{
	}

	shared_mutex::~shared_mutex() = default;

	void shared_mutex::lock()            { return m_Impl->lock(); }
	bool shared_mutex::try_lock()        { return m_Impl->try_lock(); }
	void shared_mutex::unlock()          { return m_Impl->unlock(); }
	void shared_mutex::lock_shared()     { return m_Impl->lock_shared(); }
	bool shared_mutex::try_lock_shared() { return m_Impl->try_lock_shared(); }
	void shared_mutex::unlock_shared()   { return m_Impl->unlock_shared(); }


#ifdef _WIN32
	event::event(type const Type, state const InitialState, string_view const Name):
		handle(CreateEvent(nullptr, Type == type::manual, InitialState == state::signaled, EmptyToNull(null_terminated(Name))))
	{
	}
#else
#ifdef __APPLE__
	// There is no eventfd, see os::detail::set_event.
	// Unlike other descriptors, forked processes do not inherit it, and nobody needs it there.
	static int make_event()
	{
		fs::detail::file_descriptor Queue(kqueue());
		if (!Queue)
			throw_errno("kqueue");

		// Not 0, 1 or 2, even if they are free
		if (Queue.native_handle() <= STDERR_FILENO)
		{
			fs::detail::file_descriptor Duplicate(fcntl(Queue.native_handle(), F_DUPFD_CLOEXEC, STDERR_FILENO + 1));
			if (!Duplicate)
				throw_errno("fcntl");

			Queue = std::move(Duplicate);
		}
		else if (fcntl(Queue.native_handle(), F_SETFD, FD_CLOEXEC) < 0)
			throw_errno("fcntl");

		// EV_CLEAR: taking the event from the queue resets it
		struct kevent Change;
		EV_SET(&Change, 0, EVFILT_USER, EV_ADD | EV_CLEAR, 0, 0, nullptr);

		while (::kevent(Queue.native_handle(), &Change, 1, nullptr, 0, nullptr) < 0)
		{
			if (errno != EINTR)
				throw_errno("kevent");
		}

		return Queue.release();
	}
#endif

	static HANDLE create_event(event::type const Type, string_view const Name)
	{
		// Named events are visible to other processes, descriptors are not
		if (!Name.empty())
		{
			errno = ENOTSUP;
			throw_errno("create_event");
		}

#ifdef __APPLE__
		const auto Descriptor = make_event();
#else
		const auto Descriptor = terminal::make_event();
		if (Descriptor < 0)
			throw_errno("eventfd");
#endif

		const auto Handle = terminal::to_handle(Descriptor);
		return Type == event::type::automatic? os::detail::make_automatic(Handle) : Handle;
	}

	event::event(type const Type, state const InitialState, string_view const Name):
		handle(create_event(Type, Name))
	{
		if (InitialState == state::signaled)
			set();
	}
#endif

	string_view event::get_namespace()
	{
		return L"Far_Manager_Event"sv;
	}

	void event::set() const
	{
#ifdef _WIN32
		if (!SetEvent(get()))
			throw far_fatal_exception(L"SetEvent failed"sv);
#elif defined __APPLE__
		os::detail::set_event(terminal::to_descriptor(get()));
#else
		const uint64_t Value = 1;
		while (::write(terminal::to_descriptor(get()), &Value, sizeof(Value)) < 0)
		{
			// An overflow, i.e. it is already set
			if (errno == EAGAIN)
				return;

			if (errno != EINTR)
				throw_errno("write");
		}
#endif
	}

	void event::reset() const
	{
#ifdef _WIN32
		if (!ResetEvent(get()))
			throw far_fatal_exception(L"ResetEvent failed"sv);
#elif defined __APPLE__
		(void)os::detail::take_event(terminal::to_descriptor(get()));
#else
		uint64_t Value;
		while (::read(terminal::to_descriptor(get()), &Value, sizeof(Value)) < 0)
		{
			// It is not set
			if (errno == EAGAIN)
				return;

			if (errno != EINTR)
				throw_errno("read");
		}
#endif
	}

#ifdef _WIN32
	void event::associate(OVERLAPPED& o) const
	{
		o.hEvent = get();
	}

	static void CALLBACK wrapper(void* const Parameter, BOOLEAN)
	{
		const auto& Callable = view_as<std::function<void()>>(Parameter);
		Callable();
	}

	void timer::initialise_impl(std::chrono::milliseconds const DueTime, std::chrono::milliseconds Period)
	{
		if (!CreateTimerQueueTimer(std::out_ptr(m_Timer), {}, &wrapper, &m_Callable, DueTime / 1ms, Period / 1ms, WT_EXECUTEDEFAULT))
			throw far_fatal_exception(L"CreateTimerQueueTimer failed"sv);
	}

	void timer::timer_closer::operator()(HANDLE const Handle) const
	{
		while (!(DeleteTimerQueueTimer({}, Handle, INVALID_HANDLE_VALUE) || GetLastError() == ERROR_IO_PENDING))
			LOGWARNING(L"DeleteTimerQueueTimer(): {}"sv, last_error());
	}
#else
	void timer::initialise_impl(std::chrono::milliseconds const DueTime, std::chrono::milliseconds const Period)
	{
		using clock = std::chrono::steady_clock;
		const auto deadline = [](clock::time_point Start, std::chrono::milliseconds Delay)
		{
			if (Delay <= 0ms)
				return Start;

			return Delay > std::chrono::duration_cast<std::chrono::milliseconds>(clock::time_point::max() - Start)?
				clock::time_point::max() : Start + Delay;
		};

		// Allocate the wait state on the caller's thread, so failure propagates
		// from construction rather than terminating a new worker.
		auto Wake = std::make_unique<std::condition_variable_any>();
		m_Timer = std::jthread([this, Period, deadline, Wake = std::move(Wake), Next = deadline(clock::now(), DueTime)](std::stop_token Stop) mutable
		{
			std::mutex Lock;
			std::unique_lock Guard(Lock);

			while (!Stop.stop_requested())
			{
				Wake->wait_until(Guard, Stop, Next, []{ return false; });
				if (Stop.stop_requested())
					return;

				m_Callable();
				if (Period <= 0ms)
					return;

				// Keep the original cadence, skipping ticks missed by a slow callback.
				const auto Now = clock::now();
				if (Period > std::chrono::duration_cast<std::chrono::milliseconds>(clock::time_point::max() - Next))
				{
					Next = clock::time_point::max();
					continue;
				}

				const auto Tick = std::chrono::duration_cast<clock::duration>(Period);
				const auto Remaining = Tick - (Now - Next) % Tick;
				Next = Remaining > clock::time_point::max() - Now? clock::time_point::max() : Now + Remaining;
			}
		});
	}
#endif
}

#ifdef ENABLE_TESTS

#include "testing.hpp"

#ifndef _WIN32
#include "common/scope_exit.hpp"

#include <filesystem>

#include <sched.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/wait.h>

namespace
{
	// Named mutexes are files, keep them in TMPDIR
	class test_mutex_roots
	{
	public:
		NONCOPYABLE(test_mutex_roots);

		explicit test_mutex_roots(bool const HasRuntime = false)
		{
			string Temp;
			REQUIRE(os::fs::GetTempPath(Temp));
			auto Native = os::fs::to_native(path::join(Temp, L"far_mutex_test_XXXXXX"sv));
			REQUIRE(mkdtemp(Native.data()));
			m_Path = std::filesystem::canonical(Native);

			os::concurrency::MutexRoots = { m_Path / "run", m_Path / "tmp" };
			create_directory(m_Path / "run");
			create_directory(m_Path / "tmp");

			if (HasRuntime)
				REQUIRE(!mkdir(runtime().c_str(), 0700));
		}

		~test_mutex_roots()
		{
			os::concurrency::MutexRoots = m_Roots;

			std::error_code Error;
			std::filesystem::remove_all(m_Path, Error);
		}

		std::filesystem::path runtime() const
		{
			return m_Path / "run" / std::to_string(geteuid());
		}

		std::filesystem::path runtime_locks() const
		{
			return runtime() / "far-manager-locks";
		}

		std::filesystem::path temporary_locks() const
		{
			return m_Path / "tmp" / ("far-manager-locks-" + std::to_string(geteuid()));
		}

	private:
		os::concurrency::mutex_roots m_Roots{ os::concurrency::MutexRoots };
		std::filesystem::path m_Path;
	};

	// Another process that can exchange signals with us. It never outlives the object.
	class test_process
	{
	public:
		NONCOPYABLE(test_process);

		class channel
		{
		public:
			explicit channel(int const Descriptor):
				m_Descriptor(Descriptor)
			{
			}

			bool send() const
			{
				const char Value{};
#ifdef __APPLE__
				constexpr auto Flags = 0; // See SO_NOSIGPIPE below
#else
				constexpr auto Flags = MSG_NOSIGNAL;
#endif
				return ::send(m_Descriptor.native_handle(), &Value, sizeof(Value), Flags) == sizeof(Value);
			}

			// False if the other side is gone
			bool receive() const
			{
				char Value;
				ssize_t Result;
				do
					Result = ::read(m_Descriptor.native_handle(), &Value, sizeof(Value));
				while (Result < 0 && errno == EINTR);
				return Result == sizeof(Value);
			}

			void close()
			{
				m_Descriptor.close();
			}

		private:
			os::fs::detail::file_descriptor m_Descriptor;
		};

		explicit test_process(function_ref<bool(channel const&)> const Callable):
			test_process(make_channels(), Callable)
		{
		}

		~test_process()
		{
			if (m_Id > 0)
				kill();
		}

		channel const& signals() const
		{
			return m_Channel;
		}

		void kill()
		{
			::kill(m_Id, SIGKILL);
			(void)wait();
		}

		// True if Callable has returned true
		bool wait()
		{
			int Status;
			pid_t Result;
			do
				Result = waitpid(m_Id, &Status, 0);
			while (Result < 0 && errno == EINTR);

			m_Id = 0;
			return Result > 0 && WIFEXITED(Status) && !WEXITSTATUS(Status);
		}

	private:
		static std::array<int, 2> make_channels()
		{
			std::array<int, 2> Result;
#ifdef __APPLE__
			REQUIRE(!socketpair(AF_UNIX, SOCK_STREAM, 0, Result.data()));
			for (const auto i: Result)
			{
				const int Value = 1;
				REQUIRE(!setsockopt(i, SOL_SOCKET, SO_NOSIGPIPE, &Value, sizeof(Value)));
				REQUIRE(!fcntl(i, F_SETFD, FD_CLOEXEC));
			}
#else
			REQUIRE(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, Result.data()));
#endif
			return Result;
		}

		test_process(std::array<int, 2> const& Channels, function_ref<bool(channel const&)> const Callable):
			m_Channel(Channels[0])
		{
			channel const ChildChannel(Channels[1]);

			m_Id = fork();
			REQUIRE(m_Id >= 0);

			if (m_Id)
				return;

			auto Result = false;
			try
			{
				m_Channel.close();
				Result = Callable(ChildChannel);
			}
			catch (...)
			{
			}
			_exit(Result? 0 : 1);
		}

		channel m_Channel;
		pid_t m_Id{};
	};
}
#endif

TEST_CASE("platform.concurrency.make_name")
{
	struct s
	{
		static auto get_namespace()
		{
			return L"banana"sv;
		}
	};

	const auto Suffix = L"peel"sv;
	const auto Name = os::make_name<s>(L"random"sv, Suffix);

	REQUIRE(Name.starts_with(s::get_namespace()));
	REQUIRE(Name.ends_with(Suffix));
}

TEMPLATE_TEST_CASE("platform.concurrency.locking", "", os::critical_section, os::mutex, os::shared_mutex)
{
	std::atomic_int Cookie;
	TestType Lock1, Lock2;

	os::event const Event(os::event::type::manual, os::event::state::nonsignaled);
	// The thread can be faster than us
	os::event const Lock1Acquired(os::event::type::manual, os::event::state::nonsignaled);
	os::thread const Thread(
		[&]
		{
			Lock1Acquired.wait();

			SCOPED_ACTION(std::scoped_lock)(Lock2);
			Event.set();

			{
				SCOPED_ACTION(std::scoped_lock)(Lock1);
				REQUIRE(Cookie == 1);
				Cookie = 2;
			}
		}
	);

	{
		SCOPED_ACTION(std::scoped_lock)(Lock1);
		Lock1Acquired.set();
		Event.wait();

		Cookie = 1;
	}

	{
		SCOPED_ACTION(std::scoped_lock)(Lock2);
		REQUIRE(Cookie == 2);
	}
}

TEST_CASE("platform.concurrency.shared_mutex")
{
	os::shared_mutex Mutex;

	const auto try_lock = [&]
	{
		auto Result = false;
		os::thread([&]
		{
			Result = Mutex.try_lock();
			if (Result)
				Mutex.unlock();
		}).join();
		return Result;
	};

	const auto try_lock_shared = [&]
	{
		auto Result = false;
		os::thread([&]
		{
			Result = Mutex.try_lock_shared();
			if (Result)
				Mutex.unlock_shared();
		}).join();
		return Result;
	};

	REQUIRE(try_lock());
	REQUIRE(try_lock_shared());

	Mutex.lock_shared();
	CHECK(!try_lock());
	CHECK(try_lock_shared());
	Mutex.unlock_shared();

	Mutex.lock();
	CHECK(!try_lock());
	CHECK(!try_lock_shared());
	Mutex.unlock();

	REQUIRE(try_lock());
}

TEST_CASE("platform.concurrency.mutex")
{
#ifndef _WIN32
	test_mutex_roots const Roots;
#endif

	// Unique, the tests can be running somewhere else too
	const auto Name = os::make_name<os::mutex>(L"test"sv, str(os::get_current_thread_id()));

	// No REQUIRE while something is waiting for the mutex: it would never be unlocked

	SECTION("recursive")
	{
		const auto Named = GENERATE(false, true);
		CAPTURE(Named);

		os::mutex const First(Named? Name : L""s);
		std::optional<os::mutex> SameName;
		if (Named)
			SameName.emplace(Name);
		const auto& Second = Named? *SameName : First;

		First.lock();
		Second.lock();
		First.lock();

		os::event const Acquired(os::event::type::manual, os::event::state::nonsignaled);
		os::thread Thread([&]
		{
			std::optional<os::mutex> Third;
			if (Named)
				Third.emplace(Name);

			SCOPED_ACTION(std::scoped_lock)(Named? *Third : First);
			Acquired.set();
		});

		CHECK(!Acquired.is_signaled(20ms));
		First.unlock();
		CHECK(!Acquired.is_signaled(20ms));

		// It does not matter which instance is used
		Second.unlock();
		CHECK(!Acquired.is_signaled(20ms));
		Second.unlock();

		Thread.join();
		REQUIRE(Acquired.is_signaled());
		REQUIRE_THROWS_AS(First.unlock(), std::runtime_error);
	}

	SECTION("independent")
	{
		os::mutex const Named(Name), OtherName(Name + L'2'), Unnamed, OtherUnnamed;
		SCOPED_ACTION(std::scoped_lock)(Named);
		SCOPED_ACTION(std::scoped_lock)(Unnamed);

		os::thread([&]
		{
			SCOPED_ACTION(std::scoped_lock)(OtherName);
			SCOPED_ACTION(std::scoped_lock)(OtherUnnamed);
		}).join();
		SUCCEED();
	}

	SECTION("wrong owner")
	{
		os::mutex const Mutex(Name);
		REQUIRE_THROWS_AS(Mutex.unlock(), std::runtime_error);

		SCOPED_ACTION(std::scoped_lock)(Mutex);

		auto Thrown = false;
		os::thread([&]
		{
			try
			{
				Mutex.unlock();
			}
			catch (std::runtime_error const&)
			{
				Thrown = true;
			}
		}).join();

		REQUIRE(Thrown);
	}

	SECTION("move")
	{
		os::mutex First(Name);
		First.lock();

		os::mutex const Second(std::move(First));
		Second.unlock();

		REQUIRE_THROWS_AS(First.lock(), std::runtime_error);
	}
}

#ifndef _WIN32
TEST_CASE("platform.concurrency.mutex.posix")
{
	const auto HasRuntime = GENERATE(false, true);
	CAPTURE(HasRuntime);

	test_mutex_roots const Roots(HasRuntime);
	const auto Name =os::make_name<os::mutex>(L"test"sv, L"name"sv);

	// The processes are always created before the mutexes and threads: an open file would be shared with them

	SECTION("another process")
	{
		test_process Process([&](test_process::channel const& Channel)
		{
			// The environment does not matter
			for (const auto& i: { "HOME", "XDG_STATE_HOME", "XDG_RUNTIME_DIR", "TMPDIR" })
			{
				if (setenv(i, "/another", 1) != 0)
					return false;
			}

			os::mutex const First(Name), Second(Name);
			First.lock();
			Second.lock();

			if (!Channel.send() || !Channel.receive())
				return false;

			First.unlock();

			if (!Channel.send() || !Channel.receive())
				return false;

			Second.unlock();

			// Still alive
			return Channel.receive();
		});

		REQUIRE(Process.signals().receive());

		os::mutex const Mutex(Name);
		os::event const Acquired(os::event::type::manual, os::event::state::nonsignaled);
		os::thread Thread([&]{ SCOPED_ACTION(std::scoped_lock)(Mutex); Acquired.set(); });

		CHECK(!Acquired.is_signaled(50ms));
		CHECK(Process.signals().send());
		CHECK(Process.signals().receive());
		CHECK(!Acquired.is_signaled(50ms));
		CHECK(Process.signals().send());

		Thread.join();
		REQUIRE(Process.signals().send());
		REQUIRE(Process.wait());
	}

	SECTION("killed process")
	{
		test_process Process([&](test_process::channel const& Channel)
		{
			os::mutex const Mutex(Name);
			Mutex.lock();
			Mutex.lock();
			return Channel.send() && Channel.receive();
		});

		REQUIRE(Process.signals().receive());

		os::mutex const Mutex(Name);
		os::event const Acquired(os::event::type::manual, os::event::state::nonsignaled);
		os::thread Thread([&]{ SCOPED_ACTION(std::scoped_lock)(Mutex); Acquired.set(); });

		CHECK(!Acquired.is_signaled(50ms));
		Process.kill();
		Thread.join();

		// And it is usable again
		SCOPED_ACTION(std::scoped_lock)(Mutex);
		REQUIRE(Acquired.is_signaled());
	}

	SECTION("many processes and threads")
	{
		const auto Memory = mmap({}, sizeof(int), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
		REQUIRE(Memory != MAP_FAILED);
		SCOPE_EXIT{ munmap(Memory, sizeof(int)); };

		// Not atomic on purpose
		auto& Counter = *static_cast<int*>(Memory);

		constexpr auto Processes = 4, Threads = 2, Iterations = 200;

		{
			std::list<test_process> Children;
			for (auto i = 0; i != Processes; ++i)
			{
				Children.emplace_back([&](test_process::channel const& Channel)
				{
					if (!Channel.receive())
						return false;

					const auto work = [&]
					{
						for (auto j = 0; j != Iterations; ++j)
						{
							// The file is opened and closed every time too
							os::mutex const Mutex(Name);
							SCOPED_ACTION(std::scoped_lock)(Mutex);

							const auto Value = Counter;
							sched_yield();
							Counter = Value + 1;
						}
					};

					std::vector<os::thread> Workers;
					for (auto j = 0; j != Threads; ++j)
						Workers.emplace_back(work);
					Workers.clear();

					return true;
				});
			}

			for (const auto& i: Children)
				REQUIRE(i.signals().send());

			for (auto& i: Children)
				REQUIRE(i.wait());
		}

		REQUIRE(Counter == Processes * Threads * Iterations);
	}

	SECTION("files")
	{
		using std::filesystem::perms;

		const auto get_permissions = [](std::filesystem::path const& Path)
		{
			return std::filesystem::symlink_status(Path).permissions();
		};

		const auto get_error = [](string_view const MutexName)
		{
			try
			{
				os::mutex const Mutex(MutexName);
				return 0;
			}
			catch (std::system_error const& e)
			{
				return e.code().value();
			}
		};

		const auto Locks = HasRuntime? Roots.runtime_locks() : Roots.temporary_locks();
		const auto File = Locks / "..%2Fa%25%0A\xC4\x85.lock";

		{
			os::mutex const Mutex(L"../a%\n\x105"sv);
			SCOPED_ACTION(std::scoped_lock)(Mutex);
			REQUIRE(is_regular_file(File));
		}

		// Never deleted
		REQUIRE(is_regular_file(File));
		REQUIRE(get_permissions(File) == (perms::owner_read | perms::owner_write));
		REQUIRE(get_permissions(Locks) == perms::owner_all);

		// Unnamed ones are not files
		{
			os::mutex const Mutex;
			SCOPED_ACTION(std::scoped_lock)(Mutex);
		}
		REQUIRE(std::distance(std::filesystem::directory_iterator(Locks), {}) == 1);

		REQUIRE(get_error(string(NAME_MAX, L'a')) == ENAMETOOLONG);
		REQUIRE(get_error(L"a\0b"sv) == EINVAL);

		// Links are not followed
		create_symlink(File, Locks / "link.lock");
		REQUIRE(get_error(L"link"sv) == ELOOP);

		// Not a regular file
		REQUIRE(!mkfifo((Locks / "pipe.lock").c_str(), 0600));
		REQUIRE(get_error(L"pipe"sv) == EPERM);

		const auto check_directory = [&](std::filesystem::path const& Path)
		{
			REQUIRE(get_error(Name) == 0);

			// Others could do something there
			permissions(Path, perms::group_exec, std::filesystem::perm_options::add);
			REQUIRE(get_error(Name) == EPERM);
			permissions(Path, perms::owner_all);
			REQUIRE(get_error(Name) == 0);

			const auto Moved = Path.parent_path() / "moved";
			rename(Path, Moved);
			create_directory_symlink(Moved, Path);
			REQUIRE(get_error(Name) == ENOTDIR);

			remove(Path);
			rename(Moved, Path);
		};

		check_directory(Locks);

		if (HasRuntime)
		{
			check_directory(Roots.runtime());
			// No fallback
			REQUIRE(!exists(Roots.temporary_locks()));
		}
	}
}
#endif

TEST_CASE("platform.concurrency.thread.forwarding")
{
	{
		const auto Magic = 42;
		os::thread Thread(
			[Ptr = std::make_unique<int>(Magic)](auto&& Param)
			{
				REQUIRE(*Ptr * 2 == *Param);
			},
			std::make_unique<int>(Magic * 2)
		);
	}
	SUCCEED();
}

TEST_CASE("platform.concurrency.thread")
{
	os::event const Finish(os::event::type::manual, os::event::state::nonsignaled);

	// No REQUIRE while something is waiting for Finish: it would never be set

	SECTION("empty")
	{
		os::thread Thread;
		REQUIRE(!Thread.joinable());
		REQUIRE(!Thread.get_id());
		// far_fatal_exception in Windows, std::system_error in POSIX
		REQUIRE_THROWS_AS(Thread.join(), std::runtime_error);
		REQUIRE_THROWS_AS(Thread.detach(), std::runtime_error);
	}

	SECTION("id, wait and join")
	{
		std::atomic<unsigned> Id{};
		os::thread Thread([&]{ Id = os::get_current_thread_id(); Finish.wait(); });

		CHECK(Thread.joinable());
		CHECK(Thread.get_id());
		CHECK(Thread.get_id() != os::get_current_thread_id());
		CHECK(!Thread.is_signaled());
		CHECK(!Thread.is_signaled(20ms));

		Finish.set();
		Thread.wait();
		REQUIRE(Thread.is_signaled());
		REQUIRE(Thread.is_signaled());
		REQUIRE(Thread.joinable());
		REQUIRE(Thread.get_id() == Id);

		Thread.join();
		REQUIRE(!Thread.joinable());
		REQUIRE(!Thread.get_id());
	}

	SECTION("auto join")
	{
		std::atomic_bool Done{};
		{
			os::thread const Thread([&]{ (void)Finish.is_signaled(20ms); Done = true; });
		}
		REQUIRE(Done);
	}

	SECTION("move")
	{
		os::thread First([&]{ Finish.wait(); });
		const auto Id = First.get_id();

		os::thread Second(std::move(First));
		CHECK(!First.joinable());
		CHECK(Second.joinable());
		CHECK(Second.get_id() == Id);

		std::atomic_bool Done{};
		os::thread Third([&]{ (void)Finish.is_signaled(20ms); Done = true; });
		// Joins the previous one
		Third = std::move(Second);
		CHECK(Done);
		CHECK(!Second.joinable());
		CHECK(Third.get_id() == Id);
		CHECK(!Third.is_signaled());

		Finish.set();
		Third.join();
	}

	SECTION("detach")
	{
		os::event const Done(os::event::type::manual, os::event::state::nonsignaled);
		os::thread Thread([&]{ Finish.wait(); Done.set(); });

		Thread.detach();
		CHECK(!Thread.joinable());
		CHECK(!Thread.get_id());
		CHECK(!Done.is_signaled());

		Finish.set();
		Done.wait();
	}

	SECTION("wait for several")
	{
		os::thread const
			Slow([&]{ Finish.wait(); }),
			Fast([]{});

		CHECK(os::handle::wait_any(Slow, Fast) == 1);
		CHECK(!os::handle::wait_all(20ms, Slow, Fast));

		Finish.set();
		os::handle::wait_all(Slow, Fast);
		REQUIRE(os::handle::wait_all(0ms, Slow, Fast));
		REQUIRE(os::handle::wait_any(Slow, Fast) == 0);
	}
}

TEST_CASE("platform.concurrency.event")
{
	{
		os::event const Event(os::event::type::manual, os::event::state::nonsignaled);
		REQUIRE(!Event.is_signaled());

		Event.set();
		REQUIRE(Event.is_signaled());

		Event.reset();
		REQUIRE(!Event.is_signaled());
	}

	{
		os::event const Event(os::event::type::automatic, os::event::state::signaled);
		REQUIRE(Event.is_signaled());
		REQUIRE(!Event.is_signaled());

		Event.set();
		REQUIRE(Event.is_signaled());
		REQUIRE(!Event.is_signaled());

		Event.reset();
		REQUIRE(!Event.is_signaled());
	}
}

TEST_CASE("platform.concurrency.timer")
{
#ifdef _WIN32
	size_t Count{};
#else
	std::atomic_size_t Count{};
#endif
	size_t const Max = 3;
	os::event const Event(os::event::type::manual, os::event::state::nonsignaled);

	os::concurrency::timer const Timer({}, 1ms, [&]
	{
		if (Count != Max)
			++Count;
		else
			Event.set();
	});

#ifdef _WIN32
	Event.wait();
#else
	REQUIRE(Event.is_signaled(5s));
#endif
	REQUIRE(Max == Count);
}

#ifndef _WIN32
TEST_CASE("platform.concurrency.timer.posix")
{
	std::atomic_size_t Count{};
	os::event const Fired(os::event::type::manual, os::event::state::nonsignaled);

	SECTION("once")
	{
		const auto Start = std::chrono::steady_clock::now();
		os::concurrency::timer Timer(20ms, {}, [&]
		{
			++Count;
			Fired.set();
		});
		REQUIRE(Fired.is_signaled(5s));
		REQUIRE(std::chrono::steady_clock::now() - Start >= 20ms);
		REQUIRE(Count == 1);
	}

	SECTION("cancel before expiry")
	{
		{
			os::concurrency::timer Timer(1h, 1s, [&]{ ++Count; });
		}
		REQUIRE(Count == 0);
	}

	SECTION("wait for a running callback")
	{
		std::promise<void> Release;
		const auto Gate = Release.get_future().share();
		auto Timer = std::make_unique<os::concurrency::timer>(0ms, 1h, [&]
		{
			Fired.set();
			Gate.wait();
			++Count;
		});
		const auto Started = Fired.is_signaled(5s);
		std::promise<void> Destroying;
		auto Entered = Destroying.get_future();
		std::future<void> Destroy;
		{
			SCOPE_EXIT{ Release.set_value(); };
			Destroy = std::async(std::launch::async, [&]
			{
				Destroying.set_value();
				Timer.reset();
			});
			Entered.wait();
			REQUIRE(Destroy.wait_for(0ms) == std::future_status::timeout);
		}
		Destroy.get();
		REQUIRE(Started);
		REQUIRE(Count == 1);
	}
}

TEST_CASE("platform.concurrency.event.posix")
{
	using os::event;

	event const
		Auto(event::type::automatic, event::state::nonsignaled),
		Manual(event::type::manual, event::state::nonsignaled);

	SECTION("timeout")
	{
		const auto Start = std::chrono::steady_clock::now();
		REQUIRE(!os::handle::wait_any(20ms, Auto, Manual));
		REQUIRE(std::chrono::steady_clock::now() - Start >= 20ms);
	}

	SECTION("any")
	{
		Auto.set();
		Auto.set();
		Manual.set();

		// The first one wins, the rest are not touched
		REQUIRE(os::handle::wait_any(Auto, Manual) == 0);
		REQUIRE(os::handle::wait_any(Auto, Manual) == 1);
		REQUIRE(os::handle::wait_any(0ms, Auto, Manual) == 1);
		Manual.reset();
		REQUIRE(!os::handle::wait_any(0ms, Auto, Manual));
	}

	SECTION("all")
	{
		Auto.set();
		REQUIRE(!os::handle::wait_all(0ms, Auto, Manual));
		REQUIRE(!os::handle::wait_all(20ms, Auto, Manual));

		// All or nothing, so it is still set
		REQUIRE(Auto.is_signaled());

		Auto.set();
		Manual.set();
		REQUIRE(os::handle::wait_all(0ms, Auto, Manual));
		REQUIRE(!Auto.is_signaled());
		REQUIRE(Manual.is_signaled());

		REQUIRE_THROWS_AS(os::handle::wait_all(Manual, Manual), std::system_error);
	}

	SECTION("all, timeout after a failed acquisition")
	{
		// The same event under two descriptors: both are always ready, but it is never possible to take both
		const auto Descriptor = fcntl(os::terminal::to_descriptor(Auto.native_handle()), F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
		REQUIRE(Descriptor >= 0);
		os::handle const Same(os::detail::make_automatic(os::terminal::to_handle(Descriptor)));

		Auto.set();
		REQUIRE(!os::handle::wait_all(0ms, Auto, Same));

		const auto Start = std::chrono::steady_clock::now();
		REQUIRE(!os::handle::wait_all(20ms, Auto, Same));
		REQUIRE(std::chrono::steady_clock::now() - Start >= 20ms);

		// Whatever was taken is returned
		REQUIRE(Auto.is_signaled());
		REQUIRE(!Same.is_signaled());
	}

	SECTION("all, concurrently")
	{
		event const Auto2(event::type::automatic, event::state::nonsignaled), Taken(event::type::automatic, event::state::nonsignaled);
		std::atomic_size_t Count{};

		std::vector<os::thread> Threads;
		for (size_t i = 0; i != 4; ++i)
		{
			Threads.emplace_back([&, i]
			{
				if (i % 2)
					os::handle::wait_all(Auto, Auto2);
				else
					os::handle::wait_all(Auto2, Auto);

				++Count;
				Taken.set();
			});
		}

		for (size_t i = 0; i != 4; ++i)
		{
			Auto.set();
			CHECK(!Taken.is_signaled(10ms));
			CHECK(Count == i);
			Auto2.set();
			Taken.wait();
		}

		Threads.clear();
		REQUIRE(Count == 4);
	}

	SECTION("one waiter per signal")
	{
		std::atomic_size_t Count{};
		std::vector<std::jthread> Threads;
		for (size_t i = 0; i != 4; ++i)
			Threads.emplace_back([&]{ Auto.wait(); ++Count; Manual.set(); });

		for (size_t i = 0; i != 4; ++i)
		{
			CHECK(Count == i);
			Auto.set();
			Manual.wait();
			Manual.reset();
		}
	}

	SECTION("named")
	{
		REQUIRE_THROWS_AS(event(event::type::manual, event::state::nonsignaled, L"name"sv), std::system_error);
	}
}

TEST_CASE("platform.concurrency.thread.posix")
{
	const auto count_descriptors = []
	{
		return std::ranges::count_if(std::views::iota(0, 1024), [](int const i){ return fcntl(i, F_GETFD) >= 0; });
	};

	const auto Descriptors = count_descriptors();

	SECTION("system id")
	{
#ifdef __APPLE__
		// It is 64-bit there, and we use the lower half
		std::atomic<uint64_t> SystemId{};
		os::thread Thread([&]
		{
			uint64_t Id{};
			pthread_threadid_np(nullptr, &Id);
			SystemId = Id;
		});
		const auto ThreadId = Thread.get_id();
		Thread.join();
		CHECK(ThreadId == static_cast<unsigned>(SystemId.load()));
#else
		os::event const Finish(os::event::type::manual, os::event::state::nonsignaled);
		os::thread const Thread([&]{ Finish.wait(); });
		CHECK(!access(("/proc/self/task/" + std::to_string(Thread.get_id())).c_str(), F_OK));
		Finish.set();
#endif
	}

	SECTION("signaled after thread_local destructors")
	{
		static std::atomic_bool Destroyed;
		Destroyed = false;

		struct slow
		{
			~slow()
			{
				std::this_thread::sleep_for(20ms);
				Destroyed = true;
			}

			int Value{};
		};

		os::thread const Thread([]
		{
			thread_local slow Slow;
			++Slow.Value;
		});

		Thread.wait();
		REQUIRE(Destroyed);
	}

	SECTION("creation failure")
	{
		// Returns 0 or the number of the failed step
		const auto run = []
		{
			const auto lowest_free_descriptor = []
			{
#ifdef __APPLE__
				const auto Descriptor = fcntl(STDERR_FILENO, F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
#else
				const auto Descriptor = os::terminal::make_event();
#endif
				close(Descriptor);
				return Descriptor;
			};

			rlimit Initial;
			if (getrlimit(RLIMIT_NOFILE, &Initial))
				return 1;

			const auto Free = lowest_free_descriptor();
			if (Free < 0)
				return 2;

			const auto Ptr = std::make_shared<int>();

			// 0: the event cannot be created, 1: it can, but its second descriptor cannot
			for (const auto Available: { 0, 1 })
			{
				auto Limited = Initial;
				Limited.rlim_cur = Free + Available;
				if (setrlimit(RLIMIT_NOFILE, &Limited))
					return 3;

				auto Error = 0;
				try
				{
					os::thread const Thread([Ptr]{});
				}
				catch (std::system_error const& e)
				{
					Error = e.code().value();
				}

				if (setrlimit(RLIMIT_NOFILE, &Initial))
					return 4;

				if (Error != EMFILE)
					return 5;

				if (Ptr.use_count() != 1)
					return 6;

				if (lowest_free_descriptor() != Free)
					return 7;
			}

			// And it works again
			os::thread([Ptr]{}).join();
			return Ptr.use_count() == 1? 0 : 8;
		};

		// The limit is for the whole process, so use another one
		const auto Child = fork();
		REQUIRE(Child >= 0);

		if (!Child)
		{
			auto Result = 9;
			try
			{
				Result = run();
			}
			catch (...)
			{
			}
			_exit(Result);
		}

		int Status;
		pid_t Waited;
		do
			Waited = waitpid(Child, &Status, 0);
		while (Waited < 0 && errno == EINTR);

		REQUIRE(Waited == Child);
		REQUIRE(WIFEXITED(Status));
		REQUIRE(WEXITSTATUS(Status) == 0);
	}

	REQUIRE(count_descriptors() == Descriptors);
}
#endif
#endif
