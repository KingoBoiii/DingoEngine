#include "AutoExposureTest.h"

#include "DingoEngine/Graphics/AutoExposureParams.h"
#include "DingoEngine/Graphics/PostProcessAccess.h"

#include <glm/gtc/matrix_transform.hpp>
#include <imgui.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <string_view>
#include <thread>

namespace Dingo
{

	namespace
	{
		constexpr uint32_t k_Width = 256;
		constexpr uint32_t k_Height = 144;
		constexpr uint32_t k_OddWidth = 255;
		constexpr uint32_t k_OddHeight = 143;
		constexpr uint32_t k_LineWidth = 320;
		constexpr uint32_t k_LineHeight = 240;
		constexpr uint32_t k_StartFrame = 3;
		constexpr uint32_t k_StepFrames = 16;
		constexpr float k_Key = 0.46f;
		constexpr float k_LineLuma = 50.0f;
		constexpr float k_LineThickness = 0.0172f; // one pixel at the line's distance on the target's height
		// The bloom patch, in pixels of the 256 x 144 target.
		// 12 of 144 rows (8.3 %) at luma 50: inside the 10 % HighPercentile 0.9 drops, and at 1 the closed form darkens the
		// 0.2 field by 0.68 stops.
		constexpr uint32_t k_BandRows = 12;
		constexpr int k_PatchX0 = 108, k_PatchX1 = 148, k_PatchY0 = 52, k_PatchY1 = 92;

		Framebuffer* MakeTarget(const char* name, uint32_t width, uint32_t height)
		{
			return Framebuffer::Create(FramebufferParams()
				.SetDebugName(name)
				.SetWidth(static_cast<int32_t>(width))
				.SetHeight(static_cast<int32_t>(height))
				.AddAttachment({ TextureFormat::RGBA8_UNORM }));
		}

		// A raw Begin into `target` with no view key, the first of the frame for that target.
		uint64_t KeyOf(const Framebuffer* target)
		{
			return Internal::MakeExposureKey(0, target->GetId(), 0);
		}

		double Seconds()
		{
			return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
		}

		// The time step's two greys, 4 stops apart: auto exposure +2 and -2 EV.
		constexpr float k_TimeDark = 0.115f;
		constexpr float k_TimeBright = 1.84f;
		constexpr double k_TimeRead = 0.5;
		constexpr double k_GapSeconds = 0.5;

		bool Complete(const TexturePixels& pixels)
		{
			return pixels.Width > 0 && pixels.Data.size() == static_cast<size_t>(pixels.Width) * pixels.Height * 4;
		}

		float Red(const TexturePixels& pixels, uint32_t x, uint32_t y)
		{
			return static_cast<float>(pixels.Data[(static_cast<size_t>(y) * pixels.Width + x) * 4]) / 255.0f;
		}

		template<typename Inside>
		float MeanRed(const TexturePixels& pixels, Inside inside)
		{
			double sum = 0.0;
			uint32_t count = 0;
			for (uint32_t y = 0; y < pixels.Height; ++y)
			{
				for (uint32_t x = 0; x < pixels.Width; ++x)
				{
					if (!inside(static_cast<int>(x), static_cast<int>(y)))
						continue;
					sum += Red(pixels, x, y);
					++count;
				}
			}
			return count ? static_cast<float>(sum / count) : -1.0f;
		}

		float MeanRed(const TexturePixels& pixels)
		{
			return MeanRed(pixels, [](int, int) { return true; });
		}

		// The rows between 40 % and 60 % of the height: clear of the bright band at either edge.
		float MiddleRows(const TexturePixels& pixels)
		{
			const int y0 = static_cast<int>(pixels.Height * 2 / 5);
			const int y1 = static_cast<int>(pixels.Height * 3 / 5);
			return MeanRed(pixels, [y0, y1](int, int y) { return y >= y0 && y < y1; });
		}

		int PatchDistance(int x, int y)
		{
			const int dx = (std::max)({ k_PatchX0 - x, x - (k_PatchX1 - 1), 0 });
			const int dy = (std::max)({ k_PatchY0 - y, y - (k_PatchY1 - 1), 0 });
			return (std::max)(dx, dy);
		}

		float PatchRing(const TexturePixels& pixels)
		{
			return MeanRed(pixels, [](int x, int y) { const int d = PatchDistance(x, y); return d >= 3 && d <= 8; });
		}

		float PatchFar(const TexturePixels& pixels)
		{
			const int w = static_cast<int>(pixels.Width);
			const int h = static_cast<int>(pixels.Height);
			return MeanRed(pixels, [w, h](int x, int y) { return (x < 16 || x >= w - 16) && (y < 16 || y >= h - 16); });
		}
	}

