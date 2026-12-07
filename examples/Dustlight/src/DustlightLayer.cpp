#include "DustlightLayer.h"

#include "LaunchOptions.h"

#include <algorithm>
#include <chrono>

namespace
{
	using namespace Dingo;

	constexpr const char* k_SceneName = "Dustlight";
	constexpr float k_ShaftIntensity = 4.0f;
	constexpr float k_FullSunIntensity = 3.2f;
	constexpr int k_FreezeHoldSteps = 90;
	constexpr int k_HeldCostFrames = 600;
	constexpr float k_FreezeStep = 1.0f / 60.0f;
	constexpr const char* k_GIAsset = "gi/hall.dgi";
	constexpr const char* k_GISavePath = "assets/gi/hall.dgi";
	constexpr const char* k_EmberLut = "lut/ember.cube";
	constexpr int k_GISunKeys = 8;

	PostProcessSettings MakePostSettings(Texture* emberLut)
	{
		PostProcessSettings settings;
		settings.Enabled = true;
		settings.Tone.Operator = ToneMapOperator::Soft;
		settings.Bloom.Enabled = true;
		settings.Bloom.Intensity = 0.3f;
		settings.Bloom.Threshold = 1.0f;
		settings.Dither.Enabled = GetLaunchOptions().DitherStrength > 0.0f;
		settings.Dither.Strength = settings.Dither.Enabled ? GetLaunchOptions().DitherStrength : 1.0f;
		settings.AutoExposure.Enabled = !GetLaunchOptions().NoAutoExposure;
		settings.Grade = MakeLaunchGrade(emberLut);
		return settings;
	}
}

namespace Dingo
{

	void DustlightLayer::OnAttach()
	{
		const LaunchOptions& options = GetLaunchOptions();

		m_Scene = m_SceneManager.CreateScene(k_SceneName);
		m_Scene->SetClearColor({ 0.02f, 0.02f, 0.03f, 1.0f });

		AssetManager& assets = Application::Get().GetAssetManager();
		m_EmberLut = assets.GetColourLut(assets.Load(k_EmberLut));
		if (!m_EmberLut)
			DE_WARN("Dustlight: {} did not load, the Ember LUT grade is off", k_EmberLut);

		m_Room.Build(*m_Scene);
		BuildCamera();
		BuildSun();
		BuildFog();
		m_Lantern.Build(*m_Scene);
		m_Dust.Build(*m_Scene);
		m_Props.Build(*m_Scene);
		m_Environments.Build(*m_Scene);

		BuildGlobalIllumination();

		m_Ambient = m_Scene->CreateEntity("Ambient");
		m_Ambient.AddComponent<AmbientLightComponent>(AmbientLightComponent(glm::vec3(0.6f, 0.65f, 0.8f), 0.15f));

		Renderer3D& renderer = Application::Get().GetRenderer3D();
		Renderer3DShadowSettings shadows = renderer.GetShadowSettings();
		shadows.Filter = options.Filter;
		shadows.SoftQuality = options.SoftQuality;
		shadows.SecondDepthLayer = options.SecondDepthLayer;
		renderer.SetShadowSettings(shadows);

		m_Panel.SetVisible(!options.Freeze);
		m_FlyCamera.JumpToPreset(options.View);
		SetEnvironment(options.Environment);
		SetSunTime(options.TimeHours);
		SetRaymarchEnabled(!options.NoRaymarch);
		if (options.BakeGI)
		{
			if (!BakeGlobalIllumination())
				DE_ERROR("Dustlight: --bake-gi failed, {} was not written", k_GISavePath);
			Application::Get().Close();
		}
		else
		{
			LoadGlobalIllumination();
		}
		m_SceneManager.SetActiveScene(k_SceneName);
	}

	void DustlightLayer::OnDetach()
	{
		m_Checks.Release();
		m_CaptureTarget = nullptr;
		m_EmberLut = nullptr;
		m_Environments.Release();
		if (Scene* active = m_SceneManager.GetActiveScene())
			active->OnStop();
		m_SceneManager.Clear();
		m_Scene = nullptr;
		m_Room.Release();
		m_Dust.Release();
		m_Props.Release();
		m_Lantern.Release();
		Input::SetCursorMode(CursorMode::Normal);
	}

