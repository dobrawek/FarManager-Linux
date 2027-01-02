/*
exception_handler_test.cpp
*/
/*
Copyright © 2018 Far Group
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
#include "exception_handler_test.hpp"

// Internal:
#include "exception_handler.hpp"
#include "global.hpp"
#include "interf.hpp"
#include "keys.hpp"
#include "lang.hpp"
#include "message.hpp"
#include "vmenu.hpp"
#include "vmenu2.hpp"
#include "tracer.hpp"

// Platform:
#include "platform.concurrency.hpp"
#include "platform.debug.hpp"
#include "platform.memory.hpp"

// Common:
#include "common/preprocessor.hpp"
#include "common/scope_exit.hpp"
#include "common/string_utils.hpp"

// External:

#ifdef _WIN32
#include <crtdbg.h>
#endif

//----------------------------------------------------------------------------

namespace tests
{
	[[noreturn]]
	static void cpp_far()
	{
		throw far_exception(L"Test far error"sv);
	}

	[[noreturn]]
	static void cpp_far_rethrow()
	{
		try
		{
			cpp_far();
		}
		catch (...)
		{
			throw;
		}
	}

	[[noreturn]]
	static void cpp_far_fatal()
	{
		throw far_fatal_exception(L"Test far fatal error"sv);
	}

	[[noreturn]]
	static void cpp_std()
	{
		throw std::runtime_error("Test std error"s);
	}

	static void cpp_std_lib()
	{
		string().at(42) = 0;
	}

	static void cpp_std_nested()
	{
		std::exception_ptr Ptr;

		[&]() noexcept
		{
			cpp_try(
			[]
			{
				// TODO: remove and mark the lambda as [[noreturn]] once we have cl >= 19.44 (VS2022 17.14)
				if ([[maybe_unused]] volatile auto Throw = true)
					throw std::runtime_error("Test nested std error"s);
			},
			save_exception_to(Ptr)
			);
		}();

		assert(Ptr);
		rethrow_if(Ptr);
	}

	static void cpp_std_nested_thread()
	{
		std::exception_ptr Ptr;
		os::thread([&]
		{
			os::debug::set_thread_name(L"Nested thread exception test");

			cpp_try(
			[]
			{
				// TODO: remove and mark the lambda as [[noreturn]] once we have cl >= 19.44 (VS2022 17.14)
				if ([[maybe_unused]] volatile auto Throw = true)
					throw std::runtime_error("Test nested std error (thread)"s);
			},
			save_exception_to(Ptr)
			);
		});

		assert(Ptr);
		rethrow_if(Ptr);
	}

	static void cpp_std_bad_alloc()
	{
		// Less than the physical limit to leave some space for a service block, if any
		volatile const auto Size = std::numeric_limits<ptrdiff_t>::max() - 1024 * 1024;
		[[maybe_unused]]
		volatile const auto Ptr = new char[Size];
		delete[] Ptr;
	}

	static void cpp_bad_malloc()
	{
		// Less than the physical limit to leave some space for a service block, if any
		volatile const auto Size = std::numeric_limits<ptrdiff_t>::max() - 1024 * 1024;
		if (volatile const auto Ptr = static_cast<char*>(malloc(Size)))
			free(Ptr);
	}

	[[noreturn]]
	static void cpp_unknown_int()
	{
		throw 42;
	}

	[[noreturn]]
	static void cpp_unknown_uint()
	{
		throw 42u;
	}

	[[noreturn]]
	static void cpp_unknown_long()
	{
		throw 42l;
	}

	[[noreturn]]
	static void cpp_unknown_ulong()
	{
		throw 42ul;
	}

	[[noreturn]]
	static void cpp_unknown_char()
	{
		throw "oops";
	}

	[[noreturn]]
	static void cpp_unknown_wchar_t()
	{
		throw L"oops";
	}

	[[noreturn]]
	static void cpp_unknown_other()
	{
		struct custom_exception{};
		throw custom_exception{};
	}

	static void cpp_unknown_int_nested()
	{
		std::exception_ptr Ptr;

		cpp_try(
		[]
		{
			// TODO: remove and mark the lambda as [[noreturn]] once we have cl >= 19.44 (VS2022 17.14)
			if ([[maybe_unused]] volatile auto Throw = true)
				throw 69u;
		},
		save_exception_to(Ptr)
		);

		rethrow_if(Ptr);
	}

	[[noreturn]]
	static void cpp_abort()
	{
		std::abort();
	}

	[[noreturn]]
	static void cpp_terminate()
	{
		std::terminate();
	}

	static void cpp_terminate_unwind()
	{
		struct c
		{
			~c() noexcept(false)
			{
				if ([[maybe_unused]] volatile auto Throw = true)
					throw far_exception(L"Dtor exception"s);
			}
		};

		try
		{
			c C;
			throw far_exception(L"Regular exception"s);
		}
		catch (...)
		{
		}
	}

	static void cpp_noexcept_throw()
	{
		try
		{
			const auto do_throw = []
			{
				// TODO: remove and mark the lambda as [[noreturn]] once we have cl >= 19.44 (VS2022 17.14)
				if ([[maybe_unused]] volatile auto Throw = true)
					throw far_exception(L"throw from a noexcept function");
			};

			[&]() noexcept
			{
				do_throw();
			}();
		}
		catch (std::exception const&)
		{
			std::unreachable();
		}
	}

	static void cpp_dtor_throw()
	{
		struct test
		{
			void throw_exception()
			{
				if ([[maybe_unused]] volatile auto Throw = true)
					throw far_exception(L"Dtor exception"s);
			}

			~test()
			{
				throw_exception();
			}
		}
		Test;
	}

	static void cpp_reach_unreachable()
	{
		if ([[maybe_unused]] volatile auto Reach = true)
			std::unreachable();
	}

	static void cpp_pure_virtual_call()
	{
		struct base
		{
			base()
			{
				bar();
			}

			virtual ~base() = default;

			virtual void foo() = 0;

			void bar()
			{
				foo();
			}
		};

		struct derived1: base
		{
			void foo() override
			{
			}
		};

		struct derived2 : base
		{
			void foo() override
			{
			}
		};

		// Nondeterminitic condition to prevent devirtualization
		if ([[maybe_unused]] volatile const auto Condition = true)
			derived1{};
		else
			derived2{};
	}

	static void cpp_memory_leak()
	{
		const auto Str1 = "We're walking in the air"sv;
		copy_string(Str1, new char[Str1.size()]);

		const auto Str2 = L"We're floating in the moonlit sky"sv;
		copy_string(Str2, new wchar_t[Str2.size()]);

		*new int = 42;

		Global->WindowManager->ExitMainLoop(TRUE);
	}

	static void cpp_invalid_parameter()
	{
#ifdef _UCRT
		const auto Func = _atoi64;
		Func({});
#endif
	}

	static void cpp_assertion_failure()
	{
		if ([[maybe_unused]] volatile auto Value = true)
			assert(!Value);
	}

#ifdef _WIN32
	static void cpp_crt_assertion_failure()
	{
		if ([[maybe_unused]] volatile auto Value = true)
			_ASSERTE(!Value);
	}
#endif

	static void seh_access_violation_read()
	{
		volatile const int* InvalidAddress = nullptr;
		[[maybe_unused]]
		volatile const auto Result = *InvalidAddress;
	}

	static volatile const int ReadOnly = 0;
	static void seh_access_violation_write()
	{
		// Try something real first to see the address
		const_cast<int&>(ReadOnly) = 42;

		// Fallback
		volatile int* InvalidAddress = nullptr;
		*InvalidAddress = 42;
	}

	static volatile const int NotExecutable = 42;
	static void seh_access_violation_ex_nx()
	{
		using func_t = void(*)();

		std::bit_cast<func_t>(const_cast<int*>(&NotExecutable))();
	}

	static void seh_access_violation_ex_nul()
	{
		using func_t = void(*)();

		volatile const func_t InvalidAddress = nullptr;
		InvalidAddress();
	}

	static void seh_access_violation_ex_np()
	{
		using func_t = void(*)();

		volatile const func_t InvalidAddress = std::bit_cast<func_t>(intptr_t{1});
		assert(!os::memory::is_pointer(std::bit_cast<void const*>(InvalidAddress)));
		InvalidAddress();
	}

#ifdef _WIN32
	static void seh_access_violation_bad()
	{
		static const ULONG_PTR Args[]
		{
			EXCEPTION_WRITE_FAULT,
			std::bit_cast<ULONG_PTR>(&seh_access_violation_bad),
			static_cast<ULONG_PTR>(STATUS_ACCESS_DENIED),
		};

		// Use [ Continue ] to test all
		RaiseException(STATUS_ACCESS_VIOLATION, 0, 0, Args);
		RaiseException(STATUS_ACCESS_VIOLATION, 0, 1, Args);
		RaiseException(STATUS_IN_PAGE_ERROR, 0, 2, Args);
	}

	static void seh_in_page_error()
	{
		// No idea how to generate a real one easily

		static const int Symbol = 42;

		ULONG_PTR const Args[]
		{
			static_cast<ULONG_PTR>(EXCEPTION_READ_FAULT),
			std::bit_cast<ULONG_PTR>(&Symbol),
			static_cast<ULONG_PTR>(STATUS_IO_DEVICE_ERROR),
		};

		RaiseException(STATUS_IN_PAGE_ERROR, 0, static_cast<DWORD>(std::size(Args)), Args);
	}
#endif

	static void seh_divide_by_zero()
	{
		volatile const auto InvalidDenominator = 0;
		[[maybe_unused]]
		volatile const auto Result = 42 / InvalidDenominator;
	}

#ifdef _WIN32
	static void seh_divide_by_zero_thread()
	{
		seh_exception SehException;
		os::thread const Thread([&]
		{
			os::debug::set_thread_name(L"Divide by zero test");

			seh_try_thread(SehException, []
			{
				volatile const auto InvalidDenominator = 0;
				[[maybe_unused]]
				volatile const auto Result = 42 / InvalidDenominator;
			});
		});

		const auto Result = os::handle::wait_any(Thread, SehException);

		assert(Result == 1);
		if (Result == 1)
			SehException.raise();
	}
#else
	static void seh_divide_by_zero_thread()
	{
		// A signal handler is for the whole process, so there is nothing to pass to this thread
		os::thread const Thread([]
		{
			os::debug::set_thread_name(L"Divide by zero test");
			seh_divide_by_zero();
		});
	}
#endif

	static void seh_int_overflow()
	{
		volatile const auto Denominator = -1;
		[[maybe_unused]]
		volatile const auto Result = std::numeric_limits<int>::min() / Denominator;
	}

	static void seh_stack_overflow()
	{
		[[maybe_unused]]
		volatile char Buffer[10240];

		// Prevent the compiler from detecting recursion on all control paths:
		if ([[maybe_unused]] volatile const auto Condition = true)
			seh_stack_overflow();

		// After the recursive call to prevent the tail call optimisation.
		Buffer[0] = 1;
	}

#ifdef _WIN32
	[[noreturn]]
	static void seh_heap_corruption()
	{
		// Using low level functions to avoid access violations in debug blocks
		const auto m = HeapAlloc(GetProcessHeap(), 0, 42);

		for (;;)
		{
			HeapFree(GetProcessHeap(), 0, m);
		}
	}

	static void seh_heap_no_memory()
	{
		[[maybe_unused]] const auto m = HeapAlloc(GetProcessHeap(), HEAP_GENERATE_EXCEPTIONS, std::numeric_limits<size_t>::max());
	}
#endif

	static void seh_fp_divide_by_zero()
	{
		detail::set_fp_exceptions(true);
		volatile const auto InvalidDenominator = 0.0;
		[[maybe_unused]]
		volatile const auto Result = 42.0 / InvalidDenominator;
	}

	static void seh_fp_overflow()
	{
		detail::set_fp_exceptions(true);
		volatile const auto Max = std::numeric_limits<double>::max();
		[[maybe_unused]]
		volatile const auto Result = Max * 2;
	}

	static void seh_fp_underflow()
	{
		detail::set_fp_exceptions(true);
		volatile const auto Min = std::numeric_limits<double>::min();
		[[maybe_unused]]
		volatile const auto Result = Min / 2;
	}

	static void seh_fp_inexact_result()
	{
		detail::set_fp_exceptions(true);
		volatile const auto Max = std::numeric_limits<double>::max();
		[[maybe_unused]]
		volatile const auto Result = Max + 1;
	}

	static void seh_fp_invalid()
	{
		detail::set_fp_exceptions(true);
		volatile const auto InvalidDenominator = 0.0;
		[[maybe_unused]]
		volatile const auto Result = InvalidDenominator / InvalidDenominator;
	}

	static void seh_breakpoint()
	{
		os::debug::breakpoint();
	}

	static void seh_alignment_fault()
	{
		volatile const struct data
		{
			char Data[3 + sizeof(double)];
		}
		Data{};
		[[maybe_unused]]
		volatile const auto Result = *std::bit_cast<volatile const double*>(Data.Data + 3);
	}

#ifdef _WIN32
	static void seh_unknown()
	{
		RaiseException(-1, 0, 0, {});
	}

	static void seh_unhandled()
	{
		os::thread Thread([&]
		{
			os::debug::set_thread_name(L"Unhandled exception test");
			RaiseException(-1, 0, 0, {});
		});
	}
#endif

	static void asan_stack_buffer_underflow()
	{
		[[maybe_unused]] int v[1];
		const volatile size_t Index = -1;
		v[Index] = 42;
	}

	static void asan_stack_buffer_overflow()
	{
		[[maybe_unused]] int v[1];
		const volatile size_t Index = 1;
		v[Index] = 42;
	}

	static void asan_heap_buffer_overflow()
	{
		[[maybe_unused]] std::vector<int> v(1);
		const volatile size_t Index = 1;
		v.data()[Index] = 42;
	}

	static void asan_container_overflow()
	{
		std::vector<int> v(10);
		v.reserve(20);
		v.data()[10] = 42;
	}

	static void asan_stack_use_after_scope()
	{
		volatile int* Ptr;

		{
			volatile int i = 42;
WARNING_PUSH()
WARNING_DISABLE_CLANG("-Wlifetime-safety-use-after-scope")
			Ptr = &i;
WARNING_POP()
		}

		[[maybe_unused]]
		volatile const auto i = *Ptr;
	}

	static void asan_heap_use_after_free()
	{
		auto Data = std::make_unique<int>(42);
		const auto DataRaw = Data.get();
		Data.reset();
		[[maybe_unused]] const auto Use = *DataRaw;
	}

	static void asan_double_free()
	{
		volatile const auto Ptr = malloc(1);
		free(Ptr);
		free(Ptr);
	}
}

static bool trace()
{
	static auto Processing = false;

	if (Processing)
		return false;

	Processing = true;
	SCOPE_EXIT{ Processing = false; };

	const auto Menu = VMenu2::create(L"Current stack"s, {}, ScrY - 4);
	Menu->SetMenuFlags(VMENU_WRAPMODE | VMENU_SHOWAMPERSAND);
	Menu->SetPosition({ -1, -1, 0, 0 });

	const auto add_to_menu = [&](string_view const Line)
	{
		Menu->AddItem(string(Line));
	};

	tracer.current_stacktrace({}, add_to_menu);

	if (std::current_exception())
	{
		Menu->AddItem(menu_item_ex{ L"Exception stack"s, LIF_SEPARATOR });
		tracer.exception_stacktrace({}, add_to_menu);
	}

	Menu->Run();

	return true;
}

static bool ExceptionTestHook(Manager::Key const& key)
{
	if (any_of(key(), KEY_CTRLALTF1, KEY_RCTRLRALTF1, KEY_CTRLRALTF1, KEY_RCTRLALTF1))
		return trace();

	if (none_of(key(), KEY_CTRLALTAPPS, KEY_RCTRLRALTAPPS, KEY_CTRLRALTAPPS, KEY_RCTRLALTAPPS))
		return false;

	static auto Processing = false;

	if (Processing)
		return false;

	Processing = true;
	SCOPE_EXIT{ Processing = false; };

	using test_entry = std::pair<void(*)(), string_view>;

	static constexpr test_entry CppTests[]
	{
		{ tests::cpp_far,                      L"far_exception"sv },
		{ tests::cpp_far_rethrow,              L"far_exception (rethrow)"sv },
		{ tests::cpp_far_fatal,                L"far_fatal_exception"sv },
		{ tests::cpp_std,                      L"std::exception"sv },
		{ tests::cpp_std_lib,                  L"std::exception from stdlib"sv },
		{ tests::cpp_std_nested,               L"nested std::exception"sv },
		{ tests::cpp_std_nested_thread,        L"nested std::exception (thread)"sv },
		{ tests::cpp_unknown_int,              L"unknown exception (int)"sv },
		{ tests::cpp_unknown_uint,             L"unknown exception (uint)"sv },
		{ tests::cpp_unknown_long,             L"unknown exception (long)"sv },
		{ tests::cpp_unknown_ulong,            L"unknown exception (ulong)"sv },
		{ tests::cpp_unknown_char,             L"unknown exception (char*)"sv },
		{ tests::cpp_unknown_wchar_t,          L"unknown exception (wchar_t*)"sv },
		{ tests::cpp_unknown_other,            L"unknown exception (other)"sv },
		{ tests::cpp_unknown_int_nested,       L"unknown exception (int, nested)"sv },

		{ tests::cpp_std_bad_alloc,            L"std::bad_alloc"sv },
		{ tests::cpp_bad_malloc,               L"malloc failure"sv },
		{ tests::cpp_abort,                    L"abort"sv },
		{ tests::cpp_terminate,                L"terminate"sv },
		{ tests::cpp_terminate_unwind,         L"terminate unwind"sv },
		{ tests::cpp_noexcept_throw,           L"noexcept throw"sv },
		{ tests::cpp_dtor_throw,               L"dtor throw"sv },
		{ tests::cpp_reach_unreachable,        L"reach unreachable"sv },
		{ tests::cpp_pure_virtual_call,        L"pure virtual call"sv },
		{ tests::cpp_invalid_parameter,        L"invalid parameter"sv },
		{ tests::cpp_assertion_failure,        L"assertion failure"sv },
#ifdef _WIN32
		{ tests::cpp_crt_assertion_failure,    L"CRT assertion failure"sv },
#endif
		{ tests::cpp_memory_leak,              L"memory leak"sv },
	};

	static constexpr test_entry SehTests[]
	{
		{ tests::seh_access_violation_read,    L"access violation (read)"sv },
		{ tests::seh_access_violation_write,   L"access violation (write)"sv },
		{ tests::seh_access_violation_ex_nx,   L"access violation (execute NX)"sv },
		{ tests::seh_access_violation_ex_nul,  L"access violation (execute nullptr)"sv },
		{ tests::seh_access_violation_ex_np,   L"access violation (execute non-ptr)"sv },
#ifdef _WIN32
		{ tests::seh_access_violation_bad,     L"access violation (malformed)"sv },
		{ tests::seh_in_page_error,            L"in page error"sv },
#endif
		{ tests::seh_divide_by_zero,           L"divide by zero"sv },
		{ tests::seh_divide_by_zero_thread,    L"divide by zero (thread)"sv },
		{ tests::seh_int_overflow,             L"int overflow"sv },
		{ tests::seh_stack_overflow,           L"stack overflow"sv },
#ifdef _WIN32
		{ tests::seh_heap_corruption,          L"heap corruption"sv },
		{ tests::seh_heap_no_memory,           L"heap no memory"sv },
#endif
		{ tests::seh_fp_divide_by_zero,        L"floating-point divide by zero"sv },
		{ tests::seh_fp_overflow,              L"floating-point overflow"sv },
		{ tests::seh_fp_underflow,             L"floating-point underflow"sv },
		{ tests::seh_fp_inexact_result,        L"floating-point inexact result"sv },
		{ tests::seh_fp_invalid,               L"floating-point invalid operation"sv },
		{ tests::seh_breakpoint,               L"breakpoint"sv },
		{ tests::seh_alignment_fault,          L"alignment fault"sv },
#ifdef _WIN32
		{ tests::seh_unknown,                  L"unknown"sv },
		{ tests::seh_unhandled,                L"unhandled"sv },
#endif
	};

	static constexpr test_entry AsanTests[]
	{
		{ tests::asan_stack_buffer_underflow,  L"stack-buffer-underflow"sv },
		{ tests::asan_stack_buffer_overflow,   L"stack-buffer-overflow"sv },
		{ tests::asan_heap_buffer_overflow,    L"heap-buffer-overflow"sv },
		{ tests::asan_container_overflow,      L"container-overflow"sv },
		{ tests::asan_stack_use_after_scope,   L"stack-use-after-scope"sv },
		{ tests::asan_heap_use_after_free,     L"heap-use-after-free"sv },
		{ tests::asan_double_free,             L"double-free"sv },
	};

	static constexpr std::pair<std::span<test_entry const>, string_view> TestGroups[]
	{
		{ CppTests,       L"C++"sv },
#ifdef _WIN32
		{ SehTests,       L"SEH"sv },
#else
		{ SehTests,       L"Signals"sv },
#endif
		{ AsanTests,      L"ASan"sv },
	};

	const auto TestGroupsMenu = VMenu2::create(L"Test Exceptions"s, {}, ScrY - 3);
	TestGroupsMenu->SetMenuFlags(VMENU_WRAPMODE);
	TestGroupsMenu->SetPosition({ -1, -1, 0, 0 });

	for (const auto& [Ptr, Description]: TestGroups)
	{
		TestGroupsMenu->AddItem(string(Description));
	}

	static auto ForceStderrUI = false;

	TestGroupsMenu->AddItem(menu_item_ex{ LIF_SEPARATOR });
	TestGroupsMenu->AddItem(menu_item_ex{ L"Use stderr UI"s, ForceStderrUI ? LIF_CHECKED : LIF_NONE });

	const auto StdErrId = static_cast<int>(TestGroupsMenu->size() - 1);

	for (;;)
	{
		const auto TestGroupsMenuExitCode = TestGroupsMenu->Run();
		if (TestGroupsMenuExitCode < 0)
			break;

		if (TestGroupsMenuExitCode == StdErrId)
		{
			ForceStderrUI = !ForceStderrUI;
			force_stderr_exception_ui(ForceStderrUI);
			TestGroupsMenu->FlipCheck(StdErrId);
			continue;
		}

		const auto& TestGroup = TestGroups[TestGroupsMenuExitCode];

		const auto TestsMenu = VMenu2::create(string(TestGroup.second), {}, ScrY - 3);
		TestsMenu->SetMenuFlags(VMENU_WRAPMODE);
		TestsMenu->SetPosition({ -1, -1, 0, 0 });

		for (const auto& [Ptr, Description]: TestGroup.first)
		{
			TestsMenu->AddItem(string(Description));
		}

		for (;;)
		{
			const auto TestsExitCode = TestsMenu->Run();
			if (TestsExitCode < 0)
				break;

			const auto& Test = TestGroup.first[TestsExitCode];

			Test.first();
		}
	}

	return true;
}

void RegisterTestExceptionsHook()
{
	Global->WindowManager->AddGlobalKeyHandler(ExceptionTestHook);
}

#if defined ENABLE_TESTS && !defined _WIN32

#include "testing.hpp"

#include "plclass.hpp"
#include "platform.fs.hpp"

#include <csignal>
#include <filesystem>
#include <fstream>

#include <pty.h>
#include <sys/prctl.h>
#include <sys/wait.h>

// Only what needs a real Plugin and unhandled_exception_filter: these need the whole UI to link.
// Everything else is in exception_handler.cpp.

namespace
{
	[[noreturn, gnu::noinline]]
	void throw_error()
	{
		throw std::runtime_error("Za\xC5\xBC");
	}

	struct handler_test_result
	{
		int Status;
		std::string Output, Report;
	};

	// Everything dangerous happens only in a child process
	handler_test_result run_handler_test(function_ref<void()> const Callable, std::string_view const Keys)
	{
		auto Directory = (std::filesystem::temp_directory_path() / "far_exception_XXXXXX").native();
		REQUIRE(mkdtemp(Directory.data()));

		SCOPE_EXIT
		{
			std::error_code Error;
			std::filesystem::remove_all(Directory, Error);
		};

		int Terminal;
		const auto Pid = forkpty(&Terminal, {}, {}, {});

		if (!Pid)
		{
			// The test framework has its own handlers
			for (int i = 1; i != NSIG; ++i)
				signal(i, SIG_DFL);

			// No core dumps, regardless of the system settings
			prctl(PR_SET_DUMPABLE, 0);
			alarm(30);

			set_report_location(os::fs::from_native(Directory));
			SCOPED_ACTION(unhandled_exception_filter);
			SCOPED_ACTION(signal_handler);
			Callable();
			_exit(EXIT_SUCCESS);
		}

		REQUIRE(Pid > 0);

		REQUIRE(::write(Terminal, Keys.data(), Keys.size()) == static_cast<ssize_t>(Keys.size()));

		handler_test_result Result{};
		char Buffer[4096];

		for (ssize_t Read; (Read = ::read(Terminal, Buffer, std::size(Buffer))) > 0 || (Read < 0 && errno == EINTR); )
		{
			if (Read > 0)
				Result.Output.append(Buffer, Read);
		}

		close(Terminal);
		REQUIRE(waitpid(Pid, &Result.Status, 0) == Pid);

		size_t Count{};
		for (const auto& i: std::filesystem::recursive_directory_iterator(Directory))
		{
			// The report is already there, so the signal handler must not write its own
			REQUIRE(!i.path().filename().native().starts_with("crash_"));

			if (i.path().filename() != "bug_report.txt")
				continue;

			++Count;
			std::ifstream Stream(i.path());
			Result.Report.assign(std::istreambuf_iterator(Stream), std::istreambuf_iterator<char>());
		}

		REQUIRE(Count == 1);
		REQUIRE(Result.Output.contains(Directory));

		return Result;
	}
}

TEST_CASE("exception_handler.posix.plugin")
{
	static const struct
	{
		void(*Callable)();
		std::string_view Type;
	}
	Tests[]
	{
		{ []{ throw_error(); }, "std::runtime_error"sv },
		{ []{ throw 42; },      "(int)"sv },
	};

	for (const auto& i: Tests)
	{
		// The same as in Plugin::ExecuteFunctionImpl
		const auto execute = [&]
		{
			Plugin const Module(nullptr, L"/some_plugin.so"sv);

			try
			{
				cpp_try(
				[&]
				{
					i.Callable();
				},
				[&](source_location const& Location)
				{
					handle_unknown_exception(&Module, Location);
					_exit(10);
				},
				[&](std::exception const& e, source_location const& Location)
				{
					handle_std_exception(e, &Module, Location);
					_exit(10);
				});
			}
			catch (...)
			{
				_exit(11);
			}
		};

		// Terminate, Unload, Ignore
		for (const auto& [Keys, ExitCode]: { std::pair{ "t\n"sv, EXIT_FAILURE }, { "u\n"sv, 10 }, { "i\n"sv, 11 } })
		{
			CAPTURE(i.Type, Keys);

			const auto Result = run_handler_test(execute, Keys);
			REQUIRE(WIFEXITED(Result.Status));
			REQUIRE(WEXITSTATUS(Result.Status) == ExitCode);
			REQUIRE(Result.Output.contains("/some_plugin.so"sv));
			REQUIRE(Result.Report.contains(i.Type));
			REQUIRE(Result.Report.contains("/some_plugin.so"sv));
		}
	}
}

#endif
