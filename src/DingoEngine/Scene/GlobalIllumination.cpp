#include "depch.h"
#include "DingoEngine/Scene/GlobalIllumination.h"
#include "DingoEngine/Scene/Components.h"
#include "DingoEngine/Scene/Scene.h"
#include "DingoEngine/Scene/SceneData.h"
#include "DingoEngine/Scene/Systems/HierarchySystem.h"

#include "DingoEngine/Graphics/GIBaker.h"
#include "DingoEngine/Graphics/GICompose.h"
#include "DingoEngine/Graphics/Material.h"
#include "DingoEngine/Graphics/PbrMaterial.h"
#include "DingoEngine/Graphics/PbrShaders.h"
#include "DingoEngine/Graphics/Renderer.h"
#include "DingoEngine/Graphics/Texture.h"

#include <glm/gtc/matrix_access.hpp>

#include <algorithm>
#include <cmath>
#include <vector>

namespace Dingo
{

	namespace
	{
		constexpr uint32_t k_NoTexture = 0xFFFFFFFFu;

		uint64_t Fnv1a(uint64_t hash, const void* data, size_t size)
		{
			const uint8_t* bytes = static_cast<const uint8_t*>(data);
			for (size_t i = 0; i < size; ++i)
			{
				hash ^= bytes[i];
				hash *= 0x100000001B3ull;
			}
			return hash;
		}

		template<typename T>
		uint64_t Fnv1aValue(uint64_t hash, const T& value)
		{
			return Fnv1a(hash, &value, sizeof(T));
		}

		// Floats are hashed rounded to 1/4096: sin, cos and pow differ in the last bits between
		// MSVC's CRT and glibc, and a .dgi baked on one platform must read fresh on the other.
		uint64_t FnvQuantised(uint64_t hash, float value)
		{
			const double clamped = std::isfinite(value) ? std::clamp(static_cast<double>(value), -1.0e12, 1.0e12) : 0.0;
			return Fnv1aValue(hash, static_cast<int64_t>(std::llround(clamped * 4096.0)));
		}

		uint64_t FnvQuantised(uint64_t hash, const glm::vec3& value)
		{
			for (int i = 0; i < 3; ++i)
				hash = FnvQuantised(hash, value[i]);
			return hash;
		}

		uint64_t FnvQuantised(uint64_t hash, const glm::mat4& value)
		{
			for (int column = 0; column < 4; ++column)
				for (int row = 0; row < 4; ++row)
					hash = FnvQuantised(hash, value[column][row]);
			return hash;
		}

		uint64_t MeshContentHash(const Mesh& mesh)
		{
			uint64_t hash = 0xCBF29CE484222325ull;
			for (const MeshVertex& vertex : mesh.GetVertices())
				hash = FnvQuantised(hash, vertex.Position);
			const std::vector<uint32_t>& indices = mesh.GetIndices();
			return Fnv1a(hash, indices.data(), indices.size() * sizeof(uint32_t));
		}

		template<typename Component>
		std::vector<entt::entity> InEntityOrder(const entt::registry& registry)
		{
			std::vector<entt::entity> entities;
			for (entt::entity entity : registry.view<const Component>())
				entities.push_back(entity);
			std::sort(entities.begin(), entities.end(), [](entt::entity a, entt::entity b) { return entt::to_entity(a) < entt::to_entity(b); });
			return entities;
		}

		std::vector<glm::vec3> ResolveSunDirections(const entt::registry& registry, const GIBakeSettings& settings)
		{
			if (!settings.SunDirections.empty())
				return settings.SunDirections;

			for (entt::entity entity : InEntityOrder<DayNightCycleComponent>(registry))
			{
				const DayNightCycleComponent& cycle = registry.get<const DayNightCycleComponent>(entity);
				if (!cycle.Enabled || Internal::HierarchySystem::IsInactive(registry, entity))
					continue;

				const uint32_t keys = std::clamp(settings.SunAngles, 1u, IrradianceVolumeData::k_MaxSunChannels);
				std::vector<glm::vec3> directions;
				for (uint32_t key = 0; key < keys; ++key)
				{
					const float hour = keys == 1 ? 12.0f : 6.0f + 12.0f * static_cast<float>(key) / static_cast<float>(keys - 1);
					directions.push_back(cycle.SunTravelDirection(hour));
				}
				return directions;
			}

			for (entt::entity entity : InEntityOrder<DirectionalLightComponent>(registry))
			{
				if (Internal::HierarchySystem::IsInactive(registry, entity))
					continue;
				const glm::vec3 direction = registry.get<const DirectionalLightComponent>(entity).Direction;
				const float length = glm::length(direction);
				if (length > 1e-6f && std::isfinite(length))
					return { direction / length };
			}
			return {};
		}

