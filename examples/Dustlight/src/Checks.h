#pragma once

#include <glm/glm.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace Dingo
{

	class DustlightLayer;
	struct TexturePixels;
	class Framebuffer;

	class Checks
	{
	public:
		void Tick(DustlightLayer& layer);
		// After the scene renders and before ImGui. The swap chain can't be read back, so a stage that
		// reads pixels draws the scene once more into a window-sized target.
		void AfterRender(DustlightLayer& layer);
		bool IsDone() const { return m_Done; }
		static void LogCost();
		void Release();

	private:
		struct Stage
		{
			std::function<void()> Enter;
			std::function<void()> Verify;
			// Set instead of Verify for a stage that reads the final framebuffer back.
			std::function<void(const TexturePixels&)> VerifyPixels;
		};

		void Build(DustlightLayer& layer);
		void BuildGlobalIlluminationStages(DustlightLayer& layer);
		void AddLumaStage(DustlightLayer& layer, std::function<void()> enter, std::function<void()> inspect, std::function<void(float)> onLuma);
		void CheckSunCurve();
		void Check(bool passed, const std::string& name);
		void AddAutoExposureStages(DustlightLayer& layer);
		void AddGradeStages(DustlightLayer& layer);
		void AddHdrStages();
		void CheckHdrStatus(const std::string& label);
		void Finish();

	private:
		std::vector<Stage> m_Stages;
		Framebuffer* m_Capture = nullptr;
		std::shared_ptr<int> m_Alive = std::make_shared<int>(0);
		glm::mat4 m_CaptureViewProjection{ 1.0f };
		size_t m_Index = 0;
		int m_Wait = -1;
		bool m_ReadRequested = false;
		int m_ReadFrames = 0;
		std::shared_ptr<std::optional<TexturePixels>> m_Pixels;
		Framebuffer* m_ReadTarget = nullptr;
		uint32_t m_StageBakes = 0;
		int m_ReadyFrames = 0;
		bool m_SunChecked = false;
		bool m_AutoExposureWasOn = false;
		bool m_Built = false;
		bool m_Done = false;
		int m_Passed = 0;
		int m_Failed = 0;
	};

}
