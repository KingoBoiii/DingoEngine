#pragma once
#include "DingoEngine/Graphics/Renderer3D.h"

#include <algorithm>

namespace Dingo::Internal
{

	struct Renderer3DAccess
	{
		// The bounds EndScene would work out for this mesh at this transform; false (and empty bounds)
		// for a non-affine transform, which is never culled.
		static bool WorldBounds(const Mesh& mesh, const glm::mat4& transform, AABB& bounds);

		// SubmitMesh with bounds from WorldBounds above for the same mesh bounds and transform, so
		// EndScene skips working them out again.
		static void SubmitMesh(Renderer3D& renderer, const Mesh* mesh, const glm::mat4& transform, const glm::vec4& color, Material* material, ShadowCasting shadows,
			uint32_t shadowGroups, float cullDistance, const SurfaceOverride* surface, const AABB& bounds, bool bounded)
		{
			renderer.SubmitMeshWithBounds(mesh, transform, color, material, shadows, shadowGroups, cullDistance, surface, &bounds, bounded);
		}

		// The froxel volume's textures for tests: the integrated volume, and the scatter volume the latest
		// scene that dispatched wrote (null before any did).
		static Texture* VolumetricIntegrated(const Renderer3D& renderer) { return renderer.m_VolumetricIntegrated; }
		static Texture* VolumetricScatter(const Renderer3D& renderer) { return renderer.m_VolumetricScatter[renderer.m_VolumetricPass]; }
		// The scatter texture the temporal history lives in, and the frame it was written (~0 for none).
		static Texture* VolumetricHistory(const Renderer3D& renderer) { return renderer.m_VolumetricScatter[renderer.m_VolumetricHistory]; }
		static uint64_t VolumetricHistoryFrame(const Renderer3D& renderer) { return renderer.m_VolumetricHistoryFrame; }

		// The FogVolume records and counts the latest scene's PrepareVolumetrics kept (froxel volumes first,
		// then Raymarch ones), for tests; they are rewritten each scene.
		static const Renderer3D::FogVolumeData& FogVolumeRecords(const Renderer3D& renderer) { return renderer.m_FogVolumeData; }
		static uint32_t FogVolumeFroxelCount(const Renderer3D& renderer) { return renderer.m_FogVolumeFroxelCount; }
		static uint32_t FogVolumeRaymarchCount(const Renderer3D& renderer) { return renderer.m_FogVolumeRaymarchCount; }

		// Asks the next scene that dispatches the froxel volume to copy one slice of the scatter or the
		// integrated volume into VolumetricSlice (one request, answered once): the in-scatter, or with
		// `alpha` the alpha (transmittance of the integrated volume, extinction of the scatter one),
		// both times `exposure`. The texture has the grid's x and y size; null until a request is answered.
		static void RequestVolumetricSlice(Renderer3D& renderer, bool scatter, bool alpha, uint32_t slice, float exposure)
		{
			renderer.m_SliceRequest = { true, scatter, alpha, slice, exposure };
		}
		static Texture* VolumetricSlice(const Renderer3D& renderer) { return renderer.m_VolumetricSlice; }

		// The Raymarch FogVolume pass's low-resolution scatter (rgb = L, a = T) and view-distance textures and the composite material, for tests; null before a scene drew one.
		static Texture* RaymarchScatter(const Renderer3D& renderer) { return renderer.m_RaymarchScatter; }
		static Texture* RaymarchDepth(const Renderer3D& renderer) { return renderer.m_RaymarchDepth; }
		static Material* RaymarchComposite(const Renderer3D& renderer) { return renderer.m_RaymarchComposite; }

