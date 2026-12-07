#include "ControlPanel.h"

#include "DustlightLayer.h"
#include "GradePresets.h"

#include <imgui.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>

namespace
{
	using namespace Dingo;

	struct GridPreset
	{
		const char* Label;
		glm::uvec3 Size;
	};

	constexpr GridPreset k_Grids[] = {
		{ "Low 96x54x32", { 96, 54, 32 } },
		{ "Medium 160x90x64", { 160, 90, 64 } },
		{ "High 192x108x96", { 192, 108, 96 } },
	};

	void TimerRow(const char* name)
	{
		for (const GpuTimerStats& timer : Renderer::GetGpuTimers())
		{
			if (timer.Name && std::strcmp(timer.Name, name) == 0)
			{
				ImGui::Text("%-14s %.3f ms", name, timer.MeanMs);
				return;
			}
		}
		ImGui::Text("%-14s n/a", name);
	}

	constexpr HdrOutputMode k_HdrModes[] = { HdrOutputMode::Off, HdrOutputMode::Auto, HdrOutputMode::HDR10, HdrOutputMode::ScRGB };

	bool NitsSlider(const char* label, float& nits, float min, float max)
	{
		float shown = nits > 0.0f ? std::clamp(nits, min, max) : min - 1.0f;
		if (!ImGui::SliderFloat(label, &shown, min - 1.0f, max, shown < min ? "display" : "%.0f nits"))
			return false;
		nits = shown < min ? 0.0f : shown;
		return true;
	}

	const char* NitsText(float nits, char (&buffer)[32])
	{
		if (nits <= 0.0f)
			return "unknown";
		std::snprintf(buffer, sizeof(buffer), "%.0f nits", nits);
		return buffer;
	}

	void HdrOutputControls()
	{
		ImGui::SeparatorText("HDR output");
		Window& window = Application::Get().GetWindow();
		HdrOutputSettings settings = window.GetHdrOutput();
		bool changed = false;
		if (ImGui::BeginCombo("HDR mode", ToString(settings.Mode)))
		{
			for (HdrOutputMode mode : k_HdrModes)
			{
				if (ImGui::Selectable(ToString(mode), mode == settings.Mode))
				{
					settings.Mode = mode;
					changed = true;
				}
			}
			ImGui::EndCombo();
		}
		changed |= NitsSlider("Paper white", settings.PaperWhiteNits, 80.0f, 500.0f);
		changed |= NitsSlider("Peak", settings.PeakNits, 400.0f, 4000.0f);
		if (changed)
			window.SetHdrOutput(settings);

		const HdrOutputStatus status = Renderer::GetHdrOutputStatus();
		char peak[32];
		char white[32];
		if (status.Active == HdrOutputMode::Off)
			ImGui::Text("Active: Off (SDR)");
		else
			ImGui::Text("Active: %s, white %.0f, peak %.0f nits", ToString(status.Active), status.PaperWhiteNits, status.PeakNits);
		ImGui::Text("Display: %s, peak %s, SDR white %s", status.DisplayHdr ? "HDR" : "SDR", NitsText(status.DisplayPeakNits, peak), NitsText(status.DisplaySdrWhiteNits, white));
		TimerRow("HDR output");
	}

	struct AntiAliasingPreset
	{
		const char* Label;
		AntiAliasingMode Mode;
		FxaaQuality Fxaa;
		uint32_t Samples;
	};

	constexpr AntiAliasingPreset k_AntiAliasing[] = {
		{ "Off", AntiAliasingMode::None, FxaaQuality::Medium, 4 },
		{ "FXAA Low", AntiAliasingMode::FXAA, FxaaQuality::Low, 4 },
		{ "FXAA Medium", AntiAliasingMode::FXAA, FxaaQuality::Medium, 4 },
		{ "FXAA High", AntiAliasingMode::FXAA, FxaaQuality::High, 4 },
		{ "MSAA 2x", AntiAliasingMode::MSAA, FxaaQuality::Medium, 2 },
		{ "MSAA 4x", AntiAliasingMode::MSAA, FxaaQuality::Medium, 4 },
		{ "MSAA 8x", AntiAliasingMode::MSAA, FxaaQuality::Medium, 8 },
	};

