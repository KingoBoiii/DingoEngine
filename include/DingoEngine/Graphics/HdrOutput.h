#pragma once
#include "DingoEngine/Windowing/DisplayMode.h"

namespace Dingo
{

	/// What the HDR output is actually doing, as Renderer::GetHdrOutputStatus() reports it. The
	/// request lives in Window::GetHdrOutput(); this is the result on the current display. The display
	/// fields are read only while an HDR mode is requested, so they stay false and 0 while it is Off.
	struct HdrOutputStatus
	{
		/// The swap chain's output: Off (SDR), HDR10 or ScRGB, never Auto.
		HdrOutputMode Active = HdrOutputMode::Off;
		/// Whether the window's display is in HDR mode, as far as the engine can tell.
		bool DisplayHdr = false;
		/// The display's reported peak luminance in nits; 0 when the OS doesn't report it.
		float DisplayPeakNits = 0.0f;
		/// The OS's SDR content brightness for the display in nits; 0 when the OS doesn't report it.
		float DisplaySdrWhiteNits = 0.0f;
		/// The peak the output maps the brightest highlights to, in nits; 0 while Active is Off.
		float PeakNits = 0.0f;
		/// The nits of the scene's and the UI's white (1.0); 0 while Active is Off.
		float PaperWhiteNits = 0.0f;
	};

}
