#pragma once

#include "DingoEngine/Graphics/Framebuffer.h"

#include <cstdint>

namespace Dingo::Internal
{

	// A hash of what a pipeline is built against: the colour formats, depth format and sample
	// count, not the size. A pipeline built for one framebuffer draws into any with the same key.
	// 0 for a null framebuffer.
	uint64_t GetFramebufferFormatKey(const Framebuffer* framebuffer);

	// Like Framebuffer::Create with `samples` samples per pixel in every attachment (2, 4, 8 ...: pick
	// it with PickSampleCount). The count is fixed for the framebuffer's life and Resize keeps it, so
	// the framebuffer's id implies it. Draw into it, then CommandList::ResolveTexture each colour
	// attachment into a single-sample texture: a multisampled texture can't be read back, uploaded to
	// or bound as a material texture. nullptr, and an error, for a count the device doesn't support;
	// 1 is Framebuffer::Create.
	[[nodiscard]] Framebuffer* CreateMultisampleFramebuffer(const FramebufferParams& params, uint32_t samples);

}
