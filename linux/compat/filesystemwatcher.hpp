#pragma once

#include <filesystem>

// Monitors a single directory, non-recursively. Never blocks. If monitoring is unavailable, reports no changes.
class FileSystemWatcher
{
public:
	// EventId is for upstream compatibility only: there is no background notification, poll changed() instead.
	FileSystemWatcher(string_view EventId, string_view Directory);
	~FileSystemWatcher();

	FileSystemWatcher(const FileSystemWatcher&) = delete;
	FileSystemWatcher& operator=(const FileSystemWatcher&) = delete;

	// Monitoring stops if the directory is deleted, moved or unmounted.
	// A successful restart counts as a change, since anything could have happened in the meantime.
	void restart_if_needed();

	// Consumes the pending events. Returns true if there were any.
	bool changed();

private:
	bool start();
	void stop();

	std::filesystem::path m_Directory;
	int m_Handle{ -1 };
	bool m_Restarted{};
};
