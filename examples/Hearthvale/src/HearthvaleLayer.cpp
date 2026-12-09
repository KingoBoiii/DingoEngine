#include "HearthvaleLayer.h"
#include "Checks/Checks.h"
#include "Checks/LifeWorldChecks.h"
#include "Checks/ProcessMemory.h"
#include "GameTuning.h"
#include "LaunchOptions.h"
#include "Life/PlayerInput.h"
#include "Life/PlayerMath.h"
#include "Look/ArtRegistry.h"
#include "Look/NightCurve.h"
#include "Placing/Interactions.h"
#include "Placing/PlaceInteract.h"
#include "World/ValleyLayout.h"

#include <DingoEngine/Core/Timer.h>

#include <algorithm>
#include <cmath>

namespace Dingo
{

	HearthvaleLayer::HearthvaleLayer(Networking::NetLayer* net)
		: Layer("Hearthvale"), m_Net(net)
	{}

	HearthvaleLayer::~HearthvaleLayer() = default;

	void HearthvaleLayer::OnAttach()
	{
		const LaunchOptions& options = GetLaunchOptions();
		m_Director = std::make_unique<ValleyDirector>(MakeDirectorConfig(options));
		m_Director->OnDayRoll(DayRollStep::Crops, [this](ValleyDirector&, DayRollReason)
		{
			if (m_World)
				m_World->OnDayRoll();
		});
		m_Farm = std::make_unique<FarmSim>(*m_Director, m_State.Pack);
		m_Economy = std::make_unique<EconomySim>(*m_Director, m_State);
		m_Villagers = std::make_unique<VillagerSim>(*m_Director);
		m_AnimalSim = std::make_unique<AnimalSim>(*m_Director, m_State.Animals);
		m_Dialogue = std::make_unique<VillagerDialogue>(*m_Director, m_State);
		m_Sleep = std::make_unique<SleepFlow>(*m_Director);
		m_Build = std::make_unique<BuildController>(m_Director->GetGrid(), m_State.Pack, [this](const TileRect& area)
		{
			if (m_World)
				m_World->MarkArea(area.X, area.Y, area.W, area.H);
			if (m_Villagers)
				m_Villagers->InvalidatePlans();
		});
		m_Build->SetCalendar(&m_Director->GetCalendar());
		m_Build->SetSleepHandler([this] { m_Sleep->RequestSleep(); });
		m_Build->SetFeedbackHandler([this](ActionFeedback feedback, int x, int y) { OnActionFeedback(feedback, x, y); });
		m_State.Pack.GiveStarterLoadout();
		if (options.Autoplay)
			m_Bot = std::make_unique<AutoplayFarmer>(*m_Director, m_State, *m_Build, *m_Sleep, m_Villagers.get());
		m_Saves = std::make_unique<GameSaves>(*m_Director, m_State, SaveStore(SaveSlots::GetDirectory()));
		if (options.HasSeed)
			m_Saves->SetNewGameSeed(options.Seed);
		m_Saves->SetOnGameReplaced([this] { OnGameReplaced(); });
		if (!options.Load.empty())
			LoadAtLaunch(options.Load);
		if (options.LayoutDemo && !m_LoadedAtLaunch)
		{
			const DemoLayoutResult demo = ApplyDemoLayout(m_Director->GetGrid(), m_State.Pack, m_Director->GetCalendar().GetAbsoluteDay());
			m_Villagers->InvalidatePlans();
			m_Saves->TakeSnapshot();
			DE_INFO("Hearthvale: --layout=demo placed {} buildings ({} kinds) and {} crops ({} kinds)", demo.Buildings, demo.BuildKinds, demo.Crops, demo.CropKinds);
		}
		if (options.Autoplay)
		{
			m_Director->OnDayRoll(DayRollStep::Autosave, [this](ValleyDirector& director, DayRollReason)
			{
				DE_INFO("{} mem {:.1f} MB", FormatDayLine(director, m_State), static_cast<double>(GetProcessPrivateBytes()) / (1024.0 * 1024.0));
				++m_DaysPlayed;
				const int days = GetLaunchOptions().Days;
				if (days > 0 && m_DaysPlayed >= days && !m_AutoplayDone)
					FinishAutoplay();
			});
		}
		m_Screens = std::make_unique<ScreenHost>(*m_Director, m_State.Pack, *m_Build);
		if (!Application::Get().IsHeadless())
		{
			Renderer3D& renderer = Application::Get().GetRenderer3D();
			renderer.SetCullingEnabled(!options.NoCull);
			renderer.SetInstancingEnabled(!options.NoInstancing);
		}
		m_ValleyScene = m_SceneManager.CreateScene(SCENE_VALLEY);
		RegisterStages();
		BuildValleyScene();
		m_SceneManager.SetActiveScene(SCENE_VALLEY);
		SetUpMenus();
		if (m_Net)
			m_CoopNet = std::make_unique<CoopNet>(*m_Net);
		StartCoopFromLaunch();
	}

	void HearthvaleLayer::LoadAtLaunch(const std::string& slotText)
	{
		const int slot = GameSaves::ParseSlot(slotText);
		std::string message;
		if (slot < 0)
			DE_WARN("Hearthvale: --load={} names no slot (1 to {} or slot1 to slot{}); starting a new game", slotText, SlotProvider::SLOT_COUNT, SlotProvider::SLOT_COUNT);
		else if (!m_Saves->Load(slot, message))
			DE_WARN("Hearthvale: --load: {}; starting a new game", message);
		else
		{
			DE_INFO("Hearthvale: {}", message);
			m_LoadedAtLaunch = true;
		}
	}

