#pragma once
#include "DingoEngine/Graphics/IrradianceVolume.h"

namespace Dingo::Internal
{

	struct IrradianceVolumeAccess
	{
		// Two ProbeState words per probe, then ChannelSh (GI::BuildSourceWords).
		static GraphicsBuffer* GetSource(const IrradianceVolume* volume) { return volume->m_Source; }
		// RG16F, GetData().GetVisibilityWidth() x GetVisibilityHeight().
		static Texture* GetVisibility(const IrradianceVolume* volume) { return volume->m_Visibility; }
		// Replaces the GPU data in place, keeping the pointer and the id and bumping the generation; false leaves the old data.
		static bool Reload(IrradianceVolume* volume, const IrradianceVolumeData& data) { return data.IsValid() && volume->Upload(data); }
	};

}
