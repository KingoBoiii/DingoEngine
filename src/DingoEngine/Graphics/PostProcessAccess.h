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
		// The last state read back for the view-th Begin of a frame that measured exposure; empty before a read
		// lands, or with the readback off.
		static std::optional<ExposureReadout> GetExposureState(const PostProcessStack& post, uint32_t view = 0);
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
