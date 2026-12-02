#pragma once
#include <DingoEngine.h>

#include "GameContext.h"
#include "Character.h"
#include "DungeonResources.h"

#include <glm/glm.hpp>

#include <optional>

// All of the 3D dungeon crawler's logic lives in these ScriptableEntity behaviours.
// The layer loads assets/scenes/dungeon.dscene (settings, camera, sun, the controller and
// the HUD) and the controller's OnStart builds the generated part of the world (floor,
// walls, player, enemies, treasure) from assets/prefabs/*.dprefab; the per-entity scripts
// drive everything from there. Every script is default-constructible and registered by
// name (RegisterGameScripts) so a scene file or a prefab can attach it.
namespace Dingo
{
	// Registers the five scripts with the SceneSerializer; safe to call more than once.
	void RegisterGameScripts();

	// Root "game manager": builds the dungeon and owns the shared GameContext. Its
	// OnStart runs before physics (so the bodies it spawns get baked), and its OnUpdate
	// advances the clock, follows the camera, and resolves win / loss.
	class DungeonControllerScript : public ScriptableEntity
	{
	public:
		// Must be called before the scene starts: the glow material and the prefabs.
		void SetResources(DungeonResources* resources) { m_Resources = resources; }
		GameContext& GetContext() { return m_Context; }

	protected:
		void OnStart() override;
		void OnUpdate(float deltaTime) override;
		void OnDestroy() override;

	private:
		void LoadCharacterModels();
		void BuildDungeon();
		glm::vec3 CellToWorld(int col, int row, float y) const;
		Entity Spawn(const Prefab& prefab, std::optional<glm::vec3> position = {});
		Entity SpawnFloor(float worldWidth, float worldDepth);
		Entity SpawnWall(const glm::vec3& position, const glm::vec4& color);
		Entity SpawnPlayer(const glm::vec3& position);
		Entity SpawnEnemy(const glm::vec3& position);
		Entity SpawnTreasure(const glm::vec3& position);
		void FindCameraAndLight();
		void ApplyNight();
		void UpdateCamera();

	private:
		GameContext m_Context;
		DungeonResources* m_Resources = nullptr;
		Entity m_CameraEntity;
		bool m_Night = false;
		Entity m_Lantern;
		int m_GridCols = 0;
		int m_GridRows = 0;

		// OBJ-loaded character part models (own the part meshes the Characters render).
		// Destroyed in OnDestroy.
		static constexpr int k_PartModelCount = 5;
		Model* m_PartModels[k_PartModelCount] = {};
	};

	// Base of the scripts that spawn from prefabs or a scene file with no constructor arguments:
	// finds the controller's GameContext on first use, so a script never needs it at creation.
	class GameScript : public ScriptableEntity
	{
	protected:
		GameContext& Context();

	private:
		GameContext* m_ContextPtr = nullptr;
	};

	// Player orb: WASD movement, a radial melee swing (SPACE) with an expanding ground
	// ring, contact damage with an invulnerability window, and a hurt tint.
	class PlayerScript : public GameScript
	{
	protected:
		void OnStart() override;
		void OnUpdate(float deltaTime) override;
		void OnDestroy() override;

	private:
		void Attack();
		void UpdateAttackFx(float deltaTime);
		void UpdateRig(float deltaTime, float walkSpeed01);

	private:
		float m_Invuln = 0.0f;
		float m_AttackCooldown = 0.0f;
		Entity m_AttackFx;          // expanding ring, briefly alive after a swing
		float m_AttackFxTime = 0.0f;

		Character m_Character;      // the visible hero; the rigid body is invisible
		float m_Facing = 0.0f;      // yaw (radians), kept while idle
	};

	// Skeleton: chases the player within aggro range, flashes when hit, and despawns
	// (counting toward EnemiesSlain) when its health runs out.
	class EnemyScript : public GameScript
	{
	public:
		void Damage(float amount);

	protected:
		void OnStart() override;
		void OnUpdate(float deltaTime) override;
		void OnDestroy() override;

	private:
		float m_Health = ENEMY_MAX_HEALTH;
		float m_HitFlash = 0.0f;

		Character m_Character;      // the visible skeleton; the rigid body is invisible
		float m_Facing = 0.0f;      // yaw (radians), kept while idle
	};

	// Treasure: spins and bobs, and is collected by player proximity.
	class TreasureScript : public GameScript
	{
	protected:
		void OnStart() override;
		void OnUpdate(float deltaTime) override;

	private:
		float m_Phase = 0.0f;
	};

	// HUD: owns a 2D orthographic UI camera plus the health bar / counters / banner
	// entities, drawn by the SceneRenderer as an overlay on top of the 3D world. Its
	// OnStart builds the entities; OnUpdate lays them out (screen-space) and refreshes
	// their values from the GameContext.
	class HudScript : public GameScript
	{
	protected:
		void OnStart() override;
		void OnUpdate(float deltaTime) override;
		void OnDestroy() override;

	private:
		Font* m_Font = nullptr;
		float m_OrthoSize = 11.0f;

		Entity m_BarBackground;
		Entity m_BarFill;
		Entity m_HealthText;
		Entity m_TreasureText;
		Entity m_ControlsText;
		Entity m_SeedText;
		Entity m_Banner;
	};
}
