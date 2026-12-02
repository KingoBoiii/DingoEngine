#include "GameScripts.h"
#include "DungeonGenerator.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <cmath>
#include <format>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace
{
	// --seed=<n> picks the first dungeon only (0 = random); --check without a seed uses 1. The flag
	// lives outside the controller because R restarts the scene with a brand-new controller.
	unsigned int TakeSeedArgument()
	{
		static bool s_Taken = false;
		if (std::exchange(s_Taken, true))
			return 0;

		const auto& args = Dingo::Application::Get().GetCommandLineArgs();
		auto seed = args.Get("seed");
		if (!seed)
			return args.Get("check").has_value() ? 1 : 0;

		unsigned int value = 0;
		const auto [end, error] = std::from_chars(seed->data(), seed->data() + seed->size(), value);
		if (error != std::errc() || end != seed->data() + seed->size())
		{
			DE_WARN("--seed={} is not a whole number from 0 to 4294967295; using a random dungeon.", *seed);
			return 0;
		}
		return value;
	}

	Dingo::Entity FindByName(Dingo::Scene& scene, const char* name)
	{
		Dingo::Entity found;
		scene.ForEachEntity([&](Dingo::Entity entity)
		{
			if (!found.IsValid() && entity.GetName() == name)
				found = entity;
		});
		return found;
	}

	// A treasure's bob phase from where it stands, so a reloaded level bobs the same way.
	float PhaseFromPosition(const glm::vec3& position)
	{
		const auto cell = [](float v) { return static_cast<std::uint32_t>(static_cast<std::int32_t>(std::lround(v))); };
		std::uint32_t hash = cell(position.x) * 73856093u ^ cell(position.z) * 19349663u;
		hash ^= hash >> 15;
		hash *= 2246822519u;
		hash ^= hash >> 13;
		return static_cast<float>(hash % 628u) * 0.01f;
	}
}

namespace Dingo
{
	void RegisterGameScripts()
	{
		static bool s_Registered = false;
		if (std::exchange(s_Registered, true))
			return;

		SceneSerializer::RegisterScript<DungeonControllerScript>("DungeonController");
		SceneSerializer::RegisterScript<HudScript>("Hud");
		SceneSerializer::RegisterScript<PlayerScript>("Player");
		SceneSerializer::RegisterScript<EnemyScript>("Enemy");
		SceneSerializer::RegisterScript<TreasureScript>("Treasure");
	}

	// ======================================================================
	// DungeonControllerScript — builds the world and runs the game loop
	// ======================================================================

	void DungeonControllerScript::OnStart()
	{
		// Reuse Renderer3D's built-in unit primitives for every spawned entity.
		Renderer3D& renderer3D = Application::Get().GetRenderer3D();
		m_Context.BoxMesh = renderer3D.GetBoxMesh();
		m_Context.SphereMesh = renderer3D.GetSphereMesh();

		LoadCharacterModels(); // hero / skeleton OBJs -> m_Context.HeroMesh / SkeletonMesh

		m_Night = Application::Get().GetCommandLineArgs().Get("night").has_value();

		FindCameraAndLight();
		if (m_Night)
			ApplyNight();
		BuildDungeon();

		UpdateCamera(); // frame a correct view before the first render
		// Scripts start before physics (Scene::OnStart), so every rigid body
		// spawned above is baked when physics comes up immediately after.
	}

	void DungeonControllerScript::OnUpdate(float deltaTime)
	{
		m_Context.ElapsedTime += deltaTime;

		UpdateCamera();

		// Pulse the shared treasure-glow material (a per-material uniform at binding 1).
		if (m_Resources)
			m_Resources->SetGlowIntensity(0.35f + 0.35f * std::sin(m_Context.ElapsedTime * 3.0f));

		if (m_Context.CurrentState != GameContext::State::Playing)
			return;

		if (m_Context.PlayerHealth <= 0.0f)
		{
			m_Context.PlayerHealth = 0.0f;
			m_Context.CurrentState = GameContext::State::Lost;
		}
		else if (m_Context.TotalTreasure > 0 && m_Context.Collected >= m_Context.TotalTreasure)
		{
			m_Context.CurrentState = GameContext::State::Won;
		}
	}

