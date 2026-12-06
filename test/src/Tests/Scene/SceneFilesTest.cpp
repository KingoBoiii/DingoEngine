#include "SceneFilesTest.h"

#include "DingoEngine/Graphics/IrradianceVolumeFormat.h"

#include <glm/gtc/constants.hpp>
#include <glm/gtc/quaternion.hpp>
#include <imgui.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

namespace
{
	using namespace Dingo;

	template<typename T>
	T Flipped(bool T::* member)
	{
		T value;
		value.*member = !(value.*member);
		return value;
	}

	struct Cargo
	{
		int Count = 0;
		float Weight = 1.0f;
		UUID Target;
	};

	class Greeter : public ScriptableEntity
	{
	public:
		static inline int Created = 0;
		static inline int Started = 0;
		static inline bool SawBody = false;
		static inline bool SawStopped = false;

		static void Reset()
		{
			Created = 0;
			Started = 0;
			SawBody = false;
			SawStopped = false;
		}

	protected:
		void OnCreate() override
		{
			Created++;
			SawBody = GetEntity().HasComponent<RigidBody3DComponent>();
			SawStopped = !GetScene().IsRunning();
		}

		void OnStart() override { Started++; }
	};

	struct Source
	{
		Entity Anchor, Pendulum, Exotic, Crate2D, Capsule, Walker, Rig, Lamp, Bulb, Hand, Sun, Environment, Duck, Fox, Label, Fountain, Speaker;
	};

	IrradianceVolumeData TinyVolumeData()
	{
		IrradianceVolumeData data;
		data.Counts = glm::uvec3(1u);
		data.Channels = { GIChannel{ GIChannelKind::Sky, glm::vec3(0.0f) }, GIChannel{ GIChannelKind::Static, glm::vec3(0.0f) } };
		data.VisibilityTilesPerRow = 1;
		data.ProbeState.assign(4, 0);
		data.ChannelSh.assign(data.Channels.size() * Internal::k_DgiShWords, 0);
		data.Visibility.assign(static_cast<size_t>(data.GetVisibilityWidth()) * data.GetVisibilityHeight() * 2, 0);
		return data;
	}

	struct Props
	{
		Mesh* Box = nullptr;
		Mesh* Sphere = nullptr;
		Material* Skin = nullptr;
		Texture* Picture = nullptr;
		Font* Typeface = nullptr;
		Model* Duck = nullptr;
		Model* Fox = nullptr;
		Environment* Sky = nullptr;
		IrradianceVolume* GIVolume = nullptr;
		ParticleEffect* Effect = nullptr;
		std::shared_ptr<AudioClip> Clip;
		AudioBusId Bus = k_InvalidBus;
	};

