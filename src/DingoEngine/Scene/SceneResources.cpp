#include "depch.h"
#include "DingoEngine/Scene/SceneResources.h"
#include "DingoEngine/Graphics/Mesh.h"
#include "DingoEngine/Graphics/Material.h"
#include "DingoEngine/Graphics/Texture.h"
#include "DingoEngine/Graphics/Font.h"
#include "DingoEngine/Graphics/Model.h"
#include "DingoEngine/Graphics/Environment.h"
#include "DingoEngine/Graphics/IrradianceVolume.h"
#include "DingoEngine/Graphics/Particles.h"
#include "DingoEngine/Audio/AudioEngine.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <type_traits>
#include <unordered_map>

namespace Dingo
{

	namespace Internal
	{

		template<typename T>
		struct ResourceTable
		{
			using Stored = std::conditional_t<std::is_same_v<T, AudioClip>, std::shared_ptr<T>, T*>;

			std::unordered_map<std::string, Stored> ByName;
			std::unordered_map<uint64_t, std::string> NameByKey;

			static uint64_t KeyOf(const T* object)
			{
				if constexpr (std::is_same_v<T, Mesh> || std::is_same_v<T, Material> || std::is_same_v<T, Texture>)
					return object->GetId();
				else
					return static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(object));
			}
		};

		struct SceneResourcesData
		{
			AssetManager* Assets = nullptr;
			AudioEngine* Audio = nullptr;

			ResourceTable<Mesh> Meshes;
			ResourceTable<Material> Materials;
			ResourceTable<Texture> Textures;
			ResourceTable<Font> Fonts;
			ResourceTable<Model> Models;
			ResourceTable<Environment> Environments;
			ResourceTable<IrradianceVolume> IrradianceVolumes;
			ResourceTable<ParticleEffect> Effects;
			ResourceTable<AudioClip> Clips;

			std::map<std::array<float, 3>, std::unique_ptr<Mesh>> Boxes;
			std::map<std::array<float, 3>, std::unique_ptr<Mesh>> Spheres;

			template<typename T> ResourceTable<T>& Table();
			template<typename T> const ResourceTable<T>& Table() const { return const_cast<SceneResourcesData*>(this)->Table<T>(); }
		};

		template<> ResourceTable<Mesh>& SceneResourcesData::Table<Mesh>() { return Meshes; }
		template<> ResourceTable<Material>& SceneResourcesData::Table<Material>() { return Materials; }
		template<> ResourceTable<Texture>& SceneResourcesData::Table<Texture>() { return Textures; }
		template<> ResourceTable<Font>& SceneResourcesData::Table<Font>() { return Fonts; }
		template<> ResourceTable<Model>& SceneResourcesData::Table<Model>() { return Models; }
		template<> ResourceTable<Environment>& SceneResourcesData::Table<Environment>() { return Environments; }
		template<> ResourceTable<IrradianceVolume>& SceneResourcesData::Table<IrradianceVolume>() { return IrradianceVolumes; }
		template<> ResourceTable<ParticleEffect>& SceneResourcesData::Table<ParticleEffect>() { return Effects; }
		template<> ResourceTable<AudioClip>& SceneResourcesData::Table<AudioClip>() { return Clips; }

	}

	namespace
	{

		bool IsExtent(float value) { return std::isfinite(value) && value > 0.0f && value <= SceneResources::k_MaxPrimitiveExtent; }

		template<typename T>
		const char* TypeName();

		template<> const char* TypeName<Mesh>() { return "mesh"; }
		template<> const char* TypeName<Material>() { return "material"; }
		template<> const char* TypeName<Texture>() { return "texture"; }
		template<> const char* TypeName<Font>() { return "font"; }
		template<> const char* TypeName<Model>() { return "model"; }
		template<> const char* TypeName<Environment>() { return "environment"; }
		template<> const char* TypeName<IrradianceVolume>() { return "irradiance volume"; }
		template<> const char* TypeName<ParticleEffect>() { return "particle effect"; }
		template<> const char* TypeName<AudioClip>() { return "audio clip"; }

		template<typename T, typename Stored>
		bool AddResource(Internal::SceneResourcesData& data, std::string_view name, const T* raw, Stored stored)
		{
			if (name.empty())
			{
				DE_CORE_WARN("SceneResources::Add: a {} needs a non-empty name", TypeName<T>());
				return false;
			}
			if (!raw)
			{
				DE_CORE_WARN("SceneResources::Add: '{}' is a null {}", name, TypeName<T>());
				return false;
			}

			Internal::ResourceTable<T>& table = data.Table<T>();
			const std::string key(name);
			if (table.ByName.contains(key))
			{
				DE_CORE_WARN("SceneResources::Add: the name '{}' is already used by a {}", name, TypeName<T>());
				return false;
			}

			const uint64_t id = Internal::ResourceTable<T>::KeyOf(raw);
			if (const auto existing = table.NameByKey.find(id); existing != table.NameByKey.end())
			{
				DE_CORE_WARN("SceneResources::Add: that {} is already named '{}'", TypeName<T>(), existing->second);
				return false;
			}

			table.ByName.emplace(key, std::move(stored));
			table.NameByKey.emplace(id, key);
			return true;
		}

	}

	SceneResources::SceneResources(AssetManager* assets, AudioEngine* audio)
		: m_Data(std::make_unique<Internal::SceneResourcesData>())
	{
		m_Data->Assets = assets;
		m_Data->Audio = audio;
	}

	SceneResources::~SceneResources() = default;
	SceneResources::SceneResources(SceneResources&&) noexcept = default;
	SceneResources& SceneResources::operator=(SceneResources&&) noexcept = default;

	AssetManager* SceneResources::GetAssets() const { return m_Data ? m_Data->Assets : nullptr; }
	AudioEngine* SceneResources::GetAudio() const { return m_Data ? m_Data->Audio : nullptr; }

	bool SceneResources::Add(std::string_view name, Mesh* mesh) { return m_Data && AddResource(*m_Data, name, mesh, mesh); }
	bool SceneResources::Add(std::string_view name, Material* material) { return m_Data && AddResource(*m_Data, name, material, material); }
	bool SceneResources::Add(std::string_view name, Texture* texture) { return m_Data && AddResource(*m_Data, name, texture, texture); }
	bool SceneResources::Add(std::string_view name, Font* font) { return m_Data && AddResource(*m_Data, name, font, font); }
	bool SceneResources::Add(std::string_view name, Model* model) { return m_Data && AddResource(*m_Data, name, model, model); }
	bool SceneResources::Add(std::string_view name, Environment* environment) { return m_Data && AddResource(*m_Data, name, environment, environment); }
	bool SceneResources::Add(std::string_view name, IrradianceVolume* volume) { return m_Data && AddResource(*m_Data, name, volume, volume); }
	bool SceneResources::Add(std::string_view name, ParticleEffect* effect) { return m_Data && AddResource(*m_Data, name, effect, effect); }
	bool SceneResources::Add(std::string_view name, std::shared_ptr<AudioClip> clip)
	{
		if (!m_Data)
			return false;

		const AudioClip* raw = clip.get();
		return AddResource(*m_Data, name, raw, std::move(clip));
	}

	template<typename T>
	T* SceneResources::Find(std::string_view name) const
	{
		if (!m_Data)
			return nullptr;

		const Internal::ResourceTable<T>& table = m_Data->Table<T>();
		const auto it = table.ByName.find(std::string(name));
		if (it == table.ByName.end())
			return nullptr;
		if constexpr (std::is_same_v<T, AudioClip>)
			return it->second.get();
		else
			return it->second;
	}

	std::shared_ptr<AudioClip> SceneResources::FindAudioClip(std::string_view name) const
	{
		if (!m_Data)
			return nullptr;

		const auto it = m_Data->Clips.ByName.find(std::string(name));
		return it == m_Data->Clips.ByName.end() ? nullptr : it->second;
	}

	template<typename T>
	const std::string* SceneResources::NameOf(const T* object) const
	{
		if (!object || !m_Data)
			return nullptr;

		const Internal::ResourceTable<T>& table = m_Data->Table<T>();
		const auto it = table.NameByKey.find(Internal::ResourceTable<T>::KeyOf(object));
		return it == table.NameByKey.end() ? nullptr : &it->second;
	}

	template<typename T>
	bool SceneResources::Remove(std::string_view name)
	{
		if (!m_Data)
			return false;

		Internal::ResourceTable<T>& table = m_Data->Table<T>();
		const auto it = table.ByName.find(std::string(name));
		if (it == table.ByName.end())
			return false;

		for (auto key = table.NameByKey.begin(); key != table.NameByKey.end(); ++key)
		{
			if (key->second == it->first)
			{
				table.NameByKey.erase(key);
				break;
			}
		}
		table.ByName.erase(it);
		return true;
	}