	void DungeonControllerScript::OnDestroy()
	{
		// The controller owns the character part models (loaded in OnStart).
		for (Model*& model : m_PartModels)
			DestroyAndDelete(model);
	}

	void DungeonControllerScript::LoadCharacterModels()
	{
		// Per-part low-poly OBJs (see assets/models/generate_models.js), each a single
		// sub-mesh. If a load fails we fall back to the unit box so the game still runs.
		auto load = [&](int slot, const char* file) -> Mesh*
		{
			Model* model = Model::LoadFromFile(file);
			m_PartModels[slot] = model;
			if (model && model->GetSubMeshCount() > 0)
				return model->GetSubMeshes()[0].Mesh;
			return m_Context.BoxMesh;
		};

		m_Context.CharParts.Head = load(0, "models/parts/head.obj");
		m_Context.CharParts.Torso = load(1, "models/parts/torso.obj");
		m_Context.CharParts.Arm = load(2, "models/parts/arm.obj");
		m_Context.CharParts.Leg = load(3, "models/parts/leg.obj");
		m_Context.CharParts.Sword = load(4, "models/parts/sword.obj");
	}

	glm::vec3 DungeonControllerScript::CellToWorld(int col, int row, float y) const
	{
		const float gridWidth = m_GridCols * TILE;
		const float gridDepth = m_GridRows * TILE;
		const float x = (col + 0.5f) * TILE - gridWidth * 0.5f;
		const float z = (row + 0.5f) * TILE - gridDepth * 0.5f;
		return { x, y, z };
	}

	void DungeonControllerScript::BuildDungeon()
	{
		// A fresh procedural layout every build unless --seed fixes the first one (Seed 0 => random).
		// Rooms + corridors, guaranteed connected — see DungeonGenerator.h.
		DungeonParams params;
		params.Seed = TakeSeedArgument();
		const GeneratedDungeon dungeon = GenerateDungeon(params);
		m_GridCols = dungeon.Width;
		m_GridRows = dungeon.Height;
		m_Context.Seed = dungeon.Seed;
		m_Context.Collected = 0;
		m_Context.TotalTreasure = 0;
		m_Context.EnemiesSlain = 0;
		m_Context.PlayerHealth = PLAYER_MAX_HEALTH;
		m_Context.CurrentState = GameContext::State::Playing;

		SpawnFloor(m_GridCols * TILE, m_GridRows * TILE);

		for (int row = 0; row < m_GridRows; ++row)
			for (int col = 0; col < m_GridCols; ++col)
				if (dungeon.Map[row][col] == '#')
					SpawnWall(CellToWorld(col, row, WALL_HEIGHT * 0.5f), WallColor(col, row));

		m_Context.Player = SpawnPlayer(CellToWorld(dungeon.PlayerSpawn.x, dungeon.PlayerSpawn.y, PLAYER_RADIUS + 0.05f));

		for (const glm::ivec2& cell : dungeon.EnemySpawns)
			SpawnEnemy(CellToWorld(cell.x, cell.y, PLAYER_RADIUS + 0.05f));

		for (const glm::ivec2& cell : dungeon.TreasureSpawns)
		{
			SpawnTreasure(CellToWorld(cell.x, cell.y, TREASURE_Y));
			m_Context.TotalTreasure++;
		}
	}

	Entity DungeonControllerScript::Spawn(const Prefab& prefab, std::optional<glm::vec3> position)
	{
		PrefabPlacement placement;
		placement.Position = position;
		return GetScene().Instantiate(prefab, m_Resources->GetSceneResources(), placement);
	}

	Entity DungeonControllerScript::SpawnFloor(float worldWidth, float worldDepth)
	{
		Entity entity = Spawn(*m_Resources->GetPrefabs().Floor);
		if (!entity.IsValid() || !entity.HasComponent<Transform3DComponent>())
		{
			DE_WARN("DungeonCrawler3D: the floor prefab did not instantiate; skipping the floor.");
			return entity;
		}

		auto& transform = entity.GetComponent<Transform3DComponent>();
		transform.Scale.x = worldWidth;
		transform.Scale.z = worldDepth;
		return entity;
	}

