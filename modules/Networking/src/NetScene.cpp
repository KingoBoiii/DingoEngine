#include "DingoEngine/Networking/NetScene.h"
#include "DingoEngine/Networking/NetLayer.h"

#include <DingoEngine/Log.h>
#include <DingoEngine/Physics/3D/Physics3D.h>
#include <DingoEngine/Scene/Components.h>

#include <DingoNet/Mirror.h>

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <deque>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Dingo::Networking
{

	namespace
	{

		constexpr size_t k_MaxTrackBytes = 255;
		constexpr size_t k_PoseBytes = 13;

		struct NetPose
		{
			glm::vec3 Position{ 0.0f };
			glm::quat Rotation{ 1.0f, 0.0f, 0.0f, 0.0f };
		};

		NetPose Interpolate(const NetPose& a, const NetPose& b, double t)
		{
			const float f = static_cast<float>(t);
			return { glm::mix(a.Position, b.Position, f), glm::slerp(a.Rotation, b.Rotation, f) };
		}

		NetPose Extrapolate(const NetPose& a, const NetPose& b, double t)
		{
			const float f = static_cast<float>(t);
			return { a.Position + (b.Position - a.Position) * f, b.Rotation };
		}

		void WritePose(Net::ByteWriter& writer, const Transform3DComponent& transform)
		{
			writer.Coord24(transform.Position.x);
			writer.Coord24(transform.Position.y);
			writer.Coord24(transform.Position.z);
			const glm::quat q = glm::normalize(transform.Rotation);
			writer.Quat32(Net::Quat{ q.x, q.y, q.z, q.w });
		}

		NetPose ReadPose(Net::ByteReader& reader)
		{
			NetPose pose;
			pose.Position.x = reader.Coord24();
			pose.Position.y = reader.Coord24();
			pose.Position.z = reader.Coord24();
			const Net::Quat q = reader.Quat32();
			pose.Rotation = glm::quat(q.W, q.X, q.Y, q.Z);
			return pose;
		}

		BodyType3D AuthoredBodyType(Dingo::Entity entity)
		{
			return entity.HasComponent<RigidBody3DComponent>() ? entity.GetComponent<RigidBody3DComponent>().Type : BodyType3D::Static;
		}

		// A Spawn's initial bytes and a SetState carry the same envelope, so a joiner's snapshot (which
		// replaces the first with the second) decodes in Spawned unchanged.
		std::vector<uint8_t> Envelope(uint64_t uuid, std::span<const uint8_t> bytes)
		{
			Net::ByteWriter writer;
			writer.U64(uuid);
			for (uint8_t byte : bytes)
				writer.U8(byte);
			return writer.Data();
		}

		bool HostsOpenSession(NetLayer* layer)
		{
			return layer && layer->GetSession().Active() && layer->GetSession().IsHost();
		}

	}

	struct NetScene::Object
	{
		uint64_t Uuid = 0;
		uint16_t Kind = 0;
		bool Failed = false;
		PhysicsBodyId3D SwitchedBody = k_InvalidBody3D;
		PhysicsBodyId3D DrivenBody = k_InvalidBody3D;
		bool HasTarget = false;
		NetPose Target;
		std::deque<std::pair<double, std::vector<uint8_t>>> Extras;
		double ExtrasApplied = -1.0e300;
	};

	struct NetScene::State
	{
		explicit State(double renderDelay)
			: Clock(Net::RenderClockParams{ .Delay = renderDelay })
		{
		}

		std::unordered_map<uint16_t, NetKind> Kinds;
		std::unordered_map<NetId, Object> Objects;
		std::unordered_map<uint64_t, NetId> ByUuid;
		std::vector<std::pair<NetId, std::vector<uint8_t>>> Pending;
		std::unordered_map<NetId, std::vector<uint8_t>> LastTrack;
		Net::RenderClock Clock;
		Net::Tracks<NetId, NetPose> Poses;
		uint64_t Generation = 0;
		double LastNow = 0.0;
		bool HasLastNow = false;
		bool WarnedTrackSize = false;
	};

	NetScene::NetScene(NetLayer& layer, NetSceneParams params)
		: m_Layer(&layer), m_Params(std::move(params))
	{
		m_State = std::make_unique<State>(m_Params.RenderDelay > 0.0f ? static_cast<double>(m_Params.RenderDelay) : 2.0 * SendInterval());

		m_ReplicationParams = m_Params.Replication;
		auto gameSettings = m_Params.Replication.WriteWorldSettings;
		m_ReplicationParams.WriteWorldSettings = [this, gameSettings](Net::ByteWriter& writer)
		{
			writer.U64(m_Scene ? m_Scene->GetTick() : 0);
			if (gameSettings)
				gameSettings(writer);
		};
		m_ReplicationParams.WriteCurrentTrack = [this](NetId id, Net::ByteWriter& writer)
		{
			const auto found = m_State->LastTrack.find(id);
			if (found == m_State->LastTrack.end())
				return;
			for (uint8_t byte : found->second)
				writer.U8(byte);
		};

		if (layer.m_NetScene)
		{
			DE_ERROR_TAG("Net", "This NetLayer already has a NetScene; the old one stops replicating");
			layer.m_NetScene->LayerDestroyed();
		}
		if (layer.GetState() != NetState::Offline)
			DE_WARN_TAG("Net", "A NetScene was made on a NetLayer with an open session; it joins the content hash from the next Host or Join");
		layer.m_NetScene = this;

		m_Replicator = std::make_unique<Net::Replicator>(layer.GetSession(), m_ReplicationParams);
		if (!m_Replicator->Register(layer.GetRouter()))
			DE_ERROR_TAG("Net", "The NetScene's message ids could not be registered on the NetLayer's router; nothing replicates");
	}

	NetScene::~NetScene()
	{
		Unbind();
		if (m_Layer && m_Layer->m_NetScene == this)
			m_Layer->m_NetScene = nullptr;
	}

	void NetScene::Bind(Scene& scene)
	{
		Unbind();
		if (!scene.GetParams().FixedTick)
			DE_WARN_TAG("Net", "NetScene::Bind: scene '{}' has no SceneParams::FixedTick, so tracks are sampled on every fixed step", scene.GetName());
		m_Scene = &scene;
		m_Bound = true;
		m_Sampler = scene.AddFixedSystem([this](Scene& s, float step)
		{
			Sample(s);
			DriveBodies(s, step);
		});
		m_DestroyCallback = scene.AddDestroyCallback([this](Scene&, Dingo::Entity entity) { OnEntityDestroyed(entity); });
	}

	void NetScene::Unbind()
	{
		if (!m_Bound)
			return;
		if (m_Replicator && m_Layer && m_Layer->GetSession().Active() && m_Layer->GetSession().IsHost())
		{
			for (const auto& [id, object] : m_State->Objects)
				m_Replicator->Despawn(id);
		}
		ForgetAll();
		m_Scene->RemoveFixedSystem(m_Sampler);
		m_Scene->RemoveDestroyCallback(m_DestroyCallback);
		m_Sampler = 0;
		m_DestroyCallback = 0;
		m_Scene = nullptr;
		m_Bound = false;
	}

	void NetScene::RegisterKind(uint16_t kind, NetKind desc)
	{
		m_State->Kinds[kind] = std::move(desc);
	}

	NetId NetScene::Replicate(Dingo::Entity entity, uint16_t kind, std::span<const uint8_t> payload, int owner)
	{
		if (!m_Bound || !m_Replicator || !m_Layer)
		{
			DE_ERROR_TAG("Net", "NetScene::Replicate needs a bound Scene and a NetLayer");
			return NO_NET_ID;
		}
		Net::Session& session = m_Layer->GetSession();
		if (!session.Active() || !session.IsHost())
		{
			DE_ERROR_TAG("Net", "NetScene::Replicate is for the host of an open session");
			return NO_NET_ID;
		}
		if (!m_State->Kinds.contains(kind))
		{
			DE_ERROR_TAG("Net", "NetScene::Replicate: kind {} is not registered", kind);
			return NO_NET_ID;
		}
		if (!entity.IsValid() || m_Scene->GetEntityByUUID(entity.GetUUID()) != entity)
		{
			DE_ERROR_TAG("Net", "NetScene::Replicate: the entity is not in the bound Scene");
			return NO_NET_ID;
		}
		const uint64_t uuid = static_cast<uint64_t>(entity.GetUUID());
		if (m_State->ByUuid.contains(uuid))
		{
			DE_ERROR_TAG("Net", "NetScene::Replicate: the entity is already replicated");
			return NO_NET_ID;
		}

		const NetId id = m_Replicator->Spawn(kind, owner, Envelope(uuid, payload));
		if (id == NO_NET_ID)
			return NO_NET_ID;

		Object object;
		object.Uuid = uuid;
		object.Kind = kind;
		m_State->ByUuid[uuid] = id;
		UpdateBodyType(m_State->Objects[id] = std::move(object), m_Replicator->Owns(id));
		return id;
	}

	void NetScene::RequestOwnership(Dingo::Entity entity)
	{
		const NetId id = GetNetId(entity);
		if (id != NO_NET_ID)
			m_Replicator->RequestOwnership(id);
	}

	void NetScene::ReleaseOwnership(Dingo::Entity entity)
	{
		const NetId id = GetNetId(entity);
		if (id != NO_NET_ID && m_Replicator->Owns(id))
			m_Replicator->ReleaseOwnership(id);
	}

	bool NetScene::Owns(Dingo::Entity entity) const
	{
		const NetId id = GetNetId(entity);
		return id != NO_NET_ID && m_Replicator->Owns(id);
	}

	int NetScene::OwnerOf(Dingo::Entity entity) const
	{
		const NetId id = GetNetId(entity);
		return id != NO_NET_ID ? m_Replicator->OwnerOf(id) : -1;
	}

	bool NetScene::SetState(Dingo::Entity entity, std::span<const uint8_t> state)
	{
		const NetId id = GetNetId(entity);
		if (id == NO_NET_ID)
		{
			DE_ERROR_TAG("Net", "NetScene::SetState: the entity is not replicated");
			return false;
		}
		if (!m_Replicator->Owns(id))
		{
			DE_ERROR_TAG("Net", "NetScene::SetState: this peer does not own object {}", id);
			return false;
		}
		return m_Replicator->SetState(id, Envelope(m_State->Objects.at(id).Uuid, state));
	}

	bool NetScene::SendOrdered(int slot, std::span<const uint8_t> message)
	{
		if (!m_Replicator || !HostsOpenSession(m_Layer))
		{
			DE_ERROR_TAG("Net", "NetScene::SendOrdered is for the host of an open session");
			return false;
		}
		return m_Replicator->SendOrdered(slot, message);
	}

	int NetScene::BroadcastOrdered(std::span<const uint8_t> message, int exceptSlot)
	{
		if (!m_Replicator || !HostsOpenSession(m_Layer))
		{
			DE_ERROR_TAG("Net", "NetScene::BroadcastOrdered is for the host of an open session");
			return 0;
		}
		return m_Replicator->BroadcastOrdered(message, exceptSlot);
	}

	NetId NetScene::GetNetId(Dingo::Entity entity) const
	{
		if (!m_Bound || !m_Replicator || !entity.IsValid())
			return NO_NET_ID;
		const auto found = m_State->ByUuid.find(static_cast<uint64_t>(entity.GetUUID()));
		return found != m_State->ByUuid.end() ? found->second : NO_NET_ID;
	}

	Dingo::Entity NetScene::GetEntity(NetId id) const
	{
		if (!m_Bound)
			return {};
		const auto found = m_State->Objects.find(id);
		if (found == m_State->Objects.end() || found->second.Failed)
			return {};
		return m_Scene->GetEntityByUUID(UUID(found->second.Uuid));
	}

	double NetScene::SendInterval() const
	{
		return 1.0 / static_cast<double>((std::max)(m_Params.SendRate, 0.001f));
	}

	void NetScene::Sample(Scene& scene)
	{
		if (!m_Replicator || !m_Layer || !m_Layer->GetSession().Active() || m_State->Objects.empty())
			return;

		const double ticksPerSecond = 1.0 / static_cast<double>(scene.GetFixedTimeStep());
		const uint64_t ticksPerSend = (std::max)(uint64_t(1), static_cast<uint64_t>(std::llround(ticksPerSecond / (std::max)(m_Params.SendRate, 0.001f))));
		if (scene.GetTick() % ticksPerSend != 0)
			return;

		for (const NetId id : ObjectIds())
		{
			const auto found = m_State->Objects.find(id);
			if (found == m_State->Objects.end() || found->second.Failed || !m_Replicator->Owns(id))
				continue;
			const uint64_t uuid = found->second.Uuid;
			const uint16_t objectKind = found->second.Kind;
			Dingo::Entity entity = scene.GetEntityByUUID(UUID(uuid));
			if (!entity.IsValid() || !entity.IsActiveInHierarchy())
				continue;

			const auto kind = m_State->Kinds.find(objectKind);
			const bool sendPose = kind == m_State->Kinds.end() || kind->second.SendPose;
			Net::ByteWriter writer;
			if (sendPose)
				WritePose(writer, entity.HasComponent<Transform3DComponent>() ? entity.GetComponent<Transform3DComponent>() : Transform3DComponent());
			if (kind != m_State->Kinds.end() && kind->second.WriteTrack)
			{
				Net::ByteWriter extras;
				const uint64_t generation = m_State->Generation;
				kind->second.WriteTrack(entity, extras);
				if (m_State->Generation != generation)
					return;
				if (!m_State->Objects.contains(id))
					continue;
				if (writer.Size() + extras.Size() <= k_MaxTrackBytes)
				{
					for (uint8_t byte : extras.Data())
						writer.U8(byte);
				}
				else if (!m_State->WarnedTrackSize)
				{
					m_State->WarnedTrackSize = true;
					DE_ERROR_TAG("Net", "A NetKind {} WriteTrack wrote {} bytes; at most {} fit after the pose, so they are dropped", objectKind, extras.Size(), k_MaxTrackBytes - writer.Size());
				}
			}
			if (writer.Size() == 0)
				continue;

			auto pending = std::find_if(m_State->Pending.begin(), m_State->Pending.end(), [id](const auto& p) { return p.first == id; });
			if (pending != m_State->Pending.end())
				pending->second = writer.Data();
			else
				m_State->Pending.emplace_back(id, writer.Data());
		}
	}

	void NetScene::DriveBodies(Scene& scene, float step)
	{
		Physics3D* physics = scene.GetPhysics3D();
		if (!physics)
			return;
		for (auto& [id, object] : m_State->Objects)
		{
			if (!object.HasTarget || object.Failed || m_Replicator->Owns(id))
				continue;
			Dingo::Entity entity = scene.GetEntityByUUID(UUID(object.Uuid));
			if (entity.IsValid() && scene.GetRuntimeBody3D(entity) == object.DrivenBody)
				physics->MoveKinematic(object.DrivenBody, object.Target.Position, object.Target.Rotation, step);
		}
	}

	void NetScene::Flush()
	{
		if (!m_Replicator || !m_Layer)
			return;
		Net::Session& session = m_Layer->GetSession();
		if (!session.Active())
		{
			m_State->Pending.clear();
			return;
		}
		if (!m_State->Pending.empty())
		{
			std::vector<std::pair<NetId, std::span<const uint8_t>>> entries;
			entries.reserve(m_State->Pending.size());
			for (const auto& [id, data] : m_State->Pending)
				entries.emplace_back(id, std::span<const uint8_t>(data));
			m_Replicator->SendTracks(session.Now(), entries);
			for (auto& [id, data] : m_State->Pending)
				m_State->LastTrack[id] = std::move(data);
			m_State->Pending.clear();
		}
		m_Replicator->Update();
	}

	void NetScene::Receive()
	{
		if (!m_Replicator || !m_Layer)
			return;
		State& state = *m_State;
		const double now = m_Layer->GetSession().Now();
		if (state.HasLastNow)
			state.Clock.Advance(now - state.LastNow);
		state.LastNow = now;
		state.HasLastNow = true;

		const uint64_t generation = state.Generation;
		for (const Net::Replicator::Event& e : m_Replicator->TakeEvents())
		{
			HandleEvent(e);
			if (!m_Replicator || state.Generation != generation)
				return;
		}

		for (const Net::TrackEntry& track : m_Replicator->TakeTracks())
			ApplyTrack(track);

		ApplyProxies();
	}

	void NetScene::HandleEvent(const Net::Replicator::Event& e)
	{
		using Kind = Net::Replicator::Event::Kind;
		State& state = *m_State;
		const auto found = state.Objects.find(e.Id);
		Object* object = found != state.Objects.end() && !found->second.Failed ? &found->second : nullptr;
		Dingo::Entity entity = object && m_Bound ? m_Scene->GetEntityByUUID(UUID(object->Uuid)) : Dingo::Entity();

		switch (e.Type)
		{
			case Kind::Spawned:
				Spawned(e);
				break;
			case Kind::Despawned:
			{
				if (found == state.Objects.end())
					break;
				Raise({ NetSceneEvent::Kind::Despawning, entity, e.Id, e.Owner, {} });
				if (state.Objects.find(e.Id) == state.Objects.end())
					break;
				Forget(e.Id);
				if (entity.IsValid() && m_Bound)
					m_Scene->DestroyEntity(entity);
				break;
			}
			case Kind::OwnerChanged:
				if (object)
					UpdateBodyType(*object, m_Replicator->Owns(e.Id));
				if (found != state.Objects.end())
					Raise({ NetSceneEvent::Kind::OwnerChanged, entity, e.Id, e.Owner, {} });
				break;
			case Kind::OwnershipDenied:
				if (found != state.Objects.end())
					Raise({ NetSceneEvent::Kind::OwnershipDenied, entity, e.Id, e.Owner, {} });
				break;
			case Kind::Reclaimed:
				if (object)
					UpdateBodyType(*object, true);
				if (found != state.Objects.end())
					Raise({ NetSceneEvent::Kind::Reclaimed, entity, e.Id, e.Owner, {} });
				break;
			case Kind::Synced:
			{
				if (m_Layer->GetSession().IsHost())
				{
					Raise({ NetSceneEvent::Kind::Synced, {}, NO_NET_ID, e.Owner, {} });
					break;
				}
				Net::ByteReader reader(e.Initial);
				const uint64_t tick = reader.U64();
				if (!reader.Ok())
				{
					DE_ERROR_TAG("Net", "The host's world settings are malformed (over the host's MaxWorldSettingsBytes?)");
					NetSceneEvent failed{ NetSceneEvent::Kind::SyncFailed, {}, NO_NET_ID, e.Owner, {} };
					failed.Failure = Net::SyncFailure::Malformed;
					Raise(failed);
					break;
				}
				if (m_Bound)
					m_Scene->SetTick(tick);
				const std::span<const uint8_t> settings = std::span<const uint8_t>(e.Initial).subspan(8);
				Raise({ NetSceneEvent::Kind::Synced, {}, NO_NET_ID, e.Owner, settings });
				break;
			}
			case Kind::SyncFailed:
			{
				DE_WARN_TAG("Net", "Replication sync failed (reason {}, seat {})", static_cast<int>(e.Failure), e.Owner);
				NetSceneEvent failed{ NetSceneEvent::Kind::SyncFailed, {}, NO_NET_ID, e.Owner, {} };
				failed.Failure = e.Failure;
				Raise(failed);
				break;
			}
			case Kind::StateChanged:
			{
				if (!object || !entity.IsValid())
					break;
				const auto kind = state.Kinds.find(object->Kind);
				if (kind == state.Kinds.end() || !kind->second.OnState)
					break;
				Net::ByteReader reader(e.Initial);
				const uint64_t uuid = reader.U64();
				if (!reader.Ok() || uuid != object->Uuid)
				{
					DE_ERROR_TAG("Net", "Replicated object {} got a malformed state", e.Id);
					break;
				}
				kind->second.OnState(entity, std::span<const uint8_t>(e.Initial).subspan(8));
				break;
			}
			case Kind::Ordered:
				if (!m_Layer->GetSession().IsHost())
					m_Layer->GetRouter().Dispatch(Net::HOST_SLOT, e.Initial, false);
				break;
		}
	}

	void NetScene::Spawned(const Net::Replicator::Event& e)
	{
		State& state = *m_State;
		if (m_Layer->GetSession().IsHost() || state.Objects.contains(e.Id))
			return;

		Object object;
		object.Kind = e.ObjectKind;
		object.Failed = true;

		Net::ByteReader reader(e.Initial);
		const uint64_t uuid = reader.U64();
		const auto kind = state.Kinds.find(e.ObjectKind);
		if (!reader.Ok() || uuid == 0)
			DE_ERROR_TAG("Net", "Replicated object {} has a malformed spawn", e.Id);
		else if (!m_Bound)
			DE_ERROR_TAG("Net", "Replicated object {} arrived with no Scene bound", e.Id);
		else if (state.ByUuid.contains(uuid))
			DE_ERROR_TAG("Net", "Replicated object {} has the UUID of object {}", e.Id, state.ByUuid[uuid]);
		else
		{
			Dingo::Entity entity = m_Scene->GetEntityByUUID(UUID(uuid));
			if (!entity.IsValid())
			{
				if (kind == state.Kinds.end() || !kind->second.Spawn)
					DE_ERROR_TAG("Net", "Replicated object {} has kind {}, which has no Spawn handler", e.Id, e.ObjectKind);
				else
				{
					NetSpawn spawn;
					spawn.Id = e.Id;
					spawn.Kind = e.ObjectKind;
					spawn.Owner = e.Owner;
					spawn.EntityId = UUID(uuid);
					spawn.Payload = std::span<const uint8_t>(e.Initial).subspan(8);
					const uint64_t generation = state.Generation;
					entity = kind->second.Spawn(*m_Scene, spawn);
					if (state.Generation != generation || !m_Bound)
						return;
					if (entity.IsValid() && static_cast<uint64_t>(entity.GetUUID()) != uuid)
					{
						DE_ERROR_TAG("Net", "The Spawn handler of kind {} returned an entity with another UUID", e.ObjectKind);
						entity = {};
					}
					else if (!entity.IsValid())
						DE_ERROR_TAG("Net", "The Spawn handler of kind {} returned no entity", e.ObjectKind);
				}
			}
			if (entity.IsValid())
			{
				object.Uuid = uuid;
				object.Failed = false;
				state.ByUuid[uuid] = e.Id;
			}
		}
		Object& stored = state.Objects[e.Id] = std::move(object);
		if (!stored.Failed)
			UpdateBodyType(stored, m_Replicator->Owns(e.Id));
	}

	void NetScene::ApplyTrack(const Net::TrackEntry& track)
	{
		State& state = *m_State;
		const auto found = state.Objects.find(track.Id);
		if (found == state.Objects.end() || found->second.Failed || !m_Replicator->ShouldApply(track.Id))
			return;
		Object& object = found->second;

		state.LastTrack[track.Id] = track.Data;
		state.Clock.OnSnapshot(track.Time);

		const auto kind = state.Kinds.find(object.Kind);
		const bool sendPose = kind == state.Kinds.end() || kind->second.SendPose;
		Net::ByteReader reader(track.Data);
		if (sendPose && track.Data.size() >= k_PoseBytes)
		{
			const NetPose pose = ReadPose(reader);
			if (reader.Ok())
				state.Poses.Push(track.Id, track.Time, pose);
		}
		const size_t offset = track.Data.size() - reader.Remaining();
		if (kind != state.Kinds.end() && kind->second.ReadTrack && offset < track.Data.size())
		{
			auto& extras = object.Extras;
			if (extras.empty() || extras.back().first < track.Time)
				extras.emplace_back(track.Time, std::vector<uint8_t>(track.Data.begin() + static_cast<std::ptrdiff_t>(offset), track.Data.end()));
		}
	}

	void NetScene::ApplyProxies()
	{
		State& state = *m_State;
		if (!m_Bound || !state.Clock.HasTime())
			return;
		const double renderTime = state.Clock.RenderTime();
		Physics3D* physics = m_Scene->GetPhysics3D();

		const uint64_t generation = state.Generation;
		for (const NetId id : ObjectIds())
		{
			const auto found = state.Objects.find(id);
			if (found == state.Objects.end() || found->second.Failed || !m_Replicator->ShouldApply(id))
				continue;
			Object& object = found->second;
			Dingo::Entity entity = m_Scene->GetEntityByUUID(UUID(object.Uuid));
			if (!entity.IsValid())
				continue;

			if (const std::optional<NetPose> pose = state.Poses.Sample(id, renderTime); pose && entity.HasComponent<Transform3DComponent>())
			{
				UpdateBodyType(object, false);
				const BodyType3D authored = AuthoredBodyType(entity);
				const PhysicsBodyId3D body = physics && authored != BodyType3D::Static ? m_Scene->GetRuntimeBody3D(entity) : k_InvalidBody3D;
				if (body != k_InvalidBody3D && (body == object.SwitchedBody || authored == BodyType3D::Kinematic))
				{
					object.Target = *pose;
					object.HasTarget = true;
					object.DrivenBody = body;
				}
				else
				{
					Transform3DComponent& transform = entity.GetComponent<Transform3DComponent>();
					transform.Position = pose->Position;
					transform.Rotation = pose->Rotation;
				}
			}

			const auto kind = state.Kinds.find(object.Kind);
			if (kind != state.Kinds.end() && kind->second.ReadTrack)
			{
				auto& extras = object.Extras;
				size_t newest = extras.size();
				for (size_t i = 0; i < extras.size() && extras[i].first <= renderTime; ++i)
					newest = i;
				if (newest < extras.size() && extras[newest].first > object.ExtrasApplied)
				{
					object.ExtrasApplied = extras[newest].first;
					const std::vector<uint8_t> data = std::move(extras[newest].second);
					extras.erase(extras.begin(), extras.begin() + static_cast<std::ptrdiff_t>(newest) + 1);
					Net::ByteReader reader(data);
					kind->second.ReadTrack(entity, reader);
					if (state.Generation != generation)
						return;
				}
			}
		}
		state.Poses.Trim(renderTime);
	}

	void NetScene::UpdateBodyType(Object& object, bool owned)
	{
		if (!m_Bound || object.Failed)
			return;
		State& state = *m_State;
		Physics3D* physics = m_Scene->GetPhysics3D();
		Dingo::Entity entity = m_Scene->GetEntityByUUID(UUID(object.Uuid));
		const BodyType3D authored = entity.IsValid() ? AuthoredBodyType(entity) : BodyType3D::Static;
		const PhysicsBodyId3D body = physics && authored != BodyType3D::Static ? m_Scene->GetRuntimeBody3D(entity) : k_InvalidBody3D;
		const auto idFound = state.ByUuid.find(object.Uuid);
		const NetId id = idFound != state.ByUuid.end() ? idFound->second : NO_NET_ID;

		if (!owned)
		{
			if (body != k_InvalidBody3D && authored == BodyType3D::Dynamic && object.SwitchedBody != body)
			{
				physics->SetBodyType(body, BodyType3D::Kinematic);
				object.SwitchedBody = body;
			}
			return;
		}

		if (object.SwitchedBody != k_InvalidBody3D && body == object.SwitchedBody)
		{
			glm::vec3 velocity(0.0f);
			if (id != NO_NET_ID && state.Clock.HasTime())
			{
				constexpr double span = 0.05;
				const double renderTime = state.Clock.RenderTime();
				const std::optional<NetPose> before = state.Poses.Sample(id, renderTime - span);
				const std::optional<NetPose> after = state.Poses.Sample(id, renderTime);
				if (before && after)
					velocity = (after->Position - before->Position) / static_cast<float>(span);
			}
			physics->SetBodyType(body, BodyType3D::Dynamic);
			physics->SetLinearVelocity(body, velocity);
		}
		object.SwitchedBody = k_InvalidBody3D;
		object.DrivenBody = k_InvalidBody3D;
		object.HasTarget = false;
		object.Extras.clear();
		if (id != NO_NET_ID)
			state.Poses.Forget(id);
	}

	std::vector<NetId> NetScene::ObjectIds() const
	{
		std::vector<NetId> ids;
		ids.reserve(m_State->Objects.size());
		for (const auto& [id, object] : m_State->Objects)
			ids.push_back(id);
		return ids;
	}

	void NetScene::OnEntityDestroyed(Dingo::Entity entity)
	{
		const auto found = m_State->ByUuid.find(static_cast<uint64_t>(entity.GetUUID()));
		if (found == m_State->ByUuid.end())
			return;
		const NetId id = found->second;
		Forget(id);
		if (m_Replicator && m_Layer && m_Layer->GetSession().Active() && m_Layer->GetSession().IsHost())
			m_Replicator->Despawn(id);
	}

	void NetScene::Forget(NetId id)
	{
		State& state = *m_State;
		const auto found = state.Objects.find(id);
		if (found == state.Objects.end())
			return;
		if (!found->second.Failed)
			state.ByUuid.erase(found->second.Uuid);
		state.Objects.erase(found);
		state.Poses.Forget(id);
		state.LastTrack.erase(id);
		std::erase_if(state.Pending, [id](const auto& p) { return p.first == id; });
	}

	void NetScene::ForgetAll()
	{
		State& state = *m_State;
		if (m_Bound)
		{
			for (auto& [id, object] : state.Objects)
			{
				if (!object.Failed)
					UpdateBodyType(object, true);
			}
		}
		state.Objects.clear();
		state.ByUuid.clear();
		state.Pending.clear();
		state.LastTrack.clear();
		state.Poses.Clear();
		state.Clock.Reset();
		state.HasLastNow = false;
		++state.Generation;
	}

	void NetScene::SessionEnded()
	{
		ForgetAll();
	}

	void NetScene::LayerDestroyed()
	{
		Unbind();
		ForgetAll();
		m_Replicator.reset();
		m_Layer = nullptr;
	}

	void NetScene::Raise(const NetSceneEvent& e)
	{
		const std::function<void(const NetSceneEvent&)> handler = m_EventHandler;
		if (handler)
			handler(e);
	}

}
