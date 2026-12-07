#include "depch.h"
#include "DingoEngine/Core/FileReaders.h"
#include "DingoEngine/Asset/AssetManager.h"
#include "DingoEngine/Core/PathText.h"

#include "DingoEngine/Asset/AssetManagerData.h"
#include "DingoEngine/Core/FileSystem.h"
#include "DingoEngine/Core/FileWatch.h"
#include "DingoEngine/Core/CrashHandler.h"
#include "DingoEngine/Core/Platform.h"
#include "DingoEngine/Core/VirtualFileSystem.h"
#include "DingoEngine/Graphics/GraphicsDevice.h"
#include "DingoEngine/Graphics/Texture.h"
#include "DingoEngine/Graphics/ColourGrade.h"
#include "DingoEngine/Graphics/Shader.h"
#include "DingoEngine/Graphics/UnmanagedShaderWatch.h"
#include "DingoEngine/Graphics/Model.h"
#include "DingoEngine/Graphics/Font.h"
#include "DingoEngine/Graphics/Environment.h"
#include "DingoEngine/Graphics/EnvironmentAccess.h"
#include "DingoEngine/Graphics/EnvironmentLayout.h"
#include "DingoEngine/Graphics/IrradianceVolume.h"
#include "DingoEngine/Graphics/IrradianceVolumeAccess.h"
#include "DingoEngine/Asset/Prefab.h"
#include "DingoEngine/Asset/PrefabAccess.h"
#include "DingoEngine/Audio/AudioEngine.h"

#include <algorithm>
#include <cctype>
#include <span>

namespace Dingo
{

	using Internal::AssetManagerData;
	using Internal::AsyncJob;
	using Internal::AsyncResult;
	using Internal::CompanionWatch;

	namespace Utils
	{

		// Shader and font names end up in cache-file names (.cache/shaders/<name>_*.spv,
		// .cache/fonts/...), so path separators must not survive into them.
		static std::string SanitizeAssetName(const std::filesystem::path& relativePath)
		{
			std::string name = Internal::PathToGenericUtf8(relativePath);
			for (char& c : name)
			{
				if (c == '/' || c == '\\' || c == ':')
					c = '_';
			}
			return name;
		}

		// NTFS is case-insensitive: without folding, "Textures/Player.png" and
		// "textures/player.png" would each get their own handle, GPU texture and hot-reload
		// watch for one file, and FindByPath would miss. Elsewhere the two are genuinely
		// different files.
		static std::string FoldPathCase(std::string key)
		{
#ifdef DE_PLATFORM_WINDOWS
			std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
#endif
			return key;
		}

		static bool PathPrefixMatches(std::string_view path, std::string_view prefix)
		{
			if (path.size() <= prefix.size() || prefix.empty())
				return false;
			if (path[prefix.size()] != '/')
				return false;

			const std::string_view head = path.substr(0, prefix.size());
#ifdef DE_PLATFORM_WINDOWS
			return std::equal(head.begin(), head.end(), prefix.begin(), [](unsigned char l, unsigned char r) { return std::tolower(l) == std::tolower(r); });
#else
			return head == prefix;
#endif
		}

		// A packed file has no write time and reads as the epoch, like a missing one, so hot reload
		// never fires for it.
		static std::filesystem::file_time_type ReadWriteTime(const std::filesystem::path& path)
		{
			return VirtualFileSystem::GetWriteTime(path).value_or(std::filesystem::file_time_type{});
		}

		static void StampWriteTime(Internal::AssetRecord& metadata, const std::filesystem::path& absolutePath)
		{
			metadata.LastWriteTime = ReadWriteTime(absolutePath);
		}

		// For a file that isn't a shader, pass a null shader.
		static bool ConsumeSettledWrite(const Shader* shader, const std::filesystem::path& path, std::filesystem::file_time_type& lastWriteTime, std::filesystem::file_time_type& pendingWriteTime)
		{
			const std::filesystem::file_time_type writeTime = Internal::ReadShaderWriteTime(shader, path);
			if (writeTime == std::filesystem::file_time_type{})
			{
				pendingWriteTime = {};
				return false;
			}
			return Internal::ConsumeSettledStamp(writeTime, lastWriteTime, pendingWriteTime);
		}

		static TextureParams MakeTextureParams(const std::string& debugName, uint32_t width, uint32_t height, uint32_t channels, const uint8_t* pixels)
		{
			return TextureParams()
				.SetDebugName(debugName)
				.SetWidth(width)
				.SetHeight(height)
				.SetDimension(TextureDimension::Texture2D)
				.SetFormat(TextureFormat::RGBA8_UNORM)
				.SetIsRenderTarget(false)
				.SetInitialData(pixels);
		}

		template<typename T>
		static void DestroyFrom(std::unordered_map<AssetHandle, T*>& assets, AssetHandle handle)
		{
			auto it = assets.find(handle);
			if (it == assets.end())
				return;

			it->second->Destroy();
			delete it->second;
			assets.erase(it);
		}

		template<typename T>
		static void DestroyAll(std::unordered_map<AssetHandle, T*>& assets)
		{
			for (auto& [handle, asset] : assets)
			{
				asset->Destroy();
				delete asset;
			}
			assets.clear();
		}

	}

	// What an in-place refresh did, which decides whether the caller may commit a new
	// write-time stamp: a refresh that kept the previous contents must not, or the edit
	// that failed to load becomes invisible to every later poll.
	enum class RefreshResult
	{
		NotLoaded,		// nothing loaded to refresh - the caller has to load instead
		KeptPrevious,	// refresh failed; the previously loaded object keeps serving
		Refreshed
	};

	// Everything type-specific about an asset, in one row per AssetType. A null slot is
	// the answer "this type does not do that": no Load, no in-place refresh, no worker
	// decode. SupportsInPlaceReload is read straight off ReloadInPlace, so the public
	// promise and the implementation cannot drift apart.
	// A file a type's load reads beside the asset's own, watched with it, and what a change to it
	// alone refreshes (ReloadInPlace when null).
	struct CompanionFile
	{
		const char* Extension = nullptr;
		RefreshResult (*Reload)(AssetManagerData&, const Internal::AssetRecord&) = nullptr;
	};

	static RefreshResult ReloadModelEvents(AssetManagerData& data, const Internal::AssetRecord& metadata);
	static RefreshResult ReloadModelRagdollRecipes(AssetManagerData& data, const Internal::AssetRecord& metadata);

	static constexpr CompanionFile s_ModelCompanions[] = {
		{ ".events", &ReloadModelEvents },
		{ ".ragdoll", &ReloadModelRagdollRecipes },
	};

	struct AssetTypePolicy
	{
		AssetType Type = AssetType::None;

		// Creates the object and stores it; the caller owns stamping and the state flip.
		bool (*Load)(AssetManagerData&, const Internal::AssetRecord&) = nullptr;
		// Refreshes the loaded object's contents without replacing it, so pointers already
		// handed out stay valid. Null for types that can only be destroyed and recreated.
		RefreshResult (*ReloadInPlace)(AssetManagerData&, const Internal::AssetRecord&) = nullptr;
		void (*Unload)(AssetManagerData&, AssetHandle) = nullptr;
		bool (*IsLoaded)(const AssetManagerData&, AssetHandle) = nullptr;
		// Decode runs on the loader thread and must touch nothing beyond the audio engine
		// pointer, which is fixed for the manager's lifetime - all registry and asset-map
		// state stays main-thread-owned. Publish applies the payload in the main-thread
		// pump. Both null for types that load synchronously.
		void (*Decode)(AssetManagerData&, const AsyncJob&, AsyncResult&) = nullptr;
		void (*Publish)(AssetManagerData&, AsyncResult&) = nullptr;

