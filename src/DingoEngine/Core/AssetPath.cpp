#include "depch.h"
#include "DingoEngine/Core/AssetPath.h"
#include "DingoEngine/Core/VirtualFileSystem.h"

namespace Dingo::Internal
{

	std::filesystem::path ResolveRawAssetPath(const std::filesystem::path& path)
	{
		if (path.empty() || path.is_absolute())
			return path;
		return VirtualFileSystem::GetVirtualPath(path);
	}

}