		struct GatheredMesh
		{
			Internal::GI::BakeMesh Mesh;
			float Metallic = 0.0f;
			uint32_t AlbedoTexture = k_NoTexture;
			uint32_t EmissiveTexture = k_NoTexture;
			uint32_t MetallicTexture = k_NoTexture;
		};

		struct Gathered
		{
			glm::vec3 Size{ 1.0f };
			glm::vec3 Spacing{ 1.0f };
			GIBakeSettings Settings;
			std::vector<GatheredMesh> Meshes;
			std::vector<Texture*> Textures;
			uint64_t Hash = 0;
		};

		uint32_t TextureIndex(Gathered& out, Texture* texture)
		{
			const Texture* white = Renderer::GetWhiteTexture();
			if (!texture || (white && texture->GetId() == white->GetId()))
				return k_NoTexture;
			for (uint32_t i = 0; i < out.Textures.size(); ++i)
			{
				if (out.Textures[i]->GetId() == texture->GetId())
					return i;
			}
			out.Textures.push_back(texture);
			return static_cast<uint32_t>(out.Textures.size() - 1);
		}

		bool IntersectsGrown(const Mesh& mesh, const glm::mat4& relative, const glm::vec3& halfSize, float margin)
		{
			const glm::vec3 lo = mesh.GetBoundsMin();
			const glm::vec3 hi = mesh.GetBoundsMax();
			if (lo.x > hi.x || lo.y > hi.y || lo.z > hi.z)
				return false;
			const glm::vec3 center = glm::vec3(relative * glm::vec4((lo + hi) * 0.5f, 1.0f));
			const glm::vec3 half = (hi - lo) * 0.5f;
			const glm::mat3 basis(relative);
			const glm::vec3 extent = glm::abs(basis[0]) * half.x + glm::abs(basis[1]) * half.y + glm::abs(basis[2]) * half.z;
			const glm::vec3 reach = halfSize + glm::vec3(margin) + extent;
			return glm::all(glm::lessThanEqual(glm::abs(center), reach));
		}