		bool HotReloadWatched = false;
		// The load creates GPU resources, so it can't succeed without a graphics device (a headless app).
		bool NeedsGraphicsDevice = false;
		// At most 32: PollHotReload tracks which changed in a bit mask.
		std::span<const CompanionFile> Companions;
	};

	// Through the VFS so a packed .dprefab loads like a loose one.
	static Prefab* ParsePrefab(const Internal::AssetRecord& metadata)
	{
		const std::string name = Internal::PathToGenericUtf8(metadata.FilePath);
		const std::optional<std::vector<uint8_t>> bytes = VirtualFileSystem::ReadBytes(metadata.AbsolutePath);
		if (!bytes)
		{
			DE_CORE_ERROR("AssetManager: cannot read Prefab '{}'.", name);
			return nullptr;
		}

		std::string error;
		std::optional<SaveData> tree = SaveData::FromJson(std::string_view(reinterpret_cast<const char*>(bytes->data()), bytes->size()), &error);
		if (!tree)
		{
			DE_CORE_ERROR("AssetManager: Prefab '{}' is not valid JSON: {}", name, error);
			return nullptr;
		}

		Prefab* prefab = Prefab::Create(std::move(*tree), name, &error);
		if (!prefab)
			DE_CORE_ERROR("AssetManager: Prefab '{}' is not a prefab file: {}", name, error);
		return prefab;
	}

