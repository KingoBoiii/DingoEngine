#include "depch.h"
#include "DingoEngine/Graphics/DisplayHdrProbe.h"

#if defined(DE_PLATFORM_LINUX)

namespace Dingo::Internal
{

	// GLFW's X11 path reaches no colour-management protocol, so HDR on/off comes from the surface formats.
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
