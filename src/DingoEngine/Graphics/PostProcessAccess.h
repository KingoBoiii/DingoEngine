#pragma once
#include "DingoEngine/Graphics/PostProcess.h"

#include <optional>

namespace Dingo::Internal
{

	// Mirrors ExposureState in AutoExposure.glsl.
	struct ExposureReadout
	{
		float AdaptedEV = 0.0f;
		float TargetEV = 0.0f;
		float AverageEV = 0.0f;
		uint32_t Initialised = 0;
	};
	static_assert(sizeof(ExposureReadout) == 16, "ExposureReadout must match ExposureState in AutoExposure.glsl");

	struct PostProcessAccess
	{
		// Reads every view's exposure state back every 4th frame while on. The read blocks on the GPU copy, so it
		// is for the test app and the debug panel while it is open, never on by default.
		static void SetExposureReadback(PostProcessStack& post, bool enabled);
		// The readback on until a few frames after the last call, for a reader drawn every frame that gets no
		// "closed" event (the F4 panel). Independent of SetExposureReadback.
		static void KeepExposureReadback(PostProcessStack& post);
		// The last state read back for a view stepped most recently; empty as GetExposureState.
		static std::optional<ExposureReadout> GetLatestExposureState(const PostProcessStack& post);
		// The last state read back for the view of `key` (Internal::MakeExposureKey); empty before a read lands,
		// for a view that doesn't exist, or with the readback off.
		static std::optional<ExposureReadout> GetExposureState(const PostProcessStack& post, uint64_t key);
		// Views with an exposure state, freed ones not counted.
		static uint32_t GetExposureViewCount(const PostProcessStack& post);
		// The view key the next Begin mixes into its exposure key (SceneRenderer: the camera's UUID), so a
		// camera keeps its eye whatever order the frame's Begins come in. Taken by that Begin, effective or not.
		static void SetNextViewKey(PostProcessStack& post, uint64_t viewKey);
		// Every view snaps to its measurement at its next step instead of adapting.
		static void ResetExposure(PostProcessStack& post);
		// Whether `target` is the scene target of an open Begin that runs the HDR chain: the only case where
		// AO, raymarch volumes and soft particles can draw. An anti-aliasing-only Begin (Enabled false) is not.
		static bool HasHdrSceneTarget(const PostProcessStack& post, const Framebuffer* target);
		// ApplyAmbientOcclusion, reporting whether this call copied the scene depth (AO's apply pass copies it).
		static bool ApplyAmbientOcclusion(PostProcessStack& post);
		// The scene depth copied again, for a pass drawn after the scene changed it (the sky, the batches)
		// that CopySceneDepth's once-per-Begin copy missed; `current` keeps a copy the caller just made.
		// nullptr while no Begin is open.
		static Texture* RefreshSceneDepth(PostProcessStack& post, bool current);
		// The froxel volume AO's apply pass fades the occlusion by, with Renderer3D::CameraData's VolumeParams
		// and VolumeGrid, until the next Begin. It must stay alive until then. No-op while no Begin is open.
		static void SetAmbientOcclusionVolume(PostProcessStack& post, Texture* volume, const glm::vec4& params, const glm::vec4& grid);
		// Forgets `volume` if it is the one handed over: its renderer is about to fill it for another view.
		static void DropAmbientOcclusionVolume(PostProcessStack& post, const Texture* volume);
	};

}