	void AutoExposureTest::Initialize()
	{
		m_Checks.clear();
		m_Alive = std::make_shared<int>(0);
		m_Frame = 0;
		m_Done = false;
		m_FirstSeen = false;
		m_OffBefore.clear();
		m_LineAutoPixels.clear();
		m_BandKeptField = -1.0f;
		m_CentreUniformEV = 0.0f;
		m_PatchAutoGlow = -1.0f;
		m_ResizeBefore = -1.0f;
		m_GapBefore = -1.0f;
		m_GapStart = 0.0;
		m_IdleViewsBefore = 0;
		m_Time = TimeRun();
		m_StepIndex = 0;
		m_Within = 0;

		m_Target = MakeTarget("AutoExposureTarget", k_Width, k_Height);
		m_OddTarget = MakeTarget("AutoExposureOddTarget", k_OddWidth, k_OddHeight);
		m_LineTarget = MakeTarget("AutoExposureLineTarget", k_LineWidth, k_LineHeight);
		m_TargetB = MakeTarget("AutoExposureTargetB", k_Width, k_Height);
		m_SharedTarget = MakeTarget("AutoExposureSharedTarget", 2 * k_Width, k_Height);
		m_ResizeTarget = MakeTarget("AutoExposureResizeTarget", k_Width, k_Height);
		m_GapTarget = MakeTarget("AutoExposureGapTarget", k_Width, k_Height);
		m_TimeTarget = MakeTarget("AutoExposureTimeTarget", k_Width, k_Height);
		BuildScenes();

		auto expectNear = [this](float value, float expected, float tolerance, const std::string& what)
		{
			Check(std::abs(value - expected) <= tolerance, std::format("{}: output {:.3f} is within {} of {:.3f}", what, value, tolerance, expected));
		};

		m_Steps.clear();
		m_Steps.push_back({ .Name = "grey 0.1, off, Tone.Exposure +1.5", .Grey = 0.1f, .Measure = false, .Compensation = 1.5f,
			.CheckPixels = [this, expectNear](const TexturePixels& pixels)
			{
				m_OffBefore = pixels.Data;
				expectNear(MeanRed(pixels), 0.1f * std::exp2(1.5f), 0.01f, "Auto exposure off at Tone.Exposure +1.5, before any view's state is bound");
			} });
		m_Steps.push_back({ .Name = "grey 0.1", .Grey = 0.1f, .Speed = 0.01f,
			.CheckPixels = [expectNear](const TexturePixels& pixels) { expectNear(MeanRed(pixels), k_Key, 0.03f, "Grey 0.1 settles on the key"); },
			.CheckFirstFrame = [expectNear](const TexturePixels& pixels) { expectNear(MeanRed(pixels), k_Key, 0.03f, "The first frame with auto exposure already shows the converged grey (adapting at 0.01/s)"); } });
		m_Steps.push_back({ .Name = "grey 0.46", .Grey = 0.46f,
			.CheckPixels = [expectNear](const TexturePixels& pixels) { expectNear(MeanRed(pixels), k_Key, 0.03f, "Grey 0.46 stays on the key"); } });
		m_Steps.push_back({ .Name = "grey 0.9", .Grey = 0.9f,
			.CheckPixels = [expectNear](const TexturePixels& pixels) { expectNear(MeanRed(pixels), k_Key, 0.03f, "Grey 0.9 settles on the key"); } });
		m_Steps.push_back({ .Name = "grey 0.02", .Grey = 0.02f,
			.CheckPixels = [expectNear](const TexturePixels& pixels) { expectNear(MeanRed(pixels), 0.16f, 0.03f, "Grey 0.02 reaches only MaxExposure (+3 EV)"); } });
		m_Steps.push_back({ .Name = "grey 0.1, off again, Tone.Exposure +1.5", .Grey = 0.1f, .Measure = false, .Compensation = 1.5f,
			.CheckPixels = [this](const TexturePixels& pixels)
			{
				Check(!pixels.Data.empty() && pixels.Data == m_OffBefore,
					std::format("Auto exposure off is bit-identical to the manual path: the {} bytes equal those drawn before the target read a view's state (now +3 EV)", pixels.Data.size()));
			} });
		m_Steps.push_back({ .Name = "grey 0.46, 255x143", .Grey = 0.46f, .Odd = true });
		m_Steps.push_back({ .Name = "grey 0.1, Tone.Exposure +1", .Grey = 0.1f, .Compensation = 1.0f,
			.CheckPixels = [expectNear](const TexturePixels& pixels) { expectNear(MeanRed(pixels), 2.0f * k_Key, 0.05f * 2.0f * k_Key, "Tone.Exposure +1 doubles the auto-exposed grey"); } });
		m_Steps.push_back({ .Name = "band of 50 on 0.2, HighPercentile 0.9", .Grey = 0.2f, .Kind = Scene::Band,
			.CheckPixels = [this, expectNear](const TexturePixels& pixels)
			{
				m_BandKeptField = MiddleRows(pixels);
				expectNear(m_BandKeptField, k_Key, 0.05f, "HighPercentile 0.9 leaves out an 8 % band at luma 50: the 0.2 field");
			} });
		m_Steps.push_back({ .Name = "band of 50 on 0.2, HighPercentile 1", .Grey = 0.2f, .Kind = Scene::Band, .HighPercentile = 1.0f,
			.CheckPixels = [this](const TexturePixels& pixels)
			{
				const float field = MiddleRows(pixels);
				const float stops = (m_BandKeptField > 0.0f && field > 0.0f) ? std::log2(m_BandKeptField / field) : 0.0f;
				Check(stops > 0.5f, std::format("HighPercentile 1 lets the band darken the field by {:.2f} stops ({:.3f} against {:.3f}), more than 0.5", stops, field, m_BandKeptField));
			} });
		m_Steps.push_back({ .Name = "bright centre, CentreWeight 0", .Grey = 0.05f, .Kind = Scene::Centre,
			.CheckState = [this](float adapted) { m_CentreUniformEV = adapted; } });
		m_Steps.push_back({ .Name = "bright centre, CentreWeight 1", .Grey = 0.05f, .Kind = Scene::Centre, .CentreWeight = 1.0f,
			.CheckState = [this](float adapted)
			{
				Check(adapted < m_CentreUniformEV - 0.25f, std::format("CentreWeight 1 favours the bright centre: adapted {:.2f} EV against {:.2f} at 0", adapted, m_CentreUniformEV));
			} });
		m_Steps.push_back({ .Name = "0.3 patch on 0.115, auto, bloom", .Grey = 0.115f, .Kind = Scene::Patch, .Bloom = true,
			.CheckPixels = [this, expectNear](const TexturePixels& pixels)
			{
				const float far = PatchFar(pixels);
				m_PatchAutoGlow = PatchRing(pixels) - far;
				expectNear(far, k_Key, 0.05f, "The 0.115 field settles near the key at about +2 EV");
				Check(m_PatchAutoGlow > 0.03f, std::format("At an adapted +2 EV the 0.3 patch (1.2 exposed) passes the bloom threshold 1: the ring around it is {:.3f} brighter than the far field", m_PatchAutoGlow));
			},
			.CheckState = [this](float adapted) { Check(std::abs(adapted - 2.0f) <= 0.2f, std::format("The patch scene adapts to {:.2f} EV, within 0.2 of +2", adapted)); } });
		m_Steps.push_back({ .Name = "0.3 patch on 0.115, manual +2, bloom", .Grey = 0.115f, .Measure = false, .Kind = Scene::Patch, .Compensation = 2.0f, .Bloom = true,
			.CheckPixels = [this, expectNear](const TexturePixels& pixels)
			{
				const float far = PatchFar(pixels);
				const float glow = PatchRing(pixels) - far;
				expectNear(far, k_Key, 0.05f, "Manual +2 EV shows the 0.115 field near the key");
				Check(std::abs(glow) <= 2.0f / 255.0f, std::format("A manual +2 EV leaves the bloom threshold in scene units, so the 0.3 patch doesn't bloom: ring minus far field {:.4f} (auto: {:.3f})", glow, m_PatchAutoGlow));
			} });
		m_Steps.push_back({ .Name = "MSAA 4x line of 50 on 0.05", .Grey = 0.05f, .Kind = Scene::Line,
			.CheckPixels = [this](const TexturePixels& pixels)
			{
				if (m_MsaaSamples < 2)
				{
					DE_INFO("AutoExposure: the device has no MSAA for the scene formats, so the line check is skipped");
					return;
				}
				m_LineAutoPixels = pixels.Data;
				uint32_t lit = 0;
				uint32_t halo = 0;
				for (uint32_t y = 1; y + 1 < pixels.Height; ++y)
				{
					for (uint32_t x = 60; x < 260; ++x)
					{
						const float value = Red(pixels, x, y) + 3.0f / 255.0f;
						lit += Red(pixels, x, y) > 0.9f ? 1 : 0;
						halo += (value < Red(pixels, x, y - 1) && value < Red(pixels, x, y + 1)) ? 1 : 0;
						halo += (value < Red(pixels, x - 1, y) && value < Red(pixels, x + 1, y)) ? 1 : 0;
					}
				}
				Check(lit > 150 && halo == 0,
					std::format("MSAA {}x with auto exposure at +3 EV: a 1-pixel line {} times brighter than white shows no dark pixel between brighter neighbours after the weighted resolve ({} lit pixels, {} dark halo pixels)",
						m_MsaaSamples, static_cast<int>(k_LineLuma), lit, halo));
			},
			.CheckState = [this](float adapted) { Check(std::abs(adapted - 3.0f) <= 0.05f, std::format("The line scene adapts to {:.2f} EV: the 0.05 field clamps at MaxExposure 3", adapted)); } });
		// The weighted resolve weighs samples by the exposure the tone map applies: an adapted +3 EV must weigh them
		// as a manual +3 EV does, or the line's edge pixels differ.
		m_Steps.push_back({ .Name = "MSAA 4x line of 50 on 0.05, manual +3", .Grey = 0.05f, .Measure = false, .Kind = Scene::Line, .Compensation = 3.0f,
			.CheckPixels = [this](const TexturePixels& pixels)
			{
				if (m_MsaaSamples < 2 || m_LineAutoPixels.size() != pixels.Data.size())
					return;
				int worst = 0;
				for (size_t i = 0; i < pixels.Data.size(); ++i)
					worst = (std::max)(worst, std::abs(static_cast<int>(pixels.Data[i]) - static_cast<int>(m_LineAutoPixels[i])));
				Check(worst <= 1, std::format("The MSAA resolve weighs by the adapted exposure: the line at an adapted +3 EV matches a manual +3 EV within {} of 1 step", worst));
			} });

		AddLifecycleSteps();

		Internal::PostProcessAccess::SetExposureReadback(Renderer::GetPostProcessStack(), true);
		Internal::PostProcessAccess::ResetExposure(Renderer::GetPostProcessStack());
	}