	// Built directly: Scene::Instantiate costs about 9x this for the ~300 walls of a dungeon.
	// wall.dprefab stays the reference for the same entity and is checked by --check.
	Entity DungeonControllerScript::SpawnWall(const glm::vec3& position, const glm::vec4& color)
	{
		Entity entity = GetScene().CreateEntity("Wall");
		auto& transform = entity.AddComponent<Transform3DComponent>();
		transform.Position = position;
		transform.Scale = { TILE, WALL_HEIGHT, TILE };

		entity.AddComponent<MeshRendererComponent>(MeshRendererComponent(m_Context.BoxMesh, color));
		entity.AddComponent<RigidBody3DComponent>(RigidBody3DComponent(BodyType3D::Static));
		entity.AddComponent<BoxCollider3DComponent>();
		return entity;
	}

	Entity DungeonControllerScript::SpawnPlayer(const glm::vec3& position)
	{
		return Spawn(*m_Resources->GetPrefabs().Player, position);
	}

	Entity DungeonControllerScript::SpawnEnemy(const glm::vec3& position)
	{
		return Spawn(*m_Resources->GetPrefabs().Skeleton, position);
	}

	Entity DungeonControllerScript::SpawnTreasure(const glm::vec3& position)
	{
		Entity entity = Spawn(*m_Resources->GetPrefabs().Treasure, position);
		if (!entity.IsValid())
		{
			DE_WARN("DungeonCrawler3D: the treasure prefab did not instantiate; skipping a treasure.");
			return entity;
		}

		if (m_Night)
			entity.AddComponent<PointLightComponent>(PointLightComponent(glm::vec3(COLOR_TREASURE), TREASURE_LIGHT_INTENSITY, TREASURE_LIGHT_RANGE));
		return entity;
	}

	void DungeonControllerScript::FindCameraAndLight()
	{
		m_CameraEntity = FindByName(GetScene(), "Camera");
	}

	void DungeonControllerScript::ApplyNight()
	{
		Entity sunEntity = FindByName(GetScene(), "Sun");
		if (sunEntity.IsValid())
		{
			if (sunEntity.HasComponent<DirectionalLightComponent>())
			{
				DirectionalLightComponent& sun = sunEntity.GetComponent<DirectionalLightComponent>();
				sun.Color = NIGHT_MOON_COLOR;
				sun.Intensity = NIGHT_MOON_INTENSITY * (1.0f - NIGHT_AMBIENT);
			}

			if (sunEntity.HasComponent<AmbientLightComponent>())
				sunEntity.GetComponent<AmbientLightComponent>().Intensity = NIGHT_AMBIENT;
		}

		// Its own entity, moved above the hero each frame: a light at the body's centre would
		// sit inside the hero's mesh and leave it unlit.
		m_Lantern = GetScene().CreateEntity("Lantern");
		m_Lantern.AddComponent<Transform3DComponent>();
		m_Lantern.AddComponent<PointLightComponent>(PointLightComponent(LANTERN_COLOR, LANTERN_INTENSITY, LANTERN_RANGE));
	}

	void DungeonControllerScript::UpdateCamera()
	{
		if (!m_CameraEntity.IsValid())
			return;

		const glm::vec3 focus = m_Context.Player.IsValid()
			? m_Context.Player.GetComponent<Transform3DComponent>().Position
			: glm::vec3(0.0f);

		if (m_Lantern.IsValid())
			m_Lantern.GetComponent<Transform3DComponent>().Position = focus + LANTERN_OFFSET;

		const glm::vec3 eye = focus + CAMERA_OFFSET;
		const glm::vec3 target = focus + glm::vec3(0.0f, 0.5f, 0.0f);

		// The SceneRenderer derives a perspective camera's view as inverse(translate(P) *
		// mat4_cast(R)); set this entity's transform to the camera's world transform so
		// it reproduces lookAt(eye, target, up) exactly.
		auto& transform = m_CameraEntity.GetComponent<Transform3DComponent>();
		transform.Position = eye;
		transform.Rotation = glm::quat_cast(glm::inverse(glm::lookAt(eye, target, glm::vec3(0.0f, 1.0f, 0.0f))));
	}

