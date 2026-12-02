#include "ThroughputTest.h"

#include "DingoEngine/Graphics/RendererBackend.h"

#include <imgui.h>

#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <format>
#include <limits>

namespace
{
	using namespace Dingo;

	using Clock = std::chrono::steady_clock;
	using Mode = ThroughputTest::Mode;

	constexpr uint32_t k_DefaultCount = 10000;
	constexpr uint32_t k_DefaultSkinnedCount = 64;
	constexpr uint32_t k_WarmupFrames = 120;
	constexpr uint32_t k_MeasuredFrames = 600;
	constexpr uint32_t k_VisibilitySamples = 30;
	constexpr float k_Step = 1.0f / 60.0f;

	constexpr float k_CellSize = 2.0f;
	// Floor tiles stop short of each other: tiles that touch share edges whose pixels both can cover
	// at the same depth, and those go to whichever draws first, which static batching changes.
	constexpr float k_FloorTileSize = k_CellSize - 0.02f;
	constexpr uint32_t k_RoomCells = 10;
	constexpr float k_FloorChance = 0.45f;
	constexpr float k_UniqueChance = 0.55f;

	// The lap of mixed and shadow, relative to the layout's side: a circle at 0.3 of it, seeing
	// 0.5 of it ahead, which keeps about a tenth of the entities in view.
	constexpr uint32_t k_LapFrames = 1200;
	constexpr float k_LapRadius = 0.3f;
	constexpr float k_ViewDistance = 0.5f;
	constexpr float k_FlyHeight = 3.5f;

	constexpr const char* k_FoxPath = "assets/models/Fox/Fox.gltf";
	constexpr const char* k_FoxClip = "Walk";
	constexpr float k_FoxLength = 1.6f;
	constexpr float k_FoxSpacing = 2.2f;

	constexpr uint32_t k_ShadowLights = 8;

	constexpr int32_t k_CullCheckWidth = 640;
	constexpr int32_t k_CullCheckHeight = 360;
	constexpr uint32_t k_MaxRepeatDraws = 15;
	constexpr uint64_t k_MaxSkinnedPassBreaks = 4;
	constexpr uint64_t k_MaxInstancedPassBreaks = 8;
	constexpr uint32_t k_MinCulledPercent = 85;
	constexpr uint32_t k_CullSamples = 8;

	enum Prop : int32_t { Crate, Pillar, Torch, Rock, Barrel, PropCount };
	constexpr float k_CrateSize = 0.9f;
	constexpr float k_RockHeight = 0.7f;

	const char* ModeName(Mode mode)
	{
		switch (mode)
		{
			case Mode::Static:  return "static";
			case Mode::Repeat:  return "repeat";
			case Mode::Mixed:   return "mixed";
			case Mode::Skinned: return "skinned";
			case Mode::Shadow:  return "shadow";
		}
		return "?";
	}

	bool IsLap(Mode mode) { return mode == Mode::Mixed || mode == Mode::Shadow; }

	double Milliseconds(Clock::time_point from, Clock::time_point to)
	{
		return std::chrono::duration<double, std::milli>(to - from).count();
	}

	// SplitMix64, so every standard library builds the same layout from a seed (<random>'s
	// distributions are implementation-defined).
	class Random
	{
	public:
		explicit Random(uint64_t seed) : m_State(seed) {}

		uint64_t Next()
		{
			uint64_t z = (m_State += 0x9E3779B97F4A7C15ull);
			z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
			z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
			return z ^ (z >> 31);
		}

		float Float() { return static_cast<float>(Next() >> 40) * (1.0f / 16777216.0f); }
		float Range(float low, float high) { return low + (high - low) * Float(); }
		uint32_t Below(uint32_t count) { return static_cast<uint32_t>(Next() % count); }

	private:
		uint64_t m_State;
	};

	class Fnv1a
	{
	public:
		template<typename T>
		void Add(const T& value)
		{
			const unsigned char* bytes = reinterpret_cast<const unsigned char*>(&value);
			for (size_t i = 0; i < sizeof(T); ++i)
				m_Hash = (m_Hash ^ bytes[i]) * 1099511628211ull;
		}

		uint64_t Get() const { return m_Hash; }

	private:
		uint64_t m_Hash = 1469598103934665603ull;
	};

	uint32_t GridColumns(uint32_t count)
	{
		return (std::max)(1u, static_cast<uint32_t>(std::ceil(std::sqrt(static_cast<double>(count)))));
	}

	glm::vec4 RandomColor(Random& random)
	{
		const float r = random.Range(0.35f, 0.95f);
		const float g = random.Range(0.35f, 0.95f);
		const float b = random.Range(0.35f, 0.95f);
		return { r, g, b, 1.0f };
	}

	ThroughputTest::Prism RandomPrism(Random& random)
	{
		ThroughputTest::Prism prism;
		prism.Sides = 3 + random.Below(7);
		prism.BottomRadius = random.Range(0.3f, 0.85f);
		prism.TopRadius = random.Range(0.1f, 0.85f);
		prism.Height = random.Range(0.4f, 2.2f);
		prism.Twist = random.Range(0.0f, glm::pi<float>() / static_cast<float>(prism.Sides));
		return prism;
	}

	void SetProp(ThroughputTest::Placement& placement, int32_t prop)
	{
		placement.Prop = prop;
		if (prop == Crate)
			placement.Position.y = 0.5f * k_CrateSize;
		else if (prop == Rock)
		{
			placement.Scale = { 1.0f, k_RockHeight, 1.0f };
			placement.Position.y = 0.5f * k_RockHeight;
		}
	}

	ThroughputTest::Layout GenerateLayout(Mode mode, uint32_t count, uint64_t seed)
	{
		ThroughputTest::Layout layout;
		layout.Placements.reserve(count);
		Random random(seed);

		const uint32_t columns = GridColumns(count);
		const uint32_t rows = (count + columns - 1) / columns;
		const float spacing = mode == Mode::Skinned ? k_FoxSpacing : k_CellSize;
		for (uint32_t i = 0; i < count; ++i)
		{
			const uint32_t column = i % columns;
			const uint32_t row = i / columns;

			ThroughputTest::Placement placement;
			placement.Position = { (static_cast<float>(column) - 0.5f * static_cast<float>(columns - 1)) * spacing, 0.0f,
				(static_cast<float>(row) - 0.5f * static_cast<float>(rows - 1)) * spacing };
			placement.Yaw = random.Range(0.0f, glm::two_pi<float>());
			placement.Color = RandomColor(random);

			switch (mode)
			{
				case Mode::Static:
					placement.Unique = static_cast<uint32_t>(layout.Prisms.size());
					layout.Prisms.push_back(RandomPrism(random));
					break;

				case Mode::Repeat:
					SetProp(placement, static_cast<int32_t>(random.Below(PropCount)));
					break;

				case Mode::Mixed:
				case Mode::Shadow:
				{
					const bool wallColumn = column % k_RoomCells == 0;
					const bool wallRow = row % k_RoomCells == 0;
					const bool door = (wallColumn && row % k_RoomCells == k_RoomCells / 2) || (wallRow && column % k_RoomCells == k_RoomCells / 2);
					const float roll = random.Float();
					if ((wallColumn || wallRow) && !door)
						SetProp(placement, Pillar);
					else if (roll < k_FloorChance)
					{
						placement.Prop = Crate;
						placement.Yaw = 0.0f;
						placement.Scale = { k_FloorTileSize / k_CrateSize, 0.1f / k_CrateSize, k_FloorTileSize / k_CrateSize };
						placement.Position.y = -0.05f;
					}
					else if (random.Float() < k_UniqueChance)
					{
						placement.Unique = static_cast<uint32_t>(layout.Prisms.size());
						layout.Prisms.push_back(RandomPrism(random));
					}
					else
					{
						constexpr int32_t clutter[] = { Crate, Torch, Rock, Barrel };
						SetProp(placement, clutter[random.Below(4)]);
					}
					break;
				}

				case Mode::Skinned:
					break;
			}
			layout.Placements.push_back(placement);
		}
		return layout;
	}

	uint64_t HashLayout(const ThroughputTest::Layout& layout)
	{
		Fnv1a hash;
		for (const ThroughputTest::Placement& placement : layout.Placements)
		{
			hash.Add(placement.Position);
			hash.Add(placement.Yaw);
			hash.Add(placement.Scale);
			hash.Add(placement.Color);
			hash.Add(placement.Prop);
			hash.Add(placement.Unique);
		}
		for (const ThroughputTest::Prism& prism : layout.Prisms)
		{
			hash.Add(prism.Sides);
			hash.Add(prism.BottomRadius);
			hash.Add(prism.TopRadius);
			hash.Add(prism.Height);
			hash.Add(prism.Twist);
		}
		return hash.Get();
	}

	void HashTransform(Fnv1a& hash, const Transform3DComponent& transform)
	{
		hash.Add(transform.Position);
		hash.Add(transform.Rotation);
		hash.Add(transform.Scale);
	}

	// A convex face, flat shaded and counter-clockwise seen from outside.
	void AddFace(std::vector<MeshVertex>& vertices, std::vector<uint32_t>& indices, std::vector<glm::vec3> corners, const glm::vec3& outward)
	{
		glm::vec3 normal = glm::cross(corners[1] - corners[0], corners[2] - corners[0]);
		if (glm::dot(normal, outward) < 0.0f)
		{
			std::reverse(corners.begin(), corners.end());
			normal = -normal;
		}
		normal = glm::normalize(normal);

		const uint32_t base = static_cast<uint32_t>(vertices.size());
		for (const glm::vec3& corner : corners)
			vertices.push_back({ corner, normal, { corner.x + corner.z, corner.y } });
		for (uint32_t i = 1; i + 1 < corners.size(); ++i)
			indices.insert(indices.end(), { base, base + i, base + i + 1 });
	}

