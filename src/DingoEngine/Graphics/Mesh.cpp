#include "depch.h"
#include "DingoEngine/Graphics/Mesh.h"
#include "DingoEngine/Graphics/Renderer.h"
#include "DingoEngine/Physics/3D/MeshColliderSource.h"

#include <glm/gtc/constants.hpp>
#include <atomic>
#include <cmath>

namespace Dingo
{

	static_assert(sizeof(SkinnedMeshVertex) == 56, "SkinnedMeshVertex is uploaded as-is as a vertex stream");

	namespace
	{
		const Internal::MeshColliderSource k_MeshColliderSource{
			.GetId = [](const Mesh& mesh) { return mesh.GetId(); },
			.CopyPositions = [](const Mesh& mesh)
			{
				std::vector<glm::vec3> positions;
				positions.reserve(mesh.GetVertices().size());
				for (const MeshVertex& vertex : mesh.GetVertices())
					positions.push_back(vertex.Position);
				return positions;
			},
			.GetIndices = [](const Mesh& mesh) { return std::span<const std::uint32_t>(mesh.GetIndices()); },
		};

		// Every Mesh calls into this file (AllocateId), so it is linked and this runs before any Mesh exists.
		[[maybe_unused]] const bool s_MeshColliderSourceSet = (Internal::SetMeshColliderSource(&k_MeshColliderSource), true);
	}

	Mesh::~Mesh()
	{
		DestroyAndDelete(m_SkinVertexBuffer);
		DestroyAndDelete(m_SkinIndexBuffer);
		DestroyAndDelete(m_StaticVertexBuffer);
		DestroyAndDelete(m_StaticIndexBuffer);
	}

	std::uint64_t Mesh::AllocateId()
	{
		static std::atomic<std::uint64_t> s_NextId{ 1 };
		return s_NextId.fetch_add(1, std::memory_order_relaxed);
	}

	namespace
	{
		std::atomic<std::uint64_t> s_Reinitializations{ 0 };
	}

	std::uint64_t Mesh::GetReinitializeCount()
	{
		return s_Reinitializations.load(std::memory_order_relaxed);
	}

	void Mesh::Reinitialize(Mesh& source)
	{
		m_Vertices = std::move(source.m_Vertices);
		m_Indices = std::move(source.m_Indices);
		m_SkinVertices = std::move(source.m_SkinVertices);
		m_SkinJointCount = source.m_SkinJointCount;
		m_Primitive = source.m_Primitive;
		ComputeBounds();
		m_Id = AllocateId();
		s_Reinitializations.fetch_add(1, std::memory_order_relaxed);
		DestroyAndDelete(m_SkinVertexBuffer);
		DestroyAndDelete(m_SkinIndexBuffer);
		DestroyAndDelete(m_StaticVertexBuffer);
		DestroyAndDelete(m_StaticIndexBuffer);
	}

	void Mesh::Clear()
	{
		Mesh empty;
		Reinitialize(empty);
	}

	void Mesh::ComputeBounds()
	{
		m_BoundsMin = glm::vec3(1.0f);
		m_BoundsMax = glm::vec3(-1.0f);
		if (m_Vertices.empty())
			return;
		m_BoundsMin = m_BoundsMax = m_Vertices.front().Position;
		for (const MeshVertex& vertex : m_Vertices)
		{
			m_BoundsMin = glm::min(m_BoundsMin, vertex.Position);
			m_BoundsMax = glm::max(m_BoundsMax, vertex.Position);
		}
	}

	Mesh* Mesh::Create(const std::vector<MeshVertex>& vertices, const std::vector<uint32_t>& indices)
	{
		Mesh* mesh = new Mesh();
		mesh->m_Vertices = vertices;
		mesh->m_Indices = indices;
		mesh->ComputeBounds();
		return mesh;
	}

	Mesh* Mesh::CreateSkinned(std::vector<MeshVertex> restVertices, std::vector<SkinnedMeshVertex> skinVertices, std::vector<uint32_t> indices)
	{
		if (restVertices.size() != skinVertices.size())
		{
			DE_CORE_ERROR("Mesh::CreateSkinned needs one skin vertex per rest vertex ({} rest, {} skin)", restVertices.size(), skinVertices.size());
			return nullptr;
		}

		Mesh* mesh = new Mesh();
		mesh->m_Vertices     = std::move(restVertices);
		mesh->m_Indices      = std::move(indices);
		mesh->m_SkinVertices = std::move(skinVertices);
		for (const SkinnedMeshVertex& vertex : mesh->m_SkinVertices)
		{
			for (int k = 0; k < 4; ++k)
				mesh->m_SkinJointCount = std::max<uint32_t>(mesh->m_SkinJointCount, vertex.Joints[k] + 1u);
		}
		mesh->ComputeBounds();
		return mesh;
	}