	bool Matches(const AntiAliasingPreset& preset, const AntiAliasingSettings& settings)
	{
		if (preset.Mode != settings.Mode)
			return false;
		if (preset.Mode == AntiAliasingMode::FXAA)
			return preset.Fxaa == settings.Fxaa;
		if (preset.Mode == AntiAliasingMode::MSAA)
			return preset.Samples == settings.MsaaSamples;
		return true;
	}

	void AntiAliasingCombo(AntiAliasingSettings& settings)
	{
		const char* current = "Custom";
		for (const AntiAliasingPreset& preset : k_AntiAliasing)
			if (Matches(preset, settings))
				current = preset.Label;

		if (ImGui::BeginCombo("Anti-aliasing", current))
		{
			for (const AntiAliasingPreset& preset : k_AntiAliasing)
			{
				if (ImGui::Selectable(preset.Label, Matches(preset, settings)))
				{
					settings.Mode = preset.Mode;
					settings.Fxaa = preset.Fxaa;
					settings.MsaaSamples = preset.Samples;
				}
			}
			ImGui::EndCombo();
		}

		if (settings.Mode != AntiAliasingMode::MSAA)
			return;
		const PostProcessStack::Statistics& stats = Renderer::GetPostProcessStack().GetStatistics();
		if (stats.AntiAliasing != AntiAliasingMode::MSAA)
			ImGui::TextDisabled("MSAA not supported here: off");
		else if (stats.MsaaSamples != settings.MsaaSamples)
			ImGui::TextDisabled("Using %ux (device fallback)", stats.MsaaSamples);
		else
			ImGui::TextDisabled("Using %ux", stats.MsaaSamples);
	}

	void ShadowControls(DustlightLayer& layer, Renderer3D& renderer)
	{
		ImGui::SeparatorText("Shadows");
		Renderer3DShadowSettings settings = renderer.GetShadowSettings();
		bool changed = false;

		int filter = static_cast<int>(settings.Filter);
		const char* filters[] = { "PCF", "PCSS", "Hard" };
		if (ImGui::Combo("Filter", &filter, filters, 3))
		{
			settings.Filter = static_cast<ShadowFilter>(filter);
			changed = true;
		}

		if (settings.Filter == ShadowFilter::PCSS)
		{
			int quality = static_cast<int>(settings.SoftQuality);
			const char* qualities[] = { "Low", "Medium", "High" };
			if (ImGui::Combo("Soft quality", &quality, qualities, 3))
			{
				settings.SoftQuality = static_cast<ShadowSoftQuality>(quality);
				changed = true;
			}
			changed |= ImGui::SliderFloat("Max penumbra", &settings.MaxPenumbraRadius, 0.05f, 2.0f, "%.2f m");
			changed |= ImGui::Checkbox("Second depth layer", &settings.SecondDepthLayer);
			changed |= ImGui::Checkbox("Tint by penumbra", &settings.DebugPenumbra);
		}
		if (changed)
			renderer.SetShadowSettings(settings);

		Entity sun = layer.GetSunEntity();
		if (sun.IsValid())
			ImGui::SliderFloat("Sun angle", &sun.GetComponent<DirectionalLightComponent>().SourceAngle, 0.0f, 10.0f, "%.1f deg");

		Entity spot = layer.GetLantern().GetSpot();
		if (spot.IsValid())
			ImGui::SliderFloat("Lantern radius", &spot.GetComponent<SpotLightComponent>().SourceRadius, 0.0f, 0.3f, "%.2f m");
	}