		// Volume, settings and the static meshes near the volume, relative to it (D9). With `geometry`
		// the meshes are also moved into volume-local space for the baker. Each mesh's hash is taken
		// on its own and the set is sorted, so entity order (which a save and load can change) doesn't count.
		bool GatherVolume(const entt::registry& registry, entt::entity volumeEntity, const GIBakeSettings& settings, bool geometry, Gathered& out, std::string& error)
		{
			const GIVolumeComponent* volume = registry.try_get<const GIVolumeComponent>(volumeEntity);
			const Transform3DComponent* volumeTransform = registry.try_get<const Transform3DComponent>(volumeEntity);
			if (!volume || !volumeTransform)
			{
				error = "the entity has no GIVolumeComponent or no Transform3DComponent";
				return false;
			}

			const glm::vec3 origin = glm::vec3(Internal::HierarchySystem::WorldTransform(registry, volumeEntity, *volumeTransform)[3]);
			out.Size = volume->Size;
			out.Spacing = volume->Spacing;
			out.Settings = settings;
			out.Settings.SunDirections = ResolveSunDirections(registry, settings);
			const glm::vec3 halfSize = glm::abs(out.Size) * 0.5f;
			const float margin = glm::length(out.Size);

			uint64_t hash = 0xCBF29CE484222325ull;
			hash = FnvQuantised(hash, out.Size);
			hash = FnvQuantised(hash, out.Spacing);
			hash = Fnv1aValue(hash, out.Settings.RaysPerProbe);
			hash = Fnv1aValue(hash, out.Settings.Bounces);
			if (settings.SunDirections.empty())
				hash = Fnv1aValue(hash, out.Settings.SunAngles);
			hash = Fnv1aValue(hash, out.Settings.Seed);
			hash = Fnv1aValue(hash, static_cast<uint32_t>(out.Settings.IncludeEmissive));
			for (const glm::vec3& direction : out.Settings.SunDirections)
				hash = FnvQuantised(hash, direction);

			std::vector<uint64_t> meshHashes;
			for (entt::entity entity : InEntityOrder<MeshRendererComponent>(registry))
			{
				const MeshRendererComponent& renderer = registry.get<const MeshRendererComponent>(entity);
				if (!renderer.Static || !renderer.Visible || !renderer.Mesh || renderer.Mesh->GetIndices().size() < 3
					|| Internal::HierarchySystem::IsInactive(registry, entity))
					continue;
				const Transform3DComponent* transform = registry.try_get<const Transform3DComponent>(entity);
				if (!transform)
					continue;

				glm::mat4 relative = Internal::HierarchySystem::WorldTransform(registry, entity, *transform);
				relative[3] -= glm::vec4(origin, 0.0f);
				if (!IntersectsGrown(*renderer.Mesh, relative, halfSize, margin))
					continue;

				const Material* material = renderer.Material;
				const bool pbr = material && Internal::IsPbrShader(material->GetShader());
				glm::vec3 albedo = Internal::GI::SrgbToLinear(glm::vec3(renderer.Color));
				glm::vec3 emissiveColor(0.0f);
				float emissiveStrength = 0.0f;
				if (material)
				{
					emissiveColor = material->GetEmissiveColor();
					emissiveStrength = material->GetEmissiveStrength();
				}
				if (renderer.Surface)
				{
					emissiveColor = renderer.Surface->EmissiveColor;
					emissiveStrength = renderer.Surface->EmissiveStrength;
				}

				GatheredMesh gathered;
				if (pbr)
				{
					albedo *= glm::vec3(material->GetBaseColor());
					gathered.Metallic = renderer.Surface ? renderer.Surface->Metallic : material->GetMetallic();
					gathered.Mesh.Emission = emissiveColor * emissiveStrength;
					gathered.AlbedoTexture = TextureIndex(out, material->GetTexture(static_cast<uint32_t>(PbrTextureSlot::Albedo)));
					gathered.EmissiveTexture = TextureIndex(out, material->GetTexture(static_cast<uint32_t>(PbrTextureSlot::Emissive)));
					gathered.MetallicTexture = TextureIndex(out, material->GetTexture(static_cast<uint32_t>(PbrTextureSlot::MetallicRoughness)));
				}
				else
				{
					gathered.Mesh.Emission = Internal::GI::SrgbToLinear(emissiveColor * emissiveStrength);
				}
				gathered.Mesh.Albedo = albedo;

				uint64_t meshHash = 0xCBF29CE484222325ull;
				meshHash = FnvQuantised(meshHash, relative);
				meshHash = Fnv1aValue(meshHash, MeshContentHash(*renderer.Mesh));
				meshHash = FnvQuantised(meshHash, gathered.Mesh.Albedo);
				meshHash = FnvQuantised(meshHash, gathered.Mesh.Emission);
				meshHash = FnvQuantised(meshHash, gathered.Metallic);
				meshHash = Fnv1aValue(meshHash, static_cast<uint32_t>((gathered.AlbedoTexture != k_NoTexture ? 1u : 0u)
					| (gathered.EmissiveTexture != k_NoTexture ? 2u : 0u) | (gathered.MetallicTexture != k_NoTexture ? 4u : 0u)));
				meshHashes.push_back(meshHash);

				if (geometry)
				{
					const std::vector<MeshVertex>& vertices = renderer.Mesh->GetVertices();
					gathered.Mesh.Positions.reserve(vertices.size());
					for (const MeshVertex& vertex : vertices)
						gathered.Mesh.Positions.push_back(glm::vec3(relative * glm::vec4(vertex.Position, 1.0f)));

					gathered.Mesh.Indices = renderer.Mesh->GetIndices();
					gathered.Mesh.Indices.resize(gathered.Mesh.Indices.size() / 3 * 3);
					if (glm::determinant(glm::mat3(relative)) < 0.0f)
					{
						for (size_t i = 0; i < gathered.Mesh.Indices.size(); i += 3)
							std::swap(gathered.Mesh.Indices[i + 1], gathered.Mesh.Indices[i + 2]);
					}
					out.Meshes.push_back(std::move(gathered));
				}
			}

			std::sort(meshHashes.begin(), meshHashes.end());
			out.Hash = Fnv1a(hash, meshHashes.data(), meshHashes.size() * sizeof(uint64_t));
			return true;
		}