	Source BuildSource(Scene& scene, const Props& props)
	{
		Source s;
		scene.SetClearColor({ 0.1f, 0.12f, 0.2f, 1.0f });
		scene.SetGravity(glm::vec2(0.25f, -3.75f));
		scene.SetGravity(glm::vec3(0.0f, -9.81f, 0.0f));

		s.Anchor = scene.CreateEntity("Anchor");
		s.Anchor.AddComponent<Transform3DComponent>(Transform3DComponent({ 0.0f, 6.0f, 0.0f }, { 0.4f, 0.4f, 0.4f }));
		s.Anchor.AddComponent<RigidBody3DComponent>(RigidBody3DComponent(BodyType3D::Static));
		s.Anchor.AddComponent<MeshRendererComponent>(MeshRendererComponent(props.Box, { 0.8f, 0.3f, 0.3f, 1.0f }));

		s.Pendulum = scene.CreateEntity("Pendulum");
		s.Pendulum.AddComponent<Transform3DComponent>(Transform3DComponent({ 3.0f, 6.0f, 0.0f }));
		RigidBody3DComponent pendulumBody(BodyType3D::Dynamic);
		pendulumBody.ContinuousCollision = !pendulumBody.ContinuousCollision;
		pendulumBody.IsSensor = false;
		pendulumBody.QueryLayers = 5u;
		pendulumBody.Interpolate = !pendulumBody.Interpolate;
		pendulumBody.CollisionGroup = 3u;
		pendulumBody.CollideWithinGroup = !pendulumBody.CollideWithinGroup;
		s.Pendulum.AddComponent<RigidBody3DComponent>(pendulumBody);
		BoxCollider3DComponent pendulumBox;
		pendulumBox.HalfExtents = { 0.5f, 0.4f, 0.3f };
		pendulumBox.Friction = 0.31f;
		pendulumBox.Restitution = 0.17f;
		s.Pendulum.AddComponent<BoxCollider3DComponent>(pendulumBox);
		MeshRendererComponent pendulumMesh(props.Sphere, { 0.3f, 0.6f, 0.9f, 1.0f });
		pendulumMesh.Material = props.Skin;
		pendulumMesh.Shadows = ShadowCasting::Off;
		pendulumMesh.ShadowGroups = 3u;
		pendulumMesh.CullDistance = 120.0f;
		s.Pendulum.AddComponent<MeshRendererComponent>(pendulumMesh);
		Constraint3DComponent hinge(ConstraintType3D::Hinge, s.Anchor.GetUUID());
		hinge.AnchorA = { -3.0f, 0.0f, 0.0f };
		hinge.AxisA = hinge.AxisB = { 0.0f, 0.0f, 1.0f };
		hinge.NormalAxisA = hinge.NormalAxisB = { 1.0f, 0.0f, 0.0f };
		s.Pendulum.AddComponent<Constraint3DComponent>(hinge);

		s.Exotic = scene.CreateEntity("Exotic");
		s.Exotic.AddComponent<Transform3DComponent>(Transform3DComponent({ 6.0f, 6.0f, 0.0f }));
		s.Exotic.AddComponent<RigidBody3DComponent>(RigidBody3DComponent(BodyType3D::Dynamic));
		SphereCollider3DComponent sphere;
		sphere.Radius = 0.37f;
		sphere.Friction = 0.41f;
		sphere.Restitution = 0.13f;
		s.Exotic.AddComponent<SphereCollider3DComponent>(sphere);
		MeshRendererComponent exoticMesh(props.Box, { 0.9f, 0.8f, 0.3f, 1.0f });
		exoticMesh.Surface = SurfaceOverride().SetEmissiveColor({ 0.2f, 0.1f, 0.05f }).SetEmissiveStrength(1.5f).SetRoughness(0.35f).SetSpecular(0.45f).SetMetallic(0.25f);
		s.Exotic.AddComponent<MeshRendererComponent>(exoticMesh);
		Constraint3DComponent swingTwist(ConstraintType3D::SwingTwist, s.Anchor.GetUUID());
		swingTwist.AnchorA = { -6.0f, 0.0f, 0.0f };
		swingTwist.AnchorB = { 0.1f, 0.2f, 0.3f };
		swingTwist.AxisA = { 0.0f, 1.0f, 0.0f };
		swingTwist.AxisB = { 0.0f, 0.0f, 1.0f };
		swingTwist.NormalAxisA = { 1.0f, 0.0f, 0.0f };
		swingTwist.NormalAxisB = { 0.0f, 1.0f, 0.0f };
		swingTwist.MinLimit = -0.5f;
		swingTwist.MaxLimit = 0.7f;
		swingTwist.SwingLimitY = 0.4f;
		swingTwist.SwingLimitZ = 0.3f;
		swingTwist.TwistMin = -0.2f;
		swingTwist.TwistMax = 0.25f;
		swingTwist.CollideConnected = true;
		swingTwist.BreakForce = 5000.0f;
		swingTwist.BreakTorque = 6000.0f;
		swingTwist.MotorMode = MotorMode3D::Position;
		swingTwist.Motor = { 1.1f, 2.2f, 3.3f };
		swingTwist.TwistMotor = { 4.4f, 5.5f, 6.6f };
		swingTwist.TargetRotation = glm::angleAxis(0.5f, glm::vec3(0.0f, 0.0f, 1.0f));
		swingTwist.TargetAngularVelocity = { 0.1f, 0.2f, 0.3f };
		s.Exotic.AddComponent<Constraint3DComponent>(swingTwist);

		s.Crate2D = scene.CreateEntity("Crate2D");
		TransformComponent& crateTransform = s.Crate2D.GetComponent<TransformComponent>();
		crateTransform.Position = { 4.5f, -2.25f, 0.75f };
		crateTransform.Rotation = 0.35f;
		crateTransform.Size = { 1.5f, 2.5f };
		RigidBody2DComponent crateBody;
		crateBody.Type = BodyType2D::Kinematic;
		crateBody.FixedRotation = !crateBody.FixedRotation;
		crateBody.Interpolate = !crateBody.Interpolate;
		s.Crate2D.AddComponent<RigidBody2DComponent>(crateBody);
		BoxCollider2DComponent crateBox;
		crateBox.Offset = { 0.1f, 0.2f };
		crateBox.HalfExtents = { 0.45f, 0.35f };
		crateBox.Density = 1.7f;
		crateBox.Friction = 0.61f;
		crateBox.Restitution = 0.27f;
		s.Crate2D.AddComponent<BoxCollider2DComponent>(crateBox);
		CircleCollider2DComponent crateCircle;
		crateCircle.Offset = { -0.1f, 0.3f };
		crateCircle.Radius = 0.43f;
		crateCircle.Density = 1.9f;
		crateCircle.Friction = 0.57f;
		crateCircle.Restitution = 0.23f;
		s.Crate2D.AddComponent<CircleCollider2DComponent>(crateCircle);
		CircleRendererComponent crateRing;
		crateRing.Color = { 0.9f, 0.8f, 0.7f, 0.6f };
		crateRing.Thickness = 0.55f;
		crateRing.Fade = 0.011f;
		s.Crate2D.AddComponent<CircleRendererComponent>(crateRing);

		s.Capsule = scene.CreateEntity("Capsule");
		s.Capsule.AddComponent<Transform3DComponent>(Transform3DComponent({ -2.0f, 8.0f, 0.0f }));
		RigidBody3DComponent capsuleBody(BodyType3D::Dynamic);
		capsuleBody.IsSensor = true;
		s.Capsule.AddComponent<RigidBody3DComponent>(capsuleBody);
		CapsuleCollider3DComponent capsule;
		capsule.Radius = 0.29f;
		capsule.HalfHeight = 0.61f;
		capsule.Friction = 0.43f;
		capsule.Restitution = 0.19f;
		s.Capsule.AddComponent<CapsuleCollider3DComponent>(capsule);

		s.Walker = scene.CreateEntity("Walker");
		s.Walker.AddComponent<Transform3DComponent>(Transform3DComponent({ -4.0f, 1.0f, 0.0f }));
		CharacterController3DComponent walker;
		walker.Radius = 0.35f;
		walker.Height = 1.7f;
		walker.StepHeight = 0.4f;
		walker.MaxSlopeAngle = 50.0f;
		walker.CollideWithCharacters = !walker.CollideWithCharacters;
		s.Walker.AddComponent<CharacterController3DComponent>(walker);

		s.Rig = scene.CreateEntity("Rig");
		TransformComponent& rigTransform = s.Rig.GetComponent<TransformComponent>();
		rigTransform.Position = { 1.0f, 2.0f, 3.0f };
		rigTransform.Rotation = 0.25f;
		rigTransform.Size = { 2.0f, 3.0f };

		s.Lamp = scene.CreateEntity("Lamp");
		Transform3DComponent lampTransform({ 0.0f, 9.0f, 2.0f }, { 1.5f, 2.5f, 3.5f });
		lampTransform.Rotation = glm::angleAxis(0.7f, glm::normalize(glm::vec3(1.0f, 2.0f, 3.0f)));
		s.Lamp.AddComponent<Transform3DComponent>(lampTransform);
		PointLightComponent point;
		point.Color = { 1.0f, 0.8f, 0.6f };
		point.Intensity = 3.3f;
		point.Range = 14.0f;
		point.CastShadows = !point.CastShadows;
		point.ShadowStrength = 0.63f;
		point.ShadowCasterGroups = 0x0Fu;
		point.VolumetricIntensity = 0.45f;
		point.FalloffMode = LightFalloffMode::GroundPlane;
		point.CoreRadius = 0.21f;
		point.SourceRadius = 0.37f;
		s.Lamp.AddComponent<PointLightComponent>(point);
		s.Lamp.SetParent(s.Rig, false);

		s.Bulb = scene.CreateEntity("Bulb");
		SpotLightComponent spot;
		spot.Color = { 0.6f, 0.7f, 1.0f };
		spot.Intensity = 4.4f;
		spot.Range = 9.0f;
		spot.InnerConeAngle = 0.21f;
		spot.OuterConeAngle = 0.57f;
		spot.Direction = { 0.0f, -1.0f, 0.5f };
		spot.Enabled = !spot.Enabled;
		spot.CastShadows = !spot.CastShadows;
		spot.ShadowStrength = 0.77f;
		spot.ShadowCasterGroups = 0xF0u;
		spot.VolumetricIntensity = 0.35f;
		spot.SourceRadius = 0.29f;
		s.Bulb.AddComponent<SpotLightComponent>(spot);
		s.Bulb.SetParent(s.Lamp, false);
		s.Bulb.SetActive(false);

		s.Hand = scene.CreateEntity("Hand");
		s.Hand.AddComponent<Transform3DComponent>(Transform3DComponent({ 0.0f, 1.0f, 0.0f }));
		AnimatorComponent animator("Wave");
		animator.PlayOnStart = !animator.PlayOnStart;
		animator.Speed = 1.75f;
		animator.Enabled = !animator.Enabled;
		animator.RootMotion = RootMotionMode::Full;
		animator.ApplyRootMotion = !animator.ApplyRootMotion;
		animator.CullingMode = AnimatorCullingMode::ReduceWhenCulled;
		s.Hand.AddComponent<AnimatorComponent>(animator);
		RagdollComponent ragdoll;
		ragdoll.Blend = 0.55f;
		ragdoll.Strength = 0.65f;
		ragdoll.DriveFrequency = 7.5f;
		ragdoll.DriveToAnimation = !ragdoll.DriveToAnimation;
		ragdoll.TotalMass = 71.5f;
		ragdoll.CollideWithinRagdoll = !ragdoll.CollideWithinRagdoll;
		ragdoll.Recipe = "humanoid.json";
		s.Hand.AddComponent<RagdollComponent>(ragdoll);
		s.Hand.SetParent(s.Rig, "Hand_R", false);

		s.Sun = scene.CreateEntity("Sun");
		DirectionalLightComponent sun;
		sun.Direction = { -0.3f, -1.0f, -0.2f };
		sun.Color = { 1.0f, 0.95f, 0.85f };
		sun.Intensity = 2.2f;
		DE_SUPPRESS_DEPRECATED_BEGIN
		sun.Ambient = 0.15f;
		DE_SUPPRESS_DEPRECATED_END
		sun.CastShadows = !sun.CastShadows;
		sun.ShadowStrength = 0.83f;
		sun.ShadowCasterGroups = 0xFFFFFFF0u;
		sun.VolumetricIntensity = 0.55f;
		sun.ShadowCascadeUpdateInterval = 3;
		sun.SourceAngle = 3.5f;
		s.Sun.AddComponent<DirectionalLightComponent>(sun);
		AmbientLightComponent ambient;
		ambient.Color = { 0.4f, 0.5f, 0.6f };
		ambient.Intensity = 0.45f;
		s.Sun.AddComponent<AmbientLightComponent>(ambient);

		s.Environment = scene.CreateEntity("Environment");
		CameraComponent camera;
		camera.Type = CameraComponent::ProjectionType::Perspective;
		camera.OrthographicSize = 7.5f;
		camera.OrthoNear = -2.5f;
		camera.OrthoFar = 55.0f;
		camera.FOV = 62.0f;
		camera.PerspNear = 0.25f;
		camera.PerspFar = 250.0f;
		camera.Primary = !camera.Primary;
		s.Environment.AddComponent<CameraComponent>(camera);

		PostProcessComponent post;
		post.Settings.Enabled = true;
		post.Settings.Tone.Operator = ToneMapOperator::Neutral;
		post.Settings.Tone.Exposure = 0.55f;
		post.Settings.Tone.Knee = 0.65f;
		post.Settings.Tone.WhitePoint = 5.5f;
		post.Settings.Bloom.Enabled = true;
		post.Settings.Bloom.Intensity = 0.35f;
		post.Settings.Bloom.Threshold = 1.15f;
		post.Settings.Bloom.Knee = 0.45f;
		post.Settings.Bloom.Radius = 0.85f;
		post.Settings.AmbientOcclusion.Enabled = true;
		post.Settings.AmbientOcclusion.Radius = 0.75f;
		post.Settings.AmbientOcclusion.Intensity = 1.25f;
		post.Settings.AmbientOcclusion.Power = 2.25f;
		post.Settings.AmbientOcclusion.Bias = 0.035f;
		post.Settings.AmbientOcclusion.HalfResolution = !post.Settings.AmbientOcclusion.HalfResolution;
		post.Settings.AntiAliasing.Mode = AntiAliasingMode::MSAA;
		post.Settings.AntiAliasing.Fxaa = FxaaQuality::High;
		post.Settings.AntiAliasing.MsaaSamples = 8u;
		post.Settings.Dither.Enabled = true;
		post.Settings.Dither.Strength = 1.5f;
		s.Environment.AddComponent<PostProcessComponent>(post);

		FogComponent fog;
		fog.Settings.Mode = FogMode::ExponentialSquared;
		fog.Settings.Color = { 0.55f, 0.65f, 0.75f };
		fog.Settings.Start = 3.5f;
		fog.Settings.End = 77.0f;
		fog.Settings.Density = 0.035f;
		fog.Settings.MaxOpacity = 0.85f;
		fog.UseClearColor = !fog.UseClearColor;
		fog.Enabled = !fog.Enabled;
		VolumetricFog volumetric;
		volumetric.Density = 0.031f;
		volumetric.BaseHeight = 1.5f;
		volumetric.HeightFalloff = 0.21f;
		volumetric.Albedo = { 0.91f, 0.82f, 0.73f };
		volumetric.Anisotropy = 0.35f;
		volumetric.AmbientIntensity = 0.45f;
		volumetric.LightIntensity = 1.35f;
		volumetric.ScatterTint = { 0.95f, 0.85f, 0.75f };
		volumetric.OutsideShadowLight = 0.65f;
		volumetric.NearDistance = 0.55f;
		volumetric.MaxDistance = 97.0f;
		volumetric.Temporal = !volumetric.Temporal;
		volumetric.LocalLightIntensity = 0.75f;
		volumetric.MaxInScatter = 7.5f;
		volumetric.ShadowSoftness = 0.25f;
		fog.Volumetric = volumetric;
		s.Environment.AddComponent<FogComponent>(fog);

		DayNightCycleComponent cycle;
		cycle.TimeOfDay = 0.37f;
		cycle.DayLength = 123.0f;
		cycle.PathYaw = 0.41f;
		cycle.PathTilt = 0.52f;
		cycle.SunColor = { 1.0f, 0.9f, 0.8f };
		cycle.SunIntensity = 3.3f;
		cycle.SunCastShadows = !cycle.SunCastShadows;
		cycle.SunShadowStrength = 0.71f;
		cycle.SunVolumetricIntensity = 0.61f;
		cycle.SunSourceAngle = 4.25f;
		cycle.MoonSourceAngle = 2.75f;
		cycle.MoonColor = { 0.7f, 0.8f, 1.0f };
		cycle.MoonIntensity = 0.33f;
		cycle.MoonVolumetricIntensity = 0.43f;
		cycle.MoonCastShadows = !cycle.MoonCastShadows;
		cycle.MoonShadowStrength = 0.53f;
		cycle.MoonPhase = 0.63f;
		cycle.MoonDiscRadius = 0.027f;
		cycle.MoonDiscIntensity = 2.7f;
		cycle.StarIntensity = 0.37f;
		cycle.StarDensity = 0.47f;
		cycle.NightAmbientColor = { 0.1f, 0.15f, 0.3f };
		cycle.NightAmbientIntensity = 0.57f;
		cycle.Enabled = !cycle.Enabled;
		s.Environment.AddComponent<DayNightCycleComponent>(cycle);

		FogVolumeComponent volume;
		volume.Settings.Shape = FogVolumeShape::Sphere;
		volume.Settings.Mode = FogVolumeMode::Raymarch;
		volume.Settings.HalfExtents = { 2.5f, 3.5f, 4.5f };
		volume.Settings.Density = 0.27f;
		volume.Settings.Albedo = { 0.81f, 0.72f, 0.63f };
		volume.Settings.Anisotropy = 0.29f;
		volume.Settings.ScatterTint = { 0.85f, 0.75f, 0.65f };
		volume.Settings.OutsideShadowLight = 0.59f;
		volume.Settings.AmbientIntensity = 0.39f;
		volume.Settings.LightIntensity = 1.49f;
		volume.Settings.LocalLightIntensity = 0.69f;
		volume.Settings.EdgeFade = 0.31f;
		volume.Settings.HeightFadeStart = 0.11f;
		volume.Settings.HeightFadeEnd = 0.91f;
		volume.Settings.HeightBandBottom = -1.5f;
		volume.Settings.HeightBandTop = 2.5f;
		volume.Settings.HeightBandMultiplier = 1.7f;
		volume.Settings.HeightBandSoftness = 0.33f;
		volume.Settings.NearFadeStart = 0.13f;
		volume.Settings.NearFadeEnd = 0.93f;
		volume.Settings.NearFadeKeep = 0.17f;
		volume.Settings.FarFadeStart = 0.19f;
		volume.Settings.FarFadeEnd = 0.97f;
		volume.Settings.FarFadeKeep = 0.23f;
		volume.Settings.MaxInScatter = 6.5f;
		volume.Settings.RaymarchSteps = 37u;
		volume.Settings.NoiseScale = 0.45f;
		volume.Settings.NoiseVelocity = { 0.1f, -0.2f, 0.3f };
		volume.Settings.NoiseMin = 0.12f;
		volume.Settings.NoiseMax = 0.87f;
		volume.Settings.ShadowSoftness = 0.15f;
		volume.Enabled = !volume.Enabled;
		s.Environment.AddComponent<FogVolumeComponent>(volume);

		GIVolumeComponent giVolume;
		giVolume.Size = { 9.5f, 3.5f, 6.5f };
		giVolume.Spacing = { 1.5f, 0.75f, 2.0f };
		giVolume.Data = props.GIVolume;
		giVolume.Intensity = 1.75f;
		giVolume.NormalBias = 0.35f;
		giVolume.ViewBias = 0.15f;
		giVolume.Priority = 7;
		giVolume.PathTolerance = 12.5f;
		giVolume.Enabled = !giVolume.Enabled;
		giVolume.Bake.RaysPerProbe = 512u;
		giVolume.Bake.Bounces = 5u;
		giVolume.Bake.SunAngles = 11u;
		giVolume.Bake.Seed = 1234u;
		giVolume.Bake.IncludeEmissive = !giVolume.Bake.IncludeEmissive;
		giVolume.Bake.SunDirections = { glm::vec3(0.0f, -1.0f, 0.0f), glm::vec3(0.6f, -0.8f, 0.0f) };
		s.Environment.AddComponent<GIVolumeComponent>(giVolume);

		AudioListenerComponent listener;
		listener.Primary = !listener.Primary;
		s.Environment.AddComponent<AudioListenerComponent>(listener);

		ParticleEventComponent events;
		events.Bind("hit", s.Anchor.GetUUID(), 12u);
		events.Bindings.push_back({ "spark", s.Pendulum.GetUUID(), 3u, true });
		s.Environment.AddComponent<ParticleEventComponent>(events);

		SpriteRendererComponent poster;
		poster.Color = { 0.9f, 0.85f, 0.7f, 1.0f };
		poster.Texture = props.Picture;
		s.Environment.AddComponent<SpriteRendererComponent>(poster);
		TransformComponent& posterTransform = s.Environment.GetComponent<TransformComponent>();
		posterTransform.Position = { -4.5f, 5.5f, 0.0f };
		posterTransform.Size = { 3.0f, 3.0f };

		SkyboxComponent sky;
		sky.Environment = props.Sky;
		sky.Intensity = 0.9f;
		sky.Rotation = 35.0f;
		sky.LightingIntensity = 0.7f;
		sky.FollowSun = !sky.FollowSun;
		sky.TintSun = !sky.TintSun;
		s.Environment.AddComponent<SkyboxComponent>(sky);

		s.Duck = scene.CreateEntity("Duck");
		s.Duck.AddComponent<Transform3DComponent>(Transform3DComponent({ -3.5f, 1.0f, 0.0f }, glm::vec3(0.01f)));
		const SubMesh& duckPart = props.Duck->GetSubMeshes()[0];
		s.Duck.AddComponent<MeshRendererComponent>(MeshRendererComponent(duckPart.Mesh, duckPart.BaseColor));
		s.Duck.AddComponent<RigidBody3DComponent>(RigidBody3DComponent(BodyType3D::Static));
		MeshCollider3DComponent duckCollider(duckPart.Mesh);
		duckCollider.Convex = true;
		duckCollider.Friction = 0.33f;
		duckCollider.Restitution = 0.21f;
		s.Duck.AddComponent<MeshCollider3DComponent>(duckCollider);

		s.Fox = scene.CreateEntity("Fox");
		s.Fox.AddComponent<Transform3DComponent>(Transform3DComponent({ 5.5f, 0.0f, 0.0f }, glm::vec3(0.03f)));
		SkinnedMeshRendererComponent foxMesh(props.Fox, { 1.0f, 0.9f, 0.8f, 1.0f });
		foxMesh.Shadows = ShadowCasting::Off;
		foxMesh.ShadowGroups = 5u;
		foxMesh.CullDistance = 150.0f;
		s.Fox.AddComponent<SkinnedMeshRendererComponent>(foxMesh);

		s.Label = scene.CreateEntity("Label");
		TransformComponent& labelTransform = s.Label.GetComponent<TransformComponent>();
		labelTransform.Position = { 1.5f, 8.5f, 0.0f };
		TextComponent label;
		label.Text = "Scene resources";
		label.Font = props.Typeface;
		label.Color = { 1.0f, 0.9f, 0.4f, 1.0f };
		label.Size = 0.9f;
		label.Centered = true;
		s.Label.AddComponent<TextComponent>(label);

		s.Fountain = scene.CreateEntity("Fountain");
		s.Fountain.AddComponent<Transform3DComponent>(Transform3DComponent({ 1.5f, 0.0f, 2.0f }));
		ParticleEmitterComponent emitter;
		emitter.Effect = props.Effect;
		emitter.RateScale = 1.5f;
		emitter.WorldSpace = !emitter.WorldSpace;
		s.Fountain.AddComponent<ParticleEmitterComponent>(emitter);

		s.Speaker = scene.CreateEntity("Speaker");
		s.Speaker.AddComponent<Transform3DComponent>(Transform3DComponent({ 0.0f, 3.0f, 6.0f }));
		AudioSourceComponent speaker;
		speaker.Clip = props.Clip;
		speaker.Volume = 0.6f;
		speaker.Pitch = 1.2f;
		speaker.Looping = true;
		SoundAttenuation attenuation;
		attenuation.Model = AudioAttenuationModel::Linear;
		attenuation.MinDistance = 2.0f;
		attenuation.MaxDistance = 40.0f;
		attenuation.Rolloff = 1.5f;
		attenuation.MinGain = 0.1f;
		attenuation.MaxGain = 0.9f;
		speaker.Attenuation = attenuation;
		speaker.Bus = props.Bus;
		s.Speaker.AddComponent<AudioSourceComponent>(speaker);
		return s;
	}