	Mesh* BuildPrism(const ThroughputTest::Prism& prism)
	{
		std::vector<MeshVertex> vertices;
		std::vector<uint32_t> indices;
		std::vector<glm::vec3> bottom(prism.Sides);
		std::vector<glm::vec3> top(prism.Sides);
		for (uint32_t i = 0; i < prism.Sides; ++i)
		{
			const float angle = glm::two_pi<float>() * static_cast<float>(i) / static_cast<float>(prism.Sides);
			bottom[i] = { prism.BottomRadius * std::cos(angle), 0.0f, prism.BottomRadius * std::sin(angle) };
			top[i] = { prism.TopRadius * std::cos(angle + prism.Twist), prism.Height, prism.TopRadius * std::sin(angle + prism.Twist) };
		}

		for (uint32_t i = 0; i < prism.Sides; ++i)
		{
			const uint32_t next = (i + 1) % prism.Sides;
			const glm::vec3 middle = 0.25f * (bottom[i] + bottom[next] + top[i] + top[next]);
			AddFace(vertices, indices, { bottom[i], bottom[next], top[next], top[i] }, glm::vec3(middle.x, 0.0f, middle.z));
		}
		AddFace(vertices, indices, bottom, { 0.0f, -1.0f, 0.0f });
		AddFace(vertices, indices, top, { 0.0f, 1.0f, 0.0f });
		return Mesh::Create(vertices, indices);
	}

	std::string TimerKey(const char* name)
	{
		std::string key;
		for (const char* c = name; c && *c; ++c)
			key += std::isalnum(static_cast<unsigned char>(*c)) ? static_cast<char>(std::tolower(static_cast<unsigned char>(*c))) : '_';
		return key;
	}
}

namespace Dingo
{

	void ThroughputTest::ReadArgs()
	{
		m_ArgsRead = true;
		const ApplicationCommandLineArgs& args = Application::Get().GetCommandLineArgs();
		if (auto mode = args.Get("throughput"))
		{
			m_Mode = *mode == "repeat" ? Mode::Repeat : *mode == "mixed" ? Mode::Mixed
				: *mode == "skinned" ? Mode::Skinned : *mode == "shadow" ? Mode::Shadow : Mode::Static;
		}
		if (auto count = args.Get("count"))
			m_Count = static_cast<uint32_t>((std::max)(1l, std::strtol(std::string(*count).c_str(), nullptr, 10)));
		if (auto seed = args.Get("seed"))
			m_Seed = std::strtoull(std::string(*seed).c_str(), nullptr, 10);
		m_Perf = args.Get("perf").has_value();
		if (auto instancing = args.Get("instancing"))
			m_Instancing = *instancing != "off";
		m_Static = args.Get("static").has_value();
		if (auto interval = args.Get("cascade-interval"))
			m_CascadeInterval = static_cast<uint32_t>((std::max)(0l, std::strtol(std::string(*interval).c_str(), nullptr, 10)));
		m_FoxRow = args.Get("fox-row").has_value();
		if (auto culling = args.Get("animator-culling"))
			m_AnimatorCulling = *culling == "pause" ? AnimatorCullingMode::PauseWhenCulled
				: *culling == "reduce" ? AnimatorCullingMode::ReduceWhenCulled : AnimatorCullingMode::AlwaysAnimate;
		if (auto frame = args.Get("frame"))
			m_HeldFrame = static_cast<int64_t>(std::strtoll(std::string(*frame).c_str(), nullptr, 10));
		if (auto frame = args.Get("cull-freeze"))
			m_CullFreezeFrame = static_cast<int64_t>(std::strtoll(std::string(*frame).c_str(), nullptr, 10));
	}

	void ThroughputTest::Initialize()
	{
		if (!m_ArgsRead)
			ReadArgs();
		if (m_Count == 0)
			m_Count = m_Mode == Mode::Skinned ? k_DefaultSkinnedCount : k_DefaultCount;

		m_Checks.clear();
		m_ChecksDone = false;
		m_EdgeChecksDone = false;
		m_Frame = 0;
		m_WasInstancing = Application::Get().GetRenderer3D().IsInstancingEnabled();
		Application::Get().GetRenderer3D().SetInstancingEnabled(m_Instancing);
		m_PerfFrames = 0;
		m_PerfDone = false;
		m_PerfFrameMs = m_PerfUpdateMs = m_PerfRenderEntitiesMs = m_PerfEndSceneMs = m_PerfDraws = m_PerfVertices = 0.0;
		m_PerfDropped = 0;
		m_PerfGpuMs.clear();
		m_PerfResult.clear();

		if (m_Mode == Mode::Skinned)
		{
			m_Fox = Model::LoadFromFile(k_FoxPath);
			Check(m_Fox && m_Fox->IsSkinned() && m_Fox->FindAnimation(k_FoxClip), "Fox.gltf loads with a skeleton and its Walk clip");
			if (!m_Fox || !m_Fox->IsSkinned())
				return;

			glm::vec3 minBounds((std::numeric_limits<float>::max)());
			glm::vec3 maxBounds((std::numeric_limits<float>::lowest)());
			for (const SubMesh& submesh : m_Fox->GetSubMeshes())
			{
				minBounds = (glm::min)(minBounds, submesh.Mesh->GetBoundsMin());
				maxBounds = (glm::max)(maxBounds, submesh.Mesh->GetBoundsMax());
			}
			const glm::vec3 extent = maxBounds - minBounds;
			const glm::vec3 center = 0.5f * (minBounds + maxBounds);
			m_FoxScale = k_FoxLength / (std::max)({ extent.x, extent.y, extent.z });
			m_FoxOffset = -glm::vec3(center.x, minBounds.y, center.z) * m_FoxScale;
			m_FoxSubMeshes = static_cast<uint32_t>(m_Fox->GetSubMeshes().size());

			m_FoxMaterial = Application::Get().GetRenderer3D().CreateLitMaterial(MaterialParams().SetDebugName("ThroughputFox"));
			for (const SubMesh& submesh : m_Fox->GetSubMeshes())
			{
				if (submesh.Mesh->HasSkin() && submesh.DiffuseTexture)
				{
					m_FoxMaterial->SetTexture(0, submesh.DiffuseTexture);
					break;
				}
			}
		}

		BuildScene();
	}

	void ThroughputTest::BuildScene()
	{
		const Clock::time_point start = Clock::now();
		m_Layout = GenerateLayout(m_Mode, m_Count, m_Seed);
		m_LayoutHash = HashLayout(m_Layout);
		m_Extent = static_cast<float>(GridColumns(m_Count)) * (m_Mode == Mode::Skinned ? k_FoxSpacing : k_CellSize);

		if (m_Mode != Mode::Static && m_Mode != Mode::Skinned)
		{
			m_Props.resize(PropCount);
			m_Props[Crate] = Mesh::CreateBox(k_CrateSize, k_CrateSize, k_CrateSize);
			m_Props[Pillar] = BuildPrism({ 8, 0.35f, 0.3f, 3.0f, 0.0f });
			m_Props[Torch] = BuildPrism({ 6, 0.08f, 0.14f, 1.6f, 0.0f });
			m_Props[Rock] = Mesh::CreateSphere(0.5f, 6, 8);
			m_Props[Barrel] = BuildPrism({ 12, 0.4f, 0.4f, 1.0f, 0.0f });
		}
		if (m_Mode != Mode::Skinned && !m_PropMaterial)
		{
			// One-sided, which the closed props allow: a lit material's back faces tie its front faces in
			// depth along every silhouette, and a GPU may keep either, so two-sided views of the same
			// scene could differ by a pixel from run to run (#224).
			Renderer3D& renderer = Application::Get().GetRenderer3D();
			m_PropMaterial = Material::Create(MaterialParams().SetDebugName("ThroughputProps").SetShader(renderer.GetDefaultMaterial()->GetShader()));
			m_PropMaterial->SetTexture(0, Renderer::GetWhiteTexture());
			m_PropMaterial->SetSampler(0, Renderer::GetClampSampler());
		}
		m_UniqueMeshes.reserve(m_Layout.Prisms.size());
		for (const Prism& prism : m_Layout.Prisms)
			m_UniqueMeshes.push_back(BuildPrism(prism));

		m_Scene = new Scene("Throughput Test");
		m_Renderables.reserve(m_Layout.Placements.size());
		for (const Placement& placement : m_Layout.Placements)
		{
			Entity entity = m_Scene->CreateEntity();
			entity.AddComponent<Transform3DComponent>(MakeTransform(placement));
			if (m_Mode == Mode::Skinned)
			{
				if (m_Fox)
				{
					entity.AddComponent<SkinnedMeshRendererComponent>(SkinnedMeshRendererComponent(m_Fox, placement.Color)).Material = m_FoxMaterial;
					entity.AddComponent<AnimatorComponent>(AnimatorComponent(k_FoxClip)).CullingMode = m_AnimatorCulling;
				}
			}
			else
			{
				Mesh* mesh = placement.Prop >= 0 ? m_Props[placement.Prop] : m_UniqueMeshes[placement.Unique];
				MeshRendererComponent& meshRenderer = entity.AddComponent<MeshRendererComponent>(MeshRendererComponent(mesh, placement.Color));
				meshRenderer.Material = m_PropMaterial;
				meshRenderer.Static = m_Static;
			}
			m_Renderables.push_back(entity);
		}

		if (m_Mode == Mode::Shadow)
		{
			Entity sun = m_Scene->CreateEntity("Sun");
			DirectionalLightComponent& light = sun.AddComponent<DirectionalLightComponent>();
			light.Intensity = 1.0f - 0.35f;
			light.CastShadows = true;
			light.ShadowCascadeUpdateInterval = m_CascadeInterval;
			sun.AddComponent<AmbientLightComponent>(AmbientLightComponent(glm::vec3(1.0f), 0.35f));
			const float radius = k_LapRadius * m_Extent;
			for (uint32_t i = 0; i < k_ShadowLights; ++i)
			{
				const float angle = glm::two_pi<float>() * (static_cast<float>(i) + 0.5f) / static_cast<float>(k_ShadowLights);
				Entity light = m_Scene->CreateEntity(std::format("Lamp {}", i));
				light.AddComponent<Transform3DComponent>(Transform3DComponent({ radius * std::cos(angle), 3.0f, radius * std::sin(angle) }));
				PointLightComponent& point = light.AddComponent<PointLightComponent>(PointLightComponent({ 1.0f, 0.75f, 0.45f }, 2.0f, 12.0f));
				point.CastShadows = true;
			}
		}

		m_Scene->OnStart();

		if (m_Mode == Mode::Skinned)
		{
			// Out of step, so the crowd doesn't march in unison.
			for (size_t i = 0; i < m_Renderables.size(); ++i)
			{
				if (Animator* animator = m_Scene->GetAnimator(m_Renderables[i]))
				{
					animator->SetTime(0.137f * static_cast<float>(i));
					animator->Update(0.0f);
				}
			}
		}

		PlaceCamera(m_Camera, 0);
		DE_INFO("[Throughput] mode={} count={} seed={} layout=0x{:016x} unique_meshes={} built in {:.1f} ms", ModeName(m_Mode), m_Count, m_Seed,
			m_LayoutHash, m_UniqueMeshes.size(), Milliseconds(start, Clock::now()));
	}

