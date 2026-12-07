#include "depch.h"
#include "DingoEngine/Graphics/RendererBackend.h"
#include "NvrhiPipeline.h"
#include "NvrhiCommandList.h"
#include "NvrhiGraphicsBuffer.h"
#include "NvrhiTexture.h"
#include "NvrhiFramebuffer.h"

#include "DingoEngine/Graphics/Renderer.h"
#include "NvrhiSampler.h"

#include "DingoEngine/Graphics/GraphicsContext.h"
#include "NvrhiGraphicsContext.h"

#include <algorithm>

namespace Dingo
{

	namespace Utils
	{

		static nvrhi::RasterFillMode ConvertFillModeToNVRHI(FillMode fillMode)
		{
			switch (fillMode)
			{
				case FillMode::Solid: return nvrhi::RasterFillMode::Solid;
				case FillMode::Wireframe:
				{
					if (GraphicsContext::Get().SupportsWireframe())
						return nvrhi::RasterFillMode::Line;

					static bool s_Warned = false;
					if (!s_Warned)
					{
						DE_CORE_WARN("This GPU can't draw wireframe (no Vulkan fillModeNonSolid), so wireframe pipelines draw solid.");
						s_Warned = true;
					}
					return nvrhi::RasterFillMode::Solid;
				}
				default: return nvrhi::RasterFillMode::Solid; // Default to solid if unknown
			}
		}

		static nvrhi::ComparisonFunc ConvertDepthCompareToNVRHI(DepthCompare compare)
		{
			switch (compare)
			{
				case DepthCompare::Less: return nvrhi::ComparisonFunc::Less;
				case DepthCompare::LessEqual: return nvrhi::ComparisonFunc::LessOrEqual;
				case DepthCompare::Greater: return nvrhi::ComparisonFunc::Greater;
				case DepthCompare::GreaterEqual: return nvrhi::ComparisonFunc::GreaterOrEqual;
				case DepthCompare::Equal: return nvrhi::ComparisonFunc::Equal;
				case DepthCompare::Always: return nvrhi::ComparisonFunc::Always;
				default: return nvrhi::ComparisonFunc::Less;
			}
		}

		static nvrhi::BlendState::RenderTarget MakeBlendTarget(BlendMode blendMode)
		{
			nvrhi::BlendState::RenderTarget target = nvrhi::BlendState::RenderTarget()
				.setColorWriteMask(nvrhi::ColorMask::All)
				.setBlendOp(nvrhi::BlendOp::Add)
				.setBlendOpAlpha(nvrhi::BlendOp::Add);

			switch (blendMode)
			{
				case BlendMode::Opaque:
					return target.setBlendEnable(false);
				case BlendMode::Additive:
					return target.setBlendEnable(true)
						.setSrcBlend(nvrhi::BlendFactor::One)
						.setSrcBlendAlpha(nvrhi::BlendFactor::One)
						.setDestBlend(nvrhi::BlendFactor::One)
						.setDestBlendAlpha(nvrhi::BlendFactor::One);
				case BlendMode::Multiply:
					return target.setBlendEnable(true)
						.setSrcBlend(nvrhi::BlendFactor::DstColor)
						.setSrcBlendAlpha(nvrhi::BlendFactor::Zero)
						.setDestBlend(nvrhi::BlendFactor::Zero)
						.setDestBlendAlpha(nvrhi::BlendFactor::One);
				case BlendMode::Alpha:
				default:
					return target.setBlendEnable(true)
						.setSrcBlend(nvrhi::BlendFactor::SrcAlpha)
						.setSrcBlendAlpha(nvrhi::BlendFactor::One)
						.setDestBlend(nvrhi::BlendFactor::OneMinusSrcAlpha)
						.setDestBlendAlpha(nvrhi::BlendFactor::OneMinusSrcAlpha);
			}
		}

		static nvrhi::RasterCullMode ConvertCullModeToNVRHI(CullMode cullMode)
		{
			switch (cullMode)
			{
				case CullMode::None: return nvrhi::RasterCullMode::None;
				case CullMode::Front: return nvrhi::RasterCullMode::Front;
				case CullMode::Back: return nvrhi::RasterCullMode::Back;
				default: return nvrhi::RasterCullMode::None; // Default to back culling if unknown
			}
		}

	}

