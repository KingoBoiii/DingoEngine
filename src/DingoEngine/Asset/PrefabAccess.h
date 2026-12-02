#pragma once
#include "DingoEngine/Asset/Prefab.h"

namespace Dingo::Internal
{

	struct PrefabAccess
	{
		// Swaps in the other prefab's tree and name and gives this one a new id; `other` is spent.
		static void Replace(Prefab& prefab, Prefab&& other) { prefab.Replace(std::move(other)); }
		// The warnings Scene::Instantiate has logged for this prefab, so a spawn repeats none; Replace clears it.
		static std::unordered_set<std::string>& Warned(const Prefab& prefab) { return prefab.m_Warned; }
	};

}
