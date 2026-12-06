#pragma once

#include <cstdint>

namespace Dingo
{

	class DustlightLayer;

	class ControlPanel
	{
	public:
		void SetVisible(bool visible) { m_Visible = visible; }
		bool IsVisible() const { return m_Visible; }
		void Update();
		void Draw(DustlightLayer& layer);

	private:
		void DrawGlobalIllumination(DustlightLayer& layer);

	private:
		uint64_t m_InactiveForId = 0;
		uint64_t m_InactiveForGeneration = 0;
		uint32_t m_InactiveProbes = 0;
		int m_StaleState = -1;
		bool m_Visible = true;
		int m_RaymarchResolution = 0;
		float m_RoomDensity = 0.1f;
		float m_SphereDensity = 0.08f;
		bool m_RoomEnabled = true;
		bool m_SphereEnabled = true;
	};

}