	static const AssetTypePolicy& PolicyFor(AssetType type)
	{
		// Indexed by AssetType, so row 0 is None: every slot null, which is the same
		// "nothing to do" path the per-type switches used to reach via `default`.
		static const AssetTypePolicy s_Policies[] =
		{
			{
				.Type = AssetType::None
			},
			{
				.Type = AssetType::Texture2D,
				.Load = [](AssetManagerData& data, const Internal::AssetRecord& metadata) -> bool
				{
					Texture* texture = Texture::CreateFromFile(metadata.AbsolutePath, Internal::PathToGenericUtf8(metadata.FilePath));
					if (!texture)
						return false;

					data.Textures[metadata.Handle] = texture;
					return true;
				},
				.ReloadInPlace = [](AssetManagerData& data, const Internal::AssetRecord& metadata) -> RefreshResult
				{
					auto it = data.Textures.find(metadata.Handle);
					if (it == data.Textures.end())
						return RefreshResult::NotLoaded;

					uint32_t width = 0, height = 0, channels = 0;
					const uint8_t* pixels = Internal::ReadImage(metadata.AbsolutePath, &width, &height, &channels, true, true);
					if (!pixels)
					{
						// Keep serving the currently loaded image, as a failed hot-reload does.
						DE_CORE_ERROR("AssetManager: reload failed for Texture2D '{}' - keeping the loaded version.", Internal::PathToGenericUtf8(metadata.FilePath));
						return RefreshResult::KeptPrevious;
					}

					it->second->Reinitialize(Utils::MakeTextureParams(Internal::PathToGenericUtf8(metadata.FilePath), width, height, channels, pixels));
					Internal::FreeImage(pixels);
					return RefreshResult::Refreshed;
				},
				.Unload = [](AssetManagerData& data, AssetHandle handle) { Utils::DestroyFrom(data.Textures, handle); },
				.IsLoaded = [](const AssetManagerData& data, AssetHandle handle) -> bool { return data.Textures.contains(handle); },
				.Decode = [](AssetManagerData&, const AsyncJob& job, AsyncResult& result)
				{
					uint32_t width = 0, height = 0, channels = 0;
					result.Pixels = Internal::ReadImage(job.AbsolutePath, &width, &height, &channels, true, true);
					result.Width = width;
					result.Height = height;
					result.Channels = channels;
					result.Success = result.Pixels != nullptr;
				},
				.Publish = [](AssetManagerData& data, AsyncResult& result)
				{
					const TextureParams textureParams = Utils::MakeTextureParams(result.DebugName, result.Width, result.Height, result.Channels, result.Pixels);

					auto existing = data.Textures.find(result.Handle);
					if (existing != data.Textures.end())
					{
						// Hot-reload: swap the contents inside the same object so every
						// Texture* held by game code keeps working.
						existing->second->Reinitialize(textureParams);
					}
					else
					{
						if (Texture* texture = Texture::Create(textureParams))
							data.Textures[result.Handle] = texture;
					}
				},
				.HotReloadWatched = true,
				.NeedsGraphicsDevice = true
			},
			{
				.Type = AssetType::Shader,
				.Load = [](AssetManagerData& data, const Internal::AssetRecord& metadata) -> bool
				{
					// With a device, Shader::Create never returns nullptr - a failed compile/read
					// yields an object with no program, detected via IsValid().
					Shader* shader = Shader::CreateFromFile(Utils::SanitizeAssetName(metadata.FilePath), metadata.AbsolutePath);
					if (shader && !shader->IsValid())
					{
						shader->Destroy();
						delete shader;
						shader = nullptr;
					}
					if (!shader)
						return false;

					data.Shaders[metadata.Handle] = shader;
					return true;
				},
				.ReloadInPlace = [](AssetManagerData& data, const Internal::AssetRecord& metadata) -> RefreshResult
				{
					auto it = data.Shaders.find(metadata.Handle);
					if (it == data.Shaders.end())
						return RefreshResult::NotLoaded;

					it->second->Reload(); // keeps the previous program on a compile error
					return RefreshResult::Refreshed;
				},
				.Unload = [](AssetManagerData& data, AssetHandle handle) { Utils::DestroyFrom(data.Shaders, handle); },
				.IsLoaded = [](const AssetManagerData& data, AssetHandle handle) -> bool { return data.Shaders.contains(handle); },
				.HotReloadWatched = true,
				.NeedsGraphicsDevice = true
			},
			{
				.Type = AssetType::Model,
				.Load = [](AssetManagerData& data, const Internal::AssetRecord& metadata) -> bool
				{
					auto params = data.ModelParams.find(metadata.Handle);
					Model* model = Model::LoadFromFile(metadata.AbsolutePath, params != data.ModelParams.end() ? params->second : ModelLoadParams());
					if (!model)
						return false;

					data.Models[metadata.Handle] = model;
					return true;
				},
				.ReloadInPlace = [](AssetManagerData& data, const Internal::AssetRecord& metadata) -> RefreshResult
				{
					auto it = data.Models.find(metadata.Handle);
					if (it == data.Models.end())
						return RefreshResult::NotLoaded;

					// Model::Reload has logged why the file didn't load.
					if (!it->second->Reload())
					{
						DE_CORE_WARN("AssetManager: keeping the loaded version of Model '{}'.", Internal::PathToGenericUtf8(metadata.FilePath));
						return RefreshResult::KeptPrevious;
					}
					return RefreshResult::Refreshed;
				},
				.Unload = [](AssetManagerData& data, AssetHandle handle) { Utils::DestroyFrom(data.Models, handle); },
				.IsLoaded = [](const AssetManagerData& data, AssetHandle handle) -> bool { return data.Models.contains(handle); },
				.HotReloadWatched = true,
				.Companions = s_ModelCompanions
			},
			{
				.Type = AssetType::Font,
				.Load = [](AssetManagerData& data, const Internal::AssetRecord& metadata) -> bool
				{
					FontParams fontParams;
					fontParams.Name = Utils::SanitizeAssetName(metadata.FilePath);

					Font* font = Font::Create(metadata.AbsolutePath, fontParams);
					if (!font)
						return false;

					data.Fonts[metadata.Handle] = font;
					return true;
				},
				.Unload = [](AssetManagerData& data, AssetHandle handle) { Utils::DestroyFrom(data.Fonts, handle); },
				.IsLoaded = [](const AssetManagerData& data, AssetHandle handle) -> bool { return data.Fonts.contains(handle); },
				.NeedsGraphicsDevice = true
			},
			{
				.Type = AssetType::AudioClip,
				.Load = [](AssetManagerData& data, const Internal::AssetRecord& metadata) -> bool
				{
					DE_CORE_ASSERT(data.Audio, "AssetManager has no audio engine - cannot load audio clips");
					std::shared_ptr<AudioClip> clip = data.Audio->LoadClip(metadata.AbsolutePath);
					if (!clip)
						return false;

					data.AudioClips[metadata.Handle] = std::move(clip);
					return true;
				},
				.Unload = [](AssetManagerData& data, AssetHandle handle) { data.AudioClips.erase(handle); },
				.IsLoaded = [](const AssetManagerData& data, AssetHandle handle) -> bool { return data.AudioClips.contains(handle); },
				.Decode = [](AssetManagerData& data, const AsyncJob& job, AsyncResult& result)
				{
					result.Clip = data.Audio->LoadClip(job.AbsolutePath);
					result.Success = result.Clip != nullptr;
				},
				.Publish = [](AssetManagerData& data, AsyncResult& result)
				{
					data.AudioClips[result.Handle] = std::move(result.Clip);
				}
			},
			{
				.Type = AssetType::Environment,
				.Load = [](AssetManagerData& data, const Internal::AssetRecord& metadata) -> bool
				{
					Environment* environment = Environment::Create(EnvironmentParams().SetPath(metadata.AbsolutePath).SetDebugName(Internal::PathToGenericUtf8(metadata.FilePath)));
					if (!environment)
						return false;

					data.Environments[metadata.Handle] = environment;
					return true;
				},
				.ReloadInPlace = [](AssetManagerData& data, const Internal::AssetRecord& metadata) -> RefreshResult
				{
					auto it = data.Environments.find(metadata.Handle);
					if (it == data.Environments.end())
						return RefreshResult::NotLoaded;

					std::vector<uint16_t> halves;
					uint32_t width = 0, height = 0;
					if (!Internal::EnvironmentAccess::DecodeHdr(metadata.AbsolutePath, halves, width, height)
						|| !Internal::EnvironmentAccess::Reload(it->second, std::move(halves), width, height, Internal::ChooseEnvironmentFaceSize(width, 0)))
					{
						DE_CORE_ERROR("AssetManager: reload failed for Environment '{}' - keeping the loaded version.", Internal::PathToGenericUtf8(metadata.FilePath));
						return RefreshResult::KeptPrevious;
					}
					return RefreshResult::Refreshed;
				},
				.Unload = [](AssetManagerData& data, AssetHandle handle)
				{
					auto it = data.Environments.find(handle);
					if (it == data.Environments.end())
						return;
					delete it->second;
					data.Environments.erase(it);
				},
				.IsLoaded = [](const AssetManagerData& data, AssetHandle handle) -> bool { return data.Environments.contains(handle); },
				.Decode = [](AssetManagerData&, const AsyncJob& job, AsyncResult& result)
				{
					result.Success = Internal::EnvironmentAccess::DecodeHdr(job.AbsolutePath, result.HalfPixels, result.Width, result.Height);
				},
				.Publish = [](AssetManagerData& data, AsyncResult& result)
				{
					const uint32_t faceSize = Internal::ChooseEnvironmentFaceSize(result.Width, 0);
					auto existing = data.Environments.find(result.Handle);
					if (existing != data.Environments.end())
					{
						if (!Internal::EnvironmentAccess::Reload(existing->second, std::move(result.HalfPixels), result.Width, result.Height, faceSize))
							DE_CORE_ERROR("AssetManager: reload failed for Environment '{}' - keeping the loaded version.", result.DebugName);
					}
					else if (Environment* environment = Internal::EnvironmentAccess::Create(std::move(result.HalfPixels), result.Width, result.Height, faceSize, result.DebugName))
						data.Environments[result.Handle] = environment;
				},
				.HotReloadWatched = true,
				.NeedsGraphicsDevice = true
			},
			{
				.Type = AssetType::Prefab,
				.Load = [](AssetManagerData& data, const Internal::AssetRecord& metadata) -> bool
				{
					Prefab* prefab = ParsePrefab(metadata);
					if (!prefab)
						return false;

					data.Prefabs[metadata.Handle] = prefab;
					return true;
				},
				.ReloadInPlace = [](AssetManagerData& data, const Internal::AssetRecord& metadata) -> RefreshResult
				{
					auto it = data.Prefabs.find(metadata.Handle);
					if (it == data.Prefabs.end())
						return RefreshResult::NotLoaded;

					Prefab* reloaded = ParsePrefab(metadata);
					if (!reloaded)
					{
						DE_CORE_WARN("AssetManager: keeping the loaded version of Prefab '{}'.", Internal::PathToGenericUtf8(metadata.FilePath));
						return RefreshResult::KeptPrevious;
					}

					Internal::PrefabAccess::Replace(*it->second, std::move(*reloaded));
					delete reloaded;
					return RefreshResult::Refreshed;
				},
				.Unload = [](AssetManagerData& data, AssetHandle handle)
				{
					auto it = data.Prefabs.find(handle);
					if (it == data.Prefabs.end())
						return;
					delete it->second;
					data.Prefabs.erase(it);
				},
				.IsLoaded = [](const AssetManagerData& data, AssetHandle handle) -> bool { return data.Prefabs.contains(handle); },
				.HotReloadWatched = true
			},
			{
				.Type = AssetType::IrradianceVolume,
				.Load = [](AssetManagerData& data, const Internal::AssetRecord& metadata) -> bool
				{
					const std::optional<IrradianceVolumeData> volumeData = IrradianceVolumeData::Load(metadata.AbsolutePath);
					if (!volumeData)
						return false;

					IrradianceVolume* volume = IrradianceVolume::Create(*volumeData);
					if (!volume)
						return false;

					data.IrradianceVolumes[metadata.Handle] = volume;
					return true;
				},
				.ReloadInPlace = [](AssetManagerData& data, const Internal::AssetRecord& metadata) -> RefreshResult
				{
					auto it = data.IrradianceVolumes.find(metadata.Handle);
					if (it == data.IrradianceVolumes.end())
						return RefreshResult::NotLoaded;

					const std::optional<IrradianceVolumeData> volumeData = IrradianceVolumeData::Load(metadata.AbsolutePath);
					if (!volumeData || !Internal::IrradianceVolumeAccess::Reload(it->second, *volumeData))
					{
						DE_CORE_ERROR("AssetManager: reload failed for IrradianceVolume '{}' - keeping the loaded version.", Internal::PathToGenericUtf8(metadata.FilePath));
						return RefreshResult::KeptPrevious;
					}
					return RefreshResult::Refreshed;
				},
				.Unload = [](AssetManagerData& data, AssetHandle handle)
				{
					auto it = data.IrradianceVolumes.find(handle);
					if (it == data.IrradianceVolumes.end())
						return;
					delete it->second;
					data.IrradianceVolumes.erase(it);
				},
				.IsLoaded = [](const AssetManagerData& data, AssetHandle handle) -> bool { return data.IrradianceVolumes.contains(handle); },
				.Decode = [](AssetManagerData&, const AsyncJob& job, AsyncResult& result)
				{
					result.Volume = IrradianceVolumeData::Load(job.AbsolutePath);
					result.Success = result.Volume.has_value();
				},
				.Publish = [](AssetManagerData& data, AsyncResult& result)
				{
					auto existing = data.IrradianceVolumes.find(result.Handle);
					if (existing != data.IrradianceVolumes.end())
					{
						if (!Internal::IrradianceVolumeAccess::Reload(existing->second, *result.Volume))
							DE_CORE_ERROR("AssetManager: reload failed for IrradianceVolume '{}' - keeping the loaded version.", result.DebugName);
					}
					else if (IrradianceVolume* volume = IrradianceVolume::Create(*result.Volume))
						data.IrradianceVolumes[result.Handle] = volume;
				},
				.HotReloadWatched = true,
				.NeedsGraphicsDevice = true
			},
			{
				.Type = AssetType::ColourLut,
				.Load = [](AssetManagerData& data, const Internal::AssetRecord& metadata) -> bool
				{
					Texture* lut = Texture::CreateColourLutFromFile(metadata.AbsolutePath, Internal::PathToGenericUtf8(metadata.FilePath));
					if (!lut)
						return false;

					data.ColourLuts[metadata.Handle] = lut;
					return true;
				},
				.ReloadInPlace = [](AssetManagerData& data, const Internal::AssetRecord& metadata) -> RefreshResult
				{
					auto it = data.ColourLuts.find(metadata.Handle);
					if (it == data.ColourLuts.end())
						return RefreshResult::NotLoaded;

					std::string error;
					const std::optional<Internal::LutData> lut = Internal::ReadColourLutFile(metadata.AbsolutePath, error);
					if (!lut)
					{
						DE_CORE_ERROR("AssetManager: reload failed for ColourLut '{}': {} - keeping the loaded version.", Internal::PathToGenericUtf8(metadata.FilePath), error);
						return RefreshResult::KeptPrevious;
					}
					it->second->Reinitialize(Internal::MakeColourLutParams(*lut, Internal::PathToGenericUtf8(metadata.FilePath)));
					return RefreshResult::Refreshed;
				},
				.Unload = [](AssetManagerData& data, AssetHandle handle) { Utils::DestroyFrom(data.ColourLuts, handle); },
				.IsLoaded = [](const AssetManagerData& data, AssetHandle handle) -> bool { return data.ColourLuts.contains(handle); },
				.Decode = [](AssetManagerData&, const AsyncJob& job, AsyncResult& result)
				{
					std::string error;
					result.Lut = Internal::ReadColourLutFile(job.AbsolutePath, error);
					result.Success = result.Lut.has_value();
					if (!result.Success)
						DE_CORE_ERROR("AssetManager: ColourLut '{}': {}", result.DebugName, error);
				},
				.Publish = [](AssetManagerData& data, AsyncResult& result)
				{
					const TextureParams params = Internal::MakeColourLutParams(*result.Lut, result.DebugName);
					auto existing = data.ColourLuts.find(result.Handle);
					if (existing != data.ColourLuts.end())
						existing->second->Reinitialize(params);
					else if (Texture* lut = Texture::Create(params))
						data.ColourLuts[result.Handle] = lut;
				},
				.HotReloadWatched = true,
				.NeedsGraphicsDevice = true
			}
		};

		// Indexed by AssetType, so a missing row would silently serve the None row (no load,
		// no unload, no in-place reload) in every build. Caught here at compile time instead.
		static_assert(std::size(s_Policies) == static_cast<std::size_t>(AssetType::Count),
			"AssetManager: s_Policies needs exactly one row per AssetType, in AssetType order");

		const std::size_t index = static_cast<std::size_t>(type);
		if (index >= std::size(s_Policies))
			return s_Policies[0];

		DE_CORE_ASSERT(s_Policies[index].Type == type, "AssetManager: policy rows must be listed in AssetType order");
		return s_Policies[index];
	}

