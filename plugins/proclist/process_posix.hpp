#ifndef PROCESS_POSIX_HPP_3D8E6C50_7C52_4B43_9F0E_0B6A5A1F8C27
#define PROCESS_POSIX_HPP_3D8E6C50_7C52_4B43_9F0E_0B6A5A1F8C27
#pragma once

/*
What the plugin needs to know about local processes on Linux (procfs) and macOS (libproc, sysctl).
It replaces the performance registry, NtQuery* and WMI. The implementation is in perfthread_posix.hpp.
*/

#ifdef _WIN32
#error This file is not for Windows
#endif

#include <optional>
#include <string>
#include <vector>

#include <windows.h>

struct ProcessPerfData;

namespace process
{
	// Whether the system provides Counters[Index] at all
	bool is_counter_supported(size_t Index);

	// Empty if the list is not available
	std::vector<DWORD> enumerate();

	// Old is the previous state of the same pid, if any. Returns false if the process is gone.
	bool read(DWORD Pid, const ProcessPerfData* Old, ProcessPerfData& Data);

	// Together with the pid identifies a process: pids are reused. Empty if the process is gone.
	std::optional<uint64_t> start_id(DWORD Pid);

	// Since 1601, in 100 ns units
	uint64_t now();

	// Everything below is empty if the access is denied

	std::wstring current_directory(DWORD Pid);

	// The values are deliberately never returned: it is a common place for passwords and tokens
	std::vector<std::wstring> environment_names(DWORD Pid);

	struct module_info
	{
		uint64_t Base;
		uint64_t Size;
		std::wstring Name;
	};

	// Files mapped as executable
	std::vector<module_info>modules(DWORD Pid);

	struct descriptor
	{
		int Number;
		unsigned Flags;
		const wchar_t* Type;
		std::wstring Name;
		bool HasPath;
	};

	std::vector<descriptor> descriptors(DWORD Pid);

	// Both set errno and do nothing if the pid now belongs to another process
	bool terminate(DWORD Pid, uint64_t StartId);
	bool change_priority(DWORD Pid, uint64_t StartId, bool Raise);
}

#endif // PROCESS_POSIX_HPP_3D8E6C50_7C52_4B43_9F0E_0B6A5A1F8C27
