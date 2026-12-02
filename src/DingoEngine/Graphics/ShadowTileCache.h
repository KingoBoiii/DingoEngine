#pragma once

// Engine-internal: what the shadow atlas holds, per tile. Renderer3D keys a tile on everything that
// decides its pixels (its view, the casters that reach it, the renderer's epoch); a tile whose key and
// square match an entry is left alone, and a tile drawn over an entry evicts it.

#include <glm/glm.hpp>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace Dingo::Internal
{

	// The splitmix64 finalizer: a few instructions, every input bit reaching every output bit.
	inline uint64_t ShadowMix(uint64_t value)
	{
		value += 0x9E3779B97F4A7C15ull;
		value = (value ^ (value >> 30)) * 0xBF58476D1CE4E5B9ull;
		value = (value ^ (value >> 27)) * 0x94D049BB133111EBull;
		return value ^ (value >> 31);
	}

	inline uint64_t ShadowCombine(uint64_t seed, uint64_t value)
	{
		return ShadowMix(seed ^ (ShadowMix(value) + 0x9E3779B97F4A7C15ull + (seed << 6) + (seed >> 2)));
	}

	// Folds `bytes` (a multiple of 8) into the seed, a word at a time.
	inline uint64_t ShadowHashWords(const void* data, size_t bytes, uint64_t seed)
	{
		const unsigned char* p = static_cast<const unsigned char*>(data);
		uint64_t h = seed;
		for (size_t offset = 0; offset + sizeof(uint64_t) <= bytes; offset += sizeof(uint64_t))
		{
			uint64_t word;
			std::memcpy(&word, p + offset, sizeof(word));
			h = (h ^ word) * 0x9E3779B97F4A7C15ull;
			h ^= h >> 29;
		}
		return ShadowMix(h);
	}

	// The casters reaching a tile, summed: the order they were submitted in can't change the key.
	class ShadowKeyBuilder
	{
	public:
		explicit ShadowKeyBuilder(uint64_t tile = 0) : m_Tile(tile) {}

		void AddCaster(uint64_t casterKey)
		{
			m_Sum += ShadowMix(casterKey);
			++m_Count;
		}

		uint32_t GetCasterCount() const { return m_Count; }
		uint64_t Finish() const { return m_Tile + m_Sum + m_Count; }

	private:
		uint64_t m_Tile = 0;
		uint64_t m_Sum = 0;
		uint32_t m_Count = 0;
	};

	class ShadowTileCache
	{
	public:
		bool IsCached(const glm::uvec2& corner, uint32_t size, uint64_t key) const;
		// Records that the square now holds what `key` describes, dropping every entry it overlaps.
		void Commit(const glm::uvec2& corner, uint32_t size, uint64_t key);
		void Reset() { m_Entries.clear(); }
		size_t GetEntryCount() const { return m_Entries.size(); }

	private:
		struct Entry
		{
			glm::uvec2 Corner{ 0 };
			uint32_t Size = 0;
			uint64_t Key = 0;
		};
		std::vector<Entry> m_Entries;
	};

}
