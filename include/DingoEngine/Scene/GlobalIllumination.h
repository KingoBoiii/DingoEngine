#pragma once
#include "DingoEngine/Graphics/IrradianceVolume.h"
#include "DingoEngine/Scene/Entity.h"

#include <cstdint>
#include <memory>
#include <string>

namespace Dingo
{

	class Scene;

	/// Where a GIBake is.
	enum class GIBakeState : uint8_t
	{
		Idle, ///< Not started, or reset by a failed Start.
		Gathering, ///< Waiting for the average colour of the static meshes' PBR textures to read back.
		Tracing, ///< Tracing probes on the CPU.
		Done, ///< Finished: GetResult holds the volume.
		Failed, ///< Start or the bake failed: GetError says why.
		Cancelled ///< Stopped by Cancel.
	};

	/// Bakes one GIVolumeComponent's probes on the CPU from the scene's static geometry: every active,
	/// visible MeshRendererComponent with Static = true and a Transform3DComponent whose bounds come within
	/// one volume diagonal (the length of Size) of the box. Skinned and dynamic meshes, and static ones
	/// farther away, neither block nor bounce light. A mesh's bounce colour is its decoded colour times,
	/// for a PBR material, BaseColor, the decoded average of its albedo map and 1 - metallic (the
	/// material's or the SurfaceOverride's Metallic times the average blue of its metallic-roughness
	/// map); its glow is the material's (or the SurfaceOverride's) emissive colour times strength,
	/// decoded for a lit material, and for PBR times the average of its emissive map. Start reads the scene once, so the scene may change
	/// or go away while the bake runs; Step and Run never touch it again. Everything runs on the main
	/// thread, with Step's work spread over the job workers.
	///
	/// Typical use: Start, then Step(budget) once a frame until it returns true, then
	/// `component.Data = IrradianceVolume::Create(*bake.GetResult())` (the caller owns that volume) or
	/// `bake.GetResult()->Save(path)` to keep it as a .dgi asset; check GetState() == GIBakeState::Done
	/// first, since GetResult is null after a failure or Cancel.
	class GIBake
	{
	public:
		/// An idle bake.
		GIBake();
		/// Cancels an unfinished bake.
		~GIBake();
		/// Not copyable: it owns the bake's working memory.
		GIBake(const GIBake&) = delete;
		/// Not copyable: it owns the bake's working memory.
		GIBake& operator=(const GIBake&) = delete;

		/// Starts baking `volume`'s GIVolumeComponent with its own Bake settings, replacing any earlier
		/// bake. False (with GetError and state Failed) when the entity has no GIVolumeComponent or
		/// Transform3DComponent, or the volume needs more than IrradianceVolumeData::k_MaxProbes probes.
		bool Start(Scene& scene, Entity volume);
		/// Start with `settings` in place of the component's Bake. Empty SunDirections take the first
		/// enabled DayNightCycleComponent's path from 6 to 18 hours in SunAngles keys, else the first
		/// active DirectionalLightComponent's direction at Start, else no sun (the renderer's default
		/// light, used when a scene has none, bounces nothing). Scene::IsGlobalIlluminationStale compares
		/// against the component's own Bake, so a volume baked with other settings reads as stale.
		bool Start(Scene& scene, Entity volume, const GIBakeSettings& settings);
		/// Works for about budgetMs milliseconds (at least one batch of probes); true once the bake is
		/// no longer Gathering or Tracing. While Gathering it only checks the texture readbacks, which
		/// arrive at the start of a later frame when Start ran inside one.
		bool Step(double budgetMs);
		/// Steps to the end and returns true when Done. Returns false, still Gathering, when texture
		/// readbacks are outstanding: they can't arrive inside the frame, so Step across frames instead.
		/// None are when Start ran in Layer::OnAttach or no static mesh's PBR material has an albedo,
		/// emissive or metallic-roughness map of its own (the engine's white placeholders read nothing).
		bool Run();
		/// Stops the bake; the state becomes Cancelled and the result is dropped.
		void Cancel();

		/// See GIBakeState.
		GIBakeState GetState() const;
		/// Fraction done, 0 to 1.
		float GetProgress() const;
		/// The baked volume, with BakeHash set for Scene::IsGlobalIlluminationStale; null unless Done.
		const IrradianceVolumeData* GetResult() const;
		/// Why the bake failed; empty otherwise.
		const std::string& GetError() const;

	private:
		struct State;
		std::unique_ptr<State> m_State;
	};

}