	void HearthvaleLayer::OnGameReplaced()
	{
		if (m_Build)
			m_Build->SetMode(BuildMode::Tools);
		if (m_Bot)
			m_Bot->Reset();
		if (m_Villagers)
			m_Villagers->InvalidatePlans();
		if (m_AnimalSim)
			m_AnimalSim->Reset(m_Director->GetSeed());
		if (m_World)
			m_World->Reset();
		m_LightsSeenCells = ~0ull;
		if (m_Player)
		{
			const LandmarkSpec& home = GetLandmarkSpec(Landmark::FarmHouse);
			m_Player->Teleport(glm::vec3((static_cast<float>(home.DoorX) + 0.5f) * TILE_SIZE, GROUND_TOP + PLAYER_SPAWN_LIFT,
				(static_cast<float>(home.DoorY) + 1.5f) * TILE_SIZE));
		}
		m_LastCoins = m_State.Pack.GetCoins();
		m_LastSlot = m_State.Pack.GetSelectedSlot();
	}

	void HearthvaleLayer::SetUpMenus()
	{
		const LaunchOptions& options = GetLaunchOptions();
		const bool interactive = !IsScripted(options);
		Application& app = Application::Get();

		if (!app.IsHeadless())
		{
			AudioEngine& audio = app.GetAudioEngine();
			for (const char* bus : { k_BusMusic, k_BusAmbience, k_BusSfx, k_BusUi })
			{
				if (audio.FindBus(bus) == k_InvalidBus)
					(void)audio.CreateBus(bus);
			}
		}

		const Settings defaults = OptionsToSettings(OptionsState{}, Settings{});
		m_SettingsBase = interactive ? Settings::Load() : defaults;

		MenuServices services;
		services.State = &m_State;
		services.Slots = m_Saves.get();
		services.OnQuit = [] { Application::Get().Close(); };
		services.OnClick = [this]
		{
			if (m_Audio)
				m_Audio->Play(Sfx::UiClick);
		};
		if (m_Net)
			services.Coop = MakeCoopServices();
		if (interactive)
		{
			services.OnOptionsChanged = [this](const OptionsState& state) { ApplyOptions(state, true); };
			services.OnOptionsClosed = [this](const OptionsState& state) { (void)OptionsToSettings(state, m_SettingsBase).Save(); };
		}
		m_Screens->SetServices(std::move(services));
		m_Build->SetInteractHandler([this](Landmark landmark)
		{
			const bool opened = m_Screens->OpenLandmark(landmark);
			if (opened && m_Audio && (landmark == Landmark::Shop || landmark == Landmark::ShippingBin))
			{
				const LandmarkSpec& spec = GetLandmarkSpec(landmark);
				m_Audio->PlayAt(landmark == Landmark::Shop ? Sfx::ShopBell : Sfx::BinThunk,
					glm::vec3((static_cast<float>(spec.DoorX) + 0.5f) * TILE_SIZE, GROUND_TOP, (static_cast<float>(spec.DoorY) + 0.5f) * TILE_SIZE));
			}
			return opened;
		});
		m_Build->SetTileInteractHandler([this](int x, int y)
		{
			const PlaceInteraction interaction = InteractWithPlace(m_Director->GetGrid(), m_State, x, y);
			if (interaction.Handled)
				m_Screens->Say(interaction.Message);
			return interaction.Handled;
		});
		m_Screens->SetVillagerLines([this](VillagerId villager) { return m_Dialogue->Talk(villager); });
		m_Screens->SetVillagerGift([this](VillagerId villager) { return m_Dialogue->Gift(villager); });

		if (interactive)
		{
			const OptionsState saved = OptionsFromSettings(m_SettingsBase);
			m_Screens->SetOptions(saved);
			ApplyOptions(saved, true);
			if (!app.IsHeadless() && m_Player && !m_LoadedAtLaunch && !options.Host && options.Join.empty() && !options.Lan)
				m_Screens->OpenTitle();
		}
	}

	void HearthvaleLayer::ApplyOptions(const OptionsState& state, bool toEngine)
	{
		if (m_Camera)
			m_Camera->SetSpeedScale(state.CameraSpeed);
		if (m_Build)
			m_Build->SetHoldToPlace(state.HoldToPlace);
		if (toEngine)
			OptionsToSettings(state, m_SettingsBase).Apply();
	}

	void HearthvaleLayer::ShutdownCoop()
	{
		m_Coop.reset();
		if (m_Screens)
			m_Screens->SetFarmActions(nullptr);
		if (m_Dialogue)
			m_Dialogue->SetFarmActions(nullptr);
		if (m_Net)
			m_Net->Close();
		m_CoopNet.reset();
		m_Net = nullptr;
	}