	Transform3DComponent ThroughputTest::MakeTransform(const Placement& placement) const
	{
		const glm::quat rotation = glm::angleAxis(placement.Yaw, glm::vec3(0.0f, 1.0f, 0.0f));
		Transform3DComponent transform(placement.Position, placement.Scale);
		transform.Rotation = rotation;
		if (m_Mode == Mode::Skinned)
		{
			transform.Position += rotation * m_FoxOffset;
			transform.Scale *= m_FoxScale;
		}
		return transform;
	}

	void ThroughputTest::PlaceCamera(PerspectiveCamera& camera, uint64_t frame) const
	{
		if (IsLap(m_Mode))
		{
			const float angle = glm::two_pi<float>() * static_cast<float>(frame % k_LapFrames) / static_cast<float>(k_LapFrames);
			const float radius = k_LapRadius * m_Extent;
			const glm::vec3 position(radius * std::cos(angle), k_FlyHeight, radius * std::sin(angle));
			const glm::vec3 ahead(-std::sin(angle), 0.0f, std::cos(angle));
			camera.SetClip(0.1f, k_ViewDistance * m_Extent);
			camera.SetPosition(position);
			camera.SetTarget(position + 10.0f * ahead - glm::vec3(0.0f, 2.0f, 0.0f));
			return;
		}

		const float half = 0.5f * m_Extent;
		camera.SetClip(0.1f, 4.0f * m_Extent + 50.0f);
		if (m_Mode == Mode::Skinned && m_FoxRow)
		{
			camera.SetPosition({ 0.0f, 1.5f, 0.0f });
			camera.SetTarget({ m_Extent, 0.5f, 0.2f * m_Extent });
			return;
		}
		camera.SetPosition({ -0.9f * half - 2.0f, 1.1f * half + 1.5f, 1.4f * half + 2.5f });
		camera.SetTarget(glm::vec3(0.0f));
	}

	float ThroughputTest::EstimateVisiblePercent() const
	{
		if (m_Layout.Placements.empty())
			return 0.0f;

		PerspectiveCamera camera = m_Camera;
		uint64_t inView = 0;
		for (uint32_t sample = 0; sample < k_VisibilitySamples; ++sample)
		{
			PlaceCamera(camera, k_WarmupFrames + sample * k_MeasuredFrames / k_VisibilitySamples);
			const glm::mat4& viewProjection = camera.GetViewProjectionMatrix();
			for (const Placement& placement : m_Layout.Placements)
			{
				const glm::vec4 clip = viewProjection * glm::vec4(placement.Position, 1.0f);
				inView += std::abs(clip.x) <= clip.w && std::abs(clip.y) <= clip.w && clip.z >= 0.0f && clip.z <= clip.w;
			}
		}
		return 100.0f * static_cast<float>(inView) / static_cast<float>(k_VisibilitySamples * m_Layout.Placements.size());
	}

	uint64_t ThroughputTest::UploadPassBreaks()
	{
		const Internal::CommandList* list = Internal::RendererBackend::TryGetRecordingCommandList();
		return list ? list->GetUploadPassBreaks() : 0;
	}

	void ThroughputTest::Update(float deltaTime)
	{
		Renderer3D& renderer = Application::Get().GetRenderer3D();
		PlaceCamera(m_Camera, m_HeldFrame >= 0 ? static_cast<uint64_t>(m_HeldFrame) : m_Frame);
		if (m_CullFreezeFrame >= 0 && m_Frame == static_cast<uint64_t>(m_CullFreezeFrame))
			renderer.SetCullingFrozen(true);

		renderer.BeginScene(m_Camera);
		renderer.Clear(m_ClearColor);
		if (!m_Scene)
		{
			renderer.EndScene();
			return;
		}

		const Clock::time_point updateStart = Clock::now();
		m_Scene->OnUpdate(k_Step);
		const Clock::time_point updateEnd = Clock::now();
		m_Scene->SubmitLights(renderer);
		const Clock::time_point renderStart = Clock::now();
		m_Scene->RenderEntities3D(renderer);
		const Clock::time_point endSceneStart = Clock::now();
		const uint64_t passBreaksBefore = UploadPassBreaks();
		renderer.EndScene();
		m_PassBreaks = UploadPassBreaks() - passBreaksBefore;
		const Clock::time_point endSceneEnd = Clock::now();

		const bool skipped = Renderer::IsFrameSkipped();
		if (!skipped)
		{
			m_LastStats = renderer.GetStatistics();
			if (!m_ChecksDone)
				RunChecks(m_LastStats);
			else if (!m_EdgeChecksDone)
			{
				m_EdgeChecksDone = true;
				RunCullingEdgeChecks();
				RunSceneMemoChecks();
			}

			const double renderMs = Milliseconds(renderStart, endSceneStart);
			const double endSceneMs = Milliseconds(endSceneStart, endSceneEnd);
			m_RollingFrameMs += (1000.0 * deltaTime - m_RollingFrameMs) * 0.05;
			m_RollingRenderMs += (renderMs - m_RollingRenderMs) * 0.05;
			m_RollingEndSceneMs += (endSceneMs - m_RollingEndSceneMs) * 0.05;
			if (m_Perf && !m_PerfDone && m_Frame >= k_WarmupFrames)
				RecordPerf(deltaTime, Milliseconds(updateStart, updateEnd), renderMs, endSceneMs, m_LastStats);
		}
		++m_Frame;
	}

	void ThroughputTest::RunChecks(const Renderer3D::Statistics& stats)
	{
		m_ChecksDone = true;

		uint32_t renderables = 0;
		m_Scene->ForEachEntity([&renderables](Entity entity)
		{
			renderables += entity.HasComponent<MeshRendererComponent>() || entity.HasComponent<SkinnedMeshRendererComponent>() ? 1u : 0u;
		});
		Check(renderables == m_Count, std::format("{} {}: the scene holds {} renderable entities", m_Count, ModeName(m_Mode), m_Count));

		Check(stats.DroppedMeshes == 0, std::format("no mesh dropped (DroppedMeshes {})", stats.DroppedMeshes));
		if (m_Mode == Mode::Skinned)
		{
			// A fox with every mesh culled takes nothing of the budget, so the foxes left decide how many drop.
			const uint32_t budget = Application::Get().GetRenderer3D().GetSkinnedInstanceBudget();
			const uint32_t live = m_Count - stats.CulledSkinned / m_FoxSubMeshes;
			const uint32_t expectedDropped = (live > budget ? live - budget : 0u) * m_FoxSubMeshes;
			Check(stats.CulledSkinned % m_FoxSubMeshes == 0 && stats.DroppedSkinnedDraws == expectedDropped && stats.SkinnedDraws + stats.DroppedSkinnedDraws + stats.CulledSkinned == m_Count * m_FoxSubMeshes,
				std::format("{} foxes: {} skinned draws, {} dropped past MaxSkinnedInstances ({}), {} culled", m_Count, stats.SkinnedDraws, stats.DroppedSkinnedDraws, budget, stats.CulledSkinned));
			// A material's uniform block is written at its first draw of a frame; nothing is written per instance.
			Check(m_PassBreaks <= k_MaxSkinnedPassBreaks, std::format("{} foxes: {} buffer writes between draws of one pass ({} skinned draws)", m_Count, m_PassBreaks, stats.SkinnedDraws));
		}
		else
		{
			Check(stats.SubmittedMeshes == m_Count, std::format("every entity's mesh reaches a batch ({} of {})", stats.SubmittedMeshes, m_Count));
			// Only a material's first draw of a frame writes its uniform block; each instanced draw pushes its
			// first record. Writing it instead broke the 10 instanced shadow draws' pass 9 more times.
			if (m_Mode == Mode::Repeat || m_Mode == Mode::Shadow)
				Check(m_PassBreaks <= k_MaxInstancedPassBreaks, std::format("{} {}: {} buffer writes between draws of one pass ({} instanced draws, {} instanced shadow draws)",
					m_Count, ModeName(m_Mode), m_PassBreaks, stats.InstancedDraws, stats.InstancedShadowDraws));
		}
		// Baked cells cull by range and never instance; RunStaticChecks holds them to these pictures.
		SetStatic(false);
		RunDepthTieCheck();
		RunCullingChecks();
		RunInstancingChecks();
		SetStatic(m_Static);
		RunStaticChecks();
		if (m_Mode == Mode::Repeat && Application::Get().GetRenderer3D().IsInstancingEnabled())
			Check(stats.DrawCalls <= k_MaxRepeatDraws, std::format("{} repeated props take at most {} draws ({} draws, {} meshes instanced)", m_Count, k_MaxRepeatDraws, stats.DrawCalls, stats.InstancedMeshes));

		const uint64_t again = HashLayout(GenerateLayout(m_Mode, m_Count, m_Seed));
		Check(again == m_LayoutHash, std::format("the same seed builds the same layout (0x{:016x})", m_LayoutHash));

		Fnv1a expected;
		Fnv1a built;
		for (size_t i = 0; i < m_Renderables.size(); ++i)
		{
			HashTransform(expected, MakeTransform(m_Layout.Placements[i]));
			HashTransform(built, m_Renderables[i].GetComponent<Transform3DComponent>());
		}
		Check(built.Get() == expected.Get(),
			std::format("the entities' transforms are the layout's (0x{:016x})", built.Get()));
	}

