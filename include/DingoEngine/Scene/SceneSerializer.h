#pragma once

#include "DingoEngine/Core/SaveData.h"
#include "DingoEngine/Core/UUID.h"
#include "DingoEngine/Scene/Entity.h"
#include "DingoEngine/Scene/ScriptableEntity.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <type_traits>
#include <typeindex>
#include <typeinfo>
#include <unordered_map>
#include <vector>

namespace Dingo
{

	class Scene;
	class SceneResources;

	namespace Internal { struct SceneSerializerAccess; }

	/// What a game component's read callback sees while a scene file loads (see
	/// SceneSerializer::RegisterComponent). It is valid only during the callback: do not store it
	/// or a reference to it.
	class SceneReadContext
	{
	public:
		/// The UUID the loaded entity with file id `id` actually got. A game component that stores
		/// another entity's UUID passes it through here so the reference stays right when the
		/// loader gave entities new UUIDs (a prefab instance does). An id the load did not remap
		/// (0, or an entity outside the file) comes back unchanged, so this is the identity for a
		/// plain scene load.
		UUID MapEntity(UUID id) const
		{
			if (!m_Remap)
		return id;
			const auto it = m_Remap->find(id);
			return it == m_Remap->end() ? id : it->second;
		}

	private:
		const std::unordered_map<UUID, UUID>* m_Remap = nullptr;

		friend struct Internal::SceneSerializerAccess;
	};

	/// Writes a Scene to a JSON scene file and builds one back from it: its settings, entities, names,
	/// hierarchy and every built-in component. Components that point at a mesh, material, texture,
	/// font, model, skybox, particle effect, audio clip or audio bus store them as text references
	/// (`asset:<path>`, `box:`/`sphere:` for primitive meshes, `res:<name>` for what the caller
	/// registered in a SceneResources); the overloads without a SceneResources can write and read
	/// only the primitive meshes and null references, and warn once per field for the rest. A game
	/// component is written only when registered with RegisterComponent (otherwise skipped with one
	/// warning per type), and a script only when registered with RegisterScript. Runtime state is never saved: no bodies, controllers,
	/// animator poses or script instances, so a loaded scene is stopped and the caller runs
	/// Scene::OnStart. Load the assets a scene file names before loading the file.
	class SceneSerializer
	{
	public:
		/// Called with a component of the entity being saved and an empty object to fill with its
		/// fields (use SaveData::operator[] and UuidToSaveData for entity references).
		template<typename T>
		using ComponentWriter = std::function<void(const T& component, SaveData& out)>;
		/// Called with a default-constructed T to fill from the saved object (a field missing from
		/// the file keeps T's default; use SaveData::Get), plus the load's SceneReadContext. The
		/// component is added to the entity after the call returns.
		template<typename T>
		using ComponentReader = std::function<void(T& component, const SaveData& in, const SceneReadContext& context)>;

		/// Makes game component T part of scene files under `name`: saved as an object under
		/// Components, loaded back with `read`. T must be default-constructible. Returns false, with
		/// a warning and nothing registered, for an empty name, a name equal to a built-in
		/// component's JSON name (see docs/scenes-and-ecs.md) or an already registered one, a type
		/// that is already registered, or an empty callback. Main thread only, before the first
		/// save or load; the registration lasts for the process. A game component on a saved entity
		/// that is not registered is skipped with one warning per type, and an unknown component name
		/// in a file is ignored with a warning.
		template<typename T>
		static bool RegisterComponent(std::string_view name, ComponentWriter<T> write, ComponentReader<T> read)
		{
			static_assert(!Internal::IsBuiltinComponent<T>, "built-in components are serialized by the engine");
			static_assert(std::is_default_constructible_v<T>, "a registered game component must be default-constructible");
			if (!write || !read)
				return RegisterComponentImpl(name, Internal::CustomComponentIndex<T>(), nullptr, nullptr, nullptr);
			return RegisterComponentImpl(
				name, Internal::CustomComponentIndex<T>(),
				[](Entity entity) { return entity.HasComponent<T>(); },
				[write = std::move(write)](Entity entity, SaveData& out) { write(entity.GetComponent<T>(), out); },
				[read = std::move(read)](Entity entity, const SaveData& in, const SceneReadContext& context)
				{
					T value{};
					read(value, in, context);
					entity.AddComponent<T>(std::move(value));
				});
		}

		/// Makes script type T (derived from ScriptableEntity, default-constructible) part of scene
		/// files under `name`. An entity whose attached script is exactly a T is saved with
		/// `"Script": "<name>"`; loading attaches a new T to that entity (Entity::AddScript) once every
		/// entity, component, parent and active flag is in place, so OnCreate sees the finished
		/// scene and OnStart runs with the scene's. A script type with no registration is skipped on
		/// save with one warning per type; a name in a file with no registration is skipped with
		/// one warning. Returns false, with a warning, for an empty name, a duplicate name or type.
		/// Main thread only; the registration lasts for the process.
		template<typename T>
		static bool RegisterScript(std::string_view name)
		{
			static_assert(std::is_base_of_v<ScriptableEntity, T>, "T must derive from ScriptableEntity");
			static_assert(std::is_default_constructible_v<T>, "a registered script must be default-constructible");
			return RegisterScriptImpl(name, std::type_index(typeid(T)), [](Entity entity) { entity.AddScript<T>(); });
		}

		/// An entity UUID as the text SceneSerializer writes it (a null SaveData for the null id 0),
		/// for a game component's write callback.
		static SaveData UuidToSaveData(UUID id);
		/// Reads what UuidToSaveData wrote (a decimal string or an integer); anything else, including
		/// null, gives the null id 0. Pass the result through SceneReadContext::MapEntity.
		static UUID UuidFromSaveData(const SaveData* value);

