#include <doctest/doctest.h>

#include <DingoEngine/Asset/Prefab.h>
#include <DingoEngine/Core/SaveData.h>
#include <DingoEngine/Networking/NetLayer.h>
#include <DingoEngine/Networking/NetScene.h>
#include <DingoEngine/Scene/Components.h>
#include <DingoEngine/Scene/Entity.h>
#include <DingoEngine/Scene/Scene.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

using namespace Dingo;
using namespace Dingo::Networking;

namespace
{
	constexpr float k_Frame = 1.0f / 60.0f;
	constexpr uint16_t k_BoxKind = 1;
	constexpr uint16_t k_TreeKind = 2;

	struct SceneClock
	{
		std::chrono::steady_clock::time_point Now = std::chrono::steady_clock::time_point(std::chrono::hours(1));
	};

	NetParams Conditioned(SceneClock& clock, const char* name)
	{
		NetParams params;
		params.PlayerName = name;
		params.LagMs = 100.0f;
		params.LossPercent = 5.0f;
		params.Clock = [&clock] { return clock.Now; };
		return params;
	}

	Entity SpawnBox(Scene& scene, const NetSpawn& spawn)
	{
		Entity entity = scene.CreateEntityWithUUID(spawn.EntityId, "Box");
		entity.AddComponent<Transform3DComponent>();
		return entity;
	}

	struct Peer
	{
		Peer(SceneClock& clock, const char* name, NetSceneParams params = {})
			: Layer(Conditioned(clock, name)), World(name, SceneParams{ .FixedTick = true, .InterpolatePhysics = false }), Net(Layer, std::move(params))
		{
			Layer.OnAttach();
			Net.RegisterKind(k_BoxKind, NetKind{ .Spawn = SpawnBox });
			Net.Bind(World);
		}

		~Peer()
		{
			Net.Unbind();
			Layer.OnDetach();
		}

		NetLayer Layer;
		Scene World;
		NetScene Net;
	};

	struct Pair
	{
		explicit Pair(const NetSceneParams& params = {}, const NetSceneParams* clientParams = nullptr)
			: Host(Clock, "Host", params), Client(Clock, "Guest", clientParams ? *clientParams : params), Params(params)
		{
		}

		SceneClock Clock;
		Peer Host;
		Peer Client;
		NetSceneParams Params;
		std::unique_ptr<Peer> Late;

		Peer& AddLate()
		{
			Late = std::make_unique<Peer>(Clock, "Late", Params);
			Late->World.OnStart();
			return *Late;
		}

		void Frame(int frames = 1)
		{
			for (int i = 0; i < frames; i++)
			{
				Clock.Now += std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(k_Frame));
				Peer* peers[] = { &Host, &Client, Late.get() };
				for (Peer* peer : peers)
				{
					if (peer)
						peer->Layer.OnUpdate(k_Frame);
				}
				for (Peer* peer : peers)
				{
					if (peer)
						peer->World.OnUpdate(k_Frame);
				}
				for (Peer* peer : peers)
				{
					if (peer)
						peer->Layer.OnLateUpdate(k_Frame);
				}
			}
		}

		bool Connect()
		{
			Host.World.OnStart();
			Client.World.OnStart();
			if (!Host.Layer.HostLoopback() || !Client.Layer.JoinLoopback(Host.Layer))
				return false;
			for (int i = 0; i < 300 && Client.Net.GetReplicator().GetSyncState() != Net::SyncState::Ready; i++)
				Frame();
			return Client.Layer.GetState() == NetState::Joined && Client.Net.GetReplicator().GetSyncState() == Net::SyncState::Ready;
		}