	GameContext& GameScript::Context()
	{
		if (!m_ContextPtr)
		{
			static GameContext s_Detached;
			std::vector<DungeonControllerScript*> controllers;
			GetScene().GetScriptsOfType(controllers);
			m_ContextPtr = controllers.empty() ? &s_Detached : &controllers.front()->GetContext();
		}
		return *m_ContextPtr;
	}

	// ======================================================================
	// PlayerScript — movement, melee, contact damage
	// ======================================================================

	void PlayerScript::OnStart()
	{
		m_Character.Create(GetScene(), Context().CharParts, COLOR_PLAYER, /*withSword*/ true);
	}

	void PlayerScript::OnDestroy()
	{
		m_Character.Destroy();
	}

	void PlayerScript::UpdateRig(float deltaTime, float walkSpeed01)
	{
		const glm::vec3 bodyPos = GetComponent<Transform3DComponent>().Position;
		const glm::vec3 feet = { bodyPos.x, bodyPos.y - PLAYER_RADIUS, bodyPos.z };

		// Flash toward the hurt colour while the i-frame window is active.
		m_Character.SetFlash(COLOR_PLAYER_HURT, glm::clamp(m_Invuln / PLAYER_INVULN, 0.0f, 1.0f));
		m_Character.Update(feet, m_Facing, walkSpeed01, deltaTime);
	}

	void PlayerScript::OnUpdate(float deltaTime)
	{
		if (m_AttackCooldown > 0.0f) m_AttackCooldown -= deltaTime;
		if (m_Invuln > 0.0f) m_Invuln -= deltaTime;

		UpdateAttackFx(deltaTime); // let any lingering ring finish even after the game ends

		if (!GetEntity().IsValid())
			return;

		if (Context().CurrentState != GameContext::State::Playing)
		{
			GetScene().SetLinearVelocity(GetEntity(), glm::vec3(0.0f)); // freeze when won/lost
			UpdateRig(deltaTime, 0.0f);
			return;
		}

		// Movement: set horizontal velocity directly (crisp control); keep the vertical
		// component so gravity holds the orb on the floor.
		glm::vec3 move(0.0f);
		if (Input::IsKeyDown(Key::W) || Input::IsKeyDown(Key::Up))    move.z -= 1.0f;
		if (Input::IsKeyDown(Key::S) || Input::IsKeyDown(Key::Down))  move.z += 1.0f;
		if (Input::IsKeyDown(Key::A) || Input::IsKeyDown(Key::Left))  move.x -= 1.0f;
		if (Input::IsKeyDown(Key::D) || Input::IsKeyDown(Key::Right)) move.x += 1.0f;

		glm::vec3 velocity = GetScene().GetLinearVelocity3D(GetEntity());
		if (glm::length(move) > 0.0f)
		{
			move = glm::normalize(move);
			velocity.x = move.x * PLAYER_SPEED;
			velocity.z = move.z * PLAYER_SPEED;
			m_Facing = std::atan2(move.x, move.z); // face the way we walk
		}
		else
		{
			velocity.x = 0.0f;
			velocity.z = 0.0f;
		}
		GetScene().SetLinearVelocity(GetEntity(), velocity);

		if (Input::IsKeyPressed(Key::Space) && m_AttackCooldown <= 0.0f)
			Attack();

		const float walkSpeed01 = glm::length(glm::vec2(velocity.x, velocity.z)) / PLAYER_SPEED;
		UpdateRig(deltaTime, walkSpeed01);

		// Enemy contact damage, gated by the invulnerability window.
		if (m_Invuln <= 0.0f)
		{
			const glm::vec3 playerPos = GetComponent<Transform3DComponent>().Position;
			for (EnemyScript* enemy : GetScene().GetScriptsOfType<EnemyScript>())
			{
				const glm::vec3 enemyPos = enemy->GetEntity().GetComponent<Transform3DComponent>().Position;
				if (DistanceXZ(playerPos, enemyPos) < CONTACT_RADIUS)
				{
					Context().PlayerHealth -= ENEMY_CONTACT_DAMAGE;
					m_Invuln = PLAYER_INVULN;
					m_Character.TriggerHit(); // flinch when taking contact damage
					break;
				}
			}
		}
	}

