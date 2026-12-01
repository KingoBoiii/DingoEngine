#pragma once

#include <filesystem>

namespace Dingo::Internal
{

	// Engine-internal: Application sets the resolved save directory at start-up and clears it (empty
	// path) on shutdown, so a restart never keeps a stale one. SaveSlots uses its default while unset.
	void SetSaveDirectory(const std::filesystem::path& directory);

}
