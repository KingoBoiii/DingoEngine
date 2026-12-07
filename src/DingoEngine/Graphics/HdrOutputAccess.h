#pragma once
#include "DingoEngine/Graphics/HdrOutputMath.h"

#include <optional>

namespace Dingo
{
	class Framebuffer;
}

namespace Dingo::Internal
{

	// An HDR output with no HDR swap chain: the composite and the output transform run as for a real
	// one, but the transform draws into an RGBA16F target the test reads back (PQ codes as floats for
	// HDR10), and the window shows the composite clipped to SDR.
	struct HdrSimulation
	{
		HdrOutputFormat Format = HdrOutputFormat::Hdr10;
		float PaperWhiteNits = k_DefaultPaperWhiteNits;
		float PeakNits = k_DefaultHdrPeakNits;
	};

	// Tests and the F4 panel only. Main thread; a change takes effect at the next Renderer::BeginFrame.
	struct HdrOutputAccess
	{
		static void Simulate(std::optional<HdrSimulation> simulation);
		static void SetDither(bool enabled);

		static HdrOutputFormat GetActiveFormat();
		static HdrNits GetNits();
		static Framebuffer* GetComposite();
		static Framebuffer* GetSimulatedBackBuffer();
		static uint64_t GetGeneration();
		// Whether a post chain tone curve drew into the composite since this frame's BeginFrame.
		static bool IsHeadroomUsedThisFrame();
	};

}
