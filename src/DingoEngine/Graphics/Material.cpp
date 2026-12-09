#include "depch.h"
#include "DingoEngine/Graphics/RendererBackend.h"
#include "DingoEngine/Graphics/Material.h"
#include "DingoEngine/Graphics/Renderer.h"
#include "DingoEngine/Graphics/GraphicsDevice.h"
#include "PushConstants.h"
#include "SampleCount.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <iterator>

namespace Dingo
{

	namespace
	{
		// Combine a value into a running hash seed (FNV-style mix).
		void HashCombine(size_t& seed, size_t value)
		{
			seed ^= value + 0x9e3779b9ull + (seed << 6) + (seed >> 2);
		}

		// Lays out the pipeline-cache key's inputs; absent resources stay 0 so every value keeps its position.
		// False when the layout's attributes don't fit: only the fixed values are laid out then.
		bool CollectCacheKeyInputs(size_t* values, uint32_t& count, uint32_t capacity, const VertexLayout& layout, Framebuffer* framebuffer, CullMode cullMode, const GraphicsBuffer* sceneBuffer, const GraphicsBuffer* skinBuffer, const GraphicsBuffer* shadowBuffer, const Texture* shadowAtlas, const Sampler* shadowSampler, const Texture* shadowLayer, bool objectBuffer,
			bool instanceBuffer, const GraphicsBuffer* instanceDrawBuffer, bool skinPalette, const GraphicsBuffer* environmentSh, const Texture* environmentSpecular,
			const Texture* environmentBrdf, const Sampler* environmentSampler,
			const Texture* volumetricFog, const Sampler* volumetricSampler, size_t globalIllumination)
		{
			auto id = [](const auto* object) { return object ? static_cast<size_t>(object->GetId()) : size_t(0); };
			uint32_t n = 0;
			values[n++] = globalIllumination;
			values[n++] = id(volumetricFog);
			values[n++] = volumetricFog ? id(volumetricSampler) : 0;
			values[n++] = id(environmentSh);
			values[n++] = environmentSh ? id(environmentSpecular) : 0;
			values[n++] = environmentSh ? id(environmentBrdf) : 0;
			values[n++] = environmentSh ? id(environmentSampler) : 0;
			values[n++] = skinPalette ? 1 : 0;
			values[n++] = objectBuffer ? 1 : 0;
			values[n++] = instanceBuffer ? 1 : 0;
			values[n++] = id(instanceDrawBuffer);
			values[n++] = static_cast<size_t>(cullMode);
			values[n++] = id(framebuffer);
			values[n++] = id(sceneBuffer);
			values[n++] = id(skinBuffer);
			values[n++] = id(shadowBuffer);
			values[n++] = id(shadowAtlas);
			values[n++] = id(shadowSampler);
			values[n++] = id(shadowLayer);
			values[n++] = static_cast<size_t>(layout.Stride);
			values[n++] = layout.Attributes.size();
			count = n;
			if (n + 2 * layout.Attributes.size() > capacity)
				return false;
			for (const auto& attr : layout.Attributes)
			{
				values[n++] = static_cast<size_t>(attr.Format);
				values[n++] = static_cast<size_t>(attr.Offset);
			}
			count = n;
			return true;
		}

		size_t HashCacheKeyInputs(const size_t* values, uint32_t count, bool complete, const VertexLayout& layout)
		{
			size_t seed = 0;
			for (uint32_t i = 0; i < count; ++i)
				HashCombine(seed, values[i]);
			if (!complete)
			{
				for (const auto& attr : layout.Attributes)
				{
					HashCombine(seed, static_cast<size_t>(attr.Format));
					HashCombine(seed, static_cast<size_t>(attr.Offset));
				}
			}
			return seed;
		}
	}

	/**************************************************
	***		FACTORY										***
	**************************************************/

	Material* Material::Create(Shader* shader)
	{
		return Create(MaterialParams().SetShader(shader));
	}