		template<typename Predicate>
		int FramesUntil(Predicate predicate, int limit)
		{
			for (int frame = 1; frame <= limit; frame++)
			{
				Frame();
				if (predicate())
					return frame;
			}
			return -1;
		}
	};

	Entity MakeHostBox(Scene& scene, const glm::vec3& position, UUID uuid = UUID())
	{
		Entity entity = uuid ? scene.CreateEntityWithUUID(uuid, "Box") : scene.CreateEntity("Box");
		entity.AddComponent<Transform3DComponent>().Position = position;
		return entity;
	}

	glm::vec3 PositionOf(Entity entity)
	{
		return entity.GetComponent<Transform3DComponent>().Position;
	}

	std::unique_ptr<Prefab> MakeTreePrefab()
	{
		const std::string json =
			"{\"Version\":1,\"Entities\":["
			"{\"UUID\":\"10\",\"Name\":\"Root\"},"
			"{\"UUID\":\"11\",\"Name\":\"A\",\"Parent\":\"10\"},"
			"{\"UUID\":\"12\",\"Name\":\"B\",\"Parent\":\"10\"},"
			"{\"UUID\":\"13\",\"Name\":\"C\",\"Parent\":\"11\"}"
			"]}";
		std::string error;
		std::optional<SaveData> data = SaveData::FromJson(json, &error);
		REQUIRE_MESSAGE(data.has_value(), error);
		std::unique_ptr<Prefab> prefab(Prefab::Create(*data, "tree", &error));
		REQUIRE_MESSAGE(prefab != nullptr, error);
		return prefab;
	}

	std::vector<std::pair<std::string, uint64_t>> NamesAndIds(Scene& scene)
	{
		std::vector<std::pair<std::string, uint64_t>> result;
		scene.ForEachEntity([&](Entity entity) { result.emplace_back(entity.GetName(), static_cast<uint64_t>(entity.GetUUID())); });
		std::sort(result.begin(), result.end());
		return result;
	}

	struct NamedBox
	{
		static constexpr uint8_t Id = 0x30;
		static constexpr Net::Direction Dir = Net::Direction::ToClients;
		static constexpr Net::Delivery Send = Net::Delivery::Reliable;

		NetId Object = NO_NET_ID;

		void Write(Net::ByteWriter& writer) const { writer.U16(Object); }
		bool Read(Net::ByteReader& reader)
		{
			Object = reader.U16();
			return reader.Ok();
		}
	};

	void AddBoxBody(Entity entity, BodyType3D type, const glm::vec3& halfExtents)
	{
		RigidBody3DComponent body;
		body.Type = type;
		entity.AddComponent<RigidBody3DComponent>(body);
		BoxCollider3DComponent collider;
		collider.HalfExtents = halfExtents;
		entity.AddComponent<BoxCollider3DComponent>(collider);
	}
}

TEST_CASE("NetScene: a replicated entity spawns on the client with the host's UUID, payload and NetId")
{
	Pair pair;
	std::vector<uint8_t> payload;
	pair.Client.Net.RegisterKind(k_BoxKind, NetKind{ .Spawn = [&](Scene& scene, const NetSpawn& spawn)
	{
		payload.assign(spawn.Payload.begin(), spawn.Payload.end());
		return SpawnBox(scene, spawn);
	} });
	REQUIRE(pair.Connect());

	Entity box = MakeHostBox(pair.Host.World, { 1.0f, 2.0f, 3.0f });
	const uint8_t bytes[] = { 7, 8, 9 };
	const NetId id = pair.Host.Net.Replicate(box, k_BoxKind, bytes);
	REQUIRE(id != NO_NET_ID);
	CHECK(pair.Host.Net.GetNetId(box) == id);
	CHECK(pair.Host.Net.Owns(box));

	const int frames = pair.FramesUntil([&] { return pair.Client.Net.GetEntity(id).IsValid(); }, 60);
	REQUIRE(frames > 0);
	Entity proxy = pair.Client.Net.GetEntity(id);
	CHECK(proxy.GetUUID() == box.GetUUID());
	CHECK(pair.Client.Net.GetNetId(proxy) == id);
	CHECK(pair.Client.Net.OwnerOf(proxy) == Net::HOST_SLOT);
	CHECK_FALSE(pair.Client.Net.Owns(proxy));
	CHECK(payload == std::vector<uint8_t>{ 7, 8, 9 });

	pair.Frame(30);
	CHECK(glm::length(PositionOf(proxy) - glm::vec3(1.0f, 2.0f, 3.0f)) < 0.02f);
}