		entt::entity FindHandle(const Scene& scene, const Internal::SceneData& data, Entity entity)
		{
			if (!entity.IsValid() || &entity.GetScene() != &scene)
				return entt::null;
			const auto it = data.EntityMap.find(entity.GetUUID());
			return it != data.EntityMap.end() ? it->second : entt::null;
		}

		struct TextureAverage
		{
			glm::vec3 Decoded{ 1.0f };
			glm::vec3 Raw{ 1.0f };
		};

		struct Readbacks
		{
			std::vector<TextureAverage> Averages;
			uint32_t Pending = 0;
		};
	}

	struct GIBake::State
	{
		GIBakeState Current = GIBakeState::Idle;
		std::string Error;
		Gathered Gather;
		std::shared_ptr<Readbacks> Reads;
		std::unique_ptr<Internal::GI::Baker> Baker;
		IrradianceVolumeData Result;

		void Fail(std::string message)
		{
			Error = std::move(message);
			Current = GIBakeState::Failed;
			Baker.reset();
			Reads.reset();
			Gather = {};
			DE_CORE_ERROR("GIBake: {}", Error);
		}
	};

	GIBake::GIBake()
		: m_State(std::make_unique<State>())
	{
	}

	GIBake::~GIBake() = default;

	bool GIBake::Start(Scene& scene, Entity volume)
	{
		const entt::registry& registry = scene.m_Data->Registry;
		const entt::entity handle = FindHandle(scene, *scene.m_Data, volume);
		const GIVolumeComponent* component = handle != entt::null ? registry.try_get<const GIVolumeComponent>(handle) : nullptr;
		if (!component)
		{
			Cancel();
			m_State->Fail("the entity has no GIVolumeComponent in this scene");
			return false;
		}
		return Start(scene, volume, component->Bake);
	}

	bool GIBake::Start(Scene& scene, Entity volume, const GIBakeSettings& settings)
	{
		State& state = *m_State;
		state = State();

		const entt::entity handle = FindHandle(scene, *scene.m_Data, volume);
		if (handle == entt::null)
		{
			state.Fail("the volume entity is not valid in this scene");
			return false;
		}

		const entt::registry& registry = scene.m_Data->Registry;
		std::string error;
		if (!GatherVolume(registry, handle, settings, true, state.Gather, error))
		{
			state.Fail(error);
			return false;
		}

		glm::uvec3 counts(0u);
		glm::vec3 localOrigin(0.0f);
		if (!Internal::GI::ComputeGrid(state.Gather.Size, state.Gather.Spacing, counts, localOrigin))
		{
			state.Fail("the volume's Size or Spacing is not finite and positive");
			return false;
		}
		const uint64_t probes = static_cast<uint64_t>(counts.x) * counts.y * counts.z;
		if (probes > IrradianceVolumeData::k_MaxProbes)
		{
			state.Fail("the volume needs " + std::to_string(probes) + " probes, more than " + std::to_string(IrradianceVolumeData::k_MaxProbes) + "; widen Spacing or shrink Size");
			return false;
		}

		state.Current = GIBakeState::Gathering;
		state.Reads = std::make_shared<Readbacks>();
		state.Reads->Averages.assign(state.Gather.Textures.size(), TextureAverage());
		state.Reads->Pending = static_cast<uint32_t>(state.Gather.Textures.size());
		for (uint32_t i = 0; i < state.Gather.Textures.size(); ++i)
		{
			Texture* texture = state.Gather.Textures[i];
			const uint32_t mips = std::max(texture->GetParams().MipLevels, 1u);
			std::weak_ptr<Readbacks> reads = state.Reads;
			texture->ReadSubresource(mips - 1, 0, [reads, i](const TexturePixels& pixels) {
				std::shared_ptr<Readbacks> target = reads.lock();
				if (!target)
					return;
				glm::dvec3 decoded(0.0);
				glm::dvec3 raw(0.0);
				const uint64_t count = static_cast<uint64_t>(pixels.Width) * pixels.Height;
				if (!pixels.Data.empty() && count > 0)
				{
					for (uint32_t y = 0; y < pixels.Height; ++y)
					{
						for (uint32_t x = 0; x < pixels.Width; ++x)
						{
							const glm::vec3 texel(pixels.GetPixel(x, y));
							decoded += glm::dvec3(Internal::GI::SrgbToLinear(texel));
							raw += glm::dvec3(texel);
						}
					}
					target->Averages[i] = TextureAverage{ glm::vec3(decoded / static_cast<double>(count)), glm::vec3(raw / static_cast<double>(count)) };
				}
				else
				{
					DE_CORE_WARN("GIBake: a texture could not be read back; its mesh bakes as if it were white.");
				}
				--target->Pending;
			});
		}
		state.Gather.Textures.clear();
		return true;
	}

