#include "depch.h"
#include "DingoEngine/Scene/Systems/PhysicsSync.h"

#include "DingoEngine/Core/Profiler.h"
#include "DingoEngine/Scene/Components.h"
#include "DingoEngine/Scene/Systems/HierarchySystem.h"
#include "DingoEngine/Scene/Systems/RuntimeComponents.h"

#include <algorithm>
#include <cmath>

namespace Dingo
{

	namespace Internal
	{

		namespace
		{
			std::uint64_t PackPair(std::uint32_t first, std::uint32_t second)
			{
				return (static_cast<std::uint64_t>(first) << 32) | second;
			}

			void WriteMotors(Physics3D& physics, ConstraintId3D constraint, const Constraint3DComponent& settings)
			{
				if (settings.Type == ConstraintType3D::Hinge)
					physics.SetMotor(constraint, MotorAxis3D::Hinge, settings.MotorMode, settings.Motor);
				else if (settings.Type == ConstraintType3D::SwingTwist)
				{
					physics.SetMotor(constraint, MotorAxis3D::Swing, settings.MotorMode, settings.Motor);
					physics.SetMotor(constraint, MotorAxis3D::Twist, settings.MotorMode, settings.TwistMotor);
				}
				else
					return;
				physics.SetMotorTargetRotation(constraint, settings.TargetRotation);
				physics.SetMotorTargetVelocity(constraint, settings.TargetAngularVelocity);
			}

			// Withdraws every pair in `applied` that `wanted` no longer has, then (re)applies all of
			// `wanted`, which becomes the new `applied`. apply(first, second, ignore) must be a no-op
			// for a pair that is already in that state.
			template<typename Apply>
			void SyncPairs(std::vector<std::uint64_t>& applied, std::vector<std::uint64_t>& wanted, Apply apply)
			{
				if (applied.empty() && wanted.empty())
					return;

				std::sort(wanted.begin(), wanted.end());
				wanted.erase(std::unique(wanted.begin(), wanted.end()), wanted.end());

				for (std::uint64_t pair : applied)
				{
					if (!std::binary_search(wanted.begin(), wanted.end(), pair))
						apply(static_cast<std::uint32_t>(pair >> 32), static_cast<std::uint32_t>(pair), false);
				}

				for (std::uint64_t pair : wanted)
					apply(static_cast<std::uint32_t>(pair >> 32), static_cast<std::uint32_t>(pair), true);

				applied.swap(wanted);
			}
		}

		void PhysicsSync::Start(entt::registry& registry, const glm::vec2& gravity2D, const glm::vec3& gravity3D)
		{
			m_Memo.Begin(registry);

			auto rb2dView = registry.view<RigidBody2DComponent>();
			if ((!m_Physics2D || !m_Physics2D->IsValid()) && rb2dView.begin() != rb2dView.end())
			{
				m_Physics2D.reset(Physics2D::Create());
				m_Physics2D->Initialize(gravity2D);

				for (entt::entity handle : rb2dView)
					CreateBody2D(registry, handle, &m_Memo);
			}

			auto rb3dView = registry.view<RigidBody3DComponent>();
			auto cc3dView = registry.view<CharacterController3DComponent>();
			auto ragdollView = registry.view<RagdollComponent>();
			const bool needs3D = rb3dView.begin() != rb3dView.end() || cc3dView.begin() != cc3dView.end() || ragdollView.begin() != ragdollView.end();
			if ((!m_Physics3D || !m_Physics3D->IsValid()) && needs3D)
			{
				Physics3DParams params;
				params.Gravity = gravity3D;
				m_Physics3D.reset(Physics3D::Create());
				m_Physics3D->Initialize(params);

				for (entt::entity handle : rb3dView)
					CreateBody3D(registry, handle, &m_Memo);

				for (entt::entity handle : cc3dView)
					CreateController(registry, handle, &m_Memo);

				SyncConstraints(registry);
				m_Ragdolls.Sync(registry, *m_Physics3D, 0.0f);
			}
		}

		void PhysicsSync::TakeBrokenConstraints(std::vector<BrokenConstraint>& out)
		{
			out.insert(out.end(), m_Broken.begin(), m_Broken.end());
			m_Broken.clear();
		}

		void PhysicsSync::Stop(entt::registry& registry)
		{
			m_Broken.clear();
			if (m_Physics2D && m_Physics2D->IsValid())
			{
				m_Physics2D->Shutdown(); // also destroys all bodies + shapes
				m_Physics2D.reset();
				registry.clear<RigidBody2DRuntime>();
			}

			if (m_Physics3D && m_Physics3D->IsValid())
			{
				// Character controllers hold the world, so tear them down BEFORE the Physics3D.
				m_Controllers.clear();
				registry.clear<CharacterController3DRuntime>();
				registry.clear<Constraint3DRuntime>();
				m_Ragdolls.Clear(registry);
				m_ConstraintReported.clear();
				m_ConstraintRejected.clear();

				m_Physics3D->Shutdown(); // destroys all 3D bodies
				m_Physics3D.reset();
				registry.clear<RigidBody3DRuntime>();
				m_IgnoredPairs.clear();
				m_IgnoredControllerBodies.clear();
			}
		}