TEST_CASE("NetScene: destroying the host entity despawns it on the client")
{
	Pair pair;
	REQUIRE(pair.Connect());
	Entity box = MakeHostBox(pair.Host.World, { 0.0f, 0.0f, 0.0f });
	const NetId id = pair.Host.Net.Replicate(box, k_BoxKind);
	REQUIRE(pair.FramesUntil([&] { return pair.Client.Net.GetEntity(id).IsValid(); }, 60) > 0);
	const UUID uuid = box.GetUUID();

	std::vector<NetSceneEvent::Kind> events;
	pair.Client.Net.SetEventHandler([&](const NetSceneEvent& e) { events.push_back(e.Type); });

	pair.Host.World.DestroyEntity(box);
	CHECK(pair.Host.Net.GetEntity(id).IsValid() == false);
	const int frames = pair.FramesUntil([&] { return !pair.Client.World.GetEntityByUUID(uuid).IsValid(); }, 30);
	CHECK(frames > 0);
	CHECK(frames <= 12);
	CHECK(std::find(events.begin(), events.end(), NetSceneEvent::Kind::Despawning) != events.end());
	CHECK(pair.Client.Net.GetEntity(id).IsValid() == false);
}

TEST_CASE("NetScene: a proxy follows a steadily moving host entity at a constant lag")
{
	Pair pair;
	REQUIRE(pair.Connect());
	Entity box = MakeHostBox(pair.Host.World, { 0.0f, 0.0f, 0.0f });
	const NetId id = pair.Host.Net.Replicate(box, k_BoxKind);
	REQUIRE(pair.FramesUntil([&] { return pair.Client.Net.GetEntity(id).IsValid(); }, 60) > 0);
	Entity proxy = pair.Client.Net.GetEntity(id);

	constexpr float speed = 2.0f;
	float minLag = 1.0e9f;
	float maxLag = -1.0e9f;
	for (int frame = 0; frame < 360; frame++)
	{
		box.GetComponent<Transform3DComponent>().Position.x += speed * k_Frame;
		pair.Frame();
		if (frame < 180)
			continue;
		const float lag = (PositionOf(box).x - PositionOf(proxy).x) / speed;
		minLag = (std::min)(minLag, lag);
		maxLag = (std::max)(maxLag, lag);
	}
	CHECK(minLag > 0.1f);
	CHECK(maxLag < 0.5f);
	CHECK((maxLag - minLag) * speed <= 0.1f);
}

TEST_CASE("NetScene: tracks from a stale owner are dropped after the host takes the entity back")
{
	Pair pair;
	REQUIRE(pair.Connect());
	Entity box = MakeHostBox(pair.Host.World, { 0.0f, 0.0f, 0.0f });
	const NetId id = pair.Host.Net.Replicate(box, k_BoxKind);
	REQUIRE(pair.FramesUntil([&] { return pair.Client.Net.GetEntity(id).IsValid(); }, 60) > 0);
	Entity proxy = pair.Client.Net.GetEntity(id);

	pair.Client.Net.RequestOwnership(proxy);
	REQUIRE(pair.FramesUntil([&] { return pair.Client.Net.Owns(proxy) && pair.Host.Net.OwnerOf(box) == 1; }, 60) > 0);

	for (int frame = 0; frame < 30; frame++)
	{
		proxy.GetComponent<Transform3DComponent>().Position.x += 0.1f;
		pair.Frame();
	}
	CHECK(PositionOf(box).x > 1.0f);

	std::vector<NetSceneEvent::Kind> hostEvents;
	pair.Host.Net.SetEventHandler([&](const NetSceneEvent& e) { hostEvents.push_back(e.Type); });
	pair.Host.Net.RequestOwnership(box);
	REQUIRE(pair.Host.Net.Owns(box));
	box.GetComponent<Transform3DComponent>().Position = { -5.0f, 0.0f, 0.0f };

	for (int frame = 0; frame < 30; frame++)
	{
		if (!pair.Client.Net.Owns(proxy))
			break;
		proxy.GetComponent<Transform3DComponent>().Position.x += 0.1f;
		pair.Frame();
		CHECK(PositionOf(box).x == doctest::Approx(-5.0f));
	}
	pair.Frame(30);
	CHECK(PositionOf(box).x == doctest::Approx(-5.0f));
	CHECK(pair.Host.Net.GetReplicator().DroppedStaleOwner() + pair.Host.Net.GetReplicator().DroppedNotOwner() > 0);
	CHECK(std::find(hostEvents.begin(), hostEvents.end(), NetSceneEvent::Kind::OwnerChanged) != hostEvents.end());
	CHECK(std::abs(PositionOf(proxy).x + 5.0f) < 0.05f);
}

