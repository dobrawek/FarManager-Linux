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
#endif

//----------------------------------------------------------------------------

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

	string_view mutex::get_namespace()
	{
		return L"Far_Manager_Mutex"sv;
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
	}

	static std::unique_ptr<detail::i_shared_mutex> make_shared_mutex()
	{
		// Windows 7 and above
		if (imports.TryAcquireSRWLockExclusive)
			return std::make_unique<detail::shared_mutex_srw>();

		return std::make_unique<detail::shared_mutex_legacy>();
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


	event::event(type const Type, state const InitialState, string_view const Name):
		handle(CreateEvent(nullptr, Type == type::manual, InitialState == state::signaled, EmptyToNull(null_terminated(Name))))
	{
	}
#else
	static HANDLE create_event(event::type const Type, string_view const Name)
	{
		// Named events are visible to other processes, descriptors are not
		if (!Name.empty())
		{
			errno = ENOTSUP;
			throw_errno("create_event");
		}

		const auto Descriptor = terminal::make_event();
		if (Descriptor < 0)
			throw_errno("eventfd");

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
#endif
}

#ifdef ENABLE_TESTS

#include "testing.hpp"

#ifndef _WIN32
#include <sys/resource.h>
#include <sys/wait.h>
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

#ifdef _WIN32
TEMPLATE_TEST_CASE("platform.concurrency.locking", "", os::critical_section, os::mutex, os::shared_mutex)
#else
// The others are not ported yet
TEMPLATE_TEST_CASE("platform.concurrency.locking", "", os::critical_section)
#endif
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

#ifdef _WIN32
TEST_CASE("platform.concurrency.timer")
{
	size_t Count{};
	size_t const Max = 3;
	os::event const Event(os::event::type::manual, os::event::state::nonsignaled);

	os::concurrency::timer const Timer({}, 1ms, [&]
	{
		if (Count != Max)
			++Count;
		else
			Event.set();
	});

	Event.wait();
	REQUIRE(Max == Count);
}
#else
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
		os::event const Finish(os::event::type::manual, os::event::state::nonsignaled);
		os::thread const Thread([&]{ Finish.wait(); });
		CHECK(!access(("/proc/self/task/" + std::to_string(Thread.get_id())).c_str(), F_OK));
		Finish.set();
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
				const auto Descriptor = os::terminal::make_event();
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