		void PhysicsSync::Step(entt::registry& registry, float deltaTime)
		{
			if (m_Physics2D && m_Physics2D->IsValid())
			{
				DriveKinematicChildren2D(registry, deltaTime);
				m_Physics2D->Step(deltaTime, m_SubStepCount);

				m_ChildWriteBacks2D.clear();

				auto view = registry.view<RigidBody2DRuntime, TransformComponent>();
				for (entt::entity handle : view)
				{
					// Static bodies never move — skip the read-back so we don't churn over
					// them or revert a runtime edit to a static entity's Transform.
					const BodyType2D type = view.get<RigidBody2DRuntime>(handle).Type;
					if (type == BodyType2D::Static)
						continue;

					const PhysicsBodyId2D body = view.get<RigidBody2DRuntime>(handle).Body;
					glm::vec2 position = m_Physics2D->GetPosition(body);
					float angle = m_Physics2D->GetAngle(body);

					if (HierarchySystem::GetParent(registry, handle) != entt::null)
					{
						if (type != BodyType2D::Kinematic)
							m_ChildWriteBacks2D.push_back({ handle, 0, position, angle });
						continue;
					}

					TransformComponent& transform = view.get<TransformComponent>(handle);
					transform.Position.x = position.x;
					transform.Position.y = position.y;
					transform.Rotation = glm::degrees(angle);
				}

				WriteBackChildren2D(registry);
			}

			if (!m_Physics3D || !m_Physics3D->IsValid())
				return;

			// One collision step per 1/60 s, as Jolt recommends: a single step over a 30 fps frame
			// lets a falling body cross a mesh collider's zero-thickness triangles. The 0.1
			// tolerance keeps 60 Hz frame jitter at one step. The per-frame delta is capped at
			// k_MaxStepTime; a long fixed tick (SceneParams::FixedTick) gets as many steps as it needs.
			const int collisionSteps = (std::max)(static_cast<int>(std::ceil(deltaTime * 60.0f - 0.1f)), 1);

			SyncConstraints(registry);
			m_Ragdolls.Sync(registry, *m_Physics3D, deltaTime);
			SyncAncestorFilters(registry);
			DriveKinematicChildren(registry, deltaTime);
			m_Physics3D->Step(deltaTime, collisionSteps);
			DrainBrokenConstraints(registry);

			m_ChildWriteBacks.clear();

			{
				DE_PROFILE_SCOPE("PhysicsSync::WriteBack3D");
				auto view = registry.view<RigidBody3DRuntime, Transform3DComponent>();
				for (entt::entity handle : view)
				{
					// Static bodies never move — skip the read-back so we don't churn over
					// them or revert a runtime edit to a static entity's Transform3D.
					RigidBody3DRuntime& runtime = view.get<RigidBody3DRuntime>(handle);
					const BodyType3D type = runtime.Type;
					if (type == BodyType3D::Static)
						continue;

					const PhysicsBodyId3D body = runtime.Body;
					const bool parented = HierarchySystem::GetParent(registry, handle) != entt::null;

					// A sleeping body doesn't move, so one asleep since the last write-back keeps the pose
					// written then; a parented one still goes the long way, since its parent may have moved.
					// Holds while a step is shorter than Jolt's 0.5 s time before sleep: a body woken
					// between two write-backs can't move and fall asleep again before the second.
					const bool awake = m_Physics3D->IsBodyAwake(body);
					const bool settled = !awake && !runtime.WasAwake;
					runtime.WasAwake = awake;
					if (settled && !parented)
					{
						Transform3DComponent& transform = view.get<Transform3DComponent>(handle);
						transform.Position = runtime.WrittenPosition;
						transform.Rotation = runtime.WrittenRotation;
						continue;
					}

					glm::vec3 position;
					glm::quat rotation;
					m_Physics3D->GetPositionAndRotation(body, position, rotation);
					runtime.WrittenPosition = position;
					runtime.WrittenRotation = rotation;

					if (parented)
					{
						if (type != BodyType3D::Kinematic)
							m_ChildWriteBacks.push_back({ handle, 0, position, rotation });
						continue;
					}

					Transform3DComponent& transform = view.get<Transform3DComponent>(handle);
					transform.Position = position;
					transform.Rotation = rotation;
				}
			}

			// Character controllers: update each (scripts set its velocity in their
			// OnUpdate), then write the swept position/rotation back onto the entity's
			// Transform3D. Their capsule "feet" position is the transform origin.
			auto ccView = registry.view<CharacterController3DRuntime, CharacterController3DComponent, Transform3DComponent>();
			for (entt::entity handle : ccView)
			{
				CharacterController3D* controller = m_Controllers[ccView.get<CharacterController3DRuntime>(handle).Index].get();
				controller->Update(deltaTime);

				if (HierarchySystem::GetParent(registry, handle) != entt::null)
				{
					m_ChildWriteBacks.push_back({ handle, 0, controller->GetPosition(), controller->GetRotation() });
					continue;
				}

				Transform3DComponent& transform = ccView.get<Transform3DComponent>(handle);
				transform.Position = controller->GetPosition();
				transform.Rotation = controller->GetRotation();
			}

			WriteBackChildren(registry);
			m_Ragdolls.AfterStep(registry, *m_Physics3D);
		}

		void PhysicsSync::SyncConstraints(entt::registry& registry)
		{
			if (!m_Physics3D || !m_Physics3D->IsValid())
				return;

			m_ConstraintScratch.clear();
			auto built = registry.view<Constraint3DRuntime>();
			for (entt::entity handle : built)
			{
				if (!m_Physics3D->IsConstraintValid(built.get<Constraint3DRuntime>(handle).Constraint))
					m_ConstraintScratch.push_back(handle);
			}
			for (entt::entity handle : m_ConstraintScratch)
			{
				registry.remove<Constraint3DRuntime>(handle);
				const Constraint3DComponent* settings = registry.try_get<Constraint3DComponent>(handle);
				if (settings && settings->Other && m_EntityMap)
				{
					const auto found = m_EntityMap->find(settings->Other);
					if (found == m_EntityMap->end() || !registry.valid(found->second))
						m_ConstraintReported.insert(handle);
				}
			}

			for (auto [handle, runtime, settings] : registry.view<Constraint3DRuntime, Constraint3DComponent>().each())
				WriteMotors(*m_Physics3D, runtime.Constraint, settings);

			m_ConstraintScratch.clear();
			auto pending = registry.view<Constraint3DComponent>(entt::exclude<Constraint3DRuntime, InactiveComponent>);
			for (entt::entity handle : pending)
				m_ConstraintScratch.push_back(handle);
			for (entt::entity handle : m_ConstraintScratch)
				BuildConstraint(registry, handle);
		}

