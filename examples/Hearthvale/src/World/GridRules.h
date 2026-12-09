#pragma once
#include "Defs/BuildDefs.h"
#include "Defs/CropDefs.h"
#include "Defs/DecorDefs.h"
#include "World/TileGrid.h"
#include "World/ValleyLayout.h"

#include <cstdint>

namespace Dingo::GridRules
{

	inline int DefLimit(OccupantKind kind)
	{
		switch (kind)
		{
			case OccupantKind::Decoration: return DECOR_KIND_COUNT;
			case OccupantKind::Building:   return BUILD_COUNT;
			case OccupantKind::Landmark:   return LANDMARK_COUNT;
		}
		return 0;
	}

	inline bool CropFieldsValid(int64_t def, int64_t stage)
	{
		return def >= 0 && def < CROP_COUNT && stage >= 0 && stage < CROP_STAGES;
	}

	// Every field a def lookup or footprint reads; position, overlap and id order stay with TileGrid::RestoreOccupant.
	inline bool OccupantFieldsValid(int64_t kind, int64_t defId, int64_t width, int64_t height, int64_t rotation)
	{
		if (kind < 0 || kind > static_cast<int64_t>(OccupantKind::Landmark) || width < 1 || width > 255 || height < 1 || height > 255 || rotation < 0 || rotation > 3)
			return false;
		const OccupantKind occupantKind = static_cast<OccupantKind>(kind);
		if (defId < 0 || defId >= DefLimit(occupantKind))
			return false;
		if (occupantKind == OccupantKind::Building)
		{
			const Footprint footprint = RotatedFootprint(GetBuildDef(static_cast<BuildId>(defId)), static_cast<int>(rotation));
			return width == footprint.W && height == footprint.H;
		}
		return true;
	}

}