	void AutoExposureControls(PostProcessComponent& component)
	{
		PostProcessSettings& post = component.Settings;
		AutoExposureSettings& eye = post.AutoExposure;
		ImGui::SeparatorText("Auto exposure");
		ImGui::Checkbox("Auto exposure", &eye.Enabled);
		ImGui::SameLine();
		if (ImGui::Button("Reset eye"))
			component.ResetAutoExposure = true;
		ImGui::SliderFloat(eye.Enabled ? "Compensation" : "Exposure", &post.Tone.Exposure, -3.0f, 3.0f, "%+.2f EV");
		ImGui::BeginDisabled(!eye.Enabled);
		ImGui::SliderFloat("To bright", &eye.AdaptToBrightSpeed, 0.1f, 10.0f, "%.1f /s", ImGuiSliderFlags_Logarithmic);
		ImGui::SliderFloat("To dark", &eye.AdaptToDarkSpeed, 0.1f, 10.0f, "%.1f /s", ImGuiSliderFlags_Logarithmic);
		ImGui::SliderFloat("Low percentile", &eye.LowPercentile, 0.0f, 0.5f, "%.2f");
		ImGui::SliderFloat("High percentile", &eye.HighPercentile, 0.5f, 1.0f, "%.2f");
		ImGui::SliderFloat("Centre weight", &eye.CentreWeight, 0.0f, 1.0f, "%.2f");
		ImGui::EndDisabled();
		TimerRow("AutoExposure");
		ImGui::TextDisabled("Adapted EV: F4, Post chain");
	}

	void GradeControls(ColourGradeSettings& grade, Texture* emberLut)
	{
		ImGui::SeparatorText("Grade");
		int current = -1;
		for (int i = 0; i < k_GradePresetCount && current < 0; ++i)
			if (MatchesGradePreset(grade, static_cast<GradePreset>(i), emberLut))
				current = i;
		if (ImGui::BeginCombo("Look", current >= 0 ? GetGradePresetName(static_cast<GradePreset>(current)) : "Custom"))
		{
			for (int i = 0; i < k_GradePresetCount; ++i)
			{
				const GradePreset preset = static_cast<GradePreset>(i);
				ImGui::BeginDisabled(preset == GradePreset::Ember && !emberLut);
				if (ImGui::Selectable(GetGradePresetName(preset), i == current))
					grade = MakeGradePreset(preset, emberLut);
				ImGui::EndDisabled();
			}
			ImGui::EndCombo();
		}
		ImGui::Checkbox("Grade", &grade.Enabled);
		ImGui::BeginDisabled(!grade.Enabled);
		ImGui::SliderFloat("Temperature", &grade.Temperature, -1.0f, 1.0f);
		ImGui::SliderFloat("Tint", &grade.Tint, -1.0f, 1.0f);
		ImGui::SliderFloat("Contrast", &grade.Contrast, 0.5f, 2.0f);
		ImGui::SliderFloat("Saturation", &grade.Saturation, 0.0f, 2.0f);
		ImGui::SliderFloat3("Lift", &grade.Lift.x, -0.5f, 0.5f);
		ImGui::SliderFloat3("Gamma", &grade.Gamma.x, 0.2f, 5.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
		ImGui::SliderFloat3("Gain", &grade.Gain.x, 0.0f, 4.0f);
		bool lut = grade.Lut != nullptr;
		ImGui::BeginDisabled(!emberLut);
		if (ImGui::Checkbox("Ember LUT", &lut))
			grade.Lut = lut ? emberLut : nullptr;
		ImGui::EndDisabled();
		ImGui::SameLine();
		ImGui::SetNextItemWidth(120.0f);
		ImGui::BeginDisabled(!grade.Lut);
		ImGui::SliderFloat("Strength", &grade.LutStrength, 0.0f, 1.0f);
		ImGui::EndDisabled();
		ImGui::EndDisabled();
		TimerRow("ToneMap");
	}

	FogVolume& VolumeOf(Entity entity)
	{
		return entity.GetComponent<FogVolumeComponent>().Settings;
	}
}

namespace Dingo
{

	void ControlPanel::Update()
	{
		if (Input::IsKeyPressed(Key::F1))
			m_Visible = !m_Visible;
	}