		void PhysicsSync::DrainBrokenConstraints(entt::registry& registry)
		{
			m_BreakScratch.clear();
			m_Physics3D->ConsumeBrokenConstraints(m_BreakScratch);
			for (const ConstraintBreak3D& info : m_BreakScratch)
			{
				const entt::entity handle = static_cast<entt::entity>(info.UserData);
				if (!registry.valid(handle))
					continue;
				const Constraint3DRuntime* runtime = registry.try_get<Constraint3DRuntime>(handle);
				if (!runtime || runtime->Constraint != info.Constraint)
					continue;

				m_Broken.push_back({ handle, runtime->Other, info });
				registry.remove<Constraint3DComponent>(handle);
			}
		}

		void PhysicsSync::BuildConstraint(entt::registry& registry, entt::entity handle)
		{
			if (m_ConstraintRejected.contains(handle))
				return;

			const std::string name = registry.all_of<TagComponent>(handle) ? registry.get<TagComponent>(handle).Tag : std::string();
			auto reportOnce = [&](const char* reason)
			{
				if (m_ConstraintReported.insert(handle).second)
					DE_CORE_WARN("Constraint3DComponent on '{}': {}; no constraint built", name, reason);
			};

			const RigidBody3DRuntime* own = registry.try_get<RigidBody3DRuntime>(handle);
			if (!own)
			{
				if (!registry.all_of<RigidBody3DComponent>(handle))
					reportOnce("the entity has no RigidBody3DComponent");
				return;
			}

			const Constraint3DComponent& settings = registry.get<Constraint3DComponent>(handle);
			entt::entity other = entt::null;
			PhysicsBodyId3D otherBody = k_InvalidBody3D;
			if (settings.Other)
			{
				if (m_EntityMap)
				{
					const auto found = m_EntityMap->find(settings.Other);
					if (found != m_EntityMap->end() && registry.valid(found->second))
						other = found->second;
				}
				if (other == entt::null)
				{
					reportOnce("Other names no entity");
					return;
				}
				if (!registry.all_of<RigidBody3DComponent>(other))
				{
					reportOnce("Other has no RigidBody3DComponent");
					return;
				}

				const RigidBody3DRuntime* otherRuntime = registry.try_get<RigidBody3DRuntime>(other);
				if (!otherRuntime)
					return;
				otherBody = otherRuntime->Body;
			}

			glm::vec3 position, scale(1.0f);
			glm::quat rotation;
			if (const Transform3DComponent* transform = registry.try_get<Transform3DComponent>(handle))
				HierarchySystem::WorldPose(registry, handle, *transform, position, rotation, scale);

			ConstraintParams3D params(settings.Type, own->Body, otherBody);
			params.AnchorA = scale * settings.AnchorA;
			params.AnchorB = settings.AnchorB;
			params.AxisA = settings.AxisA;
			params.AxisB = settings.AxisB;
			params.NormalAxisA = settings.NormalAxisA;
			params.NormalAxisB = settings.NormalAxisB;
			params.MinLimit = settings.MinLimit;
			params.MaxLimit = settings.MaxLimit;
			params.SwingLimitY = settings.SwingLimitY;
			params.SwingLimitZ = settings.SwingLimitZ;
			params.TwistMin = settings.TwistMin;
			params.TwistMax = settings.TwistMax;
			params.CollideConnected = settings.CollideConnected;
			params.BreakForce = settings.BreakForce;
			params.BreakTorque = settings.BreakTorque;
			params.UserData = static_cast<std::uint32_t>(handle);

			const ConstraintId3D constraint = m_Physics3D->CreateConstraint(params);
			if (constraint == k_InvalidConstraint3D)
			{
				m_ConstraintRejected.insert(handle);
				return;
			}

			m_ConstraintReported.erase(handle);
			WriteMotors(*m_Physics3D, constraint, settings);
			registry.emplace<Constraint3DRuntime>(handle) = { constraint, other };
		}

