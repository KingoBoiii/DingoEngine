#pragma once

#include <glm/glm.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace Dingo
{

	class DustlightLayer;
	class Framebuffer;

	class Checks
	{
	public:
		void Tick(DustlightLayer& layer);
		bool IsDone() const { return m_Done; }
		void Release();

	private:
		struct Stage
		{
			std::function<void()> Enter;
			std::function<void()> Verify;
		};

		void Build(DustlightLayer& layer);
		void BuildGlobalIlluminationStages(DustlightLayer& layer);
		void AddLumaStage(DustlightLayer& layer, std::function<void()> enter, std::function<void()> inspect, std::function<void(float)> onLuma);
		void CheckSunCurve();
		void Check(bool passed, const std::string& name);
		void LogCost() const;
		void Finish();

	private:
		std::vector<Stage> m_Stages;
		Framebuffer* m_Capture = nullptr;
		std::shared_ptr<int> m_Alive = std::make_shared<int>(0);
		glm::mat4 m_CaptureViewProjection{ 1.0f };
		size_t m_Index = 0;
		int m_Wait = -1;
		uint32_t m_StageBakes = 0;
		int m_ReadyFrames = 0;
		bool m_SunChecked = false;
		bool m_Built = false;
		bool m_Done = false;
		int m_Passed = 0;
		int m_Failed = 0;
	};

}