	void AutoExposureTest::AddLifecycleSteps()
	{
		auto expectNear = [this](float value, float expected, float tolerance, const std::string& what)
		{
			Check(std::abs(value - expected) <= tolerance, std::format("{}: output {:.3f} is within {} of {:.3f}", what, value, tolerance, expected));
		};

		m_Steps.push_back({ .Name = "grey 0.1 before the reset", .Grey = 0.1f });
		m_Steps.push_back({ .Name = "grey 0.4 at 0.01/s, no reset",
			.Run = [this](uint32_t within)
			{
				DrawStep(m_Target, Step{ .Grey = 0.4f, .Speed = 0.01f });
				if (within == 14)
					ReadPixels(m_Target, [this](const TexturePixels& pixels)
					{
						const float mean = MeanRed(pixels);
						Check(mean > 0.8f, std::format("Without a reset, an eye adapting at 0.01/s stays near grey 0.1's +2.2 EV after grey 0.4 comes in: output {:.3f}, above 0.8", mean));
					});
				return within == 15;
			} });
		m_Steps.push_back({ .Name = "grey 0.4 at 0.01/s, ResetAutoExposure",
			.Run = [this, expectNear](uint32_t within)
			{
				if (within == 0)
					Renderer::GetPostProcessStack().ResetAutoExposure();
				DrawStep(m_Target, Step{ .Grey = 0.4f, .Speed = 0.01f });
				if (within == 0)
					ReadPixels(m_Target, [expectNear](const TexturePixels& pixels) { expectNear(MeanRed(pixels), k_Key, 0.03f, "PostProcessStack::ResetAutoExposure snaps the next Begin's eye in one frame"); });
				return within == 3;
			} });

		// The scene targets of a size are handed out in Begin order, so swapping the order swaps them; each eye must
		// follow its caller, not its scene target.
		m_Steps.push_back({ .Name = "two callers of one size, Begins swapping order",
			.Run = [this, expectNear](uint32_t within)
			{
				PostProcessStack& post = Renderer::GetPostProcessStack();
				if (within == 0)
					Internal::PostProcessAccess::ResetExposure(post);
				const Step bright{ .Grey = 0.9f, .Speed = 0.01f };
				const Step dark{ .Grey = 0.1f, .Speed = 0.01f };
				if (within >= 2 && within % 2 == 0)
				{
					DrawStep(m_TargetB, dark);
					DrawStep(m_Target, bright);
				}
				else
				{
					DrawStep(m_Target, bright);
					DrawStep(m_TargetB, dark);
				}
				if (within == 14)
				{
					ReadPixels(m_Target, [expectNear](const TexturePixels& pixels) { expectNear(MeanRed(pixels), k_Key, 0.03f, "Two callers swapping Begin order: the bright one (0.9) keeps its own eye"); });
					ReadPixels(m_TargetB, [expectNear](const TexturePixels& pixels) { expectNear(MeanRed(pixels), k_Key, 0.03f, "Two callers swapping Begin order: the dark one (0.1) keeps its own eye"); });
				}
				if (within == 15)
					Check(m_ScenesLastFrame == 2, std::format("Two callers: Statistics::AutoExposureScenes is {}, expected 2", m_ScenesLastFrame));
				return within == 15;
			} });

		m_Steps.push_back({ .Name = "SceneRenderer: two cameras on one target, swapping order",
			.Run = [this, expectNear](uint32_t within)
			{
				RenderScenes(within >= 2 && within % 2 == 0);
				if (within == 1)
					Check(!m_BrightCamera.GetComponent<PostProcessComponent>().ResetAutoExposure && !m_DarkCamera.GetComponent<PostProcessComponent>().ResetAutoExposure,
						"SceneRenderer clears PostProcessComponent::ResetAutoExposure after use");
				if (within == 14)
					ReadPixels(m_SharedTarget, [expectNear](const TexturePixels& pixels)
					{
						const int half = static_cast<int>(pixels.Width / 2);
						expectNear(MeanRed(pixels, [half](int x, int) { return x >= 4 && x < half - 4; }), k_Key, 0.03f, "SceneRenderer, two cameras into one target swapping order: the bright camera (0.9) keeps its own eye");
						expectNear(MeanRed(pixels, [half](int x, int) { return x >= half + 4 && x < 2 * half - 4; }), k_Key, 0.03f, "SceneRenderer, two cameras into one target swapping order: the dark camera (0.1) keeps its own eye");
					});
				return within == 15;
			} });
		m_Steps.push_back({ .Name = "SceneRenderer: PostProcessComponent::ResetAutoExposure",
			.Run = [this, expectNear](uint32_t within)
			{
				if (within == 0)
				{
					m_BrightScene->SetClearColor(glm::vec4(0.2f, 0.2f, 0.2f, 1.0f));
					m_BrightCamera.GetComponent<PostProcessComponent>().ResetAutoExposure = true;
				}
				RenderScenes(false);
				if (within == 0)
					ReadPixels(m_SharedTarget, [expectNear](const TexturePixels& pixels)
					{
						const int half = static_cast<int>(pixels.Width / 2);
						expectNear(MeanRed(pixels, [half](int x, int) { return x >= 4 && x < half - 4; }), k_Key, 0.03f, "PostProcessComponent::ResetAutoExposure snaps its camera onto a 0.2 clear (0.1 unsnapped) in one frame");
					});
				if (within == 1)
					Check(!m_BrightCamera.GetComponent<PostProcessComponent>().ResetAutoExposure, "SceneRenderer clears the camera's ResetAutoExposure after the frame it snapped");
				return within == 3;
			} });

		// A snap shows as the output jumping to 0.46; continuing, it stays near 0.2 at grey 0.1's +2.2 EV (0.92).
		m_Steps.push_back({ .Name = "resize a caller mid-adaptation",
			.Run = [this](uint32_t within)
			{
				const bool settle = within < 4;
				if (within == 16)
					m_ResizeTarget->Resize(k_Width + 64, k_Height + 36);
				DrawStep(m_ResizeTarget, Step{ .Grey = settle ? 0.1f : 0.2f, .Speed = settle ? 1000.0f : 0.01f });
				if (within == 15)
					ReadPixels(m_ResizeTarget, [this](const TexturePixels& pixels) { m_ResizeBefore = MeanRed(pixels); });
				if (within == 20)
					ReadPixels(m_ResizeTarget, [this](const TexturePixels& pixels)
					{
						const float after = MeanRed(pixels);
						Check(m_ResizeBefore > 0.0f && std::abs(after - m_ResizeBefore) <= 0.02f,
							std::format("Resizing a caller keeps its eye: output {:.3f} after the resize, {:.3f} before (a snap shows 0.46)", after, m_ResizeBefore));
					});
				return within == 20;
			} });

		// One step after a gap may adapt by at most 0.1 s: at 1/s from +2.2 toward +1.2 EV that is 0.095 EV; a snap is
		// 1 EV, and the unclamped 0.5 s gap 0.39 EV.
		m_Steps.push_back({ .Name = "a 0.5 s gap without a Begin",
			.Run = [this](uint32_t within)
			{
				if (within < 4)
					DrawStep(m_GapTarget, Step{ .Grey = 0.1f });
				else if (within < 9)
				{
					DrawStep(m_GapTarget, Step{ .Grey = 0.2f, .Speed = 0.01f });
					if (within == 8)
					{
						m_GapStart = Seconds();
						ReadPixels(m_GapTarget, [this](const TexturePixels& pixels) { m_GapBefore = MeanRed(pixels); });
					}
				}
				else if (within == 9)
				{
					// One long frame, as a hitch is: waiting over many frames could outlast the views' idle limit.
					std::this_thread::sleep_for(std::chrono::duration<double>(k_GapSeconds));
					return false;
				}
				else
				{
					DrawStep(m_GapTarget, Step{ .Grey = 0.2f, .Speed = 1.0f });
					const double gap = Seconds() - m_GapStart;
					ReadPixels(m_GapTarget, [this, gap](const TexturePixels& pixels)
					{
						const float after = MeanRed(pixels);
						const float stops = (m_GapBefore > 0.0f && after > 0.0f) ? std::log2(m_GapBefore / after) : -1.0f;
						Check(stops >= 0.03f && stops <= 0.15f,
							std::format("After a {:.2f} s gap the eye continues by one clamped 0.1 s step: {:.3f} EV ({:.3f} to {:.3f}), expected 0.095 (a snap is 1)", gap, stops, m_GapBefore, after));
					});
					return true;
				}
				return false;
			} });

		m_Steps.push_back({ .Name = "default speeds: 4 stops toward bright and toward dark",
			.Run = [this](uint32_t) { return RunTime(); } });

		// Every view goes idle here: m_Target draws with auto exposure off into the 256 x 144 scene target whose
		// exposure binding the views above left behind.
		m_Steps.push_back({ .Name = "idle views are freed",
			.Run = [this](uint32_t within)
			{
				PostProcessStack& post = Renderer::GetPostProcessStack();
				if (within < 4)
				{
					DrawStep(m_TargetB, Step{ .Grey = 0.1f });
					return false;
				}
				DrawStep(m_Target, Step{ .Grey = 0.1f, .Measure = false, .Compensation = 1.5f });
				if (within == 4)
					m_IdleViewsBefore = Internal::PostProcessAccess::GetExposureViewCount(post);
				const uint32_t last = 4 + static_cast<uint32_t>(Internal::k_ExposureViewMaxIdleFrames) + 4;
				if (within == last)
				{
					const uint32_t views = Internal::PostProcessAccess::GetExposureViewCount(post);
					Check(m_IdleViewsBefore > 0 && views == 0, std::format("Views unused for {} frames are freed: {} before, {} after", Internal::k_ExposureViewMaxIdleFrames, m_IdleViewsBefore, views));
					ReadPixels(m_Target, [this](const TexturePixels& pixels)
					{
						Check(!pixels.Data.empty() && pixels.Data == m_OffBefore, "After its view is freed, a scene target that read it draws the manual path bit-identically (back on the neutral state)");
					});
				}
				return within == last;
			} });
	}