		void PhysicsSync::SyncAncestorFilters(entt::registry& registry)
		{
			m_WantedPairs.clear();
			m_WantedControllerBodies.clear();

			auto view = registry.view<RigidBody3DRuntime, HierarchyComponent>();
			for (entt::entity handle : view)
			{
				const entt::entity parent = view.get<HierarchyComponent>(handle).Parent;
				if (parent == entt::null || view.get<RigidBody3DRuntime>(handle).Type != BodyType3D::Kinematic)
					continue;

				const PhysicsBodyId3D body = view.get<RigidBody3DRuntime>(handle).Body;
				for (entt::entity ancestor = parent; ancestor != entt::null; ancestor = HierarchySystem::GetParent(registry, ancestor))
				{
					if (const RigidBody3DRuntime* runtime = registry.try_get<RigidBody3DRuntime>(ancestor))
						m_WantedPairs.push_back(PackPair(body, runtime->Body));
					if (const CharacterController3DRuntime* slot = registry.try_get<CharacterController3DRuntime>(ancestor))
						m_WantedControllerBodies.push_back(PackPair(slot->Index, body));
					if (const RagdollRuntime* ragdoll = registry.try_get<RagdollRuntime>(ancestor))
					{
						for (const RagdollRuntime::Part& part : ragdoll->Parts)
							m_WantedPairs.push_back(PackPair(body, part.Body));
					}
				}
			}

			// A ragdoll's limbs sit inside its entity's own body or controller capsule.
			auto ragdolls = registry.view<RagdollRuntime>();
			for (entt::entity handle : ragdolls)
			{
				const RigidBody3DRuntime* own = registry.try_get<RigidBody3DRuntime>(handle);
				const CharacterController3DRuntime* slot = registry.try_get<CharacterController3DRuntime>(handle);
				for (const RagdollRuntime::Part& part : ragdolls.get<RagdollRuntime>(handle).Parts)
				{
					if (own)
						m_WantedPairs.push_back(PackPair(part.Body, own->Body));
					if (slot)
						m_WantedControllerBodies.push_back(PackPair(slot->Index, part.Body));
				}
			}

			SyncPairs(m_IgnoredPairs, m_WantedPairs, [this](std::uint32_t child, std::uint32_t ancestor, bool ignore)
			{
				m_Physics3D->IgnoreCollision(child, ancestor, ignore);
			});

			SyncPairs(m_IgnoredControllerBodies, m_WantedControllerBodies, [this](std::uint32_t slot, std::uint32_t body, bool ignore)
			{
				if (slot < m_Controllers.size() && m_Controllers[slot])
					m_Controllers[slot]->IgnoreBody(body, ignore);
			});
		}

		void PhysicsSync::DriveKinematicChildren2D(entt::registry& registry, float deltaTime)
		{
			m_KinematicChildren.clear();
			auto view = registry.view<RigidBody2DRuntime, HierarchyComponent>();
			for (entt::entity handle : view)
			{
				if (view.get<RigidBody2DRuntime>(handle).Type == BodyType2D::Kinematic && view.get<HierarchyComponent>(handle).Parent != entt::null)
					m_KinematicChildren.push_back({ handle, HierarchySystem::Depth(registry, handle) });
			}

			std::stable_sort(m_KinematicChildren.begin(), m_KinematicChildren.end(), [](const KinematicChild& a, const KinematicChild& b)
			{
				return a.Depth < b.Depth;
			});

			BeginPrediction(registry);
			for (const KinematicChild& child : m_KinematicChildren)
			{
				glm::vec3 position;
				float rotation;
				PredictedWorldPose2D(registry, HierarchySystem::GetParent(registry, child.Handle), deltaTime, position, rotation);
				if (const TransformComponent* local = registry.try_get<TransformComponent>(child.Handle))
					HierarchySystem::Compose2D(position, rotation, *local);

				m_Physics2D->MoveKinematic(registry.get<RigidBody2DRuntime>(child.Handle).Body, glm::vec2(position), glm::radians(rotation), deltaTime);
			}
		}

		void PhysicsSync::BeginPrediction(const entt::registry& registry)
		{
			m_Memo.Begin(registry);
			if (++m_PredictionPass == 0)
			{
				for (PredictedEntry& entry : m_Predicted)
					entry.Pass = 0;
				m_PredictionPass = 1;
			}
		}

		PhysicsSync::PredictedEntry& PhysicsSync::Predicted(entt::entity handle)
		{
			const std::size_t index = static_cast<std::size_t>(entt::to_entity(handle));
			if (index >= m_Predicted.size())
				m_Predicted.resize(index + 1);
			return m_Predicted[index];
		}

		bool PhysicsSync::PredictedPose2D(const entt::registry& registry, entt::entity handle, float deltaTime, glm::vec3& position, float& rotation)
		{
			const RigidBody2DRuntime* body = registry.try_get<RigidBody2DRuntime>(handle);
			if (!body || body->Type == BodyType2D::Static)
				return false;

			float unusedRotation;
			m_Memo.Pose2D(handle, position, unusedRotation);
			const glm::vec2 xy = m_Physics2D->GetPosition(body->Body) + m_Physics2D->GetLinearVelocity(body->Body) * deltaTime;
			position = { xy.x, xy.y, position.z };
			rotation = glm::degrees(m_Physics2D->GetAngle(body->Body) + m_Physics2D->GetAngularVelocity(body->Body) * deltaTime);
			return true;
		}

		void PhysicsSync::PredictedWorldPose2D(const entt::registry& registry, entt::entity handle, float deltaTime, glm::vec3& position, float& rotation)
		{
			position = glm::vec3(0.0f);
			rotation = 0.0f;
			m_PredictionChain.clear();
			for (entt::entity e = handle; e != entt::null; e = HierarchySystem::GetParent(registry, e))
			{
				const PredictedEntry& known = Predicted(e);
				if (known.Pass == m_PredictionPass)
				{
					position = known.Position;
					rotation = known.Rotation;
					break;
				}
				if (PredictedPose2D(registry, e, deltaTime, position, rotation))
				{
					PredictedEntry& entry = Predicted(e);
					entry.Position = position;
					entry.Rotation = rotation;
					entry.Pass = m_PredictionPass;
					break;
				}
				m_PredictionChain.push_back(e);
			}

			for (auto it = m_PredictionChain.rbegin(); it != m_PredictionChain.rend(); ++it)
			{
				if (const TransformComponent* local = registry.try_get<TransformComponent>(*it))
					HierarchySystem::Compose2D(position, rotation, *local);

				PredictedEntry& entry = Predicted(*it);
				entry.Position = position;
				entry.Rotation = rotation;
				entry.Pass = m_PredictionPass;
			}
		}