	void DustlightLayer::OnUpdate(float deltaTime)
	{
		const LaunchOptions& options = GetLaunchOptions();
		m_Panel.Update();
		m_FlyCamera.Update(deltaTime);
		m_Environments.PrepareStep();
		if (options.Check)
			m_Checks.Tick(*this);

		const bool held = options.Freeze && m_FrozenSteps >= k_FreezeHoldSteps;
		if (held && ++m_HeldFrames % k_HeldCostFrames == 0)
			Checks::LogCost();
		if (!held)
		{
			const float step = options.Freeze ? k_FreezeStep : deltaTime;
			m_Clock += step;
			m_Lantern.Update(m_Clock);
			m_SceneManager.OnUpdate(step);
			if (options.Freeze)
				++m_FrozenSteps;
		}
		if (m_CaptureTarget)
			SceneRenderer(Application::Get().GetRenderer2D(), Application::Get().GetRenderer3D()).Render(*m_Scene, m_CaptureTarget);
		else
			m_SceneManager.OnRender();
		if (options.Check)
			m_Checks.AfterRender(*this);
	}

	void DustlightLayer::RenderInto(Framebuffer* target)
	{
		Renderer::SetRenderTarget(target);
		m_SceneManager.OnRender();
		Renderer::ResetRenderTarget();
	}

	void DustlightLayer::OnImGuiRender()
	{
		m_Panel.Draw(*this);
	}

	bool DustlightLayer::IsGlobalIlluminationStale() const
	{
		return m_Scene && m_GIVolume.IsValid() && m_Scene->IsGlobalIlluminationStale(m_GIVolume);
	}

	bool DustlightLayer::IsLanternEnabled() const
	{
		return m_Lantern.IsEnabled();
	}

	void DustlightLayer::SetLanternEnabled(bool enabled)
	{
		m_Lantern.SetEnabled(enabled);
	}

	bool DustlightLayer::IsDustEnabled() const
	{
		Entity emitter = m_Dust.GetEmitter();
		return emitter.IsValid() && emitter.GetComponent<ParticleEmitterComponent>().Playing;
	}

	void DustlightLayer::SetDustEnabled(bool enabled)
	{
		Entity emitter = m_Dust.GetEmitter();
		if (emitter.IsValid())
			emitter.GetComponent<ParticleEmitterComponent>().Playing = enabled;
	}

	void DustlightLayer::SetSunTime(float hours)
	{
		m_SunTime = std::clamp(hours, 0.0f, 24.0f);
		m_Sun = SunCycle::Evaluate(m_SunTime);
		if (!m_SunEntity.IsValid())
			return;

		DirectionalLightComponent& light = m_SunEntity.GetComponent<DirectionalLightComponent>();
		light.Direction = m_Sun.Direction;
		const EnvironmentPreset& preset = Environments::GetPreset(m_EnvironmentIndex);
		const bool procedural = Environments::IsProceduralPreset(m_EnvironmentIndex);
		light.Color = (procedural ? glm::vec3(1.0f) : m_Sun.Color) * preset.SunTint;
		light.Intensity = m_Sun.Intensity * preset.SunScale;
		light.VolumetricIntensity = k_ShaftIntensity * preset.ShaftScale;
		m_Environments.SetSunAzimuth(m_Sun.AzimuthDegrees);
		if (procedural)
			m_Environments.SetSunFade(m_Sun.Intensity / k_FullSunIntensity);
	}

