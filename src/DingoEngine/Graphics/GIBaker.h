#pragma once
#include "DingoEngine/Graphics/IrradianceVolume.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// The CPU path tracer that bakes an IrradianceVolumeData. Everything is in the volume's local space
// (the volume entity's translation removed). Each probe draws its rays from its own seed and writes only
// its own slots, so a bake is bit-identical whatever the thread count on one binary.
namespace Dingo::Internal::GI
{

	struct BakeMesh
	{
		std::vector<glm::vec3> Positions;
		std::vector<uint32_t> Indices; // counter-clockwise front faces
		glm::vec3 Albedo{ 0.8f }; // linear; clamped to [0, 0.9]
		glm::vec3 Emission{ 0.0f }; // linear radiance
	};

	struct BakeInput
	{
		glm::vec3 Size{ 1.0f };
		glm::vec3 Spacing{ 1.0f };
		GIBakeSettings Settings; // SunDirections already resolved
		std::vector<BakeMesh> Meshes;
	};

	// Probes along each axis (round(Size / Spacing) + 1) and the centred position of probe (0, 0, 0).
	bool ComputeGrid(const glm::vec3& size, const glm::vec3& spacing, glm::uvec3& counts, glm::vec3& localOrigin);

	struct BakerState;

	class Baker
	{
	public:
		Baker();
		~Baker();
		Baker(const Baker&) = delete;
		Baker& operator=(const Baker&) = delete;

		bool Begin(BakeInput input, std::string* error = nullptr);
		// Works until budgetMs has passed (at least one batch); true once the bake is finished.
		bool Step(double budgetMs);
		void Run();
		void Cancel();

		bool IsDone() const;
		float GetProgress() const;
		const IrradianceVolumeData& GetResult() const;

		// Irradiance / pi of one channel at a local position from the unquantised field, as the bounce pass reads it.
		glm::vec3 SampleField(uint32_t channel, const glm::vec3& position, const glm::vec3& normal, const glm::vec3& toCamera) const;
		float GetNormalBias() const;
		float GetViewBias() const;

	private:
		std::unique_ptr<BakerState> m_State;
	};

}