	void ControlPanel::DrawGlobalIllumination(DustlightLayer& layer)
	{
		ImGui::SeparatorText("Global illumination");
		Entity entity = layer.GetGIVolume();
		if (!entity.IsValid())
			return;

		GIVolumeComponent& volume = entity.GetComponent<GIVolumeComponent>();
		if (!volume.Data)
		{
			ImGui::TextDisabled("No baked volume: run with --bake-gi");
			return;
		}

		ImGui::Checkbox("GI enabled", &volume.Enabled);
		ImGui::SliderFloat("GI intensity", &volume.Intensity, 0.0f, 4.0f);

		const IrradianceVolumeData& data = volume.Data->GetData();
		if (m_InactiveForId != volume.Data->GetId() || m_InactiveForGeneration != volume.Data->GetGeneration())
		{
			m_InactiveForId = volume.Data->GetId();
			m_InactiveForGeneration = volume.Data->GetGeneration();
			m_StaleState = -1;
			m_InactiveProbes = 0;
			for (size_t i = 3; i < data.ProbeState.size(); i += 4)
				m_InactiveProbes += (data.ProbeState[i] & 0x8000u) ? 1u : 0u;
		}
		ImGui::Text("Probes %u (%u inactive), %zu channels", data.GetProbeCount(), m_InactiveProbes, data.Channels.size());

		if (ImGui::Button("Check staleness"))
			m_StaleState = layer.IsGlobalIlluminationStale() ? 1 : 0;
		ImGui::SameLine();
		ImGui::TextUnformatted(m_StaleState < 0 ? "not checked" : (m_StaleState ? "stale: re-bake with --bake-gi" : "fresh"));
		ImGui::TextDisabled("GI only view: F4 > Renderer3D global illumination");
	}