	// The relative path a registration is stored under, with its original casing kept for
	// display and for the shader/font cache names. An absolute path under the asset root is
	// folded back to its relative spelling so both spellings share one registration.
	static std::filesystem::path NormalizeRelativePath(const AssetManagerData& data, const std::filesystem::path& path)
	{
		std::string generic = Internal::PathToGenericUtf8(path.lexically_normal());
		const std::string root = Internal::PathToGenericUtf8(data.RootDirectory);

		if (Utils::PathPrefixMatches(generic, root))
			generic.erase(0, root.size() + 1);

		return std::filesystem::path(std::u8string(generic.begin(), generic.end()));
	}

	// The canonical registry/lookup key for a path: the relative form above, case-folded on
	// filesystems that ignore case.
	static std::string NormalizePathKey(const AssetManagerData& data, const std::filesystem::path& path)
	{
		return Utils::FoldPathCase(Internal::PathToGenericUtf8(NormalizeRelativePath(data, path)));
	}

	static RefreshResult ReloadModelEvents(AssetManagerData& data, const Internal::AssetRecord& metadata)
	{
		auto it = data.Models.find(metadata.Handle);
		if (it == data.Models.end())
			return RefreshResult::NotLoaded;
		return it->second->ReloadEvents() ? RefreshResult::Refreshed : RefreshResult::KeptPrevious;
	}

	static RefreshResult ReloadModelRagdollRecipes(AssetManagerData& data, const Internal::AssetRecord& metadata)
	{
		auto it = data.Models.find(metadata.Handle);
		if (it == data.Models.end())
			return RefreshResult::NotLoaded;
		return it->second->ReloadRagdollRecipes() ? RefreshResult::Refreshed : RefreshResult::KeptPrevious;
	}

	static void StampCompanion(AssetManagerData& data, const Internal::AssetRecord& metadata)
	{
		const AssetTypePolicy& policy = PolicyFor(metadata.Type);
		if (policy.Companions.empty())
			return;

		std::vector<CompanionWatch>& watches = data.Companions[metadata.Handle];
		watches.resize(policy.Companions.size());
		for (size_t i = 0; i < watches.size(); ++i)
		{
			CompanionWatch& watch = watches[i];
			watch.Path = metadata.AbsolutePath;
			watch.Path.replace_extension(policy.Companions[i].Extension);
			watch.LastWriteTime = Utils::ReadWriteTime(watch.Path);
			watch.PendingWriteTime = {};
			watch.Pending = false;
		}
	}

	// One bit per policy companion whose file settled into a new write time.
	static uint32_t CompanionsChanged(AssetManagerData& data, AssetHandle handle)
	{
		auto it = data.Companions.find(handle);
		if (it == data.Companions.end())
			return 0;

		uint32_t changed = 0;
		for (size_t i = 0; i < it->second.size(); ++i)
		{
			// A missing file reads as the epoch, so adding or deleting one counts as a change. Like any
			// other, it must be seen twice: an editor that saves by delete and rename is caught in the gap.
			CompanionWatch& watch = it->second[i];
			const std::filesystem::file_time_type writeTime = Utils::ReadWriteTime(watch.Path);
			if (writeTime == watch.LastWriteTime)
			{
				watch.Pending = false;
				continue;
			}
			if (!watch.Pending || watch.PendingWriteTime != writeTime)
			{
				watch.Pending = true;
				watch.PendingWriteTime = writeTime;
				continue;
			}

			watch.Pending = false;
			watch.LastWriteTime = writeTime;
			changed |= 1u << i;
		}
		return changed;
	}