	size_t CountEntities(Scene& scene)
	{
		size_t count = 0;
		scene.ForEachEntity([&](Entity) { count++; });
		return count;
	}

	std::string ReadText(const std::filesystem::path& path)
	{
		std::ifstream file(path, std::ios::binary);
		std::ostringstream text;
		text << file.rdbuf();
		return text.str();
	}

	template<typename T, typename Same>
	bool ComponentsMatch(Entity a, Entity b, Same same)
	{
		if (!a.IsValid() || !b.IsValid() || !a.HasComponent<T>() || !b.HasComponent<T>())
			return false;
		return same(a.GetComponent<T>(), b.GetComponent<T>());
	}

	bool SameTone(const ToneMapSettings& a, const ToneMapSettings& b)
	{
		return a.Operator == b.Operator && a.Exposure == b.Exposure && a.Knee == b.Knee && a.WhitePoint == b.WhitePoint;
	}

	bool SameBloom(const BloomSettings& a, const BloomSettings& b)
	{
		return a.Enabled == b.Enabled && a.Intensity == b.Intensity && a.Threshold == b.Threshold && a.Knee == b.Knee && a.Radius == b.Radius;
	}

	bool SameOcclusion(const AmbientOcclusionSettings& a, const AmbientOcclusionSettings& b)
	{
		return a.Enabled == b.Enabled && a.Radius == b.Radius && a.Intensity == b.Intensity && a.Power == b.Power && a.Bias == b.Bias && a.HalfResolution == b.HalfResolution;
	}

