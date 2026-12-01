#pragma once

namespace Dingo
{
	class Texture;
}

namespace Dingo::Internal
{

	// Engine-internal. One callback, run as a texture is destroyed (a font's atlas included), on the
	// thread that destroys it, so a higher layer can forget everything that references it before it is
	// freed. DingoUI sets it while its context exists; nullptr clears it.
	using TextureDestroyedCallback = void (*)(const Texture* texture);
	void SetTextureDestroyedCallback(TextureDestroyedCallback callback);
	void NotifyTextureDestroyed(const Texture* texture);

}
