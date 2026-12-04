#pragma once
#include "Tests/GraphicsTest.h"
#include "Tests/TestChecks.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace Dingo
{

	// Auto exposure: the scene's luma is measured on the GPU and the adapted exposure feeds the tone map,
	// the bloom threshold and the MSAA resolve. Scenes go through the post chain (None operator, adaptation
	// speeds 1000) one step after another, and the panel shows the offscreen targets. By readback of the
	// measurement: Statistics::AutoExposureScenes and the "AutoExposure" GPU timer; for grey 0.1, 0.46 and
	// 0.9 the average is log2 of the grey and the exposure log2(0.46) minus it; 0.02 clamps at MaxExposure;
	// the first measurement ever snaps; an odd-size target measures the same grey; CentreWeight 1 favours a
	// bright centre. By readback of the output: the greys land on 0.46 (0.02 on 0.16), from the very first
	// frame; Tone.Exposure +1 doubles it; with auto exposure off (Tone.Exposure +1.5) the bytes equal those drawn before the
	// target ever had a view's state bound; HighPercentile drops a bright band that 1.0 lets darken the
	// field; an adapted +2 EV blooms a 0.3 patch that a manual +2 EV leaves unbloomed; and a 1-pixel line
	// 50 times brighter than white keeps the MSAA weighted resolve free of dark halos, weighed as at a manual +3 EV.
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
		enum class Scene { Grey, Band, Centre, Patch, Line };

		struct Step
		{
			const char* Name = "";
			float Grey = 0.5f;
			bool Measure = true;
			Scene Kind = Scene::Grey;
			bool Odd = false;
			float Speed = 1000.0f;
			float Compensation = 0.0f;
			float HighPercentile = 0.9f;
			float CentreWeight = 0.0f;
			bool Bloom = false;
			std::function<void(const TexturePixels&)> CheckPixels;
			std::function<void(float adaptedEV)> CheckState;
			std::function<void(const TexturePixels&)> CheckFirstFrame;
		};

		void Check(bool condition, const std::string& name) { m_Checks.Check(condition, name); }

		void Advance();
		void DrawStep(Framebuffer* target, const Step& step);
		void CheckStep(const Step& step);
		void ReadPixels(Framebuffer* target, const std::function<void(const TexturePixels&)>& check);
		Framebuffer* TargetOf(const Step& step) const;

	private:
		TestChecks m_Checks;
		std::shared_ptr<int> m_Alive;

		Framebuffer* m_Target = nullptr;
		Framebuffer* m_OddTarget = nullptr;
		Framebuffer* m_LineTarget = nullptr;
		std::vector<Step> m_Steps;
		uint32_t m_Frame = 0;
		bool m_Done = false;
		bool m_FirstSeen = false;
		uint32_t m_ScenesLastFrame = 0;
		uint32_t m_MsaaSamples = 0;

		std::vector<uint8_t> m_OffBefore;
		std::vector<uint8_t> m_LineAutoPixels;
		float m_BandKeptField = -1.0f;
		float m_CentreUniformEV = 0.0f;
		float m_PatchAutoGlow = -1.0f;
	};

}