	static const Shader* FindLoadedShader(const AssetManagerData& data, const Internal::AssetRecord& metadata)
	{
		if (metadata.Type != AssetType::Shader)
			return nullptr;
		auto it = data.Shaders.find(metadata.Handle);
		return it != data.Shaders.end() ? it->second : nullptr;
	}

	static void StampWatchedWriteTime(const AssetManagerData& data, Internal::AssetRecord& metadata)
	{
		metadata.LastWriteTime = Internal::ReadShaderWriteTime(FindLoadedShader(data, metadata), metadata.AbsolutePath);
	}

	static bool RefuseWithoutGraphicsDevice(Internal::AssetRecord& metadata)
	{
		if (Internal::HasGraphicsDevice() || !PolicyFor(metadata.Type).NeedsGraphicsDevice)
			return false;

		DE_CORE_ERROR("AssetManager: can't load {} '{}': a headless app has no GPU.", ToString(metadata.Type), Internal::PathToGenericUtf8(metadata.FilePath));
		metadata.State = AssetState::Failed;
		return true;
	}

	static bool LoadInternal(AssetManagerData& data, Internal::AssetRecord& metadata)
	{
		if (RefuseWithoutGraphicsDevice(metadata))
			return false;

		const AssetTypePolicy& policy = PolicyFor(metadata.Type);
		StampCompanion(data, metadata);
		if (policy.Load && (*policy.Load)(data, metadata))
		{
			StampWatchedWriteTime(data, metadata);
			metadata.State = AssetState::Ready;
			return true;
		}

		DE_CORE_ERROR("AssetManager: failed to load {} '{}'.", ToString(metadata.Type), Internal::PathToUtf8(metadata.AbsolutePath));
		metadata.State = AssetState::Failed;
		return false;
	}

	// False only for an invalid handle. Params for a non-model are ignored with a warning.
	static bool SetModelParams(AssetManagerData& data, AssetHandle handle, const ModelLoadParams& params)
	{
		if (!IsValidAssetHandle(handle))
			return false;

		const Internal::AssetRecord& metadata = data.Registry.at(handle);
		if (metadata.Type != AssetType::Model)
		{
			DE_CORE_WARN("AssetManager: ModelLoadParams ignored for {} '{}'.", ToString(metadata.Type), Internal::PathToGenericUtf8(metadata.FilePath));
			return true;
		}

		auto existing = data.ModelParams.find(handle);
		const ModelLoadParams current = existing != data.ModelParams.end() ? existing->second : ModelLoadParams();
		if (current == params)
			return true;

		if (metadata.State != AssetState::Unloaded && metadata.State != AssetState::Failed)
		{
			DE_CORE_WARN("AssetManager: Model '{}' is already loaded with other ModelLoadParams, which it keeps; Remove it first to change them.",
				Internal::PathToGenericUtf8(metadata.FilePath));
			return true;
		}

		if (params == ModelLoadParams())
			data.ModelParams.erase(handle);
		else
			data.ModelParams[handle] = params;
		return true;
	}

	// Refreshes a loaded asset's contents without replacing the object. False when the type
	// has no in-place path (the caller then destroys and recreates), which is the same policy
	// slot SupportsInPlaceReload reports.
	static bool ReloadInPlace(AssetManagerData& data, Internal::AssetRecord& metadata)
	{
		const AssetTypePolicy& policy = PolicyFor(metadata.Type);
		if (!policy.ReloadInPlace)
			return false;

		const RefreshResult result = (*policy.ReloadInPlace)(data, metadata);
		if (result == RefreshResult::NotLoaded)
			return false;

		if (result == RefreshResult::Refreshed)
		{
			StampWatchedWriteTime(data, metadata);
			StampCompanion(data, metadata);
		}

		return true;
	}

	static void UnloadInternal(AssetManagerData& data, const Internal::AssetRecord& metadata)
	{
		const AssetTypePolicy& policy = PolicyFor(metadata.Type);
		if (policy.Unload)
			(*policy.Unload)(data, metadata.Handle);

		data.Registry.at(metadata.Handle).State = AssetState::Unloaded;
	}

	static void QueueDecodeJob(AssetManagerData& data, const Internal::AssetRecord& metadata, bool isReload)
	{
		AsyncJob job;
		job.Handle = metadata.Handle;
		job.Type = metadata.Type;
		job.AbsolutePath = metadata.AbsolutePath;
		job.DebugName = Internal::PathToGenericUtf8(metadata.FilePath);
		job.IsReload = isReload;
		{
			std::scoped_lock lock(data.JobMutex);
			data.Jobs.push_back(std::move(job));
		}
		data.JobCV.notify_one();
	}

	static void WorkerLoop(AssetManagerData& data)
	{
		for (;;)
		{
			AsyncJob job;
			{
				std::unique_lock lock(data.JobMutex);
				data.JobCV.wait(lock, [&data] { return data.StopWorker || !data.Jobs.empty(); });
				if (data.StopWorker)
					return;

				job = std::move(data.Jobs.front());
				data.Jobs.pop_front();
			}

			if (Internal::CrashHandler::ProbeFunction probe = Internal::CrashHandler::TakeProbe(Internal::CrashHandler::ProbeThread::AssetWorker))
				probe();

			AsyncResult result;
			result.Handle = job.Handle;
			result.Type = job.Type;
			result.DebugName = std::move(job.DebugName);
			result.IsReload = job.IsReload;

			// An exception escaping a thread function is a hard process kill, with no log line
			// and no chance to mark the asset Failed. The decoders reach std::filesystem
			// (miniaudio uses the throwing `exists` overload), which throws for a path the OS
			// rejects — a bad character or one over MAX_PATH. Route it back as a normal failure.
			try
			{
				if (const AssetTypePolicy& policy = PolicyFor(job.Type); policy.Decode)
					(*policy.Decode)(data, job, result);
			}
			catch (const std::exception& e)
			{
				result.Success = false;
				DE_CORE_ERROR("AssetManager: worker threw while decoding '{}': {}", result.DebugName, e.what());
			}
			catch (...)
			{
				result.Success = false;
				DE_CORE_ERROR("AssetManager: worker threw a non-std exception while decoding '{}'.", result.DebugName);
			}

			{
				std::scoped_lock lock(data.ResultMutex);
				data.Results.push_back(std::move(result));
			}
		}
	}

	static void FinalizeResult(AssetManagerData& data, AsyncResult& result)
	{
		auto it = data.Registry.find(result.Handle);
		// Only publish if the request is still wanted - Unload/Remove during the background
		// decode leaves a state that is neither, and the payload is discarded.
		const bool stillWanted = it != data.Registry.end()
			&& (it->second.State == AssetState::Loading || it->second.State == AssetState::Reloading);
		const AssetTypePolicy& policy = PolicyFor(result.Type);

		// Publish is what turns a payload into a loaded object, so a policy row carrying a
		// Decode without one has nowhere to put the result: count that as a failed load rather
		// than leaving the asset in flight forever with its counter already released.
		bool published = stillWanted && result.Success && policy.Publish;
		if (published)
		{
			(*policy.Publish)(data, result);
			published = policy.IsLoaded && (*policy.IsLoaded)(data, result.Handle);
			if (published)
				it->second.State = AssetState::Ready;
		}
		if (!published && stillWanted)
		{
			DE_CORE_ERROR("AssetManager: async load failed for {} '{}'.", ToString(result.Type), result.DebugName);
			// A failed hot-reload keeps serving the still-loaded previous version.
			const bool hasLoadedObject = policy.IsLoaded && (*policy.IsLoaded)(data, result.Handle);
			it->second.State = hasLoadedObject ? AssetState::Ready : AssetState::Failed;
		}

		if (result.Pixels)
			Internal::FreeImage(result.Pixels);

		if (result.IsReload)
			--data.ReloadCount;
		else
			--data.PendingCount;
	}

