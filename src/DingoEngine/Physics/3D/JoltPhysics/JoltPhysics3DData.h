#pragma once

// Engine-internal: this header lives under src/ and is NEVER shipped or included
// by client code. It is the only place Jolt is named (alongside JoltPhysics3D.cpp),
// keeping it a private implementation detail of the engine (the same treatment as
// EnTT/Box2D).

// depch.h (the PCH) pulls in <Windows.h>, whose min/max macros would break Jolt's
// headers. Drop them before including any Jolt header.
#ifdef min
	#undef min
#endif
#ifdef max
	#undef max
#endif

// Jolt.h must be included before any other Jolt header.
#include <Jolt/Jolt.h>

#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayer.h>
#include <Jolt/Physics/Collision/ObjectLayer.h>
#include <Jolt/Physics/Collision/GroupFilter.h>
#include <Jolt/Physics/Collision/CollisionGroup.h>
#include <Jolt/Physics/Constraints/TwoBodyConstraint.h>
#include <Jolt/Physics/Constraints/FixedConstraint.h>
#include <Jolt/Physics/Constraints/PointConstraint.h>
#include <Jolt/Physics/Constraints/HingeConstraint.h>
#include <Jolt/Physics/Constraints/SwingTwistConstraint.h>
#include <Jolt/Physics/Constraints/DistanceConstraint.h>
#include <Jolt/Physics/Constraints/SliderConstraint.h>

