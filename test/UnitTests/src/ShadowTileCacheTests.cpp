#include <doctest/doctest.h>

#include "DingoEngine/Graphics/ShadowTileCache.h"

#include <algorithm>
#include <array>
#include <vector>

using Dingo::Internal::ShadowCombine;
using Dingo::Internal::ShadowHashWords;
using Dingo::Internal::ShadowKeyBuilder;
using Dingo::Internal::ShadowTileCache;

TEST_SUITE("ShadowTileCache")
{
	TEST_CASE("a committed square is cached under its own key only")
	{
		ShadowTileCache cache;
		CHECK_FALSE(cache.IsCached({ 0, 0 }, 1024, 7));

		cache.Commit({ 0, 0 }, 1024, 7);
		CHECK(cache.IsCached({ 0, 0 }, 1024, 7));
		CHECK_FALSE(cache.IsCached({ 0, 0 }, 1024, 8));
		CHECK_FALSE(cache.IsCached({ 0, 0 }, 512, 7));
		CHECK_FALSE(cache.IsCached({ 1024, 0 }, 1024, 7));
	}

	TEST_CASE("a commit over a square replaces its key")
	{
		ShadowTileCache cache;
		cache.Commit({ 0, 0 }, 1024, 1);
		cache.Commit({ 0, 0 }, 1024, 2);
		CHECK_FALSE(cache.IsCached({ 0, 0 }, 1024, 1));
		CHECK(cache.IsCached({ 0, 0 }, 1024, 2));
		CHECK(cache.GetEntryCount() == 1);
	}

	TEST_CASE("a commit evicts every entry it overlaps and none it only touches")
	{
		ShadowTileCache cache;
		cache.Commit({ 0, 0 }, 512, 1);
		cache.Commit({ 512, 0 }, 512, 2);
		cache.Commit({ 0, 512 }, 512, 3);
		cache.Commit({ 1024, 0 }, 512, 4);

		cache.Commit({ 0, 0 }, 1024, 9);
		CHECK_FALSE(cache.IsCached({ 0, 0 }, 512, 1));
		CHECK_FALSE(cache.IsCached({ 512, 0 }, 512, 2));
		CHECK_FALSE(cache.IsCached({ 0, 512 }, 512, 3));
		CHECK(cache.IsCached({ 1024, 0 }, 512, 4));
		CHECK(cache.IsCached({ 0, 0 }, 1024, 9));
		CHECK(cache.GetEntryCount() == 2);
	}

	TEST_CASE("a smaller square inside a cached one evicts it")
	{
		ShadowTileCache cache;
		cache.Commit({ 0, 0 }, 1024, 1);
		cache.Commit({ 512, 512 }, 256, 2);
		CHECK_FALSE(cache.IsCached({ 0, 0 }, 1024, 1));
		CHECK(cache.IsCached({ 512, 512 }, 256, 2));
	}

	TEST_CASE("Reset forgets everything")
	{
		ShadowTileCache cache;
		cache.Commit({ 0, 0 }, 1024, 1);
		cache.Commit({ 1024, 0 }, 1024, 2);
		cache.Reset();
		CHECK(cache.GetEntryCount() == 0);
		CHECK_FALSE(cache.IsCached({ 0, 0 }, 1024, 1));
	}

	TEST_CASE("a tile's key doesn't depend on the order its casters arrive in")
	{
		std::array<uint64_t, 5> casters = { 11, 222, 3333, 44444, 555555 };
		ShadowKeyBuilder forward(42);
		for (const uint64_t key : casters)
			forward.AddCaster(key);

		std::reverse(casters.begin(), casters.end());
		ShadowKeyBuilder backward(42);
		for (const uint64_t key : casters)
			backward.AddCaster(key);

		CHECK(forward.Finish() == backward.Finish());
		CHECK(forward.GetCasterCount() == 5);
	}

	TEST_CASE("the key changes with the view, with any caster, and with how many")
	{
		ShadowKeyBuilder base(1);
		base.AddCaster(10);
		base.AddCaster(20);

		ShadowKeyBuilder otherView(2);
		otherView.AddCaster(10);
		otherView.AddCaster(20);

		ShadowKeyBuilder movedCaster(1);
		movedCaster.AddCaster(10);
		movedCaster.AddCaster(21);

		ShadowKeyBuilder extraCaster(1);
		extraCaster.AddCaster(10);
		extraCaster.AddCaster(20);
		extraCaster.AddCaster(30);

		ShadowKeyBuilder lostCaster(1);
		lostCaster.AddCaster(10);

		ShadowKeyBuilder noCasters(1);

		CHECK(base.Finish() != otherView.Finish());
		CHECK(base.Finish() != movedCaster.Finish());
		CHECK(base.Finish() != extraCaster.Finish());
		CHECK(base.Finish() != lostCaster.Finish());
		CHECK(noCasters.Finish() != lostCaster.Finish());
	}

	TEST_CASE("the hash of words reads every byte and its seed")
	{
		std::array<uint64_t, 8> words{};
		const uint64_t zero = ShadowHashWords(words.data(), sizeof(words), 5);
		CHECK(zero == ShadowHashWords(words.data(), sizeof(words), 5));
		CHECK(zero != ShadowHashWords(words.data(), sizeof(words), 6));

		std::vector<uint64_t> seen{ zero };
		for (size_t i = 0; i < words.size(); ++i)
		{
			words = {};
			words[i] = 1;
			seen.push_back(ShadowHashWords(words.data(), sizeof(words), 5));
		}
		std::sort(seen.begin(), seen.end());
		CHECK(std::adjacent_find(seen.begin(), seen.end()) == seen.end());
	}

	TEST_CASE("ShadowCombine is not symmetric")
	{
		CHECK(ShadowCombine(1, 2) != ShadowCombine(2, 1));
	}
}