#define DE_INSTANTIATE_RESOURCE(Type) \
	template Type* SceneResources::Find<Type>(std::string_view) const; \
	template const std::string* SceneResources::NameOf<Type>(const Type*) const; \
	template bool SceneResources::Remove<Type>(std::string_view);

	DE_INSTANTIATE_RESOURCE(Mesh)
	DE_INSTANTIATE_RESOURCE(Material)
	DE_INSTANTIATE_RESOURCE(Texture)
	DE_INSTANTIATE_RESOURCE(Font)
	DE_INSTANTIATE_RESOURCE(Model)
	DE_INSTANTIATE_RESOURCE(Environment)
	DE_INSTANTIATE_RESOURCE(IrradianceVolume)
	DE_INSTANTIATE_RESOURCE(ParticleEffect)
	DE_INSTANTIATE_RESOURCE(AudioClip)

#undef DE_INSTANTIATE_RESOURCE

	Mesh* SceneResources::GetBox(float width, float height, float depth)
	{
		if (!m_Data)
			return nullptr;

		if (!IsExtent(width) || !IsExtent(height) || !IsExtent(depth))
		{
			DE_CORE_WARN("SceneResources::GetBox: {} x {} x {} is not a size above 0 and up to {}", width, height, depth, k_MaxPrimitiveExtent);
			return nullptr;
		}

		std::unique_ptr<Mesh>& slot = m_Data->Boxes[{ width, height, depth }];
		if (!slot)
			slot.reset(Mesh::CreateBox(width, height, depth));
		return slot.get();
	}

	Mesh* SceneResources::GetSphere(float radius, uint32_t rings, uint32_t segments)
	{
		if (!m_Data)
			return nullptr;

		if (!IsExtent(radius) || rings > k_MaxSphereDivisions || segments > k_MaxSphereDivisions)
		{
			DE_CORE_WARN("SceneResources::GetSphere: radius {} with {} rings and {} segments is outside 0 to {} for the radius and 0 to {} for the divisions", radius, rings, segments, k_MaxPrimitiveExtent, k_MaxSphereDivisions);
			return nullptr;
		}

		rings = (std::max)(rings, Mesh::k_MinSphereRings);
		segments = (std::max)(segments, Mesh::k_MinSphereSegments);
		std::unique_ptr<Mesh>& slot = m_Data->Spheres[{ radius, static_cast<float>(rings), static_cast<float>(segments) }];
		if (!slot)
			slot.reset(Mesh::CreateSphere(radius, rings, segments));
		return slot.get();
	}

}