	static void PollHotReload(AssetManagerData& data)
	{
		// Collect the watchable handles once per pass instead of walking the whole registry
		// every tick. Handles are stable, so an entry removed mid-pass just misses its turn.
		if (data.WatchCursor >= data.WatchList.size())
		{
			data.WatchList.clear();
			for (const auto& [handle, metadata] : data.Registry)
			{
				if (PolicyFor(metadata.Type).HotReloadWatched)
					data.WatchList.push_back(handle);
			}
			data.WatchCursor = 0;
		}

		// Cap the stat() calls a single poll can make. A project with fewer watched assets
		// than the cap still gets its whole list checked every tick, so nothing about
		// detection latency changes there; only projects big enough for the syscalls to cost
		// real frame time spread the work out, and they spread it in proportion. This also
		// bounds the cost when HotReloadInterval is 0, which polls every frame.
		static constexpr std::size_t k_MaxWatchChecksPerPoll = 64;
		const std::size_t passEnd = std::min(data.WatchList.size(), data.WatchCursor + k_MaxWatchChecksPerPoll);

		for (; data.WatchCursor < passEnd; ++data.WatchCursor)
		{
			auto entry = data.Registry.find(data.WatchList[data.WatchCursor]);
			if (entry == data.Registry.end())
				continue;

			Internal::AssetRecord& metadata = entry->second;

			// Failed is watched as well as Ready: a first-load failure keeps its
			// registration precisely so fixing the file recovers it. Its write time was
			// never stamped, so the first poll fires immediately - and a file that is still
			// broken gets one attempt per edit, not one per poll, because the stamp lands
			// whether or not the reload succeeds. Anything else (including an asset with a
			// reload already in flight) is skipped.
			const bool recovering = metadata.State == AssetState::Failed;
			if (metadata.State != AssetState::Ready && !recovering)
				continue;

			if (recovering && !Internal::HasGraphicsDevice() && PolicyFor(metadata.Type).NeedsGraphicsDevice)
				continue;

			// Both are read every poll, so a save of both that settles in one poll reloads once.
			const bool changed = Utils::ConsumeSettledWrite(FindLoadedShader(data, metadata), metadata.AbsolutePath, metadata.LastWriteTime, metadata.PendingWriteTime);
			const uint32_t companionsChanged = CompanionsChanged(data, metadata.Handle);
			if (!changed && companionsChanged == 0)
				continue;

			if (recovering)
				DE_CORE_INFO("AssetManager: retrying failed {} '{}' - the file changed on disk.", ToString(metadata.Type), Internal::PathToGenericUtf8(metadata.FilePath));
			else if (changed)
				DE_CORE_INFO("AssetManager: '{}' changed on disk - hot-reloading.", Internal::PathToGenericUtf8(metadata.FilePath));
			else
			{
				const std::vector<CompanionWatch>& watches = data.Companions.at(metadata.Handle);
				for (size_t i = 0; i < watches.size(); ++i)
				{
					if (companionsChanged & (1u << i))
						DE_CORE_INFO("AssetManager: '{}' changed on disk - hot-reloading '{}'.", Internal::PathToGenericUtf8(watches[i].Path.filename()), Internal::PathToGenericUtf8(metadata.FilePath));
				}
			}

			const AssetTypePolicy& policy = PolicyFor(metadata.Type);
			if (policy.Decode)
			{
				// Reloading, not Loading, whenever there is still an object to serve: IsReady()
				// stays true and Get* keeps handing out the same pointer while the new version
				// decodes, which is the whole promise of an in-place reload. A recovering Failed
				// asset has nothing to serve, so it is a plain Loading.
				const bool hasLoadedObject = policy.IsLoaded && (*policy.IsLoaded)(data, metadata.Handle);
				metadata.State = hasLoadedObject ? AssetState::Reloading : AssetState::Loading;
				++data.ReloadCount;
				QueueDecodeJob(data, metadata, true);
				continue;
			}

			// The stamp above is already committed, so the refresh must not stamp again. The asset's own
			// change reloads everything, its companions included.
			RefreshResult refreshed = RefreshResult::Refreshed;
			if (changed)
			{
				refreshed = policy.ReloadInPlace ? (*policy.ReloadInPlace)(data, metadata) : RefreshResult::NotLoaded;
			}
			else
			{
				for (size_t i = 0; i < policy.Companions.size() && refreshed != RefreshResult::NotLoaded; ++i)
				{
					if (!(companionsChanged & (1u << i)))
						continue;
					const auto refresh = policy.Companions[i].Reload ? policy.Companions[i].Reload : policy.ReloadInPlace;
					refreshed = refresh ? (*refresh)(data, metadata) : RefreshResult::NotLoaded;
				}
			}
			if (refreshed == RefreshResult::NotLoaded)
			{
				// Nothing to reload in place: a shader that failed its first load was
				// destroyed rather than kept as an invalid object.
				LoadInternal(data, metadata);
			}
		}

		Internal::PollFileWatches();
	}

	AssetManager::AssetManager(const AssetManagerParams& params, AudioEngine* audioEngine)
		: m_Data(std::make_unique<AssetManagerData>())
	{
		m_Data->Params = params;
		m_Data->Audio = audioEngine;
	}

	AssetManager::~AssetManager()
	{
		Shutdown();
	}

	void AssetManager::Initialize()
	{
		AssetManagerData& data = *m_Data;

		// lexically_normal keeps a trailing separator ("assets/" stays "assets/"), which would
		// push every prefix test against the root off by one character and silently defeat the
		// absolute-to-relative folding in NormalizeRelativePath. Strip it once, here, so every
		// consumer of RootDirectory sees a single spelling.
		std::filesystem::path root = std::filesystem::absolute(data.Params.RootDirectory).lexically_normal();
		if (!root.has_filename() && root.parent_path() != root)
			root = root.parent_path();
		data.RootDirectory = std::move(root);

		VirtualFileSystem::SetRoot(data.RootDirectory);

		std::error_code ec;
		std::filesystem::path package;
		if (data.Params.AutoUnpackage)
		{
			package = Platform::GetExecutableDirectory() / Platform::GetExecutablePath().stem();
			package += ".dpak";
			if (!std::filesystem::is_regular_file(package, ec))
				package.clear();
		}

		if (package.empty() || data.Params.AllowLooseFiles)
			data.RootMount = VirtualFileSystem::MountDirectory(data.RootDirectory);

		if (!package.empty())
		{
			if (Unpackage(package, data.Params.PackageKey) == k_InvalidPackage)
				DE_CORE_ERROR("AssetManager: the game's package '{}' didn't open - packed assets will fail to load.", Internal::PathToGenericUtf8(package));
			else if (data.RootMount == k_InvalidVfsMount)
				DE_CORE_INFO("AssetManager: loose files under '{}' are not read (AssetManagerParams::AllowLooseFiles).", Internal::PathToGenericUtf8(data.RootDirectory));
		}
		else if (!std::filesystem::is_directory(data.RootDirectory, ec) && VirtualFileSystem::GetMountCount() <= 1)
			DE_CORE_WARN("AssetManager: asset root '{}' does not exist - loads will fail until it does.", Internal::PathToUtf8(data.RootDirectory));
		else
			DE_CORE_INFO("AssetManager: asset root '{}'.", Internal::PathToUtf8(data.RootDirectory));

		data.Worker = std::thread([&data] { Internal::CrashHandler::RunThread([](void* context) { WorkerLoop(*static_cast<AssetManagerData*>(context)); }, &data); });
	}