	void DustlightLayer::SetEnvironment(int index)
	{
		m_EnvironmentIndex = std::clamp(index, 0, Environments::k_Count - 1);
		const EnvironmentPreset& preset = Environments::GetPreset(m_EnvironmentIndex);
		m_Environments.Select(m_EnvironmentIndex);

		if (m_Ambient.IsValid())
		{
			AmbientLightComponent& ambient = m_Ambient.GetComponent<AmbientLightComponent>();
			ambient.Color = preset.AmbientColor;
			ambient.Intensity = preset.AmbientIntensity;
		}
		if (m_CameraEntity.IsValid())
		{
			FogComponent& fog = m_CameraEntity.GetComponent<FogComponent>();
			if (fog.Volumetric)
				fog.Volumetric->Density = preset.FogDensity;
			m_CameraEntity.GetComponent<CameraComponent>().ResetVolumetricHistory = true;
		}
		m_Lantern.SetIntensityScale(preset.LanternScale);
		SetSunTime(m_SunTime);
	}

	bool DustlightLayer::IsRaymarchEnabled() const
	{
		Entity volume = m_RaymarchVolume;
		return volume.IsValid() && volume.GetComponent<FogVolumeComponent>().Enabled;
	}

	void DustlightLayer::SetRaymarchEnabled(bool enabled)
	{
		if (m_RaymarchVolume.IsValid())
			m_RaymarchVolume.GetComponent<FogVolumeComponent>().Enabled = enabled;
	}

	void DustlightLayer::BuildCamera()
	{
		m_CameraEntity = m_Scene->CreateEntity("Camera");
		m_CameraEntity.AddComponent<Transform3DComponent>();
		CameraComponent& camera = m_CameraEntity.AddComponent<CameraComponent>();
		camera.Type = CameraComponent::ProjectionType::Perspective;
		camera.FOV = 60.0f;
		camera.PerspNear = 0.1f;
		camera.PerspFar = 80.0f;
		camera.Primary = true;
		m_CameraEntity.AddComponent<PostProcessComponent>(PostProcessComponent(MakePostSettings(m_EmberLut)));

		VolumetricFog fog;
		fog.Density = 0.012f;
		fog.BaseHeight = 0.0f;
		fog.HeightFalloff = 0.15f;
		fog.Anisotropy = 0.6f;
		fog.MaxDistance = 40.0f;
		FogComponent& fogComponent = m_CameraEntity.AddComponent<FogComponent>();
		fogComponent.Volumetric = fog;

		m_FlyCamera.Attach(m_CameraEntity);
	}

	void DustlightLayer::BuildSun()
	{
		m_SunEntity = m_Scene->CreateEntity("Sun");
		DirectionalLightComponent& sun = m_SunEntity.AddComponent<DirectionalLightComponent>();
		sun.CastShadows = true;
		sun.ShadowStrength = 1.0f;
		sun.SourceAngle = GetLaunchOptions().SunAngle;
		sun.VolumetricIntensity = k_ShaftIntensity;
	}

	void DustlightLayer::BuildGlobalIllumination()
	{
		GIVolumeComponent volume(
			{ 2.0f * RoomLayout::k_HalfWidth, RoomLayout::k_Height, 2.0f * RoomLayout::k_HalfLength },
			glm::vec3(1.0f));
		for (int i = 0; i < k_GISunKeys; ++i)
		{
			const float u = static_cast<float>(i) / static_cast<float>(k_GISunKeys - 1);
			volume.Bake.SunDirections.push_back(SunCycle::Evaluate(SunCycle::k_DawnHours + u * (SunCycle::k_DuskHours - SunCycle::k_DawnHours)).Direction);
		}

		m_GIVolume = m_Scene->CreateEntity("HallGI");
		m_GIVolume.AddComponent<Transform3DComponent>().Position = { 0.0f, RoomLayout::k_Height * 0.5f, 0.0f };
		m_GIVolume.AddComponent<GIVolumeComponent>(volume);
	}

	void DustlightLayer::LoadGlobalIllumination()
	{
		if (!VirtualFileSystem::Exists(k_GIAsset))
		{
			DE_WARN("Dustlight: {} is missing, running without global illumination (bake it with --bake-gi)", k_GIAsset);
			m_GIVolume.GetComponent<GIVolumeComponent>().Enabled = false;
			return;
		}

		AssetManager& assets = Application::Get().GetAssetManager();
		IrradianceVolume* data = assets.GetIrradianceVolume(assets.Load(k_GIAsset));
		if (!data)
			DE_WARN("Dustlight: {} did not load, running without global illumination", k_GIAsset);
		m_GIVolume.GetComponent<GIVolumeComponent>().Data = data;
	}