	bool SameAntiAliasing(const AntiAliasingSettings& a, const AntiAliasingSettings& b)
	{
		return a.Mode == b.Mode && a.Fxaa == b.Fxaa && a.MsaaSamples == b.MsaaSamples;
	}

	bool SameDither(const DitherSettings& a, const DitherSettings& b)
	{
		return a.Enabled == b.Enabled && a.Strength == b.Strength;
	}

	bool SameMotor(const MotorParams3D& a, const MotorParams3D& b)
	{
		return a.Stiffness == b.Stiffness && a.Damping == b.Damping && a.MaxTorque == b.MaxTorque;
	}

	bool SameVolumetric(const VolumetricFog& a, const VolumetricFog& b)
	{
		return a.Density == b.Density && a.BaseHeight == b.BaseHeight && a.HeightFalloff == b.HeightFalloff && a.Albedo == b.Albedo
			&& a.Anisotropy == b.Anisotropy && a.AmbientIntensity == b.AmbientIntensity && a.LightIntensity == b.LightIntensity
			&& a.ScatterTint == b.ScatterTint && a.OutsideShadowLight == b.OutsideShadowLight && a.NearDistance == b.NearDistance
			&& a.MaxDistance == b.MaxDistance && a.Temporal == b.Temporal && a.LocalLightIntensity == b.LocalLightIntensity
			&& a.MaxInScatter == b.MaxInScatter && a.ShadowSoftness == b.ShadowSoftness;
	}

	bool SameFogVolume(const FogVolume& a, const FogVolume& b)
	{
		return a.Shape == b.Shape && a.Mode == b.Mode && a.HalfExtents == b.HalfExtents && a.Density == b.Density && a.Albedo == b.Albedo
			&& a.Anisotropy == b.Anisotropy && a.ScatterTint == b.ScatterTint && a.OutsideShadowLight == b.OutsideShadowLight
			&& a.AmbientIntensity == b.AmbientIntensity && a.LightIntensity == b.LightIntensity && a.LocalLightIntensity == b.LocalLightIntensity
			&& a.EdgeFade == b.EdgeFade && a.HeightFadeStart == b.HeightFadeStart && a.HeightFadeEnd == b.HeightFadeEnd
			&& a.HeightBandBottom == b.HeightBandBottom && a.HeightBandTop == b.HeightBandTop && a.HeightBandMultiplier == b.HeightBandMultiplier
			&& a.HeightBandSoftness == b.HeightBandSoftness && a.NearFadeStart == b.NearFadeStart && a.NearFadeEnd == b.NearFadeEnd
			&& a.NearFadeKeep == b.NearFadeKeep && a.FarFadeStart == b.FarFadeStart && a.FarFadeEnd == b.FarFadeEnd && a.FarFadeKeep == b.FarFadeKeep
			&& a.MaxInScatter == b.MaxInScatter && a.RaymarchSteps == b.RaymarchSteps && a.NoiseScale == b.NoiseScale
			&& a.NoiseVelocity == b.NoiseVelocity && a.NoiseMin == b.NoiseMin && a.NoiseMax == b.NoiseMax && a.ShadowSoftness == b.ShadowSoftness;
	}

	bool SameAttenuation(const SoundAttenuation& a, const SoundAttenuation& b)
	{
		return a.Model == b.Model && a.MinDistance == b.MinDistance && a.MaxDistance == b.MaxDistance && a.Rolloff == b.Rolloff
			&& a.MinGain == b.MinGain && a.MaxGain == b.MaxGain;
	}

	bool SameSurface(const SurfaceOverride& a, const SurfaceOverride& b)
	{
		return a.EmissiveColor == b.EmissiveColor && a.EmissiveStrength == b.EmissiveStrength && a.Roughness == b.Roughness
			&& a.Specular == b.Specular && a.Metallic == b.Metallic;
	}

	void DrawTree(Entity entity, int depth)
	{
		ImGui::Indent(static_cast<float>(depth) * 12.0f);
		const std::string joint = entity.GetParentJoint();
		ImGui::Text("%s%s%s%s", entity.GetName().c_str(), joint.empty() ? "" : " @", joint.c_str(), entity.IsActive() ? "" : " (inactive)");
		ImGui::Unindent(static_cast<float>(depth) * 12.0f);
		for (Entity child : entity.GetChildren())
			DrawTree(child, depth + 1);
	}
}

namespace Dingo
{