	void AssetManager::Shutdown()
	{
		AssetManagerData& data = *m_Data;

		if (data.Worker.joinable())
		{
			{
				std::scoped_lock lock(data.JobMutex);
				data.StopWorker = true;
				data.Jobs.clear();
			}
			data.JobCV.notify_one();
			data.Worker.join();
			data.StopWorker = false;
		}

		for (auto& [handle, package] : data.Packages)
			VirtualFileSystem::Unmount(package.Mount);
		data.Packages.clear();

		if (data.RootMount != k_InvalidVfsMount)
		{
			VirtualFileSystem::Unmount(data.RootMount);
			data.RootMount = k_InvalidVfsMount;
		}
		VirtualFileSystem::SetRoot({});

		// Free payloads that completed but were never finalized.
		for (AsyncResult& result : data.Results)
		{
			if (result.Pixels)
				Internal::FreeImage(result.Pixels);
		}
		data.Results.clear();
		data.MainThreadQueue.clear();
		data.PendingCount = 0;
		data.ReloadCount = 0;

		Utils::DestroyAll(data.Textures);
		Utils::DestroyAll(data.Shaders);
		Utils::DestroyAll(data.Models);
		Utils::DestroyAll(data.Fonts);
		Utils::DestroyAll(data.ColourLuts);
		for (auto& [handle, environment] : data.Environments)
			delete environment;
		data.Environments.clear();
		for (auto& [handle, volume] : data.IrradianceVolumes)
			delete volume;
		data.IrradianceVolumes.clear();
		for (auto& [handle, prefab] : data.Prefabs)
			delete prefab;
		data.Prefabs.clear();
		data.AudioClips.clear();

		data.Registry.clear();
		data.PathLookup.clear();
		data.Companions.clear();
		data.ModelParams.clear();
	}

	AssetHandle AssetManager::Import(const std::filesystem::path& path)
	{
		AssetManagerData& data = *m_Data;
		const std::string key = NormalizePathKey(data, path);

		auto existing = data.PathLookup.find(key);
		if (existing != data.PathLookup.end())
			return existing->second;

		const AssetType type = AssetTypeFromExtension(path.extension());
		if (type == AssetType::None)
		{
			DE_CORE_ERROR("AssetManager: cannot import '{}' - unrecognized extension '{}'.", Internal::PathToUtf8(path), Internal::PathToUtf8(path.extension()));
			return k_InvalidAsset;
		}

		Internal::AssetRecord metadata;
		metadata.Handle = AssetHandle::Generate();
		// A UUID collision is astronomically unlikely, but it would silently overwrite a live
		// registration - and re-rolling costs one lookup, once, at import time.
		while (data.Registry.contains(metadata.Handle))
			metadata.Handle = AssetHandle::Generate();

		metadata.Type = type;
		metadata.FilePath = NormalizeRelativePath(data, path);
		metadata.AbsolutePath = ResolvePath(metadata.FilePath);
		metadata.State = AssetState::Unloaded;

		const AssetHandle handle = metadata.Handle;
		data.Registry[handle] = std::move(metadata);
		data.PathLookup[key] = handle;

		return handle;
	}

	AssetHandle AssetManager::Load(const std::filesystem::path& path)
	{
		const AssetHandle handle = Import(path);
		if (!IsValidAssetHandle(handle))
			return k_InvalidAsset;

		Internal::AssetRecord& metadata = m_Data->Registry.at(handle);
		// Unloaded/Failed only: an asset already Ready needs nothing, and one in
		// flight on the loader thread (Queued/Loading/Reloading) will publish via Update().
		if (metadata.State == AssetState::Unloaded || metadata.State == AssetState::Failed)
			LoadInternal(*m_Data, metadata);

		return handle;
	}

	AssetHandle AssetManager::LoadAsync(const std::filesystem::path& path)
	{
		const AssetHandle handle = Import(path);
		if (!IsValidAssetHandle(handle))
			return k_InvalidAsset;

		AssetManagerData& data = *m_Data;
		Internal::AssetRecord& metadata = data.Registry.at(handle);
		if (metadata.State != AssetState::Unloaded && metadata.State != AssetState::Failed)
			return handle;

		if (RefuseWithoutGraphicsDevice(metadata))
			return handle;

		if (PolicyFor(metadata.Type).Decode)
		{
			// Stamp at queue time, not at finalize: an edit landing while the decode is
			// in flight then still differs from the stamp and the next poll catches it.
			Utils::StampWriteTime(metadata, metadata.AbsolutePath);
			metadata.State = AssetState::Loading;
			++data.PendingCount;
			QueueDecodeJob(data, metadata, false);
		}
		else
		{
			metadata.State = AssetState::Queued;
			++data.PendingCount;
			data.MainThreadQueue.push_back(handle);
		}

		return handle;
	}

	AssetHandle AssetManager::Load(const std::filesystem::path& path, const ModelLoadParams& params)
	{
		if (!SetModelParams(*m_Data, Import(path), params))
			return k_InvalidAsset;
		return Load(path);
	}

	AssetHandle AssetManager::LoadAsync(const std::filesystem::path& path, const ModelLoadParams& params)
	{
		if (!SetModelParams(*m_Data, Import(path), params))
			return k_InvalidAsset;
		return LoadAsync(path);
	}

	bool AssetManager::Reload(AssetHandle handle)
	{
		AssetManagerData& data = *m_Data;
		auto it = data.Registry.find(handle);
		if (it == data.Registry.end())
		{
			DE_CORE_WARN("AssetManager: Reload on unknown handle {}.", static_cast<uint64_t>(handle));
			return false;
		}

		Internal::AssetRecord& metadata = it->second;

		// A load is already in flight. Unloading and loading synchronously here would leave
		// the in-flight request unwanted, so its finished decode would be thrown away - and
		// it publishes the file as it stands on disk anyway, which is what a reload wants.
		if (metadata.State == AssetState::Queued || metadata.State == AssetState::Loading || metadata.State == AssetState::Reloading)
		{
			DE_CORE_WARN("AssetManager: Reload ignored for '{}' - a load is already in flight.", Internal::PathToGenericUtf8(metadata.FilePath));
			return IsReady(handle);
		}

		// Prefer the in-place path so a reload behaves like hot-reload does: the loaded
		// object is refreshed rather than replaced, and pointers already handed out stay
		// valid. Only the destroy-and-recreate fallback below invalidates them.
		if (metadata.State == AssetState::Ready && ReloadInPlace(data, metadata))
			return true;

		UnloadInternal(data, metadata);
		return LoadInternal(data, metadata);
	}

	bool AssetManager::SupportsInPlaceReload(AssetType type)
	{
		return PolicyFor(type).ReloadInPlace != nullptr;
	}

	void AssetManager::Unload(AssetHandle handle)
	{
		auto it = m_Data->Registry.find(handle);
		if (it == m_Data->Registry.end())
			return;

		UnloadInternal(*m_Data, it->second);
	}

	void AssetManager::Remove(AssetHandle handle)
	{
		AssetManagerData& data = *m_Data;
		auto it = data.Registry.find(handle);
		if (it == data.Registry.end())
			return;

		UnloadInternal(data, it->second);
		data.PathLookup.erase(NormalizePathKey(data, it->second.FilePath));
		data.Companions.erase(handle);
		data.ModelParams.erase(handle);
		data.Registry.erase(it);
	}

