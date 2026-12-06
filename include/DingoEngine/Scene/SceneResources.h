#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace Dingo
{

	class AssetManager;
	class AudioClip;
	class AudioEngine;
	class Environment;
	class IrradianceVolume;
	class Font;
	class Material;
	class Mesh;
	class Model;
	class ParticleEffect;
	class Texture;

	namespace Internal { struct SceneResourcesData; }

	/// What a scene file needs to turn the pointers on components into text and back. Resources that
	/// come from the AssetManager need no registration: they are written as `asset:<path>` and
	/// loaded again through it. Everything else, such as a material built in code, a particle effect
	/// or a procedural sky, is registered here under a name that the file stores as `res:<name>`.
	/// Primitive meshes (Mesh::CreateBox, Mesh::CreateSphere) are written by their parameters, and
	/// loading makes one mesh per distinct set, owned here.
	///
	/// Nothing is owned except those primitive meshes, so the registered objects, the AssetManager
	/// and the AudioEngine must outlive the SceneResources, and the SceneResources (with its
	/// primitives) must outlive every scene loaded through it and every frame that draws them.
	/// Main thread only. A moved-from SceneResources is empty: its accessors return null, false or
	/// an empty result, and saving or loading through it behaves as if no resources were given.
	class SceneResources
	{
	public:
		/// The most rings or segments a primitive sphere may have.
		static constexpr uint32_t k_MaxSphereDivisions = 1024;
		/// The largest width, height, depth or radius a primitive may have.
		static constexpr float k_MaxPrimitiveExtent = 100000.0f;

		/// Borrows both. A null AssetManager makes every `asset:` reference read as null with a
		/// warning; a null AudioEngine makes an AudioSource bus read as the master bus.
		explicit SceneResources(AssetManager* assets = nullptr, AudioEngine* audio = nullptr);
		/// Deletes the primitive meshes it made; the registered objects are not touched.
		~SceneResources();
		///@{
		/// Not copyable: the primitives have one owner.
		SceneResources(const SceneResources&) = delete;
		SceneResources& operator=(const SceneResources&) = delete;
		///@}
		///@{
		/// Moves the registrations and the primitives.
		SceneResources(SceneResources&&) noexcept;
		SceneResources& operator=(SceneResources&&) noexcept;
		///@}

		/// The AssetManager given to the constructor, or null.
		AssetManager* GetAssets() const;
		/// The AudioEngine given to the constructor, or null.
		AudioEngine* GetAudio() const;

		///@{
		/// Registers the object under a name. Returns false, with a warning, for an empty name, a
		/// name already used by this type, a null pointer, or an object that already has a name.
		/// `Add(name, nullptr)` is ambiguous between the overloads: pass a typed null. Names are
		/// per type, so a mesh and a material may share one. Mesh, Material and Texture
		/// are tracked by their GetId() (read here, so they must be live); the rest by address:
		/// Remove an object before you free it.
		bool Add(std::string_view name, Mesh* mesh);
		bool Add(std::string_view name, Material* material);
		bool Add(std::string_view name, Texture* texture);
		bool Add(std::string_view name, Font* font);
		bool Add(std::string_view name, Model* model);
		bool Add(std::string_view name, Environment* environment);
		bool Add(std::string_view name, IrradianceVolume* volume);
		bool Add(std::string_view name, ParticleEffect* effect);
		bool Add(std::string_view name, std::shared_ptr<AudioClip> clip);
		///@}

		/// The object registered as `name`, or null. T is Mesh, Material, Texture, Font, Model,
		/// Environment, IrradianceVolume, ParticleEffect or AudioClip (see FindAudioClip for shared ownership).
		template<typename T>
		T* Find(std::string_view name) const;
		/// The clip registered as `name`, or null.
		std::shared_ptr<AudioClip> FindAudioClip(std::string_view name) const;
		/// The name the object was registered under, or null; the pointer lasts until the next Add
		/// or Remove of that type. For Mesh, Material and Texture this reads GetId().
		template<typename T>
		const std::string* NameOf(const T* object) const;
		/// Forgets the name. True when it existed. Never deletes the object.
		template<typename T>
		bool Remove(std::string_view name);

		/// The box mesh of these dimensions, created on the first request and owned here; the same
		/// pointer for the same dimensions. Null, with a warning, for a width, height or depth that
		/// is not above 0 and finite or is above k_MaxPrimitiveExtent.
		Mesh* GetBox(float width, float height, float depth);
		/// The sphere mesh of these parameters (after Mesh::CreateSphere's clamp of rings to 2 and
		/// segments to 3), created on the first request and owned here. Null, with a warning, for a
		/// radius that is not above 0 and finite or is above k_MaxPrimitiveExtent, or for rings or
		/// segments above k_MaxSphereDivisions.
		Mesh* GetSphere(float radius, uint32_t rings, uint32_t segments);

	private:
		std::unique_ptr<Internal::SceneResourcesData> m_Data;
	};

}