	void AutoExposureTest::BuildScenes()
	{
		auto make = [](const char* name, float grey, Entity& camera)
		{
			Dingo::Scene* scene = new Dingo::Scene(name);
			scene->SetClearColor(glm::vec4(grey, grey, grey, 1.0f));
			camera = scene->CreateEntity("Camera");
			camera.AddComponent<Transform3DComponent>(Transform3DComponent(glm::vec3(0.0f, 0.0f, 5.0f)));
			CameraComponent& component = camera.AddComponent<CameraComponent>();
			component.Type = CameraComponent::ProjectionType::Perspective;
			component.Primary = true;
			PostProcessComponent& post = camera.AddComponent<PostProcessComponent>();
			post.Settings.Enabled = true;
			post.Settings.Tone.Operator = ToneMapOperator::None;
			post.Settings.AutoExposure.Enabled = true;
			post.Settings.AutoExposure.AdaptToBrightSpeed = 0.01f;
			post.Settings.AutoExposure.AdaptToDarkSpeed = 0.01f;
			post.ResetAutoExposure = true;
			return scene;
		};
		m_BrightScene = make("Auto Exposure Test: bright", 0.9f, m_BrightCamera);
		m_DarkScene = make("Auto Exposure Test: dark", 0.1f, m_DarkCamera);
	}