TEST_CASE("NetScene: an inactive entity is not sampled")
{
	Pair pair;
	REQUIRE(pair.Connect());
	Entity box = MakeHostBox(pair.Host.World, { 0.0f, 0.0f, 0.0f });
	const NetId id = pair.Host.Net.Replicate(box, k_BoxKind);
	REQUIRE(pair.FramesUntil([&] { return pair.Client.Net.GetEntity(id).IsValid(); }, 60) > 0);
	Entity proxy = pair.Client.Net.GetEntity(id);
	pair.Frame(30);

	box.SetActive(false);
	box.GetComponent<Transform3DComponent>().Position.x = 4.0f;
	pair.Frame(60);
	CHECK(std::abs(PositionOf(proxy).x) < 0.02f);

	box.SetActive(true);
	pair.Frame(60);
	CHECK(std::abs(PositionOf(proxy).x - 4.0f) < 0.02f);
}

TEST_CASE("NetScene: a prefab spawned with a RootId has the host's UUIDs on the client")
{
	Pair pair;
	std::unique_ptr<Prefab> prefab = MakeTreePrefab();
	const NetKind tree{ .Spawn = [&](Scene& scene, const NetSpawn& spawn)
	{
		PrefabPlacement placement;
		placement.RootId = spawn.EntityId;
		return scene.Instantiate(*prefab, placement);
	} };
	pair.Host.Net.RegisterKind(k_TreeKind, tree);
	pair.Client.Net.RegisterKind(k_TreeKind, tree);
	REQUIRE(pair.Connect());

	PrefabPlacement placement;
	placement.RootId = UUID(0x0BAD'5EED'1234'0001ull);
	Entity root = pair.Host.World.Instantiate(*prefab, placement);
	REQUIRE(root);
	const NetId id = pair.Host.Net.Replicate(root, k_TreeKind);
	REQUIRE(id != NO_NET_ID);
	REQUIRE(pair.FramesUntil([&] { return pair.Client.Net.GetEntity(id).IsValid(); }, 60) > 0);

	const auto hostIds = NamesAndIds(pair.Host.World);
	CHECK(hostIds.size() == 4);
	CHECK(hostIds == NamesAndIds(pair.Client.World));
}

TEST_CASE("NetScene: track bytes reach a proxy without a Transform3D, and ReadTrack may destroy it")
{
	constexpr uint16_t k_CounterKind = 3;
	Pair pair;
	uint8_t counter = 0;
	pair.Host.Net.RegisterKind(k_CounterKind, NetKind{ .Spawn = SpawnBox, .WriteTrack = [&](Entity, Net::ByteWriter& writer) { writer.U8(counter); } });
	std::vector<std::pair<uint64_t, uint8_t>> reads;
	pair.Client.Net.RegisterKind(k_CounterKind, NetKind{
		.Spawn = [](Scene& scene, const NetSpawn& spawn) { return scene.CreateEntityWithUUID(spawn.EntityId, "Counter"); },
		.ReadTrack = [&](Entity entity, Net::ByteReader& reader)
		{
			const uint8_t value = reader.U8();
			reads.emplace_back(static_cast<uint64_t>(entity.GetUUID()), value);
			if (value >= 20 && entity.GetName() == "Counter")
				pair.Client.World.DestroyEntity(entity);
		} });
	REQUIRE(pair.Connect());

	Entity first = pair.Host.World.CreateEntity("Counter");
	Entity second = pair.Host.World.CreateEntity("Counter");
	const NetId firstId = pair.Host.Net.Replicate(first, k_CounterKind);
	const NetId secondId = pair.Host.Net.Replicate(second, k_CounterKind);
	REQUIRE(pair.FramesUntil([&] { return pair.Client.Net.GetEntity(firstId).IsValid() && pair.Client.Net.GetEntity(secondId).IsValid(); }, 60) > 0);
	CHECK_FALSE(pair.Client.Net.GetEntity(firstId).HasComponent<Transform3DComponent>());

	const int frames = pair.FramesUntil([&]
	{
		counter = static_cast<uint8_t>((std::min)(counter + 1, 250));
		return !pair.Client.World.GetEntityByUUID(first.GetUUID()).IsValid() && !pair.Client.World.GetEntityByUUID(second.GetUUID()).IsValid();
	}, 240);
	CHECK(frames > 0);
	CHECK_FALSE(reads.empty());
	CHECK(std::any_of(reads.begin(), reads.end(), [](const auto& read) { return read.second > 0 && read.second < 20; }));
	CHECK(pair.Client.Net.GetEntity(firstId).IsValid() == false);
	CHECK(pair.Client.Net.GetEntity(secondId).IsValid() == false);
	CHECK(pair.Host.Net.GetEntity(firstId).IsValid());
	pair.Frame(30);
}

TEST_CASE("NetScene: a Dynamic body is Kinematic as a proxy and Dynamic again once owned")
{
	Pair pair;
	const UUID boxId(0x0B0C'0000'0000'0007ull);
	Entity floor = pair.Host.World.CreateEntity("Floor");
	floor.AddComponent<Transform3DComponent>();
	AddBoxBody(floor, BodyType3D::Static, { 10.0f, 0.5f, 10.0f });
	Entity box = MakeHostBox(pair.Host.World, { 0.0f, 1.0f, 0.0f }, boxId);
	AddBoxBody(box, BodyType3D::Dynamic, { 0.5f, 0.5f, 0.5f });
	Entity proxy = MakeHostBox(pair.Client.World, { 0.0f, 1.0f, 0.0f }, boxId);
	AddBoxBody(proxy, BodyType3D::Dynamic, { 0.5f, 0.5f, 0.5f });
	REQUIRE(pair.Connect());

	const NetId id = pair.Host.Net.Replicate(box, k_BoxKind);
	REQUIRE(pair.FramesUntil([&] { return pair.Client.Net.GetEntity(id).IsValid(); }, 60) > 0);
	CHECK(pair.Client.Net.GetEntity(id) == proxy);
	pair.Frame(60);
	CHECK(PositionOf(box).y == doctest::Approx(1.0f).epsilon(0.02));
	CHECK(PositionOf(proxy).y == doctest::Approx(1.0f).epsilon(0.05));

	pair.Client.Net.RequestOwnership(proxy);
	REQUIRE(pair.FramesUntil([&] { return pair.Client.Net.Owns(proxy); }, 60) > 0);
	pair.Frame(60);
	CHECK(PositionOf(proxy).y < -1.0f);
	CHECK(PositionOf(box).y < -0.5f);
	CHECK(pair.Host.Net.OwnerOf(box) == 1);
}

TEST_CASE("NetScene: an ordered message naming a NetId runs after a joining client has built that entity")
{
	Pair pair;
	struct Seen
	{
		NetId Object = NO_NET_ID;
		bool Exists = false;
		int Slot = -1;
	};
	std::vector<Seen> seen;
	pair.Client.Layer.GetRouter().On<NamedBox>([&](int slot, const NamedBox& message)
	{
		seen.push_back({ message.Object, pair.Client.Net.GetEntity(message.Object).IsValid(), slot });
	});

	pair.Host.World.OnStart();
	pair.Client.World.OnStart();
	REQUIRE(pair.Host.Layer.HostLoopback());
	const NetId early = pair.Host.Net.Replicate(MakeHostBox(pair.Host.World, { 0.0f, 0.0f, 0.0f }), k_BoxKind);
	REQUIRE(early != NO_NET_ID);
	REQUIRE(pair.Client.Layer.JoinLoopback(pair.Host.Layer));
	REQUIRE(pair.FramesUntil([&] { return pair.Host.Net.GetReplicator().SlotSyncState(1) == Net::SyncState::Syncing; }, 120) > 0);
	REQUIRE(pair.Client.Net.GetReplicator().GetSyncState() != Net::SyncState::Ready);

	const NetId late = pair.Host.Net.Replicate(MakeHostBox(pair.Host.World, { 1.0f, 0.0f, 0.0f }), k_BoxKind);
	REQUIRE(late != NO_NET_ID);
	CHECK(pair.Host.Net.BroadcastOrdered(NamedBox{ early }) == 1);
	CHECK(pair.Host.Net.SendOrdered(1, NamedBox{ late }));

	REQUIRE(pair.FramesUntil([&] { return seen.size() >= 2; }, 300) > 0);
	REQUIRE(seen.size() == 2);
	CHECK(seen[0].Object == early);
	CHECK(seen[1].Object == late);
	for (const Seen& message : seen)
	{
		CHECK(message.Exists);
		CHECK(message.Slot == Net::HOST_SLOT);
	}

	CHECK_FALSE(pair.Client.Net.SendOrdered(Net::HOST_SLOT, NamedBox{ early }));
	CHECK(pair.Client.Net.BroadcastOrdered(NamedBox{ early }) == 0);
	pair.Frame(10);
	CHECK(seen.size() == 2);
}

TEST_CASE("NetScene: SetState reaches joined peers through OnState and a late joiner as its Spawn payload")
{
	NetSceneParams params;
	params.Replication.BroadcastState = true;
	Pair pair(params);

	struct StateLog
	{
		std::vector<std::vector<uint8_t>> States;
		Entity Last;
	};
	const auto logState = [](StateLog& log)
	{
		return [&log](Entity entity, std::span<const uint8_t> state)
		{
			log.States.emplace_back(state.begin(), state.end());
			log.Last = entity;
		};
	};
	StateLog hostLog;
	StateLog clientLog;
	StateLog lateLog;
	pair.Host.Net.RegisterKind(k_BoxKind, NetKind{ .Spawn = SpawnBox, .OnState = logState(hostLog) });
	pair.Client.Net.RegisterKind(k_BoxKind, NetKind{ .Spawn = SpawnBox, .OnState = logState(clientLog) });
	REQUIRE(pair.Connect());

	Entity box = MakeHostBox(pair.Host.World, { 0.0f, 0.0f, 0.0f });
	const uint8_t first[] = { 1, 2 };
	const NetId id = pair.Host.Net.Replicate(box, k_BoxKind, first);
	REQUIRE(pair.FramesUntil([&] { return pair.Client.Net.GetEntity(id).IsValid(); }, 60) > 0);
	Entity proxy = pair.Client.Net.GetEntity(id);

	const uint8_t second[] = { 3, 4, 5 };
	CHECK(pair.Host.Net.SetState(box, second));
	REQUIRE(pair.FramesUntil([&] { return !clientLog.States.empty(); }, 60) > 0);
	CHECK(clientLog.States.back() == std::vector<uint8_t>{ 3, 4, 5 });
	CHECK(clientLog.Last == proxy);
	CHECK(hostLog.States.empty());

	CHECK_FALSE(pair.Client.Net.SetState(proxy, second));
	CHECK_FALSE(pair.Host.Net.SetState(pair.Host.World.CreateEntity("Plain"), second));

	Peer& late = pair.AddLate();
	std::vector<uint8_t> latePayload;
	late.Net.RegisterKind(k_BoxKind, NetKind{
		.Spawn = [&](Scene& scene, const NetSpawn& spawn)
		{
			latePayload.assign(spawn.Payload.begin(), spawn.Payload.end());
			return SpawnBox(scene, spawn);
		},
		.OnState = logState(lateLog) });
	REQUIRE(late.Layer.JoinLoopback(pair.Host.Layer));
	REQUIRE(pair.FramesUntil([&] { return late.Net.GetEntity(id).IsValid(); }, 300) > 0);
	CHECK(latePayload == std::vector<uint8_t>{ 3, 4, 5 });
	CHECK(lateLog.States.empty());
	CHECK(clientLog.States.size() == 1);

	pair.Client.Net.RequestOwnership(proxy);
	REQUIRE(pair.FramesUntil([&] { return pair.Client.Net.Owns(proxy) && pair.Host.Net.OwnerOf(box) == 1; }, 60) > 0);
	const uint8_t third[] = { 6 };
	CHECK(pair.Client.Net.SetState(proxy, third));
	REQUIRE(pair.FramesUntil([&] { return !hostLog.States.empty() && !lateLog.States.empty(); }, 60) > 0);
	CHECK(hostLog.States.back() == std::vector<uint8_t>{ 6 });
	CHECK(hostLog.Last == box);
	CHECK(lateLog.States.back() == std::vector<uint8_t>{ 6 });
	CHECK(lateLog.Last == late.Net.GetEntity(id));
	CHECK(clientLog.States.size() == 1);
}

TEST_CASE("NetScene: without BroadcastState a client gets OnState for a change made while it was joining, and none after")
{
	Pair pair;
	std::vector<std::vector<uint8_t>> states;
	pair.Client.Net.RegisterKind(k_BoxKind, NetKind{ .Spawn = SpawnBox, .OnState = [&](Entity, std::span<const uint8_t> state)
	{
		states.emplace_back(state.begin(), state.end());
	} });

	pair.Host.World.OnStart();
	pair.Client.World.OnStart();
	REQUIRE(pair.Host.Layer.HostLoopback());
	Entity box = MakeHostBox(pair.Host.World, { 0.0f, 0.0f, 0.0f });
	const uint8_t first[] = { 1 };
	const NetId id = pair.Host.Net.Replicate(box, k_BoxKind, first);
	REQUIRE(id != NO_NET_ID);
	REQUIRE(pair.Client.Layer.JoinLoopback(pair.Host.Layer));
	REQUIRE(pair.FramesUntil([&] { return pair.Host.Net.GetReplicator().SlotSyncState(1) == Net::SyncState::Syncing; }, 120) > 0);
	REQUIRE(pair.Client.Net.GetReplicator().GetSyncState() != Net::SyncState::Ready);

	const uint8_t second[] = { 2 };
	CHECK(pair.Host.Net.SetState(box, second));
	REQUIRE(pair.FramesUntil([&] { return !states.empty(); }, 300) > 0);
	CHECK(states.front() == std::vector<uint8_t>{ 2 });
	CHECK(pair.Client.Net.GetEntity(id).IsValid());

	REQUIRE(pair.FramesUntil([&] { return pair.Host.Net.GetReplicator().SlotSyncState(1) == Net::SyncState::Ready; }, 300) >= 0);
	const uint8_t third[] = { 3 };
	CHECK(pair.Host.Net.SetState(box, third));
	pair.Frame(60);
	CHECK(states.size() == 1);
}

TEST_CASE("NetScene: a world that does not arrive whole raises SyncFailed on the client and, after its timeout, on the host")
{
	NetSceneParams hostParams;
	hostParams.Replication.SyncTimeout = 1.0;
	hostParams.Replication.WriteWorldSettings = [](Net::ByteWriter& writer)
	{
		for (int i = 0; i < 64; i++)
			writer.U8(static_cast<uint8_t>(i));
	};
	NetSceneParams clientParams;
	clientParams.Replication.MaxWorldSettingsBytes = 16;
	Pair pair(hostParams, &clientParams);

	struct Failure
	{
		int Owner = -1;
		Net::SyncFailure Why = Net::SyncFailure::None;
	};
	std::vector<Failure> hostFailures;
	std::vector<Failure> clientFailures;
	bool clientSynced = false;
	pair.Host.Net.SetEventHandler([&](const NetSceneEvent& e)
	{
		if (e.Type == NetSceneEvent::Kind::SyncFailed)
			hostFailures.push_back({ e.Owner, e.Failure });
	});
	pair.Client.Net.SetEventHandler([&](const NetSceneEvent& e)
	{
		if (e.Type == NetSceneEvent::Kind::SyncFailed)
			clientFailures.push_back({ e.Owner, e.Failure });
		clientSynced = clientSynced || e.Type == NetSceneEvent::Kind::Synced;
	});

	pair.Host.World.OnStart();
	pair.Client.World.OnStart();
	REQUIRE(pair.Host.Layer.HostLoopback());
	REQUIRE(pair.Client.Layer.JoinLoopback(pair.Host.Layer));
	REQUIRE(pair.FramesUntil([&] { return !clientFailures.empty() && !hostFailures.empty(); }, 300) > 0);
	CHECK(clientFailures.size() == 1);
	CHECK(clientFailures.front().Why == Net::SyncFailure::Malformed);
	CHECK(hostFailures.size() == 1);
	CHECK(hostFailures.front().Why == Net::SyncFailure::Timeout);
	CHECK(hostFailures.front().Owner == 1);
	CHECK_FALSE(clientSynced);
}