	void PlayerScript::Attack()
	{
		m_AttackCooldown = ATTACK_COOLDOWN;
		m_Character.TriggerAttack(); // visible sword swing

		const glm::vec3 playerPos = GetComponent<Transform3DComponent>().Position;

		for (EnemyScript* enemy : GetScene().GetScriptsOfType<EnemyScript>())
		{
			const glm::vec3 enemyPos = enemy->GetEntity().GetComponent<Transform3DComponent>().Position;
			if (DistanceXZ(playerPos, enemyPos) <= ATTACK_RANGE)
				enemy->Damage(ATTACK_DAMAGE);
		}

		// Spawn (or refresh) the expanding ground-slam ring. Body-less, so the physics
		// write-back never touches it; UpdateAttackFx animates and then destroys it.
		if (m_AttackFx.IsValid())
			m_AttackFx.Destroy();
		m_AttackFx = GetScene().CreateEntity("AttackFx");
		auto& transform = m_AttackFx.AddComponent<Transform3DComponent>();
		transform.Position = { playerPos.x, 0.15f, playerPos.z };
		transform.Scale = { 1.2f, 0.2f, 1.2f };
		m_AttackFx.AddComponent<MeshRendererComponent>(MeshRendererComponent(Context().SphereMesh, COLOR_ATTACK));
		m_AttackFxTime = ATTACK_FX_TIME;
	}

	void PlayerScript::UpdateAttackFx(float deltaTime)
	{
		if (!m_AttackFx.IsValid())
			return;

		m_AttackFxTime -= deltaTime;
		if (m_AttackFxTime <= 0.0f)
		{
			m_AttackFx.Destroy();
			m_AttackFx = {};
			return;
		}

		const float t = 1.0f - (m_AttackFxTime / ATTACK_FX_TIME); // 0 -> 1
		const float radius = glm::mix(0.8f, ATTACK_RANGE, t);

		auto& transform = m_AttackFx.GetComponent<Transform3DComponent>();
		if (GetEntity().IsValid())
		{
			const glm::vec3 p = GetComponent<Transform3DComponent>().Position;
			transform.Position = { p.x, 0.15f, p.z };
		}
		transform.Scale = { radius * 2.0f, 0.2f, radius * 2.0f };

		m_AttackFx.GetComponent<MeshRendererComponent>().Color =
			{ COLOR_ATTACK.r, COLOR_ATTACK.g, COLOR_ATTACK.b, (1.0f - t) * 0.5f };
	}

	// ======================================================================
	// EnemyScript — chase, take damage, die
	// ======================================================================

	void EnemyScript::Damage(float amount)
	{
		m_Health -= amount;
		m_HitFlash = ENEMY_HIT_FLASH;
		m_Character.TriggerHit(); // recoil/stagger on being struck
		if (m_Health <= 0.0f)
		{
			Context().EnemiesSlain++;
			GetEntity().Destroy(); // deferred to the end of the update pass
		}
	}

	void EnemyScript::OnStart()
	{
		m_Character.Create(GetScene(), Context().CharParts, COLOR_ENEMY, /*withSword*/ false);
	}

	void EnemyScript::OnDestroy()
	{
		m_Character.Destroy();
	}