	void SceneFilesTest::Initialize()
	{
		m_Checks.clear();
		AssetManager& assets = Application::Get().GetAssetManager();
		AudioEngine& audio = Application::Get().GetAudioEngine();

		m_BoxMesh = Mesh::CreateBox();
		m_SphereMesh = Mesh::CreateSphere(0.6f, 12, 14);
		m_Skin = Application::Get().GetRenderer3D().CreatePbrMaterial(PbrMaterialParams()
			.SetMaterial(MaterialParams().SetDebugName("SceneFilesTest skin"))
			.SetBaseColor({ 0.9f, 0.7f, 0.5f, 1.0f })
			.SetRoughness(0.4f));
		m_Sky = Environment::CreateProcedural(ProceduralEnvironmentParams().SetFaceSize(64).SetDebugName("SceneFilesTest sky"));
		m_Effect = ParticleEffect::Create(ParticleEffectParams()
			.SetDebugName("SceneFilesTest sparks")
			.SetShape(ParticleShape::Cone, { 20.0f, 0.05f, 0.0f })
			.SetRate(60.0f)
			.SetLifetime(1.0f, 1.6f)
			.SetSpeed(2.0f, 3.0f)
			.SetGravity({ 0.0f, -4.0f, 0.0f })
			.SetStartSize(0.05f, 0.09f)
			.SetEndSize(0.2f)
			.SetColors({ { 0.0f, { 4.0f, 2.0f, 0.6f, 1.0f } }, { 1.0f, { 0.5f, 0.1f, 0.0f, 0.0f } } }));
		m_Bus = audio.FindBus("SceneFilesTest sfx");
		if (m_Bus == k_InvalidBus)
			m_Bus = audio.CreateBus("SceneFilesTest sfx");

		Props props;
		props.Box = m_BoxMesh;
		props.Sphere = m_SphereMesh;
		props.Picture = assets.GetTexture(assets.Load("textures/container.jpg"));
		props.Typeface = assets.GetFont(assets.Load("fonts/Inter-Regular.ttf"));
		props.Duck = assets.GetModel(assets.Load("models/Duck/Duck.gltf"));
		props.Fox = assets.GetModel(assets.Load("models/Fox/Fox.gltf"));
		props.Clip = assets.GetAudioClip(assets.Load("audio/beep.wav"));
		props.Sky = m_Sky;
		m_GIVolume = IrradianceVolume::Create(TinyVolumeData());
		props.GIVolume = m_GIVolume;
		props.Effect = m_Effect;
		props.Bus = m_Bus;
		const bool assetsLoaded = props.Picture && props.Typeface && props.Duck && props.Duck->GetSubMeshCount() > 0 && props.Fox && props.Clip && m_Skin && m_Sky && m_GIVolume && m_Effect && m_Bus != k_InvalidBus;
		Check(assetsLoaded, "setup: the texture, font, models, clip, material, sky, effect and bus exist");
		if (!assetsLoaded)
			return;
		props.Skin = m_Skin;

		m_Resources = new SceneResources(&assets, &audio);
		Check(m_Resources->Add("skin", props.Skin) && m_Resources->Add("sky", m_Sky) && m_Resources->Add("gi", m_GIVolume) && m_Resources->Add("sparks", m_Effect),
			"resources: a material, a sky, an irradiance volume and a particle effect register by name");

		const std::filesystem::path directory = TestTempDirectory("scene-files");
		const std::filesystem::path file = directory / FileSystem::PathFromUtf8("scene.json");
		const std::filesystem::path resaved = directory / FileSystem::PathFromUtf8("resaved.json");
		m_FilePath = FileSystem::PathToUtf8(file);

		static const bool s_GameRegistered = SceneSerializer::RegisterComponent<Cargo>("Cargo",
			[](const Cargo& cargo, SaveData& out)
			{
				out["Count"] = cargo.Count;
				out["Weight"] = SaveData(static_cast<double>(cargo.Weight));
				out["Target"] = SceneSerializer::UuidToSaveData(cargo.Target);
			},
			[](Cargo& cargo, const SaveData& in, const SceneReadContext& context)
			{
				cargo.Count = in.Get("Count", 0);
				cargo.Weight = static_cast<float>(in.Get("Weight", 1.0));
				cargo.Target = context.MapEntity(SceneSerializer::UuidFromSaveData(in.Find("Target")));
			}) && SceneSerializer::RegisterScript<Greeter>("Greeter");
		Check(s_GameRegistered, "game: a component and a script register by name");
		Check(!SceneSerializer::RegisterComponent<Cargo>("Cargo2", [](const Cargo&, SaveData&) {}, [](Cargo&, const SaveData&, const SceneReadContext&) {})
				&& !SceneSerializer::RegisterScript<Greeter>("Greeter2") && !SceneSerializer::RegisterScript<Greeter>("Greeter"),
			"game: a second registration of the same type or name is refused");

		Scene source("Scene Files Source");
		Source a = BuildSource(source, props);
		a.Pendulum.AddComponent<Cargo>(Cargo{ 7, 2.5f, a.Anchor.GetUUID() });
		a.Anchor.AddScript<Greeter>();
		Greeter::Reset();
		const size_t sourceCount = CountEntities(source);

		Check(SceneSerializer::Save(source, file, *m_Resources) && std::filesystem::exists(file), "save: the scene file is written");

		m_Scene = new Scene("Scene Files Test");
		std::string error;
		const bool loaded = SceneSerializer::Load(*m_Scene, file, *m_Resources, &error);
		Check(loaded && error.empty(), "load: the file reads back into a second scene");
		Scene& b = *m_Scene;

		Check(CountEntities(b) == sourceCount, "load: the entity count matches");
		Check(b.GetClearColor() == source.GetClearColor() && b.GetGravity2D() == source.GetGravity2D() && b.GetGravity3D() == source.GetGravity3D(),
			"load: clear colour and both gravities round-trip");
		Check(!b.IsRunning(), "load: the loaded scene is stopped");

		const std::vector<Entity> sourceEntities = { a.Anchor, a.Pendulum, a.Exotic, a.Crate2D, a.Capsule, a.Walker, a.Rig, a.Lamp, a.Bulb, a.Hand, a.Sun, a.Environment, a.Duck, a.Fox, a.Label, a.Fountain, a.Speaker };
		bool identity = true, hierarchy = true, active = true;
		for (const Entity entity : sourceEntities)
		{
			Entity twin = b.GetEntityByUUID(entity.GetUUID());
			if (!twin.IsValid() || twin.GetName() != entity.GetName())
			{
				identity = false;
				continue;
			}
			const Entity parentA = entity.GetParent();
			const Entity parentB = twin.GetParent();
			hierarchy = hierarchy && parentA.IsValid() == parentB.IsValid() && (!parentA.IsValid() || parentA.GetUUID() == parentB.GetUUID())
				&& entity.GetParentJoint() == twin.GetParentJoint();
			active = active && entity.IsActive() == twin.IsActive();
		}
		Check(identity, "entities: every UUID and name round-trips");
		Check(hierarchy, "entities: parents and joints round-trip");
		Check(active, "entities: active flags round-trip");

		Entity rigB = b.GetEntityByUUID(a.Rig.GetUUID());
		const std::vector<Entity> rigChildren = rigB.GetChildren();
		Check(rigChildren.size() == 2 && rigChildren[0].GetName() == "Lamp" && rigChildren[1].GetName() == "Hand", "entities: child order is kept");
		Entity bulbB = b.GetEntityByUUID(a.Bulb.GetUUID());
		Check(bulbB.IsValid() && !bulbB.IsActive() && bulbB.GetParent().GetName() == "Lamp", "entities: a three-deep inactive child keeps its place");

		auto twinOf = [&](Entity entity) { return b.GetEntityByUUID(entity.GetUUID()); };

		Check(ComponentsMatch<TransformComponent>(a.Rig, twinOf(a.Rig), [](const TransformComponent& x, const TransformComponent& y)
		{ return x.Position == y.Position && x.Rotation == y.Rotation && x.Size == y.Size; }), "fields: Transform");
		Check(ComponentsMatch<TransformComponent>(a.Crate2D, twinOf(a.Crate2D), [](const TransformComponent& x, const TransformComponent& y)
		{ return x.Position == y.Position && x.Rotation == y.Rotation && x.Size == y.Size; }), "fields: Transform on a 2D entity");
		Check(twinOf(a.Walker).GetComponent<TransformComponent>().Position == glm::vec3(0.0f) && twinOf(a.Walker).GetComponent<TransformComponent>().Size == glm::vec2(1.0f),
			"fields: a default Transform stays default");
		Check(ComponentsMatch<Transform3DComponent>(a.Lamp, twinOf(a.Lamp), [](const Transform3DComponent& x, const Transform3DComponent& y)
		{ return x.Position == y.Position && x.Rotation == y.Rotation && x.Scale == y.Scale; }), "fields: Transform3D with a rotation");
		Check(ComponentsMatch<CircleRendererComponent>(a.Crate2D, twinOf(a.Crate2D), [](const CircleRendererComponent& x, const CircleRendererComponent& y)
		{ return x.Color == y.Color && x.Thickness == y.Thickness && x.Fade == y.Fade; }), "fields: CircleRenderer");
		Check(ComponentsMatch<CameraComponent>(a.Environment, twinOf(a.Environment), [](const CameraComponent& x, const CameraComponent& y)
		{ return x.Type == y.Type && x.OrthographicSize == y.OrthographicSize && x.OrthoNear == y.OrthoNear && x.OrthoFar == y.OrthoFar && x.FOV == y.FOV
			&& x.PerspNear == y.PerspNear && x.PerspFar == y.PerspFar && x.Primary == y.Primary; }), "fields: Camera");
		Check(ComponentsMatch<PostProcessComponent>(a.Environment, twinOf(a.Environment), [](const PostProcessComponent& x, const PostProcessComponent& y)
		{ return x.Settings.Enabled == y.Settings.Enabled && SameTone(x.Settings.Tone, y.Settings.Tone) && SameBloom(x.Settings.Bloom, y.Settings.Bloom)
			&& SameOcclusion(x.Settings.AmbientOcclusion, y.Settings.AmbientOcclusion) && SameAntiAliasing(x.Settings.AntiAliasing, y.Settings.AntiAliasing)
			&& SameDither(x.Settings.Dither, y.Settings.Dither); }),
			"fields: PostProcess");
		Check(ComponentsMatch<RigidBody2DComponent>(a.Crate2D, twinOf(a.Crate2D), [](const RigidBody2DComponent& x, const RigidBody2DComponent& y)
		{ return x.Type == y.Type && x.FixedRotation == y.FixedRotation && x.Interpolate == y.Interpolate; }), "fields: RigidBody2D");
		Check(ComponentsMatch<BoxCollider2DComponent>(a.Crate2D, twinOf(a.Crate2D), [](const BoxCollider2DComponent& x, const BoxCollider2DComponent& y)
		{ return x.Offset == y.Offset && x.HalfExtents == y.HalfExtents && x.Density == y.Density && x.Friction == y.Friction && x.Restitution == y.Restitution; }),
			"fields: BoxCollider2D");
		Check(ComponentsMatch<CircleCollider2DComponent>(a.Crate2D, twinOf(a.Crate2D), [](const CircleCollider2DComponent& x, const CircleCollider2DComponent& y)
		{ return x.Offset == y.Offset && x.Radius == y.Radius && x.Density == y.Density && x.Friction == y.Friction && x.Restitution == y.Restitution; }),
			"fields: CircleCollider2D");
		Check(ComponentsMatch<AnimatorComponent>(a.Hand, twinOf(a.Hand), [](const AnimatorComponent& x, const AnimatorComponent& y)
		{ return x.DefaultClip == y.DefaultClip && x.PlayOnStart == y.PlayOnStart && x.Speed == y.Speed && x.Enabled == y.Enabled && x.RootMotion == y.RootMotion
			&& x.ApplyRootMotion == y.ApplyRootMotion && x.CullingMode == y.CullingMode; }), "fields: Animator");
		Check(ComponentsMatch<ParticleEventComponent>(a.Environment, twinOf(a.Environment), [](const ParticleEventComponent& x, const ParticleEventComponent& y)
		{
			if (x.Bindings.size() != y.Bindings.size())
				return false;
			for (size_t i = 0; i < x.Bindings.size(); i++)
			{
				if (x.Bindings[i].Event != y.Bindings[i].Event || x.Bindings[i].Emitter != y.Bindings[i].Emitter || x.Bindings[i].Count != y.Bindings[i].Count
					|| x.Bindings[i].Range != y.Bindings[i].Range)
					return false;
			}
			return x.Bindings.size() == 2;
		}), "fields: ParticleEvent bindings with entity references");
		Check(ComponentsMatch<RigidBody3DComponent>(a.Pendulum, twinOf(a.Pendulum), [](const RigidBody3DComponent& x, const RigidBody3DComponent& y)
		{ return x.Type == y.Type && x.ContinuousCollision == y.ContinuousCollision && x.IsSensor == y.IsSensor && x.QueryLayers == y.QueryLayers
			&& x.Interpolate == y.Interpolate && x.CollisionGroup == y.CollisionGroup && x.CollideWithinGroup == y.CollideWithinGroup; }), "fields: RigidBody3D");
		Check(ComponentsMatch<RigidBody3DComponent>(a.Capsule, twinOf(a.Capsule), [](const RigidBody3DComponent& x, const RigidBody3DComponent& y)
		{ return x.IsSensor && y.IsSensor; }), "fields: RigidBody3D IsSensor");
		Check(ComponentsMatch<Constraint3DComponent>(a.Exotic, twinOf(a.Exotic), [&](const Constraint3DComponent& x, const Constraint3DComponent& y)
		{ return x.Type == y.Type && x.Other == y.Other && y.Other == a.Anchor.GetUUID() && x.AnchorA == y.AnchorA && x.AnchorB == y.AnchorB && x.AxisA == y.AxisA
			&& x.AxisB == y.AxisB && x.NormalAxisA == y.NormalAxisA && x.NormalAxisB == y.NormalAxisB && x.MinLimit == y.MinLimit && x.MaxLimit == y.MaxLimit
			&& x.SwingLimitY == y.SwingLimitY && x.SwingLimitZ == y.SwingLimitZ && x.TwistMin == y.TwistMin && x.TwistMax == y.TwistMax
			&& x.CollideConnected == y.CollideConnected && x.BreakForce == y.BreakForce && x.BreakTorque == y.BreakTorque && x.MotorMode == y.MotorMode
			&& SameMotor(x.Motor, y.Motor) && SameMotor(x.TwistMotor, y.TwistMotor) && x.TargetRotation == y.TargetRotation
			&& x.TargetAngularVelocity == y.TargetAngularVelocity; }), "fields: Constraint3D with every field set");
		Check(ComponentsMatch<RagdollComponent>(a.Hand, twinOf(a.Hand), [](const RagdollComponent& x, const RagdollComponent& y)
		{ return x.Blend == y.Blend && x.Strength == y.Strength && x.DriveFrequency == y.DriveFrequency && x.DriveToAnimation == y.DriveToAnimation
			&& x.TotalMass == y.TotalMass && x.CollideWithinRagdoll == y.CollideWithinRagdoll && x.Recipe == y.Recipe; }), "fields: Ragdoll");
		Check(ComponentsMatch<BoxCollider3DComponent>(a.Pendulum, twinOf(a.Pendulum), [](const BoxCollider3DComponent& x, const BoxCollider3DComponent& y)
		{ return x.HalfExtents == y.HalfExtents && x.Friction == y.Friction && x.Restitution == y.Restitution; }), "fields: BoxCollider3D");
		Check(ComponentsMatch<SphereCollider3DComponent>(a.Exotic, twinOf(a.Exotic), [](const SphereCollider3DComponent& x, const SphereCollider3DComponent& y)
		{ return x.Radius == y.Radius && x.Friction == y.Friction && x.Restitution == y.Restitution; }), "fields: SphereCollider3D");
		Check(ComponentsMatch<CapsuleCollider3DComponent>(a.Capsule, twinOf(a.Capsule), [](const CapsuleCollider3DComponent& x, const CapsuleCollider3DComponent& y)
		{ return x.Radius == y.Radius && x.HalfHeight == y.HalfHeight && x.Friction == y.Friction && x.Restitution == y.Restitution; }), "fields: CapsuleCollider3D");
		Check(ComponentsMatch<CharacterController3DComponent>(a.Walker, twinOf(a.Walker), [](const CharacterController3DComponent& x, const CharacterController3DComponent& y)
		{ return x.Radius == y.Radius && x.Height == y.Height && x.StepHeight == y.StepHeight && x.MaxSlopeAngle == y.MaxSlopeAngle
			&& x.CollideWithCharacters == y.CollideWithCharacters; }), "fields: CharacterController3D");
		Check(ComponentsMatch<DirectionalLightComponent>(a.Sun, twinOf(a.Sun), [](const DirectionalLightComponent& x, const DirectionalLightComponent& y)
		{
			DE_SUPPRESS_DEPRECATED_BEGIN
			const bool sameAmbient = x.Ambient == y.Ambient;
			DE_SUPPRESS_DEPRECATED_END
			return sameAmbient && x.Direction == y.Direction && x.Color == y.Color && x.Intensity == y.Intensity && x.CastShadows == y.CastShadows
				&& x.ShadowStrength == y.ShadowStrength && x.ShadowCasterGroups == y.ShadowCasterGroups && x.VolumetricIntensity == y.VolumetricIntensity
				&& x.ShadowCascadeUpdateInterval == y.ShadowCascadeUpdateInterval && x.SourceAngle == y.SourceAngle;
		}), "fields: DirectionalLight with the deprecated Ambient");
		Check(ComponentsMatch<AmbientLightComponent>(a.Sun, twinOf(a.Sun), [](const AmbientLightComponent& x, const AmbientLightComponent& y)
		{ return x.Color == y.Color && x.Intensity == y.Intensity; }), "fields: AmbientLight");
		Check(ComponentsMatch<PointLightComponent>(a.Lamp, twinOf(a.Lamp), [](const PointLightComponent& x, const PointLightComponent& y)
		{ return x.Color == y.Color && x.Intensity == y.Intensity && x.Range == y.Range && x.Enabled == y.Enabled && x.CastShadows == y.CastShadows
			&& x.ShadowStrength == y.ShadowStrength && x.ShadowCasterGroups == y.ShadowCasterGroups && x.VolumetricIntensity == y.VolumetricIntensity
			&& x.FalloffMode == y.FalloffMode && x.CoreRadius == y.CoreRadius && x.SourceRadius == y.SourceRadius; }), "fields: PointLight");
		Check(ComponentsMatch<SpotLightComponent>(a.Bulb, twinOf(a.Bulb), [](const SpotLightComponent& x, const SpotLightComponent& y)
		{ return x.Color == y.Color && x.Intensity == y.Intensity && x.Range == y.Range && x.InnerConeAngle == y.InnerConeAngle && x.OuterConeAngle == y.OuterConeAngle
			&& x.Direction == y.Direction && x.Enabled == y.Enabled && x.CastShadows == y.CastShadows && x.ShadowStrength == y.ShadowStrength
			&& x.ShadowCasterGroups == y.ShadowCasterGroups && x.VolumetricIntensity == y.VolumetricIntensity && x.SourceRadius == y.SourceRadius; }), "fields: SpotLight");
		Check(ComponentsMatch<FogComponent>(a.Environment, twinOf(a.Environment), [](const FogComponent& x, const FogComponent& y)
		{
			const Fog& p = x.Settings;
			const Fog& q = y.Settings;
			return p.Mode == q.Mode && p.Color == q.Color && p.Start == q.Start && p.End == q.End && p.Density == q.Density && p.MaxOpacity == q.MaxOpacity
				&& x.UseClearColor == y.UseClearColor && x.Enabled == y.Enabled && x.Volumetric.has_value() && y.Volumetric.has_value()
				&& SameVolumetric(*x.Volumetric, *y.Volumetric);
		}), "fields: Fog with volumetric settings");
		Check(ComponentsMatch<DayNightCycleComponent>(a.Environment, twinOf(a.Environment), [](const DayNightCycleComponent& x, const DayNightCycleComponent& y)
		{ return x.TimeOfDay == y.TimeOfDay && x.DayLength == y.DayLength && x.PathYaw == y.PathYaw && x.PathTilt == y.PathTilt && x.SunColor == y.SunColor
			&& x.SunIntensity == y.SunIntensity && x.SunCastShadows == y.SunCastShadows && x.SunShadowStrength == y.SunShadowStrength
			&& x.SunVolumetricIntensity == y.SunVolumetricIntensity && x.SunSourceAngle == y.SunSourceAngle && x.MoonSourceAngle == y.MoonSourceAngle && x.MoonColor == y.MoonColor && x.MoonIntensity == y.MoonIntensity
			&& x.MoonVolumetricIntensity == y.MoonVolumetricIntensity && x.MoonCastShadows == y.MoonCastShadows && x.MoonShadowStrength == y.MoonShadowStrength
			&& x.MoonPhase == y.MoonPhase && x.MoonDiscRadius == y.MoonDiscRadius && x.MoonDiscIntensity == y.MoonDiscIntensity
			&& x.StarIntensity == y.StarIntensity && x.StarDensity == y.StarDensity && x.NightAmbientColor == y.NightAmbientColor
			&& x.NightAmbientIntensity == y.NightAmbientIntensity && x.Enabled == y.Enabled; }), "fields: DayNightCycle");
		Check(ComponentsMatch<FogVolumeComponent>(a.Environment, twinOf(a.Environment), [](const FogVolumeComponent& x, const FogVolumeComponent& y)
		{ return SameFogVolume(x.Settings, y.Settings) && x.Enabled == y.Enabled; }), "fields: FogVolume");
		Check(ComponentsMatch<GIVolumeComponent>(a.Environment, twinOf(a.Environment), [&](const GIVolumeComponent& x, const GIVolumeComponent& y)
		{ return x.Data == m_GIVolume && y.Data == m_GIVolume && x.Size == y.Size && x.Spacing == y.Spacing && x.Intensity == y.Intensity
			&& x.NormalBias == y.NormalBias && x.ViewBias == y.ViewBias && x.Priority == y.Priority && x.PathTolerance == y.PathTolerance
			&& x.Enabled == y.Enabled && x.Bake.RaysPerProbe == y.Bake.RaysPerProbe && x.Bake.Bounces == y.Bake.Bounces
			&& x.Bake.SunAngles == y.Bake.SunAngles && x.Bake.Seed == y.Bake.Seed && x.Bake.IncludeEmissive == y.Bake.IncludeEmissive
			&& y.Bake.SunDirections.size() == 2 && x.Bake.SunDirections == y.Bake.SunDirections; }), "fields: GIVolume, with its irradiance volume reference");
		Check(ComponentsMatch<AudioListenerComponent>(a.Environment, twinOf(a.Environment), [](const AudioListenerComponent& x, const AudioListenerComponent& y)
		{ return x.Primary == y.Primary; }), "fields: AudioListener");

		const std::string text = ReadText(file);
		const Mesh* loadedBox = m_Resources->GetBox(1.0f, 1.0f, 1.0f);
		const SubMesh& duckPart = props.Duck->GetSubMeshes()[0];

		Check(ComponentsMatch<MeshRendererComponent>(a.Anchor, twinOf(a.Anchor), [&](const MeshRendererComponent& x, const MeshRendererComponent& y)
		{ return x.Mesh == m_BoxMesh && y.Mesh == loadedBox && y.Mesh != m_BoxMesh && x.Color == y.Color && !y.Material && !y.Surface && y.Visible; }),
			"references: a primitive box reads back as the SceneResources' own box");
		Check(ComponentsMatch<MeshRendererComponent>(a.Exotic, twinOf(a.Exotic), [&](const MeshRendererComponent& x, const MeshRendererComponent& y)
		{ return y.Mesh == loadedBox && x.Color == y.Color && x.Surface && y.Surface && SameSurface(*x.Surface, *y.Surface); }),
			"references: the box is shared between entities and the surface override round-trips");
		Check(ComponentsMatch<MeshRendererComponent>(a.Pendulum, twinOf(a.Pendulum), [&](const MeshRendererComponent& x, const MeshRendererComponent& y)
		{ return y.Mesh && y.Mesh != m_SphereMesh && y.Mesh->GetPrimitive().Type == MeshPrimitiveKind::Sphere && y.Mesh->GetPrimitive().A == 0.6f
				&& y.Mesh->GetPrimitive().Rings == 12u && y.Mesh->GetPrimitive().Segments == 14u && y.Material == props.Skin && x.Shadows == y.Shadows
				&& x.ShadowGroups == y.ShadowGroups && x.CullDistance == y.CullDistance && x.Color == y.Color; }),
			"references: a sphere keeps its parameters; `res:` material, shadows, groups and cull distance round-trip");
		Check(ComponentsMatch<MeshRendererComponent>(a.Duck, twinOf(a.Duck), [&](const MeshRendererComponent& x, const MeshRendererComponent& y)
		{ return x.Mesh == duckPart.Mesh && y.Mesh == duckPart.Mesh && x.Color == y.Color; }),
			"references: a model submesh reads back as the same mesh through `asset:<path>#0`");
		Check(ComponentsMatch<MeshCollider3DComponent>(a.Duck, twinOf(a.Duck), [&](const MeshCollider3DComponent& x, const MeshCollider3DComponent& y)
		{ return y.Mesh == duckPart.Mesh && x.Convex == y.Convex && x.Friction == y.Friction && x.Restitution == y.Restitution; }),
			"references: MeshCollider3D");
		Check(ComponentsMatch<SkinnedMeshRendererComponent>(a.Fox, twinOf(a.Fox), [&](const SkinnedMeshRendererComponent& x, const SkinnedMeshRendererComponent& y)
		{ return y.Model == props.Fox && !y.Material && x.Color == y.Color && x.Visible == y.Visible && x.Shadows == y.Shadows
				&& x.ShadowGroups == y.ShadowGroups && x.CullDistance == y.CullDistance; }),
			"references: SkinnedMeshRenderer");
		Check(ComponentsMatch<SpriteRendererComponent>(a.Environment, twinOf(a.Environment), [&](const SpriteRendererComponent& x, const SpriteRendererComponent& y)
		{ return y.Texture == props.Picture && x.Color == y.Color; }), "references: SpriteRenderer texture");
		Check(ComponentsMatch<TextComponent>(a.Label, twinOf(a.Label), [&](const TextComponent& x, const TextComponent& y)
		{ return y.Font == props.Typeface && x.Text == y.Text && x.Color == y.Color && x.Size == y.Size && x.Centered == y.Centered; }),
			"references: Text font and fields");
		Check(ComponentsMatch<SkyboxComponent>(a.Environment, twinOf(a.Environment), [&](const SkyboxComponent& x, const SkyboxComponent& y)
		{ return y.Environment == m_Sky && x.Intensity == y.Intensity && x.Rotation == y.Rotation && x.Visible == y.Visible && x.Lighting == y.Lighting
				&& x.LightingIntensity == y.LightingIntensity && x.FollowSun == y.FollowSun && x.TintSun == y.TintSun && x.Enabled == y.Enabled; }),
			"references: Skybox through `res:`");
		Check(ComponentsMatch<ParticleEmitterComponent>(a.Fountain, twinOf(a.Fountain), [&](const ParticleEmitterComponent& x, const ParticleEmitterComponent& y)
		{ return y.Effect == m_Effect && x.Playing == y.Playing && x.RateScale == y.RateScale && x.WorldSpace == y.WorldSpace; }),
			"references: ParticleEmitter effect through `res:`");
		Check(ComponentsMatch<AudioSourceComponent>(a.Speaker, twinOf(a.Speaker), [&](const AudioSourceComponent& x, const AudioSourceComponent& y)
		{ return y.Clip == props.Clip && y.Bus == m_Bus && x.Volume == y.Volume && x.Pitch == y.Pitch && x.Looping == y.Looping && x.Spatialized == y.Spatialized
				&& x.PlayOnStart == y.PlayOnStart && x.Attenuation && y.Attenuation && SameAttenuation(*x.Attenuation, *y.Attenuation); }),
			"references: AudioSource clip, attenuation and bus by name");
		Check(text.find("\"box:1,1,1\"") != std::string::npos && text.find("\"sphere:0.6,12,14\"") != std::string::npos
				&& text.find("\"asset:models/Duck/Duck.gltf#0\"") != std::string::npos && text.find("\"asset:models/Fox/Fox.gltf\"") != std::string::npos
				&& text.find("\"asset:textures/container.jpg\"") != std::string::npos && text.find("\"asset:fonts/Inter-Regular.ttf\"") != std::string::npos
				&& text.find("\"asset:audio/beep.wav\"") != std::string::npos && text.find("\"res:skin\"") != std::string::npos
				&& text.find("\"res:sky\"") != std::string::npos && text.find("\"res:sparks\"") != std::string::npos
				&& text.find("\"SceneFilesTest sfx\"") != std::string::npos,
			"file: references are written as text (box, sphere, asset path and submesh, res name, bus name)");
		Check((text.find("0.1,") != std::string::npos || text.find("0.1]") != std::string::npos) && text.find("0.100000") == std::string::npos, "file: floats are the shortest text, 0.1 not 0.10000000149");
		Check(text.find("\"Hierarchy\"") == std::string::npos && text.find("\"Inactive\"") == std::string::npos, "file: engine-internal components are not written");

		Check(SceneSerializer::Save(b, resaved, *m_Resources) && ReadText(resaved) == text, "save: re-saving the loaded scene is byte-identical");

		{
			Entity pendulumTwin = twinOf(a.Pendulum);
			const bool cargoBack = pendulumTwin.HasComponent<Cargo>() && pendulumTwin.GetComponent<Cargo>().Count == 7
				&& pendulumTwin.GetComponent<Cargo>().Weight == 2.5f && pendulumTwin.GetComponent<Cargo>().Target == a.Anchor.GetUUID();
			Check(cargoBack, "game: a registered component round-trips its value and its entity reference");
			Check(text.find("\"Cargo\"") != std::string::npos && text.find("\"Script\"") != std::string::npos && text.find("\"Greeter\"") != std::string::npos,
				"file: the game component and the script name are written");
			Entity anchorTwin = twinOf(a.Anchor);
			Check(anchorTwin.HasScript<Greeter>() && Greeter::Created == 1 && Greeter::SawStopped && Greeter::SawBody, "game: the script attaches once at load, to a stopped scene, after the entity's components");
			Check(Greeter::Started == 0, "game: the script has not started before OnStart");
		}

		{
			const std::filesystem::path hashDirectory = directory / FileSystem::PathFromUtf8("Hash#Dir");
			const std::filesystem::path hashModel = hashDirectory / FileSystem::PathFromUtf8("Duck.glb");
			std::error_code copyError;
			std::filesystem::create_directories(hashDirectory, copyError);
			std::filesystem::copy_file(FileSystem::PathFromUtf8("assets/models/Duck/DuckEmbedded.glb"), hashModel, std::filesystem::copy_options::overwrite_existing, copyError);
			const Model* hashed = copyError ? nullptr : assets.GetModel(assets.Load(hashModel));

			bool hashRoundTrip = false;
			if (hashed && hashed->GetSubMeshCount() > 0)
			{
				const SubMesh& part = hashed->GetSubMeshes()[0];
				Scene hashScene("Hash Path");
				Entity hashEntity = hashScene.CreateEntity("Hashed");
				hashEntity.AddComponent<MeshRendererComponent>(MeshRendererComponent(part.Mesh, part.BaseColor));
				const SaveData hashTree = SceneSerializer::ToSaveData(hashScene, *m_Resources);

				Scene hashBack("Hash Path Back");
				hashRoundTrip = hashTree.ToJson(false).find("Hash#Dir/Duck.glb#0") != std::string::npos
					&& SceneSerializer::FromSaveData(hashBack, hashTree, *m_Resources, nullptr)
					&& hashBack.GetEntityByUUID(hashEntity.GetUUID()).GetComponent<MeshRendererComponent>().Mesh == part.Mesh;
			}
			Check(hashRoundTrip, "references: a model path that contains a # round-trips (`asset:.../Hash#Dir/Duck.glb#0`)");
		}

		auto prepare = [&]()
		{
			twinOf(a.Hand).RemoveComponent<RagdollComponent>();
			twinOf(a.Hand).RemoveComponent<AnimatorComponent>();
			twinOf(a.Environment).RemoveComponent<ParticleEventComponent>();
		};

		prepare();
		b.OnStart();
		Entity pendulumB = twinOf(a.Pendulum);
		float lowest = 6.0f;
		for (int i = 0; i < 120; i++)
		{
			b.OnUpdate(1.0f / 60.0f);
			lowest = (std::min)(lowest, pendulumB.GetComponent<Transform3DComponent>().Position.y);
		}
		Check(Greeter::Started == 1, "game: the script's OnStart runs with the scene's");
		Check(b.IsRunning() && lowest < 4.5f, "run: the loaded hinge builds at OnStart and swings the pendulum");
		Check(std::abs(twinOf(a.Anchor).GetComponent<Transform3DComponent>().Position.y - 6.0f) < 0.01f, "run: the static anchor body holds its place");

		Entity intruder = b.CreateEntity("Intruder");
		const UUID intruderId = intruder.GetUUID();
		const bool reloaded = SceneSerializer::Load(b, file, *m_Resources, &error);
		Check(reloaded && !b.IsRunning() && !b.GetEntityByUUID(intruderId).IsValid() && CountEntities(b) == sourceCount,
			"load: into a running scene stops it, drops the old entities and fills it again");

		prepare();
		b.OnStart();

		m_Camera = PerspectiveCamera(45.0f, m_AspectRatio, 0.1f, 200.0f);
		m_Camera.SetPosition({ 1.5f, 4.5f, 14.0f });
		m_Camera.SetTarget({ 1.5f, 4.0f, 0.0f });
	}