	void NvrhiPipeline::Initialize()
	{
		// The framebuffer in m_Params is only guaranteed live on the first build (Create
		// initializes immediately): the swap chain deletes and recreates its framebuffers
		// on every resize. A rebuild after one — a hot-reloaded shader bumping the
		// generation — must re-resolve the current target, not dereference the freed
		// pointer it captured. Non-swap-chain targets are the caller's to keep alive.
		switch (m_SwapChainTarget)
		{
			case SwapChainTarget::Draw:
				m_Params.Framebuffer = Renderer::GetSwapChainFramebuffer();
				break;
			case SwapChainTarget::BackBuffer:
				m_Params.Framebuffer = Internal::RendererBackend::GetSwapChainBackBuffer();
				break;
			case SwapChainTarget::None:
				if (Internal::RendererBackend::IsHdrComposite(m_Params.Framebuffer))
					m_SwapChainTarget = SwapChainTarget::Draw;
				else if (Internal::RendererBackend::IsSwapChainFramebuffer(m_Params.Framebuffer))
					m_SwapChainTarget = Renderer::GetSwapChainFramebuffer() != Internal::RendererBackend::GetSwapChainBackBuffer()
						? SwapChainTarget::BackBuffer : SwapChainTarget::Draw;
				break;
		}
		m_BuiltHdrGeneration = Internal::RendererBackend::GetHdrOutputGeneration();

		const auto device = GraphicsContext::Get().As<NvrhiGraphicsContext>().GetDeviceHandle();
		const auto nvrhiShader = static_cast<NvrhiShader*>(m_Params.Shader);

		CreateInputLayout(nvrhiShader);

		CreateBindingSet(nvrhiShader->m_BindingLayoutHandle);

		nvrhi::RasterState rasterState = nvrhi::RasterState()
			.setCullMode(Utils::ConvertCullModeToNVRHI(m_Params.CullMode))
			.setFillMode(Utils::ConvertFillModeToNVRHI(m_Params.FillMode))
			.setFrontCounterClockwise(m_Params.FrontCounterClockwise)
			.setMultisampleEnable(static_cast<NvrhiFramebuffer*>(m_Params.Framebuffer)->m_FramebufferHandle->getFramebufferInfo().sampleCount > 1)
			.setDepthBias(m_Params.DepthBias)
			.setSlopeScaleDepthBias(m_Params.SlopeScaledDepthBias);

		nvrhi::BlendState blendState = nvrhi::BlendState()
			.setAlphaToCoverageEnable(false)
			.setRenderTarget(0, Utils::MakeBlendTarget(m_Params.BlendMode));

		// Depth only applies when the target framebuffer actually has a depth attachment.
		// 2D/overlay pipelines opt out (DepthTest/DepthWrite = false) so same-z draws aren't
		// rejected by the Less test — otherwise the first thing drawn at each pixel wins and
		// everything behind it (the rest of the 2D scene) disappears.
		const bool hasDepth = static_cast<NvrhiFramebuffer*>(m_Params.Framebuffer)->m_FramebufferHandle->getFramebufferInfo().depthFormat != nvrhi::Format::UNKNOWN;
		const bool depthTest = hasDepth && m_Params.DepthTest;
		const bool depthWrite = hasDepth && m_Params.DepthWrite;

		nvrhi::DepthStencilState depthStencilState = nvrhi::DepthStencilState()
			.setDepthTestEnable(depthTest)
			.setDepthWriteEnable(depthWrite)
			.setDepthFunc(depthTest ? Utils::ConvertDepthCompareToNVRHI(m_Params.DepthCompare) : nvrhi::ComparisonFunc::Always);

		nvrhi::RenderState renderState = nvrhi::RenderState()
			.setRasterState(rasterState)
			.setBlendState(blendState)
			.setDepthStencilState(depthStencilState);

		// A shader without a fragment stage makes a depth-only pipeline (a shadow map).
		const auto vsIt = nvrhiShader->m_ShaderHandles.find(ShaderType::Vertex);
		const auto psIt = nvrhiShader->m_ShaderHandles.find(ShaderType::Pixel);
		const nvrhi::ShaderHandle vsHandle = vsIt != nvrhiShader->m_ShaderHandles.end() ? vsIt->second : nullptr;
		const nvrhi::ShaderHandle psHandle = psIt != nvrhiShader->m_ShaderHandles.end() ? psIt->second : nullptr;
		if (!vsHandle) DE_CORE_ERROR("Pipeline '{}': vertex shader handle is null — DXBC/SPIR-V compilation failed.", m_Params.DebugName);
		if (psIt != nvrhiShader->m_ShaderHandles.end() && !psHandle) DE_CORE_ERROR("Pipeline '{}': pixel shader handle is null — DXBC/SPIR-V compilation failed.", m_Params.DebugName);
		DE_CORE_ASSERT(vsHandle && (psHandle || psIt == nvrhiShader->m_ShaderHandles.end()), "Shader compilation failed — see errors above.");

		nvrhi::GraphicsPipelineDesc graphicsPipelineDesc = nvrhi::GraphicsPipelineDesc()
			.setPrimType(nvrhi::PrimitiveType::TriangleList)
			.setRenderState(renderState)
			.setInputLayout(m_InputLayoutHandle)
			.setVertexShader(vsHandle)
			.setPixelShader(psHandle);

		if (nvrhiShader->m_BindingLayoutHandle)
		{
			graphicsPipelineDesc.addBindingLayout(nvrhiShader->m_BindingLayoutHandle);
		}

		m_GraphicsPipelineHandle = device->createGraphicsPipeline(graphicsPipelineDesc, static_cast<NvrhiFramebuffer*>(m_Params.Framebuffer)->m_FramebufferHandle);
		if (!m_GraphicsPipelineHandle) DE_CORE_ERROR("Pipeline '{}': createGraphicsPipeline failed — check D3D12 debug output for root signature or PSO errors.", m_Params.DebugName);
		DE_CORE_ASSERT(m_GraphicsPipelineHandle, "createGraphicsPipeline returned null — see errors above.");

		m_BuiltShaderGeneration = m_Params.Shader->GetGeneration();
		m_BuiltTextureGeneration = m_Params.Texture ? m_Params.Texture->GetGeneration() : 0;
	}

