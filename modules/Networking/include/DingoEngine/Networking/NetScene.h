#pragma once
#include <DingoEngine/Core/UUID.h>
#include <DingoEngine/Scene/Entity.h>
#include <DingoEngine/Scene/Scene.h>

#include <DingoNet/Bytes.h>
#include <DingoNet/Replication.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace Dingo::Networking
{

	class NetLayer;

	/// A replicated object's id, given by the host; NO_NET_ID (0) is none.
	using NetId = Dingo::Net::NetId;
	/// The id that means "not replicated".
	inline constexpr NetId NO_NET_ID = Dingo::Net::NO_NET_ID;

	/// The settings a NetScene is made with.
	struct NetSceneParams
	{
		/// Track samples per second of each owned entity, taken on the Scene's fixed ticks (at most one
		/// per tick).
		float SendRate = 20.0f;
		/// How far behind the host's clock proxies are drawn, in seconds; 0 is two send intervals.
		float RenderDelay = 0.0f;
		/// Passed to DingoNet's Replicator: AllowTransfer, ReuseDelay, MinHold and the rest.
		/// WriteWorldSettings is the game's part of a joiner's world settings: the NetScene puts the
		/// host's tick (8 bytes) ahead of it, so the game has MaxWorldSettingsBytes - 8. Over that the
		/// joiner gets a SyncFailed event. WriteCurrentTrack is replaced by the NetScene's own.
		Dingo::Net::ReplicationParams Replication;
	};

	/// What a kind's Spawn handler is given on a client.
	struct NetSpawn
	{
		NetId Id = NO_NET_ID;	///< The object's id.
		uint16_t Kind = 0;		///< The kind the host passed to Replicate.
		int Owner = Dingo::Net::HOST_SLOT; ///< The seat that owns it.
		/// The host entity's UUID: the new entity's CreateEntityWithUUID id, or a prefab's
		/// PrefabPlacement::RootId.
		UUID EntityId;
		/// The game's bytes from Replicate, or the owner's latest NetScene::SetState bytes when the
		/// object came in this client's joining snapshot; valid during the call only.
		std::span<const uint8_t> Payload;
	};

	/// How one kind of replicated entity is built and tracked. Register the same kinds on every peer.
	struct NetKind
	{
		/// Client: builds the entity for a spawn, with the UUID NetSpawn::EntityId, and returns it. Not
		/// called when the bound Scene already has an entity with that UUID (one both peers loaded from
		/// the same scene file): that entity is adopted. Returning an invalid entity, or one with
		/// another UUID, skips the object, with an error in the log.
		std::function<Dingo::Entity(Scene&, const NetSpawn&)> Spawn;
		/// The track carries the Transform3DComponent's local position and rotation (13 bytes; identity
		/// for an entity without one), and proxies are drawn between them. Replicate roots: a proxy's
		/// body is moved to that pose in world space. False sends only the WriteTrack bytes.
		bool SendPose = true;
		/// Owner: extra track bytes after the pose, at most 242 (255 without the pose; a longer write
		/// is dropped, with an error in the log once). Called on each sample of an owned, active entity.
		std::function<void(Dingo::Entity, Dingo::Net::ByteWriter&)> WriteTrack;
		/// Proxies: reads the WriteTrack bytes. Not interpolated: called during NetLayer::OnUpdate with
		/// the newest sample that has reached the render time, when it is newer than the last one read;
		/// samples passed over in between are skipped.
		std::function<void(Dingo::Entity, Dingo::Net::ByteReader&)> ReadTrack;
		/// Called during NetLayer::OnUpdate with an object's new state (the owner's NetScene::SetState
		/// bytes) when another peer's change reaches this one: on the host for a client owner's
		/// change; on a client with NetSceneParams::Replication.BroadcastState on, or without it for
		/// a change made while that client was still joining (until the host has seen it ready).
		/// Never on the peer that set it. The span is valid during the call only.
		std::function<void(Dingo::Entity, std::span<const uint8_t>)> OnState;
	};

	/// Something that happened to a NetScene's objects, raised during NetLayer::OnUpdate.
	struct NetSceneEvent
	{
		/// What happened.
		enum class Kind : uint8_t
		{
			/// Client: the host's world arrived (its tick is already the Scene's tick); Settings holds
			/// the game's WriteWorldSettings bytes. The world's spawns follow. Host: the seat Owner
			/// finished joining.
			Synced,
			/// The object changed owner, to Owner.
			OwnerChanged,
			/// The host refused our RequestOwnership; Owner is the seat that keeps it.
			OwnershipDenied,
			/// Host: a leaving seat's object came back to us.
			Reclaimed,
			/// Client: the host despawned the object; the entity is destroyed right after the handler.
			Despawning,
			/// Joining failed; Failure says why. Client: the host's world did not arrive whole, and
			/// spawns, tracks and ordered messages may no longer reach this peer: leave the session.
			/// Host: the seat Owner never finished joining; it stays half joined until kicked.
			SyncFailed
		};

		Kind Type = Kind::Synced;	///< What happened.
		Dingo::Entity Entity;		///< The object's entity; invalid for Synced and for an object with none.
		NetId Id = NO_NET_ID;		///< The object; NO_NET_ID for Synced.
		int Owner = Dingo::Net::HOST_SLOT; ///< The owner after the event, or the seat it is about.
		std::span<const uint8_t> Settings; ///< Synced on a client: the game's world settings; valid during the call only.
		Dingo::Net::SyncFailure Failure = Dingo::Net::SyncFailure::None; ///< SyncFailed: why.
	};

	/// Replicates entities of one Scene over a NetLayer's session, with DingoNet's Replicator. The
	/// host marks an entity with Replicate; every client builds it through the kind's Spawn handler
	/// under the same UUID. The owner seat (the host unless Replicate or an ownership change says
	/// otherwise) samples the entity on the Scene's fixed ticks and sends its track; on every other
	/// peer the entity is a proxy drawn from those tracks, a little behind the host's clock. A
	/// proxy's Dynamic RigidBody3DComponent body is switched to Kinematic and moved there on fixed
	/// ticks, so local bodies and controllers still collide with it, and switched back (with the
	/// velocity its track had) when this peer gains ownership. Destroying a replicated entity on the
	/// host despawns it everywhere, and so does the host's Unbind for every replicated entity.
	///
	/// One NetScene per NetLayer: make it before Host or Join (its message ids and protocol go into
	/// the session's content hash), Bind a Scene with SceneParams::FixedTick before the session opens,
	/// and Unbind before the Scene is destroyed or cleared. If the NetLayer is destroyed first (as
	/// Application's layer stack does at exit), the NetScene stops replicating and GetReplicator may
	/// no longer be called. When the session ends the replicated entities stay in the Scene; only the
	/// NetScene's records of them are dropped. Main thread only.
	class NetScene final
	{
	public:
		/// Attaches to layer, which must have no NetScene yet and should be offline.
		explicit NetScene(NetLayer& layer, NetSceneParams params = {});
		/// Unbinds and detaches from the layer.
		~NetScene();

		/// Not copyable.
		NetScene(const NetScene&) = delete;
		/// Not copyable.
		NetScene& operator=(const NetScene&) = delete;

		/// Replicates into scene: adds the fixed-tick sampler and the destroy callback. Unbinds any
		/// other Scene first.
		void Bind(Scene& scene);
		/// Removes the sampler and the callback and forgets every replicated entity; the entities
		/// stay, and proxies' bodies get their authored type back. On the host of an open session it
		/// first despawns every replicated entity on the clients.
		void Unbind();
		/// The bound Scene, or null.
		Scene* GetScene() const { return m_Scene; }

		/// Sets how kind is built and tracked, on every peer. Replaces an earlier registration.
		void RegisterKind(uint16_t kind, NetKind desc);
		/// Host: replicates entity of the bound Scene as kind, owned by seat owner; payload reaches
		/// the clients' Spawn handlers. Give a prefab's root a non-zero PrefabPlacement::RootId, so its
		/// children have the same UUIDs on every peer. NO_NET_ID, with an error in the log, if this
		/// peer is not hosting, the kind is not registered, or the entity is invalid or already
		/// replicated.
		NetId Replicate(Dingo::Entity entity, uint16_t kind, std::span<const uint8_t> payload = {}, int owner = Dingo::Net::HOST_SLOT);

		/// Asks the host for ownership of entity; the answer is an OwnerChanged or OwnershipDenied
		/// event. Does nothing for an entity that is not replicated.
		void RequestOwnership(Dingo::Entity entity);
		/// Gives entity's ownership back to the host. Does nothing unless this peer owns it.
		void ReleaseOwnership(Dingo::Entity entity);
		/// True when this peer owns entity: it simulates the entity and sends its track.
		bool Owns(Dingo::Entity entity) const;
		/// The seat that owns entity, or -1 if it is not replicated.
		int OwnerOf(Dingo::Entity entity) const;

		/// The owner of entity (the host, or a client that Owns it) replaces its state: the bytes a
		/// client that joins later gets as NetSpawn::Payload in place of Replicate's. A client's change
		/// goes to the host; who else hears of it is NetKind::OnState. False, with an error in the
		/// log, if entity is not replicated, this peer does not own it, or DingoNet refuses it (state
		/// over the Spawn size limit, a failed send).
		bool SetState(Dingo::Entity entity, std::span<const uint8_t> state);

		/// Host: sends seat slot a reliable game message (its id byte first) behind that seat's world
		/// snapshot and the NetScene's own messages. The client dispatches it to the layer's router
		/// during NetLayer::OnUpdate, in order with the NetScene's events, so a message naming a NetId
		/// is handled after that object's Spawn. False, with an error in the log, on a client or with
		/// no open session, or for a message DingoNet refuses (empty, an id of the session's or the
		/// NetScene's, over the transport's reliable limit); false with no log for slot 0 or less, out
		/// of range, or an empty seat. Ordered only among the NetScene's own sends: a message sent
		/// straight through the Session may arrive before or after it.
		bool SendOrdered(int slot, std::span<const uint8_t> message);
		/// Host: SendOrdered to every seated client but exceptSlot; how many it reached. 0, with an
		/// error in the log, on a client or with no open session.
		int BroadcastOrdered(std::span<const uint8_t> message, int exceptSlot = -1);

		/// SendOrdered of a typed message, which must be Reliable and not ToHost.
		template<Dingo::Net::NetMessage T>
		bool SendOrdered(int slot, const T& message)
		{
			static_assert(static_cast<Dingo::Net::Delivery>(T::Send) == Dingo::Net::Delivery::Reliable && static_cast<Dingo::Net::Direction>(T::Dir) != Dingo::Net::Direction::ToHost,
				"SendOrdered takes a reliable message the host may send");
			const std::optional<std::vector<uint8_t>> bytes = Dingo::Net::Encode(message);
			return bytes && SendOrdered(slot, std::span<const uint8_t>(*bytes));
		}

		/// BroadcastOrdered of a typed message, which must be Reliable and not ToHost.
		template<Dingo::Net::NetMessage T>
		int BroadcastOrdered(const T& message, int exceptSlot = -1)
		{
			static_assert(static_cast<Dingo::Net::Delivery>(T::Send) == Dingo::Net::Delivery::Reliable && static_cast<Dingo::Net::Direction>(T::Dir) != Dingo::Net::Direction::ToHost,
				"BroadcastOrdered takes a reliable message the host may send");
			const std::optional<std::vector<uint8_t>> bytes = Dingo::Net::Encode(message);
			return bytes ? BroadcastOrdered(std::span<const uint8_t>(*bytes), exceptSlot) : 0;
		}

		/// entity's NetId, or NO_NET_ID if it is not replicated.
		NetId GetNetId(Dingo::Entity entity) const;
		/// The entity replicated as id in the bound Scene, or an invalid one.
		Dingo::Entity GetEntity(NetId id) const;

		/// Called for each NetSceneEvent, during NetLayer::OnUpdate. The handler may Close the layer
		/// (the frame's remaining events are then dropped) or replace itself, but must not destroy
		/// this NetScene.
		void SetEventHandler(std::function<void(const NetSceneEvent&)> handler) { m_EventHandler = std::move(handler); }
		/// The DingoNet Replicator, for its sync state and counters. Spawn, despawn and ownership go
		/// through this NetScene. Not after the NetLayer is destroyed.
		Dingo::Net::Replicator& GetReplicator() { return *m_Replicator; }

	private:
		friend class NetLayer;

		struct State;
		struct Object;

		const Dingo::Net::ReplicationParams& GetReplicationParams() const { return m_ReplicationParams; }
		void Receive();
		void Flush();
		void SessionEnded();
		void LayerDestroyed();

		void Sample(Scene& scene);
		void DriveBodies(Scene& scene, float step);
		void OnEntityDestroyed(Dingo::Entity entity);
		void HandleEvent(const Dingo::Net::Replicator::Event& e);
		void Spawned(const Dingo::Net::Replicator::Event& e);
		void ApplyTrack(const Dingo::Net::TrackEntry& track);
		void ApplyProxies();
		void UpdateBodyType(Object& object, bool owned);
		void Forget(NetId id);
		void ForgetAll();
		std::vector<NetId> ObjectIds() const;
		void Raise(const NetSceneEvent& e);
		double SendInterval() const;

	private:
		NetLayer* m_Layer = nullptr;
		NetSceneParams m_Params;
		Dingo::Net::ReplicationParams m_ReplicationParams;
		std::unique_ptr<Dingo::Net::Replicator> m_Replicator;
		std::unique_ptr<State> m_State;
		Scene* m_Scene = nullptr;
		FixedSystemId m_Sampler = 0;
		DestroyCallbackId m_DestroyCallback = 0;
		bool m_Bound = false;
		std::function<void(const NetSceneEvent&)> m_EventHandler;
	};

}
