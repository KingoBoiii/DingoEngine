#pragma once
#include "DingoEngine/Graphics/FullscreenPass.h"
#include "DingoEngine/Graphics/HdrOutputMath.h"

#include <array>
#include <memory>

namespace Dingo::Internal
{

	// Mirrors HdrOutputPass.glsl's HdrOutputData.
	struct HdrOutputData
	{
		glm::vec4 Nits = glm::vec4(0.0f);
	};

	enum class HdrOutputEncoding : uint8_t { Pq, ScRgb, Preview, Count };

	struct HdrOutputParams
	{
		float PaperWhiteNits = k_DefaultPaperWhiteNits;
		float PeakNits = k_DefaultHdrPeakNits;
		float ClampMax = 1.0f; // in composite units: 1 = paper white, EncodedPeak = the display's peak
		bool Dither = true;    // PQ only: +-1 code of static triangular noise at 10 bits
	};

	// The output transform from the HDR composite into a back buffer (or, for tests, any target). Its
	// shaders and materials are made on first use, one material per encoding, bound to the last
	// source passed for it.
	class HdrOutputPass
	{
	public:
		HdrOutputPass() = default;
		~HdrOutputPass();
		HdrOutputPass(const HdrOutputPass&) = delete;
		HdrOutputPass& operator=(const HdrOutputPass&) = delete;

		void Record(HdrOutputEncoding encoding, Framebuffer* source, Framebuffer* target, const HdrOutputParams& params);
		void Shutdown();

		static HdrOutputData MakeData(HdrOutputEncoding encoding, const HdrOutputParams& params);

	private:
		static constexpr size_t k_Count = static_cast<size_t>(HdrOutputEncoding::Count);
		std::array<std::unique_ptr<FullscreenShader>, k_Count> m_Shaders;
		std::array<Material*, k_Count> m_Materials{};
	};

}