	Material* Material::Create(const MaterialParams& params)
	{
		return new Material(params);
	}

	Material::Material(const MaterialParams& params)
		: m_Params(params)
	{}

	uint64_t Material::AllocateId()
	{
		static std::atomic<uint64_t> s_NextId{ 1 };
		return s_NextId.fetch_add(1, std::memory_order_relaxed);
	}

	Material::~Material()
	{
		Destroy();
	}

	void Material::Destroy()
	{
		InvalidatePipelineCache();
		DestroyAndDelete(m_UniformBuffer);
	}

	/**************************************************
	***		RESOURCE BINDINGS							***
	**************************************************/

	void Material::SetTexture(uint32_t slot, Texture* texture)
	{
		DE_CORE_ASSERT(slot < k_MaxTextureSlots, "Texture slot out of range");
		if (Internal::GetTextureSampleCount(texture) > 1)
		{
			DE_CORE_ERROR("Material::SetTexture: '{}' is multisampled and can't be bound as a material texture; resolve it first.", texture->GetParams().DebugName);
			return;
		}
		BindTexture(slot, texture);
	}

	void Material::BindTexture(uint32_t slot, Texture* texture)
	{
		DE_CORE_ASSERT(slot < k_MaxTextureSlots, "Texture slot out of range");
		const bool multisampled = Internal::GetTextureSampleCount(texture) > 1;
		const uint64_t textureId = texture ? texture->GetId() : 0;
		if (m_Textures[slot] == texture && m_TextureIds[slot] == textureId)
			return;

		// The slot's previous texture may already be freed, so only the format and dimension noted at set time are read.
		const bool hadTexture = m_TextureIds[slot] != 0;
		const bool sameKind = hadTexture && texture
			&& m_TextureFormats[slot] == texture->GetParams().Format
			&& m_TextureDimensions[slot] == texture->GetParams().Dimension
			&& m_TextureMultisampled[slot] == multisampled;

		m_Textures[slot] = texture;
		m_TextureIds[slot] = textureId;
		if (texture)
		{
			m_TextureFormats[slot] = texture->GetParams().Format;
			m_TextureDimensions[slot] = texture->GetParams().Dimension;
			m_TextureMultisampled[slot] = multisampled;
		}
		++m_BindingRevision;

		// Another texture of the same format and dimension in a slot the passes already bind: their pipelines
		// stay and only their binding sets are re-baked, so alternating two targets compiles nothing.
		if (sameKind)
		{
			const uint32_t binding = (m_SceneUniformBuffer ? 2u : 1u) + slot * 2;
			const Internal::MultisampledBindingScope allowMultisampled;
			for (auto& [key, entry] : m_PipelineCache)
			{
				entry.RenderPass->SetTexture(binding, texture);
				entry.RenderPass->Bake();
			}
			return;
		}
		InvalidatePipelineCache();
	}

	void Material::SetSampler(uint32_t slot, Sampler* sampler)
	{
		DE_CORE_ASSERT(slot < k_MaxSamplerSlots, "Sampler slot out of range");
		const uint64_t samplerId = sampler ? sampler->GetId() : 0;
		if (m_Samplers[slot] == sampler && m_SamplerIds[slot] == samplerId)
			return;

		m_Samplers[slot] = sampler;
		m_SamplerIds[slot] = samplerId;
		++m_BindingRevision;
		InvalidatePipelineCache();
	}

	Texture* Material::GetTexture(uint32_t slot) const
	{
		DE_CORE_ASSERT(slot < k_MaxTextureSlots, "Texture slot out of range");
		return m_Textures[slot];
	}

	Sampler* Material::GetSampler(uint32_t slot) const
	{
		DE_CORE_ASSERT(slot < k_MaxSamplerSlots, "Sampler slot out of range");
		return m_Samplers[slot];
	}

	/**************************************************
	***		UNIFORM DATA								***
	**************************************************/

