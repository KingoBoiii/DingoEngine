#pragma once

// Engine-internal: this header lives under src/ and is NEVER shipped or included by
// client code. It keeps the manager's threading primitives and containers out of the
// public header, which Application.h pulls into every client translation unit.

#include "DingoEngine/Asset/AssetManager.h"
#include "DingoEngine/Asset/AssetMetadata.h"
#include "DingoEngine/Core/VirtualFileSystem.h"
#include "DingoEngine/Graphics/ColourGrade.h"
#include "DingoEngine/Graphics/IrradianceVolume.h"
#include "DingoEngine/Graphics/Model.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Dingo
{

	class Texture;
	class Shader;
	class Model;
	class Font;
	class AudioClip;
	class Environment;
	class Prefab;
	class AudioEngine;

	namespace Internal
	{

		// The loader thread's input and output: a deep copy of everything a decode needs, and
		// the payload the main-thread pump publishes from. What a decode is allowed to touch
		// is stated on AssetTypePolicy::Decode.
		struct AssetRecord : AssetMetadata
		{
			// FilePath resolved against the root once at registration. The root is fixed for the
			// manager's lifetime, so this cannot go stale, and it keeps the hot-reload poll from
			// rebuilding a path per watched asset per tick.
			std::filesystem::path AbsolutePath;
			// Source-file timestamp at load; the hot-reload poll compares against it.
			std::filesystem::file_time_type LastWriteTime{};
			// A changed timestamp the poll has seen once but not yet acted on. It must repeat on
			// the next poll before the write counts as finished — see PollHotReload.
			std::filesystem::file_time_type PendingWriteTime{};
		};

		struct AsyncJob
		{
			AssetHandle Handle = k_InvalidAsset;
			AssetType Type = AssetType::None;
			std::filesystem::path AbsolutePath;
			std::string DebugName;
			// Hot-reload traffic is counted apart from LoadAsync requests, so it travels with
			// the job: only the thread that finalizes it knows which counter to release.
			bool IsReload = false;
		};

		struct AsyncResult
		{
			AssetHandle Handle = k_InvalidAsset;
			AssetType Type = AssetType::None;
			bool Success = false;
			const uint8_t* Pixels = nullptr; // decoded texture payload (stbi buffer)
			uint32_t Width = 0;
			uint32_t Height = 0;
			uint32_t Channels = 0;
			std::shared_ptr<AudioClip> Clip; // decoded audio payload
			std::vector<uint16_t> HalfPixels; // decoded environment payload, RGBA16F, Width x Height
			std::optional<IrradianceVolumeData> Volume; // decoded irradiance volume payload
			std::optional<Internal::LutData> Lut; // decoded colour LUT payload
			std::string DebugName;
			bool IsReload = false;
		};

		// A file a watched asset reads beside its own, such as a model's .events or .ragdoll sidecar.
		struct CompanionWatch
		{
			std::filesystem::path Path;
			std::filesystem::file_time_type LastWriteTime{};
			std::filesystem::file_time_type PendingWriteTime{};
			// Separate from PendingWriteTime because a missing file reads as the epoch, the same as "none".
			bool Pending = false;
		};

		struct MountedPackage
		{
			std::string Name;
			VfsMountId Mount = k_InvalidVfsMount;
			std::vector<AssetHandle> Assets;
			// The registrations Unpackage made, which ClosePackage removes.
			std::unordered_set<AssetHandle> Created;
		};

		struct AssetManagerData
		{
			AssetManagerParams Params;
			std::filesystem::path RootDirectory;
			VfsMountId RootMount = k_InvalidVfsMount;
			// No mutex around LoadClip: ma_engine owns a resource manager whose job queue is
			// multi-producer/multi-consumer, and node attachment is spinlock-guarded, so
			// miniaudio supports initializing sounds from several threads at once. Serializing
			// it here only made a sync Load block the main thread on the worker's decode.
			AudioEngine* Audio = nullptr;

			std::unordered_map<AssetHandle, AssetRecord> Registry;
			// Keyed by the folded path key, not by AssetMetadata::FilePath, which keeps its
			// original casing - see NormalizePathKey.
			std::unordered_map<std::string, AssetHandle> PathLookup;

			std::unordered_map<AssetHandle, Texture*> Textures;
			std::unordered_map<AssetHandle, Shader*> Shaders;
			std::unordered_map<AssetHandle, Model*> Models;
			// Only models registered with non-default params.
			std::unordered_map<AssetHandle, ModelLoadParams> ModelParams;
			std::unordered_map<AssetHandle, Font*> Fonts;
			std::unordered_map<AssetHandle, std::shared_ptr<AudioClip>> AudioClips;
			std::unordered_map<AssetHandle, Environment*> Environments;
			std::unordered_map<AssetHandle, IrradianceVolume*> IrradianceVolumes;
			std::unordered_map<AssetHandle, Texture*> ColourLuts;
			std::unordered_map<AssetHandle, Prefab*> Prefabs;

			std::thread Worker;
			std::mutex JobMutex;
			std::condition_variable JobCV;
			std::deque<AsyncJob> Jobs;			// guarded by JobMutex
			bool StopWorker = false;			// guarded by JobMutex
			std::mutex ResultMutex;
			std::vector<AsyncResult> Results;	// guarded by ResultMutex
			// Async requests for types whose loaders create GPU resources internally
			// (Shader/Model/Font) - drained one per Update() on the main thread.
			std::deque<AssetHandle> MainThreadQueue;

			std::atomic<uint32_t> PendingCount = 0;
			// Reloads are tracked apart from PendingCount: games gate their loading screen on
			// GetPendingCount(), and a mid-game hot-reload must not stall that bar.
			std::atomic<uint32_t> ReloadCount = 0;
			float HotReloadTimer = 0.0f;

			// Round-robin state for PollHotReload: the watchable handles for the pass in
			// progress, and how far through them the last poll got.
			std::vector<AssetHandle> WatchList;
			std::size_t WatchCursor = 0;
			std::unordered_map<AssetHandle, std::vector<CompanionWatch>> Companions;
			std::unordered_map<PackageHandle, MountedPackage> Packages;
		};

	}

}