		// Whether the shadow pass keeps the tiles whose view and casters are unchanged (on by default). Off
		// clears and redraws the whole atlas every scene, for A/B captures and the F4 panel.
		static bool ShadowCacheEnabled(const Renderer3D& renderer) { return renderer.m_ShadowCacheEnabled; }
		static void SetShadowCacheEnabled(Renderer3D& renderer, bool enabled) { renderer.m_ShadowCacheEnabled = enabled; }
		// Off draws every caster into every dirty view, as before #398, for an A/B; a change redraws every tile.
		static void SetShadowViewListsEnabled(Renderer3D& renderer, bool enabled)
		{
			if (renderer.m_ShadowViewListsEnabled != enabled)
				renderer.InvalidateShadowCache();
			renderer.m_ShadowViewListsEnabled = enabled;
		}
		// Atlas instances of the last scene that drew shadows: one per caster draw and view, times the copies of an instanced one.
		static uint32_t ShadowInstancesDrawn(const Renderer3D& renderer) { return renderer.m_ShadowInstancesDrawn; }
		// Off: PCSS reads only the first depth layer even with SecondDepthLayer set, for the second layer's A/B.
		static void SetShadowLayerEnabled(Renderer3D& renderer, bool enabled) { renderer.m_ShadowLayerEnabled = enabled; }

		// The cascade update interval the latest scene with cascades used, after a light's override.
		static uint32_t CascadeInterval(const Renderer3D& renderer) { return renderer.m_CascadeInterval; }

		// The transmittance below which a Raymarch volume's march stops; 0 marches every step, for tests that compare against it.
		static void SetRaymarchEarlyOut(Renderer3D& renderer, float transmittance) { renderer.m_RaymarchEarlyOut = transmittance; }
		static float RaymarchEarlyOut(const Renderer3D& renderer) { return renderer.m_RaymarchEarlyOut; }

		// Global illumination: on by default; off draws every scene as if it had no irradiance volume.
		static bool GlobalIlluminationEnabled(const Renderer3D& renderer) { return renderer.m_GIEnabled; }
		static void SetGlobalIlluminationEnabled(Renderer3D& renderer, bool enabled) { renderer.m_GIEnabled = enabled; }
		static bool GlobalIlluminationDebugView(const Renderer3D& renderer) { return renderer.m_GIDebugView; }
		static void SetGlobalIlluminationDebugView(Renderer3D& renderer, bool enabled) { renderer.m_GIDebugView = enabled; }
		static bool GlobalIlluminationShowProbes(const Renderer3D& renderer) { return renderer.m_GIShowProbes; }
		static void SetGlobalIlluminationShowProbes(Renderer3D& renderer, bool show) { renderer.m_GIShowProbes = show; }
		using GIVolumeDebug = Renderer3D::GIVolumeDebug;
		static uint32_t GlobalIlluminationDebugCount(const Renderer3D& renderer) { return renderer.m_GIDebugCount; }
		static uint32_t GlobalIlluminationDebugLights(const Renderer3D& renderer) { return renderer.m_GIDebugLights; }
		static const GIVolumeDebug& GlobalIlluminationDebug(const Renderer3D& renderer, uint32_t slot) { return renderer.m_GIDebug[slot]; }
		static float GlobalIlluminationSpecularOcclusion(const Renderer3D& renderer) { return renderer.m_GISpecularOcclusion; }
		static void SetGlobalIlluminationSpecularOcclusion(Renderer3D& renderer, float strength) { renderer.m_GISpecularOcclusion = std::clamp(strength, 0.0f, 1.0f); }
		// Five composed vec4 per probe, the volumes of the last GI scene back to back (Internal::GI::ComposedProbe).
		static GraphicsBuffer* GIProbeBuffer(const Renderer3D& renderer) { return renderer.m_GIProbeBuffer; }
		// The last GI scene's Internal::GI::ComposeData and Internal::GI::VolumeRecord[k_MaxGIVolumes], as bytes.
		static const std::vector<uint8_t>& GIComposeData(const Renderer3D& renderer) { return renderer.m_GIComposeData; }
		static const std::vector<uint8_t>& GIVolumeRecords(const Renderer3D& renderer) { return renderer.m_GIVolumeRecords; }
	};

}