	// The bright camera draws the left half and the dark one the right, in either order.
	void AutoExposureTest::RenderScenes(bool swapped)
	{
		Framebuffer* previous = Renderer::GetRenderTarget();
		Renderer::SetRenderTarget(m_SharedTarget);
		SceneRenderer& sceneRenderer = Application::Get().GetSceneRenderer();
		for (int i = 0; i < 2; ++i)
		{
			const bool bright = (i == 0) != swapped;
			Renderer::SetViewport(Viewport{ bright ? 0.0f : static_cast<float>(k_Width), 0.0f, static_cast<float>(k_Width), static_cast<float>(k_Height) });
			sceneRenderer.Render(bright ? *m_BrightScene : *m_DarkScene);
		}
		Renderer::ResetViewport();
		Renderer::SetRenderTarget(previous);
	}

	// Settles on one grey at speed 1000, then switches to the other, 4 stops away, at the default speeds and reads
	// the output once 0.5 s have passed. The error left is exp(-speed * t): 0.22 toward bright (3/s), 0.61 toward
	// dark (1/s). The compensation keeps each direction's output inside 0..1.
	bool AutoExposureTest::RunTime()
	{
		TimeRun& run = m_Time;
		if (run.Direction >= 2)
		{
			if ((run.Error[0] < 0.0f || run.Error[1] < 0.0f) && ++run.Waited < 60)
				return false;
			if (run.Slow)
			{
				DE_INFO("AutoExposure: a frame took longer than the 0.1 s step clamp, so the adaptation speed check is skipped");
				return true;
			}
			const float bright = std::exp(-3.0f * static_cast<float>(run.Elapsed[0]));
			const float dark = std::exp(-1.0f * static_cast<float>(run.Elapsed[1]));
			Check(std::abs(run.Error[0] - bright) <= 0.15f, std::format("Toward bright at 3/s, {:.2f} s after a 4-stop step {:.2f} of it is left, within 0.15 of {:.2f}", run.Elapsed[0], run.Error[0], bright));
			Check(std::abs(run.Error[1] - dark) <= 0.15f, std::format("Toward dark at 1/s, {:.2f} s after a 4-stop step {:.2f} of it is left, within 0.15 of {:.2f}", run.Elapsed[1], run.Error[1], dark));
			Check(run.Error[0] < run.Error[1] - 0.2f, std::format("The eye adapts faster toward bright ({:.2f} left) than toward dark ({:.2f} left)", run.Error[0], run.Error[1]));
			return true;
		}

		const bool toBright = run.Direction == 0;
		const float startGrey = toBright ? k_TimeDark : k_TimeBright;
		const float endGrey = toBright ? k_TimeBright : k_TimeDark;
		const float compensation = toBright ? -3.0f : 1.0f;
		const double now = Seconds();
		if (run.Frame > 0 && now - run.Last > Internal::k_AutoExposureMaxStep)
			run.Slow = true;
		run.Last = now;
		// The first step toward the new grey covers the time since this frame.
		if (run.Frame == 3)
			run.Start = now;
		const bool settle = run.Frame < 4;
		DrawStep(m_TimeTarget, Step{ .Grey = settle ? startGrey : endGrey, .Speed = 1000.0f, .Compensation = compensation,
			.DefaultSpeeds = !settle, .MinExposure = -6.0f, .MaxExposure = 6.0f });
		const double elapsed = settle ? 0.0 : now - run.Start;
		++run.Frame;
		if (elapsed >= k_TimeRead)
		{
			const int direction = run.Direction;
			run.Elapsed[direction] = elapsed;
			ReadPixels(m_TimeTarget, [this, direction, toBright, endGrey, compensation](const TexturePixels& pixels)
			{
				const float start = toBright ? 2.0f : -2.0f;
				const float target = -start;
				const float adapted = std::log2((std::max)(MeanRed(pixels), 1e-4f) / endGrey) - compensation;
				m_Time.Error[direction] = (target - adapted) / (target - start);
			});
			++run.Direction;
			run.Frame = 0;
		}
		return false;
	}