	void Material::SetUniformData(const void* data, uint32_t size)
	{
		m_UniformCPUData.assign(
			static_cast<const uint8_t*>(data),
			static_cast<const uint8_t*>(data) + size);

		m_UniformUploadFrame = 0;

		if (!Internal::HasGraphicsDevice())
			return;

		// Recreate the GPU buffer if it doesn't exist or is too small.
		// This also invalidates the pipeline cache so new render passes will
		// bind the fresh buffer object.
		if (!m_UniformBuffer || m_UniformBuffer->GetByteSize() < size)
		{
			DestroyAndDelete(m_UniformBuffer);

			const std::string name = m_Params.DebugName.empty()
				? "MaterialUBO"
				: m_Params.DebugName + "_UBO";

			m_UniformBuffer = GraphicsBuffer::Create(GraphicsBufferParams()
				.SetDebugName(name)
				.SetByteSize(size)
				.SetType(BufferType::UniformBuffer)
				.SetIsVolatile(true)
				.SetUpload(BufferUpload::Deferred)
				.SetMaxWritesPerFrame(std::max(m_Params.UniformWritesPerFrame, 1u)));
			InvalidatePipelineCache();
		}
	}

	void Material::SetDrawConstants(const glm::uvec4& constants)
	{
		std::memcpy(m_PushConstants, &constants, sizeof(constants));
	}

	bool Material::SetPushConstants(const void* data, uint32_t size)
	{
		for (const char* block : { k_SkinDrawBlockName, k_InstanceDrawBlockName })
		{
			if (m_Params.Shader && m_Params.Shader->FindPushConstantBlockSize(block) > 0)
			{
				DE_CORE_ERROR("Material '{}': shader '{}' declares {}, whose push constants the renderer owns.", m_Params.DebugName, m_Params.Shader->GetParams().Name, block);
				return false;
			}
		}
		return Internal::CopyPushConstants(m_Params.Shader, data, size, m_PushConstants, "Material", m_Params.DebugName);
	}

	void Material::SetSceneUniformBuffer(GraphicsBuffer* buffer)
	{
		m_SceneUniformBuffer = buffer;
	}

	void Material::SetSkinUniformBuffer(GraphicsBuffer* buffer)
	{
		m_SkinUniformBuffer = buffer;
	}

	void Material::SetStorageBuffer(uint32_t binding, GraphicsBuffer* buffer)
	{
		for (auto it = m_StorageBuffers.begin(); it != m_StorageBuffers.end(); ++it)
		{
			if (it->Binding != binding)
				continue;
			if (buffer && it->Buffer == buffer && it->BufferId == buffer->GetId())
				return;
			if (!buffer)
			{
				m_StorageBuffers.erase(it);
				InvalidatePipelineCache();
				return;
			}

			// Another buffer at a binding the passes already have: their pipelines stay, only their
			// binding sets are re-baked, so swapping two buffers every frame compiles nothing.
			it->Buffer = buffer;
			it->BufferId = buffer->GetId();
			for (auto& [key, entry] : m_PipelineCache)
			{
				entry.RenderPass->SetStorageBuffer(binding, buffer);
				entry.RenderPass->Bake();
			}
			return;
		}
		if (!buffer)
			return;
		DE_CORE_ASSERT(m_StorageBuffers.size() < k_MaxStorageBuffers, "Material: too many storage buffers.");
		m_StorageBuffers.push_back({ binding, buffer, buffer->GetId() });
		InvalidatePipelineCache();
	}

	void Material::SetObjectBuffer(GraphicsBuffer* buffer)
	{
		RepointStorageBuffer(k_ObjectDataBlockName, m_ObjectBuffer, m_ObjectBufferId, buffer);
	}

	void Material::SetInstanceBuffers(GraphicsBuffer* records, GraphicsBuffer* draw)
	{
		RepointStorageBuffer(k_InstanceDataBlockName, m_InstanceBuffer, m_InstanceBufferId, records);
		m_InstanceDrawBuffer = draw;
	}