	Mesh* Mesh::CreateBox(float width, float height, float depth)
	{
		float hw = width  * 0.5f;
		float hh = height * 0.5f;
		float hd = depth  * 0.5f;

		// 24 vertices (4 per face × 6 faces) so each face gets its own normals and UVs
		std::vector<MeshVertex> vertices = {
			// Front face (z = +hd, normal = +Z)
			{{ -hw, -hh,  hd }, { 0, 0, 1 }, { 0, 0 }},
			{{  hw, -hh,  hd }, { 0, 0, 1 }, { 1, 0 }},
			{{  hw,  hh,  hd }, { 0, 0, 1 }, { 1, 1 }},
			{{ -hw,  hh,  hd }, { 0, 0, 1 }, { 0, 1 }},
			// Back face (z = -hd, normal = -Z)
			{{  hw, -hh, -hd }, { 0, 0,-1 }, { 0, 0 }},
			{{ -hw, -hh, -hd }, { 0, 0,-1 }, { 1, 0 }},
			{{ -hw,  hh, -hd }, { 0, 0,-1 }, { 1, 1 }},
			{{  hw,  hh, -hd }, { 0, 0,-1 }, { 0, 1 }},
			// Left face (x = -hw, normal = -X)
			{{ -hw, -hh, -hd }, {-1, 0, 0 }, { 0, 0 }},
			{{ -hw, -hh,  hd }, {-1, 0, 0 }, { 1, 0 }},
			{{ -hw,  hh,  hd }, {-1, 0, 0 }, { 1, 1 }},
			{{ -hw,  hh, -hd }, {-1, 0, 0 }, { 0, 1 }},
			// Right face (x = +hw, normal = +X)
			{{  hw, -hh,  hd }, { 1, 0, 0 }, { 0, 0 }},
			{{  hw, -hh, -hd }, { 1, 0, 0 }, { 1, 0 }},
			{{  hw,  hh, -hd }, { 1, 0, 0 }, { 1, 1 }},
			{{  hw,  hh,  hd }, { 1, 0, 0 }, { 0, 1 }},
			// Top face (y = +hh, normal = +Y)
			{{ -hw,  hh,  hd }, { 0, 1, 0 }, { 0, 0 }},
			{{  hw,  hh,  hd }, { 0, 1, 0 }, { 1, 0 }},
			{{  hw,  hh, -hd }, { 0, 1, 0 }, { 1, 1 }},
			{{ -hw,  hh, -hd }, { 0, 1, 0 }, { 0, 1 }},
			// Bottom face (y = -hh, normal = -Y)
			{{ -hw, -hh, -hd }, { 0,-1, 0 }, { 0, 0 }},
			{{  hw, -hh, -hd }, { 0,-1, 0 }, { 1, 0 }},
			{{  hw, -hh,  hd }, { 0,-1, 0 }, { 1, 1 }},
			{{ -hw, -hh,  hd }, { 0,-1, 0 }, { 0, 1 }},
		};

		std::vector<uint32_t> indices;
		indices.reserve(36);
		for (uint32_t face = 0; face < 6; ++face)
		{
			uint32_t base = face * 4;
			indices.push_back(base + 0); indices.push_back(base + 1); indices.push_back(base + 2);
			indices.push_back(base + 0); indices.push_back(base + 2); indices.push_back(base + 3);
		}

		Mesh* mesh = Create(vertices, indices);
		mesh->m_Primitive = { MeshPrimitiveKind::Box, width, height, depth, 0, 0 };
		return mesh;
	}

	Mesh* Mesh::CreateSphere(float radius, uint32_t rings, uint32_t segments)
	{
		rings = std::max(rings, k_MinSphereRings);
		segments = std::max(segments, k_MinSphereSegments);

		std::vector<MeshVertex> vertices;
		std::vector<uint32_t> indices;

		const float pi    = glm::pi<float>();
		const float twoPi = glm::two_pi<float>();

		for (uint32_t ring = 0; ring <= rings; ++ring)
		{
			float theta    = pi * static_cast<float>(ring) / static_cast<float>(rings);
			float sinTheta = std::sin(theta);
			float cosTheta = std::cos(theta);

			for (uint32_t seg = 0; seg <= segments; ++seg)
			{
				float phi    = twoPi * static_cast<float>(seg) / static_cast<float>(segments);
				float sinPhi = std::sin(phi);
				float cosPhi = std::cos(phi);

				glm::vec3 pos = {
					radius * sinTheta * cosPhi,
					radius * cosTheta,
					radius * sinTheta * sinPhi
				};
				glm::vec3 normal   = glm::normalize(pos);
				// Images load bottom row first, so v = 1 at the +Y pole draws them upright, and u falls
				// with phi so they read left to right from outside instead of mirrored.
				glm::vec2 texcoord = {
					1.0f - static_cast<float>(seg)  / static_cast<float>(segments),
					1.0f - static_cast<float>(ring) / static_cast<float>(rings)
				};

				vertices.push_back({ pos, normal, texcoord });
			}
		}

		for (uint32_t ring = 0; ring < rings; ++ring)
		{
			for (uint32_t seg = 0; seg < segments; ++seg)
			{
				uint32_t i0 = ring * (segments + 1) + seg;
				uint32_t i1 = i0 + 1;
				uint32_t i2 = (ring + 1) * (segments + 1) + seg;
				uint32_t i3 = i2 + 1;

				indices.push_back(i0); indices.push_back(i1); indices.push_back(i2);
				indices.push_back(i1); indices.push_back(i3); indices.push_back(i2);
			}
		}

		Mesh* mesh = Create(vertices, indices);
		mesh->m_Primitive = { MeshPrimitiveKind::Sphere, radius, 0.0f, 0.0f, rings, segments };
		return mesh;
	}

}