	void ThroughputTest::RunDepthTieCheck()
	{
		if (!m_PropMaterial)
			return;

		if (!m_TieMaterial)
		{
			MaterialParams params = m_PropMaterial->GetParams();
			m_TieMaterial = Material::Create(params.SetDebugName("ThroughputPropsLessEqual").SetDepthCompare(DepthCompare::LessEqual));
			m_TieMaterial->SetTexture(0, Renderer::GetWhiteTexture());
			m_TieMaterial->SetSampler(0, Renderer::GetClampSampler());
		}
		for (int i = 0; i < 2; ++i)
		{
			if (!m_TieTargets[i])
				m_TieTargets[i] = Framebuffer::Create(FramebufferParams()
					.SetDebugName(i == 0 ? "ThroughputTieLess" : "ThroughputTieLessEqual")
					.SetWidth(k_CullCheckWidth)
					.SetHeight(k_CullCheckHeight)
					.SetEnableDepth(true)
					.AddAttachment({ TextureFormat::RGBA8_UNORM }));
		}

		PerspectiveCamera camera = m_Camera;
		camera.SetAspectRatio(static_cast<float>(k_CullCheckWidth) / static_cast<float>(k_CullCheckHeight));
		PlaceCamera(camera, m_HeldFrame >= 0 ? static_cast<uint64_t>(m_HeldFrame) : m_Frame);
		// Past the far plane D3D clamps depth to 1, which LessEqual passes and Less doesn't, and the lap's
		// view ends inside the layout.
		camera.SetClip(0.1f, 4.0f * m_Extent + 50.0f);

		for (int i = 0; i < 2; ++i)
		{
			for (Entity entity : m_Renderables)
				entity.GetComponent<MeshRendererComponent>().Material = i == 0 ? m_PropMaterial : m_TieMaterial;
			RenderView(m_TieTargets[i], camera);
		}
		for (Entity entity : m_Renderables)
			entity.GetComponent<MeshRendererComponent>().Material = m_PropMaterial;

		const std::weak_ptr<int> alive = m_Alive;
		m_TieTargets[0]->GetAttachment(0)->ReadPixels([this, alive](const TexturePixels& pixels)
		{
			if (!alive.expired())
				m_LessPixels = pixels.Data;
		});
		m_TieTargets[1]->GetAttachment(0)->ReadPixels([this, alive](const TexturePixels& pixels)
		{
			if (alive.expired())
				return;
			size_t differing = 0;
			for (size_t i = 0; i < pixels.Data.size() && i < m_LessPixels.size(); i += 4)
				differing += std::memcmp(&pixels.Data[i], &m_LessPixels[i], 4) != 0 ? 1 : 0;
			Check(!pixels.Data.empty() && pixels.Data.size() == m_LessPixels.size() && differing == 0,
				std::format("no visible fragment of the view ties another in depth, so draw order can't change the exact comparisons (Less and LessEqual differ in {} of {} px)",
					differing, pixels.Data.size() / 4));
		});
	}

	void ThroughputTest::RunCullingChecks()
	{
		Renderer3D& renderer = Application::Get().GetRenderer3D();
		// The skinned budget is the frame's, shared by the view and both check scenes; past it, culling
		// frees instances for others, which is meant to change the picture.
		if (m_Mode == Mode::Skinned && 3 * m_Count > renderer.GetSkinnedInstanceBudget())
		{
			DE_INFO("[Throughput] {} foxes: the culling check needs --count={} or fewer, the budget's third", m_Count, renderer.GetSkinnedInstanceBudget() / 3);
			return;
		}

		for (int i = 0; i < 2; ++i)
		{
			if (!m_CullTargets[i])
				m_CullTargets[i] = Framebuffer::Create(FramebufferParams()
					.SetDebugName(i == 0 ? "ThroughputCullOff" : "ThroughputCullOn")
					.SetWidth(k_CullCheckWidth)
					.SetHeight(k_CullCheckHeight)
					.SetEnableDepth(true)
					.AddAttachment({ TextureFormat::RGBA8_UNORM }));
		}

		PerspectiveCamera camera = m_Camera;
		camera.SetAspectRatio(static_cast<float>(k_CullCheckWidth) / static_cast<float>(k_CullCheckHeight));
		PlaceCamera(camera, m_HeldFrame >= 0 ? static_cast<uint64_t>(m_HeldFrame) : m_Frame);
		if (m_Mode == Mode::Skinned)
		{
			// The overview sees every fox; from among them, looking along a row, half are behind the camera.
			camera.SetPosition({ 0.0f, 1.5f, 0.0f });
			camera.SetTarget({ m_Extent, 0.5f, 0.2f * m_Extent });
		}

		const bool wasCulling = renderer.IsCullingEnabled();
		Framebuffer* previous = Renderer::GetRenderTarget();
		Renderer3D::Statistics stats[2];
		for (int i = 0; i < 2; ++i)
		{
			renderer.SetCullingEnabled(i == 1);
			Renderer::SetRenderTarget(m_CullTargets[i]);
			renderer.BeginScene(camera);
			renderer.Clear(m_ClearColor);
			m_Scene->SubmitLights(renderer);
			m_Scene->RenderEntities3D(renderer);
			renderer.EndScene();
			stats[i] = renderer.GetStatistics();
		}
		Renderer::SetRenderTarget(previous);
		renderer.SetCullingEnabled(wasCulling);

		const uint32_t culled = stats[1].CulledMeshes + stats[1].CulledSkinned;
		Check(stats[0].CulledMeshes + stats[0].CulledSkinned + stats[0].CulledCasters == 0, "with culling off, nothing is culled");
		Check(culled > 0, std::format("the view compared culls something ({} culled)", culled));
		if (m_Mode == Mode::Skinned)
			Check(stats[1].CulledSkinned > 0 && stats[1].SkinnedDraws > 0, std::format("a view along a row culls the foxes behind it ({} culled, {} drawn)", stats[1].CulledSkinned, stats[1].SkinnedDraws));
		if (m_Mode == Mode::Shadow)
			Check(stats[1].CulledCasters > 0 && stats[1].ShadowCasters > 0, std::format("casters reaching no shadow view are culled ({} culled, {} drawn into the atlas)", stats[1].CulledCasters, stats[1].ShadowCasters));

		const std::weak_ptr<int> alive = m_Alive;
		m_CullTargets[0]->GetAttachment(0)->ReadPixels([this, alive](const TexturePixels& pixels)
		{
			if (!alive.expired())
				m_CullOffPixels = pixels.Data;
		});
		m_CullTargets[1]->GetAttachment(0)->ReadPixels([this, alive, culled](const TexturePixels& pixels)
		{
			if (alive.expired())
				return;
			size_t differing = 0;
			for (size_t i = 0; i < pixels.Data.size() && i < m_CullOffPixels.size(); i += 4)
				differing += std::memcmp(&pixels.Data[i], &m_CullOffPixels[i], 4) != 0 ? 1 : 0;
			Check(!pixels.Data.empty() && pixels.Data.size() == m_CullOffPixels.size() && differing == 0,
				std::format("culling ({} meshes) changes no pixel of the view ({} of {} differ)", culled, differing, pixels.Data.size() / 4));
		});

		if (!IsLap(m_Mode))
			return;

		// The target is the lap's average, over the frames visible_pct samples; one frame can sit
		// anywhere around it.
		uint64_t lapCulled = 0;
		Renderer::SetRenderTarget(m_CullTargets[1]);
		for (uint32_t sample = 0; sample < k_CullSamples; ++sample)
		{
			PlaceCamera(camera, k_WarmupFrames + sample * k_MeasuredFrames / k_CullSamples);
			renderer.BeginScene(camera);
			renderer.Clear(m_ClearColor);
			m_Scene->SubmitLights(renderer);
			m_Scene->RenderEntities3D(renderer);
			renderer.EndScene();
			lapCulled += renderer.GetStatistics().CulledMeshes;
		}
		Renderer::SetRenderTarget(previous);
		const double lapPercent = 100.0 * static_cast<double>(lapCulled) / (static_cast<double>(k_CullSamples) * m_Count);
		Check(lapPercent >= k_MinCulledPercent, std::format("over the lap the camera's view culls at least {}% of the meshes ({:.1f}% over {} frames)", k_MinCulledPercent,
			lapPercent, k_CullSamples));
	}