		void PhysicsSync::WriteBackChildren2D(entt::registry& registry)
		{
			if (m_ChildWriteBacks2D.empty())
				return;

			m_Memo.Begin(registry);
			for (ChildWriteBack2D& writeBack : m_ChildWriteBacks2D)
				writeBack.Depth = m_Memo.Depth(writeBack.Handle);

			std::stable_sort(m_ChildWriteBacks2D.begin(), m_ChildWriteBacks2D.end(), [](const ChildWriteBack2D& a, const ChildWriteBack2D& b)
			{
				return a.Depth < b.Depth;
			});

			for (const ChildWriteBack2D& writeBack : m_ChildWriteBacks2D)
			{
				if (TransformComponent* transform = registry.try_get<TransformComponent>(writeBack.Handle))
				{
					m_Memo.SetWorldXY2D(writeBack.Handle, *transform, writeBack.Position);
					m_Memo.SetWorldRotation2D(writeBack.Handle, *transform, glm::degrees(writeBack.Angle));
				}
			}
		}

		void PhysicsSync::DriveKinematicChildren(entt::registry& registry, float deltaTime)
		{
			m_KinematicChildren.clear();
			auto view = registry.view<RigidBody3DRuntime, HierarchyComponent>();
			for (entt::entity handle : view)
			{
				if (view.get<RigidBody3DRuntime>(handle).Type == BodyType3D::Kinematic && view.get<HierarchyComponent>(handle).Parent != entt::null)
					m_KinematicChildren.push_back({ handle, HierarchySystem::Depth(registry, handle) });
			}

			// Shallowest first: a kinematic parent's MoveKinematic sets the velocity its children are
			// predicted from.
			std::stable_sort(m_KinematicChildren.begin(), m_KinematicChildren.end(), [](const KinematicChild& a, const KinematicChild& b)
			{
				return a.Depth < b.Depth;
			});

			BeginPrediction(registry);
			for (const KinematicChild& child : m_KinematicChildren)
			{
				const glm::mat4 world = PredictedWorldTransform(registry, HierarchySystem::GetParent(registry, child.Handle), deltaTime)
					* HierarchySystem::LinkTransform(registry, child.Handle);

				glm::vec3 position, scale;
				glm::quat rotation;
				HierarchySystem::Decompose(world, position, rotation, scale);
				m_Physics3D->MoveKinematic(registry.get<RigidBody3DRuntime>(child.Handle).Body, position, rotation, deltaTime);
			}
		}

		bool PhysicsSync::PredictedPose(const entt::registry& registry, entt::entity handle, float deltaTime, glm::mat4& world)
		{
			glm::vec3 position;
			glm::quat rotation;

			const RigidBody3DRuntime* body = registry.try_get<RigidBody3DRuntime>(handle);
			const CharacterController3DRuntime* controllerSlot = registry.try_get<CharacterController3DRuntime>(handle);
			const CharacterController3D* controller = controllerSlot ? m_Controllers[controllerSlot->Index].get() : nullptr;

			if (body && body->Type != BodyType3D::Static)
			{
				// The same integration Jolt applies over the step: exact for a MoveKinematic'd body,
				// and blind to this step's contacts and gravity for a dynamic one.
				position = m_Physics3D->GetPosition(body->Body) + m_Physics3D->GetLinearVelocity(body->Body) * deltaTime;
				rotation = m_Physics3D->GetRotation(body->Body);
				const glm::vec3 angularStep = m_Physics3D->GetAngularVelocity(body->Body) * deltaTime;
				const float angle = glm::length(angularStep);
				if (angle > 1e-6f)
					rotation = glm::normalize(glm::angleAxis(angle, angularStep / angle) * rotation);
			}
			else if (controller)
			{
				position = controller->GetPosition() + controller->GetLinearVelocity() * deltaTime;
				rotation = controller->GetRotation();
			}
			else
			{
				return false;
			}

			world = glm::translate(glm::mat4(1.0f), position) * glm::mat4_cast(rotation) * glm::scale(glm::mat4(1.0f), m_Memo.Scale(handle));
			return true;
		}

		glm::mat4 PhysicsSync::PredictedWorldTransform(const entt::registry& registry, entt::entity handle, float deltaTime)
		{
			// Climbs to an ancestor already predicted this pass, or the nearest one whose pose physics
			// decides this step, then composes the links below it root-first, the same order
			// HierarchySystem::WorldTransform uses; every entity on the way is kept for its other
			// descendants.
			glm::mat4 world(1.0f);
			m_PredictionChain.clear();
			for (entt::entity e = handle; e != entt::null; e = HierarchySystem::GetParent(registry, e))
			{
				const PredictedEntry& known = Predicted(e);
				if (known.Pass == m_PredictionPass)
				{
					world = known.World;
					break;
				}
				if (PredictedPose(registry, e, deltaTime, world))
				{
					PredictedEntry& entry = Predicted(e);
					entry.World = world;
					entry.Pass = m_PredictionPass;
					break;
				}
				m_PredictionChain.push_back(e);
			}

			for (auto it = m_PredictionChain.rbegin(); it != m_PredictionChain.rend(); ++it)
			{
				world = world * HierarchySystem::LinkTransform(registry, *it);
				PredictedEntry& entry = Predicted(*it);
				entry.World = world;
				entry.Pass = m_PredictionPass;
			}

			return world;
		}

