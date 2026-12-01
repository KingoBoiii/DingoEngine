#pragma once

#include <filesystem>

namespace Dingo
{
	class Shader;
}

namespace Dingo::Internal
{

	// Engine-internal. Hot-reloads a file-backed shader no AssetManager owns (the engine's own
	// built-in shaders) on the manager's poll, whenever hot-reload is enabled, through the Core file
	// watch registry. The list outlives any one manager, so a renderer can register before the
	// AssetManager exists; it must unwatch before destroying the shader. Inline-source shaders are
	// ignored.
	void WatchUnmanagedShader(Shader* shader);
	void UnwatchUnmanagedShader(Shader* shader);

	// A shader also changes when a file it #includes does, so it is watched by the newest of them.
	// A missing shader file reads as the epoch, as does a packed one, so hot reload never fires for it.
	std::filesystem::file_time_type ReadShaderWriteTime(const Shader* shader, const std::filesystem::path& path);

}
