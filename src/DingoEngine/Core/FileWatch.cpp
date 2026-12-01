#include "depch.h"
#include "DingoEngine/Core/FileWatch.h"
#include "DingoEngine/Core/PathText.h"

#include <algorithm>
#include <vector>

namespace Dingo::Internal
{

	namespace
	{

		struct WatchState
		{
			FileWatch Watch;
			std::filesystem::file_time_type LastWriteTime{};
			std::filesystem::file_time_type PendingWriteTime{};
		};

		std::vector<WatchState>& Watches()
		{
			static std::vector<WatchState> watches;
			return watches;
		}

	}

	void AddFileWatch(FileWatch watch)
	{
		if (!watch.Owner || !watch.ReadStamp)
			return;

		std::vector<WatchState>& watches = Watches();
		const bool alreadyWatched = std::any_of(watches.begin(), watches.end(),
			[&watch](const WatchState& state) { return state.Watch.Owner == watch.Owner; });
		if (alreadyWatched)
			return;

		const std::filesystem::file_time_type stamp = watch.ReadStamp();
		watches.push_back({ std::move(watch), stamp, {} });
	}

	void RemoveFileWatch(const void* owner)
	{
		std::erase_if(Watches(), [owner](const WatchState& state) { return state.Watch.Owner == owner; });
	}

	void PollFileWatches()
	{
		for (WatchState& state : Watches())
		{
			const std::filesystem::file_time_type writeTime = state.Watch.ReadStamp();
			if (writeTime == std::filesystem::file_time_type{})
			{
				state.PendingWriteTime = {};
				continue;
			}
			if (!ConsumeSettledStamp(writeTime, state.LastWriteTime, state.PendingWriteTime))
				continue;

			DE_CORE_INFO("AssetManager: '{}' changed on disk - hot-reloading.", PathToGenericUtf8(state.Watch.Path));
			if (state.Watch.OnChanged)
				state.Watch.OnChanged();
		}
	}

	void RestampFileWatches()
	{
		for (WatchState& state : Watches())
			state.LastWriteTime = state.Watch.ReadStamp();
	}

	bool ConsumeSettledStamp(std::filesystem::file_time_type writeTime, std::filesystem::file_time_type& lastWriteTime, std::filesystem::file_time_type& pendingWriteTime)
	{
		if (writeTime == lastWriteTime)
		{
			pendingWriteTime = {};
			return false;
		}

		if (pendingWriteTime != writeTime)
		{
			pendingWriteTime = writeTime;
			return false;
		}

		pendingWriteTime = {};
		lastWriteTime = writeTime;
		return true;
	}

}
