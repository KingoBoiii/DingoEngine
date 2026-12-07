#pragma once
#include "DingoEngine/Graphics/HdrOutputMath.h"

#include <memory>

struct GLFWwindow;

namespace Dingo::Internal
{

	// What the OS says about the display a window is on. Main thread only.
	class DisplayHdrProbe
	{
	public:
		DisplayHdrProbe();
		~DisplayHdrProbe();

		DisplayHdrInfo Probe(GLFWwindow* window);
		// Cheap enough for every frame: whether the window moved to another display, or the OS's
		// display state changed, since the last Probe.
		bool Changed(GLFWwindow* window);

	private:
		struct Impl;
		std::unique_ptr<Impl> m_Impl;
	};

}
