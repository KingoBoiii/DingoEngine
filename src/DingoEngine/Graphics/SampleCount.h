#pragma once

#include "DingoEngine/Graphics/Enums/TextureFormat.h"

#include <cstdint>

namespace Dingo
{
	class Texture;
}

namespace Dingo::Internal
{

	// A sample-count mask has bit N set when N samples (1, 2, 4, 8, ...) are supported, the layout
	// of VkSampleCountFlags.
	// The highest supported count at or below requested, else the lowest supported above it, else 1.
	// A request of 1 or less is 1 (off). The caller logs the one warning when the result differs.
	constexpr uint32_t PickSampleCount(uint32_t requested, uint32_t supportedMask)
	{
		if (requested <= 1)
			return 1;

		for (uint32_t count = 32; count >= 2; count >>= 1)
		{
			if (count <= requested && (supportedMask & count) != 0)
				return count;
		}
		for (uint32_t count = 2; count <= 32; count <<= 1)
		{
			if (count > requested && (supportedMask & count) != 0)
				return count;
		}
		return 1;
	}

	// 1 for an ordinary texture and for null.
	uint32_t GetTextureSampleCount(const Texture* texture);

	// The counts RGBA8, RGBA16F and D32 all support; 1 before a device exists.
	uint32_t GetSupportedSampleCounts();
	// The counts one format supports.
	uint32_t GetSupportedSampleCounts(TextureFormat format);

	inline thread_local int t_MultisampledBindingDepth = 0;

	// While one lives on this thread, RenderPass::SetTexture and ComputePass::SetTexture accept a
	// multisampled texture (for texelFetch); otherwise they refuse it with an error. Only the
	// engine's own passes, through Material and MaterialAccess::BindTexture, open one.
	class MultisampledBindingScope
	{
	public:
		MultisampledBindingScope() { ++t_MultisampledBindingDepth; }
		~MultisampledBindingScope() { --t_MultisampledBindingDepth; }
		MultisampledBindingScope(const MultisampledBindingScope&) = delete;
		MultisampledBindingScope& operator=(const MultisampledBindingScope&) = delete;
	};

	inline bool IsMultisampledBindingAllowed() { return t_MultisampledBindingDepth > 0; }

}