	bool DustlightLayer::BakeGlobalIllumination()
	{
		GIBake bake;
		const auto begin = std::chrono::steady_clock::now();
		if (!bake.Start(*m_Scene, m_GIVolume) || !bake.Run() || bake.GetState() != GIBakeState::Done)
		{
			DE_ERROR("Dustlight: the global illumination bake did not finish (state {}, error '{}')", static_cast<int>(bake.GetState()), bake.GetError());
			return false;
		}
		const double milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();

		const IrradianceVolumeData& data = *bake.GetResult();
		if (!data.Save(k_GISavePath))
		{
			DE_ERROR("Dustlight: could not write {}", k_GISavePath);
			return false;
		}
		DE_INFO("Dustlight: baked {} probes with {} channels in {:.0f} ms and wrote {}", data.GetProbeCount(), data.Channels.size(), milliseconds, k_GISavePath);
		return true;
	}

	void DustlightLayer::BuildFog()
	{
		{
			FogVolume room;
			room.Shape = FogVolumeShape::Box;
			room.Mode = FogVolumeMode::Froxel;
			room.HalfExtents = { RoomLayout::k_HalfWidth, RoomLayout::k_Height * 0.5f, RoomLayout::k_HalfLength };
			room.Density = 0.1f;
			room.Anisotropy = 0.6f;
			room.ScatterTint = { 1.0f, 0.93f, 0.8f };
			room.NoiseScale = 3.0f;
			room.NoiseVelocity = { 0.08f, 0.01f, 0.05f };
			room.NoiseMin = 0.4f;
			room.NoiseMax = 1.6f;
			room.EdgeFade = 0.4f;

			m_RoomVolume = m_Scene->CreateEntity("RoomFog");
			m_RoomVolume.AddComponent<Transform3DComponent>().Position = { 0.0f, RoomLayout::k_Height * 0.5f, 0.0f };
			m_RoomVolume.AddComponent<FogVolumeComponent>(FogVolumeComponent(room));
		}
		{
			FogVolume sphere;
			sphere.Shape = FogVolumeShape::Sphere;
			sphere.Mode = FogVolumeMode::Froxel;
			sphere.HalfExtents = glm::vec3(1.3f);
			sphere.Density = 0.6f;
			sphere.Anisotropy = 0.3f;
			sphere.ScatterTint = { 1.0f, 0.7f, 0.4f };
			sphere.LocalLightIntensity = 2.0f;
			sphere.NoiseScale = 1.5f;
			sphere.NoiseVelocity = { 0.0f, 0.15f, 0.0f };
			sphere.NoiseMin = 0.3f;
			sphere.NoiseMax = 1.7f;
			sphere.EdgeFade = 0.35f;

			m_SphereVolume = m_Scene->CreateEntity("LanternFog");
			m_SphereVolume.AddComponent<Transform3DComponent>().Position = { Lantern::k_Position.x, 1.2f, Lantern::k_Position.z };
			m_SphereVolume.AddComponent<FogVolumeComponent>(FogVolumeComponent(sphere));
		}
		{
			FogVolume alcove;
			alcove.Shape = FogVolumeShape::Box;
			alcove.Mode = FogVolumeMode::Raymarch;
			alcove.HalfExtents = RoomLayout::k_AlcoveHalfExtents;
			alcove.Density = 0.25f;
			alcove.Anisotropy = 0.6f;
			alcove.RaymarchSteps = 32;
			alcove.EdgeFade = 0.1f;

			m_RaymarchVolume = m_Scene->CreateEntity("AlcoveFog");
			m_RaymarchVolume.AddComponent<Transform3DComponent>().Position = RoomLayout::k_AlcoveCentre;
			m_RaymarchVolume.AddComponent<FogVolumeComponent>(FogVolumeComponent(alcove));
		}
	}

}
