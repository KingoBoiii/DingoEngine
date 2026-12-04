#include "Checks.h"

#include "DustlightLayer.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <cstring>
#include <format>

namespace
{
	using namespace Dingo;

	constexpr int k_SettleFrames = 8;
	constexpr int k_ReadyTimeoutFrames = 1800;
	constexpr int k_CaptureWidth = 960;
	constexpr int k_CaptureHeight = 540;
	constexpr glm::vec3 k_FloorPoint = { 0.0f, 0.0f, 5.5f };
	constexpr float k_GIHours = 12.5f;
	constexpr int k_PathSteps = 9;
	constexpr float k_PathStart = 8.25f;
	constexpr float k_PathEnd = 16.75f;
	constexpr glm::uvec3 k_Grids[] = { { 96, 54, 32 }, { 160, 90, 64 }, { 192, 108, 96 } };

	const Renderer3D::Statistics& Stats()
	{
		return Application::Get().GetRenderer3D().GetStatistics();
	}

	Renderer3D& Gfx()
	{
		return Application::Get().GetRenderer3D();
	}

	bool Near(float a, float b, float tolerance = 1e-3f)
	{
		return std::abs(a - b) <= tolerance;
	}

	float Luma(const glm::vec3& color)
	{
		return 0.2126f * color.r + 0.7152f * color.g + 0.0722f * color.b;
	}

	float LumaAt(const TexturePixels& pixels, const glm::mat4& viewProjection, const glm::vec3& point)
	{
		if (pixels.Data.empty())
			return -1.0f;
		const glm::vec4 clip = viewProjection * glm::vec4(point, 1.0f);
		const glm::vec2 ndc = glm::vec2(clip) / clip.w;
		const int cx = static_cast<int>(std::round((ndc.x * 0.5f + 0.5f) * static_cast<float>(pixels.Width) - 0.5f));
		const int cy = static_cast<int>(std::round((1.0f - (ndc.y * 0.5f + 0.5f)) * static_cast<float>(pixels.Height) - 0.5f));
		const int maxX = static_cast<int>(pixels.Width) - 1;
		const int maxY = static_cast<int>(pixels.Height) - 1;
		float sum = 0.0f;
		for (int dy = -1; dy <= 1; ++dy)
			for (int dx = -1; dx <= 1; ++dx)
				sum += Luma(glm::vec3(pixels.GetPixel(static_cast<uint32_t>(std::clamp(cx + dx, 0, maxX)), static_cast<uint32_t>(std::clamp(cy + dy, 0, maxY)))));
		return sum / 9.0f;
	}

	std::string Label(float hours)
	{
		return "time " + std::to_string(static_cast<int>(hours * 10.0f) / 10) + "." + std::to_string(static_cast<int>(hours * 10.0f) % 10);
	}
}

namespace Dingo
{

	void Checks::Check(bool passed, const std::string& name)
	{
		if (passed)
		{
			++m_Passed;
			DE_INFO("[PASS] {}", name);
		}
		else
		{
			++m_Failed;
			DE_ERROR("[FAIL] {}", name);
		}
	}

	void Checks::LogCost() const
	{
		const auto mean = [](const char* name) -> std::string
		{
			for (const GpuTimerStats& timer : Renderer::GetGpuTimers())
			{
				if (timer.Name && std::strcmp(timer.Name, name) == 0)
					return std::to_string(timer.MeanMs) + " ms";
			}
			return "n/a";
		};
		DE_INFO("Dustlight cost: Volumetrics {}, VolumeRaymarch {}, Environment {}", mean("Volumetrics"), mean("VolumeRaymarch"), mean("Environment"));
	}

	void Checks::Finish()
	{
		LogCost();
		DE_INFO("DUSTLIGHT CHECK: {} passed, {} failed", m_Passed, m_Failed);
		m_Done = true;
		Application::Get().Close();
	}

	void Checks::CheckSunCurve()
	{
		const SunState dawn = SunCycle::Evaluate(SunCycle::k_DawnHours);
		const SunState noon = SunCycle::Evaluate(12.5f);
		const SunState dusk = SunCycle::Evaluate(SunCycle::k_DuskHours);
		Check(Near(dawn.ElevationDegrees, SunCycle::k_MinElevation), "sun curve: dawn at the minimum elevation");
		Check(Near(noon.ElevationDegrees, SunCycle::k_MaxElevation), "sun curve: noon at the maximum elevation");
		Check(Near(dawn.AzimuthDegrees, -SunCycle::k_AzimuthSpan) && Near(dusk.AzimuthDegrees, SunCycle::k_AzimuthSpan), "sun curve: azimuth sweeps the span");
		Check(dawn.Color.b < noon.Color.b && dawn.Intensity < noon.Intensity, "sun curve: a low sun is warmer and dimmer");
		Check(SunCycle::Evaluate(0.0f).Intensity == 0.0f && SunCycle::Evaluate(24.0f).Intensity == 0.0f && dusk.Intensity == 0.0f, "sun curve: the sun is off at dusk and at night");
	}