	bool GIBake::Step(double budgetMs)
	{
		State& state = *m_State;
		const auto start = std::chrono::steady_clock::now();

		if (state.Current == GIBakeState::Gathering)
		{
			if (state.Reads && state.Reads->Pending > 0)
				return false;

			Internal::GI::BakeInput input;
			input.Size = state.Gather.Size;
			input.Spacing = state.Gather.Spacing;
			input.Settings = state.Gather.Settings;
			input.Meshes.reserve(state.Gather.Meshes.size());
			for (GatheredMesh& gathered : state.Gather.Meshes)
			{
				const float mrB = gathered.MetallicTexture != k_NoTexture ? state.Reads->Averages[gathered.MetallicTexture].Raw.b : 1.0f;
				const float metallic = std::clamp(gathered.Metallic * mrB, 0.0f, 1.0f);
				gathered.Mesh.Albedo *= (1.0f - metallic);
				if (gathered.AlbedoTexture != k_NoTexture)
					gathered.Mesh.Albedo *= state.Reads->Averages[gathered.AlbedoTexture].Decoded;
				if (gathered.EmissiveTexture != k_NoTexture)
					gathered.Mesh.Emission *= state.Reads->Averages[gathered.EmissiveTexture].Decoded;
				input.Meshes.push_back(std::move(gathered.Mesh));
			}
			state.Gather.Meshes.clear();
			state.Reads.reset();

			state.Baker = std::make_unique<Internal::GI::Baker>();
			std::string error;
			if (!state.Baker->Begin(std::move(input), &error))
			{
				state.Fail(error);
				return true;
			}
			state.Current = GIBakeState::Tracing;
		}

		if (state.Current != GIBakeState::Tracing)
			return true;

		const double spent = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
		if (!state.Baker->Step(std::max(budgetMs - spent, 0.0)))
			return false;

		if (!state.Baker->IsDone())
		{
			state.Fail("the bake stopped before it finished");
			return true;
		}
		state.Result = state.Baker->GetResult();
		state.Result.BakeHash = state.Gather.Hash;
		state.Baker.reset();
		state.Gather = {};
		state.Current = GIBakeState::Done;
		return true;
	}

	bool GIBake::Run()
	{
		while (!Step(1.0e9))
		{
			if (m_State->Current == GIBakeState::Gathering)
				return false;
		}
		return m_State->Current == GIBakeState::Done;
	}

	void GIBake::Cancel()
	{
		State& state = *m_State;
		if (state.Current != GIBakeState::Gathering && state.Current != GIBakeState::Tracing)
			return;
		if (state.Baker)
			state.Baker->Cancel();
		state.Baker.reset();
		state.Reads.reset();
		state.Gather = {};
		state.Current = GIBakeState::Cancelled;
	}

	GIBakeState GIBake::GetState() const
	{
		return m_State->Current;
	}

	float GIBake::GetProgress() const
	{
		switch (m_State->Current)
		{
			case GIBakeState::Tracing: return m_State->Baker ? m_State->Baker->GetProgress() : 0.0f;
			case GIBakeState::Done: return 1.0f;
			default: return 0.0f;
		}
	}

	const IrradianceVolumeData* GIBake::GetResult() const
	{
		return m_State->Current == GIBakeState::Done ? &m_State->Result : nullptr;
	}

	const std::string& GIBake::GetError() const
	{
		return m_State->Error;
	}

	bool Scene::IsGlobalIlluminationStale(Entity volume) const
	{
		const entt::entity handle = FindHandle(*this, *m_Data, volume);
		if (handle == entt::null)
			return false;

		const entt::registry& registry = m_Data->Registry;
		const GIVolumeComponent* component = registry.try_get<const GIVolumeComponent>(handle);
		if (!component || !component->Data)
			return false;

		Gathered gathered;
		std::string error;
		if (!GatherVolume(registry, handle, component->Bake, false, gathered, error))
			return false;
		return gathered.Hash != component->Data->GetData().GetBakeHash();
	}

}
