#pragma once
#include "DingoEngine/Graphics/GraphicsContext.h"

#include "DingoEngine/Graphics/Enums/TextureFormat.h"

#include <nvrhi/nvrhi.h>

#include <array>

namespace Dingo
{

	class NvrhiMessageCallback : public nvrhi::IMessageCallback
	{
	public:
		static NvrhiMessageCallback& Get()
		{
			static NvrhiMessageCallback s_Instance;
			return s_Instance;
		}

		virtual void message(nvrhi::MessageSeverity severity, const char* messageText) override;
	};

	class NvrhiGraphicsContext : public GraphicsContext
	{
	public:
		NvrhiGraphicsContext(const GraphicsParams& params)
			: GraphicsContext(params)
		{}
		virtual ~NvrhiGraphicsContext() = default;

	public:
		virtual void RunGarbageCollection() const override;

		nvrhi::DeviceHandle GetDeviceHandle() const { return m_DeviceHandle; }

		using FormatSampleCounts = std::array<uint32_t, static_cast<size_t>(TextureFormat::Count)>;

		// Bit N is set when a texture of that format can be multisampled N times, drawn into, resolved
		// and sampled (see Internal::PickSampleCount); bit 1 is always set.
		uint32_t GetSupportedSampleCounts(TextureFormat format) const { return m_FormatSampleCounts[static_cast<size_t>(format)]; }
		// The counts RGBA8, RGBA16F and D32 all support: what the scene render targets need.
		uint32_t GetSupportedSampleCounts() const { return m_SupportedSampleCounts; }

	protected:
		void SetSupportedSampleCounts(const FormatSampleCounts& counts, const char* api);

		nvrhi::DeviceHandle m_DeviceHandle;
		uint32_t m_SupportedSampleCounts = 1;
		FormatSampleCounts m_FormatSampleCounts = {};
	};

}