		void PhysicsSync::WriteBackChildren(entt::registry& registry)
		{
			if (m_ChildWriteBacks.empty())
				return;

			// Shallowest first: a simulated child's local is solved against its parent's world, which
			// must already hold this step's result when the parent is simulated too.
			m_Memo.Begin(registry);
			for (ChildWriteBack& writeBack : m_ChildWriteBacks)
				writeBack.Depth = m_Memo.Depth(writeBack.Handle);

			std::stable_sort(m_ChildWriteBacks.begin(), m_ChildWriteBacks.end(), [](const ChildWriteBack& a, const ChildWriteBack& b)
			{
				return a.Depth < b.Depth;
			});

			for (const ChildWriteBack& writeBack : m_ChildWriteBacks)
			{
				Transform3DComponent& transform = registry.get<Transform3DComponent>(writeBack.Handle);
				m_Memo.SetWorldPosition(writeBack.Handle, transform, writeBack.Position);
				m_Memo.SetWorldRotation(writeBack.Handle, transform, writeBack.Rotation);
			}
		}

		void PhysicsSync::CreateBodiesForEntity(entt::registry& registry, entt::entity handle)
		{
			CreateBody2D(registry, handle);
			CreateBody3D(registry, handle);
			CreateController(registry, handle);
		}

		void PhysicsSync::Connect(entt::registry& registry, const std::unordered_map<UUID, entt::entity>& entityMap)
		{
			m_EntityMap = &entityMap;
			// The hooks run while destroy and clear walk the registry's pools, where creating a
			// runtime pool on first use would invalidate that walk.
			registry.storage<RigidBody2DRuntime>();
			registry.storage<RigidBody3DRuntime>();
			registry.storage<CharacterController3DRuntime>();
			registry.storage<Constraint3DRuntime>();
			registry.storage<RagdollRuntime>();
			registry.on_destroy<RigidBody2DComponent>().connect<&PhysicsSync::DropBody2D>(*this);
			registry.on_destroy<RigidBody3DComponent>().connect<&PhysicsSync::DropBody3D>(*this);
			registry.on_destroy<CharacterController3DComponent>().connect<&PhysicsSync::DropController>(*this);
			registry.on_destroy<Constraint3DComponent>().connect<&PhysicsSync::DropConstraint>(*this);
			registry.on_destroy<RagdollComponent>().connect<&PhysicsSync::DropRagdoll>(*this);
		}

		void PhysicsSync::DropRagdoll(entt::registry& registry, entt::entity handle)
		{
			m_Ragdolls.Drop(registry, m_Physics3D.get(), handle);
		}

		void PhysicsSync::DropBody2D(entt::registry& registry, entt::entity handle)
		{
			if (const RigidBody2DRuntime* runtime = registry.try_get<RigidBody2DRuntime>(handle))
			{
				m_Physics2D->DestroyBody(runtime->Body);
				registry.remove<RigidBody2DRuntime>(handle);
			}
		}

		void PhysicsSync::DropConstraint(entt::registry& registry, entt::entity handle)
		{
			m_ConstraintReported.erase(handle);
			m_ConstraintRejected.erase(handle);
			if (const Constraint3DRuntime* runtime = registry.try_get<Constraint3DRuntime>(handle))
			{
				if (m_Physics3D)
					m_Physics3D->DestroyConstraint(runtime->Constraint);
				registry.remove<Constraint3DRuntime>(handle);
			}
		}

		void PhysicsSync::DropBody3D(entt::registry& registry, entt::entity handle)
		{
			DropConstraint(registry, handle);
			if (const RigidBody3DRuntime* runtime = registry.try_get<RigidBody3DRuntime>(handle))
			{
				m_Physics3D->DestroyBody(runtime->Body);
				registry.remove<RigidBody3DRuntime>(handle);
			}
		}

		void PhysicsSync::DropController(entt::registry& registry, entt::entity handle)
		{
			// The slot stays, null, so other entities' indices remain valid.
			if (const CharacterController3DRuntime* runtime = registry.try_get<CharacterController3DRuntime>(handle))
			{
				m_Controllers[runtime->Index].reset();
				registry.remove<CharacterController3DRuntime>(handle);
			}
		}

		void PhysicsSync::DestroyBodiesForEntity(entt::registry& registry, entt::entity handle)
		{
			DropConstraint(registry, handle);
			DropBody2D(registry, handle);
			DropBody3D(registry, handle);
			DropController(registry, handle);
			DropRagdoll(registry, handle);
		}

		bool PhysicsSync::IsRunning() const
		{
			return (m_Physics2D && m_Physics2D->IsValid())
				|| (m_Physics3D && m_Physics3D->IsValid());
		}

		void PhysicsSync::SetGravity(const glm::vec2& gravity)
		{
			if (m_Physics2D && m_Physics2D->IsValid())
				m_Physics2D->SetGravity(gravity);
		}

		void PhysicsSync::SetGravity(const glm::vec3& gravity)
		{
			if (m_Physics3D && m_Physics3D->IsValid())
				m_Physics3D->SetGravity(gravity);
		}

		CharacterController3D* PhysicsSync::GetController(const entt::registry& registry, entt::entity handle) const
		{
			if (!registry.valid(handle))
				return nullptr;

			const CharacterController3DRuntime* runtime = registry.try_get<CharacterController3DRuntime>(handle);
			return runtime ? m_Controllers[runtime->Index].get() : nullptr;
		}

		PhysicsBodyId2D PhysicsSync::RuntimeBody2D(const entt::registry& registry, entt::entity handle) const
		{
			if (!registry.valid(handle))
				return k_InvalidBody2D;

			const RigidBody2DRuntime* runtime = registry.try_get<RigidBody2DRuntime>(handle);
			return runtime ? runtime->Body : k_InvalidBody2D;
		}