	void Checks::Release()
	{
		m_Alive.reset();
		delete m_Capture;
		m_Capture = nullptr;
	}

	void Checks::AddLumaStage(DustlightLayer& layer, std::function<void()> enter, std::function<void()> inspect, std::function<void(float)> onLuma)
	{
		m_Stages.push_back({ std::move(enter), [this, &layer, inspect = std::move(inspect), onLuma = std::move(onLuma)]
		{
			if (inspect)
				inspect();
			m_CaptureViewProjection = layer.GetScene()->GetCameraViewProjection(layer.GetCameraEntity(), static_cast<float>(k_CaptureWidth) / static_cast<float>(k_CaptureHeight));
			const std::weak_ptr<int> alive = m_Alive;
			m_Capture->GetAttachment(0)->ReadPixels([this, alive, onLuma](const TexturePixels& pixels)
			{
				if (!alive.expired())
					onLuma(LumaAt(pixels, m_CaptureViewProjection, k_FloorPoint));
			});
		} });
	}

	void Checks::BuildGlobalIlluminationStages(DustlightLayer& layer)
	{
		struct Measured
		{
			float On = -1.0f;
			float Off = -1.0f;
			float OnNoSun = -1.0f;
			float OffNoSun = -1.0f;
			std::vector<float> Path;
			float Bounce = 0.0f;
		};
		auto measured = std::make_shared<Measured>();

		const auto volume = [&layer]() -> GIVolumeComponent& { return layer.GetGIVolume().GetComponent<GIVolumeComponent>(); };
		const auto probes = [volume]() -> uint32_t { return volume().Data ? volume().Data->GetData().GetProbeCount() : 0u; };
		const auto sunIntensity = [&layer](float scale)
		{
			layer.GetSunEntity().GetComponent<DirectionalLightComponent>().Intensity = SunCycle::Evaluate(k_GIHours).Intensity * scale;
		};

		AddLumaStage(layer, [this, &layer, volume]
		{
			if (!m_Capture)
			{
				m_Capture = Framebuffer::Create(FramebufferParams()
					.SetDebugName("DustlightCheck")
					.SetWidth(k_CaptureWidth)
					.SetHeight(k_CaptureHeight)
					.SetEnableDepth(true)
					.AddAttachment({ TextureFormat::RGBA8_UNORM }));
			}
			layer.SetCaptureTarget(m_Capture);
			layer.GetFlyCamera().SetView(k_FloorPoint + glm::vec3(0.0f, 3.8f, 0.0f), 0.0f, -89.0f);
			layer.SetEnvironment(0);
			layer.SetSunTime(k_GIHours);
			layer.SetLanternEnabled(false);
			layer.SetDustEnabled(false);
			layer.SetRaymarchEnabled(false);
			Gfx().SetVolumetricsEnabled(false);
			volume().Enabled = true;
		}, [this, probes]
		{
			Check(probes() > 0, "global illumination: the hall's baked volume is loaded");
			Check(Stats().GIVolumes == 1 && Stats().GIProbes == probes(), "global illumination on: the scene lights with the hall volume's probes");
		}, [measured](float luma) { measured->On = luma; });

		AddLumaStage(layer, [volume] { volume().Enabled = false; }, [this]
		{
			Check(Stats().GIVolumes == 0 && Stats().GIProbes == 0, "global illumination off: no volume is submitted");
		}, [measured](float luma) { measured->Off = luma; });

		AddLumaStage(layer, [sunIntensity] { sunIntensity(0.0f); }, {}, [measured](float luma) { measured->OffNoSun = luma; });
		AddLumaStage(layer, [volume] { volume().Enabled = true; }, {}, [measured](float luma) { measured->OnNoSun = luma; });

		m_Stages.push_back({ [&layer] { layer.SetSunTime(k_GIHours); }, [this, &layer, measured]
		{
			const float on = measured->On;
			const float off = measured->Off;
			const float onNoSun = measured->OnNoSun;
			const float offNoSun = measured->OffNoSun;
			DE_INFO("Dustlight GI: shadowed floor luma at {} h: GI on {:.4f}, GI off {:.4f}, GI on without the sun {:.4f}, GI off without the sun {:.4f}", k_GIHours, on, off, onNoSun, offNoSun);
			measured->Bounce = on - onNoSun;
			Check(on >= 0.0f && off >= 0.0f && onNoSun >= 0.0f && offNoSun >= 0.0f, "global illumination: the floor point was read back");
			Check(std::abs(off - offNoSun) < 0.005f, "global illumination: the floor point gets no direct sun");
			Check(on - onNoSun > 0.1f, "global illumination: the sun bounces onto the shadowed floor");
			Check(std::abs(on - off) > 0.1f, "global illumination: the baked volume changes the closed hall's light");
			DE_INFO("Dustlight GI: the baked hall volume is {}", layer.IsGlobalIlluminationStale() ? "stale" : "fresh");
		} });

		for (int i = 0; i < k_PathSteps; ++i)
		{
			const float hours = k_PathStart + (k_PathEnd - k_PathStart) * static_cast<float>(i) / static_cast<float>(k_PathSteps - 1);
			AddLumaStage(layer, [&layer, hours] { layer.SetSunTime(hours); }, {}, [measured](float luma) { measured->Path.push_back(luma); });
		}

		m_Stages.push_back({ [] {}, [this, measured]
		{
			const std::vector<float>& path = measured->Path;
			const float baseline = measured->OnNoSun;
			std::string values;
			float low = path.empty() ? 0.0f : path.front();
			float high = low;
			float jump = 0.0f;
			for (size_t i = 0; i < path.size(); ++i)
			{
				values += std::format(" {:.4f}", path[i]);
				low = (std::min)(low, path[i]);
				high = (std::max)(high, path[i]);
				if (i > 0)
					jump = (std::max)(jump, std::abs(path[i] - path[i - 1]));
			}
			const float range = high - low;
			DE_INFO("Dustlight GI: shadowed floor luma over {} to {} h in {} steps:{}", k_PathStart, k_PathEnd, k_PathSteps, values);
			const float bounce = measured->Bounce;
			DE_INFO("Dustlight GI: bounce at {} h {:.4f}, lowest bounce on the path {:.4f}, largest step {:.4f} ({:.2f} of the noon bounce)", k_GIHours, bounce, low - baseline, jump, bounce > 0.0f ? jump / bounce : 0.0f);
			Check(path.size() == static_cast<size_t>(k_PathSteps) && low >= 0.0f, "global illumination path: every time of day was read back");
			Check(low - baseline > 0.5f * bounce, "global illumination path: times between the baked keys keep their bounce");
			Check(jump < 0.5f * bounce, "global illumination path: the floor luma changes continuously with the sun");
		} });

		m_Stages.push_back({ [&layer, volume]
		{
			layer.SetCaptureTarget(nullptr);
			layer.GetFlyCamera().JumpToPreset(1);
			layer.SetLanternEnabled(true);
			layer.SetDustEnabled(true);
			layer.SetSunTime(15.0f);
			Gfx().SetVolumetricsEnabled(true);
			Gfx().ResetVolumetricHistory();
			volume().Enabled = true;
		}, [this, probes]
		{
			Check(Stats().GIVolumes == 1 && Stats().GIProbes == probes(), "global illumination: the window renders with the hall volume again");
		} });
	}

