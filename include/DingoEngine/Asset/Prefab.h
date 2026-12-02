#pragma once

#include "DingoEngine/Core/SaveData.h"

#include <cstdint>
#include <string>
#include <unordered_set>

namespace Dingo::Internal { struct PrefabAccess; }

namespace Dingo
{

	/// A parsed `.dprefab` file: one root entity and its descendants, ready for Scene::Instantiate. It
	/// holds the file's JSON tree only; it is not tied to a Scene, so one Prefab spawns any number of
	/// instances in any scene. Load one through the AssetManager (`assets.Load("crate.dprefab")`, then
	/// AssetManager::GetPrefab), which owns it and refreshes it in place on Reload, or build one from a
	/// SaveData tree with Create. Write the file with SceneSerializer::SavePrefab.
	class Prefab
	{
	public:
		/// Wraps a prefab tree: an object with an integer Version of at least 1 and a non-empty
		/// Entities array whose first element is an object (the root). Returns nullptr, with the
		/// reason in `error` when it is not null, for anything else. A Version newer than this build
		/// reads is accepted here and refused by Scene::Instantiate. `name` is shown in logs.
		static Prefab* Create(SaveData data, std::string name = {}, std::string* error = nullptr);

		/// Frees the tree. The Prefab holds nothing else, so no instance is affected.
		~Prefab() = default;
		Prefab(const Prefab&) = delete;
		Prefab& operator=(const Prefab&) = delete;

		/// The file's tree. A Reload replaces it, so do not hold the reference across frames.
		const SaveData& GetData() const { return m_Data; }
		/// The name Create was given; the AssetManager passes the asset's path.
		const std::string& GetName() const { return m_Name; }
		/// A number no other Prefab of this process has had, new again after every in-place Reload
		/// (never reused, unlike an address). Compare it to notice that the file changed.
		uint64_t GetId() const { return m_Id; }
		/// How many entities the file holds, the root included.
		uint32_t GetEntityCount() const { return m_EntityCount; }
		/// The file's format version.
		int GetVersion() const { return m_Version; }

	private:
		Prefab() = default;
		friend struct Internal::PrefabAccess;

		void Replace(Prefab&& other);

		SaveData m_Data;
		std::string m_Name;
		uint64_t m_Id = 0;
		uint32_t m_EntityCount = 0;
		int m_Version = 0;
		mutable std::unordered_set<std::string> m_Warned;
	};

}
