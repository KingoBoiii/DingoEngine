#include <doctest/doctest.h>

#include "DingoEngine/Graphics/SceneTargetKey.h"

using namespace Dingo;
using namespace Dingo::Internal;

namespace
{
	constexpr SceneTargetKind k_Hdr{ true, TextureFormat::RGBA16F, 1 };
}

TEST_CASE("MatchSceneTarget: the same kind matches by size")
{
	static_assert(MatchSceneTarget(k_Hdr, 320, 240, k_Hdr, 320, 240) == SceneTargetMatch::Exact);
	CHECK(MatchSceneTarget(k_Hdr, 320, 240, k_Hdr, 320, 240) == SceneTargetMatch::Exact);
	CHECK(MatchSceneTarget(k_Hdr, 320, 240, k_Hdr, 640, 240) == SceneTargetMatch::Resize);
	CHECK(MatchSceneTarget(k_Hdr, 320, 240, k_Hdr, 320, 241) == SceneTargetMatch::Resize);
}

TEST_CASE("MatchSceneTarget: a different sample count, format or kind never matches")
{
	CHECK(MatchSceneTarget(k_Hdr, 320, 240, SceneTargetKind{ true, TextureFormat::RGBA16F, 4 }, 320, 240) == SceneTargetMatch::None);
	CHECK(MatchSceneTarget(SceneTargetKind{ true, TextureFormat::RGBA16F, 4 }, 320, 240, SceneTargetKind{ true, TextureFormat::RGBA16F, 8 }, 640, 480) == SceneTargetMatch::None);
	CHECK(MatchSceneTarget(k_Hdr, 320, 240, SceneTargetKind{ false, TextureFormat::RGBA16F, 1 }, 320, 240) == SceneTargetMatch::None);
	CHECK(MatchSceneTarget(SceneTargetKind{ false, TextureFormat::RGBA8_UNORM, 4 }, 64, 64, SceneTargetKind{ false, TextureFormat::RGBA16F, 4 }, 64, 64) == SceneTargetMatch::None);
}

TEST_CASE("IsMsaaResolvableFormat: colour formats yes, depth and unknown no")
{
	static_assert(IsMsaaResolvableFormat(TextureFormat::RGBA16F));
	CHECK(IsMsaaResolvableFormat(TextureFormat::RGBA8_UNORM));
	CHECK(IsMsaaResolvableFormat(TextureFormat::R8));
	CHECK_FALSE(IsMsaaResolvableFormat(TextureFormat::D32));
	CHECK_FALSE(IsMsaaResolvableFormat(TextureFormat::Unknown));
}

TEST_CASE("ChooseMsaaSamples: clamps to 2..8 and falls back to the nearest supported count")
{
	constexpr uint32_t all = 2 | 4 | 8;
	static_assert(ChooseMsaaSamples(4, all) == 4);
	CHECK(ChooseMsaaSamples(0, all) == 2);
	CHECK(ChooseMsaaSamples(1, all) == 2);
	CHECK(ChooseMsaaSamples(16, all) == 8);
	CHECK(ChooseMsaaSamples(8, 1 | 2 | 4) == 4);
	CHECK(ChooseMsaaSamples(2, 1 | 4) == 4);
	CHECK(ChooseMsaaSamples(4, 1) == 1);
	CHECK(ChooseMsaaSamples(4, 0) == 1);
	CHECK(ChooseMsaaSamples(4, 1 | 16 | 32) == 1);
}
