#include "depch.h"
#include "DingoEngine/Graphics/UnmanagedShaderWatch.h"
#include "DingoEngine/Core/FileWatch.h"
#include "DingoEngine/Core/VirtualFileSystem.h"
#include "DingoEngine/Graphics/Shader.h"

#include <algorithm>

namespace Dingo::Internal
{

	std::filesystem::file_time_type ReadShaderWriteTime(const Shader* shader, const std::filesystem::path& path)
	{
		const auto readWriteTime = [](const std::filesystem::path& file)
		{
			return VirtualFileSystem::GetWriteTime(file).value_or(std::filesystem::file_time_type{});
		};

		const std::filesystem::file_time_type own = readWriteTime(path);
		if (!shader || own == std::filesystem::file_time_type{})
			return own;

		std::filesystem::file_time_type newest = own;
		for (const std::filesystem::path& included : shader->GetIncludedFiles())
			newest = std::max(newest, readWriteTime(included));
		return newest;
	}

	void WatchUnmanagedShader(Shader* shader)
	{
		if (!shader || shader->GetParams().FilePath.empty())
			return;

		FileWatch watch;
		watch.Owner = shader;
		watch.Path = shader->GetParams().FilePath;
		watch.ReadStamp = [shader] { return ReadShaderWriteTime(shader, shader->GetParams().FilePath); };
		watch.OnChanged = [shader] { shader->Reload(); };
		AddFileWatch(std::move(watch));
	}

	void UnwatchUnmanagedShader(Shader* shader)
	{
		RemoveFileWatch(shader);
	}

}
