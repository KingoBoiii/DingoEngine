#include "depch.h"
#include "SceneServices.h"

namespace Dingo::Internal
{

	namespace
	{
		SceneServices s_SceneServices;
	}

	void SetSceneServices(const SceneServices& services)
	{
		s_SceneServices = services;
	}

	void ClearSceneServices()
	{
		s_SceneServices = {};
	}

	const SceneServices& GetSceneServices()
	{
		return s_SceneServices;
	}

}
