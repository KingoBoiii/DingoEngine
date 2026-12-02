#include "depch.h"
#include "DingoEngine/Asset/Prefab.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <limits>
#include <utility>

namespace Dingo
{

	namespace
	{

		std::atomic<uint64_t> s_NextId{ 1 };

		bool Refuse(std::string* error, std::string message)
		{
			if (error)
				*error = std::move(message);
			return false;
		}

	}

	Prefab* Prefab::Create(SaveData data, std::string name, std::string* error)
	{
		if (!data.IsObject())
		{
			Refuse(error, "not a prefab file: the top level is not an object");
			return nullptr;
		}

		const SaveData* version = data.Find("Version");
		if (!version || !version->IsInt() || version->AsInt() < 1)
		{
			Refuse(error, "the prefab file has no integer Version of 1 or more");
			return nullptr;
		}

		const SaveData* entities = data.Find("Entities");
		if (!entities || !entities->IsArray() || entities->Size() == 0)
		{
			Refuse(error, "the prefab file has no Entities array with a root entity");
			return nullptr;
		}
		if (!entities->At(0).IsObject())
		{
			Refuse(error, "the prefab's first entity is not an object");
			return nullptr;
		}

		Prefab* prefab = new Prefab();
		prefab->m_Version = static_cast<int>((std::min)(version->AsInt(), static_cast<int64_t>((std::numeric_limits<int>::max)())));
		prefab->m_EntityCount = static_cast<uint32_t>(entities->Size());
		prefab->m_Data = std::move(data);
		prefab->m_Name = std::move(name);
		prefab->m_Id = s_NextId.fetch_add(1);
		return prefab;
	}

	void Prefab::Replace(Prefab&& other)
	{
		m_Data = std::move(other.m_Data);
		m_Name = std::move(other.m_Name);
		m_EntityCount = other.m_EntityCount;
		m_Version = other.m_Version;
		m_Warned.clear();
		m_Id = s_NextId.fetch_add(1);
	}

}
