#include "depch.h"
#include "DingoEngine/Graphics/IrradianceVolume.h"
#include "DingoEngine/Graphics/GICompose.h"
#include "DingoEngine/Graphics/GraphicsBuffer.h"
#include "DingoEngine/Graphics/GraphicsDevice.h"
#include "DingoEngine/Graphics/Renderer.h"
#include "DingoEngine/Graphics/Texture.h"

#include <atomic>

namespace Dingo
{

	namespace
	{
		uint64_t NextVolumeId()
		{
			static std::atomic<uint64_t> s_NextId{ 1 };
			return s_NextId.fetch_add(1, std::memory_order_relaxed);
		}

		uint64_t NextVolumeGeneration()
		{
			static std::atomic<uint64_t> s_NextGeneration{ 1 };
			return s_NextGeneration.fetch_add(1, std::memory_order_relaxed);
		}
	}

	IrradianceVolume* IrradianceVolume::Create(const IrradianceVolumeData& data)
	{
		if (!Internal::RequireGraphicsDevice("IrradianceVolume::Create"))
			return nullptr;
		if (!data.IsValid())
		{
			DE_CORE_ERROR("IrradianceVolume::Create: the data is not valid (see IrradianceVolumeData::IsValid)");
			return nullptr;
		}

		IrradianceVolume* volume = new IrradianceVolume();
		volume->m_Id = NextVolumeId();
		if (!volume->Upload(data))
		{
			delete volume;
			return nullptr;
		}
		return volume;
	}

	IrradianceVolume::~IrradianceVolume()
	{
		DestroyAndDelete(m_Source);
		DestroyAndDelete(m_Visibility);
	}

	bool IrradianceVolume::Upload(const IrradianceVolumeData& data)
	{
		const std::vector<uint32_t> words = Internal::GI::BuildSourceWords(data);

		GraphicsBuffer* source = GraphicsBuffer::CreateStorageBuffer(words.size() * sizeof(uint32_t), "IrradianceVolume Source", words.data());
		Texture* visibility = Texture::Create(TextureParams()
			.SetDebugName("IrradianceVolume Visibility")
			.SetWidth(data.GetVisibilityWidth())
			.SetHeight(data.GetVisibilityHeight())
			.SetFormat(TextureFormat::RG16F)
			.SetDimension(TextureDimension::Texture2D)
			.SetInitialData(data.Visibility.data()));
		if (!source || !visibility)
		{
			DE_CORE_ERROR("IrradianceVolume: the GPU buffer or the visibility atlas could not be created");
			DestroyAndDelete(source);
			DestroyAndDelete(visibility);
			return false;
		}

		DestroyAndDelete(m_Source);
		DestroyAndDelete(m_Visibility);
		m_Source = source;
		m_Visibility = visibility;
		m_Data = data;
		m_Data.ChannelSh.clear();
		m_Data.ChannelSh.shrink_to_fit();
		m_Data.Visibility.clear();
		m_Data.Visibility.shrink_to_fit();
		m_Generation = NextVolumeGeneration();
		return true;
	}

}