	void HearthvaleLayer::OnDetach()
	{
		ShutdownCoop();
		m_StaticChecks.reset();
		m_LifeChecks.reset();
		m_UiChecks.reset();
		m_ReplaceChecks.reset();
		m_Perf.reset();
		ReleaseScenePieces();
		m_World.reset();
		if (Scene* active = m_SceneManager.GetActiveScene())
			active->OnStop();
		m_SceneManager.Clear();
		m_FarmerAssets.reset();
		Art::ReleaseModels();
		m_ValleyScene = nullptr;
		m_Ghost.reset();
		m_Screens.reset();
		m_Saves.reset();
		m_Bot.reset();
		m_Build.reset();
		m_Sleep.reset();
		m_Dialogue.reset();
		m_AnimalSim.reset();
		m_Villagers.reset();
		m_Economy.reset();
		m_Farm.reset();
		m_Director.reset();
	}

	void HearthvaleLayer::ReleaseScenePieces()
	{
		if (m_Ghost)
			m_Ghost->Release();
		m_RemoteFarmers.reset();
		m_Fade.reset();
		m_Lights.reset();
		m_Vfx.reset();
		m_Audio.reset();
		m_HasLastFeet = false;
		m_Ui.reset();
		m_Camera.reset();
		m_AnimalWorld.reset();
		m_VillagerWorld.reset();
		m_Player.reset();
		m_Sky.reset();
	}

	void HearthvaleLayer::RegisterStages()
	{
		m_Director->OnStage(SimStage::PlayerIntent, [this](ValleyDirector& director, const StepInfo& step)
		{
			if (!m_Player)
				return;
			if (m_Bot)
			{
				PlayerIntent walk;
				const glm::vec2 heading = m_Bot->GetHeading();
				walk.Move = glm::vec2(heading.x, -heading.y);
				m_Player->Step(walk, director.GetGrid(), 0.0f, step.Dt);
				return;
			}
			m_Player->Step(ActiveIntent(), director.GetGrid(), m_Camera ? m_Camera->GetYaw() : 0.0f, step.Dt);
		});
		m_Director->OnStage(SimStage::ToolsAndPlacement, [this](ValleyDirector& director, const StepInfo&)
		{
			if (m_Bot)
			{
				m_Bot->Step(m_Screens && m_Screens->IsOpen());
				if (m_Player)
				{
					const glm::vec2 feet = m_Bot->GetFeet();
					m_Player->Teleport(glm::vec3(feet.x, m_Player->GetFeet().y, feet.y));
					m_Player->SetYaw(m_Bot->GetYaw());
				}
				return;
			}
			if (!m_Player || !m_Build)
				return;
			m_Aim.Feet = glm::vec2(m_Player->GetFeet().x, m_Player->GetFeet().z);
			m_Aim.Yaw = m_Player->GetYaw();
			const PlayerIntent& intent = ActiveIntent();
			if (intent.Move != glm::vec2(0.0f))
				m_Aim.HasMouse = false;
			PlayerIntent stepIntent = intent;
			if (m_Build->GetMode() == BuildMode::Tools && (intent.Interact || intent.Use))
			{
				if (const std::optional<VillagerId> talk = FindTalkTarget(intent))
				{
					const glm::vec2 toVillager = m_Villagers->GetPlace(*talk).Position - m_Aim.Feet;
					if (glm::length(toVillager) > 0.01f)
						m_Player->SetYaw(PlayerMath::YawOf(toVillager));
					if (m_Screens->OpenVillager(*talk))
						stepIntent.Interact = stepIntent.Use = false;
				}
			}
			m_Build->Step(stepIntent, m_Aim);
			if (m_Build->GetAim().FromMouse && intent.Move == glm::vec2(0.0f))
				m_Player->SetYaw(m_Build->GetAim().FaceYaw);
		});
		m_Director->OnStage(SimStage::Sky, [this](ValleyDirector& director, const StepInfo& step)
		{
			if (m_Sky)
				m_Sky->Update(GetLaunchOptions().Freeze ? 0.0f : step.Dt, director.GetCalendar().GetHours(), director.GetCalendar().GetWeather());
		});
		m_Director->OnStage(SimStage::VfxAudio, [this](ValleyDirector& director, const StepInfo& step)
		{
			UpdateVfxAudio(director, step.Dt);
		});
		m_Director->OnStage(SimStage::Camera, [this](ValleyDirector&, const StepInfo& step)
		{
			if (m_Camera && m_Player)
				{
				const PlayerIntent& intent = ActiveIntent();
				m_Camera->Update(step.Dt, m_Player->GetFeet(), intent.CameraSteps, intent.CameraZoomAxis, intent.CameraZoomWheel);
			}
		});
		m_Director->OnStage(SimStage::Ui, [this](ValleyDirector&, const StepInfo&)
		{
			m_Intent.ClearPulses();
		});
	}

