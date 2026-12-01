#pragma once
#include "DingoEngine/Graphics/Renderer2D.h"

namespace Dingo::Internal
{

	struct Renderer2DAccess
	{
		static bool SceneSkipped(const Renderer2D& renderer) { return renderer.m_SceneSkipped; }
		static void AddCulledQuads(Renderer2D& renderer, uint32_t count) { renderer.m_Statistics.CulledQuads += count; }
	};

}
