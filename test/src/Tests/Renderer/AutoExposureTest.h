#pragma once
#include "Tests/GraphicsTest.h"
#include "Tests/TestChecks.h"

#include <memory>
#include <string>
#include <vector>

namespace Dingo
{

	// Phase 1 of auto-exposure, which measures the scene's luminance and adapts an exposure nothing reads
	// yet. A uniform grey scene goes through the post chain (None operator, adaptation speeds 1000) one
	// step after another, and the panel shows the offscreen targets. It checks by readback of the
	// measurement: Statistics::AutoExposureScenes counts one enabled scene and none with it off, and the
	// "AutoExposure" GPU timer runs; for grey 0.1, 0.46 and 0.9 the average is log2 of the grey and the
	// target and adapted exposure are log2(0.46) minus it; grey 0.02 clamps at MaxExposure; the first
	// measurement ever snaps to its target; the target's pixels are byte-identical with and without
	// the measurement; and an odd-size target (255 x 143) measures the same grey.
	class AutoExposureTest : public GraphicsTest
	{
	public:
		AutoExposureTest() = default;
		virtual ~AutoExposureTest() = default;

	public:
		void Initialize() override;
		void Update(float deltaTime) override;
		void Cleanup() override;
		void Resize(uint32_t width, uint32_t height) override;
		void ImGuiRender() override;

	private:
		struct Step
		{
			float Grey = 0.5f;
			bool Measure = true;
			bool Odd = false;
			bool Pixels = false;
		};

		void Check(bool condition, const std::string& name) { m_Checks.Check(condition, name); }

		void Advance();
		void DrawGrey(Framebuffer* target, float grey, bool measure, float speed);
		void CheckStep(const Step& step, uint32_t index);
		void ReadPixels(Framebuffer* target, bool measured);

	private:
		TestChecks m_Checks;
		std::shared_ptr<int> m_Alive;

		Framebuffer* m_Target = nullptr;
		Framebuffer* m_OddTarget = nullptr;
		std::vector<Step> m_Steps;
		uint32_t m_Frame = 0;
		bool m_Done = false;
		bool m_FirstSeen = false;
		uint32_t m_ScenesLastFrame = 0;

		std::vector<uint8_t> m_MeasuredPixels;
		std::vector<uint8_t> m_PlainPixels;
		bool m_HaveMeasured = false;
		bool m_HavePlain = false;
	};

}