		PhysicsBodyId3D PhysicsSync::RuntimeBody3D(const entt::registry& registry, entt::entity handle) const
		{
			if (!registry.valid(handle))
				return k_InvalidBody3D;

			const RigidBody3DRuntime* runtime = registry.try_get<RigidBody3DRuntime>(handle);
			return runtime ? runtime->Body : k_InvalidBody3D;
		}

		entt::entity PhysicsSync::EntityOfBody3D(const entt::registry& registry, PhysicsBodyId3D body) const
		{
			if (!m_Physics3D || !m_Physics3D->IsBodyValid(body))
				return entt::null;

			const entt::entity handle = static_cast<entt::entity>(m_Physics3D->GetUserData(body));
			if (!registry.valid(handle))
				return entt::null;
			return RuntimeBody3D(registry, handle) == body || m_Ragdolls.OwnsBody(registry, handle, body) ? handle : entt::null;
		}

		void PhysicsSync::PoseRagdolls(entt::registry& registry, float alpha)
		{
			if (m_Physics3D && m_Physics3D->IsValid())
				m_Ragdolls.Pose(registry, *m_Physics3D, alpha);
		}

		bool PhysicsSync::HasRagdolls(const entt::registry& registry) const
		{
			return registry.view<const RagdollRuntime>().size() != 0;
		}

		PhysicsBodyId3D PhysicsSync::RagdollBody(const entt::registry& registry, entt::entity handle, std::string_view joint) const
		{
			return m_Ragdolls.Body(registry, handle, joint);
		}

		void PhysicsSync::SensorOverlaps3D(const entt::registry& registry, entt::entity sensor, std::vector<entt::entity>& out) const
		{
			out.clear();
			const PhysicsBodyId3D sensorBody = RuntimeBody3D(registry, sensor);
			if (!m_Physics3D || sensorBody == k_InvalidBody3D)
				return;

			std::vector<PhysicsBodyId3D> bodies;
			m_Physics3D->GetSensorOverlaps(sensorBody, bodies);
			// A ragdoll's limbs all map to its entity, which is reported once.
			auto seen = [&out](entt::entity handle) { return std::find(out.begin(), out.end(), handle) != out.end(); };
			for (const PhysicsBodyId3D body : bodies)
			{
				const entt::entity handle = EntityOfBody3D(registry, body);
				if (handle != entt::null && !seen(handle))
					out.push_back(handle);
			}

			if (!m_Physics3D->IsSensor(sensorBody))
				return;

			auto view = registry.view<CharacterController3DRuntime>();
			for (const entt::entity handle : view)
			{
				const CharacterController3D* controller = m_Controllers[view.get<CharacterController3DRuntime>(handle).Index].get();
				if (controller && controller->IsOverlapping(sensorBody) && !seen(handle))
					out.push_back(handle);
			}
		}

		void PhysicsSync::CreateBody2D(entt::registry& registry, entt::entity handle, HierarchySystem::WorldMemo* memo)
		{
			if (!m_Physics2D || !m_Physics2D->IsValid())
				return;

			if (!registry.all_of<RigidBody2DComponent, TransformComponent>(handle))
				return;

			if (HierarchySystem::IsInactive(registry, handle))
				return;

			if (registry.all_of<RigidBody2DRuntime>(handle))
				return; // a body already exists for this entity — don't leak a second one

			const auto& rigidBody = registry.get<RigidBody2DComponent>(handle);
			const auto& transform = registry.get<TransformComponent>(handle);

			glm::vec3 position;
			float rotation;
			if (memo)
				memo->Pose2D(handle, transform, position, rotation);
			else
				HierarchySystem::WorldPose2D(registry, handle, transform, position, rotation);

			RigidBodyParams2D bodyParams;
			bodyParams.Type = rigidBody.Type;
			bodyParams.Position = { position.x, position.y };
			bodyParams.Rotation = glm::radians(rotation); // Transform stores degrees
			bodyParams.FixedRotation = rigidBody.FixedRotation;

			const PhysicsBodyId2D body = m_Physics2D->CreateBody(bodyParams);
			if (body == 0)
				return;

			RigidBody2DRuntime& runtime = registry.emplace<RigidBody2DRuntime>(handle);
			runtime.Body = body;
			runtime.Type = rigidBody.Type;

			// Collider sizes are fractions of the entity's full extent (Transform.Size);
			// resolve them to world units here, so { 0.5, 0.5 } / radius 0.5 fits the quad.
			if (registry.all_of<BoxCollider2DComponent>(handle))
			{
				const auto& collider = registry.get<BoxCollider2DComponent>(handle);

				BoxShapeParams2D shapeParams;
				shapeParams.HalfExtents = { transform.Size.x * collider.HalfExtents.x, transform.Size.y * collider.HalfExtents.y };
				shapeParams.Center = { collider.Offset.x * transform.Size.x, collider.Offset.y * transform.Size.y };
				shapeParams.Density = collider.Density;
				shapeParams.Friction = collider.Friction;
				shapeParams.Restitution = collider.Restitution;

				runtime.BoxShape = m_Physics2D->AddBoxShape(body, shapeParams);
			}

			if (registry.all_of<CircleCollider2DComponent>(handle))
			{
				const auto& collider = registry.get<CircleCollider2DComponent>(handle);

				CircleShapeParams2D shapeParams;
				shapeParams.Radius = transform.Size.x * collider.Radius;
				shapeParams.Center = { collider.Offset.x * transform.Size.x, collider.Offset.y * transform.Size.y };
				shapeParams.Density = collider.Density;
				shapeParams.Friction = collider.Friction;
				shapeParams.Restitution = collider.Restitution;

				runtime.CircleShape = m_Physics2D->AddCircleShape(body, shapeParams);
			}
		}