	void Material::SetSkinPaletteBuffer(GraphicsBuffer* palette)
	{
		RepointStorageBuffer(k_SkinPaletteBlockName, m_SkinPaletteBuffer, m_SkinPaletteBufferId, palette);
	}

	void Material::RepointStorageBuffer(const char* blockName, GraphicsBuffer*& current, uint64_t& currentId, GraphicsBuffer* buffer)
	{
		const uint64_t id = buffer ? buffer->GetId() : 0;
		if (buffer == current && id == currentId)
			return;

		// A pass built without a buffer lacks the binding, and the cache key keeps it apart.
		const int32_t binding = m_Params.Shader ? m_Params.Shader->FindStorageBufferBinding(blockName) : -1;
		if (binding >= 0 && current && buffer)
		{
			for (auto& [key, entry] : m_PipelineCache)
			{
				entry.RenderPass->SetStorageBuffer(static_cast<uint32_t>(binding), buffer);
				entry.RenderPass->Bake();
			}
		}
		current = buffer;
		currentId = id;
	}

	void Material::SetEnvironmentResources(GraphicsBuffer* irradiance, Texture* specular, Texture* brdfLut, Sampler* sampler)
	{
		m_EnvironmentSh = irradiance;
		m_EnvironmentSpecular = specular;
		m_EnvironmentBrdf = brdfLut;
		m_EnvironmentSampler = sampler;
	}

	void Material::SetVolumetricResources(Texture* volume, Sampler* sampler)
	{
		m_VolumetricFog = volume;
		m_VolumetricSampler = sampler;
	}

	void Material::SetGlobalIlluminationResources(GraphicsBuffer* volumes, GraphicsBuffer* probes, Texture* const* visibility)
	{
		GraphicsBuffer* buffers[2] = { volumes, probes };
		GraphicsBuffer** current[2] = { &m_GIVolumes, &m_GIProbes };
		Texture* atlases[4] = {};
		bool complete = volumes && probes;
		bool wasComplete = m_GIVolumes && m_GIProbes;
		bool changed = false;
		for (uint32_t i = 0; i < 2; ++i)
			changed = changed || *current[i] != buffers[i] || m_GIIds[i] != (buffers[i] ? buffers[i]->GetId() : 0);
		for (uint32_t i = 0; i < 4; ++i)
		{
			atlases[i] = visibility ? visibility[i] : nullptr;
			complete = complete && atlases[i];
			wasComplete = wasComplete && m_GIVisibility[i];
			changed = changed || m_GIVisibility[i] != atlases[i] || m_GIIds[2 + i] != (atlases[i] ? atlases[i]->GetId() : 0);
		}
		if (!changed)
			return;

		// The pass-cache key only says whether GI is bound, so a new volume set or a grown probe buffer
		// re-points the cached binding sets instead of building pipelines keyed on short-lived resources.
		const Shader* shader = m_Params.Shader;
		if (complete && wasComplete && shader && !m_PipelineCache.empty())
		{
			const int32_t volumesBinding = shader->FindStorageBufferBinding(k_GIVolumesBlockName);
			const int32_t probesBinding = shader->FindStorageBufferBinding(k_GIProbesBlockName);
			int32_t atlasBindings[4];
			bool declared = volumesBinding >= 0 && probesBinding >= 0;
			for (uint32_t i = 0; i < 4; ++i)
			{
				atlasBindings[i] = shader->FindTextureBinding(k_GIVisibilityNames[i]);
				declared = declared && atlasBindings[i] >= 0;
			}
			if (declared)
			{
				for (auto& [key, entry] : m_PipelineCache)
				{
					entry.RenderPass->SetStorageBuffer(static_cast<uint32_t>(volumesBinding), volumes);
					entry.RenderPass->SetStorageBuffer(static_cast<uint32_t>(probesBinding), probes);
					for (uint32_t i = 0; i < 4; ++i)
						entry.RenderPass->SetTexture(static_cast<uint32_t>(atlasBindings[i]), atlases[i]);
					entry.RenderPass->Bake();
				}
			}
		}
		else if (complete != wasComplete)
			InvalidatePipelineCache();

		m_GIVolumes = volumes;
		m_GIProbes = probes;
		for (uint32_t i = 0; i < 2; ++i)
			m_GIIds[i] = buffers[i] ? buffers[i]->GetId() : 0;
		for (uint32_t i = 0; i < 4; ++i)
		{
			m_GIVisibility[i] = atlases[i];
			m_GIIds[2 + i] = atlases[i] ? atlases[i]->GetId() : 0;
		}
	}