	Texture* AssetManager::GetTexture(AssetHandle handle) const
	{
		auto it = m_Data->Textures.find(handle);
		return it != m_Data->Textures.end() ? it->second : nullptr;
	}

	Shader* AssetManager::GetShader(AssetHandle handle) const
	{
		auto it = m_Data->Shaders.find(handle);
		return it != m_Data->Shaders.end() ? it->second : nullptr;
	}

	Model* AssetManager::GetModel(AssetHandle handle) const
	{
		auto it = m_Data->Models.find(handle);
		return it != m_Data->Models.end() ? it->second : nullptr;
	}

	Font* AssetManager::GetFont(AssetHandle handle) const
	{
		auto it = m_Data->Fonts.find(handle);
		return it != m_Data->Fonts.end() ? it->second : nullptr;
	}

	IrradianceVolume* AssetManager::GetIrradianceVolume(AssetHandle handle) const
	{
		auto it = m_Data->IrradianceVolumes.find(handle);
		return it != m_Data->IrradianceVolumes.end() ? it->second : nullptr;
	}

	Texture* AssetManager::GetColourLut(AssetHandle handle) const
	{
		auto it = m_Data->ColourLuts.find(handle);
		return it != m_Data->ColourLuts.end() ? it->second : nullptr;
	}

	Environment* AssetManager::GetEnvironment(AssetHandle handle) const
	{
		auto it = m_Data->Environments.find(handle);
		return it != m_Data->Environments.end() ? it->second : nullptr;
	}

	Prefab* AssetManager::GetPrefab(AssetHandle handle) const
	{
		auto it = m_Data->Prefabs.find(handle);
		return it != m_Data->Prefabs.end() ? it->second : nullptr;
	}

	std::shared_ptr<AudioClip> AssetManager::GetAudioClip(AssetHandle handle) const
	{
		auto it = m_Data->AudioClips.find(handle);
		return it != m_Data->AudioClips.end() ? it->second : nullptr;
	}

	AssetState AssetManager::GetState(AssetHandle handle) const
	{
		auto it = m_Data->Registry.find(handle);
		return it != m_Data->Registry.end() ? it->second.State : AssetState::Unloaded;
	}

	const AssetMetadata* AssetManager::GetMetadata(AssetHandle handle) const
	{
		auto it = m_Data->Registry.find(handle);
		return it != m_Data->Registry.end() ? &it->second : nullptr;
	}

	AssetHandle AssetManager::FindByPath(const std::filesystem::path& path) const
	{
		auto it = m_Data->PathLookup.find(NormalizePathKey(*m_Data, path));
		return it != m_Data->PathLookup.end() ? it->second : k_InvalidAsset;
	}

	AssetHandle AssetManager::FindHandleByAddress(AssetType type, const void* object) const
	{
		if (!object)
			return k_InvalidAsset;

		const auto scan = [object](const auto& map) -> AssetHandle
		{
			for (const auto& [handle, loaded] : map)
			{
				if (static_cast<const void*>(std::to_address(loaded)) == object)
					return handle;
			}
			return k_InvalidAsset;
		};

		switch (type)
		{
		case AssetType::Texture2D: return scan(m_Data->Textures);
		case AssetType::Model: return scan(m_Data->Models);
		case AssetType::Font: return scan(m_Data->Fonts);
		case AssetType::Environment: return scan(m_Data->Environments);
		case AssetType::IrradianceVolume: return scan(m_Data->IrradianceVolumes);
		case AssetType::ColourLut: return scan(m_Data->ColourLuts);
		case AssetType::AudioClip: return scan(m_Data->AudioClips);
		default: return k_InvalidAsset;
		}
	}

	AssetHandle AssetManager::FindModelOfMesh(const Mesh* mesh, uint32_t* subMeshIndex) const
	{
		if (!mesh)
			return k_InvalidAsset;

		for (const auto& [handle, model] : m_Data->Models)
		{
			if (!model)
				continue;

			const std::vector<SubMesh>& subMeshes = model->GetSubMeshes();
			for (uint32_t i = 0; i < subMeshes.size(); i++)
			{
				if (subMeshes[i].Mesh == mesh)
				{
					if (subMeshIndex)
						*subMeshIndex = i;
					return handle;
				}
			}
		}
		return k_InvalidAsset;
	}

	const std::filesystem::path& AssetManager::GetRootDirectory() const
	{
		return m_Data->RootDirectory;
	}

	std::filesystem::path AssetManager::ResolvePath(const std::filesystem::path& path) const
	{
		// operator/ discards the left side for absolute right-hand paths, so absolute
		// asset paths pass through unchanged.
		return (m_Data->RootDirectory / path).lexically_normal();
	}

	std::vector<AssetHandle> AssetManager::GetHandles() const
	{
		std::vector<AssetHandle> handles;
		handles.reserve(m_Data->Registry.size());
		for (const auto& [handle, record] : m_Data->Registry)
			handles.push_back(handle);
		return handles;
	}

	bool AssetManager::IsHotReloadEnabled() const
	{
		return m_Data->Params.EnableHotReload;
	}

	void AssetManager::SetHotReloadEnabled(bool enable)
	{
		AssetManagerData& data = *m_Data;
		if (data.Params.EnableHotReload == enable)
			return;

		data.Params.EnableHotReload = enable;
		data.HotReloadTimer = 0.0f;

		if (!enable)
			return;

		// Re-stamp what is loaded: edits made while watching was off must not be
		// reported as changes the moment it is switched back on.
		for (auto& [handle, metadata] : data.Registry)
		{
			if (metadata.State == AssetState::Ready)
			{
				StampWatchedWriteTime(data, metadata);
				if (data.Companions.contains(handle))
					StampCompanion(data, metadata);
			}
		}

		Internal::RestampFileWatches();
	}

	uint32_t AssetManager::GetRegisteredCount() const
	{
		return static_cast<uint32_t>(m_Data->Registry.size());
	}

	uint32_t AssetManager::GetLoadedCount() const
	{
		const AssetManagerData& data = *m_Data;
		return static_cast<uint32_t>(data.Textures.size() + data.Shaders.size() + data.Models.size() + data.Fonts.size() + data.AudioClips.size() + data.Environments.size() + data.IrradianceVolumes.size() + data.ColourLuts.size() + data.Prefabs.size());
	}

	uint32_t AssetManager::GetPendingCount() const
	{
		return m_Data->PendingCount.load();
	}

	uint32_t AssetManager::GetReloadingCount() const
	{
		return m_Data->ReloadCount.load();
	}

	void AssetManager::Update(float deltaTime)
	{
		AssetManagerData& data = *m_Data;

		if (data.Params.EnableHotReload)
		{
			data.HotReloadTimer += deltaTime;
			if (data.HotReloadTimer >= data.Params.HotReloadInterval)
			{
				data.HotReloadTimer = 0.0f;
				PollHotReload(data);
			}
		}

		// One main-thread fallback load per frame keeps loading-screen frames responsive.
		if (!data.MainThreadQueue.empty())
		{
			const AssetHandle handle = data.MainThreadQueue.front();
			data.MainThreadQueue.pop_front();

			auto it = data.Registry.find(handle);
			// Anything but Queued means the request was satisfied or cancelled meanwhile.
			if (it != data.Registry.end() && it->second.State == AssetState::Queued)
				LoadInternal(data, it->second);
			--data.PendingCount;
		}

		std::vector<AsyncResult> results;
		{
			std::scoped_lock lock(data.ResultMutex);
			results.swap(data.Results);
		}
		for (AsyncResult& result : results)
			FinalizeResult(data, result);
	}

}
