#include "depch.h"
#include "ShadowTileCache.h"

#include <algorithm>

namespace Dingo::Internal
{

	bool ShadowTileCache::IsCached(const glm::uvec2& corner, uint32_t size, uint64_t key) const
	{
		return std::ranges::any_of(m_Entries, [&](const Entry& entry) { return entry.Corner == corner && entry.Size == size && entry.Key == key; });
	}

	void ShadowTileCache::Commit(const glm::uvec2& corner, uint32_t size, uint64_t key)
	{
		std::erase_if(m_Entries, [&](const Entry& entry)
		{
			return entry.Corner.x < corner.x + size && corner.x < entry.Corner.x + entry.Size &&
				entry.Corner.y < corner.y + size && corner.y < entry.Corner.y + entry.Size;
		});
		m_Entries.push_back({ corner, size, key });
	}

}