	void HearthvaleLayer::BuildValleyScene()
	{
		ReleaseScenePieces();
		m_World.reset();
		m_ValleyScene->Clear();
		m_Ghost.reset();
		if (Application::Get().IsHeadless())
			return;

		const LaunchOptions& options = GetLaunchOptions();
		const Calendar& calendar = m_Director->GetCalendar();
		m_Sky = std::make_unique<Sky>(*m_ValleyScene, !options.NoShadows, !options.NoFog);
		m_Sky->Update(0.0f, calendar.GetHours(), calendar.GetWeather());

		ValleyWorldOptions worldOptions;
		worldOptions.Static = !options.NoStatic;
		m_World = std::make_unique<ValleyWorld>(*m_ValleyScene, m_Director->GetGrid(), worldOptions);
		m_World->Sync();

		Player::SpawnFloor(*m_ValleyScene, m_Director->GetGrid().GetWidth(), m_Director->GetGrid().GetHeight());

		m_FarmerAssets = std::make_unique<FarmerAssets>();
		if (!m_FarmerAssets->IsUsable())
		{
			DE_WARN("Hearthvale: the character models did not load; using the placeholder bodies");
		}

		const LandmarkSpec& home = GetLandmarkSpec(Landmark::FarmHouse);
		const glm::vec3 feet((static_cast<float>(home.DoorX) + 0.5f) * TILE_SIZE, GROUND_TOP + PLAYER_SPAWN_LIFT,
			(static_cast<float>(home.DoorY) + 1.5f) * TILE_SIZE);
		m_Player = std::make_unique<Player>(*m_ValleyScene, feet, options.FarmerModel ? m_FarmerAssets.get() : nullptr);
		m_Camera = std::make_unique<CameraRig>(*m_ValleyScene, feet);
		m_VillagerWorld = std::make_unique<VillagerWorld>(*m_ValleyScene, m_FarmerAssets.get());
		m_RemoteFarmers = std::make_unique<RemoteFarmers>(*m_ValleyScene, m_FarmerAssets.get());
		if (ANIMALS_ENABLED)
			m_AnimalWorld = std::make_unique<AnimalWorld>(*m_ValleyScene);
		m_Ghost = std::make_unique<BuildGhost>(*m_ValleyScene);
		m_Ui = std::make_unique<GameUi>(*m_Director, m_State.Pack, *m_Build, *m_Screens);
		m_Fade = std::make_unique<FadeOverlay>();

		m_Vfx = std::make_unique<Vfx>(*m_ValleyScene, !options.NoParticles);
		m_Lights = std::make_unique<NightLights>(*m_ValleyScene, m_Director->GetGrid(), *m_Vfx);
		m_Audio = std::make_unique<GameAudio>(calendar.GetSeason());
		m_LightsSeenCells = ~0ull;
		m_LastCoins = m_State.Pack.GetCoins();
		m_LastSlot = m_State.Pack.GetSelectedSlot();
		m_ScreenWasOpen = false;
	}

	void HearthvaleLayer::UpdateVfxAudio(const ValleyDirector& director, float dt)
	{
		const Calendar& calendar = director.GetCalendar();
		m_WeatherFx.SetWeather(calendar.GetWeather());
		if (!m_Camera || !m_Player)
			return;

		const float hours = calendar.GetHours();
		const Season season = calendar.GetSeason();
		const Weather weather = m_WeatherFx.GetWeather();
		const glm::vec3 focus = m_Camera->GetFocus();

		if (m_Lights)
		{
			if (m_World && m_World->GetCellsRebuiltTotal() != m_LightsSeenCells)
			{
				m_LightsSeenCells = m_World->GetCellsRebuiltTotal();
				m_Lights->Rescan();
			}
			const Window& window = Application::Get().GetWindow();
			const float aspect = static_cast<float>(window.GetWidth()) / (std::max)(1.0f, static_cast<float>(window.GetHeight()));
			m_Lights->Update(dt, NightCurve::LampAmount(hours, weather), NightCurve::ChimneyAmount(hours, season),
				m_ValleyScene->GetActiveCameraViewProjection(aspect), focus);
		}

		if (m_Vfx)
		{
			VfxFrame frame;
			frame.Focus = focus;
			frame.WeatherNow = weather;
			frame.FireflyAmount = NightCurve::FireflyAmount(hours, season, weather);
			frame.MistAmount = NightCurve::MistAmount(hours, season, weather);
			m_Vfx->Update(frame);
		}

		if (m_Audio)
		{
			const glm::vec3 feet = m_Player->GetFeet();
			const float moved = m_HasLastFeet ? glm::length(glm::vec2(feet.x - m_LastFeet.x, feet.z - m_LastFeet.z)) : 0.0f;
			m_LastFeet = feet;
			m_HasLastFeet = true;

			AudioFrame& frame = m_AudioFrame;
			frame.Dt = dt;
			frame.Hours = hours;
			frame.SeasonNow = season;
			frame.WeatherNow = weather;
			frame.Listener = m_Camera->GetEntity().GetComponent<Transform3DComponent>().Position;
			frame.Feet = feet;
			frame.Walked = moved < FOOTSTEP_MAX_JUMP ? moved : 0.0f;
			const TileGrid& grid = director.GetGrid();
			const int tileX = static_cast<int>(std::floor(feet.x / TILE_SIZE));
			const int tileY = static_cast<int>(std::floor(feet.z / TILE_SIZE));
			frame.Under = grid.InBounds(tileX, tileY) ? grid.GetGround(tileX, tileY) : Ground::Grass;
			frame.Chickens.clear();
			if (m_AnimalSim)
			{
				for (const AnimalMotion& motion : m_AnimalSim->GetMotions())
				{
					if (motion.Kind == AnimalKind::Chicken)
						frame.Chickens.emplace_back(motion.Position.x, GROUND_TOP, motion.Position.y);
				}
			}
			m_Audio->Update(frame);
		}
	}

