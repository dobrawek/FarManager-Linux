/*
platform.memory.cpp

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
#include "platform.memory.hpp"

// Internal:

// Platform:
#ifdef _WIN32
#include "platform.imports.hpp"
#endif

// Common:
#include "common/algorithm.hpp"
#ifdef _WIN32
#include "common/string_utils.hpp"
#else
#include "common/scope_exit.hpp"
#endif

// External:
#ifndef _WIN32
#include <cinttypes>
#include <cstdio>

#ifdef __APPLE__
#include <mach/mach.h>
#include <mach/mach_vm.h>
#endif
#endif

//----------------------------------------------------------------------------

namespace os::memory
{
#ifdef _WIN32
	namespace local
	{
		namespace detail
		{
			void deleter::operator()(const void* MemoryBlock) const noexcept
			{
				LocalFree(const_cast<HLOCAL>(MemoryBlock));
			}
		}
	}
#endif

	bool is_pointer(const void* Address)
	{
#ifdef _WIN32
		static const auto info = []
		{
			SYSTEM_INFO Info;
			GetSystemInfo(&Info);
			return Info;
		}();

		return in_closed_range(
			std::bit_cast<uintptr_t>(info.lpMinimumApplicationAddress),
			std::bit_cast<uintptr_t>(Address),
			std::bit_cast<uintptr_t>(info.lpMaximumApplicationAddress)
		);
#else
		return is_pointer(std::bit_cast<uintptr_t>(Address));
#endif
	}

	bool is_pointer(uintptr_t const Address)
	{
#ifdef _WIN32
		return is_pointer(std::bit_cast<void const*>(Address));
#else
		// The plugin API also passes small integers as pointers.
		if (Address <= std::numeric_limits<uint16_t>::max())
			return false;

#ifdef __APPLE__
		// Check the actual mappings. Do not dereference the pointer.
		for (natural_t Depth = 0;;)
		{
			// Returns the first region that ends after the address
			mach_vm_address_t Begin = Address;
			mach_vm_size_t Size{};
			vm_region_submap_info_data_64_t Info{};
			mach_msg_type_number_t Count = VM_REGION_SUBMAP_INFO_COUNT_64;

			if (mach_vm_region_recurse(mach_task_self(), &Begin, &Size, &Depth, reinterpret_cast<vm_region_recurse_info_t>(&Info), &Count) != KERN_SUCCESS)
				return false;

			if (Address < Begin)
				return false;

			if (!Info.is_submap)
				return (Info.protection & VM_PROT_READ) != 0;

			// E.g. the shared cache of the loader
			++Depth;
		}
#else
		// Check the actual mappings, including high addresses on systems with
		// five-level paging. Do not dereference the pointer or cache the map.
		const auto SavedError = errno;
		SCOPE_EXIT{ errno = SavedError; };

		const auto Maps = std::fopen("/proc/self/maps", "re");
		if (!Maps)
			return false;
		SCOPE_EXIT{ std::fclose(Maps); };

		uintptr_t Begin, End;
		char Access;
		while (std::fscanf(Maps, "%" SCNxPTR "-%" SCNxPTR " %c%*[^\n]", &Begin, &End, &Access) == 3)
		{
			if (Address < Begin)
				return false;
			if (Address < End)
				return Access == 'r';
		}

		return false;
#endif
#endif
	}

#ifdef _WIN32
	void enable_low_fragmentation_heap()
	{
		// Starting with Windows Vista, the system uses the low-fragmentation heap (LFH) as needed to service memory allocation requests.
		// Applications do not need to enable the LFH for their heaps.
		if (IsWindowsVistaOrGreater())
			return;

		if (!imports.HeapSetInformation)
			return;

		std::vector<HANDLE> Heaps(10);
		for (;;)
		{
			const auto NumberOfHeaps = GetProcessHeaps(static_cast<DWORD>(Heaps.size()), Heaps.data());
			const auto Received = NumberOfHeaps <= Heaps.size();
			Heaps.resize(NumberOfHeaps);
			if (Received)
				break;
		}

		for (const auto i: Heaps)
		{
			ULONG HeapFragValue = 2;
			imports.HeapSetInformation(i, HeapCompatibilityInformation, &HeapFragValue, sizeof(HeapFragValue));
		}
	}
#endif
}

#ifdef ENABLE_TESTS

#include "testing.hpp"

TEST_CASE("os.memory.is_pointer")
{
	REQUIRE(!os::memory::is_pointer(nullptr));
	REQUIRE(!os::memory::is_pointer(42));
	REQUIRE(os::memory::is_pointer("42"));
}

#ifndef _WIN32
#include <sys/mman.h>

TEST_CASE("os.memory.is_pointer.posix")
{
	using os::memory::is_pointer;
	REQUIRE(!is_pointer(uintptr_t{ 0xFFFF }));
	REQUIRE(!is_pointer(INVALID_HANDLE_VALUE));
	REQUIRE(!is_pointer(std::numeric_limits<uintptr_t>::max()));

	int Local{};
	const auto Heap = std::make_unique<int>();
	REQUIRE(is_pointer(&Local));
	REQUIRE(is_pointer(std::bit_cast<uintptr_t>(Heap.get())));

	const auto PageSize = sysconf(_SC_PAGESIZE);
	REQUIRE(PageSize > 0);
	const auto Size = static_cast<size_t>(PageSize);
	const auto Mapping = mmap({}, 2 * Size, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	REQUIRE(Mapping != MAP_FAILED);
	SCOPE_EXIT{ munmap(Mapping, 2 * Size); };

	const auto SecondPage = static_cast<char*>(Mapping) + Size;
	REQUIRE(is_pointer(SecondPage));
	REQUIRE(!mprotect(SecondPage, Size, PROT_NONE));
	REQUIRE(is_pointer(SecondPage - 1));
	REQUIRE(!is_pointer(SecondPage));
	REQUIRE(!mprotect(SecondPage, Size, PROT_READ));
	REQUIRE(is_pointer(SecondPage));
}
#endif
#endif