	void Checks::Build(DustlightLayer& layer)
	{
		const auto add = [this](std::function<void()> enter, std::function<void()> verify)
		{
			m_Stages.push_back({ std::move(enter), std::move(verify) });
		};

		add([&layer]
		{
			layer.GetFlyCamera().JumpToPreset(1);
			layer.SetEnvironment(0);
			layer.SetSunTime(15.0f);
			layer.SetRaymarchEnabled(false);
		}, [&layer, this]
		{
			const Renderer3D::Statistics& stats = Stats();
			Check(Gfx().IsVolumetricsEnabled(), "volumetrics are enabled at start");
			Check(stats.Volumetrics && stats.VolumetricDispatches > 0, "default scene runs the froxel volume");
			Check(stats.FogVolumes >= 2, "room and lantern volumes are kept");
			Check(stats.PbrDraws > 0, "PBR draws are counted");
			Check(stats.Skybox, "the sky is drawn");
			Check(stats.EnvironmentLighting, "PBR is lit by the environment");
			Check(stats.RaymarchVolumes == 0 && stats.RaymarchDispatches == 0, "raymarch volume off draws nothing");
			Check(layer.GetProps().GetGridSphereCount() == 24, "the sphere grid has 24 spheres");
		});

		for (const float hours : { 8.0f, 12.5f, 17.0f })
		{
			add([&layer, hours] { layer.SetSunTime(hours); }, [&layer, hours, this]
			{
				const SunState expected = SunCycle::Evaluate(hours);
				const DirectionalLightComponent& light = layer.GetSunEntity().GetComponent<DirectionalLightComponent>();
				const std::string label = Label(hours);
				Check(Near(light.Direction.x, expected.Direction.x) && Near(light.Direction.y, expected.Direction.y) && Near(light.Direction.z, expected.Direction.z), label + ": the sun light follows the curve");
				Check(Stats().Volumetrics, label + ": volumetrics still draw");
			});
		}

		for (int i = 0; i < layer.GetEnvironmentCount(); ++i)
		{
			add([&layer, i] { layer.SetEnvironment(i); }, [&layer, i, this]
			{
				const std::string label = std::string("environment ") + layer.GetEnvironmentName(i);
				const Renderer3D::Statistics& stats = Stats();
				const FogComponent& fog = layer.GetCameraEntity().GetComponent<FogComponent>();
				Check(layer.GetEnvironmentIndex() == i, label + ": selected");
				Check(stats.Skybox && stats.EnvironmentLighting, label + ": sky and IBL");
				Check(fog.Volumetric && Near(fog.Volumetric->Density, Environments::GetPreset(i).FogDensity, 1e-6f), label + ": fog density follows the preset");
				Check(stats.Volumetrics && stats.FogVolumes >= 2, label + ": volumes still draw");
			});
		}

		struct SkyProbe
		{
			glm::vec3 Direction{ 0.0f };
			glm::vec3 Transmittance{ 0.0f };
		};
		auto probe = std::make_shared<SkyProbe>();
		add([&layer]
		{
			layer.SetEnvironment(Environments::k_ProceduralIndex);
			layer.SetSunTime(12.5f);
		}, [&layer, probe, this]
		{
			const Environment* sky = layer.GetEnvironments().GetProcedural();
			Check(sky && sky->IsProcedural() && sky->IsReady(), "procedural sky: the environment is procedural and baked");
			Check(sky && sky->GetSky() && Stats().Skybox && Stats().EnvironmentLighting, "procedural sky: drawn and lighting PBR");
			if (!sky || !sky->GetSky())
				return;
			probe->Direction = sky->GetSky()->SunDirection;
			probe->Transmittance = sky->GetSunTransmittance(SunCycle::Evaluate(12.5f).Direction);
			const glm::vec3 light = layer.GetSunEntity().GetComponent<DirectionalLightComponent>().Direction;
			Check(glm::dot(glm::normalize(probe->Direction), glm::normalize(light)) > std::cos(glm::radians(0.3f)), "procedural sky: the baked sun follows the light at 12.5 h");
		});
		add([&layer] { layer.SetSunTime(17.0f); }, [&layer, probe, this]
		{
			const Environment* sky = layer.GetEnvironments().GetProcedural();
			if (!sky || !sky->GetSky())
			{
				Check(false, "procedural sky: the environment exists at 17 h");
				return;
			}
			const glm::vec3 now = sky->GetSky()->SunDirection;
			const float moved = glm::degrees(std::acos(std::clamp(glm::dot(glm::normalize(now), glm::normalize(probe->Direction)), -1.0f, 1.0f)));
			Check(moved > 0.25f && m_StageBakes > 0 && sky->IsReady(), "procedural sky: the sky re-bakes when the time of day moves the sun (" + std::to_string(moved) + " deg, " + std::to_string(m_StageBakes) + " bakes)");
			const glm::vec3 evening = sky->GetSunTransmittance(SunCycle::Evaluate(17.0f).Direction);
			Check(evening.g < probe->Transmittance.g && evening.b < probe->Transmittance.b, "procedural sky: the sun's transmittance is lower at 17 h than at 12.5 h");
		});

		add([&layer]
		{
			layer.SetEnvironment(0);
			layer.SetSunTime(15.0f);
			Gfx().SetVolumetricsEnabled(false);
		}, [this]
		{
			Check(!Stats().Volumetrics && Stats().VolumetricDispatches == 0, "volumetrics off: no froxel dispatches");
		});
		add([] { Gfx().SetVolumetricsEnabled(true); }, [this]
		{
			Check(Stats().Volumetrics && Stats().VolumetricDispatches > 0, "volumetrics on again: froxel dispatches resume");
		});

		add([&layer]
		{
			layer.GetFlyCamera().JumpToPreset(3);
			layer.SetRaymarchEnabled(true);
		}, [&layer, this]
		{
			const Renderer3D::Statistics& stats = Stats();
			Check(layer.IsRaymarchEnabled(), "raymarch volume enabled");
			Check(stats.RaymarchVolumes == 1, "one raymarch volume is kept");
			Check(stats.RaymarchDispatches > 0, "the raymarch pass dispatches");
			Check(stats.RaymarchFallbacks == 0, "raymarch does not fall back to froxel");
		});
		add([] { Gfx().SetVolumeRaymarchResolution(RaymarchResolution::Quarter); }, [this]
		{
			Check(Gfx().GetVolumeRaymarchResolution() == RaymarchResolution::Quarter && Stats().RaymarchVolumes == 1 && Stats().RaymarchDispatches > 0, "raymarch at quarter resolution");
		});
		add([&layer]
		{
			Gfx().SetVolumeRaymarchResolution(RaymarchResolution::Half);
			layer.SetRaymarchEnabled(false);
		}, [this]
		{
			Check(Stats().RaymarchVolumes == 0 && Stats().RaymarchDispatches == 0, "raymarch off: no raymarch work");
			Check(Stats().Volumetrics, "raymarch off: froxel fog stays");
		});
		add([&layer] { layer.GetFlyCamera().JumpToPreset(2); layer.GetFlyCamera().JumpToPreset(1); }, [&layer, this]
		{
			Check(layer.GetFlyCamera().GetPreset() == 1 && layer.GetFlyCamera().GetPosition() == FlyCamera::GetPresetPosition(1), "camera at preset 1");
		});

		for (const glm::uvec3& grid : k_Grids)
		{
			add([grid] { Gfx().SetVolumetricGrid(grid); }, [grid, this]
			{
				const std::string label = "grid " + std::to_string(grid.x) + "x" + std::to_string(grid.y) + "x" + std::to_string(grid.z);
				Check(Gfx().GetVolumetricGrid() == grid, label + ": applied");
				Check(Stats().Volumetrics && Stats().VolumetricDispatches > 0, label + ": froxel volume draws");
			});
		}

		add([&layer]
		{
			Gfx().SetVolumetricDebugView(VolumetricDebugView::ShadowSamples);
			layer.GetCameraEntity().GetComponent<CameraComponent>().ResetVolumetricHistory = true;
		}, [&layer, this]
		{
			Check(Gfx().GetVolumetricDebugView() == VolumetricDebugView::ShadowSamples, "debug view set");
			Check(Stats().Volumetrics, "debug view still draws the volume");
			Check(!layer.GetCameraEntity().GetComponent<CameraComponent>().ResetVolumetricHistory, "the history reset flag is consumed");
		});
		add([] { Gfx().SetVolumetricDebugView(VolumetricDebugView::None); Gfx().ResetVolumetricHistory(); }, [this]
		{
			Check(Gfx().GetVolumetricDebugView() == VolumetricDebugView::None && Stats().Volumetrics, "debug view cleared");
		});

		BuildGlobalIlluminationStages(layer);
	}

	void Checks::Tick(DustlightLayer& layer)
	{
		if (m_Done)
			return;

		if (!m_SunChecked)
		{
			m_SunChecked = true;
			CheckSunCurve();
		}

		if (!m_Built)
		{
			if (!layer.AreEnvironmentsReady())
			{
				if (++m_ReadyFrames > k_ReadyTimeoutFrames)
				{
					Check(false, "environments loaded and ready");
					Finish();
				}
				return;
			}
			Check(layer.AreEnvironmentsLoaded(), "environments loaded and ready");
			Build(layer);
			m_Built = true;
		}

		if (m_Index >= m_Stages.size())
		{
			Finish();
			return;
		}

		if (m_Wait < 0)
		{
			m_Stages[m_Index].Enter();
			m_StageBakes = 0;
			m_Wait = k_SettleFrames;
			return;
		}
		m_StageBakes += Stats().EnvironmentBakes;
		if (--m_Wait > 0)
			return;

		m_Stages[m_Index].Verify();
		++m_Index;
		m_Wait = -1;
	}

}