	void HearthvaleLayer::OnActionFeedback(ActionFeedback feedback, int x, int y)
	{
		if (!m_Audio && !m_Vfx)
			return;
		const glm::vec3 at((static_cast<float>(x) + 0.5f) * TILE_SIZE, GROUND_TOP, (static_cast<float>(y) + 0.5f) * TILE_SIZE);
		const auto sound = [&](Sfx sfx)
		{
			if (m_Audio)
				m_Audio->PlayAt(sfx, at);
		};
		const auto burst = [&](VfxBurst kind)
		{
			if (m_Vfx)
				m_Vfx->Burst(kind, at);
		};
		switch (feedback)
		{
			case ActionFeedback::Till:    sound(Sfx::ToolHoe); burst(VfxBurst::Dust); break;
			case ActionFeedback::Water:   sound(Sfx::ToolWater); burst(VfxBurst::Spray); break;
			case ActionFeedback::Plant:   sound(Sfx::Plant); break;
			case ActionFeedback::Harvest: sound(Sfx::Harvest); burst(VfxBurst::Harvest); break;
			case ActionFeedback::Chop:    sound(Sfx::ToolAxe); burst(VfxBurst::Chips); break;
			case ActionFeedback::Mine:    sound(Sfx::ToolPick); burst(VfxBurst::Dust); break;
			case ActionFeedback::Cut:     sound(Sfx::ToolScythe); break;
			case ActionFeedback::Place:   sound(Sfx::Place); burst(VfxBurst::Dust); break;
			case ActionFeedback::Remove:  sound(Sfx::Remove); burst(VfxBurst::Dust); break;
			case ActionFeedback::Denied:
				if (m_Audio)
					m_Audio->Play(Sfx::UiError);
				break;
		}
	}

	void HearthvaleLayer::PollUiSounds()
	{
		if (!m_Audio || !m_Screens)
			return;
		const bool open = m_Screens->IsOpen();
		if (open != m_ScreenWasOpen)
			m_Audio->Play(open ? Sfx::UiOpen : Sfx::UiClose);
		m_ScreenWasOpen = open;

		const int coins = m_State.Pack.GetCoins();
		if (coins > m_LastCoins)
			m_Audio->Play(Sfx::UiCoin);
		m_LastCoins = coins;

		const int slot = m_State.Pack.GetSelectedSlot();
		if (slot != m_LastSlot)
			m_Audio->Play(Sfx::UiFocus);
		m_LastSlot = slot;
	}

	const PlayerIntent& HearthvaleLayer::ActiveIntent() const
	{
		const bool blocked = (m_Sleep && m_Sleep->BlocksInput()) || (m_Screens && m_Screens->IsOpen());
		return blocked ? m_NoIntent : m_Intent;
	}

	void HearthvaleLayer::UpdateMouseAim()
	{
		const glm::vec2 mouse = Input::GetMousePosition();
		const bool moved = m_MouseSeen && mouse != m_LastMouse;
		m_LastMouse = mouse;
		m_MouseSeen = true;
		if (!moved && !m_Aim.HasMouse)
			return;

		const Window& window = Application::Get().GetWindow();
		m_MouseRay = m_ValleyScene->ScreenPointToRay(mouse, glm::vec2(static_cast<float>(window.GetWidth()), static_cast<float>(window.GetHeight())));
		glm::vec3 hit(0.0f);
		m_Aim.HasMouse = m_MouseRay.IntersectGroundPlane(GROUND_TOP, hit);
		m_Aim.MouseGround = glm::vec2(hit.x, hit.z);
	}

	std::optional<VillagerId> HearthvaleLayer::FindTalkTarget(const PlayerIntent& intent) const
	{
		const VillagerPlaces& places = m_Villagers->GetPlaces();
		if (m_Aim.HasMouse && m_VillagerWorld)
		{
			const std::optional<VillagerId> hit = m_VillagerWorld->Pick(m_MouseRay, VILLAGER_PICK_RAY_LENGTH);
			if (hit && glm::length(places[static_cast<size_t>(*hit)].Position - m_Aim.Feet) <= VILLAGER_PICK_REACH)
				return hit;
		}
		if (!intent.Interact)
			return std::nullopt;
		const std::optional<VillagerPick> nearby = PickNearby(places, m_Aim.Feet, m_Aim.Yaw, VILLAGER_TALK_RADIUS, VILLAGER_TALK_ARC_DEG);
		if (!nearby)
			return std::nullopt;
		return nearby->Who;
	}

