#include "depch.h"
#include "DingoEngine/Physics/3D/Physics3D.h"

#include "DingoEngine/Physics/3D/JoltPhysics/JoltPhysics3D.h"
#include "MeshColliderSource.h"

#include <atomic>

namespace Dingo
{

	Physics3D* Physics3D::Create()
	{
		// Jolt is currently the only 3D backend. Future backends would be selected
		// here, mirroring Physics2D::Create / GraphicsContext::Create.
		return new JoltPhysics3D();
	}

	namespace Internal
	{

		namespace
		{
			constinit std::atomic<const MeshColliderSource*> s_MeshColliderSource{ nullptr };
		}

		void SetMeshColliderSource(const MeshColliderSource* source)
		{
			s_MeshColliderSource.store(source, std::memory_order_release);
		}

		const MeshColliderSource* GetMeshColliderSource()
		{
			return s_MeshColliderSource.load(std::memory_order_acquire);
		}

	}

}