	void Material::SetShadowResources(GraphicsBuffer* shadowData, Texture* atlas, Sampler* sampler, Texture* layer)
	{
		m_ShadowDataBuffer = shadowData;
		m_ShadowAtlas = atlas;
		m_ShadowSampler = sampler;
		m_ShadowLayer = layer;
	}

	/**************************************************
	***		PIPELINE CACHE								***
	**************************************************/

	RenderPass* Material::GetOrCreateRenderPass(const VertexLayout& layout, Framebuffer* framebuffer)
	{
		return GetOrCreateRenderPass(layout, framebuffer, m_Params.CullMode);
	}

	RenderPass* Material::GetOrCreateRenderPass(const VertexLayout& layout, Framebuffer* framebuffer, CullMode cullMode)
	{
		if (!m_Params.Shader || !framebuffer)
		{
			if (!m_MissingPipelineInputWarned)
			{
				DE_CORE_ERROR("Material '{}': no {}, so it does not draw", m_Params.DebugName, m_Params.Shader ? "target framebuffer" : "shader");
				m_MissingPipelineInputWarned = true;
			}
			return nullptr;
		}

		// A hot-reloaded shader can have a different binding layout, and a cached pass only
		// knows the bindings this function set the first time. Re-baking the old desc
		// against the new layout writes descriptors NVRHI cannot validate, so throw the
		// cache away instead and let the bindings be laid out again from scratch.
		const uint32_t shaderGeneration = m_Params.Shader ? m_Params.Shader->GetGeneration() : 0;
		if (shaderGeneration != m_BuiltShaderGeneration)
		{
			InvalidatePipelineCache();
			m_BuiltShaderGeneration = shaderGeneration;
		}

		// The framebuffer in the key is usually the rotating swap-chain one, whose objects
		// are freed and reallocated on every resize. Without eviction the cache grew by a
		// pipeline + render pass per material per resize, and a reused address could even
		// return an entry built against a destroyed framebuffer. Drop it on a generation
		// change, as ImGuiRenderer's pipeline cache does.
		const uint64_t resizeGeneration = Internal::RendererBackend::GetSwapChainResizeGeneration();
		if (resizeGeneration != m_BuiltResizeGeneration)
		{
			InvalidatePipelineCache();
			m_BuiltResizeGeneration = resizeGeneration;
		}

		// Only what the shader declares joins the key, so a shader without shadows keeps one pass.
		const EngineBindings& bindings = GetEngineBindings();
		const int32_t shadowDataBinding = m_ShadowDataBuffer ? bindings.ShadowData : -1;
		const int32_t shadowAtlasBinding = m_ShadowAtlas ? bindings.ShadowAtlas : -1;
		const int32_t shadowSamplerBinding = m_ShadowSampler ? bindings.ShadowSampler : -1;
		const int32_t shadowLayerBinding = m_ShadowLayer ? bindings.ShadowLayer : -1;
		const int32_t objectBinding = m_ObjectBuffer ? bindings.Object : -1;
		const int32_t instanceBinding = m_InstanceBuffer ? bindings.Instance : -1;
		const int32_t instanceDrawBinding = m_InstanceDrawBuffer ? bindings.InstanceDraw : -1;
		const int32_t skinPaletteBinding = m_SkinPaletteBuffer ? bindings.SkinPalette : -1;
		const int32_t environmentShBinding = m_EnvironmentSh ? bindings.EnvironmentSh : -1;
		const int32_t environmentSpecularBinding = m_EnvironmentSpecular ? bindings.EnvironmentSpecular : -1;
		const int32_t environmentBrdfBinding = m_EnvironmentBrdf ? bindings.EnvironmentBrdf : -1;
		const int32_t environmentSamplerBinding = m_EnvironmentSampler ? bindings.EnvironmentSampler : -1;
		const int32_t volumetricBinding = m_VolumetricFog ? bindings.Volumetric : -1;
		const int32_t volumetricSamplerBinding = (volumetricBinding >= 0 && m_VolumetricSampler) ? bindings.VolumetricSampler : -1;
		const bool environmentBound = environmentShBinding >= 0 && environmentSpecularBinding >= 0 && environmentBrdfBinding >= 0 && environmentSamplerBinding >= 0;
		int32_t giBindings[6] = { -1, -1, -1, -1, -1, -1 };
		bool giBound = m_GIVolumes && m_GIProbes;
		if (giBound)
		{
			giBindings[0] = bindings.GI[0];
			giBindings[1] = bindings.GI[1];
			for (uint32_t i = 0; i < 4; ++i)
				giBindings[2 + i] = m_GIVisibility[i] ? bindings.GI[2 + i] : -1;
			for (const int32_t binding : giBindings)
				giBound = giBound && binding >= 0;
		}
		const size_t giKey = giBound ? 5 : 0;

		CacheKeyInputs inputs;
		const bool complete = CollectCacheKeyInputs(inputs.Values, inputs.Count, static_cast<uint32_t>(std::size(inputs.Values)), layout, framebuffer, cullMode, m_SceneUniformBuffer, m_SkinUniformBuffer,
			shadowDataBinding >= 0 ? m_ShadowDataBuffer : nullptr, shadowAtlasBinding >= 0 ? m_ShadowAtlas : nullptr, shadowSamplerBinding >= 0 ? m_ShadowSampler : nullptr,
			shadowLayerBinding >= 0 ? m_ShadowLayer : nullptr,
			objectBinding >= 0, instanceBinding >= 0, instanceDrawBinding >= 0 ? m_InstanceDrawBuffer : nullptr,
			skinPaletteBinding >= 0, environmentBound ? m_EnvironmentSh : nullptr, environmentBound ? m_EnvironmentSpecular : nullptr,
			environmentBound ? m_EnvironmentBrdf : nullptr, environmentBound ? m_EnvironmentSampler : nullptr,
			volumetricBinding >= 0 ? m_VolumetricFog : nullptr, volumetricSamplerBinding >= 0 ? m_VolumetricSampler : nullptr, giKey);
		DE_CORE_ASSERT(inputs.Count == CacheKeyInputs::k_FixedValues + (complete ? 2 * layout.Attributes.size() : 0), "CollectCacheKeyInputs: k_FixedValues no longer counts the fixed inputs.");
		if (complete && m_LastKeyPass && inputs == m_LastKeyInputs)
			return m_LastKeyPass;
		if (!complete)
			inputs.Count = 0;

		const size_t key = HashCacheKeyInputs(inputs.Values, complete ? inputs.Count : CacheKeyInputs::k_FixedValues, complete, layout);
		auto it = m_PipelineCache.find(key);
		if (it != m_PipelineCache.end())
		{
			m_LastKeyInputs = inputs;
			m_LastKeyPass = inputs.Count ? it->second.RenderPass : nullptr;
			return it->second.RenderPass;
		}

		Pipeline* pipeline = Pipeline::Create(PipelineParams()
			.SetDebugName(m_Params.DebugName)
			.SetShader(m_Params.Shader)
			.SetFramebuffer(framebuffer)
			.SetVertexLayout(layout)
			.SetCullMode(cullMode)
			.SetFrontCounterClockwise(m_Params.FrontCounterClockwise)
			.SetFillMode(m_Params.FillMode)
			.SetBlendMode(m_Params.BlendMode)
			.SetDepthTest(m_Params.DepthTest)
			.SetDepthWrite(m_Params.DepthWrite && !m_Params.Translucent)
			.SetDepthCompare(m_Params.DepthCompare)
			.SetDepthBias(m_Params.DepthBias, m_Params.SlopeScaledDepthBias));
		if (!pipeline)
			return nullptr;

		RenderPass* renderPass = RenderPass::Create(RenderPassParams().SetPipeline(pipeline));

		// Binding convention:
		//   binding 0 = scene UBO (engine-provided camera/light) when SetSceneUniformBuffer is used
		//   binding 1 = the material's own uniform params (binding 0 when there is no scene UBO)
		//   textures/samplers follow, interleaved: texture[i] -> base + i*2, sampler[i] -> base+1 + i*2
		const uint32_t materialUboSlot = m_SceneUniformBuffer ? 1u : 0u;
		const uint32_t textureBase     = m_SceneUniformBuffer ? 2u : 1u;

		if (m_SceneUniformBuffer)
			renderPass->SetUniformBuffer(0, m_SceneUniformBuffer);

		if (m_UniformBuffer)
			renderPass->SetUniformBuffer(materialUboSlot, m_UniformBuffer);

		const int32_t skinBinding = (m_SkinUniformBuffer && m_Params.Shader) ? m_Params.Shader->FindUniformBufferBinding(Internal::k_SkinDataBlockName) : -1;
		if (skinBinding >= 0)
			renderPass->SetUniformBuffer(static_cast<uint32_t>(skinBinding), m_SkinUniformBuffer);

		if (shadowDataBinding >= 0)
			renderPass->SetUniformBuffer(static_cast<uint32_t>(shadowDataBinding), m_ShadowDataBuffer);
		if (shadowAtlasBinding >= 0)
			renderPass->SetTexture(static_cast<uint32_t>(shadowAtlasBinding), m_ShadowAtlas);
		if (shadowSamplerBinding >= 0)
			renderPass->SetSampler(static_cast<uint32_t>(shadowSamplerBinding), m_ShadowSampler);
		if (shadowLayerBinding >= 0)
			renderPass->SetTexture(static_cast<uint32_t>(shadowLayerBinding), m_ShadowLayer);
		if (objectBinding >= 0)
			renderPass->SetStorageBuffer(static_cast<uint32_t>(objectBinding), m_ObjectBuffer);
		if (instanceBinding >= 0)
			renderPass->SetStorageBuffer(static_cast<uint32_t>(instanceBinding), m_InstanceBuffer);
		if (instanceDrawBinding >= 0)
			renderPass->SetUniformBuffer(static_cast<uint32_t>(instanceDrawBinding), m_InstanceDrawBuffer);
		if (skinPaletteBinding >= 0)
			renderPass->SetStorageBuffer(static_cast<uint32_t>(skinPaletteBinding), m_SkinPaletteBuffer);
		if (environmentBound)
		{
			renderPass->SetStorageBuffer(static_cast<uint32_t>(environmentShBinding), m_EnvironmentSh);
			renderPass->SetTexture(static_cast<uint32_t>(environmentSpecularBinding), m_EnvironmentSpecular);
			renderPass->SetTexture(static_cast<uint32_t>(environmentBrdfBinding), m_EnvironmentBrdf);
			renderPass->SetSampler(static_cast<uint32_t>(environmentSamplerBinding), m_EnvironmentSampler);
		}
		if (volumetricBinding >= 0)
			renderPass->SetTexture(static_cast<uint32_t>(volumetricBinding), m_VolumetricFog);
		if (volumetricSamplerBinding >= 0)
			renderPass->SetSampler(static_cast<uint32_t>(volumetricSamplerBinding), m_VolumetricSampler);
		if (giBound)
		{
			renderPass->SetStorageBuffer(static_cast<uint32_t>(giBindings[0]), m_GIVolumes);
			renderPass->SetStorageBuffer(static_cast<uint32_t>(giBindings[1]), m_GIProbes);
			for (uint32_t i = 0; i < 4; ++i)
				renderPass->SetTexture(static_cast<uint32_t>(giBindings[2 + i]), m_GIVisibility[i]);
		}
		for (const StorageBinding& storage : m_StorageBuffers)
			renderPass->SetStorageBuffer(storage.Binding, storage.Buffer);

		{
			const Internal::MultisampledBindingScope allowMultisampled;
			for (uint32_t i = 0; i < k_MaxTextureSlots; ++i)
			{
				if (m_Textures[i])
					renderPass->SetTexture(textureBase + i * 2, m_Textures[i]);
			}
		}
		for (uint32_t i = 0; i < k_MaxSamplerSlots; ++i)
		{
			if (m_Samplers[i])
				renderPass->SetSampler(textureBase + 1 + i * 2, m_Samplers[i]);
		}

		renderPass->Bake();

		m_PipelineCache[key] = { pipeline, renderPass };
		m_LastKeyInputs = inputs;
		m_LastKeyPass = inputs.Count ? renderPass : nullptr;
		return renderPass;
	}