	void HearthvaleLayer::RunChecks()
	{
		if (GetLaunchOptions().NetLoopback > 0)
		{
			if (!m_NetChecks)
				m_NetChecks = std::make_unique<NetCheckRun>(GetLaunchOptions());
			if (!m_NetChecks->Tick(m_Report))
				return;

			m_NetChecks.reset();
			m_ChecksDone = true;
			m_Report.LogSummary();
			if (Application::Get().IsHeadless())
				Application::Get().Close();
			return;
		}

		if (!m_SimChecksDone)
		{
			m_SimChecksDone = true;
			RunSimChecks(m_Report);
			if (!Application::Get().IsHeadless() && m_World)
				m_StaticChecks = std::make_unique<StaticCheckRun>();
		}
		if (m_StaticChecks && !m_StaticChecks->Tick(m_Report, *m_Director, *m_World, Application::Get().GetRenderer3D().GetStatistics().StaticCellsBaked))
			return;

		m_StaticChecks.reset();
		if (!m_LifeChecksStarted)
		{
			m_LifeChecksStarted = true;
			if (!Application::Get().IsHeadless() && m_VillagerWorld)
				m_LifeChecks = std::make_unique<LifeWorldCheckRun>();
		}
		if (m_LifeChecks && !m_LifeChecks->Tick(m_Report, *m_Director, *m_Villagers, m_VillagerWorld.get(), m_AnimalWorld.get(), m_State.Animals))
			return;

		m_LifeChecks.reset();
		if (!m_UiChecksStarted)
		{
			m_UiChecksStarted = true;
			if (!Application::Get().IsHeadless() && m_Ui && m_Screens && !GetLaunchOptions().Autoplay)
				m_UiChecks = std::make_unique<UiCheckRun>();
		}
		if (m_UiChecks && !m_UiChecks->Tick(m_Report, *m_Ui, *m_Screens, m_State.Pack, *m_Build, *m_Director))
			return;

		m_UiChecks.reset();
		if (!m_ReplaceChecksStarted)
		{
			m_ReplaceChecksStarted = true;
			if (!Application::Get().IsHeadless() && m_World)
				m_ReplaceChecks = std::make_unique<ReplaceCheckRun>();
		}
		if (m_ReplaceChecks && !m_ReplaceChecks->Tick(m_Report, *m_Director, m_State, *m_World, [this] { OnGameReplaced(); }))
			return;

		m_ReplaceChecks.reset();
		m_ChecksDone = true;
		m_Report.LogSummary();
		if (Application::Get().IsHeadless())
			Application::Get().Close();
	}

	void HearthvaleLayer::OnUpdate(float deltaTime)
	{
		const LaunchOptions& options = GetLaunchOptions();

		if (options.Check && !m_ChecksDone)
		{
			RunChecks();
			if (m_ChecksDone && Application::Get().IsHeadless())
				return;
		}

		if (m_Player && !options.Autoplay)
		{
			PollPlayerIntent(m_Intent);
			if (m_Screens)
				m_Screens->Update(m_Intent, m_Sleep && m_Sleep->BlocksInput());
			UpdateMouseAim();
		}
		UpdateCoopBeforeStep();

		const bool headless = Application::Get().IsHeadless();
		const bool days = options.Days > 0;
		const int checkSteps = m_LifeChecks ? m_LifeChecks->GetStepsPerFrame() : 1;
		const float step = options.FixedDt > 0.0f ? options.FixedDt : checkSteps > 1 ? SIM_STEP_SECONDS : deltaTime;
		const float animationDt = options.Freeze ? 0.0f : step;
		int steps = options.FixedDt > 0.0f ? options.StepsPerFrame : 1;
		if (days && !options.HasStepsPerFrame)
			steps = headless ? DAY_TICKS : DAYS_STEPS_WINDOWED;
		steps = (std::max)(steps, checkSteps);
		const float simSeconds = days ? SIM_STEP_SECONDS : step;
		if (m_Saves && !(m_Screens && m_Screens->IsOpen()))
			m_Saves->AddPlayTime(simSeconds * static_cast<float>(steps));

		PerfSample perf{};
		const auto perfAdd = [&perf](PerfMetric metric, float value) { perf[static_cast<size_t>(metric)] += value; };
		Timer timer;
		for (int i = 0; i < steps && !m_AutoplayDone; ++i)
		{
			timer.Reset();
			if (days)
				m_Director->Step();
			else
				m_Director->Advance(step, SIM_MAX_STEPS_REAL_TIME);
			perfAdd(PerfMetric::Sim, timer.ElapsedMillis());
			if (days && headless)
				continue;
			timer.Reset();
			// MoveKinematic covers exactly the next physics step, so the villagers sync before every scene step.
			if (m_VillagerWorld)
				m_VillagerWorld->Sync(m_Villagers->GetPlaces(), animationDt);
			perfAdd(PerfMetric::Sync, timer.ElapsedMillis());
			timer.Reset();
			m_SceneManager.OnUpdate(animationDt);
			perfAdd(PerfMetric::Scene, timer.ElapsedMillis());
		}

		UpdateCoopAfterStep(animationDt);
		timer.Reset();
		if (m_World)
			m_World->Sync();
		if (m_AnimalWorld)
			m_AnimalWorld->Sync(m_State.Animals, *m_AnimalSim, animationDt);
		perfAdd(PerfMetric::Sync, timer.ElapsedMillis());
		PollUiSounds();
		timer.Reset();
		if (m_Ui)
			m_Ui->Draw(deltaTime);
		perfAdd(PerfMetric::Ui, timer.ElapsedMillis());
		if (m_Ghost && m_Build)
			m_Ghost->Update(*m_Build, m_Director->GetGrid());
		if (m_Fade && m_Sleep)
			m_Fade->Draw(m_Sleep->GetAlpha());
		timer.Reset();
		m_SceneManager.OnRender();
		perfAdd(PerfMetric::Render, timer.ElapsedMillis());

		if (options.Perf)
		{
			perfAdd(PerfMetric::Frame, deltaTime * 1000.0f);
			if (!headless)
				perfAdd(PerfMetric::DrawCalls, static_cast<float>(Application::Get().GetRenderer3D().GetStatistics().DrawCalls));
			RecordPerf(perf);
		}
	}