	void ThroughputTest::RunCullingEdgeChecks()
	{
		Renderer3D& renderer = Application::Get().GetRenderer3D();
		for (int i = 0; i < 5; ++i)
		{
			if (!m_EdgeTargets[i])
				m_EdgeTargets[i] = Framebuffer::Create(FramebufferParams()
					.SetDebugName("ThroughputCullEdge")
					.SetWidth(k_CullCheckWidth)
					.SetHeight(k_CullCheckHeight)
					.SetEnableDepth(true)
					.AddAttachment({ TextureFormat::RGBA8_UNORM }));
		}
		if (!m_EdgeMaterials[0])
		{
			m_EdgeMaterials[0] = renderer.CreateLitMaterial(MaterialParams().SetDebugName("ThroughputEdgeOptOut").SetFrustumCulled(false));
			m_EdgeMaterials[1] = renderer.CreateLitMaterial(MaterialParams().SetDebugName("ThroughputEdgeLessOrEqual").SetDepthCompare(DepthCompare::LessEqual));
			m_EdgeMaterials[2] = renderer.CreateLitMaterial(MaterialParams().SetDebugName("ThroughputEdgeNoDepth").SetDepthTest(false));
			m_EdgeMaterials[3] = renderer.CreateLitMaterial(MaterialParams().SetDebugName("ThroughputEdgeTranslucent").SetTranslucent(true));
		}
		Material* const optOut = m_EdgeMaterials[0];
		Material* const lessOrEqual = m_EdgeMaterials[1];
		Material* const noDepth = m_EdgeMaterials[2];
		Material* const translucent = m_EdgeMaterials[3];
		Check(optOut && lessOrEqual && noDepth && translucent, "the culling edge cases' materials are made");
		if (!optOut || !lessOrEqual || !noDepth || !translucent)
			return;

		Mesh* box = Mesh::CreateBox(2.0f, 2.0f, 2.0f);
		auto place = [](const glm::vec3& position, const glm::vec3& scale = glm::vec3(1.0f), float yaw = 0.0f)
		{
			return glm::translate(glm::mat4(1.0f), position) * glm::rotate(glm::mat4(1.0f), yaw, glm::vec3(0.0f, 1.0f, 0.0f)) * glm::scale(glm::mat4(1.0f), scale);
		};
		const glm::vec4 red(0.9f, 0.2f, 0.2f, 1.0f);
		const glm::vec4 green(0.2f, 0.8f, 0.3f, 1.0f);
		const glm::vec4 blue(0.3f, 0.4f, 0.9f, 1.0f);
		const glm::vec4 glass(0.9f, 0.8f, 0.2f, 0.5f);

		// The camera sits at z = 10 and sees x within 7.4 and y within 4.1 at z = 0. The boxes at
		// (-3, -2, 0) and (3, -2, 0) are 9.27 away at their nearest, between the two distances below.
		auto perspective = [&](bool pastDistance)
		{
			renderer.SubmitMesh(box, place({ 0.0f, 0.0f, 0.0f }), red);
			renderer.SubmitMesh(box, place({ 7.2f, 0.0f, 0.0f }, { -1.0f, 1.0f, 1.0f }, 0.3f), green);
			renderer.SubmitMesh(box, place({ -7.2f, 0.0f, 0.0f }, { 1.0f, -1.0f, 1.0f }, 0.6f), blue);
			renderer.SubmitMesh(box, place({ 0.0f, 4.2f, 0.0f }, { -1.0f, -1.0f, -1.0f }, 0.9f), green);
			renderer.SubmitMesh(box, place({ 30.0f, 0.0f, 0.0f }, { -1.0f, 1.0f, 1.0f }), red);
			renderer.SubmitMesh(box, place({ 40.0f, 0.0f, 0.0f }), red, optOut);
			renderer.SubmitMesh(box, place({ -40.0f, 0.0f, 0.0f }), red);
			renderer.SubmitMesh(box, place({ -3.0f, -2.0f, 0.0f }), blue, nullptr, ShadowCasting::On, 1, 9.4f);
			if (pastDistance)
				renderer.SubmitMesh(box, place({ 3.0f, -2.0f, 0.0f }), green, nullptr, ShadowCasting::On, 1, 9.1f);
			renderer.SubmitMesh(box, place({ 0.0f, 0.0f, -150.0f }), red);
			renderer.SubmitMesh(box, place({ -4.0f, 0.0f, -150.0f }), red, lessOrEqual);
			renderer.SubmitMesh(box, place({ 4.0f, 0.0f, -150.0f }), red, noDepth);
			renderer.SubmitMesh(box, place({ 7.0f, 2.0f, 1.0f }), glass, translucent);
			renderer.SubmitMesh(box, place({ 35.0f, 0.0f, 0.0f }), glass, translucent);
		};
		auto orthographic = [&]()
		{
			renderer.SubmitMesh(box, place({ 0.0f, 0.0f, 0.0f }), red);
			renderer.SubmitMesh(box, place({ 7.5f, 0.0f, 0.0f }, { -1.0f, 1.0f, 1.0f }, 0.3f), green);
			renderer.SubmitMesh(box, place({ -8.2f, 4.4f, 0.0f }, glm::vec3(1.0f), 0.7f), blue);
			renderer.SubmitMesh(box, place({ 30.0f, 0.0f, 0.0f }), red);
			renderer.SubmitMesh(box, place({ 0.0f, -20.0f, 0.0f }), red);
			renderer.SubmitMesh(box, place({ -3.0f, -2.0f, 0.0f }), blue, nullptr, ShadowCasting::On, 1, 0.5f);
			renderer.SubmitMesh(box, place({ 40.0f, 0.0f, 0.0f }), red, optOut);
			renderer.SubmitMesh(box, place({ -30.0f, 0.0f, 0.0f }, { -1.0f, -1.0f, -1.0f }), green);
			renderer.SubmitMesh(box, place({ 0.0f, 0.0f, -150.0f }), red);
			renderer.SubmitMesh(box, place({ 2.0f, 1.0f, 20.0f }), blue);
			renderer.SubmitMesh(box, place({ 7.8f, -3.0f, 0.0f }), glass, translucent);
			renderer.SubmitMesh(box, place({ 0.0f, 25.0f, 0.0f }), glass, translucent);
		};

		PerspectiveCamera camera(45.0f, static_cast<float>(k_CullCheckWidth) / static_cast<float>(k_CullCheckHeight), 0.1f, 100.0f);
		camera.SetPosition({ 0.0f, 0.0f, 10.0f });
		camera.SetTarget(glm::vec3(0.0f));
		const glm::mat4 orthoViewProjection = glm::ortho(-8.0f, 8.0f, -4.5f, 4.5f, 0.1f, 100.0f)
			* glm::lookAt(glm::vec3(0.0f, 0.0f, 10.0f), glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f));

		auto images = std::make_shared<std::array<std::vector<uint8_t>, 5>>();
		auto remaining = std::make_shared<int>(5);
		const std::weak_ptr<int> alive = m_Alive;
		auto capture = [&](int slot)
		{
			m_EdgeTargets[slot]->GetAttachment(0)->ReadPixels([this, alive, images, remaining, slot](const TexturePixels& pixels)
			{
				if (alive.expired())
					return;
				(*images)[slot] = pixels.Data;
				if (--*remaining > 0)
					return;

				auto differing = [&images](int a, int b)
				{
					const std::vector<uint8_t>& x = (*images)[a];
					const std::vector<uint8_t>& y = (*images)[b];
					if (x.empty() || x.size() != y.size())
						return ~size_t(0);
					size_t count = 0;
					for (size_t p = 0; p < x.size(); p += 4)
						count += std::memcmp(&x[p], &y[p], 4) != 0 ? 1 : 0;
					return count;
				};
				const size_t total = (*images)[0].size() / 4;
				Check(differing(1, 2) == 0, std::format("culling changes no pixel of the perspective edge cases but the mesh past its CullDistance ({} of {} differ from the scene without it)", differing(1, 2), total));
				Check(differing(0, 1) > 0 && differing(0, 1) != ~size_t(0), std::format("the mesh past its CullDistance is in the view without culling ({} px)", differing(0, 1)));
				Check(differing(3, 4) == 0, std::format("culling changes no pixel of the orthographic edge cases ({} of {} differ)", differing(3, 4), total));
			});
		};

		const bool wasCulling = renderer.IsCullingEnabled();
		Framebuffer* previous = Renderer::GetRenderTarget();
		Renderer3D::Statistics stats[5];
		for (int slot = 0; slot < 5; ++slot)
		{
			renderer.SetCullingEnabled(slot == 1 || slot == 4);
			Renderer::SetRenderTarget(m_EdgeTargets[slot]);
			if (slot < 3)
				renderer.BeginScene(camera);
			else
				renderer.BeginScene(orthoViewProjection);
			renderer.Clear(m_ClearColor);
			if (slot < 3)
				perspective(slot != 2);
			else
				orthographic();
			renderer.EndScene();
			stats[slot] = renderer.GetStatistics();
			capture(slot);
		}
		Renderer::SetRenderTarget(previous);
		renderer.SetCullingEnabled(wasCulling);
		delete box;