	Framebuffer* AutoExposureTest::TargetOf(const Step& step) const
	{
		if (step.Kind == Scene::Line)
			return m_LineTarget;
		return step.Odd ? m_OddTarget : m_Target;
	}

	void AutoExposureTest::DrawStep(Framebuffer* target, const Step& step)
	{
		PostProcessStack& post = Renderer::GetPostProcessStack();
		PostProcessSettings settings;
		settings.Enabled = true;
		settings.Tone.Operator = ToneMapOperator::None;
		settings.Tone.Exposure = step.Compensation;
		settings.AutoExposure.Enabled = step.Measure;
		if (!step.DefaultSpeeds)
		{
			settings.AutoExposure.AdaptToBrightSpeed = step.Speed;
			settings.AutoExposure.AdaptToDarkSpeed = step.Speed;
		}
		settings.AutoExposure.MinExposure = step.MinExposure;
		settings.AutoExposure.MaxExposure = step.MaxExposure;
		settings.AutoExposure.HighPercentile = step.HighPercentile;
		settings.AutoExposure.CentreWeight = step.CentreWeight;
		if (step.Bloom)
		{
			settings.Bloom.Enabled = true;
			settings.Bloom.Intensity = 1.0f;
			settings.Bloom.Threshold = 1.0f;
			settings.Bloom.Knee = 0.1f;
		}
		if (step.Kind == Scene::Line)
		{
			settings.AntiAliasing.Mode = AntiAliasingMode::MSAA;
			settings.AntiAliasing.MsaaSamples = 4;
		}

		Framebuffer* previous = Renderer::GetRenderTarget();
		Renderer::SetRenderTarget(target);
		const glm::vec4 field(step.Grey, step.Grey, step.Grey, 1.0f);

		if (step.Kind == Scene::Line)
		{
			Renderer3D& renderer = Application::Get().GetRenderer3D();
			PerspectiveCamera camera(45.0f, static_cast<float>(k_LineWidth) / static_cast<float>(k_LineHeight), 0.1f, 100.0f);
			camera.SetPosition({ 0.0f, 0.0f, 5.0f });
			camera.SetTarget({ 0.0f, 0.0f, 0.0f });
			post.Begin(settings, camera.GetProjectionMatrix());
			renderer.BeginScene(camera);
			renderer.Clear(field);
			renderer.SetAmbientLight(glm::vec3(1.0f), k_LineLuma);
			Transform3DComponent line({ 0.0f, 0.0f, 0.0f }, { 4.0f, k_LineThickness, 0.1f });
			line.SetRotationEuler({ 0.0f, 0.0f, 15.0f });
			renderer.SubmitMesh(renderer.GetBoxMesh(), line.GetTransform(), { 1.0f, 1.0f, 1.0f, 1.0f });
			renderer.EndScene();
		}
		else
		{
			post.Begin(settings);
			Renderer::Clear(field);
			if (step.Kind != Scene::Grey)
			{
				// Identity camera: quad coordinates are clip space, -1..1 across the target.
				Renderer2D& renderer2D = Application::Get().GetRenderer2D();
				renderer2D.BeginScene(glm::mat4(1.0f));
				if (step.Kind == Scene::Band)
					renderer2D.DrawQuad({ 0.0f, 1.0f - k_BandRows / static_cast<float>(k_Height) }, { 2.0f, 2.0f * k_BandRows / static_cast<float>(k_Height) }, { 50.0f, 50.0f, 50.0f, 1.0f });
				else if (step.Kind == Scene::Centre)
					renderer2D.DrawQuad({ 0.0f, 0.0f }, { 1.0f, 1.0f }, { 0.8f, 0.8f, 0.8f, 1.0f });
				else
				{
					const glm::vec2 size(2.0f * (k_PatchX1 - k_PatchX0) / k_Width, 2.0f * (k_PatchY1 - k_PatchY0) / k_Height);
					renderer2D.DrawQuad({ 0.0f, 0.0f }, size, { 0.3f, 0.3f, 0.3f, 1.0f });
				}
				renderer2D.EndScene();
			}
		}

		post.End();
		Renderer::SetRenderTarget(previous);
	}