	void EnemyScript::OnUpdate(float deltaTime)
	{
		if (m_HitFlash > 0.0f)
			m_HitFlash -= deltaTime;

		if (m_Health <= 0.0f)
			return; // killed this frame; awaiting its deferred destroy

		const glm::vec3 enemyPos = GetComponent<Transform3DComponent>().Position;

		auto driveRig = [&](float walkSpeed01)
		{
			const glm::vec3 feet = { enemyPos.x, enemyPos.y - PLAYER_RADIUS, enemyPos.z };
			m_Character.SetFlash(COLOR_ENEMY_FLASH, glm::clamp(m_HitFlash / ENEMY_HIT_FLASH, 0.0f, 1.0f));
			m_Character.Update(feet, m_Facing, walkSpeed01, deltaTime);
		};

		if (Context().CurrentState != GameContext::State::Playing || !Context().Player.IsValid())
		{
			GetScene().SetLinearVelocity(GetEntity(), glm::vec3(0.0f));
			driveRig(0.0f);
			return;
		}

		const glm::vec3 playerPos = Context().Player.GetComponent<Transform3DComponent>().Position;
		glm::vec3 toPlayer = playerPos - enemyPos;
		toPlayer.y = 0.0f;
		const float dist = glm::length(toPlayer);

		glm::vec3 velocity = GetScene().GetLinearVelocity3D(GetEntity());
		if (dist > 0.001f && dist < ENEMY_AGGRO)
		{
			toPlayer /= dist;
			velocity.x = toPlayer.x * ENEMY_SPEED;
			velocity.z = toPlayer.z * ENEMY_SPEED;
			m_Facing = std::atan2(toPlayer.x, toPlayer.z); // turn to face the player
		}
		else
		{
			velocity.x = 0.0f;
			velocity.z = 0.0f;
		}
		GetScene().SetLinearVelocity(GetEntity(), velocity);

		driveRig(glm::length(glm::vec2(velocity.x, velocity.z)) / ENEMY_SPEED);
	}

	// ======================================================================
	// TreasureScript — spin, bob, collect
	// ======================================================================

	void TreasureScript::OnStart()
	{
		m_Phase = PhaseFromPosition(GetComponent<Transform3DComponent>().Position);
	}

	void TreasureScript::OnUpdate(float)
	{
		if (Context().CurrentState != GameContext::State::Playing)
			return;

		auto& transform = GetComponent<Transform3DComponent>();
		transform.SetRotationEuler({ 0.0f, Context().ElapsedTime * TREASURE_SPIN_DEG, 0.0f });
		transform.Position.y = TREASURE_Y + std::sin(Context().ElapsedTime * 2.5f + m_Phase) * 0.12f;

		if (Context().Player.IsValid())
		{
			const glm::vec3 playerPos = Context().Player.GetComponent<Transform3DComponent>().Position;
			if (DistanceXZ(playerPos, transform.Position) < COLLECT_RADIUS)
			{
				Context().Collected++;
				GetEntity().Destroy();
			}
		}
	}

	// ======================================================================
	// HudScript — 2D overlay (UI camera + health bar / counters / banner)
	// ======================================================================

	void HudScript::OnStart()
	{
		m_Font = Font::Create("fonts/Inter-Bold.ttf");

		Scene& scene = GetScene();

		// The orthographic UI camera drives the SceneRenderer's 2D overlay pass (drawn
		// on top of the 3D world). It sits at the origin, so HUD entities are positioned
		// in screen-space world units in OnUpdate.
		auto& camera = scene.CreateEntity("UICamera").AddComponent<CameraComponent>();
		camera.Type = CameraComponent::ProjectionType::Orthographic;
		camera.OrthographicSize = m_OrthoSize;
		camera.Primary = true;

		m_BarBackground = scene.CreateEntity("HudBarBg");
		m_BarBackground.AddComponent<SpriteRendererComponent>().Color = COLOR_BAR_BG;

		m_BarFill = scene.CreateEntity("HudBarFill");
		m_BarFill.AddComponent<SpriteRendererComponent>().Color = COLOR_HP;

		auto makeText = [&](const char* name, float size, const glm::vec4& color, bool centered) -> Entity
		{
			Entity entity = scene.CreateEntity(name);
			auto& text = entity.AddComponent<TextComponent>();
			text.Font = m_Font;
			text.Size = size;
			text.Color = color;
			text.Centered = centered;
			return entity;
		};

		m_HealthText   = makeText("HudHealth", 0.42f, COLOR_TEXT_DIM, false);
		m_TreasureText = makeText("HudTreasure", 0.6f, COLOR_TREASURE, false);
		m_ControlsText = makeText("HudControls", 0.4f, { 0.80f, 0.82f, 0.92f, 1.0f }, true);
		m_SeedText     = makeText("HudSeed", 0.32f, COLOR_TEXT_DIM, false);
		m_Banner       = makeText("HudBanner", 1.0f, COLOR_TEXT, true);

		m_ControlsText.GetComponent<TextComponent>().Text =
			"WASD move      SPACE attack      collect all treasure      R new dungeon";
	}