		// Left out of the perspective view: the mirrored box and the default box far to its side, the
		// translucent one, the default box past the far plane, and the one past its CullDistance. The
		// box whose material opts out, and those past the far plane whose material can still draw there, stay.
		Check(stats[0].CulledMeshes == 0 && stats[1].CulledMeshes == 5 && stats[2].CulledMeshes == 0,
			std::format("a perspective view culls the boxes outside it, past its far plane and past their CullDistance, and no others ({} culled, {} with culling off, {} with culling off and no mesh past its distance)",
				stats[1].CulledMeshes, stats[0].CulledMeshes, stats[2].CulledMeshes));
		// An orthographic view has no distance to cull by, and its box behind the camera is not left out for the near plane.
		Check(stats[3].CulledMeshes == 0 && stats[4].CulledMeshes == 5,
			std::format("an orthographic view culls the boxes outside it and past its far plane, not by CullDistance ({} culled, {} with culling off)", stats[4].CulledMeshes, stats[3].CulledMeshes));
	}

	// RenderEntities3D reuses an entity's world matrix and bounds from earlier frames while their
	// inputs are unchanged; each change here has to reach the culling in the next frame.
	void ThroughputTest::RunSceneMemoChecks()
	{
		Renderer3D& renderer = Application::Get().GetRenderer3D();
		Mesh* box = Mesh::CreateBox(2.0f, 2.0f, 2.0f);
		std::vector<MeshVertex> farVertices = box->GetVertices();
		for (MeshVertex& vertex : farVertices)
			vertex.Position.x += 40.0f;
		Mesh* farBox = Mesh::Create(farVertices, box->GetIndices());

		PerspectiveCamera camera(45.0f, static_cast<float>(k_CullCheckWidth) / static_cast<float>(k_CullCheckHeight), 0.1f, 100.0f);
		camera.SetPosition({ 0.0f, 0.0f, 10.0f });
		camera.SetTarget(glm::vec3(0.0f));

		Scene scene("Throughput Memo");
		auto add = [&scene, box](const glm::vec3& position)
		{
			Entity entity = scene.CreateEntity();
			entity.AddComponent<Transform3DComponent>(Transform3DComponent(position));
			entity.AddComponent<MeshRendererComponent>(MeshRendererComponent(box, glm::vec4(0.8f, 0.6f, 0.3f, 1.0f)));
			return entity;
		};
		Entity root = add({ 0.0f, 0.0f, 0.0f });
		Entity parent = scene.CreateEntity("Parent");
		parent.AddComponent<Transform3DComponent>(Transform3DComponent());
		Entity child = add({ 0.0f, 2.0f, 0.0f });
		child.SetParent(parent, false);
		Entity swapped = add({ 2.0f, 0.0f, 0.0f });

		const bool wasCulling = renderer.IsCullingEnabled();
		Framebuffer* previous = Renderer::GetRenderTarget();
		renderer.SetCullingEnabled(true);
		Renderer::SetRenderTarget(m_EdgeTargets[1]);
		auto culled = [&]()
		{
			renderer.BeginScene(camera);
			renderer.Clear(m_ClearColor);
			scene.RenderEntities3D(renderer);
			renderer.EndScene();
			return renderer.GetStatistics().CulledMeshes;
		};

		const uint32_t first = culled();
		const uint32_t again = culled();
		root.GetComponent<Transform3DComponent>().Position = { 30.0f, 0.0f, 0.0f };
		parent.GetComponent<Transform3DComponent>().Position = { -40.0f, 0.0f, 0.0f };
		swapped.GetComponent<MeshRendererComponent>().Mesh = farBox;
		const uint32_t moved = culled();
		root.Destroy();
		Entity reused = add({ 0.0f, -2.0f, 0.0f });
		const uint32_t replaced = culled();
		parent.GetComponent<Transform3DComponent>().Rotation = glm::angleAxis(glm::pi<float>(), glm::vec3(0.0f, 1.0f, 0.0f));
		parent.GetComponent<Transform3DComponent>().Position = glm::vec3(0.0f);
		swapped.GetComponent<MeshRendererComponent>().Mesh = box;
		const uint32_t back = culled();
		reused.GetComponent<Transform3DComponent>().Scale = glm::vec3(0.5f, 1.0f, 1.0f);
		reused.GetComponent<Transform3DComponent>().Position = { -30.0f, 0.0f, 0.0f };
		const uint32_t flattened = culled();
		Entity widened = add({ 11.0f, 0.0f, 0.0f });
		Entity turned = add({ 0.0f, 0.0f, 0.0f });
		turned.GetComponent<MeshRendererComponent>().Mesh = farBox;
		const uint32_t added = culled();
		widened.GetComponent<Transform3DComponent>().Scale = glm::vec3(6.0f, 1.0f, 1.0f);
		turned.GetComponent<Transform3DComponent>().Rotation = glm::angleAxis(0.5f * glm::pi<float>(), glm::vec3(0.0f, 1.0f, 0.0f));
		const uint32_t reshaped = culled();

		Renderer::SetRenderTarget(previous);
		renderer.SetCullingEnabled(wasCulling);
		delete farBox;
		delete box;

		Check(first == 0 && again == 0 && moved == 3 && replaced == 2 && back == 0 && flattened == 1 && added == 3 && reshaped == 1,
			std::format("a scene entity's move, scale and turn, its parent's move and turn, a mesh swap and a recycled entity each reach the next frame's culling "
				"({}, {}, {}, {}, {}, {}, {}, {} culled; expected 0, 0, 3, 2, 0, 1, 3, 1)", first, again, moved, replaced, back, flattened, added, reshaped));
	}

	void ThroughputTest::RunInstancingChecks()
	{
		if (m_Mode == Mode::Skinned)
			return;

		Renderer3D& renderer = Application::Get().GetRenderer3D();
		for (int i = 0; i < 2; ++i)
		{
			if (!m_InstanceTargets[i])
				m_InstanceTargets[i] = Framebuffer::Create(FramebufferParams()
					.SetDebugName(i == 0 ? "ThroughputInstancingOff" : "ThroughputInstancingOn")
					.SetWidth(k_CullCheckWidth)
					.SetHeight(k_CullCheckHeight)
					.SetEnableDepth(true)
					.AddAttachment({ TextureFormat::RGBA8_UNORM }));
		}

		PerspectiveCamera camera = m_Camera;
		camera.SetAspectRatio(static_cast<float>(k_CullCheckWidth) / static_cast<float>(k_CullCheckHeight));
		PlaceCamera(camera, m_HeldFrame >= 0 ? static_cast<uint64_t>(m_HeldFrame) : m_Frame);

		const bool wasInstancing = renderer.IsInstancingEnabled();
		Framebuffer* previous = Renderer::GetRenderTarget();
		Renderer3D::Statistics stats[2];
		for (int i = 0; i < 2; ++i)
		{
			renderer.SetInstancingEnabled(i == 1);
			Renderer::SetRenderTarget(m_InstanceTargets[i]);
			renderer.BeginScene(camera);
			renderer.Clear(m_ClearColor);
			m_Scene->SubmitLights(renderer);
			m_Scene->RenderEntities3D(renderer);
			renderer.EndScene();
			stats[i] = renderer.GetStatistics();
		}
		Renderer::SetRenderTarget(previous);
		renderer.SetInstancingEnabled(wasInstancing);

		const bool exact = m_Mode == Mode::Static;
		Check(stats[0].InstancedMeshes == 0 && stats[0].InstancedDraws == 0, "with instancing off, nothing is instanced");
		if (exact)
			Check(stats[1].InstancedMeshes == 0, std::format("distinct meshes are never instanced ({} instanced)", stats[1].InstancedMeshes));
		else
			Check(stats[1].InstancedMeshes > 0 && stats[1].InstancedDraws > 0 && stats[1].VertexCount < stats[0].VertexCount,
				std::format("the repeated props are instanced ({} meshes in {} instanced draws; {} vertices batched, {} without)", stats[1].InstancedMeshes, stats[1].InstancedDraws,
					stats[1].VertexCount, stats[0].VertexCount));
		if (m_Mode == Mode::Shadow)
			Check(stats[1].InstancedShadowDraws > 0 && stats[1].ShadowCasters == stats[0].ShadowCasters,
				std::format("casters are instanced into the atlas too ({} instanced shadow draws, {} casters either way)", stats[1].InstancedShadowDraws, stats[1].ShadowCasters));

		const std::weak_ptr<int> alive = m_Alive;
		m_InstanceTargets[0]->GetAttachment(0)->ReadPixels([this, alive](const TexturePixels& pixels)
		{
			if (!alive.expired())
				m_InstanceOffPixels = pixels.Data;
		});
		const glm::u8vec4 clear = glm::u8vec4(glm::round(glm::clamp(m_ClearColor, 0.0f, 1.0f) * 255.0f));
		m_InstanceTargets[1]->GetAttachment(0)->ReadPixels([this, alive, exact, clear](const TexturePixels& pixels)
		{
			if (alive.expired())
				return;

			auto background = [&clear](const uint8_t* pixel)
			{
				for (int c = 0; c < 3; ++c)
				{
					if (std::abs(static_cast<int>(pixel[c]) - static_cast<int>(clear[c])) > 1)
						return false;
				}
				return true;
			};
			size_t differing = 0;
			size_t coverage = 0;
			int largest = 0;
			const bool sized = !pixels.Data.empty() && pixels.Data.size() == m_InstanceOffPixels.size();
			for (size_t i = 0; sized && i < pixels.Data.size(); i += 4)
			{
				int delta = 0;
				for (int c = 0; c < 4; ++c)
					delta = (std::max)(delta, std::abs(static_cast<int>(pixels.Data[i + c]) - static_cast<int>(m_InstanceOffPixels[i + c])));
				differing += delta > 0 ? 1 : 0;
				largest = (std::max)(largest, delta);
				coverage += background(&pixels.Data[i]) != background(&m_InstanceOffPixels[i]) ? 1 : 0;
			}

			const size_t total = pixels.Data.size() / 4;
			const std::string measured = std::format("{} of {} differ, by at most {}/255, {} change coverage", differing, total, largest, coverage);
			if (exact)
				Check(sized && differing == 0, std::format("instancing changes no pixel of a view with nothing to instance ({})", measured));
			else
				Check(sized && largest <= 2 && differing * 1000 <= total && coverage == 0, std::format("instancing draws the view within tolerance of the CPU batches ({})", measured));
		});
	}

	void ThroughputTest::SetStatic(bool isStatic)
	{
		for (Entity entity : m_Renderables)
		{
			if (entity.HasComponent<MeshRendererComponent>())
				entity.GetComponent<MeshRendererComponent>().Static = isStatic;
		}
	}

	Renderer3D::Statistics ThroughputTest::RenderView(Framebuffer* target, const PerspectiveCamera& camera)
	{
		Renderer3D& renderer = Application::Get().GetRenderer3D();
		Framebuffer* previous = Renderer::GetRenderTarget();
		Renderer::SetRenderTarget(target);
		renderer.BeginScene(camera);
		renderer.Clear(m_ClearColor);
		m_Scene->SubmitLights(renderer);
		m_Scene->RenderEntities3D(renderer);
		renderer.EndScene();
		Renderer::SetRenderTarget(previous);
		return renderer.GetStatistics();
	}

	void ThroughputTest::RunStaticChecks()
	{
		if (m_Mode == Mode::Skinned)
			return;

		Renderer3D& renderer = Application::Get().GetRenderer3D();
		for (int i = 0; i < 5; ++i)
		{
			if (!m_StaticTargets[i])
				m_StaticTargets[i] = Framebuffer::Create(FramebufferParams()
					.SetDebugName("ThroughputStatic")
					.SetWidth(k_CullCheckWidth)
					.SetHeight(k_CullCheckHeight)
					.SetEnableDepth(true)
					.AddAttachment({ TextureFormat::RGBA8_UNORM }));
		}

		PerspectiveCamera camera = m_Camera;
		camera.SetAspectRatio(static_cast<float>(k_CullCheckWidth) / static_cast<float>(k_CullCheckHeight));
		PlaceCamera(camera, m_HeldFrame >= 0 ? static_cast<uint64_t>(m_HeldFrame) : m_Frame);

		// The nearest one, since a farther one can be hidden behind others and move without a pixel changing.
		Entity moving;
		float movingDepth = (std::numeric_limits<float>::max)();
		const glm::mat4 viewProjection = camera.GetViewProjectionMatrix();
		for (size_t i = 0; i < m_Renderables.size(); ++i)
		{
			const glm::vec4 clip = viewProjection * glm::vec4(m_Layout.Placements[i].Position, 1.0f);
			if (clip.w > 2.0f && clip.w < movingDepth && std::abs(clip.x) <= 0.3f * clip.w && std::abs(clip.y) <= 0.3f * clip.w)
			{
				moving = m_Renderables[i];
				movingDepth = clip.w;
			}
		}

		// Baked meshes are never instanced, so the comparison is against the CPU batches.
		const bool wasInstancing = renderer.IsInstancingEnabled();
		renderer.SetInstancingEnabled(false);
		SetStatic(false);
		RenderView(m_StaticTargets[0], camera);
		SetStatic(true);
		const Renderer3D::Statistics baked = RenderView(m_StaticTargets[1], camera);
		const Renderer3D::Statistics again = RenderView(m_StaticTargets[1], camera);
		Check(baked.StaticMeshes == m_Count && baked.StaticCellsBaked > 0 && again.StaticCellsBaked == 0 && again.VertexCount == 0 && again.SubmittedMeshes == m_Count,
			std::format("the scene's static meshes bake once into {} cells and are then drawn without transforming a vertex ({} static, {} baked again, {} vertices)",
				baked.StaticCellsBaked, baked.StaticMeshes, again.StaticCellsBaked, again.VertexCount));
		const bool wasCulling = renderer.IsCullingEnabled();
		renderer.SetCullingEnabled(false);
		const Renderer3D::Statistics unculled = RenderView(m_StaticTargets[4], camera);
		renderer.SetCullingEnabled(wasCulling);
		Check(unculled.CulledMeshes == 0 && again.CulledMeshes > 0, std::format("static cells cull ({} culled, none with culling off)", again.CulledMeshes));

		Renderer3D::Statistics moved;
		Transform3DComponent before;
		if (moving)
		{
			Transform3DComponent& transform = moving.GetComponent<Transform3DComponent>();
			before = transform;
			transform.Position += glm::vec3(0.35f, 0.25f, 0.0f);
			transform.Rotation = glm::angleAxis(0.4f, glm::vec3(0.0f, 1.0f, 0.0f)) * transform.Rotation;
			moved = RenderView(m_StaticTargets[2], camera);
			SetStatic(false);
			RenderView(m_StaticTargets[3], camera);
			transform = before;
		}
		Check(moving && moved.StaticCellsBaked >= 1 && moved.StaticCellsBaked <= 2,
			std::format("a static entity that moves rebakes its cell alone, or the two it moves between ({} baked)", moved.StaticCellsBaked));


		auto images = std::make_shared<std::vector<std::vector<uint8_t>>>(5);
		auto remaining = std::make_shared<int>(5);
		const std::weak_ptr<int> alive = m_Alive;
		for (int i = 0; i < 5; ++i)
		{
			m_StaticTargets[i]->GetAttachment(0)->ReadPixels([this, alive, images, remaining, i](const TexturePixels& pixels)
			{
				if (alive.expired())
					return;
				(*images)[i] = pixels.Data;
				if (--*remaining > 0)
					return;

				auto differing = [](const std::vector<uint8_t>& a, const std::vector<uint8_t>& b)
				{
					if (a.empty() || a.size() != b.size())
						return ~size_t(0);
					size_t count = 0;
					for (size_t p = 0; p < a.size(); p += 4)
						count += std::memcmp(&a[p], &b[p], 4) != 0 ? 1 : 0;
					return count;
				};
				const std::vector<std::vector<uint8_t>>& read = *images;
				const size_t total = read[0].size() / 4;
				Check(differing(read[0], read[1]) == 0, std::format("the view through the scene's static geometry matches it through SubmitMesh ({} of {} differ)", differing(read[0], read[1]), total));
				Check(differing(read[2], read[3]) == 0, std::format("after a static entity moves, its rebaked cell matches SubmitMesh ({} of {} differ)", differing(read[2], read[3]), total));
				Check(differing(read[1], read[3]) > 0 && differing(read[1], read[3]) != ~size_t(0), std::format("the moved entity changes the view ({} px)", differing(read[1], read[3])));
				Check(differing(read[1], read[4]) == 0, std::format("culling static cells changes no pixel of the view ({} of {} differ)", differing(read[1], read[4]), total));
			});
		}

		if (!m_Duck)
			m_Duck = Model::LoadFromFile("assets/models/Duck/Duck.gltf");
		Check(m_Duck && m_Duck->GetSubMeshCount() > 0, "the duck loads for the static reload check");
		if (m_Duck && m_Duck->GetSubMeshCount() > 0)
		{
			SetStatic(true);
			Entity duck = m_Scene->CreateEntity("Duck");
			duck.AddComponent<Transform3DComponent>(Transform3DComponent(glm::vec3(camera.GetPosition()) + 4.0f * glm::normalize(glm::vec3(camera.GetTarget() - camera.GetPosition()))));
			duck.AddComponent<MeshRendererComponent>(MeshRendererComponent(m_Duck->GetSubMeshes().front().Mesh, glm::vec4(0.9f, 0.8f, 0.1f, 1.0f))).Static = true;
			const Renderer3D::Statistics added = RenderView(m_StaticTargets[3], camera);
			const bool reloaded = m_Duck->Reload();
			const Renderer3D::Statistics reloadedStats = RenderView(m_StaticTargets[3], camera);
			m_Scene->DestroyEntity(duck);
			const Renderer3D::Statistics removed = RenderView(m_StaticTargets[3], camera);
			Check(added.StaticMeshes == m_Count + 1 && reloaded && reloadedStats.StaticCellsBaked == 1 && removed.StaticMeshes == m_Count && removed.StaticCellsBaked == 1,
				std::format("a static entity's model hot-reloads into one rebaked cell, and destroying it rebakes it again ({} rebaked on reload, {} on destroy)",
					reloadedStats.StaticCellsBaked, removed.StaticCellsBaked));
		}

		{
			SetStatic(true);
			Mesh* first = Mesh::CreateBox(0.5f, 0.5f, 0.5f);
			Entity swapped = m_Scene->CreateEntity("Swapped");
			swapped.AddComponent<Transform3DComponent>(Transform3DComponent(glm::vec3(camera.GetPosition()) + 4.0f * glm::normalize(glm::vec3(camera.GetTarget() - camera.GetPosition()))));
			swapped.AddComponent<MeshRendererComponent>(MeshRendererComponent(first)).Static = true;
			RenderView(m_StaticTargets[3], camera);

			const uintptr_t firstAddress = reinterpret_cast<uintptr_t>(first);
			delete first;
			std::vector<Mesh*> misses;
			Mesh* second = nullptr;
			for (int attempt = 0; attempt < 16 && !second; ++attempt)
			{
				Mesh* mesh = Mesh::CreateSphere(0.4f, 8, 12);
				if (reinterpret_cast<uintptr_t>(mesh) == firstAddress)
					second = mesh;
				else
					misses.push_back(mesh);
			}
			if (second)
			{
				const Renderer3D::Statistics reused = RenderView(m_StaticTargets[3], camera);
				Check(reused.StaticCellsBaked == 1, std::format("a static entity whose mesh is replaced by a new one at the freed one's address rebakes its cell ({} rebaked)", reused.StaticCellsBaked));
			}
			else
				DE_WARN("Throughput: no new mesh reused the freed one's address; the static address-reuse check did not run.");
			m_Scene->DestroyEntity(swapped);
			RenderView(m_StaticTargets[3], camera);
			delete second;
			for (Mesh* mesh : misses)
				delete mesh;
		}

		if (moving)
			RunStaticChangeChecks(moving, camera);

		SetStatic(m_Static);
		renderer.SetInstancingEnabled(wasInstancing);
	}

	void ThroughputTest::CheckStaticChange(const std::string& what, Entity entity, const PerspectiveCamera& camera, uint32_t meshes, uint32_t maxCells,
		const std::function<void()>& apply, const std::function<void()>& restore)
	{
		apply();
		const Renderer3D::Statistics changed = RenderView(m_StaticTargets[0], camera);
		Check(changed.StaticMeshes == meshes && changed.StaticCellsBaked >= 1 && changed.StaticCellsBaked <= maxCells,
			std::format("{}: {} static meshes (expected {}), {} cells rebaked (expected 1 to {})", what, changed.StaticMeshes, meshes, changed.StaticCellsBaked, maxCells));

		auto images = std::make_shared<std::array<std::vector<uint8_t>, 2>>();
		auto remaining = std::make_shared<int>(2);
		const std::weak_ptr<int> alive = m_Alive;
		auto read = [&](int i)
		{
			m_StaticTargets[i]->GetAttachment(0)->ReadPixels([this, alive, images, remaining, i, what](const TexturePixels& pixels)
			{
				if (alive.expired())
					return;
				(*images)[i] = pixels.Data;
				if (--*remaining > 0)
					return;

				const std::vector<uint8_t>& a = (*images)[0];
				const std::vector<uint8_t>& b = (*images)[1];
				size_t differing = ~size_t(0);
				if (!a.empty() && a.size() == b.size())
				{
					differing = 0;
					for (size_t p = 0; p < a.size(); p += 4)
						differing += std::memcmp(&a[p], &b[p], 4) != 0 ? 1 : 0;
				}
				Check(differing == 0, std::format("{}: the rebaked view matches SubmitMesh ({} of {} px differ)", what, differing, a.size() / 4));
			});
		};
		read(0);

		entity.GetComponent<MeshRendererComponent>().Static = false;
		RenderView(m_StaticTargets[1], camera);
		read(1);

		entity.GetComponent<MeshRendererComponent>().Static = true;
		restore();
		RenderView(m_StaticTargets[1], camera);
	}

	void ThroughputTest::RunStaticChangeChecks(Entity moving, const PerspectiveCamera& camera)
	{
		SetStatic(true);
		RenderView(m_StaticTargets[1], camera);

		auto mesh = [moving]() mutable -> MeshRendererComponent& { return moving.GetComponent<MeshRendererComponent>(); };
		const MeshRendererComponent original = mesh();
		auto restoreMesh = [&mesh, original]()
		{
			MeshRendererComponent& component = mesh();
			component.Color = original.Color;
			component.Surface = original.Surface;
			component.Shadows = original.Shadows;
			component.Visible = original.Visible;
		};

		CheckStaticChange("a static entity's colour changes", moving, camera, m_Count, 1,
			[&mesh] { mesh().Color = glm::vec4(0.1f, 0.9f, 0.2f, 1.0f); }, restoreMesh);
		CheckStaticChange("a static entity's surface changes", moving, camera, m_Count, 1,
			[&mesh] { mesh().SetSurface(SurfaceOverride().SetEmissiveColor({ 1.0f, 0.2f, 0.2f }).SetEmissiveStrength(2.0f).SetRoughness(0.1f).SetSpecular(1.0f)); }, restoreMesh);
		CheckStaticChange("a static entity's shadows change to ShadowsOnly", moving, camera, m_Count, 1,
			[&mesh] { mesh().Shadows = ShadowCasting::ShadowsOnly; }, restoreMesh);
		CheckStaticChange("a static entity is hidden", moving, camera, m_Count - 1, 1,
			[&mesh] { mesh().Visible = false; }, restoreMesh);
		CheckStaticChange("a static entity is deactivated", moving, camera, m_Count - 1, 1,
			[moving]() mutable { moving.SetActive(false); }, [moving]() mutable { moving.SetActive(true); });

		Entity parent = m_Scene->CreateEntity("StaticParent");
		parent.AddComponent<Transform3DComponent>(Transform3DComponent());
		moving.SetParent(parent, false);
		RenderView(m_StaticTargets[1], camera);

		CheckStaticChange("a static entity's parent is deactivated", moving, camera, m_Count - 1, 1,
			[parent]() mutable { parent.SetActive(false); }, [parent]() mutable { parent.SetActive(true); });
		// Moves a second time (and back a third) while static: the warning is once for the scene.
		CheckStaticChange("a static entity's parent moves", moving, camera, m_Count, 2,
			[parent]() mutable
			{
				Transform3DComponent& transform = parent.GetComponent<Transform3DComponent>();
				transform.Position += glm::vec3(0.35f, 0.25f, 0.0f);
				transform.Rotation = glm::angleAxis(0.4f, glm::vec3(0.0f, 1.0f, 0.0f)) * transform.Rotation;
			},
			[parent]() mutable
			{
				Transform3DComponent& transform = parent.GetComponent<Transform3DComponent>();
				transform.Position = glm::vec3(0.0f);
				transform.Rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
			});

		moving.RemoveParent(false);
		m_Scene->DestroyEntity(parent);
		RenderView(m_StaticTargets[1], camera);
	}

	void ThroughputTest::RecordPerf(float deltaTime, double updateMs, double renderEntitiesMs, double endSceneMs, const Renderer3D::Statistics& stats)
	{
		m_PerfFrameMs += 1000.0 * static_cast<double>(deltaTime);
		m_PerfUpdateMs += updateMs;
		m_PerfRenderEntitiesMs += renderEntitiesMs;
		m_PerfEndSceneMs += endSceneMs;
		m_PerfDraws += static_cast<double>(stats.DrawCalls);
		m_PerfVertices += static_cast<double>(stats.VertexCount);
		m_PerfCulled += static_cast<double>(stats.CulledMeshes + stats.CulledSkinned);
		m_PerfDropped = (std::max)(m_PerfDropped, stats.DroppedMeshes + stats.DroppedSkinnedDraws);
		for (const GpuTimerStats& timer : Renderer::GetGpuTimers())
			m_PerfGpuMs[TimerKey(timer.Name)] += static_cast<double>(timer.LastMs);
		if (++m_PerfFrames < k_MeasuredFrames)
			return;

		m_PerfDone = true;
		const double frames = static_cast<double>(m_PerfFrames);
		m_PerfResult = std::format("mode={} count={} instancing={} static={} frame_ms={:.3f} update_ms={:.3f} render_entities_ms={:.3f} end_scene_ms={:.3f} draws={:.0f} vertices={:.0f} dropped={} visible_pct={:.1f} culled_pct={:.1f}{}",
			ModeName(m_Mode), m_Count, m_Instancing ? "on" : "off", m_Static ? "on" : "off", m_PerfFrameMs / frames, m_PerfUpdateMs / frames, m_PerfRenderEntitiesMs / frames, m_PerfEndSceneMs / frames,
			m_PerfDraws / frames, m_PerfVertices / frames, m_PerfDropped, IsLap(m_Mode) ? EstimateVisiblePercent() : 100.0f, 100.0 * m_PerfCulled / frames / m_Count,
			m_Mode != Mode::Skinned ? "" : m_AnimatorCulling == AnimatorCullingMode::PauseWhenCulled ? " animators=pause"
				: m_AnimatorCulling == AnimatorCullingMode::ReduceWhenCulled ? " animators=reduce" : " animators=always");
		for (const auto& [name, total] : m_PerfGpuMs)
			m_PerfResult += std::format(" gpu_{}_ms={:.3f}", name, total / frames);
		DE_INFO("[PERF] throughput {}", m_PerfResult);
	}

	void ThroughputTest::Cleanup()
	{
		if (m_CullFreezeFrame >= 0)
			Application::Get().GetRenderer3D().SetCullingFrozen(false);
		Application::Get().GetRenderer3D().SetInstancingEnabled(m_WasInstancing);
		for (Framebuffer*& target : m_CullTargets)
			DestroyAndDelete(target);
		m_CullOffPixels.clear();
		for (Framebuffer*& target : m_TieTargets)
			DestroyAndDelete(target);
		m_LessPixels.clear();
		for (Framebuffer*& target : m_InstanceTargets)
			DestroyAndDelete(target);
		m_InstanceOffPixels.clear();
		for (Framebuffer*& target : m_StaticTargets)
			DestroyAndDelete(target);
		for (Framebuffer*& target : m_EdgeTargets)
			DestroyAndDelete(target);
		for (Material*& material : m_EdgeMaterials)
			DestroyAndDelete(material);

		m_Renderables.clear();
		delete m_Scene;
		m_Scene = nullptr;

		for (Mesh* mesh : m_UniqueMeshes)
			delete mesh;
		m_UniqueMeshes.clear();
		for (Mesh* mesh : m_Props)
			delete mesh;
		m_Props.clear();
		m_Layout = {};

		DestroyAndDelete(m_FoxMaterial);
		DestroyAndDelete(m_PropMaterial);
		DestroyAndDelete(m_TieMaterial);
		DestroyAndDelete(m_Fox);
		DestroyAndDelete(m_Duck);
	}

	void ThroughputTest::Resize(uint32_t width, uint32_t height)
	{
		m_AspectRatio = static_cast<float>(width) / static_cast<float>(height);
		m_Camera.SetAspectRatio(m_AspectRatio);
	}

	void ThroughputTest::ImGuiRender()
	{
		GraphicsTest::ImGuiRender();

		int mode = static_cast<int>(m_Mode);
		ImGui::RadioButton("Static", &mode, static_cast<int>(Mode::Static)); ImGui::SameLine();
		ImGui::RadioButton("Repeat", &mode, static_cast<int>(Mode::Repeat)); ImGui::SameLine();
		ImGui::RadioButton("Mixed", &mode, static_cast<int>(Mode::Mixed));
		ImGui::RadioButton("Skinned", &mode, static_cast<int>(Mode::Skinned)); ImGui::SameLine();
		ImGui::RadioButton("Shadow", &mode, static_cast<int>(Mode::Shadow));
		if (mode != static_cast<int>(m_Mode))
		{
			Application::Get().SubmitPostExecution([this, mode]()
			{
				Cleanup();
				m_Mode = static_cast<Mode>(mode);
				m_Count = 0;
				Initialize();
			});
		}

		ImGui::Text("%u entities, seed %llu, layout 0x%016llx", m_Count, static_cast<unsigned long long>(m_Seed), static_cast<unsigned long long>(m_LayoutHash));
		ImGui::Text("Frame %.2f ms, RenderEntities3D %.3f ms, EndScene %.3f ms", m_RollingFrameMs, m_RollingRenderMs, m_RollingEndSceneMs);
		ImGui::Text("%u draws, %u meshes, %u vertices, %u dropped, %u culled", m_LastStats.DrawCalls, m_LastStats.SubmittedMeshes, m_LastStats.VertexCount,
			m_LastStats.DroppedMeshes + m_LastStats.DroppedSkinnedDraws, m_LastStats.CulledMeshes + m_LastStats.CulledSkinned);
		if (m_Mode == Mode::Skinned)
			ImGui::Text("%u skinned draws, %u dropped", m_LastStats.SkinnedDraws, m_LastStats.DroppedSkinnedDraws);
		if (m_Mode == Mode::Shadow)
			ImGui::Text("%u shadow views, %u casters (%u culled), %u shadow draws", m_LastStats.ShadowViews, m_LastStats.ShadowCasters, m_LastStats.CulledCasters, m_LastStats.ShadowDrawCalls);
		if (m_Perf)
			ImGui::TextWrapped("%s", m_PerfDone ? m_PerfResult.c_str() : std::format("--perf: frame {} of {}", m_Frame, k_WarmupFrames + k_MeasuredFrames).c_str());

		if (!m_Checks.empty() && ImGui::CollapsingHeader("Checks", ImGuiTreeNodeFlags_DefaultOpen))
		{
			for (const CheckResult& result : m_Checks)
				ImGui::TextColored(result.Passed ? ImVec4(0.4f, 0.9f, 0.4f, 1.0f) : ImVec4(1.0f, 0.35f, 0.35f, 1.0f), "%s %s", result.Passed ? "PASS" : "FAIL", result.Name.c_str());
		}
	}

}