	void NvrhiPipeline::Destroy()
	{
		m_BindingSetHandle = nullptr;
		m_InputLayoutHandle = nullptr;
		m_GraphicsPipelineHandle = nullptr;
	}

	void NvrhiPipeline::CreateInputLayout(NvrhiShader* nvrhiShader)
	{
		const auto device = GraphicsContext::Get().As<NvrhiGraphicsContext>().GetDeviceHandle();

		// A vertex stage that reads no vertex buffer (a fullscreen triangle from gl_VertexIndex) needs
		// no input layout, and D3D11 has none with zero elements.
		if (m_Params.VertexLayout.Attributes.empty())
		{
			m_InputLayoutHandle = nullptr;
			return;
		}

		std::vector< nvrhi::VertexAttributeDesc> attributes;
		int32_t index = 0;
		for (const auto& attribute : m_Params.VertexLayout.Attributes)
		{
			nvrhi::VertexAttributeDesc vertexAttributeDesc = nvrhi::VertexAttributeDesc()
				.setBufferIndex(index)
				.setName(attribute.Name)
				.setFormat((nvrhi::Format)attribute.Format)
				.setOffset(attribute.Offset)
				.setElementStride(m_Params.VertexLayout.Stride);

			attributes.push_back(vertexAttributeDesc);

			//index++;
		}

		// Vulkan warns about every attribute the vertex shader doesn't read (e.g. a custom
		// Renderer3D shader ignoring a_TexCoord). NVRHI assigns Vulkan locations by attribute
		// order, so only TRAILING unread attributes can go. D3D keeps them all: it tolerates
		// extras, and its shaders come from unoptimized SPIR-V that may still declare them.
		uint32_t count = static_cast<uint32_t>(attributes.size());
		if (GraphicsContext::Get().GetParams().GraphicsAPI == GraphicsAPI::Vulkan && nvrhiShader->m_VertexInputsReflected)
		{
			const std::vector<uint32_t>& read = nvrhiShader->m_VertexInputLocations;
			while (count > 0 && std::find(read.begin(), read.end(), count - 1) == read.end())
				--count;
		}

		m_InputLayoutHandle = device->createInputLayout(attributes.data(), count, nvrhiShader->m_ShaderHandles[ShaderType::Vertex]);
	}

	void NvrhiPipeline::CreateBindingSet(nvrhi::BindingLayoutHandle bindingLayoutHandle)
	{
		// A pipeline a RenderPass draws binds the pass's set, which carries the push constants; a
		// second set here would not match the pipeline's one layout.
		if (m_Params.UniformBuffer == nullptr && m_Params.Texture == nullptr)
		{
			return;
		}

		nvrhi::BindingSetDesc bindingSetDesc = nvrhi::BindingSetDesc();

		if (m_Params.UniformBuffer)
		{
			bindingSetDesc.addItem(nvrhi::BindingSetItem::ConstantBuffer(0, static_cast<NvrhiGraphicsBuffer*>(m_Params.UniformBuffer)->m_BufferHandle));
		}

		if (m_Params.Texture)
		{
			bindingSetDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(1, static_cast<NvrhiTexture*>(m_Params.Texture)->m_Handle));
			bindingSetDesc.addItem(nvrhi::BindingSetItem::Sampler(2, static_cast<NvrhiSampler*>(Renderer::GetClampSampler())->m_Handle));
		}

		// D3D11 binds its push-constant buffer through the binding set.
		const NvrhiShader* nvrhiShader = static_cast<const NvrhiShader*>(m_Params.Shader);
		if (nvrhiShader && nvrhiShader->m_PushConstantSize)
		{
			bindingSetDesc.addItem(nvrhi::BindingSetItem::PushConstants(nvrhiShader->m_PushConstantRegister, nvrhiShader->m_PushConstantSize));
			NvrhiCommandList::SortBySlot(bindingSetDesc);
		}

		m_BindingSetHandle = GraphicsContext::Get().As<NvrhiGraphicsContext>().GetDeviceHandle()->createBindingSet(bindingSetDesc, bindingLayoutHandle);
	}

}