	void AutoExposureTest::ReadPixels(Framebuffer* target, const std::function<void(const TexturePixels&)>& check)
	{
		const std::weak_ptr<int> alive = m_Alive;
		target->GetAttachment(0)->ReadPixels([this, alive, check](const TexturePixels& pixels)
		{
			if (alive.expired())
				return;
			if (!Complete(pixels))
			{
				Check(false, "A target reads back");
				return;
			}
			check(pixels);
		});
	}

	void AutoExposureTest::CheckStep(const Step& step)
	{
		PostProcessStack& post = Renderer::GetPostProcessStack();
		const std::string label = step.Name;

		if (!step.Measure)
		{
			Check(m_ScenesLastFrame == 0, std::format("{}: Statistics::AutoExposureScenes is {} with AutoExposure.Enabled false, expected 0", label, m_ScenesLastFrame));
			return;
		}

		Check(m_ScenesLastFrame == 1, std::format("{}: Statistics::AutoExposureScenes is {} for one enabled scene, expected 1", label, m_ScenesLastFrame));

		const auto state = Internal::PostProcessAccess::GetExposureState(post, KeyOf(TargetOf(step)));
		if (!state)
		{
			Check(false, std::format("{}: no exposure state was read back", label));
			return;
		}
		DE_INFO("AutoExposure {}: average {:.3f} EV, target {:.3f}, adapted {:.3f}, initialised {}", label, state->AverageEV, state->TargetEV, state->AdaptedEV, state->Initialised);
		Check(state->Initialised == 1, std::format("{}: the state is initialised", label));

		if (step.CheckState)
			step.CheckState(state->AdaptedEV);
		if (step.Kind != Scene::Grey)
			return;

		const float expectedAverage = std::log2(step.Grey);
		const float expectedTarget = std::log2(k_Key) - expectedAverage;
		if (step.Grey < 0.05f)
		{
			Check(std::abs(state->AdaptedEV - 3.0f) <= 0.01f, std::format("{}: adapted EV {:.3f} clamps at MaxExposure 3", label, state->AdaptedEV));
			return;
		}

		Check(std::abs(state->AverageEV - expectedAverage) <= 0.1f, std::format("{}: average EV {:.3f} is within 0.1 of log2(grey) {:.3f}", label, state->AverageEV, expectedAverage));
		if (!step.Odd)
		{
			Check(std::abs(state->TargetEV - expectedTarget) <= 0.15f, std::format("{}: target EV {:.3f} is within 0.15 of {:.3f}", label, state->TargetEV, expectedTarget));
			Check(std::abs(state->AdaptedEV - expectedTarget) <= 0.15f, std::format("{}: adapted EV {:.3f} is within 0.15 of {:.3f}", label, state->AdaptedEV, expectedTarget));
		}
	}

