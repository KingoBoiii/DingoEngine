#include "AutoExposureTest.h"

#include "DingoEngine/Graphics/PostProcessAccess.h"

#include <glm/gtc/matrix_transform.hpp>
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <functional>
#include <string_view>

namespace Dingo
{

	namespace
	{
		constexpr uint32_t k_Width = 256;
		constexpr uint32_t k_Height = 144;
		constexpr uint32_t k_OddWidth = 255;
		constexpr uint32_t k_OddHeight = 143;
		constexpr uint32_t k_StartFrame = 3;
		constexpr uint32_t k_StepFrames = 24;
		constexpr float k_Key = 0.46f;

		Framebuffer* MakeTarget(const char* name, uint32_t width, uint32_t height)
		{
			return Framebuffer::Create(FramebufferParams()
				.SetDebugName(name)
				.SetWidth(static_cast<int32_t>(width))
				.SetHeight(static_cast<int32_t>(height))
				.AddAttachment({ TextureFormat::RGBA8_UNORM }));
		}
	}

	void AutoExposureTest::Initialize()
	{
		m_Checks.clear();
		m_Alive = std::make_shared<int>(0);
		m_Frame = 0;
		m_Done = false;
		m_FirstSeen = false;
		m_HaveMeasured = false;
		m_HavePlain = false;

		m_Target = MakeTarget("AutoExposureTarget", k_Width, k_Height);
		m_OddTarget = MakeTarget("AutoExposureOddTarget", k_OddWidth, k_OddHeight);

		m_Steps = {
			{ 0.1f, true, false, false },
			{ 0.46f, true, false, true },
			{ 0.9f, true, false, false },
			{ 0.02f, true, false, false },
			{ 0.46f, false, false, true },
			{ 0.46f, true, true, false },
		};

		Internal::PostProcessAccess::SetExposureReadback(Renderer::GetPostProcessStack(), true);
		Internal::PostProcessAccess::ResetExposure(Renderer::GetPostProcessStack());
	}

	void AutoExposureTest::DrawGrey(Framebuffer* target, float grey, bool measure, float speed)
	{
		PostProcessStack& post = Renderer::GetPostProcessStack();
		PostProcessSettings settings;
		settings.Enabled = true;
		settings.Tone.Operator = ToneMapOperator::None;
		settings.Tone.Exposure = 0.0f;
		settings.AutoExposure.Enabled = measure;
		settings.AutoExposure.AdaptToBrightSpeed = speed;
		settings.AutoExposure.AdaptToDarkSpeed = speed;

		Framebuffer* previous = Renderer::GetRenderTarget();
		Renderer::SetRenderTarget(target);
		post.Begin(settings);
		Renderer::Clear(glm::vec4(grey, grey, grey, 1.0f));
		post.End();
		Renderer::SetRenderTarget(previous);
	}

	void AutoExposureTest::ReadPixels(Framebuffer* target, bool measured)
	{
		const std::weak_ptr<int> alive = m_Alive;
		target->GetAttachment(0)->ReadPixels([this, alive, measured](const TexturePixels& pixels)
		{
			if (alive.expired())
				return;
			(measured ? m_MeasuredPixels : m_PlainPixels) = pixels.Data;
			(measured ? m_HaveMeasured : m_HavePlain) = true;
			if (m_HaveMeasured && m_HavePlain)
				Check(!m_MeasuredPixels.empty() && m_MeasuredPixels == m_PlainPixels,
					std::format("No consumer yet: the target's {} bytes are identical with the exposure measured and with it off", m_MeasuredPixels.size()));
		});
	}

	void AutoExposureTest::CheckStep(const Step& step, uint32_t index)
	{
		PostProcessStack& post = Renderer::GetPostProcessStack();
		const std::string label = std::format("step {} (grey {}{}{})", index, step.Grey, step.Odd ? ", 255x143" : "", step.Measure ? "" : ", off");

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

		const float expectedAverage = std::log2(step.Grey);
		const float expectedTarget = std::log2(k_Key) - expectedAverage;
		DE_INFO("AutoExposure {}: average {:.3f} EV (expect {:.3f}), target {:.3f} (expect {:.3f}), adapted {:.3f}, initialised {}", label, state->AverageEV, expectedAverage, state->TargetEV, expectedTarget, state->AdaptedEV, state->Initialised);

		if (step.Grey < 0.05f)
		{
			Check(state->Initialised == 1 && std::abs(state->AdaptedEV - 3.0f) <= 0.01f,
				std::format("{}: adapted EV {:.3f} clamps at MaxExposure 3", label, state->AdaptedEV));
			return;
		}

		Check(state->Initialised == 1, std::format("{}: the state is initialised", label));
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
		renderer2D.DrawQuad({ -0.5f, 0.0f }, { 0.9f, 0.9f * static_cast<float>(k_Height) / static_cast<float>(k_Width) * 1.0f }, m_Target->GetAttachment(0));
		renderer2D.DrawQuad({ 0.5f, 0.0f }, { 0.9f, 0.9f * static_cast<float>(k_OddHeight) / static_cast<float>(k_OddWidth) }, m_OddTarget->GetAttachment(0));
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
		}
		if (m_Frame < k_StartFrame)
			return;

		const uint32_t sinceStart = m_Frame - k_StartFrame;
		const uint32_t index = (std::min)(sinceStart / k_StepFrames, static_cast<uint32_t>(m_Steps.size()) - 1);
		const uint32_t within = m_Done ? 0 : sinceStart % k_StepFrames;
		const Step& step = m_Steps[index];
		Framebuffer* target = step.Odd ? m_OddTarget : m_Target;

		PostProcessStack& post = Renderer::GetPostProcessStack();
		m_ScenesLastFrame = post.GetStatistics().AutoExposureScenes;
		// Step 0 adapts at 0.01/s: only the first-use snap can bring its exposure to the target within the step.
		DrawGrey(target, step.Grey, step.Measure, index == 0 ? 0.01f : 1000.0f);

		if (m_Done)
			return;

		if (!m_FirstSeen && index == 0)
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

		if (within == k_StepFrames - 2 && step.Pixels)
			ReadPixels(target, step.Measure);

		if (within == k_StepFrames - 1)
		{
			CheckStep(step, index);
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
		m_MeasuredPixels.clear();
		m_PlainPixels.clear();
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
		ImGui::TextWrapped("Left: the 256 x 144 grey target, right: the 255 x 143 one. The measurement has no consumer yet, so the greys are unchanged.");

		GraphicsTest::ImGuiRender();

		ImGui::Separator();
		for (const CheckResult& check : m_Checks)
		{
			const ImVec4 color = check.Passed ? ImVec4(0.4f, 0.9f, 0.4f, 1.0f) : ImVec4(1.0f, 0.4f, 0.4f, 1.0f);
			ImGui::TextColored(color, "%s %s", check.Passed ? "[PASS]" : "[FAIL]", check.Name.c_str());
		}
	}

}
