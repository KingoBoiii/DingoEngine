#include "depch.h"
#include "DingoEngine/Graphics/HdrOutputPass.h"
#include "DingoEngine/Graphics/Material.h"
#include "DingoEngine/Graphics/MaterialAccess.h"

#include <cstring>

namespace Dingo::Internal
{

	namespace
	{
		constexpr const char* k_ShaderNames[] = { "HdrOutputPq", "HdrOutputScRgb", "HdrOutputPreview" };
		constexpr const char* k_Defines[] = { "DE_HDR_OUTPUT_PQ", "DE_HDR_OUTPUT_SCRGB", "DE_HDR_OUTPUT_PREVIEW" };
	}

	HdrOutputPass::~HdrOutputPass()
	{
		Shutdown();
	}

	void HdrOutputPass::Shutdown()
	{
		for (Material*& material : m_Materials)
			DestroyAndDelete(material);
		for (std::unique_ptr<FullscreenShader>& shader : m_Shaders)
			shader.reset();
	}

	HdrOutputData HdrOutputPass::MakeData(HdrOutputEncoding encoding, const HdrOutputParams& params)
	{
		HdrOutputData data;
		data.Nits = glm::vec4(params.PaperWhiteNits, params.PeakNits, params.ClampMax,
			encoding == HdrOutputEncoding::Pq && params.Dither ? 1.0f / 1023.0f : 0.0f);
		return data;
	}

	void HdrOutputPass::Record(HdrOutputEncoding encoding, Framebuffer* source, Framebuffer* target, const HdrOutputParams& params)
	{
		if (!source || !target || encoding == HdrOutputEncoding::Count)
			return;

		const size_t index = static_cast<size_t>(encoding);
		if (!m_Shaders[index])
			m_Shaders[index] = std::make_unique<FullscreenShader>(k_ShaderNames[index], "HdrOutputPass.glsl", std::vector<ShaderDefine>{ { k_Defines[index], "" } });
		if (!m_Materials[index])
		{
			m_Materials[index] = Material::Create(MaterialParams()
				.SetDebugName(k_ShaderNames[index])
				.SetShader(m_Shaders[index]->GetShader())
				.SetCullMode(CullMode::None)
				.SetBlendMode(BlendMode::Opaque)
				.SetDepthTest(false)
				.SetDepthWrite(false)
				.SetUniformWritesPerFrame(4));
			m_Materials[index]->SetSampler(0, Renderer::GetPointSampler());
		}

		Material* material = m_Materials[index];
		material->SetTexture(0, source->GetAttachment(0));

		const HdrOutputData data = MakeData(encoding, params);
		const std::vector<uint8_t>& current = MaterialAccess::GetUniformCPUData(material);
		if (current.size() != sizeof(data) || std::memcmp(current.data(), &data, sizeof(data)) != 0)
			material->SetUniform(data);

		DrawFullscreen(material, target);
	}

}
