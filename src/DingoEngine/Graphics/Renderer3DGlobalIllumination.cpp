#include "depch.h"
#include "DingoEngine/Graphics/Renderer3D.h"
#include "DingoEngine/Graphics/ComputePass.h"
#include "DingoEngine/Graphics/EngineShaders.h"
#include "DingoEngine/Graphics/GICompose.h"
#include "DingoEngine/Graphics/IrradianceVolumeAccess.h"
#include "DingoEngine/Graphics/MaterialAccess.h"
#include "DingoEngine/Graphics/UnmanagedShaderWatch.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace Dingo
{

	namespace
	{
		static_assert(Renderer3D::k_MaxGIVolumes == Internal::GI::k_MaxVolumes, "the shaders size their arrays for four volumes");

		constexpr float k_MaxGIIntensity = 16.0f;
		constexpr float k_GISpecularOcclusion = 1.0f;

		template<typename T>
		void AppendBytes(std::vector<uint8_t>& bytes, const T& value)
		{
			const size_t at = bytes.size();
			bytes.resize(at + sizeof(T));
			std::memcpy(bytes.data() + at, &value, sizeof(T));
		}

		float BoxVolume(const IrradianceVolumeData& data)
		{
			const glm::vec3 extent = glm::vec3(glm::max(data.Counts, glm::uvec3(1u))) * data.Spacing;
			return extent.x * extent.y * extent.z;
		}
	}

	bool Renderer3D::SubmitIrradianceVolume(const IrradianceVolume* volume, const glm::vec3& origin, const GIVolumeSettings& settings)
	{
		const bool finite = std::isfinite(origin.x) && std::isfinite(origin.y) && std::isfinite(origin.z) && std::isfinite(settings.Intensity)
			&& std::isfinite(settings.NormalBias) && std::isfinite(settings.ViewBias) && std::isfinite(settings.PathTolerance);
		if (!volume || !finite || settings.Intensity < 0.0f || settings.Intensity > k_MaxGIIntensity || settings.PathTolerance < 0.0f)
		{
			if (!m_GIWarned)
				DE_CORE_WARN("Renderer3D::SubmitIrradianceVolume: ignored a {} (a null volume, a non-finite value, an Intensity outside 0 to 16 or a negative PathTolerance)",
					volume ? "volume with bad settings" : "null volume");
			m_GIWarned = true;
			return false;
		}
		if (m_GIVolumes.size() >= k_MaxPendingGIVolumes)
		{
			if (!m_GIBudgetWarned)
				DE_CORE_WARN("Renderer3D: more than {} irradiance volumes submitted in one scene; the rest are dropped", k_MaxPendingGIVolumes);
			m_GIBudgetWarned = true;
			return false;
		}

		SubmittedGIVolume submitted;
		submitted.Volume = volume;
		submitted.Origin = origin;
		submitted.Settings = settings;
		submitted.Order = static_cast<uint32_t>(m_GIVolumes.size());
		m_GIVolumes.push_back(submitted);
		return true;
	}

	bool Renderer3D::CreateGlobalIlluminationResources()
	{
		const Internal::GI::VolumeRecord noRecords[k_MaxGIVolumes] = {};
		const Internal::GI::ComposedProbe noProbe = {};
		const uint16_t noMoments[2] = { 0, 0 };
		m_GIVolumeBuffer = GraphicsBuffer::CreateStorageBuffer(sizeof(noRecords), "Renderer3D_GIVolumes", noRecords);
		m_GIProbeBuffer = GraphicsBuffer::CreateStorageBuffer(sizeof(noProbe), "Renderer3D_GIProbes", &noProbe);
		m_GIProbeCapacity = 1;
		m_GIComposeBuffer = GraphicsBuffer::Create(GraphicsBufferParams()
			.SetDebugName("Renderer3D_GIComposeData")
			.SetByteSize(sizeof(Internal::GI::ComposeData))
			.SetType(BufferType::UniformBuffer)
			.SetIsVolatile(true)
			.SetUpload(BufferUpload::Deferred)
			.SetMaxWritesPerFrame(k_MaxScenesPerFrame));
		m_GIPlaceholderAtlas = Texture::Create(TextureParams()
			.SetDebugName("Renderer3D_GIPlaceholderAtlas")
			.SetWidth(1)
			.SetHeight(1)
			.SetFormat(TextureFormat::RG16F)
			.SetDimension(TextureDimension::Texture2D)
			.SetInitialData(noMoments));
		for (Texture*& atlas : m_GIAtlases)
			atlas = m_GIPlaceholderAtlas;
		return m_GIVolumeBuffer && m_GIProbeBuffer && m_GIComposeBuffer && m_GIPlaceholderAtlas;
	}

	void Renderer3D::DestroyGlobalIlluminationResources()
	{
		for (ComputePass*& pass : m_GIComposePasses)
			DestroyAndDelete(pass);
		for (uint64_t& id : m_GIComposeSourceIds)
			id = 0;
		for (uint64_t& id : m_GIComposeProbeIds)
			id = 0;
		if (m_GIComposeShader)
		{
			Internal::UnwatchUnmanagedShader(m_GIComposeShader);
			DestroyAndDelete(m_GIComposeShader);
		}
		m_GIComposeShaderAttempted = false;
		DestroyAndDelete(m_GIVolumeBuffer);
		DestroyAndDelete(m_GIProbeBuffer);
		DestroyAndDelete(m_GIComposeBuffer);
		DestroyAndDelete(m_GIPlaceholderAtlas);
		for (Texture*& atlas : m_GIAtlases)
			atlas = nullptr;
		m_GIProbeCapacity = 0;
		m_GIComposeKey.clear();
	}

	void Renderer3D::BindGlobalIllumination(Material* material)
	{
		Internal::MaterialAccess::SetGlobalIlluminationResources(material, m_GIVolumeBuffer, m_GIProbeBuffer, m_GIAtlases);
	}

	void Renderer3D::PrepareGlobalIllumination()
	{
		m_CameraData.GIParams = glm::vec4(0.0f);
		for (Texture*& atlas : m_GIAtlases)
			atlas = m_GIPlaceholderAtlas;
		if (!m_GIEnabled || m_GIVolumes.empty() || !m_GIVolumeBuffer || !m_GIProbeBuffer || !m_GIComposeBuffer || !m_IblIrradiance)
			return;

		std::vector<SubmittedGIVolume> kept;
		kept.reserve(m_GIVolumes.size());
		for (const SubmittedGIVolume& volume : m_GIVolumes)
		{
			if (Internal::IrradianceVolumeAccess::GetSource(volume.Volume) && Internal::IrradianceVolumeAccess::GetVisibility(volume.Volume))
				kept.push_back(volume);
		}
		std::stable_sort(kept.begin(), kept.end(), [](const SubmittedGIVolume& a, const SubmittedGIVolume& b)
		{
			if (a.Settings.Priority != b.Settings.Priority)
				return a.Settings.Priority > b.Settings.Priority;
			return BoxVolume(a.Volume->GetData()) < BoxVolume(b.Volume->GetData());
		});
		if (kept.size() > k_MaxGIVolumes)
		{
			if (!m_GIBudgetWarned)
				DE_CORE_WARN("Renderer3D: a scene submitted {} irradiance volumes; only the first {} by priority and size light it", kept.size(), k_MaxGIVolumes);
			m_GIBudgetWarned = true;
			kept.resize(k_MaxGIVolumes);
		}
		if (kept.empty())
			return;

		Internal::GI::ComposeData compose;
		compose.Sky = glm::vec4(m_CameraData.EnvironmentParams.x, m_CameraData.EnvironmentParams.y, 0.0f, 0.0f);
		compose.Ambient = glm::vec4(Internal::GI::SrgbToLinear(glm::vec3(m_CameraData.AmbientColor)), 0.0f);
		Internal::GI::VolumeRecord records[k_MaxGIVolumes] = {};
		const uint32_t lightCount = static_cast<uint32_t>(std::clamp(m_CameraData.LightCounts.x, 0, static_cast<int>(k_MaxDirectionalLights)));
		glm::vec4 lightDirections[k_MaxDirectionalLights];
		glm::vec4 lightColors[k_MaxDirectionalLights];
		for (uint32_t i = 0; i < lightCount; ++i)
		{
			lightDirections[i] = m_CameraData.DirectionalLights[i].Direction;
			lightColors[i] = m_CameraData.DirectionalLights[i].Color;
		}

		const uint32_t volumeCount = static_cast<uint32_t>(kept.size());
		uint32_t probeCount = 0;
		for (uint32_t v = 0; v < volumeCount; ++v)
		{
			const IrradianceVolumeData& data = kept[v].Volume->GetData();
			records[v] = Internal::GI::MakeVolumeRecord(data, kept[v].Origin, kept[v].Settings, probeCount);
			Internal::GI::ComputeChannelScales(data, kept[v].Settings, lightDirections, lightColors, lightCount, &compose.Scales[v * Internal::GI::k_MaxChannels]);
			m_GIAtlases[v] = Internal::IrradianceVolumeAccess::GetVisibility(kept[v].Volume);
			probeCount += data.GetProbeCount();
		}

		// Scenes earlier in the frame keep the buffer they drew with, as the object buffer does.
		if (probeCount > m_GIProbeCapacity)
		{
			const uint64_t capacity = std::max<uint64_t>(m_GIProbeCapacity * 2, probeCount);
			GraphicsBuffer* grown = GraphicsBuffer::CreateStorageBuffer(capacity * sizeof(Internal::GI::ComposedProbe), "Renderer3D_GIProbes");
			if (!grown)
			{
				if (!m_GIFailedWarned)
					DE_CORE_ERROR("Renderer3D: the irradiance probe buffer could not grow to {} probes; scenes draw without global illumination", capacity);
				m_GIFailedWarned = true;
				for (Texture*& atlas : m_GIAtlases)
					atlas = m_GIPlaceholderAtlas;
				return;
			}
			m_RetiredArenaBuffers.emplace_back(m_GIProbeBuffer, Renderer::GetFrameIndex());
			m_GIProbeBuffer = grown;
			m_GIProbeCapacity = capacity;
			m_GIComposeKey.clear();
		}

		std::vector<uint8_t> key;
		AppendBytes(key, m_GIProbeBuffer->GetId());
		for (uint32_t v = 0; v < volumeCount; ++v)
		{
			AppendBytes(key, kept[v].Volume->GetId());
			AppendBytes(key, kept[v].Volume->GetGeneration());
			AppendBytes(key, records[v].Counts.w);
		}
		AppendBytes(key, m_GIComposeShader ? m_GIComposeShader->GetGeneration() : 0u);
		Internal::GI::ComposeData keyed = compose;
		if (compose.Sky.x > 0.5f)
		{
			// The kernel reads only the environment's L0, which the rotation doesn't change, and no ambient.
			keyed.Ambient = glm::vec4(0.0f);
			AppendBytes(key, m_IblSourceId);
			AppendBytes(key, m_IblSourceGeneration);
		}
		AppendBytes(key, keyed);

		m_GIComposeData.resize(sizeof(compose));
		std::memcpy(m_GIComposeData.data(), &compose, sizeof(compose));
		m_GIVolumeRecords.resize(sizeof(records));
		std::memcpy(m_GIVolumeRecords.data(), records, sizeof(records));

		if (key != m_GIComposeKey)
		{
			m_GIComposeKey.clear();
			const IrradianceVolume* volumes[k_MaxGIVolumes] = {};
			for (uint32_t v = 0; v < volumeCount; ++v)
				volumes[v] = kept[v].Volume;
			if (!ComposeGlobalIllumination(volumes, volumeCount))
			{
				for (Texture*& atlas : m_GIAtlases)
					atlas = m_GIPlaceholderAtlas;
				return;
			}
			m_GIComposeKey = std::move(key);
			m_Statistics.GIComposes = 1;
		}

		Renderer::Upload(m_GIVolumeBuffer, records, sizeof(records));
		m_CameraData.GIParams = glm::vec4(static_cast<float>(volumeCount), 0.0f, k_GISpecularOcclusion, 0.0f);
		m_Statistics.GIVolumes = volumeCount;
		m_Statistics.GIProbes = probeCount;
	}

	bool Renderer3D::ComposeGlobalIllumination(const IrradianceVolume* const* volumes, uint32_t volumeCount)
	{
		if (!m_GIComposeShaderAttempted)
		{
			m_GIComposeShaderAttempted = true;
			m_GIComposeShader = Internal::CreateEngineShader(ShaderParams().SetName("GlobalIlluminationComposeShader"), "GlobalIlluminationCompose.glsl");
			if (m_GIComposeShader)
				Internal::WatchUnmanagedShader(m_GIComposeShader);
		}
		if (!m_GIComposeShader || !m_GIComposeShader->IsValid())
		{
			if (!m_GIFailedWarned)
				DE_CORE_ERROR("Renderer3D: the global illumination compose shader failed to build; scenes draw without global illumination");
			m_GIFailedWarned = true;
			return false;
		}

		const Internal::GI::ComposeData* compose = reinterpret_cast<const Internal::GI::ComposeData*>(m_GIComposeData.data());
		const Internal::GI::VolumeRecord* records = reinterpret_cast<const Internal::GI::VolumeRecord*>(m_GIVolumeRecords.data());
		Renderer::Upload(m_GIComposeBuffer, compose, sizeof(Internal::GI::ComposeData));

		for (uint32_t v = 0; v < volumeCount; ++v)
		{
			const IrradianceVolume* volume = volumes[v];
			ComputePass*& pass = m_GIComposePasses[v];
			if (!pass)
			{
				pass = ComputePass::Create(ComputePassParams().SetDebugName("Renderer3D GI compose").SetShader(m_GIComposeShader));
				if (!pass)
					return false;
				pass->SetUniformBuffer(0, m_GIComposeBuffer);
				pass->SetStorageBuffer(2, m_IblIrradiance);
				m_GIComposeSourceIds[v] = 0;
				m_GIComposeProbeIds[v] = 0;
			}
			if (m_GIComposeProbeIds[v] != m_GIProbeBuffer->GetId())
			{
				pass->SetStorageBuffer(3, m_GIProbeBuffer);
				m_GIComposeProbeIds[v] = m_GIProbeBuffer->GetId();
			}

			GraphicsBuffer* source = Internal::IrradianceVolumeAccess::GetSource(volume);
			if (m_GIComposeSourceIds[v] != source->GetId())
			{
				pass->SetStorageBuffer(1, source);
				m_GIComposeSourceIds[v] = source->GetId();
			}

			const IrradianceVolumeData& data = volume->GetData();
			const uint32_t probes = data.GetProbeCount();
			const uint32_t push[4] = { v, probes, static_cast<uint32_t>(data.Channels.size()), static_cast<uint32_t>(records[v].Counts.w) };
			pass->SetPushConstants(push, sizeof(push));
			if (!Renderer::Dispatch(pass, (probes + 63) / 64, 1, 1))
				return false;
		}
		return true;
	}

}
