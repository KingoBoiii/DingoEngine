#include "depch.h"
#include "NvrhiGraphicsContext.h"
#include "DingoEngine/Graphics/GraphicsDevice.h"
#include "DingoEngine/Graphics/SampleCount.h"

namespace Dingo
{

	void NvrhiMessageCallback::message(nvrhi::MessageSeverity severity, const char* messageText)
	{
		switch (severity)
		{
			case nvrhi::MessageSeverity::Info:    DE_CORE_INFO("[NVRHI] {}", messageText); break;
			case nvrhi::MessageSeverity::Warning: DE_CORE_WARN("[NVRHI] {}", messageText); break;
			case nvrhi::MessageSeverity::Error:   DE_CORE_ERROR("[NVRHI] {}", messageText); break;
			case nvrhi::MessageSeverity::Fatal:   DE_CORE_ERROR("[NVRHI] FATAL: {}", messageText); DE_CORE_ASSERT(false); break;
		}
	}

	void NvrhiGraphicsContext::SetSupportedSampleCounts(const FormatSampleCounts& counts, const char* api)
	{
		m_FormatSampleCounts = counts;
		for (uint32_t& mask : m_FormatSampleCounts)
			mask = (mask & 0x7Fu) | 1u;
		m_FormatSampleCounts[static_cast<size_t>(TextureFormat::Unknown)] = 1;
		m_SupportedSampleCounts = m_FormatSampleCounts[static_cast<size_t>(TextureFormat::RGBA8_UNORM)]
			& m_FormatSampleCounts[static_cast<size_t>(TextureFormat::RGBA16F)] & m_FormatSampleCounts[static_cast<size_t>(TextureFormat::D32)];

		static constexpr const char* k_FormatNames[] = { "Unknown", "RGBA8_UNORM", "RGBA32F", "RGBA16F", "R11G11B10F", "R8", "R16F", "R32F", "D32", "RG16F" };
		static_assert(std::size(k_FormatNames) == static_cast<size_t>(TextureFormat::Count), "name every TextureFormat");

		const auto describe = [](uint32_t mask)
		{
			std::string text;
			for (uint32_t count = 1; count <= 32; count <<= 1)
			{
				if (mask & count)
					text += (text.empty() ? "" : " ") + std::to_string(count);
			}
			return text;
		};
		DE_CORE_INFO("{}: supported MSAA sample counts: {}", api, describe(m_SupportedSampleCounts));
		for (size_t format = 1; format < m_FormatSampleCounts.size(); ++format)
		{
			if (m_FormatSampleCounts[format] != m_SupportedSampleCounts)
				DE_CORE_INFO("{}: MSAA sample counts of {}: {}", api, k_FormatNames[format], describe(m_FormatSampleCounts[format]));
		}
	}

	void NvrhiGraphicsContext::RunGarbageCollection() const
	{
		m_DeviceHandle->runGarbageCollection();
	}

	namespace Internal
	{

		uint32_t GetSupportedSampleCounts()
		{
			if (!RequireGraphicsDevice("GetSupportedSampleCounts"))
				return 1;
			return GraphicsContext::Get().As<NvrhiGraphicsContext>().GetSupportedSampleCounts();
		}

		uint32_t GetSupportedSampleCounts(TextureFormat format)
		{
			if (!RequireGraphicsDevice("GetSupportedSampleCounts"))
				return 1;
			return GraphicsContext::Get().As<NvrhiGraphicsContext>().GetSupportedSampleCounts(format);
		}

	}

}