	void AutoExposureTest::Update(float deltaTime)
	{
		Advance();

		Renderer2D& renderer2D = Application::Get().GetRenderer2D();
		renderer2D.BeginScene(glm::ortho(-m_AspectRatio, m_AspectRatio, -1.0f, 1.0f, -1.0f, 1.0f));
		renderer2D.DrawQuad({ -0.55f, 0.35f }, { 1.0f, static_cast<float>(k_Height) / static_cast<float>(k_Width) }, m_Target->GetAttachment(0));
		renderer2D.DrawQuad({ 0.55f, 0.35f }, { 1.0f, static_cast<float>(k_OddHeight) / static_cast<float>(k_OddWidth) }, m_OddTarget->GetAttachment(0));
		renderer2D.DrawQuad({ 0.0f, -0.45f }, { 0.8f, 0.8f * static_cast<float>(k_LineHeight) / static_cast<float>(k_LineWidth) }, m_LineTarget->GetAttachment(0));
		renderer2D.EndScene();
	}

	void AutoExposureTest::Advance()
	{
		if (Renderer::IsFrameSkipped())
			return;

		if (m_Frame++ == 0)
		{
			Renderer::Clear(m_Target, glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));
			Renderer::Clear(m_OddTarget, glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));
			Renderer::Clear(m_LineTarget, glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));
		}
		if (m_Frame < k_StartFrame || m_Done)
			return;

		const uint32_t index = m_StepIndex;
		const uint32_t within = m_Within++;
		const Step& step = m_Steps[index];
		PostProcessStack& post = Renderer::GetPostProcessStack();
		m_ScenesLastFrame = post.GetStatistics().AutoExposureScenes;

		if (step.Run)
		{
			if (step.Run(within))
				NextStep();
			return;
		}

		Framebuffer* target = TargetOf(step);
		if (step.Kind == Scene::Line && within > 0)
			m_MsaaSamples = post.GetStatistics().MsaaSamples;
		DrawStep(target, step);

		if (within == 0 && step.CheckFirstFrame)
			ReadPixels(target, step.CheckFirstFrame);

		if (!m_FirstSeen && step.Measure)
		{
			if (const auto state = Internal::PostProcessAccess::GetExposureState(post, KeyOf(target)))
			{
				m_FirstSeen = true;
				Check(state->Initialised == 1 && std::abs(state->AdaptedEV - state->TargetEV) <= 0.01f,
					std::format("First use snaps: the first read-back adapted EV {:.3f} equals the target EV {:.3f}", state->AdaptedEV, state->TargetEV));
			}
		}

		if (index == 2 && within == k_StepFrames - 1)
		{
			bool found = false;
			for (const GpuTimerStats& timer : Renderer::GetGpuTimers())
				found = found || (timer.Name && std::string_view(timer.Name) == "AutoExposure");
			Check(found, "The \"AutoExposure\" GPU timer is listed while the measurement runs");
		}

		if (within == k_StepFrames - 2 && step.CheckPixels)
			ReadPixels(target, step.CheckPixels);

		if (within == k_StepFrames - 1)
		{
			CheckStep(step);
			NextStep();
		}
	}

	void AutoExposureTest::NextStep()
	{
		m_Within = 0;
		if (++m_StepIndex == m_Steps.size())
			m_Done = true;
	}

	void AutoExposureTest::Cleanup()
	{
		Internal::PostProcessAccess::SetExposureReadback(Renderer::GetPostProcessStack(), false);
		m_Alive.reset();
		DestroyAndDelete(m_Target);
		DestroyAndDelete(m_OddTarget);
		DestroyAndDelete(m_LineTarget);
		DestroyAndDelete(m_TargetB);
		DestroyAndDelete(m_SharedTarget);
		DestroyAndDelete(m_ResizeTarget);
		DestroyAndDelete(m_GapTarget);
		DestroyAndDelete(m_TimeTarget);
		m_BrightCamera = {};
		m_DarkCamera = {};
		delete m_BrightScene;
		m_BrightScene = nullptr;
		delete m_DarkScene;
		m_DarkScene = nullptr;
		m_Steps.clear();
		m_OffBefore.clear();
		m_LineAutoPixels.clear();
		m_Checks.clear();
	}

	void AutoExposureTest::Resize(uint32_t width, uint32_t height)
	{
		m_AspectRatio = static_cast<float>(width) / static_cast<float>(height);
	}

	void AutoExposureTest::ImGuiRender()
	{
		const auto state = m_Target ? Internal::PostProcessAccess::GetExposureState(Renderer::GetPostProcessStack(), KeyOf(m_Target)) : std::nullopt;
		if (state)
			ImGui::Text("Average %.2f EV, target %.2f EV, adapted %.2f EV", static_cast<double>(state->AverageEV), static_cast<double>(state->TargetEV), static_cast<double>(state->AdaptedEV));
		else
			ImGui::TextUnformatted("No exposure state read back yet");
		ImGui::TextWrapped("Top left: the 256 x 144 target (greys, the luma-50 band, the bright centre, the bloom patch), top right: the 255 x 143 one, bottom: the MSAA line. Auto-exposed greys show as 0.46.");

		GraphicsTest::ImGuiRender();

		ImGui::Separator();
		for (const CheckResult& check : m_Checks)
		{
			const ImVec4 color = check.Passed ? ImVec4(0.4f, 0.9f, 0.4f, 1.0f) : ImVec4(1.0f, 0.4f, 0.4f, 1.0f);
			ImGui::TextColored(color, "%s %s", check.Passed ? "[PASS]" : "[FAIL]", check.Name.c_str());
		}
	}

}
