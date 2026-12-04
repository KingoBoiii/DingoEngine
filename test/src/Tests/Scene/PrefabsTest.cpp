#include "PrefabsTest.h"

#include <glm/gtc/constants.hpp>
#include <glm/gtc/quaternion.hpp>
#include <imgui.h>

#include <algorithm>
#include <chrono>
#include <fstream>
#include <filesystem>
#include <string>
#include <unordered_set>
#include <vector>

namespace
{
	using namespace Dingo;

	int CountKeptPrefabWarnings()
	{
		Log::Flush();
		std::ifstream log(Log::GetFilePath());
		int count = 0;
		for (std::string line; std::getline(log, line);)
			if (line.find("keeping the loaded version of Prefab") != std::string::npos)
				++count;
		return count;
	}

	class Probe : public ScriptableEntity
	{
	public:
		struct Seen
		{
			UUID Id;
			bool HadParent = false;
			float Y = 0.0f;
		};

		static inline std::vector<Seen> Created;
		static inline std::vector<UUID> Started;

		static void Reset()
		{
			Created.clear();
			Started.clear();
		}

		static bool WasCreated(UUID id, bool withParent, float y)
		{
			for (const Seen& seen : Created)
				if (seen.Id == id)
					return seen.HadParent == withParent && std::abs(seen.Y - y) < 0.001f;
			return false;
		}

		static bool WasStarted(UUID id)
		{
			return std::find(Started.begin(), Started.end(), id) != Started.end();
		}

	protected:
		void OnCreate() override
		{
			Entity self = GetEntity();
			Created.push_back({ self.GetUUID(), self.GetParent().IsValid(), self.GetComponent<Transform3DComponent>().Position.y });
		}

		void OnStart() override { Started.push_back(GetEntity().GetUUID()); }
	};

	class Spawner : public ScriptableEntity
	{
	public:
		static inline const Prefab* Source = nullptr;
		static inline SceneResources* Resources = nullptr;
		static inline UUID Spawned;
		static inline bool Done = false;

	protected:
		void OnUpdate(float) override
		{
			if (Done || !Source || !Resources)
				return;
			Done = true;

			PrefabPlacement placement;
			placement.Parent = GetEntity();
			placement.Position = glm::vec3(0.0f, 1.0f, 0.0f);
			Spawned = GetScene().Instantiate(*Source, *Resources, placement).GetUUID();
		}
	};

	void Collect(Entity entity, std::vector<Entity>& out)
	{
		out.push_back(entity);
		for (Entity child : entity.GetChildren())
			Collect(child, out);
	}

	std::vector<Entity> Subtree(Entity root)
	{
		std::vector<Entity> out;
		if (root.IsValid())
			Collect(root, out);
		return out;
	}

	Entity Named(const std::vector<Entity>& entities, const std::string& name)
	{
		for (const Entity& entity : entities)
			if (entity.GetName() == name)
				return entity;
		return {};
	}

	std::vector<std::string> NamesOf(const std::vector<Entity>& entities)
	{
		std::vector<std::string> names;
		for (const Entity& entity : entities)
			names.push_back(entity.GetName());
		return names;
	}

	void DrawTree(Entity entity, int depth)
	{
		ImGui::Indent(static_cast<float>(depth) * 12.0f);
		ImGui::Text("%s%s", entity.GetName().c_str(), entity.IsActive() ? "" : " (inactive)");
		ImGui::Unindent(static_cast<float>(depth) * 12.0f);
		for (Entity child : entity.GetChildren())
			DrawTree(child, depth + 1);
	}

	Entity BuildAnchor(Scene& scene, Mesh* box, UUID id)
	{
		Entity anchor = id == UUID() ? scene.CreateEntity("Anchor") : scene.CreateEntityWithUUID(id, "Anchor");
		anchor.AddComponent<Transform3DComponent>(Transform3DComponent({ 1.5f, 5.0f, 0.0f }, { 0.4f, 0.4f, 0.4f }));
		anchor.AddComponent<RigidBody3DComponent>(RigidBody3DComponent(BodyType3D::Static));
		anchor.AddComponent<MeshRendererComponent>(MeshRendererComponent(box, { 0.8f, 0.3f, 0.3f, 1.0f }));
		return anchor;
	}
}

namespace Dingo
{

