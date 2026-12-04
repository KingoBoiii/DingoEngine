#include "AutoExposureTest.h"

#include "DingoEngine/Graphics/PostProcessAccess.h"

#include <glm/gtc/matrix_transform.hpp>
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <string_view>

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

		m_Target = MakeTarget("AutoExposureTarget", k_Width, k_Height);
		m_OddTarget = MakeTarget("AutoExposureOddTarget", k_OddWidth, k_OddHeight);
		m_LineTarget = MakeTarget("AutoExposureLineTarget", k_LineWidth, k_LineHeight);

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

		Internal::PostProcessAccess::SetExposureReadback(Renderer::GetPostProcessStack(), true);
		Internal::PostProcessAccess::ResetExposure(Renderer::GetPostProcessStack());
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
		settings.AutoExposure.AdaptToBrightSpeed = step.Speed;
		settings.AutoExposure.AdaptToDarkSpeed = step.Speed;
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

		const auto state = Internal::PostProcessAccess::GetExposureState(post, 0);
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
		if (m_Frame < k_StartFrame)
			return;

		const uint32_t sinceStart = m_Frame - k_StartFrame;
		const uint32_t index = (std::min)(sinceStart / k_StepFrames, static_cast<uint32_t>(m_Steps.size()) - 1);
		const uint32_t within = m_Done ? k_StepFrames : sinceStart % k_StepFrames;
		const Step& step = m_Steps[index];
		Framebuffer* target = TargetOf(step);

		PostProcessStack& post = Renderer::GetPostProcessStack();
		m_ScenesLastFrame = post.GetStatistics().AutoExposureScenes;
		if (step.Kind == Scene::Line && within > 0)
			m_MsaaSamples = post.GetStatistics().MsaaSamples;
		DrawStep(target, step);

		if (m_Done)
			return;

		if (within == 0 && step.CheckFirstFrame)
			ReadPixels(target, step.CheckFirstFrame);

		if (!m_FirstSeen && step.Measure)
		{
			if (const auto state = Internal::PostProcessAccess::GetExposureState(post, 0))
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
			if (index + 1 == m_Steps.size())
				m_Done = true;
		}
	}

	void AutoExposureTest::Cleanup()
	{
		Internal::PostProcessAccess::SetExposureReadback(Renderer::GetPostProcessStack(), false);
		m_Alive.reset();
		DestroyAndDelete(m_Target);
		DestroyAndDelete(m_OddTarget);
		DestroyAndDelete(m_LineTarget);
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
		const auto state = Internal::PostProcessAccess::GetExposureState(Renderer::GetPostProcessStack(), 0);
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