	void ControlPanel::Draw(DustlightLayer& layer)
	{
		if (!m_Visible)
			return;

		Renderer3D& renderer = Application::Get().GetRenderer3D();
		ImGui::SetNextWindowPos({ 12.0f, 12.0f }, ImGuiCond_FirstUseEver);
		ImGui::SetNextWindowSize({ 360.0f, 0.0f }, ImGuiCond_FirstUseEver);
		if (!ImGui::Begin("Dustlight (F1 hides)"))
		{
			ImGui::End();
			return;
		}

		float time = layer.GetSunTime();
		if (ImGui::SliderFloat("Time of day", &time, 0.0f, 24.0f, "%.1f h"))
			layer.SetSunTime(time);

		int environment = layer.GetEnvironmentIndex();
		if (ImGui::BeginCombo("Environment", layer.GetEnvironmentName(environment)))
		{
			for (int i = 0; i < layer.GetEnvironmentCount(); ++i)
			{
				if (ImGui::Selectable(layer.GetEnvironmentName(i), i == environment))
					layer.SetEnvironment(i);
			}
			ImGui::EndCombo();
		}

		if (Environments::IsProceduralPreset(environment))
		{
			ProceduralSky& sky = layer.GetEnvironments().GetProceduralSettings();
			bool changed = ImGui::SliderFloat("Turbidity", &sky.Turbidity, 0.0f, 10.0f);
			changed |= ImGui::SliderFloat("Sun disc intensity", &sky.SunDiscIntensity, 0.0f, 100.0f);
			changed |= ImGui::SliderFloat("Sun disc radius", &sky.SunDiscRadius, 0.0f, 3.0f, "%.2f deg");
			if (changed)
				layer.GetEnvironments().ApplyProcedural();
		}

		Entity camera = layer.GetCameraEntity();
		if (camera.IsValid() && camera.HasComponent<PostProcessComponent>())
		{
			PostProcessComponent& component = camera.GetComponent<PostProcessComponent>();
			PostProcessSettings& post = component.Settings;
			ImGui::SliderFloat("Bloom intensity", &post.Bloom.Intensity, 0.0f, 1.0f);
			ImGui::SliderFloat("Bloom threshold", &post.Bloom.Threshold, 0.5f, 4.0f);
			AntiAliasingCombo(post.AntiAliasing);
			ImGui::Checkbox("Dither", &post.Dither.Enabled);
			ImGui::SliderFloat("Dither strength", &post.Dither.Strength, 0.0f, 2.0f);
			AutoExposureControls(component);
			GradeControls(post.Grade, layer.GetEmberLut());
		}

		ShadowControls(layer, renderer);
		HdrOutputControls();

		ImGui::SeparatorText("Volumetrics");
		bool volumetrics = renderer.IsVolumetricsEnabled();
		if (ImGui::Checkbox("Volumetric fog", &volumetrics))
			renderer.SetVolumetricsEnabled(volumetrics);

		int gridPreset = -1;
		for (int i = 0; i < 3; ++i)
			if (k_Grids[i].Size == renderer.GetVolumetricGrid())
				gridPreset = i;
		if (ImGui::BeginCombo("Grid size", gridPreset >= 0 ? k_Grids[gridPreset].Label : "Custom"))
		{
			for (int i = 0; i < 3; ++i)
			{
				if (ImGui::Selectable(k_Grids[i].Label, i == gridPreset))
					renderer.SetVolumetricGrid(k_Grids[i].Size);
			}
			ImGui::EndCombo();
		}

		FogComponent& fog = layer.GetCameraEntity().GetComponent<FogComponent>();
		if (fog.Volumetric)
			ImGui::Checkbox("Temporal", &fog.Volumetric->Temporal);

		int view = static_cast<int>(renderer.GetVolumetricDebugView());
		const char* views[] = { "None", "Shadow samples" };
		if (ImGui::Combo("Debug view", &view, views, 2))
			renderer.SetVolumetricDebugView(static_cast<VolumetricDebugView>(view));

		bool raymarch = layer.IsRaymarchEnabled();
		if (ImGui::Checkbox("Raymarch volume", &raymarch))
			layer.SetRaymarchEnabled(raymarch);
		ImGui::SameLine();
		const char* resolutions[] = { "Half", "Quarter" };
		ImGui::SetNextItemWidth(90.0f);
		m_RaymarchResolution = renderer.GetVolumeRaymarchResolution() == RaymarchResolution::Half ? 0 : 1;
		if (ImGui::Combo("##raymarchres", &m_RaymarchResolution, resolutions, 2))
			renderer.SetVolumeRaymarchResolution(m_RaymarchResolution == 0 ? RaymarchResolution::Half : RaymarchResolution::Quarter);

		ImGui::SeparatorText("Scene");
		m_RoomEnabled = layer.GetRoomVolume().GetComponent<FogVolumeComponent>().Enabled;
		if (ImGui::Checkbox("Room volume", &m_RoomEnabled))
			layer.GetRoomVolume().GetComponent<FogVolumeComponent>().Enabled = m_RoomEnabled;
		m_RoomDensity = VolumeOf(layer.GetRoomVolume()).Density;
		if (ImGui::SliderFloat("Room density", &m_RoomDensity, 0.0f, 0.4f))
			VolumeOf(layer.GetRoomVolume()).Density = m_RoomDensity;

		m_SphereEnabled = layer.GetSphereVolume().GetComponent<FogVolumeComponent>().Enabled;
		if (ImGui::Checkbox("Sphere volume", &m_SphereEnabled))
			layer.GetSphereVolume().GetComponent<FogVolumeComponent>().Enabled = m_SphereEnabled;
		m_SphereDensity = VolumeOf(layer.GetSphereVolume()).Density;
		if (ImGui::SliderFloat("Sphere density", &m_SphereDensity, 0.0f, 1.5f))
			VolumeOf(layer.GetSphereVolume()).Density = m_SphereDensity;

		bool lantern = layer.IsLanternEnabled();
		if (ImGui::Checkbox("Lantern", &lantern))
			layer.SetLanternEnabled(lantern);
		ImGui::SameLine();
		bool dust = layer.IsDustEnabled();
		if (ImGui::Checkbox("Dust motes", &dust))
			layer.SetDustEnabled(dust);

		ImGui::Text("Camera preset:");
		for (int i = 1; i <= FlyCamera::k_PresetCount; ++i)
		{
			ImGui::SameLine();
			const std::string label = std::to_string(i);
			if (ImGui::Button(label.c_str()))
				layer.GetFlyCamera().JumpToPreset(i);
		}

		DrawGlobalIllumination(layer);

		ImGui::SeparatorText("GPU");
		TimerRow("Shadows");
		TimerRow("Renderer3D");
		TimerRow("Volumetrics");
		TimerRow("VolumeRaymarch");
		TimerRow("Environment");

		const Renderer3D::Statistics& stats = renderer.GetStatistics();
		ImGui::TextWrapped("Fog volumes %u (raymarch %u), PBR draws %u, env bakes %u", stats.FogVolumes, stats.RaymarchVolumes, stats.PbrDraws, stats.EnvironmentBakes);
		ImGui::End();
	}

}