	void SceneFilesTest::Update(float deltaTime)
	{
		if (!m_Scene)
			return;

		m_Scene->OnUpdate((std::min)(deltaTime, 1.0f / 30.0f));

		Renderer3D& renderer = Application::Get().GetRenderer3D();
		renderer.BeginScene(m_Camera);
		renderer.Clear(m_Scene->GetClearColor());
		m_Scene->SubmitLights(renderer);
		m_Scene->RenderEntities3D(renderer);
		renderer.EndScene();

		Renderer2D& renderer2D = Application::Get().GetRenderer2D();
		renderer2D.BeginScene(m_Camera.GetViewProjectionMatrix());
		m_Scene->RenderEntities(renderer2D);
		renderer2D.EndScene();
	}

	void SceneFilesTest::Cleanup()
	{
		delete m_Scene;
		m_Scene = nullptr;
		delete m_Resources;
		m_Resources = nullptr;
		delete m_BoxMesh;
		m_BoxMesh = nullptr;
		delete m_SphereMesh;
		m_SphereMesh = nullptr;
		delete m_Skin;
		m_Skin = nullptr;
		delete m_Effect;
		m_Effect = nullptr;
		delete m_Sky;
		m_Sky = nullptr;
		delete m_GIVolume;
		m_GIVolume = nullptr;

		std::error_code ec;
		std::filesystem::remove_all(FileSystem::PathFromUtf8(m_FilePath).parent_path(), ec);
	}

	void SceneFilesTest::Resize(uint32_t width, uint32_t height)
	{
		m_AspectRatio = static_cast<float>(width) / static_cast<float>(height);
		m_Camera.SetAspectRatio(m_AspectRatio);
	}

	void SceneFilesTest::ImGuiRender()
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
		ImGui::Text("Loaded scene: %s", m_FilePath.c_str());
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