	void PrefabsTest::Initialize()
	{
		m_Checks.clear();
		AssetManager& assets = Application::Get().GetAssetManager();
		AudioEngine& audio = Application::Get().GetAudioEngine();

		m_BoxMesh = Mesh::CreateBox();
		m_Skin = Application::Get().GetRenderer3D().CreatePbrMaterial(PbrMaterialParams()
			.SetMaterial(MaterialParams().SetDebugName("PrefabsTest skin"))
			.SetBaseColor({ 0.9f, 0.7f, 0.5f, 1.0f })
			.SetRoughness(0.4f));
		m_Effect = ParticleEffect::Create(ParticleEffectParams()
			.SetDebugName("PrefabsTest sparks")
			.SetShape(ParticleShape::Cone, { 20.0f, 0.05f, 0.0f })
			.SetRate(60.0f)
			.SetLifetime(1.0f, 1.6f)
			.SetSpeed(2.0f, 3.0f)
			.SetGravity({ 0.0f, -4.0f, 0.0f })
			.SetStartSize(0.05f, 0.09f)
			.SetEndSize(0.2f)
			.SetColors({ { 0.0f, { 4.0f, 2.0f, 0.6f, 1.0f } }, { 1.0f, { 0.5f, 0.1f, 0.0f, 0.0f } } }));
		Check(m_BoxMesh && m_Skin && m_Effect, "setup: the box mesh, material and particle effect exist");
		if (!m_BoxMesh || !m_Skin || !m_Effect)
			return;

		m_Resources = new SceneResources(&assets, &audio);
		Check(m_Resources->Add("skin", m_Skin) && m_Resources->Add("sparks", m_Effect), "resources: a material and a particle effect register by name");

		static const bool s_Registered = SceneSerializer::RegisterScript<Probe>("PrefabProbe");
		Check(s_Registered, "setup: the probe script registers by name");

		const std::filesystem::path directory = TestTempDirectory("prefabs");
		const std::filesystem::path file = directory / FileSystem::PathFromUtf8("crate.dprefab");
		m_FilePath = FileSystem::PathToUtf8(file);

		Scene source("Prefabs Source");
		Entity anchorA = BuildAnchor(source, m_BoxMesh, UUID());

		Entity crate = source.CreateEntity("Crate");
		crate.AddComponent<Transform3DComponent>(Transform3DComponent({ 0.0f, 0.0f, 0.0f }, { 0.5f, 0.5f, 0.5f }));
		crate.AddComponent<RigidBody3DComponent>(RigidBody3DComponent(BodyType3D::Static));
		crate.AddComponent<BoxCollider3DComponent>(BoxCollider3DComponent());
		MeshRendererComponent crateMesh(m_BoxMesh, { 0.6f, 0.4f, 0.2f, 1.0f });
		crateMesh.Material = m_Skin;
		crate.AddComponent<MeshRendererComponent>(crateMesh);

		Entity lid = source.CreateEntity("Lid");
		lid.AddComponent<Transform3DComponent>(Transform3DComponent({ 0.0f, 1.0f, 0.0f }, { 0.8f, 0.2f, 0.8f }));
		lid.AddComponent<RigidBody3DComponent>(RigidBody3DComponent(BodyType3D::Dynamic));
		lid.AddComponent<BoxCollider3DComponent>(BoxCollider3DComponent());
		lid.AddComponent<MeshRendererComponent>(MeshRendererComponent(m_BoxMesh, { 0.3f, 0.6f, 0.9f, 1.0f }));
		lid.SetParent(crate, false);

		Entity hinge = source.CreateEntity("Hinge");
		hinge.AddComponent<Transform3DComponent>(Transform3DComponent({ 0.0f, 1.0f, 0.0f }, { 0.2f, 0.2f, 0.2f }));
		hinge.AddComponent<RigidBody3DComponent>(RigidBody3DComponent(BodyType3D::Static));
		hinge.AddComponent<BoxCollider3DComponent>(BoxCollider3DComponent());
		hinge.AddComponent<Constraint3DComponent>(Constraint3DComponent(ConstraintType3D::Fixed, lid.GetUUID()));
		hinge.SetParent(crate, false);

		Entity sparks = source.CreateEntity("Sparks");
		sparks.AddComponent<Transform3DComponent>(Transform3DComponent({ 0.0f, 1.2f, 0.0f }));
		ParticleEmitterComponent emitter;
		emitter.Effect = m_Effect;
		sparks.AddComponent<ParticleEmitterComponent>(emitter);
		sparks.SetParent(crate, false);
		ParticleEventComponent events;
		events.Bind("open", sparks.GetUUID(), 4u);
		crate.AddComponent<ParticleEventComponent>(events);
		GIVolumeComponent room;
		room.Size = { 9.5f, 3.5f, 6.5f };
		room.Spacing = { 1.5f, 0.75f, 2.0f };
		room.Intensity = 1.75f;
		room.NormalBias = 0.35f;
		room.ViewBias = 0.15f;
		room.Priority = 7;
		room.PathTolerance = 12.5f;
		room.Enabled = false;
		room.Bake.RaysPerProbe = 512u;
		room.Bake.Bounces = 5u;
		room.Bake.SunAngles = 11u;
		room.Bake.Seed = 1234u;
		room.Bake.IncludeEmissive = false;
		room.Bake.SunDirections = { glm::vec3(0.0f, -1.0f, 0.0f), glm::vec3(0.6f, -0.8f, 0.0f) };
		crate.AddComponent<GIVolumeComponent>(room);

		Entity tether = source.CreateEntity("Tether");
		tether.AddComponent<Transform3DComponent>(Transform3DComponent({ 1.5f, 1.0f, 0.0f }, { 0.3f, 0.3f, 0.3f }));
		tether.AddComponent<RigidBody3DComponent>(RigidBody3DComponent(BodyType3D::Dynamic));
		tether.AddComponent<SphereCollider3DComponent>(SphereCollider3DComponent());
		tether.AddComponent<MeshRendererComponent>(MeshRendererComponent(m_BoxMesh, { 0.9f, 0.8f, 0.3f, 1.0f }));
		Constraint3DComponent rope(ConstraintType3D::Distance, anchorA.GetUUID());
		rope.MinLimit = 0.0f;
		rope.MaxLimit = 8.0f;
		tether.AddComponent<Constraint3DComponent>(rope);
		tether.SetParent(crate, false);

		Entity hidden = source.CreateEntity("Hidden");
		hidden.AddComponent<Transform3DComponent>(Transform3DComponent({ 0.0f, 0.5f, 0.0f }, { 0.3f, 0.3f, 0.3f }));
		hidden.AddComponent<MeshRendererComponent>(MeshRendererComponent(m_BoxMesh, { 0.3f, 0.9f, 0.3f, 1.0f }));
		hidden.SetParent(lid, false);
		hidden.SetActive(false);

		crate.AddScript<Probe>();
		const std::vector<std::string> sourceNames = NamesOf(Subtree(crate));

		Check(SceneSerializer::SavePrefab(crate, file, *m_Resources) && std::filesystem::exists(file), "save: the prefab file is written");

		const AssetHandle handle = assets.Load(file);
		m_PrefabHandle = handle;
		m_PrefabLoaded = true;
		Prefab* prefab = assets.GetPrefab(handle);
		Check(prefab && assets.Get<Prefab>(handle) == prefab && prefab->GetEntityCount() == sourceNames.size(),
			"load: the AssetManager loads the .dprefab as a Prefab with the crate's six entities");
		if (!prefab)
			return;

		m_Scene = new Scene("Prefabs Test");
		Scene& b = *m_Scene;
		b.SetClearColor({ 0.1f, 0.12f, 0.2f, 1.0f });

		Entity sun = b.CreateEntity("Sun");
		DirectionalLightComponent light;
		light.Direction = { -0.3f, -1.0f, -0.4f };
		light.Intensity = 2.2f;
		sun.AddComponent<DirectionalLightComponent>(light);

		Entity anchorB = BuildAnchor(b, m_BoxMesh, anchorA.GetUUID());
		Entity mount = b.CreateEntity("Mount");
		mount.AddComponent<Transform3DComponent>(Transform3DComponent({ -4.0f, 0.0f, 0.0f }));
		Entity pad = b.CreateEntity("Pad");
		pad.AddComponent<Transform3DComponent>(Transform3DComponent({ 7.0f, 0.0f, 0.0f }));

		Probe::Reset();
		Spawner::Source = prefab;
		Spawner::Resources = m_Resources;
		Spawner::Spawned = UUID();
		Spawner::Done = false;
		pad.AddScript<Spawner>();

		b.OnStart();

		PrefabPlacement first;
		first.Parent = mount;
		first.Position = glm::vec3(0.0f, 1.0f, 0.0f);
		Entity one = b.Instantiate(*prefab, *m_Resources, first);

		const glm::quat turn = glm::angleAxis(glm::radians(30.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		PrefabPlacement second;
		second.Position = glm::vec3(3.0f, 1.0f, 0.0f);
		second.Rotation = turn;
		Entity two = b.Instantiate(*prefab, *m_Resources, second);
		Check(one.IsValid() && two.IsValid() && !(one == two), "instantiate: two instances are made into the running scene");
		if (!one.IsValid() || !two.IsValid())
			return;

		const std::vector<Entity> oneParts = Subtree(one);
		const std::vector<Entity> twoParts = Subtree(two);
		Check(NamesOf(oneParts) == sourceNames && NamesOf(twoParts) == sourceNames, "instantiate: each instance has the prefab's entities in its order");

		std::unordered_set<UUID> seen;
		bool fresh = true;
		for (const std::vector<Entity>* parts : { &oneParts, &twoParts })
			for (const Entity& part : *parts)
				fresh = fresh && seen.insert(part.GetUUID()).second && !source.GetEntityByUUID(part.GetUUID()).IsValid();
		Check(fresh, "uuids: every instanced entity has a fresh UUID, none shared with the source or the other instance");

		Entity lidOne = Named(oneParts, "Lid");
		Entity hingeOne = Named(oneParts, "Hinge");
		Entity sparksOne = Named(oneParts, "Sparks");
		Entity tetherOne = Named(oneParts, "Tether");
		Entity hiddenOne = Named(oneParts, "Hidden");
		Entity lidTwo = Named(twoParts, "Lid");
		Entity hingeTwo = Named(twoParts, "Hinge");
		Entity sparksTwo = Named(twoParts, "Sparks");

		const bool internalRefs = hingeOne.GetComponent<Constraint3DComponent>().Other == lidOne.GetUUID()
			&& hingeTwo.GetComponent<Constraint3DComponent>().Other == lidTwo.GetUUID()
			&& one.GetComponent<ParticleEventComponent>().Bindings.size() == 1
			&& one.GetComponent<ParticleEventComponent>().Bindings[0].Emitter == sparksOne.GetUUID()
			&& two.GetComponent<ParticleEventComponent>().Bindings[0].Emitter == sparksTwo.GetUUID();
		Check(internalRefs, "references: the hinge's partner and the event binding's emitter point at the instance's own copies");
		const auto sameVolume = [](const GIVolumeComponent& x, const GIVolumeComponent& y)
		{
			return !y.Data && x.Size == y.Size && x.Spacing == y.Spacing && x.Intensity == y.Intensity && x.NormalBias == y.NormalBias
				&& x.ViewBias == y.ViewBias && x.Priority == y.Priority && x.PathTolerance == y.PathTolerance && x.Enabled == y.Enabled
				&& x.Bake.RaysPerProbe == y.Bake.RaysPerProbe && x.Bake.Bounces == y.Bake.Bounces && x.Bake.SunAngles == y.Bake.SunAngles
				&& x.Bake.Seed == y.Bake.Seed && x.Bake.IncludeEmissive == y.Bake.IncludeEmissive && x.Bake.SunDirections == y.Bake.SunDirections;
		};
		Check(one.HasComponent<GIVolumeComponent>() && two.HasComponent<GIVolumeComponent>()
				&& sameVolume(room, one.GetComponent<GIVolumeComponent>()) && sameVolume(room, two.GetComponent<GIVolumeComponent>()),
			"components: a GIVolumeComponent on the prefab root survives instancing with every field");
		Check(tetherOne.GetComponent<Constraint3DComponent>().Other == anchorB.GetUUID()
				&& Named(twoParts, "Tether").GetComponent<Constraint3DComponent>().Other == anchorB.GetUUID(),
			"references: the tether keeps its outside reference, the scene's Anchor");

		const Transform3DComponent& rootOne = one.GetComponent<Transform3DComponent>();
		const Transform3DComponent& rootTwo = two.GetComponent<Transform3DComponent>();
		Check(one.GetParent() == mount && rootOne.Position == glm::vec3(0.0f, 1.0f, 0.0f) && rootOne.Scale == glm::vec3(0.5f), "placement: the parent and position apply and the root keeps its scale");
		Check(!two.GetParent().IsValid() && rootTwo.Position == glm::vec3(3.0f, 1.0f, 0.0f) && std::abs(glm::dot(rootTwo.Rotation, turn)) > 0.9999f && rootTwo.Scale == glm::vec3(0.5f),
			"placement: a position and rotation without a parent apply");
		Check(!hiddenOne.IsActive() && lidOne.IsActive(), "active: the inactive grandchild stays inactive");

		Check(b.GetRuntimeBody3D(one) != k_InvalidBody3D && b.GetRuntimeBody3D(lidOne) != k_InvalidBody3D && b.GetRuntimeBody3D(lidTwo) != k_InvalidBody3D
				&& b.GetRuntimeBody3D(hiddenOne) == k_InvalidBody3D,
			"physics: the instance's bodies exist at once, and the inactive entity has none");
		Check(Probe::WasCreated(one.GetUUID(), true, 1.0f) && Probe::WasCreated(two.GetUUID(), false, 1.0f),
			"script: OnCreate sees the parent and the placed position");
		Check(Probe::Started.empty(), "script: OnStart waits for the first update of the running scene");

		b.OnUpdate(1.0f / 60.0f);
		const UUID spawnedId = Spawner::Spawned;
		Entity three = b.GetEntityByUUID(spawnedId);
		Check(three.IsValid() && three.GetParent() == pad && three.GetName() == "Crate" && Probe::WasCreated(spawnedId, true, 1.0f),
			"script: a prefab spawned from a script's OnUpdate is parented and placed before its OnCreate");

		Entity lidThree = Named(Subtree(three), "Lid");
		const float lidStart = 1.0f;
		float drift = 0.0f;
		for (int i = 0; i < 90; i++)
		{
			b.OnUpdate(1.0f / 60.0f);
			for (Entity lidEntity : { lidOne, lidTwo, lidThree })
				drift = (std::max)(drift, std::abs(lidEntity.GetComponent<Transform3DComponent>().Position.y - lidStart));
		}
		Check(Probe::WasStarted(one.GetUUID()) && Probe::WasStarted(two.GetUUID()) && Probe::WasStarted(spawnedId), "script: OnStart runs for all three instances");
		Check(drift < 0.05f, "physics: the instanced hinge constraints are built and hold each lid in place");

		const uint64_t idBefore = prefab->GetId();
		const size_t childrenBefore = one.GetChildren().size();
		Entity extra = source.CreateEntity("Extra");
		extra.AddComponent<Transform3DComponent>(Transform3DComponent({ 0.0f, 0.0f, 1.0f }));
		extra.SetParent(crate, false);
		const bool rewritten = SceneSerializer::SavePrefab(crate, file, *m_Resources);
		const bool reloaded = rewritten && assets.Reload(handle);
		Check(reloaded && assets.GetPrefab(handle) == prefab && prefab->GetId() != idBefore && prefab->GetEntityCount() == sourceNames.size() + 1,
			"reload: the Prefab pointer survives with the new tree and a new id");
		Check(one.GetChildren().size() == childrenBefore && Subtree(one).size() == sourceNames.size(), "reload: instances made before it are left unchanged");

		m_HotPrefab = prefab;
		m_HotInstance = one;
		m_HotInstanceSize = Subtree(one).size();
		m_HotEntityCount = prefab->GetEntityCount();
		m_HotId = prefab->GetId();
		m_HotReloadWas = assets.IsHotReloadEnabled();
		assets.SetHotReloadEnabled(true);
		m_HotStage = 1;
		m_HotTimer = 0.0f;

		m_Camera = PerspectiveCamera(45.0f, m_AspectRatio, 0.1f, 200.0f);
		m_Camera.SetPosition({ 1.5f, 3.0f, 15.0f });
		m_Camera.SetTarget({ 1.5f, 2.0f, 0.0f });
	}

	void PrefabsTest::UpdateHotReload(float deltaTime)
	{
		AssetManager& assets = Application::Get().GetAssetManager();
		const std::filesystem::path file = FileSystem::PathFromUtf8(m_FilePath);
		auto touch = [&](int seconds) { std::filesystem::last_write_time(file, std::filesystem::file_time_type::clock::now() + std::chrono::seconds(seconds)); };
		m_HotTimer += deltaTime;

		if (m_HotStage == 1 && m_HotTimer > 2.0f)
		{
			Scene copy("Prefabs Hot Reload");
			Entity root = copy.Instantiate(*m_HotPrefab, *m_Resources);
			Entity added = copy.CreateEntity("ExtraHot");
			added.AddComponent<Transform3DComponent>(Transform3DComponent({ 0.0f, 0.0f, 2.0f }));
			added.SetParent(root, false);
			const bool written = root.IsValid() && SceneSerializer::SavePrefab(root, file, *m_Resources);
			touch(2);
			Check(written, "hot reload: the prefab file is rewritten with one more child");
			m_HotStage = 2;
			m_HotTimer = 0.0f;
		}
		else if (m_HotStage == 2 && (m_HotPrefab->GetId() != m_HotId || m_HotTimer > 6.0f))
		{
			Check(assets.GetPrefab(m_PrefabHandle) == m_HotPrefab && m_HotPrefab->GetId() != m_HotId && m_HotPrefab->GetEntityCount() == m_HotEntityCount + 1,
				"hot reload: rewriting the file keeps the Prefab pointer and gives a new id and the new tree");
			Check(Subtree(m_HotInstance).size() == m_HotInstanceSize, "hot reload: instances made before it are left unchanged");

			m_HotId = m_HotPrefab->GetId();
			{
				std::ofstream broken(file, std::ios::binary | std::ios::trunc);
				broken << "{ not json";
			}
			touch(4);
			m_HotKeptWarnings = CountKeptPrefabWarnings();
			m_HotStage = 3;
			m_HotTimer = 0.0f;
		}
		else if (m_HotStage == 3 && m_HotTimer > 3.0f)
		{
			Check(CountKeptPrefabWarnings() > m_HotKeptWarnings, "hot reload: the broken file was reloaded (the keep-previous warning was logged)");
			Check(assets.GetPrefab(m_PrefabHandle) == m_HotPrefab && m_HotPrefab->GetId() == m_HotId && m_HotPrefab->GetEntityCount() == m_HotEntityCount + 1,
				"hot reload: broken JSON keeps the previous prefab and its id");
			assets.SetHotReloadEnabled(m_HotReloadWas);
			m_HotStage = 0;
		}
	}

	void PrefabsTest::Update(float deltaTime)
	{
		if (!m_Scene)
			return;

		if (m_HotStage != 0)
			UpdateHotReload(deltaTime);

		m_Scene->OnUpdate((std::min)(deltaTime, 1.0f / 30.0f));

		Renderer3D& renderer = Application::Get().GetRenderer3D();
		renderer.BeginScene(m_Camera);
		renderer.Clear(m_Scene->GetClearColor());
		m_Scene->SubmitLights(renderer);
		m_Scene->RenderEntities3D(renderer);
		renderer.EndScene();
	}

	void PrefabsTest::Cleanup()
	{
		Spawner::Source = nullptr;
		Spawner::Resources = nullptr;
		Spawner::Spawned = UUID();
		Probe::Reset();

		if (m_HotStage != 0)
		{
			Application::Get().GetAssetManager().SetHotReloadEnabled(m_HotReloadWas);
			m_HotStage = 0;
		}
		m_HotInstance = Entity();
		m_HotPrefab = nullptr;
		delete m_Scene;
		m_Scene = nullptr;
		if (m_PrefabLoaded)
		{
			Application::Get().GetAssetManager().Remove(m_PrefabHandle);
			m_PrefabLoaded = false;
		}
		delete m_Resources;
		m_Resources = nullptr;
		delete m_BoxMesh;
		m_BoxMesh = nullptr;
		delete m_Skin;
		m_Skin = nullptr;
		delete m_Effect;
		m_Effect = nullptr;

		if (!m_FilePath.empty())
		{
			std::error_code ec;
			std::filesystem::remove_all(FileSystem::PathFromUtf8(m_FilePath).parent_path(), ec);
		}
	}

	void PrefabsTest::Resize(uint32_t width, uint32_t height)
	{
		m_AspectRatio = static_cast<float>(width) / static_cast<float>(height);
		m_Camera.SetAspectRatio(m_AspectRatio);
	}

	void PrefabsTest::ImGuiRender()
	{
		GraphicsTest::ImGuiRender();
		ImGui::Separator();
		if (ImGui::Button("Reset"))
		{
			Cleanup();
			Initialize();
			return;
		}

		ImGui::Separator();
		ImGui::Text("Prefab: %s", m_FilePath.c_str());
		std::vector<Entity> roots;
		if (m_Scene)
			m_Scene->ForEachEntity([&](Entity entity) { if (!entity.GetParent().IsValid()) roots.push_back(entity); });
		for (auto it = roots.rbegin(); it != roots.rend(); ++it)
			DrawTree(*it, 0);

		ImGui::Separator();
		for (const CheckResult& check : m_Checks)
		{
			const ImVec4 color = check.Passed ? ImVec4(0.3f, 0.9f, 0.3f, 1.0f) : ImVec4(0.95f, 0.3f, 0.3f, 1.0f);
			ImGui::TextColored(color, "%s %s", check.Passed ? "[PASS]" : "[FAIL]", check.Name.c_str());
		}
	}

}
