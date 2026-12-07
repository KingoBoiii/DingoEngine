#include "depch.h"
#include "DingoEngine/Graphics/DisplayHdrProbe.h"

#if defined(DE_PLATFORM_WINDOWS)

namespace Dingo::Internal
{

	// Phase 3b of the HDR output plan replaces this with the DXGI and DisplayConfig probe.
	struct DisplayHdrProbe::Impl
	{
	};

	DisplayHdrProbe::DisplayHdrProbe() = default;
	DisplayHdrProbe::~DisplayHdrProbe() = default;

	DisplayHdrInfo DisplayHdrProbe::Probe(GLFWwindow*)
	{
		return {};
	}

	bool DisplayHdrProbe::Changed(GLFWwindow*)
	{
		return false;
	}

}

#endif