#include "DingoEngine/Core/CrashHandler.h"
#include "DingoEngine/Core/Jobs.h"
#include "DingoEngine/Physics/3D/PhysicsTypes3D.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Dingo::Internal
{

	// Shared by JoltPhysics3D.cpp and JoltCharacterController3D.cpp.
	inline JPH::Vec3 ToJolt(const glm::vec3& v) { return JPH::Vec3(v.x, v.y, v.z); }
	inline glm::vec3 ToGlm(JPH::Vec3Arg v) { return { v.GetX(), v.GetY(), v.GetZ() }; }
	inline JPH::Quat ToJolt(const glm::quat& q) { return JPH::Quat(q.x, q.y, q.z, q.w); } // Jolt is (x, y, z, w)
	inline glm::quat ToGlm(JPH::QuatArg q) { return glm::quat(q.GetW(), q.GetX(), q.GetY(), q.GetZ()); } // glm is (w, x, y, z)

	// Two object layers: static (non-moving) and dynamic/kinematic (moving). This is
	// the standard minimal Jolt setup from its HelloWorld sample.
	namespace Layers
	{
		static constexpr JPH::ObjectLayer NON_MOVING = 0;
		static constexpr JPH::ObjectLayer MOVING = 1;
		static constexpr JPH::ObjectLayer NUM_LAYERS = 2;
	}

	namespace BroadPhaseLayers
	{
		static constexpr JPH::BroadPhaseLayer NON_MOVING(0);
		static constexpr JPH::BroadPhaseLayer MOVING(1);
		static constexpr JPH::uint NUM_LAYERS(2);
	}

	class ObjectLayerPairFilterImpl : public JPH::ObjectLayerPairFilter
	{
	public:
		virtual bool ShouldCollide(JPH::ObjectLayer inObject1, JPH::ObjectLayer inObject2) const override
		{
			switch (inObject1)
			{
				case Layers::NON_MOVING: return inObject2 == Layers::MOVING; // static only vs moving
				case Layers::MOVING:     return true;                        // moving vs everything
				default:                 return false;
			}
		}
	};

	class BPLayerInterfaceImpl final : public JPH::BroadPhaseLayerInterface
	{
	public:
		BPLayerInterfaceImpl()
		{
			m_ObjectToBroadPhase[Layers::NON_MOVING] = BroadPhaseLayers::NON_MOVING;
			m_ObjectToBroadPhase[Layers::MOVING] = BroadPhaseLayers::MOVING;
		}

		virtual JPH::uint GetNumBroadPhaseLayers() const override { return BroadPhaseLayers::NUM_LAYERS; }

		virtual JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer inLayer) const override
		{
			return m_ObjectToBroadPhase[inLayer];
		}

#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
		virtual const char* GetBroadPhaseLayerName(JPH::BroadPhaseLayer) const override { return "Layer"; }
#endif

	private:
		JPH::BroadPhaseLayer m_ObjectToBroadPhase[Layers::NUM_LAYERS];
	};

	// The group filter of every body with a collision group or an ignored pair. GroupID is the
	// user's group (0 = none) and SubGroupID the body id, with k_WithinBit set when the body opted
	// in to colliding inside its group. A body id never sets bit 31, so the two never clash. Jolt
	// calls CanCollide from its job threads inside PhysicsSystem::Update, so groups and pairs may
	// only change between steps. A pair is ignored while the caller (IgnoreCollision) or any
	// constraint asks for it; each source is withdrawn on its own.
	class CollisionGroupFilter final : public JPH::GroupFilter
	{
	public:
		static constexpr std::uint32_t k_WithinBit = 0x80000000u;

		struct PairSources
		{
			bool User = false;
			std::uint32_t Constraints = 0;
		};

		virtual bool CanCollide(const JPH::CollisionGroup& inGroup1, const JPH::CollisionGroup& inGroup2) const override
		{
			if (inGroup1.GetGroupFilter() != inGroup2.GetGroupFilter())
				return true;

			const std::uint32_t sub1 = inGroup1.GetSubGroupID();
			const std::uint32_t sub2 = inGroup2.GetSubGroupID();
			if (inGroup1.GetGroupID() == inGroup2.GetGroupID() && inGroup1.GetGroupID() != 0 && !(sub1 & sub2 & k_WithinBit))
				return false;

			if (m_Pairs.empty())
				return true;
			return !m_Pairs.contains(Key(sub1 & ~k_WithinBit, sub2 & ~k_WithinBit));
		}

		bool Contains(std::uint32_t a, std::uint32_t b) const { return m_Pairs.contains(Key(a, b)); }

		const PairSources* Find(std::uint32_t a, std::uint32_t b) const
		{
			auto it = m_Pairs.find(Key(a, b));
			return it != m_Pairs.end() ? &it->second : nullptr;
		}

		PairSources& Entry(std::uint32_t a, std::uint32_t b) { return m_Pairs[Key(a, b)]; }
		void Erase(std::uint32_t a, std::uint32_t b) { m_Pairs.erase(Key(a, b)); }

	private:
		static std::uint64_t Key(std::uint32_t a, std::uint32_t b)
		{
			return a < b ? (static_cast<std::uint64_t>(a) << 32) | b : (static_cast<std::uint64_t>(b) << 32) | a;
		}

		std::unordered_map<std::uint64_t, PairSources> m_Pairs;
	};

	class ObjectVsBroadPhaseLayerFilterImpl : public JPH::ObjectVsBroadPhaseLayerFilter
	{
	public:
		virtual bool ShouldCollide(JPH::ObjectLayer inLayer1, JPH::BroadPhaseLayer inLayer2) const override
		{
			switch (inLayer1)
			{
				case Layers::NON_MOVING: return inLayer2 == BroadPhaseLayers::MOVING;
				case Layers::MOVING:     return true;
				default:                 return false;
			}
		}
	};

	// Holds the whole Jolt world for one JoltPhysics3D. Declaration order matters:
	// the layer interfaces are referenced by PhysicsSystem, so PhysicsSystem is the
	// last member (destroyed first).
	// Identifies a collision shape by the values it is built from, so bodies with
	// identical colliders can share one immutable JPH::Shape. Only the fields the
	// matching shape type reads are non-zero, so a box and a sphere never collide here.
	struct ShapeKey
	{
		int Type = 0;
		float A = 0.0f;
		float B = 0.0f;
		float C = 0.0f;

		bool operator==(const ShapeKey& other) const
		{
			return Type == other.Type && A == other.A && B == other.B && C == other.C;
		}
	};

	struct ShapeKeyHash
	{
		std::size_t operator()(const ShapeKey& key) const
		{
			auto mix = [](std::size_t seed, std::size_t value)
			{
				return seed ^ (value + 0x9e3779b9ull + (seed << 6) + (seed >> 2));
			};

			std::size_t seed = std::hash<int>{}(key.Type);
			seed = mix(seed, std::hash<float>{}(key.A));
			seed = mix(seed, std::hash<float>{}(key.B));
			seed = mix(seed, std::hash<float>{}(key.C));
			return seed;
		}
	};

	struct JoltPhysics3DData
	{
		BPLayerInterfaceImpl BroadPhaseLayerInterface;
		ObjectVsBroadPhaseLayerFilterImpl ObjectVsBroadPhaseLayerFilter;
		ObjectLayerPairFilterImpl ObjectLayerPairFilter;

		JPH::TempAllocatorImpl TempAllocator;
		// The engine's job pool, or a thread-less pool of the world's own when there are no workers;
		// declared before PhysicsSystem so it outlives it.
		std::shared_ptr<JPH::JobSystem> SharedJobs;
		std::unique_ptr<JPH::JobSystemThreadPool> SerialJobs;
		JPH::JobSystem* JobSystem = nullptr;
		JPH::PhysicsSystem PhysicsSystem;
		// Only catches same-thread misuse in Debug asserts; it is not a synchronisation primitive.
		bool Stepping = false;

		// Shapes are immutable once built and reference-counted, which is exactly what
		// JPH::ShapeRefC is for: a baked dungeon with thousands of identical wall colliders
		// otherwise allocates a separate shape (and its own cache line) for every one.
		// Dropped with the world, so no shape outlives the bodies referencing it.
		std::unordered_map<ShapeKey, JPH::ShapeRefC, ShapeKeyHash> ShapeCache;

		// Unscaled mesh / hull shapes keyed by Mesh::GetId(); each body wraps the shared
		// shape in its own ScaledShape. Entries only the cache still holds are pruned
		// whenever a new one is built, so a scene that streams meshes in and out does
		// not keep every triangle it ever baked.
		std::unordered_map<std::uint64_t, JPH::ShapeRefC> MeshShapeCache;
		std::unordered_map<std::uint64_t, JPH::ShapeRefC> ConvexHullShapeCache;

		// Every body whose CollisionGroup names the filter holds a reference to it, so it lives until
		// PhysicsSystem destroys the last of them. IgnoredPartners lists each body's ignored partners;
		// BodyGroups holds the user group of each body in one (never a group 0 entry). A body is
		// detached from the filter when it has neither.
		JPH::Ref<CollisionGroupFilter> PairFilter = new CollisionGroupFilter();
		std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> IgnoredPartners;
		struct BodyGroup
		{
			std::uint32_t Group = 0;
			bool Within = false;
		};
		std::unordered_map<std::uint32_t, BodyGroup> BodyGroups;
		std::uint64_t NextCollisionGroup = 1;

		// One per live constraint. A Jolt constraint holds raw Body pointers, so every one of a body's
		// is removed (BodyConstraints, in creation order) before the body is. Ids are never reused, so
		// a stale one simply misses the map.
		struct ConstraintRecord
		{
			JPH::Ref<JPH::TwoBodyConstraint> Constraint;
			ConstraintType3D Type = ConstraintType3D::Fixed;
			PhysicsBodyId3D BodyA = k_InvalidBody3D;
			PhysicsBodyId3D BodyB = k_InvalidBody3D;
			JPH::Vec3 LocalA = JPH::Vec3::sZero();
			JPH::Vec3 LocalB = JPH::Vec3::sZero();
			bool IgnoresPair = false;
			std::uint32_t UserData = 0;
			float BreakForce = 0.0f;
			float BreakTorque = 0.0f;
			// Jolt fixes the set of solved constraints when a step starts, so a pair woken during Update keeps stale lambdas.
			bool SolvedLastStep = false;

			// Indexed by MotorAxis3D: a Hinge uses Hinge, a SwingTwist Swing and Twist.
			struct MotorState
			{
				MotorMode3D Mode = MotorMode3D::Off;
				MotorParams3D Params;
			};
			MotorState Motors[3];
			glm::quat TargetRotation{ 1.0f, 0.0f, 0.0f, 0.0f };
			glm::vec3 TargetVelocity{ 0.0f };
			JPH::Vec3 HingeAxisA = JPH::Vec3::sAxisY();
		};

		float LastDeltaTime = 0.0f;
		int LastCollisionSteps = 1;

		std::unordered_map<ConstraintId3D, ConstraintRecord> Constraints;
		std::unordered_map<PhysicsBodyId3D, std::vector<ConstraintId3D>> BodyConstraints;
		ConstraintId3D NextConstraintId = 0;

		// Constraints with a non-zero break limit, ascending by id, so the break pass never depends on hash order.
		std::vector<ConstraintId3D> Breakable;
		static constexpr std::size_t k_MaxBroken = 4096;
		std::vector<ConstraintBreak3D> Broken;
		bool BrokenOverflowWarned = false;

		// The controllers that block one another (CharacterControllerParams3D::CollideWithCharacters).
		// Each removes itself when destroyed, which the world outlives.
		JPH::CharacterVsCharacterCollisionSimple CharacterCollision;

		explicit JoltPhysics3DData(JPH::uint maxBodies)
			: TempAllocator(32 * 1024 * 1024) // per-Update working memory; must cover the limits below
		{
			SharedJobs = Jobs::SharePool();
			if (SharedJobs)
				JobSystem = SharedJobs.get();
			else
			{
				SerialJobs = std::make_unique<JPH::JobSystemThreadPool>(JPH::cMaxPhysicsJobs, JPH::cMaxPhysicsBarriers, 0);
				JobSystem = SerialJobs.get();
			}

			// maxBodyPairs / maxContactConstraints are Jolt's documented "real project"
			// values and are independent of maxBodies. The contact-constraint buffer
			// dominates the temp-allocator footprint (~480 bytes each), so keep it sane.
			constexpr JPH::uint k_MaxBodyPairs = 65536;
			constexpr JPH::uint k_MaxContactConstraints = 10240;

			PhysicsSystem.Init(maxBodies, /*numBodyMutexes*/ 0, k_MaxBodyPairs, k_MaxContactConstraints,
				BroadPhaseLayerInterface, ObjectVsBroadPhaseLayerFilter, ObjectLayerPairFilter);
		}
	};

}
