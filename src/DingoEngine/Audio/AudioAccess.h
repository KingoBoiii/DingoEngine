#pragma once
#include "DingoEngine/Audio/AudioEngine.h"

namespace Dingo::Internal
{

	// Silences the playback device itself, under the master volume, so nothing the game sets can unmute it.
	void MuteAudioOutput(AudioEngine& engine);

}