	const Material::EngineBindings& Material::GetEngineBindings()
	{
		const Shader* shader = m_Params.Shader;
		const uint32_t generation = shader->GetGeneration();
		if (m_EngineBindingsFound && generation == m_EngineBindingsGeneration)
			return m_EngineBindings;

		EngineBindings& b = m_EngineBindings;
		b.ShadowData = shader->FindUniformBufferBinding(k_ShadowDataBlockName);
		b.ShadowAtlas = shader->FindTextureBinding(k_ShadowAtlasName);
		b.ShadowSampler = shader->FindSamplerBinding(k_ShadowSamplerName);
		b.ShadowLayer = shader->FindTextureBinding(k_ShadowLayerName);
		b.Object = shader->FindStorageBufferBinding(k_ObjectDataBlockName);
		b.Instance = shader->FindStorageBufferBinding(k_InstanceDataBlockName);
		b.InstanceDraw = shader->FindUniformBufferBinding(k_InstanceDrawBlockName);
		b.SkinPalette = shader->FindStorageBufferBinding(k_SkinPaletteBlockName);
		b.EnvironmentSh = shader->FindStorageBufferBinding(k_EnvironmentShBlockName);
		b.EnvironmentSpecular = shader->FindTextureBinding(k_EnvironmentSpecularName);
		b.EnvironmentBrdf = shader->FindTextureBinding(k_EnvironmentBrdfName);
		b.EnvironmentSampler = shader->FindSamplerBinding(k_EnvironmentSamplerName);
		b.Volumetric = shader->FindTextureBinding(k_VolumetricFogName);
		b.VolumetricSampler = shader->FindSamplerBinding(k_VolumetricFogSamplerName);
		b.GI[0] = shader->FindStorageBufferBinding(k_GIVolumesBlockName);
		b.GI[1] = shader->FindStorageBufferBinding(k_GIProbesBlockName);
		for (uint32_t i = 0; i < 4; ++i)
			b.GI[2 + i] = shader->FindTextureBinding(k_GIVisibilityNames[i]);
		m_EngineBindingsGeneration = generation;
		m_EngineBindingsFound = true;
		return b;
	}

	void Material::InvalidatePipelineCache()
	{
		// Nothing outlives the call: GetOrCreateRenderPass' result is used within one draw.
		for (auto& [key, entry] : m_PipelineCache)
		{
			DestroyAndDelete(entry.RenderPass);
			DestroyAndDelete(entry.Pipeline);
		}
		m_PipelineCache.clear();
		m_LastKeyPass = nullptr;
	}

	bool Material::CacheKeyInputs::operator==(const CacheKeyInputs& other) const
	{
		return Count == other.Count && std::equal(Values, Values + Count, other.Values);
	}

}
