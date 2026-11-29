#pragma once
#include "DingoEngine/Graphics/SampleCount.h"

#include <algorithm>
#include <cstdint>

namespace Dingo::Internal
{

	// What a cached post-chain scene target was built for besides its size: its pipelines, bindings
	// and the framebuffer's sample count are fixed at creation.
	struct SceneTargetKind
	{
		bool Hdr = true;
		TextureFormat Format = TextureFormat::RGBA16F;
		uint32_t Samples = 1;

		constexpr bool operator==(const SceneTargetKind&) const = default;
	};

	enum class SceneTargetMatch
	{
		None,   // a different kind: build another target
		Resize, // the same kind at another size: resized in place
		Exact   // the same kind and size
	};

	constexpr SceneTargetMatch MatchSceneTarget(const SceneTargetKind& cached, uint32_t cachedWidth, uint32_t cachedHeight,
		const SceneTargetKind& wanted, uint32_t width, uint32_t height)
	{
		if (!(cached == wanted))
			return SceneTargetMatch::None;
		return cachedWidth == width && cachedHeight == height ? SceneTargetMatch::Exact : SceneTargetMatch::Resize;
	}

	// The scene formats whose multisampled image the hardware can resolve (float and normalised
	// colour). An integer format would be resolved by taking one sample, so it isn't multisampled.
	constexpr bool IsMsaaResolvableFormat(TextureFormat format)
	{
		switch (format)
		{
		case TextureFormat::RGBA8_UNORM:
		case TextureFormat::RGBA32F:
		case TextureFormat::RGBA16F:
		case TextureFormat::R11G11B10F:
		case TextureFormat::R8:
		case TextureFormat::R16F:
		case TextureFormat::R32F:
			return true;
		default:
			return false;
		}
	}

	// The requested MSAA count clamped to 2..8, then the nearest the mask allows (PickSampleCount);
	// 1 when the device has none, which means the frame is not multisampled.
	constexpr uint32_t ChooseMsaaSamples(uint32_t requested, uint32_t supportedMask)
	{
		return PickSampleCount((std::clamp)(requested, 2u, 8u), supportedMask & 0xEu);
	}

}