	void HudScript::OnUpdate(float)
	{
		const glm::vec2 viewport = Application::Get().GetRenderer2D().GetViewportSize();
		const float aspect = (viewport.y > 0.0f) ? viewport.x / viewport.y : 1.0f;
		const float halfH = m_OrthoSize * 0.5f;
		const float halfW = halfH * aspect;
		const float pad = 0.45f;

		// Health bar (top-left): background slab + a fill quad proportional to health.
		const float barW = 4.5f;
		const float barH = 0.45f;
		const float barLeft = -halfW + pad;
		const float barCenterY = halfH - 0.55f;
		const float frac = glm::clamp(Context().PlayerHealth / PLAYER_MAX_HEALTH, 0.0f, 1.0f);

		m_BarBackground.GetComponent<TransformComponent>().Position = { barLeft + barW * 0.5f, barCenterY, 0.0f };
		m_BarBackground.GetComponent<TransformComponent>().Size = { barW, barH };

		// The fill sits a hair in front of the background (higher z) so the painter's
		// sort always draws it on top — equal-z sprites are not ordered by creation.
		auto& fillTransform = m_BarFill.GetComponent<TransformComponent>();
		fillTransform.Position = { barLeft + barW * frac * 0.5f, barCenterY, 0.1f };
		fillTransform.Size = { barW * frac, barH * 0.7f };
		m_BarFill.GetComponent<SpriteRendererComponent>().Color = (frac < 0.33f) ? COLOR_HP_LOW : COLOR_HP;

		m_HealthText.GetComponent<TransformComponent>().Position = { barLeft, barCenterY - 0.95f, 0.0f };
		m_HealthText.GetComponent<TextComponent>().Text = std::format("HP {}", static_cast<int>(std::ceil(Context().PlayerHealth)));

		// Treasure counter (top-right): right-aligned by measuring the string width.
		{
			const std::string text = std::format("TREASURE  {}/{}", Context().Collected, Context().TotalTreasure);
			const float width = m_Font->GetStringWidth(text, 0.6f);
			m_TreasureText.GetComponent<TransformComponent>().Position = { halfW - pad - width, halfH - 0.95f, 0.0f };
			m_TreasureText.GetComponent<TextComponent>().Text = text;
		}

		// Controls (centered) + procedural seed (bottom-left, dim).
		m_ControlsText.GetComponent<TransformComponent>().Position = { 0.0f, -halfH + 0.45f, 0.0f };
		m_SeedText.GetComponent<TransformComponent>().Position = { barLeft, -halfH + 0.45f, 0.0f };
		m_SeedText.GetComponent<TextComponent>().Text = std::format("SEED {}", Context().Seed);

		// Win / loss banner (centered).
		auto& banner = m_Banner.GetComponent<TextComponent>();
		m_Banner.GetComponent<TransformComponent>().Position = { 0.0f, 0.6f, 0.0f };
		switch (Context().CurrentState)
		{
			case GameContext::State::Won:
				banner.Text = "DUNGEON CLEARED!";
				banner.Color = { 1.0f, 0.85f, 0.30f, 1.0f };
				break;
			case GameContext::State::Lost:
				banner.Text = "YOU DIED";
				banner.Color = { 0.90f, 0.30f, 0.25f, 1.0f };
				break;
			default:
				banner.Text.clear();
				break;
		}
	}

	void HudScript::OnDestroy()
	{
		DestroyAndDelete(m_Font);
	}
}