	void HearthvaleLayer::RecordPerf(const PerfSample& sample)
	{
		if (!m_Perf)
		{
			if (m_PerfReported)
				return;
			m_Perf = std::make_unique<PerfWindow>(PERF_WARMUP_FRAMES, PERF_WINDOW_FRAMES);
		}
		m_Perf->Add(sample);
		if (!m_Perf->IsDone())
			return;

		DE_INFO("[PERF] {} frames after {} warm-up frames", m_Perf->GetCounted(), m_Perf->GetWarmup());
		for (size_t i = 0; i < static_cast<size_t>(PerfMetric::Count); ++i)
		{
			const PerfMetric metric = static_cast<PerfMetric>(i);
			if (metric == PerfMetric::DrawCalls)
				DE_INFO("[PERF] {}: mean {:.0f} max {:.0f}", ToString(metric), m_Perf->Mean(metric), m_Perf->Max(metric));
			else
				DE_INFO("[PERF] {}: mean {:.3f} ms max {:.3f} ms", ToString(metric), m_Perf->Mean(metric), m_Perf->Max(metric));
		}
		if (!Application::Get().IsHeadless())
		{
			for (const GpuTimerStats& timer : Renderer::GetGpuTimers())
				DE_INFO("[PERF] GPU {}: mean {:.3f} ms max {:.3f} ms over {} frames", timer.Name, timer.MeanMs, timer.MaxMs, timer.Samples);
		}
		m_Perf.reset();
		m_PerfReported = true;
		Application::Get().Close();
	}

	void HearthvaleLayer::FinishAutoplay()
	{
		m_AutoplayDone = true;
		if (m_Bot)
			DE_INFO("[Autoplay] {} days: coins {}, {}", m_DaysPlayed, m_State.Pack.GetCoins(), FormatAutoplayStats(m_Bot->GetStats()));
		Application::Get().Close();
	}

	void HearthvaleLayer::OnEvent(Event& e)
	{
		if (!m_Screens || !m_Screens->IsTextEntry())
			return;
		EventDispatcher dispatcher(e);
		dispatcher.Dispatch<KeyTypedEvent>([this](KeyTypedEvent& typed)
		{
			m_Screens->TypeText(typed.GetCodepoint());
			return true;
		});
		dispatcher.Dispatch<KeyPressedEvent>([this](KeyPressedEvent& pressed)
		{
			if (pressed.GetKeyCode() != KeyCode::Backspace)
				return false;
			m_Screens->EraseText();
			return true;
		});
	}

	CoopServices HearthvaleLayer::MakeCoopServices()
	{
		CoopServices coop;
		coop.Host = [this](std::string& message) { return HostCoop(message); };
		coop.Join = [this](const std::string& address, uint16_t port, std::string& message) { return JoinCoop(address, port, message); };
		coop.StartBrowse = [this]
		{
			if (!m_Net->IsBrowsing() && !m_Net->StartBrowse())
				DE_WARN("Hearthvale: LAN browse: {}", m_Net->GetLastError());
		};
		coop.StopBrowse = [this] { m_Net->StopBrowse(); };
		coop.LanGames = [this]
		{
			std::vector<LanGameEntry> games;
			for (const Net::LanHostInfo& host : m_Net->GetLanHosts())
			{
				LanGameEntry& game = games.emplace_back();
				game.Name = host.Name;
				game.Address = host.Address;
				game.Port = host.GamePort;
				game.Seated = host.SeatsTaken;
				game.MaxSeats = host.SeatsMax;
				game.Joinable = host.Accepting && host.ProtocolMatches && host.ContentMatches && host.SeatsTaken < host.SeatsMax;
			}
			return games;
		};
		coop.Lobby = [this]
		{
			LobbyView view;
			view.Hosting = m_Net->IsHost();
			view.Seated = m_Net->GetLocalSeat() >= 0;
			const Net::Session& session = m_Net->GetSession();
			for (int slot = 0; slot < session.MaxSlots(); ++slot)
			{
				if (session.SlotTaken(slot))
					view.Names.push_back(session.NameOf(slot));
			}
			view.Players = static_cast<int>(view.Names.size());
			view.Expected = view.Hosting ? GetLaunchOptions().Players : session.MaxSlots();
			if (m_Net->GetState() == Networking::NetState::Joining)
				view.Status = "Connecting to the host...";
			return view;
		};
		coop.StartNow = [this]
		{
			if (m_Coop)
				m_Coop->RequestStart();
		};
		coop.Leave = [this] { m_CoopLeaveRequested = true; };
		coop.InGame = [this] { return m_Coop != nullptr; };
		coop.IsGuest = [this] { return m_Coop && !m_Coop->IsHost(); };
		return coop;
	}

	bool HearthvaleLayer::HostCoop(std::string& message)
	{
		if (!m_Net || m_Coop)
		{
			message = "Already in a co-op game";
			return false;
		}
		const uint16_t port = GetLaunchOptions().HostPort != 0 ? GetLaunchOptions().HostPort : Networking::NetLayer::DEFAULT_PORT;
		if (!m_Net->Host(port))
		{
			message = m_Net->GetLastError();
			return false;
		}
		StartCoop();
		return true;
	}

	bool HearthvaleLayer::JoinCoop(const std::string& address, uint16_t port, std::string& message)
	{
		if (!m_Net || m_Coop)
		{
			message = "Already in a co-op game";
			return false;
		}
		if (!m_Net->Join(address, port != 0 ? port : Networking::NetLayer::DEFAULT_PORT))
		{
			message = m_Net->GetLastError();
			return false;
		}
		StartCoop();
		return true;
	}