		/// The format version this build writes and the newest one it reads.
		static constexpr int k_FormatVersion = 1;

		/// The scene as a SaveData tree: Version, Scene (clear colour and gravity) and Entities in
		/// parent-before-child order, each with its UUID, name, parent, joint, active flag and
		/// Components. Every field of a written component is written. Floats are written with the
		/// shortest text that reads back to the same value; a NaN, infinity or enum with no name is
		/// left out with a warning. A resource pointer with no reference (not an asset, a primitive
		/// or registered) is left out with one warning naming the field.
		static SaveData ToSaveData(const Scene& scene);
		/// As ToSaveData(scene), writing resource pointers through `resources`: a registered name
		/// first, then a primitive mesh's parameters, then the asset path from its AssetManager.
		static SaveData ToSaveData(const Scene& scene, const SceneResources& resources);

		/// Replaces the scene's contents with the tree's. A tree that is not an object with an
		/// integer Version from 1 to k_FormatVersion and an Entities array returns false with the
		/// reason in error, and leaves the scene untouched; so does a scene that is updating, inside a
		/// view's Each, flushing destroys or inside a script callback (defer the load to the next frame). Otherwise the scene is cleared (stopped, its entities gone), then
		/// filled in file order: a missing field keeps its default, an unknown field (the warning
		/// names its component), component or enum name is ignored with one warning, an entity with a missing or duplicate UUID gets a
		/// new one, and a parent that is missing, the entity itself or a cycle leaves the entity a
		/// root. Returns true even when some entities needed that. Without a SceneResources every
		/// non-null resource reference reads as null with one warning. Call Scene::OnStart afterwards.
		static bool FromSaveData(Scene& scene, const SaveData& data, std::string* error = nullptr);
		/// As FromSaveData(scene, data, error), resolving references through `resources`: `res:` names
		/// from its registrations, `box:` and `sphere:` to meshes it owns, and `asset:` through its
		/// AssetManager (which must already hold the file, or load it). A reference that cannot be
		/// resolved leaves that field null with one warning; the component is still added.
		static bool FromSaveData(Scene& scene, const SaveData& data, SceneResources& resources, std::string* error = nullptr);

		/// The subtree under `root` as a prefab tree: Version and Entities (the root first, then its
		/// descendants parent-before-child, with each UUID, name, parent, joint, active flag and
		/// Components as in ToSaveData) and no Scene block. The root's own Parent and Joint are left
		/// out, so the file has one root; its Active flag is kept. A reference to an entity outside
		/// the subtree (a constraint's partner, say) is written as is, with one warning naming the
		/// field: every instance will point at that entity's UUID. Resource pointers follow
		/// ToSaveData(scene). An invalid `root` gives a null SaveData, logs an error and fills `error`.
		static SaveData ToPrefabData(Entity root, std::string* error = nullptr);
		/// As ToPrefabData(root, error), writing resource pointers through `resources`.
		static SaveData ToPrefabData(Entity root, const SceneResources& resources, std::string* error = nullptr);

		/// Writes ToPrefabData as JSON with SaveData::WriteFile, as Save does. False (logged) for an
		/// invalid root or a failed write. The file is a `.dprefab` for AssetManager to load as a
		/// Prefab, and Load reads it back as a scene with that one root.
		static bool SavePrefab(Entity root, const std::filesystem::path& path);
		/// As SavePrefab(root, path), writing resource pointers through `resources`.
		static bool SavePrefab(Entity root, const std::filesystem::path& path, const SceneResources& resources);

		/// Writes ToSaveData as JSON with SaveData::WriteFile, which creates the directory and leaves
		/// the previous file as `<path>.bak`. False (logged) when the write fails.
		static bool Save(const Scene& scene, const std::filesystem::path& path);
		/// As Save(scene, path), writing resource pointers through `resources`.
		static bool Save(const Scene& scene, const std::filesystem::path& path, const SceneResources& resources);

		/// Resolves `path` through the VirtualFileSystem, so a mounted .dpak shadows the loose file,
		/// then FromSaveData. A packed file's invalid JSON is final; a loose or missing one is read
		/// with SaveData::ReadFile, which recovers from `<path>.tmp`, then `<path>.bak`.
		/// False with the reason in error when the file is unreadable or invalid, leaving the scene
		/// untouched.
		static bool Load(Scene& scene, const std::filesystem::path& path, std::string* error = nullptr);
		/// As Load(scene, path, error), resolving references through `resources`.
		static bool Load(Scene& scene, const std::filesystem::path& path, SceneResources& resources, std::string* error = nullptr);

	private:
		static bool RegisterComponentImpl(
			std::string_view name, std::uint32_t typeIndex, std::function<bool(Entity)> has,
			std::function<void(Entity, SaveData&)> write, std::function<void(Entity, const SaveData&, const SceneReadContext&)> read);
		static bool RegisterScriptImpl(std::string_view name, std::type_index type, std::function<void(Entity)> attach);
		static void ListCustomComponents(Entity entity, std::vector<std::uint32_t>& out);
		friend struct Internal::SceneSerializerAccess;

		static SaveData ToSaveDataImpl(const Scene& scene, const SceneResources* resources);
		static SaveData ToPrefabDataImpl(Entity root, const SceneResources* resources, std::string* error);
		static bool FromSaveDataImpl(Scene& scene, const SaveData& data, SceneResources* resources, std::string* error);
		static bool LoadImpl(Scene& scene, const std::filesystem::path& path, SceneResources* resources, std::string* error);
	};

}
