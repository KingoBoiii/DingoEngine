#pragma once

#include <glm/glm.hpp>

#include <cstdint>
#include <span>
#include <vector>

namespace Dingo
{
	class Mesh;
}

namespace Dingo::Internal
{

	// Engine-internal. Physics sits below Graphics, so it reads RigidBodyParams3D::Mesh only through
	// these. Graphics sets them as Mesh.cpp loads, so they exist before any Mesh can reach CreateBody.
	struct MeshColliderSource
	{
		// Never reused; the shape caches key on it.
		std::uint64_t (*GetId)(const Mesh& mesh) = nullptr;
		std::vector<glm::vec3> (*CopyPositions)(const Mesh& mesh) = nullptr;
		// Three per triangle; valid while the Mesh lives.
		std::span<const std::uint32_t> (*GetIndices)(const Mesh& mesh) = nullptr;
	};

	void SetMeshColliderSource(const MeshColliderSource* source);
	const MeshColliderSource* GetMeshColliderSource();

}