	void HearthvaleLayer::StartCoop()
	{
		CoopParams params;
		params.ExpectedPlayers = GetLaunchOptions().Players;
		params.ResumeOnStart = true;
		m_Coop = std::make_unique<CoopSession>(CoopRefs{ *m_Director, m_State, *m_Sleep, *m_Villagers, *m_Build, *m_Net, *m_CoopNet, m_AnimalSim.get(), nullptr }, params);
		m_Coop->SetGridDirtyHandler([this](const TileRect& area)
		{
			if (m_World)
				m_World->MarkArea(area.X, area.Y, area.W, area.H);
			if (m_Villagers)
				m_Villagers->InvalidatePlans();
		});
		m_Coop->SetDayRolledHandler([this]
		{
			if (m_World)
				m_World->OnDayRoll();
		});
		m_Coop->SetStartedHandler([this]
		{
			if (!m_Coop->IsHost())
			{
				// A guest plays the host's world: its own slot must not be overwritten by an autosave.
				m_Saves->ForgetActiveSlot();
				OnGameReplaced();
			}
			m_Screens->CloseAll();
		});
		m_CoopLeaveRequested = false;
		m_BedWaitingShown = -1;
		m_SaySeen = 0;
		m_Screens->SetPausesTime(false);
		m_Director->SetTimePaused(true);
	}

	void HearthvaleLayer::EndCoop(std::string message)
	{
		DE_INFO("Hearthvale: co-op ended: {}", message);
		m_Coop.reset();
		m_Net->Close();
		m_CoopLeaveRequested = false;
		if (m_RemoteFarmers)
			m_RemoteFarmers->Clear();
		m_Screens->SetFarmActions(nullptr);
		m_Dialogue->SetFarmActions(nullptr);
		m_Director->SetTimePaused(false);
		m_Screens->SetPausesTime(true);
		m_Screens->ReturnToTitle(std::move(message));
	}

	void HearthvaleLayer::UpdateCoopBeforeStep()
	{
		if (!m_Coop)
			return;
		std::string reason;
		if (m_CoopLeaveRequested)
			reason = "You left the game";
		else if (m_Coop->IsHostLost())
			reason = m_Coop->GetLeaveReason();
		else if (m_Net->GetState() == Networking::NetState::Offline)
			reason = m_Net->GetLastError().empty() ? std::string("Lost the connection") : m_Net->GetLastError();
		if (!reason.empty())
		{
			EndCoop(std::move(reason));
			return;
		}

		FarmActions& actions = m_Coop->GetFarmActions();
		m_Screens->SetFarmActions(&actions);
		m_Dialogue->SetFarmActions(&actions);
		if (m_Player)
		{
			const glm::vec3 feet = m_Player->GetFeet();
			m_Coop->SetLocalPose(glm::vec2(feet.x, feet.z), m_Player->GetYaw());
		}
		if (m_Coop->LocalInBed() && ActiveIntent().Move != glm::vec2(0.0f))
			m_Coop->LeaveBed();
	}

	void HearthvaleLayer::UpdateCoopAfterStep(float dt)
	{
		if (!m_Coop)
			return;
		m_Coop->Update();
		if (m_RemoteFarmers)
			m_RemoteFarmers->Sync(m_Coop->GetFarmers(), dt);
		if (m_Coop->GetSaySerial() != m_SaySeen)
		{
			m_SaySeen = m_Coop->GetSaySerial();
			m_Screens->Say(m_Coop->GetLastSay());
		}

		const bool inBed = m_Coop->IsRunning() && m_Coop->LocalInBed() && !m_Sleep->BlocksInput();
		const int waiting = inBed ? (std::max)(0, m_Net->GetSeatedCount() - m_Coop->BedCount()) : 0;
		if (waiting > 0 && waiting != m_BedWaitingShown)
			m_Screens->Say(waiting == 1 ? std::string("Waiting for 1 more player") : "Waiting for " + std::to_string(waiting) + " more players");
		m_BedWaitingShown = waiting;
	}

	void HearthvaleLayer::StartCoopFromLaunch()
	{
		const LaunchOptions& options = GetLaunchOptions();
		if (!m_Net)
			return;
		std::string message;
		if (options.Host)
		{
			if (HostCoop(message))
			{
				m_Screens->CloseAll();
				m_Screens->OpenLobby();
				return;
			}
		}
		else if (!options.Join.empty())
		{
			std::string address = options.Join;
			uint16_t port = 0;
			const size_t colon = address.find(':');
			if (colon != std::string::npos && address.find(':', colon + 1) == std::string::npos)
			{
				const std::string portText = address.substr(colon + 1);
				const int value = portText.empty() || portText.size() > 5 || portText.find_first_not_of("0123456789") != std::string::npos ? 0 : std::stoi(portText);
				if (value < 1 || value > 65535)
					DE_WARN("Hearthvale: --join={} has a bad port; using the default", options.Join);
				else
					port = static_cast<uint16_t>(value);
				address.resize(colon);
			}
			if (JoinCoop(address, port, message))
			{
				m_Screens->CloseAll();
				m_Screens->OpenLobby();
				return;
			}
		}
		else if (options.Lan)
		{
			m_Screens->CloseAll();
			m_Screens->OpenTitle();
			m_Screens->OpenLanBrowse();
			return;
		}
		else
			return;
		DE_WARN("Hearthvale: co-op: {}", message);
		m_Screens->ReturnToTitle(message);
	}

}
