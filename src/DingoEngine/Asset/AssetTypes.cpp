#include "depch.h"
#include "DingoEngine/Asset/AssetTypes.h"
#include "DingoEngine/Core/PathText.h"

#include <algorithm>
#include <cctype>

namespace Dingo
{

	const char* ToString(AssetType type)
	{
		switch (type)
		{
			case AssetType::None:      return "None";
			case AssetType::Texture2D: return "Texture2D";
			case AssetType::Shader:    return "Shader";
			case AssetType::Model:     return "Model";
			case AssetType::Font:      return "Font";
			case AssetType::AudioClip: return "AudioClip";
			case AssetType::Environment: return "Environment";
			case AssetType::Prefab:    return "Prefab";
			case AssetType::IrradianceVolume: return "IrradianceVolume";
			case AssetType::ColourLut: return "ColourLut";
		}
		return "Unknown";
	}

	const char* ToString(AssetState state)
	{
		switch (state)
		{
			case AssetState::Unloaded:  return "Unloaded";
			case AssetState::Queued:    return "Queued";
			case AssetState::Loading:   return "Loading";
			case AssetState::Ready:     return "Ready";
			case AssetState::Failed:    return "Failed";
			case AssetState::Reloading: return "Reloading";
		}
		return "Unknown";
	}

	AssetType AssetTypeFromExtension(const std::filesystem::path& extension)
	{
		std::string ext = Internal::PathToUtf8(extension);
		std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

		if (ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".tga" || ext == ".bmp")
			return AssetType::Texture2D;
		if (ext == ".glsl" || ext == ".shader")
			return AssetType::Shader;
		if (ext == ".obj" || ext == ".gltf" || ext == ".glb" || ext == ".fbx")
			return AssetType::Model;
		if (ext == ".ttf" || ext == ".otf")
			return AssetType::Font;
		if (ext == ".wav" || ext == ".ogg" || ext == ".mp3")
			return AssetType::AudioClip;
		if (ext == ".hdr")
			return AssetType::Environment;
		if (ext == ".dprefab")
			return AssetType::Prefab;
		if (ext == ".dgi")
			return AssetType::IrradianceVolume;
		if (ext == ".cube")
			return AssetType::ColourLut;

		return AssetType::None;
	}

}