		void PhysicsSync::CreateBody3D(entt::registry& registry, entt::entity handle, HierarchySystem::WorldMemo* memo)
		{
			if (!m_Physics3D || !m_Physics3D->IsValid())
				return;

			if (!registry.all_of<RigidBody3DComponent, Transform3DComponent>(handle))
				return;

			if (HierarchySystem::IsInactive(registry, handle))
				return;

			if (registry.all_of<RigidBody3DRuntime>(handle))
				return; // a body already exists for this entity — don't leak a second one

			const auto& rigidBody = registry.get<RigidBody3DComponent>(handle);

			glm::vec3 scale;
			RigidBodyParams3D params;
			const Transform3DComponent& transform = registry.get<Transform3DComponent>(handle);
			if (memo)
				memo->Pose(handle, transform, params.Position, params.Rotation, scale);
			else
				HierarchySystem::WorldPose(registry, handle, transform, params.Position, params.Rotation, scale);
			params.Type = rigidBody.Type;
			params.ContinuousCollision = rigidBody.ContinuousCollision;
			params.IsSensor = rigidBody.IsSensor;
			params.QueryLayers = rigidBody.QueryLayers;
			params.CollisionGroup = rigidBody.CollisionGroup;
			params.CollideWithinGroup = rigidBody.CollideWithinGroup;
			params.UserData = static_cast<std::uint32_t>(handle);

			// The collider shape is baked into the body at creation. Collider sizes are
			// fractions of the entity's full extent (its world scale), so a unit-scaled
			// entity with the default collider exactly fills its box. A mirrored axis keeps a
			// primitive's size positive; only the mesh collider takes the sign.
			const glm::vec3 size = glm::abs(scale);
			if (registry.all_of<SphereCollider3DComponent>(handle))
			{
				auto& collider = registry.get<SphereCollider3DComponent>(handle);
				params.Shape = ColliderShape3D::Sphere;
				params.Radius = size.x * collider.Radius;
				params.Friction = collider.Friction;
				params.Restitution = collider.Restitution;
			}
			else if (registry.all_of<CapsuleCollider3DComponent>(handle))
			{
				auto& collider = registry.get<CapsuleCollider3DComponent>(handle);
				params.Shape = ColliderShape3D::Capsule;
				params.Radius = size.x * collider.Radius;
				params.HalfHeight = size.y * collider.HalfHeight;
				params.Friction = collider.Friction;
				params.Restitution = collider.Restitution;
			}
			else if (registry.all_of<BoxCollider3DComponent>(handle))
			{
				auto& collider = registry.get<BoxCollider3DComponent>(handle);
				params.Shape = ColliderShape3D::Box;
				params.HalfExtents = size * collider.HalfExtents;
				params.Friction = collider.Friction;
				params.Restitution = collider.Restitution;
			}
			else if (registry.all_of<MeshCollider3DComponent>(handle))
			{
				auto& collider = registry.get<MeshCollider3DComponent>(handle);
				params.Shape = collider.Convex ? ColliderShape3D::ConvexHull : ColliderShape3D::Mesh;
				params.Mesh = collider.Mesh;
				if (!params.Mesh && registry.all_of<MeshRendererComponent>(handle))
					params.Mesh = registry.get<MeshRendererComponent>(handle).Mesh;
				if (!params.Mesh)
				{
					const std::string name = registry.all_of<TagComponent>(handle) ? registry.get<TagComponent>(handle).Tag : std::string();
					DE_CORE_ERROR("MeshCollider3DComponent on '{}' has no Mesh and no MeshRendererComponent::Mesh to fall back on; no body created", name);
					return;
				}
				params.MeshScale = scale;
				params.Friction = collider.Friction;
				params.Restitution = collider.Restitution;
			}
			else
			{
				// No collider component: fall back to a box matching the transform.
				params.Shape = ColliderShape3D::Box;
				params.HalfExtents = size * 0.5f;
			}

			const PhysicsBodyId3D body = m_Physics3D->CreateBody(params);
			if (body != k_InvalidBody3D)
				registry.emplace<RigidBody3DRuntime>(handle) = { body, rigidBody.Type };
		}

		void PhysicsSync::CreateController(entt::registry& registry, entt::entity handle, HierarchySystem::WorldMemo* memo)
		{
			if (!m_Physics3D || !m_Physics3D->IsValid())
				return;

			if (!registry.all_of<CharacterController3DComponent, Transform3DComponent>(handle))
				return;

			if (HierarchySystem::IsInactive(registry, handle))
				return;

			if (registry.all_of<CharacterController3DRuntime>(handle))
				return; // already created — don't leak a second controller

			const auto& cc = registry.get<CharacterController3DComponent>(handle);

			glm::vec3 scale;
			CharacterControllerParams3D params;
			params.Radius = cc.Radius;
			params.Height = cc.Height;
			params.StepHeight = cc.StepHeight;
			params.MaxSlopeAngle = cc.MaxSlopeAngle;
			params.CollideWithCharacters = cc.CollideWithCharacters;
			const Transform3DComponent& transform = registry.get<Transform3DComponent>(handle);
			if (memo)
				memo->Pose(handle, transform, params.Position, params.Rotation, scale);
			else
				HierarchySystem::WorldPose(registry, handle, transform, params.Position, params.Rotation, scale);

			std::unique_ptr<CharacterController3D> controller = m_Physics3D->CreateCharacterController(params);
			if (!controller)
				return;

			m_Controllers.push_back(std::move(controller));
			registry.emplace<CharacterController3DRuntime>(handle).Index = static_cast<std::uint32_t>(m_Controllers.size() - 1);
		}

	}

}
