#include "GlobalIlluminationTest.h"

#include "DingoEngine/Graphics/GIBaker.h"
#include "DingoEngine/Graphics/GICompose.h"
#include "DingoEngine/Graphics/Renderer3DAccess.h"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <imgui.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace Dingo
{

	namespace
	{
		using Access = Internal::Renderer3DAccess;
		namespace GI = Internal::GI;

		constexpr uint32_t k_FramesBeforeChecks = 5;
		constexpr int32_t k_Width = 320;
		constexpr int32_t k_Height = 180;
		constexpr int32_t k_TileWidth = 400;
		constexpr int32_t k_TileHeight = 225;
		constexpr float k_Aspect = 16.0f / 9.0f;
		constexpr float k_SunIntensity = 2.0f;
		constexpr float k_AmbientGrey = 0.2f;
		constexpr float k_FloorY = -1.5f;

		const glm::vec3 k_SunA = glm::normalize(glm::vec3(0.2f, -1.0f, 0.1f));
		const glm::vec3 k_SunB = glm::normalize(glm::vec3(-0.2f, -1.0f, 0.1f));
		const glm::vec3 k_OpenPoint(1.2f, k_FloorY, -1.0f);
		const glm::vec3 k_ClosedPoint(1.2f, k_FloorY, 1.4f);
		const glm::vec3 k_LitPoint(0.1f, k_FloorY, -0.7f);
		const glm::vec4 k_BaseColor(0.9f, 0.9f, 0.9f, 1.0f);
		const glm::vec3 k_SceneOffset(20.0f, 0.0f, -6.0f);
		const glm::vec3 k_VolumeLocal(1.0f, 0.0f, 2.0f);
		const glm::vec3 k_PbrOffset(-30.0f, 0.0f, 12.0f);
		const glm::vec4 k_PbrBase(0.8f, 0.7f, 0.6f, 1.0f);
		const glm::vec4 k_PbrMeshColor(0.9f, 0.8f, 0.9f, 1.0f);
		constexpr uint8_t k_AlbedoTexel[4] = { 200, 150, 100, 255 };
		constexpr uint8_t k_MetallicRoughnessTexel[4] = { 0, 128, 64, 255 };
		constexpr uint32_t k_PbrBakeFrames = 120;

		std::string ReadText(const std::filesystem::path& path)
		{
			std::ifstream file(path, std::ios::binary);
			std::ostringstream text;
			text << file.rdbuf();
			return text.str();
		}

		void ConfigureVolume(GIVolumeComponent& volume)
		{
			volume.Bake.RaysPerProbe = 96;
			volume.Bake.Bounces = 2;
			volume.Bake.Seed = 11;
			volume.Bake.SunDirections = { k_SunA, k_SunB };
		}

		GI::BakeInput DirectInput()
		{
			GI::BakeInput input;
			input.Size = glm::vec3(4.0f, 3.0f, 4.0f);
			input.Spacing = glm::vec3(1.0f);
			input.Settings.RaysPerProbe = 96;
			input.Settings.Bounces = 2;
			input.Settings.Seed = 11;
			input.Settings.SunDirections = { k_SunA, k_SunB };
			return input;
		}

		bool SameVolume(const IrradianceVolumeData& a, const IrradianceVolumeData& b)
		{
			return a.Counts == b.Counts && a.ProbeState == b.ProbeState && a.ChannelSh == b.ChannelSh && a.Visibility == b.Visibility;
		}

		void AddQuad(GI::BakeMesh& mesh, const glm::vec3& a, const glm::vec3& b, const glm::vec3& c, const glm::vec3& d)
		{
			const uint32_t base = static_cast<uint32_t>(mesh.Positions.size());
			mesh.Positions.insert(mesh.Positions.end(), { a, b, c, d });
			mesh.Indices.insert(mesh.Indices.end(), { base, base + 1, base + 2, base, base + 2, base + 3 });
		}

		void AddBox(GI::BakeMesh& mesh, const glm::vec3& lo, const glm::vec3& hi, bool inward, bool skipTop)
		{
			const glm::vec3 p[8] = {
				{ lo.x, lo.y, lo.z }, { hi.x, lo.y, lo.z }, { hi.x, hi.y, lo.z }, { lo.x, hi.y, lo.z },
				{ lo.x, lo.y, hi.z }, { hi.x, lo.y, hi.z }, { hi.x, hi.y, hi.z }, { lo.x, hi.y, hi.z } };
			const int faces[6][4] = { { 0, 3, 2, 1 }, { 4, 5, 6, 7 }, { 0, 1, 5, 4 }, { 3, 7, 6, 2 }, { 0, 4, 7, 3 }, { 1, 2, 6, 5 } };
			for (int i = 0; i < 6; ++i)
			{
				if (skipTop && i == 3)
					continue;
				const int* f = faces[i];
				if (inward)
					AddQuad(mesh, p[f[3]], p[f[2]], p[f[1]], p[f[0]]);
				else
					AddQuad(mesh, p[f[0]], p[f[1]], p[f[2]], p[f[3]]);
			}
		}

		void AddCeiling(GI::BakeMesh& mesh, float x0, float x1, float z0, float z1)
		{
			constexpr float y = 1.5f;
			AddQuad(mesh, { x1, y, z0 }, { x1, y, z1 }, { x0, y, z1 }, { x0, y, z0 });
		}

		GI::BakeMesh BuildRoom()
		{
			GI::BakeMesh mesh;
			mesh.Albedo = GI::SrgbToLinear(glm::vec3(k_BaseColor));
			AddBox(mesh, { -2.0f, -1.5f, -2.0f }, { 2.0f, 1.5f, 2.0f }, true, true);
			AddCeiling(mesh, -2.0f, 2.0f, -2.0f, -1.5f);
			AddCeiling(mesh, -2.0f, 2.0f, -0.5f, 2.0f);
			AddCeiling(mesh, -2.0f, -1.0f, -1.5f, -0.5f);
			AddCeiling(mesh, 0.0f, 2.0f, -1.5f, -0.5f);
			AddBox(mesh, { -2.0f, -1.5f, 0.45f }, { 2.0f, 1.5f, 0.55f }, false, false);
			return mesh;
		}

		Mesh* BuildMesh(const GI::BakeMesh& room)
		{
			std::vector<MeshVertex> vertices;
			std::vector<uint32_t> indices;
			const glm::vec2 corners[4] = { { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f } };
			for (size_t quad = 0; quad * 4 < room.Positions.size(); ++quad)
			{
				const glm::vec3* q = &room.Positions[quad * 4];
				const glm::vec3 normal = glm::normalize(glm::cross(q[1] - q[0], q[2] - q[0]));
				const uint32_t base = static_cast<uint32_t>(vertices.size());
				for (int i = 0; i < 4; ++i)
					vertices.push_back({ q[i], normal, corners[i] });
				indices.insert(indices.end(), { base, base + 1, base + 2, base, base + 2, base + 3 });
			}
			return Mesh::Create(vertices, indices);
		}

		GI::BakeMesh FilterRoom(const GI::BakeMesh& room, bool facing)
		{
			const glm::vec3 eye(-6.0f, 5.0f, 0.5f);
			GI::BakeMesh part;
			part.Albedo = room.Albedo;
			for (size_t quad = 0; quad * 4 < room.Positions.size(); ++quad)
			{
				const glm::vec3* q = &room.Positions[quad * 4];
				const glm::vec3 normal = glm::cross(q[1] - q[0], q[2] - q[0]);
				if ((glm::dot(normal, eye - q[0]) > 0.0f) == facing)
					AddQuad(part, q[0], q[1], q[2], q[3]);
			}
			return part;
		}

		float Luma(const glm::vec3& c)
		{
			return 0.2126f * c.r + 0.7152f * c.g + 0.0722f * c.b;
		}

		float LumaAt(const TexturePixels& pixels, const glm::mat4& viewProjection, const glm::vec3& point)
		{
			if (pixels.Data.empty())
				return -1.0f;
			const glm::vec4 clip = viewProjection * glm::vec4(point, 1.0f);
			const glm::vec2 ndc = glm::vec2(clip) / clip.w;
			const int cx = static_cast<int>(std::round((ndc.x * 0.5f + 0.5f) * static_cast<float>(pixels.Width) - 0.5f));
			const int cy = static_cast<int>(std::round((1.0f - (ndc.y * 0.5f + 0.5f)) * static_cast<float>(pixels.Height) - 0.5f));
			float sum = 0.0f;
			for (int dy = -1; dy <= 1; ++dy)
				for (int dx = -1; dx <= 1; ++dx)
					sum += Luma(glm::vec3(pixels.GetPixel(static_cast<uint32_t>(std::clamp(cx + dx, 0, static_cast<int>(pixels.Width) - 1)),
						static_cast<uint32_t>(std::clamp(cy + dy, 0, static_cast<int>(pixels.Height) - 1)))));
			return sum / 9.0f;
		}

		glm::vec3 PixelAt(const TexturePixels& pixels, const glm::mat4& viewProjection, const glm::vec3& point)
		{
			if (pixels.Data.empty())
				return glm::vec3(-1.0f);
			const glm::vec4 clip = viewProjection * glm::vec4(point, 1.0f);
			const glm::vec2 ndc = glm::vec2(clip) / clip.w;
			const int cx = static_cast<int>(std::round((ndc.x * 0.5f + 0.5f) * static_cast<float>(pixels.Width) - 0.5f));
			const int cy = static_cast<int>(std::round((1.0f - (ndc.y * 0.5f + 0.5f)) * static_cast<float>(pixels.Height) - 0.5f));
			return glm::vec3(pixels.GetPixel(static_cast<uint32_t>(std::clamp(cx, 0, static_cast<int>(pixels.Width) - 1)),
				static_cast<uint32_t>(std::clamp(cy, 0, static_cast<int>(pixels.Height) - 1))));
		}

		VolumetricFog FogSettings()
		{
			VolumetricFog fog;
			fog.Density = 0.12f;
			fog.Anisotropy = 0.0f;
			fog.LightIntensity = 0.0f;
			fog.Temporal = false;
			fog.NearDistance = 3.0f;
			fog.MaxDistance = 20.0f;
			return fog;
		}

		bool SameBytes(const TexturePixels& a, const TexturePixels& b)
		{
			return !a.Data.empty() && a.Width == b.Width && a.Height == b.Height && a.Data == b.Data;
		}

		Framebuffer* CreateTarget(const char* name, int32_t width, int32_t height)
		{
			return Framebuffer::Create(FramebufferParams()
				.SetDebugName(name)
				.SetWidth(width)
				.SetHeight(height)
				.SetEnableDepth(true)
				.AddAttachment({ TextureFormat::RGBA16F }));
		}

		Renderer3DParams RendererParams()
		{
			Renderer3DParams params;
			params.Shadows.AtlasSize = 2048;
			params.Shadows.CascadeCount = 2;
			params.Shadows.MaxDistance = 24.0f;
			return params;
		}

		glm::mat4 CameraMatrix()
		{
			PerspectiveCamera camera(30.0f, k_Aspect, 0.1f, 60.0f);
			camera.SetPosition(glm::vec3(-6.0f, 5.0f, 0.5f));
			camera.SetUp(glm::vec3(0.0f, 1.0f, 0.0f));
			camera.SetTarget(glm::vec3(0.0f, -1.0f, 0.5f));
			return camera.GetViewProjectionMatrix();
		}
	}

	void GlobalIlluminationTest::Initialize()
	{
		m_Checks.clear();
		m_Alive = std::make_shared<int>(0);
		m_Frame = 0;
		m_NextStep = 0;
		m_Steps = { [this] { StepOff(); }, [this] { StepOn(); }, [this] { StepSecondSun(); }, [this] { StepTwoScenes(); }, [this] { StepRepeat(); }, [this] { StepRegrowB(); }, [this] { StepRegrowC(); }, [this] { StepRegrowD(); }, [this] { StepRegrowCheck(); }, [this] { StepScene(); }, [this] { StepSceneCheck(); }, [this] { CheckPlainPbr(); }, [this] { StepFeatures(); }, [this] { StepFeaturesCheck(); } };

		m_Renderer = Renderer3D::Create(RendererParams());
		m_View = Renderer3D::Create(RendererParams());
		m_Regrow = Renderer3D::Create(RendererParams());
		{
			Renderer3DParams fogParams = RendererParams();
			fogParams.Capabilities.Volumetrics = true;
			m_Fog = Renderer3D::Create(fogParams);
		}
		m_ViewProjection = CameraMatrix();

		const GI::BakeMesh room = BuildRoom();
		m_Room = BuildMesh(room);
		m_RoomFront = BuildMesh(FilterRoom(room, true));
		m_RoomBack = BuildMesh(FilterRoom(room, false));

		GI::BakeInput input;
		input.Size = glm::vec3(4.0f, 3.0f, 4.0f);
		input.Spacing = glm::vec3(1.0f);
		input.Settings.RaysPerProbe = 96;
		input.Settings.Bounces = 2;
		input.Settings.Seed = 11;
		input.Settings.SunDirections = { k_SunA, k_SunB };
		input.Meshes.push_back(room);

		std::string error;
		GI::Baker baker;
		const auto start = std::chrono::steady_clock::now();
		if (baker.Begin(std::move(input), &error))
		{
			baker.Run();
			m_BakeMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
			if (baker.IsDone() && baker.GetResult().IsValid())
			{
				m_Baked = baker.GetResult();
				m_ProbeCount = m_Baked.GetProbeCount();
				m_Volume = IrradianceVolume::Create(baker.GetResult());
				m_Volume2 = IrradianceVolume::Create(baker.GetResult());
			}
		}
		{
			GI::BakeInput big;
			big.Size = glm::vec3(12.0f, 3.0f, 12.0f);
			big.Spacing = glm::vec3(1.0f);
			big.Settings.RaysPerProbe = 16;
			big.Settings.Bounces = 0;
			big.Settings.Seed = 5;
			big.Settings.SunDirections = { k_SunA, k_SunB };
			GI::Baker bigBaker;
			if (bigBaker.Begin(std::move(big)))
			{
				bigBaker.Run();
				if (bigBaker.IsDone() && bigBaker.GetResult().IsValid())
				{
					m_BigProbes = bigBaker.GetResult().GetProbeCount();
					m_Big = IrradianceVolume::Create(bigBaker.GetResult());
				}
			}
		}
		CheckSceneBake();
		DE_INFO("Global illumination test: baked {} probes in {:.0f} ms{}", m_ProbeCount, m_BakeMs, error.empty() ? "" : " (" + error + ")");

		const auto material = [](Renderer3D* renderer, const char* name)
		{
			return renderer->CreatePbrMaterial(PbrMaterialParams()
				.SetMaterial(MaterialParams().SetDebugName(name))
				.SetBaseColor(k_BaseColor)
				.SetMetallic(0.0f)
				.SetRoughness(1.0f));
		};
		m_Material = material(m_Renderer, "GITest_Room");
		m_ViewMaterial = material(m_View, "GITest_RoomView");
		m_RegrowMaterial = material(m_Regrow, "GITest_RoomRegrow");
		m_FogView = material(m_Fog, "GITest_RoomFog");
		const auto lit = [](Renderer3D* renderer, const char* name, const glm::vec4& color)
		{
			return renderer->CreateLitMaterial(MaterialParams().SetDebugName(name).SetBaseColor(color).SetSpecular(0.0f));
		};
		m_LitMaterial = lit(m_Renderer, "GITest_RoomLit", k_BaseColor);
		m_ViewLit = lit(m_View, "GITest_RoomLitView", k_BaseColor);
		m_FogBlack = lit(m_Fog, "GITest_RoomFogBlack", glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));

		for (size_t i = 0; i < k_Targets; ++i)
			m_Targets[i] = CreateTarget("GITest target", k_Width, k_Height);
		for (Framebuffer*& tile : m_Tiles)
			tile = CreateTarget("GITest tile", k_TileWidth, k_TileHeight);
	}

	Renderer3D::Statistics GlobalIlluminationTest::RenderScene(Renderer3D& renderer, Material* material, Framebuffer* target, const glm::vec3& sun, bool volume, Material* casters)
	{
		VolumeList volumes;
		if (volume)
			volumes.emplace_back(m_Volume, glm::vec3(0.0f));
		return RenderVolumes(renderer, material, target, sun, volumes, casters);
	}

	Renderer3D::Statistics GlobalIlluminationTest::RenderVolumes(Renderer3D& renderer, Material* material, Framebuffer* target, const glm::vec3& sun, const VolumeList& volumes, Material* casters)
	{
		Framebuffer* previous = Renderer::GetRenderTarget();
		Renderer::SetRenderTarget(target);
		renderer.BeginScene(m_ViewProjection);
		renderer.Clear(glm::vec4(0.04f, 0.05f, 0.07f, 1.0f));
		renderer.SetAmbientLight(glm::vec3(k_AmbientGrey), 1.0f);
		if (m_FogScene)
			renderer.SetVolumetricFog(FogSettings());
		DirectionalLight light;
		light.Direction = sun;
		light.Color = glm::vec3(1.0f);
		light.Intensity = k_SunIntensity;
		light.CastShadows = true;
		renderer.SubmitLight(light);
		if (casters)
		{
			renderer.SubmitMesh(m_RoomFront, glm::mat4(1.0f), glm::vec4(1.0f), material);
			renderer.SubmitMesh(m_RoomBack, glm::mat4(1.0f), glm::vec4(1.0f), casters);
		}
		else
		{
			renderer.SubmitMesh(m_Room, glm::mat4(1.0f), glm::vec4(1.0f), material);
		}
		for (const auto& [volume, origin] : volumes)
			renderer.SubmitIrradianceVolume(volume, origin);
		renderer.EndScene();
		Renderer::SetRenderTarget(previous);
		return renderer.GetStatistics();
	}

	void GlobalIlluminationTest::ReadTarget(size_t slot, Framebuffer* target)
	{
		m_Pixels[slot] = TexturePixels{};
		const std::weak_ptr<int> alive = m_Alive;
		target->GetAttachment(0)->ReadPixels([this, alive, slot](const TexturePixels& pixels)
		{
			if (!alive.expired())
				m_Pixels[slot] = pixels;
		});
	}

	void GlobalIlluminationTest::ReadProbes(size_t slot, uint32_t probes)
	{
		m_Probes[slot].clear();
		const std::weak_ptr<int> alive = m_Alive;
		Access::GIProbeBuffer(slot == 2 ? *m_Regrow : *m_Renderer)->ReadBack([this, alive, slot](const std::vector<uint8_t>& bytes)
		{
			if (!alive.expired())
				m_Probes[slot] = bytes;
		}, 0, static_cast<uint64_t>(probes) * sizeof(GI::ComposedProbe));
	}

	void GlobalIlluminationTest::Update(float)
	{
		StepPbrBake();
		if (m_Renderer && m_View && m_Fog && m_Volume && m_Tiles[0] && !Renderer::IsFrameSkipped())
		{
			RenderPanel();

			if (++m_Frame > k_FramesBeforeChecks && m_NextStep < m_Steps.size())
				m_Steps[m_NextStep++]();
		}
		else if (!m_Volume && m_NextStep == 0 && ++m_Frame > k_FramesBeforeChecks)
		{
			m_NextStep = m_Steps.size();
			Check(false, "Global illumination: the baker produced a valid volume and its GPU resource");
		}

		Renderer2D& renderer2D = Application::Get().GetRenderer2D();
		renderer2D.BeginScene(glm::ortho(-m_AspectRatio, m_AspectRatio, -1.0f, 1.0f, -1.0f, 1.0f));
		renderer2D.Clear(m_ClearColor);
		if (m_Tiles[0])
		{
			constexpr float gap = 0.01f;
			const float width = std::min((2.0f * m_AspectRatio - 0.05f) * 0.25f, (1.96f - gap) * 0.5f * k_Aspect);
			const float height = width / k_Aspect;
			for (size_t i = 0; i < k_Tiles; ++i)
			{
				const float column = static_cast<float>(i % 4) - 1.5f;
				const float row = i < 4 ? 0.5f : -0.5f;
				renderer2D.DrawQuad({ column * (width + gap), row * (height + gap) }, { width, height }, m_Tiles[i]->GetAttachment(0));
			}
		}
		renderer2D.EndScene();
	}

	void GlobalIlluminationTest::RenderPanel()
	{
		RenderScene(*m_View, m_ViewMaterial, m_Tiles[0], k_SunA, true);
		Access::SetGlobalIlluminationEnabled(*m_View, false);
		RenderScene(*m_View, m_ViewMaterial, m_Tiles[1], k_SunA, true);
		Access::SetGlobalIlluminationEnabled(*m_View, true);
		RenderScene(*m_View, m_ViewLit, m_Tiles[2], k_SunA, true, m_ViewMaterial);

		Access::SetGlobalIlluminationDebugView(*m_View, true);
		RenderScene(*m_View, m_ViewMaterial, m_Tiles[3], k_SunA, true);
		RenderScene(*m_View, m_ViewLit, m_Tiles[4], k_SunA, true, m_ViewMaterial);
		Access::SetGlobalIlluminationDebugView(*m_View, false);

		Access::SetGlobalIlluminationShowProbes(*m_View, true);
		RenderScene(*m_View, m_ViewMaterial, m_Tiles[5], k_SunA, true);
		Access::SetGlobalIlluminationShowProbes(*m_View, false);

		m_FogScene = true;
		RenderScene(*m_Fog, m_FogView, m_Tiles[6], k_SunA, true);
		Access::SetGlobalIlluminationEnabled(*m_Fog, false);
		RenderScene(*m_Fog, m_FogView, m_Tiles[7], k_SunA, true);
		Access::SetGlobalIlluminationEnabled(*m_Fog, true);
		m_FogScene = false;
	}

	void GlobalIlluminationTest::StepOff()
	{
		m_Stats[0] = RenderScene(*m_Renderer, m_Material, m_Targets[0], k_SunA, false);
		Access::SetGlobalIlluminationEnabled(*m_Renderer, false);
		m_Stats[1] = RenderScene(*m_Renderer, m_Material, m_Targets[1], k_SunA, true);
		Access::SetGlobalIlluminationEnabled(*m_Renderer, true);
		m_Stats[2] = RenderScene(*m_Renderer, m_Material, m_Targets[2], k_SunA, true);
		m_Compose[0] = Access::GIComposeData(*m_Renderer);
		ReadProbes(0, m_ProbeCount);
		for (size_t i = 0; i < 3; ++i)
			ReadTarget(i, m_Targets[i]);
	}

	void GlobalIlluminationTest::StepOn()
	{
		Check(m_Stats[0].GIVolumes == 0 && m_Stats[1].GIVolumes == 0,
			std::format("GI 1a: no volume and a disabled GI both light with no volume (GIVolumes {} and {})", m_Stats[0].GIVolumes, m_Stats[1].GIVolumes));
		Check(SameBytes(m_Pixels[0], m_Pixels[1]), "GI 1b: a scene with no volume and one with GI disabled render the same bytes");

		const float off2 = LumaAt(m_Pixels[1], m_ViewProjection, k_OpenPoint);
		const float on2 = LumaAt(m_Pixels[2], m_ViewProjection, k_OpenPoint);
		const float off3 = LumaAt(m_Pixels[1], m_ViewProjection, k_ClosedPoint);
		const float on3 = LumaAt(m_Pixels[2], m_ViewProjection, k_ClosedPoint);
		DE_INFO("GI measured: open point off {:.5f} on {:.5f}; closed point off {:.5f} on {:.5f}", off2, on2, off3, on3);

		Check(off2 > 0.0f && std::abs(off2 - off3) <= 0.02f * off2,
			std::format("GI 2a: with GI off the two unlit floor points read the same flat ambient (open {:.4f}, closed {:.4f})", off2, off3));
		Check(m_Stats[2].GIVolumes == 1 && m_Stats[2].GIProbes == m_ProbeCount && m_Stats[2].GIComposes == 1,
			std::format("GI 2b: the GI scene lights with one volume of {} probes and composes once (volumes {}, probes {}, composes {})", m_ProbeCount, m_Stats[2].GIVolumes, m_Stats[2].GIProbes, m_Stats[2].GIComposes));
		Check(on2 > off2 * 1.15f,
			std::format("GI 2c: the open half's shadowed floor is brighter with GI than with flat ambient (on {:.4f}, off {:.4f}, x{:.2f})", on2, off2, off2 > 0.0f ? on2 / off2 : 0.0f));
		Check(on3 >= 0.0f && on3 <= off3 && on3 < 0.5f * on2,
			std::format("GI 3: the closed half's floor leaks no light across the wall (on {:.4f}, off {:.4f}, open point on {:.4f})", on3, off3, on2));

		CheckCompose(0, m_Compose[0], "GI 4: the composed probe buffer of the sun A scene");

		m_Stats[3] = RenderScene(*m_Renderer, m_Material, m_Targets[3], k_SunB, true);
	}

	void GlobalIlluminationTest::StepSecondSun()
	{
		Check(m_Stats[3].GIComposes == 1, std::format("GI 5a: changing the sun recomposes (composes {})", m_Stats[3].GIComposes));

		m_Stats[4] = RenderScene(*m_Renderer, m_Material, m_Targets[4], k_SunA, true);
		m_Stats[5] = RenderScene(*m_Renderer, m_Material, m_Targets[5], k_SunB, true);
		m_Compose[1] = Access::GIComposeData(*m_Renderer);
		ReadProbes(1, m_ProbeCount);
		ReadTarget(4, m_Targets[4]);
		ReadTarget(5, m_Targets[5]);
	}

	void GlobalIlluminationTest::StepTwoScenes()
	{
		Check(m_Stats[4].GIComposes == 1 && m_Stats[5].GIComposes == 1,
			std::format("GI 5b: two scenes with different suns in one frame each recompose (composes {} and {})", m_Stats[4].GIComposes, m_Stats[5].GIComposes));
		Check(SameBytes(m_Pixels[2], m_Pixels[4]), "GI 5c: the first of the two scenes renders the same bytes as the same scene alone");
		CheckCompose(1, m_Compose[1], "GI 5d: the probe buffer after the second scene");

		m_Stats[6] = RenderScene(*m_Renderer, m_Material, m_Targets[6], k_SunB, true);
		ReadTarget(6, m_Targets[6]);
	}

	void GlobalIlluminationTest::StepRepeat()
	{
		Check(m_Stats[6].GIComposes == 0 && m_Stats[6].GIVolumes == 1,
			std::format("GI 5e: a repeated identical scene recomposes nothing (composes {}, volumes {})", m_Stats[6].GIComposes, m_Stats[6].GIVolumes));
		Check(SameBytes(m_Pixels[5], m_Pixels[6]), "GI 5f: the repeated scene renders the same bytes as its first render");

		const VolumeList two{ { m_Volume, glm::vec3(0.0f) }, { m_Volume2, glm::vec3(20.0f, 0.0f, 0.0f) } };
		m_Stats[7] = RenderVolumes(*m_Regrow, m_RegrowMaterial, m_Targets[7], k_SunA, two);
	}

	void GlobalIlluminationTest::StepRegrowB()
	{
		Check(m_Stats[7].GIVolumes == 2 && m_Stats[7].GIProbes == 2 * m_ProbeCount,
			std::format("GI 7a: frame A lights with two volumes (volumes {}, probes {})", m_Stats[7].GIVolumes, m_Stats[7].GIProbes));
		const VolumeList big{ { m_Big, glm::vec3(0.0f) } };
		m_Stats[8] = RenderVolumes(*m_Regrow, m_RegrowMaterial, m_Targets[7], k_SunA, big);
	}

	void GlobalIlluminationTest::StepRegrowC()
	{
		Check(m_Stats[8].GIVolumes == 1 && m_Stats[8].GIProbes == m_BigProbes,
			std::format("GI 7b: frame B lights with the larger volume, past the earlier capacity (volumes {}, probes {})", m_Stats[8].GIVolumes, m_Stats[8].GIProbes));
		const VolumeList two{ { m_Volume, glm::vec3(0.0f) }, { m_Volume2, glm::vec3(20.0f, 0.0f, 0.0f) } };
		m_Stats[9] = RenderVolumes(*m_Regrow, m_RegrowMaterial, m_Targets[8], k_SunB, two);
		m_Compose[2] = Access::GIComposeData(*m_Regrow);
		ReadProbes(2, 2 * m_ProbeCount);
		ReadTarget(8, m_Targets[8]);
	}

	void GlobalIlluminationTest::StepRegrowD()
	{
		const VolumeList two{ { m_Volume, glm::vec3(0.0f) }, { m_Volume2, glm::vec3(20.0f, 0.0f, 0.0f) } };
		m_Stats[10] = RenderVolumes(*m_Regrow, m_RegrowMaterial, m_Targets[7], k_SunB, two);
		ReadTarget(7, m_Targets[7]);
	}

	void GlobalIlluminationTest::StepRegrowCheck()
	{
		Check(m_Stats[9].GIVolumes == 2 && m_Stats[9].GIProbes == 2 * m_ProbeCount && m_Stats[9].GIComposes == 1,
			std::format("GI 7c: frame C lights with two volumes again and recomposes (volumes {}, probes {}, composes {})", m_Stats[9].GIVolumes, m_Stats[9].GIProbes, m_Stats[9].GIComposes));
		CheckCompose(2, m_Compose[2], "GI 7d: the first volume's range after the regrow", 0, 0, 2 * m_ProbeCount);
		CheckCompose(2, m_Compose[2], "GI 7e: the second volume's range after the regrow", 1, m_ProbeCount, 2 * m_ProbeCount);
		Check(m_Stats[10].GIComposes == 0, std::format("GI 7f: a fresh frame of the same scene recomposes nothing (composes {})", m_Stats[10].GIComposes));
		Check(SameBytes(m_Pixels[8], m_Pixels[7]), "GI 7g: the scene after the regrow renders the same bytes as a fresh frame of it");
	}

	void GlobalIlluminationTest::CheckSceneBake()
	{
		m_Scene = std::make_unique<Scene>("GITest scene");
		m_SceneAnchor = m_Scene->CreateEntity("Anchor");
		m_SceneAnchor.AddComponent<Transform3DComponent>().Position = k_SceneOffset - k_VolumeLocal;
		m_SceneVolume = m_Scene->CreateEntity("GI volume");
		m_SceneVolume.AddComponent<Transform3DComponent>().Position = k_VolumeLocal;
		GIVolumeComponent& volume = m_SceneVolume.AddComponent<GIVolumeComponent>(GIVolumeComponent(glm::vec3(4.0f, 3.0f, 4.0f), glm::vec3(1.0f)));
		ConfigureVolume(volume);
		m_SceneVolume.SetParent(m_SceneAnchor, false);

		m_SceneRoom = m_Scene->CreateEntity("Room");
		m_SceneRoom.AddComponent<Transform3DComponent>();
		m_SceneRoom.AddComponent<MeshRendererComponent>(MeshRendererComponent(m_Room, k_BaseColor)).Static = true;
		m_SceneRoom.SetParent(m_SceneVolume, false);

		Entity moving = m_Scene->CreateEntity("Dynamic crate");
		moving.AddComponent<Transform3DComponent>().Position = k_SceneOffset;
		moving.AddComponent<MeshRendererComponent>(MeshRendererComponent(m_Room, k_BaseColor));

		Entity far = m_Scene->CreateEntity("Far crate");
		far.AddComponent<Transform3DComponent>().Position = k_SceneOffset + glm::vec3(200.0f, 0.0f, 0.0f);
		far.AddComponent<MeshRendererComponent>(MeshRendererComponent(m_Room, k_BaseColor)).Static = true;

		DirectionalLightComponent& sun = m_Scene->CreateEntity("Sun").AddComponent<DirectionalLightComponent>();
		sun.Direction = k_SunA;
		sun.Color = glm::vec3(1.0f);
		sun.Intensity = k_SunIntensity;
		sun.CastShadows = true;
		AmbientLightComponent& ambient = m_Scene->CreateEntity("Ambient").AddComponent<AmbientLightComponent>();
		ambient.Color = glm::vec3(1.0f);
		ambient.Intensity = k_AmbientGrey;

		GIBake bake;
		const bool baked = bake.Start(*m_Scene, m_SceneVolume) && bake.Run() && bake.GetResult();
		const IrradianceVolumeData* result = bake.GetResult();
		const bool same = baked && result->Counts == m_Baked.Counts && result->LocalOrigin == m_Baked.LocalOrigin && result->Spacing == m_Baked.Spacing
			&& result->Channels.size() == m_Baked.Channels.size() && result->ProbeState == m_Baked.ProbeState && result->ChannelSh == m_Baked.ChannelSh
			&& result->Visibility == m_Baked.Visibility && result->NormalBias == m_Baked.NormalBias && result->ViewBias == m_Baked.ViewBias;
		Check(same, std::format("GI 8a: GIBake on the scene's static room at an offset bakes the direct baker's probes bit for bit (state {}, error '{}')",
			static_cast<int>(bake.GetState()), bake.GetError()));
		if (!baked)
			return;

		m_SceneBake = *result;
		m_SceneData = IrradianceVolume::Create(*result);
		m_SceneVolume.GetComponent<GIVolumeComponent>().Data = m_SceneData;

		const bool fresh = !m_Scene->IsGlobalIlluminationStale(m_SceneVolume);
		m_SceneRoom.GetComponent<Transform3DComponent>().Position.x += 0.5f;
		const bool movedMesh = m_Scene->IsGlobalIlluminationStale(m_SceneVolume);
		m_SceneRoom.GetComponent<Transform3DComponent>().Position.x -= 0.5f;
		m_SceneVolume.GetComponent<Transform3DComponent>().Position += glm::vec3(3.0f, 1.0f, -2.0f);
		const bool movedVolume = !m_Scene->IsGlobalIlluminationStale(m_SceneVolume);
		m_SceneVolume.GetComponent<Transform3DComponent>().Position = k_VolumeLocal;
		far.GetComponent<Transform3DComponent>().Position.x += 5.0f;
		const bool movedFar = !m_Scene->IsGlobalIlluminationStale(m_SceneVolume);
		far.GetComponent<Transform3DComponent>().Position.x -= 5.0f;
		m_SceneVolume.GetComponent<GIVolumeComponent>().Bake.Seed = 12;
		const bool newSeed = m_Scene->IsGlobalIlluminationStale(m_SceneVolume);
		m_SceneVolume.GetComponent<GIVolumeComponent>().Bake.Seed = 11;
		m_SceneRoom.GetComponent<MeshRendererComponent>().Color = glm::vec4(0.5f, 0.9f, 0.9f, 1.0f);
		const bool recoloured = m_Scene->IsGlobalIlluminationStale(m_SceneVolume);
		m_SceneRoom.GetComponent<MeshRendererComponent>().Color = k_BaseColor;
		const bool restored = !m_Scene->IsGlobalIlluminationStale(m_SceneVolume);
		const glm::vec3 roomPosition = m_SceneRoom.GetComponent<Transform3DComponent>().Position;
		m_SceneRoom.GetComponent<Transform3DComponent>().Position.x = std::nextafter(std::nextafter(roomPosition.x, 1.0e6f), 1.0e6f);
		m_SceneRoom.GetComponent<MeshRendererComponent>().Color.r = std::nextafter(k_BaseColor.r, 2.0f);
		const bool lastBitsFresh = !m_Scene->IsGlobalIlluminationStale(m_SceneVolume);
		m_SceneRoom.GetComponent<Transform3DComponent>().Position = roomPosition;
		m_SceneRoom.GetComponent<MeshRendererComponent>().Color = k_BaseColor;

		Scene reordered("GITest reordered scene");
		Entity dummy = reordered.CreateEntity("Dummy");
		Entity room2 = reordered.CreateEntity("Room");
		room2.AddComponent<Transform3DComponent>();
		room2.AddComponent<MeshRendererComponent>(MeshRendererComponent(m_Room, k_BaseColor)).Static = true;
		Entity far2 = reordered.CreateEntity("Far crate");
		far2.AddComponent<Transform3DComponent>().Position = k_SceneOffset + glm::vec3(200.0f, 0.0f, 0.0f);
		far2.AddComponent<MeshRendererComponent>(MeshRendererComponent(m_Room, k_BaseColor)).Static = true;
		Entity volume2 = reordered.CreateEntity("GI volume");
		volume2.AddComponent<Transform3DComponent>().Position = k_SceneOffset;
		ConfigureVolume(volume2.AddComponent<GIVolumeComponent>(GIVolumeComponent(glm::vec3(4.0f, 3.0f, 4.0f), glm::vec3(1.0f))));
		room2.SetParent(volume2, false);
		reordered.DestroyEntity(dummy);
		volume2.GetComponent<GIVolumeComponent>().Data = m_SceneData;
		const bool orderFresh = !reordered.IsGlobalIlluminationStale(volume2);

		Check(fresh && movedMesh && movedVolume && movedFar && newSeed && recoloured && restored && lastBitsFresh && orderFresh,
			std::format("GI 8b: staleness follows the baked meshes and settings, not the volume's own placement, a mesh far outside it, last-bit float changes or the creation order (fresh {}, moved mesh {}, moved volume fresh {}, moved far mesh fresh {}, new seed {}, recoloured {}, restored {}, last bits fresh {}, other order fresh {})",
				fresh, movedMesh, movedVolume, movedFar, newSeed, recoloured, restored, lastBitsFresh, orderFresh));

		m_PbrScene = std::make_unique<Scene>("GITest PBR scene");
		m_PbrVolume = m_PbrScene->CreateEntity("GI volume");
		m_PbrVolume.AddComponent<Transform3DComponent>().Position = k_PbrOffset;
		ConfigureVolume(m_PbrVolume.AddComponent<GIVolumeComponent>(GIVolumeComponent(glm::vec3(4.0f, 3.0f, 4.0f), glm::vec3(1.0f))));
		m_AlbedoMap = Texture::CreateFromData(1, 1, k_AlbedoTexel, TextureFormat::RGBA8_UNORM, "GITest albedo");
		m_MetallicRoughnessMap = Texture::CreateFromData(1, 1, k_MetallicRoughnessTexel, TextureFormat::RGBA8_UNORM, "GITest metallic roughness");
		m_PbrMaterial = m_Renderer->CreatePbrMaterial(PbrMaterialParams()
			.SetMaterial(MaterialParams().SetDebugName("GITest_PbrBake"))
			.SetBaseColor(k_PbrBase)
			.SetMetallic(0.5f)
			.SetEmissive(glm::vec3(0.2f, 0.1f, 0.0f))
			.SetEmissiveStrength(2.0f)
			.SetAlbedoMap(m_AlbedoMap)
			.SetMetallicRoughnessMap(m_MetallicRoughnessMap));
		Entity pbrRoom = m_PbrScene->CreateEntity("Room");
		pbrRoom.AddComponent<Transform3DComponent>();
		MeshRendererComponent& pbrMesh = pbrRoom.AddComponent<MeshRendererComponent>(MeshRendererComponent(m_Room, k_PbrMeshColor));
		pbrMesh.Material = m_PbrMaterial;
		pbrMesh.Static = true;
		pbrRoom.SetParent(m_PbrVolume, false);
		m_PbrFrames = 0;
		m_PbrPending = m_PbrBake.Start(*m_PbrScene, m_PbrVolume);
		if (!m_PbrPending)
			Check(false, std::format("GI 8e: GIBake starts on the textured PBR room ({})", m_PbrBake.GetError()));
	}

	Renderer3D::Statistics GlobalIlluminationTest::RenderOffset(Framebuffer* target, bool viaScene)
	{
		Framebuffer* previous = Renderer::GetRenderTarget();
		Renderer::SetRenderTarget(target);
		m_Renderer->BeginScene(m_ViewProjection * glm::translate(glm::mat4(1.0f), -k_SceneOffset));
		m_Renderer->Clear(glm::vec4(0.04f, 0.05f, 0.07f, 1.0f));
		if (viaScene)
		{
			m_Scene->SubmitLights(*m_Renderer, false);
		}
		else
		{
			m_Renderer->SetAmbientLight(glm::vec3(k_AmbientGrey), 1.0f);
			DirectionalLight light;
			light.Direction = k_SunA;
			light.Color = glm::vec3(1.0f);
			light.Intensity = k_SunIntensity;
			light.CastShadows = true;
			m_Renderer->SubmitLight(light);
			m_Renderer->SubmitIrradianceVolume(m_Volume, k_SceneOffset);
		}
		m_Renderer->SubmitMesh(m_Room, glm::translate(glm::mat4(1.0f), k_SceneOffset), glm::vec4(1.0f), m_Material);
		m_Renderer->EndScene();
		Renderer::SetRenderTarget(previous);
		return m_Renderer->GetStatistics();
	}

	void GlobalIlluminationTest::StepScene()
	{
		if (!m_SceneData)
			return;
		m_Stats[12] = RenderOffset(m_Targets[9], false);
		m_SceneCompose[0] = Access::GIComposeData(*m_Renderer);
		m_Stats[13] = RenderOffset(m_Targets[10], true);
		m_SceneCompose[1] = Access::GIComposeData(*m_Renderer);
		ReadTarget(9, m_Targets[9]);
		ReadTarget(10, m_Targets[10]);
	}

	void GlobalIlluminationTest::StepSceneCheck()
	{
		if (!m_SceneData)
			return;
		Check(m_Stats[13].GIVolumes == 1 && m_Stats[13].GIProbes == m_ProbeCount && !m_SceneCompose[1].empty() && m_SceneCompose[0] == m_SceneCompose[1],
			std::format("GI 8c: Scene::SubmitLights submits the GIVolumeComponent at its world position and composes what SubmitIrradianceVolume does (volumes {}, probes {}, compose bytes {} and {})",
				m_Stats[13].GIVolumes, m_Stats[13].GIProbes, m_SceneCompose[0].size(), m_SceneCompose[1].size()));
		Check(SameBytes(m_Pixels[9], m_Pixels[10]), "GI 8d: the scene-driven volume renders the same bytes as the direct one");
	}

	void GlobalIlluminationTest::CheckPlainPbr()
	{
		Scene scene("GITest plain PBR scene");
		Entity volume = scene.CreateEntity("GI volume");
		volume.AddComponent<Transform3DComponent>().Position = k_SceneOffset;
		ConfigureVolume(volume.AddComponent<GIVolumeComponent>(GIVolumeComponent(glm::vec3(4.0f, 3.0f, 4.0f), glm::vec3(1.0f))));
		m_PlainMaterial = m_Renderer->CreatePbrMaterial(PbrMaterialParams()
			.SetMaterial(MaterialParams().SetDebugName("GITest_PbrPlain"))
			.SetBaseColor(k_PbrBase)
			.SetMetallic(0.5f)
			.SetEmissive(glm::vec3(0.2f, 0.1f, 0.0f)));
		Entity room = scene.CreateEntity("Room");
		room.AddComponent<Transform3DComponent>();
		MeshRendererComponent& mesh = room.AddComponent<MeshRendererComponent>(MeshRendererComponent(m_Room, k_PbrMeshColor));
		mesh.Material = m_PlainMaterial;
		mesh.Static = true;
		room.SetParent(volume, false);

		GIBake bake;
		const bool started = bake.Start(scene, volume);
		const bool ran = started && bake.Run();
		Check(started && ran && bake.GetState() == GIBakeState::Done && bake.GetResult(),
			std::format("GI 8f: a PBR room with no textures started inside a frame bakes inside one Run(), reading back no placeholder texture (started {}, ran {}, state {}, error '{}')",
				started, ran, static_cast<int>(bake.GetState()), bake.GetError()));
	}

	void GlobalIlluminationTest::StepPbrBake()
	{
		if (!m_PbrPending)
			return;
		const bool finished = m_PbrBake.Step(50.0);
		++m_PbrFrames;
		if (finished && m_PbrBake.GetState() == GIBakeState::Done)
		{
			m_PbrPending = false;
			CheckPbrBake();
		}
		else if (finished || m_PbrFrames >= k_PbrBakeFrames)
		{
			m_PbrPending = false;
			Check(false, std::format("GI 8e: the textured PBR room bakes within {} frames (state {}, frames {}, error '{}')",
				k_PbrBakeFrames, static_cast<int>(m_PbrBake.GetState()), m_PbrFrames, m_PbrBake.GetError()));
		}
	}

	void GlobalIlluminationTest::CheckPbrBake()
	{
		TexturePixels albedoPixels;
		albedoPixels.Width = 1;
		albedoPixels.Height = 1;
		albedoPixels.Format = TextureFormat::RGBA8_UNORM;
		albedoPixels.Data.assign(k_AlbedoTexel, k_AlbedoTexel + 4);
		TexturePixels mrPixels = albedoPixels;
		mrPixels.Data.assign(k_MetallicRoughnessTexel, k_MetallicRoughnessTexel + 4);

		glm::dvec3 sum(0.0);
		sum += glm::dvec3(GI::SrgbToLinear(glm::vec3(albedoPixels.GetPixel(0, 0))));
		const glm::vec3 albedoAverage = glm::vec3(sum);
		const float mrBlue = mrPixels.GetPixel(0, 0).z;
		const float metallic = std::clamp(0.5f * mrBlue, 0.0f, 1.0f);

		glm::vec3 albedo = GI::SrgbToLinear(glm::vec3(k_PbrMeshColor));
		albedo *= glm::vec3(k_PbrBase);
		albedo *= (1.0f - metallic);
		albedo *= albedoAverage;
		const glm::vec3 emission = glm::vec3(0.2f, 0.1f, 0.0f) * 2.0f;

		GI::BakeMesh room = BuildRoom();
		room.Albedo = albedo;
		room.Emission = emission;
		GI::BakeInput input = DirectInput();
		input.Meshes.push_back(room);
		GI::Baker baker;
		const bool began = baker.Begin(std::move(input));
		if (began)
			baker.Run();
		const IrradianceVolumeData* result = m_PbrBake.GetResult();
		const bool ready = began && baker.IsDone() && result;
		const IrradianceVolumeData* direct = ready ? &baker.GetResult() : nullptr;
		const bool same = ready && result->ProbeState == direct->ProbeState && result->ChannelSh == direct->ChannelSh && result->Visibility == direct->Visibility;
		double worst = 0.0;
		if (ready && !same && result->ChannelSh.size() == direct->ChannelSh.size())
		{
			for (size_t i = 0; i < result->ChannelSh.size(); ++i)
				worst = (std::max)(worst, std::abs(static_cast<double>(result->ChannelSh[i]) - static_cast<double>(direct->ChannelSh[i])));
		}
		if (!same)
			DE_INFO("GI 8e measured: max abs ChannelSh difference {:.9f}; scene albedo expected ({:.9f} {:.9f} {:.9f}), emission ({:.4f} {:.4f} {:.4f}); metallic {:.6f}, albedo average ({:.9f} {:.9f} {:.9f})",
				worst, albedo.x, albedo.y, albedo.z, emission.x, emission.y, emission.z, metallic, albedoAverage.x, albedoAverage.y, albedoAverage.z);
		Check(same, std::format("GI 8e: a textured PBR room bakes to the direct baker's probes with the gather formula's albedo and emission (began {}, frames {}, albedo {:.6f} {:.6f} {:.6f})",
			began, m_PbrFrames, albedo.x, albedo.y, albedo.z));
		if (same)
			CheckAssetVolume(*result);
	}

	void GlobalIlluminationTest::CheckAssetVolume(const IrradianceVolumeData& second)
	{
		AssetManager& assets = Application::Get().GetAssetManager();
		const std::filesystem::path directory = TestTempDirectory("gi-volume");
		const std::filesystem::path dgi = directory / FileSystem::PathFromUtf8("room.dgi");
		const std::filesystem::path scenePath = directory / FileSystem::PathFromUtf8("scene.json");
		std::error_code ec;

		const bool saved = m_SceneBake.IsValid() && m_SceneBake.Save(dgi);
		const AssetHandle handle = saved ? assets.Load(dgi) : AssetHandle();
		IrradianceVolume* asset = saved ? assets.GetIrradianceVolume(handle) : nullptr;
		Check(asset && asset->GetData().Counts == m_SceneBake.Counts && assets.FindHandle<IrradianceVolume>(asset) == handle,
			std::format("GI 8g: a saved .dgi loads through the AssetManager with the baked counts and FindHandle finds it again (saved {}, loaded {})", saved, asset != nullptr));
		if (!asset)
		{
			std::filesystem::remove_all(directory, ec);
			return;
		}

		SceneResources resources(&assets, &Application::Get().GetAudioEngine());
		Scene source("GITest asset scene");
		Entity volume = source.CreateEntity("GI volume");
		volume.AddComponent<Transform3DComponent>();
		volume.AddComponent<GIVolumeComponent>(GIVolumeComponent(glm::vec3(4.0f, 3.0f, 4.0f), glm::vec3(1.0f))).Data = asset;
		const bool written = SceneSerializer::Save(source, scenePath, resources);
		const std::string text = ReadText(scenePath);
		Scene loaded("GITest asset scene loaded");
		std::string error;
		const bool read = written && SceneSerializer::Load(loaded, scenePath, resources, &error);
		Entity loadedVolume = read ? loaded.GetEntityByUUID(volume.GetUUID()) : Entity();
		IrradianceVolume* loadedData = loadedVolume && loadedVolume.HasComponent<GIVolumeComponent>() ? loadedVolume.GetComponent<GIVolumeComponent>().Data : nullptr;
		Check(written && text.find("asset:") != std::string::npos && read && loadedData == asset,
			std::format("GI 8g: a scene file keeps the volume as an asset: reference and loads the same object (written {}, asset ref {}, read {}, same {}, error '{}')",
				written, text.find("asset:") != std::string::npos, read, loadedData == asset, error));

		const uint64_t id = asset->GetId();
		const uint64_t generation = asset->GetGeneration();
		const bool rewritten = second.Save(dgi);
		const bool reloaded = rewritten && assets.Reload(handle);
		Check(reloaded && assets.GetIrradianceVolume(handle) == asset && asset->GetId() == id && asset->GetGeneration() != generation && asset->GetData().ProbeState == second.ProbeState,
			std::format("GI 8g: Reload keeps the pointer and id, bumps the generation and swaps in the new probes (rewritten {}, reloaded {}, generation {} to {})",
				rewritten, reloaded, generation, asset->GetGeneration()));

		assets.Remove(handle);
		std::filesystem::remove_all(directory, ec);
	}

	void GlobalIlluminationTest::CheckCompose(size_t slot, const std::vector<uint8_t>& composeBytes, const std::string& label, uint32_t volumeSlot, uint32_t firstProbe, uint32_t totalProbes)
	{
		if (totalProbes == 0)
			totalProbes = m_ProbeCount;
		const size_t expectedBytes = static_cast<size_t>(totalProbes) * sizeof(GI::ComposedProbe);
		if (m_Probes[slot].size() != expectedBytes || composeBytes.size() != sizeof(GI::ComposeData))
		{
			Check(false, std::format("{} reads back {} bytes of {} and the compose data holds {} of {}", label, m_Probes[slot].size(), expectedBytes, composeBytes.size(), sizeof(GI::ComposeData)));
			return;
		}

		GI::ComposeData compose;
		std::memcpy(&compose, composeBytes.data(), sizeof(compose));
		const IrradianceVolumeData& data = m_Baked;
		const uint32_t channelCount = static_cast<uint32_t>(data.Channels.size());
		glm::vec3 scales[GI::k_MaxChannels];
		for (uint32_t c = 0; c < channelCount; ++c)
			scales[c] = glm::vec3(compose.Scales[volumeSlot * GI::k_MaxChannels + c]);
		scales[0] *= glm::vec3(compose.Ambient);

		const std::vector<uint32_t> source = GI::BuildSourceWords(data);
		const float* gpu = reinterpret_cast<const float*>(m_Probes[slot].data());
		uint32_t bad = 0;
		uint32_t inactive = 0;
		double worst = 0.0;
		for (uint32_t probe = 0; probe < m_ProbeCount; ++probe)
		{
			const GI::ComposedProbe expected = GI::ComposeProbe(source.data(), m_ProbeCount, channelCount, probe, scales);
			if (expected.C[0].w < 0.0f)
				++inactive;
			bool probeBad = false;
			for (int v = 0; v < static_cast<int>(std::size(expected.C)); ++v)
			{
				for (int k = 0; k < 4; ++k)
				{
					const float want = expected.C[v][k];
					const float got = gpu[(firstProbe + probe) * (sizeof(GI::ComposedProbe) / sizeof(float)) + v * 4 + k];
					const double error = std::abs(static_cast<double>(got) - want);
					worst = std::max(worst, error);
					if (!(error <= 1e-3 + 1e-3 * std::abs(want)))
						probeBad = true;
				}
			}
			bad += probeBad ? 1 : 0;
		}

		const bool sunA = scales[2].r > 0.0f && scales[3].r == 0.0f;
		const bool sunB = scales[3].r > 0.0f && scales[2].r == 0.0f;
		DE_INFO("GI measured: {} compose worst error {:.6f}, {} inactive probes, sun scales {:.3f} {:.3f}", label, worst, inactive, scales[2].r, scales[3].r);
		Check(bad == 0, std::format("{} matches the CPU compose (probes off {} of {}, {} inactive, worst error {:.6f})", label, bad, m_ProbeCount, inactive, worst));
		Check(slot == 0 ? sunA : sunB, std::format("{} lights only its own sun's channel (sun A scale {:.3f}, sun B scale {:.3f})", label, scales[2].r, scales[3].r));
	}

	void GlobalIlluminationTest::StepFeatures()
	{
		m_Stats[14] = RenderScene(*m_Renderer, m_LitMaterial, m_Targets[11], k_SunA, false, m_Material);
		Access::SetGlobalIlluminationEnabled(*m_Renderer, false);
		m_Stats[15] = RenderScene(*m_Renderer, m_LitMaterial, m_Targets[12], k_SunA, true, m_Material);
		Access::SetGlobalIlluminationEnabled(*m_Renderer, true);
		m_Stats[16] = RenderScene(*m_Renderer, m_LitMaterial, m_Targets[13], k_SunA, true, m_Material);

		Access::SetGlobalIlluminationDebugView(*m_Renderer, true);
		for (Material* material : { m_Material, m_LitMaterial })
		{
			const size_t first = material == m_Material ? 14 : 17;
			Material* casters = material == m_Material ? nullptr : m_Material;
			RenderScene(*m_Renderer, material, m_Targets[first], k_SunA, true, casters);
			Access::SetGlobalIlluminationEnabled(*m_Renderer, false);
			RenderScene(*m_Renderer, material, m_Targets[first + 1], k_SunA, true, casters);
			Access::SetGlobalIlluminationEnabled(*m_Renderer, true);
			RenderScene(*m_Renderer, material, m_Targets[first + 2], k_SunA, false, casters);
		}
		Access::SetGlobalIlluminationDebugView(*m_Renderer, false);

		m_Stats[17] = RenderScene(*m_Renderer, m_Material, m_Targets[20], k_SunA, true);
		Access::SetGlobalIlluminationShowProbes(*m_Renderer, true);
		m_Stats[18] = RenderScene(*m_Renderer, m_Material, m_Targets[21], k_SunA, true);
		Access::SetGlobalIlluminationShowProbes(*m_Renderer, false);
		m_DebugCount = Access::GlobalIlluminationDebugCount(*m_Renderer);
		const Access::GIVolumeDebug& debug = Access::GlobalIlluminationDebug(*m_Renderer, 0);
		m_DebugProbes = debug.Probes;
		m_DebugInactive = debug.InactiveProbes;
		m_DebugSunChannels = debug.SunChannels;
		m_DebugBytes = debug.Bytes;

		m_FogScene = true;
		m_Stats[19] = RenderScene(*m_Fog, m_FogBlack, m_Targets[22], k_SunA, true, m_FogView);
		Access::SetGlobalIlluminationEnabled(*m_Fog, false);
		m_Stats[20] = RenderScene(*m_Fog, m_FogBlack, m_Targets[23], k_SunA, true, m_FogView);
		Access::SetGlobalIlluminationEnabled(*m_Fog, true);
		m_Stats[21] = RenderScene(*m_Fog, m_FogBlack, m_Targets[24], k_SunA, false, m_FogView);
		m_FogScene = false;

		for (size_t i = 11; i < k_Targets; ++i)
			ReadTarget(i, m_Targets[i]);
	}

	void GlobalIlluminationTest::StepFeaturesCheck()
	{
		CheckLit();
		CheckGiView();
		CheckProbes();
		CheckFog();
	}

	void GlobalIlluminationTest::CheckLit()
	{
		const float off = LumaAt(m_Pixels[12], m_ViewProjection, k_OpenPoint);
		const float on = LumaAt(m_Pixels[13], m_ViewProjection, k_OpenPoint);
		const float offClosed = LumaAt(m_Pixels[12], m_ViewProjection, k_ClosedPoint);
		const float onClosed = LumaAt(m_Pixels[13], m_ViewProjection, k_ClosedPoint);
		DE_INFO("GI measured: lit open point off {:.5f} on {:.5f}; closed point off {:.5f} on {:.5f}", off, on, offClosed, onClosed);

		Check(m_Stats[14].GIVolumes == 0 && m_Stats[15].GIVolumes == 0 && m_Stats[16].GIVolumes == 1 && SameBytes(m_Pixels[11], m_Pixels[12]),
			std::format("GI 9a: a lit scene with no volume and one with GI disabled render the same bytes (volumes {}, {}, GI scene {})", m_Stats[14].GIVolumes, m_Stats[15].GIVolumes, m_Stats[16].GIVolumes));
		Check(off > 0.0f && on > off * 1.15f,
			std::format("GI 9b: the open half's shadowed floor of a lit material is brighter with GI than with the ambient colour (on {:.4f}, off {:.4f}, x{:.2f})", on, off, off > 0.0f ? on / off : 0.0f));
		Check(onClosed >= 0.0f && onClosed <= offClosed && onClosed < 0.5f * on,
			std::format("GI 9c: the lit closed half's floor is not brighter with GI and stays under half the open point (on {:.4f}, off {:.4f}, open point on {:.4f})", onClosed, offClosed, on));
	}

	void GlobalIlluminationTest::CheckGiView()
	{
		struct View
		{
			const char* Label;
			char Letter;
			char SmoothLetter;
			size_t Normal;
			size_t On;
			size_t Disabled;
			size_t NoVolume;
		};
		for (const View& view : { View{ "PBR", 'a', 'g', 2, 14, 15, 16 }, View{ "lit", 'd', 'h', 13, 17, 18, 19 } })
		{
			const float normal = LumaAt(m_Pixels[view.Normal], m_ViewProjection, k_LitPoint);
			const float sunlit = LumaAt(m_Pixels[view.On], m_ViewProjection, k_LitPoint);
			const float open = LumaAt(m_Pixels[view.On], m_ViewProjection, k_OpenPoint);
			const float closed = LumaAt(m_Pixels[view.On], m_ViewProjection, k_ClosedPoint);
			const float flatOpen = LumaAt(m_Pixels[view.Disabled], m_ViewProjection, k_OpenPoint);
			const float flatClosed = LumaAt(m_Pixels[view.Disabled], m_ViewProjection, k_ClosedPoint);
			DE_INFO("GI measured: {} GI-only view sunlit point {:.5f} (normal render {:.5f}), open {:.5f}, closed {:.5f}; GI disabled open {:.5f}, closed {:.5f}",
				view.Label, sunlit, normal, open, closed, flatOpen, flatClosed);

			Check(sunlit >= 0.0f && normal > 0.0f && sunlit < 0.5f * normal,
				std::format("GI 10{}: the {} GI-only view of a directly sunlit floor point reads far below its normal render (view {:.4f}, normal {:.4f})", view.Letter, view.Label, sunlit, normal));
			Check(closed >= 0.0f && open > 2.0f * closed && open > flatOpen,
				std::format("GI 10{}: the {} GI-only view keeps the open half above the closed half and above the flat ambient (open {:.4f}, closed {:.4f}, flat {:.4f})", static_cast<char>(view.Letter + 1), view.Label, open, closed, flatOpen));
			Check(std::abs(sunlit - open) <= 0.25f * open,
				std::format("GI 10{}: the {} GI-only view reads the sunlit and the open floor alike, so a bright wall patch does not ring (sunlit {:.4f}, open {:.4f})", view.SmoothLetter, view.Label, sunlit, open));
			Check(SameBytes(m_Pixels[view.Disabled], m_Pixels[view.NoVolume]) && !SameBytes(m_Pixels[view.On], m_Pixels[view.Disabled])
					&& std::abs(flatOpen - flatClosed) <= 0.02f * flatOpen && std::abs(flatOpen - k_AmbientGrey) <= 0.02f,
				std::format("GI 10{}: the {} GI-only view with GI disabled equals the one with no volume and shows the flat ambient colour (open {:.4f}, closed {:.4f}, ambient {:.2f})",
					static_cast<char>(view.Letter + 2), view.Label, flatOpen, flatClosed, k_AmbientGrey));
		}
	}

	void GlobalIlluminationTest::CheckProbes()
	{
		const TexturePixels& off = m_Pixels[20];
		const TexturePixels& on = m_Pixels[21];
		Check(m_Stats[18].DrawCalls == m_Stats[17].DrawCalls + 1 && !off.Data.empty() && !SameBytes(off, on),
			std::format("GI 11a: the probe spheres add exactly one draw call and change the image (draw calls {} on, {} off)", m_Stats[18].DrawCalls, m_Stats[17].DrawCalls));

		uint32_t cpuInactive = 0;
		for (size_t i = 3; i < m_Baked.ProbeState.size(); i += 4)
		{
			const uint16_t visibility = m_Baked.ProbeState[i];
			if ((visibility & 0x8000u) && (visibility & 0x7FFFu))
				++cpuInactive;
		}
		Check(m_DebugCount == 1 && m_DebugProbes == m_ProbeCount && m_DebugInactive == cpuInactive && m_DebugSunChannels == 2 && m_DebugBytes > 0,
			std::format("GI 11b: the volume's debug record matches the bake (volumes {}, probes {} of {}, inactive {} of {}, sun channels {}, {} bytes)",
				m_DebugCount, m_DebugProbes, m_ProbeCount, m_DebugInactive, cpuInactive, m_DebugSunChannels, m_DebugBytes));

		const size_t expectedBytes = static_cast<size_t>(m_ProbeCount) * sizeof(GI::ComposedProbe);
		if (m_Probes[0].size() != expectedBytes || on.Data.empty())
		{
			Check(false, std::format("GI 11c: the probe readback holds {} bytes of {}", m_Probes[0].size(), expectedBytes));
			return;
		}
		const float* gpu = reinterpret_cast<const float*>(m_Probes[0].data());
		uint32_t active = 0;
		uint32_t activeChanged = 0;
		uint32_t inactive = 0;
		uint32_t inactiveRed = 0;
		for (uint32_t probe = 0; probe < m_ProbeCount; ++probe)
		{
			const float* record = gpu + static_cast<size_t>(probe) * (sizeof(GI::ComposedProbe) / sizeof(float));
			const glm::uvec3 counts = m_Baked.Counts;
			const glm::vec3 coords(static_cast<float>(probe % counts.x), static_cast<float>((probe / counts.x) % counts.y), static_cast<float>(probe / (counts.x * counts.y)));
			const glm::vec3 centre = m_Baked.LocalOrigin + coords * m_Baked.Spacing + glm::vec3(record[7], record[11], record[15]);
			const glm::vec3 a = PixelAt(on, m_ViewProjection, centre);
			const glm::vec3 b = PixelAt(off, m_ViewProjection, centre);
			const glm::vec3 delta = glm::abs(a - b);
			const bool changed = std::max(delta.x, std::max(delta.y, delta.z)) > 0.05f;
			if (record[3] < 0.0f)
			{
				++inactive;
				inactiveRed += (changed && a.r > 0.6f && a.g < 0.25f && a.b < 0.25f) ? 1 : 0;
			}
			else
			{
				++active;
				activeChanged += changed ? 1 : 0;
			}
		}
		DE_INFO("GI measured: probe spheres change {} of {} active probe centres; {} of {} inactive probes are red", activeChanged, active, inactiveRed, inactive);
		Check(inactive == cpuInactive && activeChanged * 4 >= active && active > 0,
			std::format("GI 11c: the image differs from the probes-off image at a quarter or more of the active probe centres, the rest hidden by walls (changed {} of {}, inactive probes {} of {})", activeChanged, active, inactive, cpuInactive));
		if (inactive > 0)
			Check(inactiveRed > 0, std::format("GI 11d: an inactive probe's sphere is red (red {} of {} inactive)", inactiveRed, inactive));
	}

	void GlobalIlluminationTest::CheckFog()
	{
		const float onOpen = LumaAt(m_Pixels[22], m_ViewProjection, k_OpenPoint);
		const float offOpen = LumaAt(m_Pixels[23], m_ViewProjection, k_OpenPoint);
		const float onClosed = LumaAt(m_Pixels[22], m_ViewProjection, k_ClosedPoint);
		const float offClosed = LumaAt(m_Pixels[23], m_ViewProjection, k_ClosedPoint);
		DE_INFO("GI measured: fog over the open point on {:.5f} off {:.5f}; over the closed point on {:.5f} off {:.5f}", onOpen, offOpen, onClosed, offClosed);

		Check(m_Stats[19].Volumetrics && m_Stats[19].GIVolumes == 1 && m_Stats[20].GIVolumes == 0 && m_Stats[21].GIVolumes == 0 && offOpen > 0.0f && offClosed > 0.0f,
			std::format("GI 12a: the fog scenes draw volumetric fog (volumetrics {}, volumes {}, {}, {}, flat fog {:.4f}, {:.4f})",
				m_Stats[19].Volumetrics, m_Stats[19].GIVolumes, m_Stats[20].GIVolumes, m_Stats[21].GIVolumes, offOpen, offClosed));
		Check(SameBytes(m_Pixels[23], m_Pixels[24]),
			"GI 12b: a fog scene with no volume and one with GI disabled render the same bytes");
		Check(onOpen > offOpen * 1.03f,
			std::format("GI 12c: the fog over the open half is brighter with GI than with the flat ambient (on {:.4f}, off {:.4f}, x{:.3f})", onOpen, offOpen, offOpen > 0.0f ? onOpen / offOpen : 0.0f));
		Check(onClosed < offClosed * 0.97f,
			std::format("GI 12d: the fog over the closed half is darker with GI than with the flat ambient (on {:.4f}, off {:.4f}, x{:.3f})", onClosed, offClosed, offClosed > 0.0f ? onClosed / offClosed : 0.0f));
	}

	void GlobalIlluminationTest::Cleanup()
	{
		m_Alive.reset();
		m_Steps.clear();
		for (Framebuffer*& target : m_Targets)
			DestroyAndDelete(target);
		for (Framebuffer*& tile : m_Tiles)
			DestroyAndDelete(tile);
		DestroyAndDelete(m_LitMaterial);
		DestroyAndDelete(m_ViewLit);
		DestroyAndDelete(m_FogBlack);
		DestroyAndDelete(m_FogView);
		DestroyAndDelete(m_Material);
		DestroyAndDelete(m_ViewMaterial);
		DestroyAndDelete(m_RegrowMaterial);
		DestroyAndDelete(m_Room);
		DestroyAndDelete(m_RoomFront);
		DestroyAndDelete(m_RoomBack);
		m_Scene.reset();
		m_SceneVolume = {};
		m_SceneRoom = {};
		m_SceneAnchor = {};
		m_PbrBake.Cancel();
		m_PbrPending = false;
		m_PbrScene.reset();
		m_PbrVolume = {};
		DestroyAndDelete(m_PbrMaterial);
		DestroyAndDelete(m_PlainMaterial);
		DestroyAndDelete(m_AlbedoMap);
		DestroyAndDelete(m_MetallicRoughnessMap);
		for (IrradianceVolume** volume : { &m_Volume, &m_Volume2, &m_Big, &m_SceneData })
		{
			delete *volume;
			*volume = nullptr;
		}
		for (Renderer3D** renderer : { &m_Renderer, &m_View, &m_Regrow, &m_Fog })
		{
			if (*renderer)
			{
				(*renderer)->Shutdown();
				delete *renderer;
				*renderer = nullptr;
			}
		}
		m_Checks.clear();
	}

	void GlobalIlluminationTest::Resize(uint32_t width, uint32_t height)
	{
		m_AspectRatio = static_cast<float>(width) / static_cast<float>(height);
	}

	void GlobalIlluminationTest::ImGuiRender()
	{
		ImGui::TextWrapped("Irradiance volume in a split room, sun A, eight tiles. Top row: PBR with GI, PBR with flat ambient, lit with GI, GI-only view (PBR). Bottom row: GI-only view (lit), probe spheres (red = inactive), fog with GI, fog with flat ambient. The checks render off-screen.");
		GraphicsTest::ImGuiRender();

		ImGui::Separator();
		for (const CheckResult& result : m_Checks)
			ImGui::TextColored(result.Passed ? ImVec4(0.4f, 1.0f, 0.4f, 1.0f) : ImVec4(1.0f, 0.4f, 0.4f, 1.0f), "%s %s", result.Passed ? "PASS" : "FAIL", result.Name.c_str());
	}

}
