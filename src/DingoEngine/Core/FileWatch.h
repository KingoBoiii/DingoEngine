#pragma once

#include <filesystem>
#include <functional>

namespace Dingo::Internal
{

	// Engine-internal: a file whose change a layer wants to react to, polled by the AssetManager's
	// hot-reload poll. Main thread only. The registry outlives any one manager, so a layer can add
	// a watch before the AssetManager exists; it must remove it before the watched object dies.
	struct FileWatch
	{
		const void* Owner = nullptr;
		std::filesystem::path Path;
		// The newest write time that matters; the epoch means missing or unreadable.
		std::function<std::filesystem::file_time_type()> ReadStamp;
		std::function<void()> OnChanged;
	};

	// Ignored when `watch.Owner` is null or already watched. Stamps the file now.
	void AddFileWatch(FileWatch watch);
	void RemoveFileWatch(const void* owner);

	// Calls OnChanged for each watch whose stamp changed and settled since the last poll.
	void PollFileWatches();
	// Takes the current stamps as seen, so edits made while polling was off aren't reported.
	void RestampFileWatches();

	// True when a file stamped `writeTime` changed since `lastWriteTime` and the change has settled,
	// in which case `lastWriteTime` takes the new stamp.
	//
	// Wait for the timestamp to repeat before believing the write finished. An editor that
	// truncates and then writes can be caught mid-save, and Windows resolves mtime to one
	// ~15.6 ms clock tick, so the partial file and the final file can carry the SAME
	// timestamp - reload the partial one and no later poll ever sees a difference again,
	// losing the edit until the next save. A file still being written keeps moving its
	// timestamp and simply waits here.
	bool ConsumeSettledStamp(std::filesystem::file_time_type writeTime, std::filesystem::file_time_type& lastWriteTime, std::filesystem::file_time_type& pendingWriteTime);

}
