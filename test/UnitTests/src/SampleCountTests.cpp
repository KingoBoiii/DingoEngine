#include <doctest/doctest.h>

#include "DingoEngine/Graphics/SampleCount.h"

#include <cstdint>
#include <initializer_list>

using Dingo::Internal::PickSampleCount;

namespace
{
	constexpr uint32_t Mask(std::initializer_list<uint32_t> counts)
	{
		uint32_t mask = 0;
		for (const uint32_t count : counts)
			mask |= count;
		return mask;
	}
}

TEST_CASE("PickSampleCount: a request of 0 or 1 is off")
{
	CHECK(PickSampleCount(0, Mask({ 1, 2, 4, 8 })) == 1);
	CHECK(PickSampleCount(1, Mask({ 1, 2, 4, 8 })) == 1);
}

TEST_CASE("PickSampleCount: an exact supported request is kept")
{
	CHECK(PickSampleCount(2, Mask({ 1, 2, 4, 8 })) == 2);
	CHECK(PickSampleCount(4, Mask({ 1, 2, 4, 8 })) == 4);
	CHECK(PickSampleCount(8, Mask({ 1, 2, 4, 8 })) == 8);
}

TEST_CASE("PickSampleCount: an unsupported request falls to the highest supported below it")
{
	CHECK(PickSampleCount(8, Mask({ 1, 4 })) == 4);
	CHECK(PickSampleCount(8, Mask({ 1, 2, 4 })) == 4);
	CHECK(PickSampleCount(16, Mask({ 1, 2, 4, 8 })) == 8);
}

TEST_CASE("PickSampleCount: with nothing at or below the request, the lowest above wins")
{
	CHECK(PickSampleCount(2, Mask({ 1, 4 })) == 4);
	CHECK(PickSampleCount(2, Mask({ 1, 8, 16 })) == 8);
}

TEST_CASE("PickSampleCount: no multisampling at all gives 1")
{
	CHECK(PickSampleCount(4, Mask({ 1 })) == 1);
	CHECK(PickSampleCount(4, 0) == 1);
}

TEST_CASE("PickSampleCount: llvmpipe's mask {1, 4} sends 2 and 8 to 4")
{
	constexpr uint32_t llvmpipe = Mask({ 1, 4 });
	CHECK(PickSampleCount(2, llvmpipe) == 4);
	CHECK(PickSampleCount(4, llvmpipe) == 4);
	CHECK(PickSampleCount(8, llvmpipe) == 4);
}
