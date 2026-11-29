#include "depch.h"
#include "DirectX12GraphicsContext.h"

#include "DingoEngine/Graphics/NVRHI/NvrhiGraphicsContext.h"

namespace Dingo
{

	static bool IsWarpAdapter(IDXGIAdapter1* adapter)
	{
		DXGI_ADAPTER_DESC1 desc;
		adapter->GetDesc1(&desc);
		return (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0;
	}

	static IDXGIAdapter1* PickHardwareAdapter(IDXGIFactory4* factory)
	{
		IDXGIAdapter1* adapter = nullptr;
		IDXGIAdapter1* bestAdapter = nullptr;
		SIZE_T bestDedicatedVideoMemory = 0;

		for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i)
		{
			if (IsWarpAdapter(adapter))
			{
				adapter->Release();
				continue;
			}

			if (SUCCEEDED(D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_12_0, _uuidof(ID3D12Device), nullptr)))
			{
				DXGI_ADAPTER_DESC1 desc;
				adapter->GetDesc1(&desc);

				if (desc.DedicatedVideoMemory > bestDedicatedVideoMemory)
				{
					if (bestAdapter)
						bestAdapter->Release();
					bestAdapter = adapter;
					bestDedicatedVideoMemory = desc.DedicatedVideoMemory;
					adapter = nullptr;
				}
			}

			if (adapter)
			{
				adapter->Release();
				adapter = nullptr;
			}
		}

		return bestAdapter;
	}

	static IDXGIAdapter1* PickWarpAdapter(IDXGIFactory4* factory)
	{
		IDXGIAdapter1* adapter = nullptr;
		if (FAILED(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter))))
			return nullptr;

		if (FAILED(D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_12_0, _uuidof(ID3D12Device), nullptr)))
		{
			adapter->Release();
			return nullptr;
		}

		return adapter;
	}

	static NvrhiGraphicsContext::FormatSampleCounts QuerySampleCounts(ID3D12Device* device)
	{
		constexpr D3D12_FORMAT_SUPPORT1 k_ColorRequired = D3D12_FORMAT_SUPPORT1_MULTISAMPLE_RENDERTARGET | D3D12_FORMAT_SUPPORT1_MULTISAMPLE_RESOLVE | D3D12_FORMAT_SUPPORT1_MULTISAMPLE_LOAD;

		const auto formatSupports = [device](DXGI_FORMAT format, D3D12_FORMAT_SUPPORT1 required, UINT count)
		{
			D3D12_FEATURE_DATA_FORMAT_SUPPORT support = {};
			support.Format = format;
			D3D12_FEATURE_DATA_MULTISAMPLE_QUALITY_LEVELS levels = {};
			levels.Format = format;
			levels.SampleCount = count;
			return SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support))) && (support.Support1 & required) == required
				&& SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS, &levels, sizeof(levels))) && levels.NumQualityLevels > 0;
		};

		struct ColorFormat { TextureFormat Format; DXGI_FORMAT Dxgi; };
		constexpr ColorFormat k_ColorFormats[] = {
			{ TextureFormat::RGBA8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM }, { TextureFormat::RGBA32F, DXGI_FORMAT_R32G32B32A32_FLOAT },
			{ TextureFormat::RGBA16F, DXGI_FORMAT_R16G16B16A16_FLOAT }, { TextureFormat::R11G11B10F, DXGI_FORMAT_R11G11B10_FLOAT },
			{ TextureFormat::R8, DXGI_FORMAT_R8_UNORM }, { TextureFormat::R16F, DXGI_FORMAT_R16_FLOAT }, { TextureFormat::R32F, DXGI_FORMAT_R32_FLOAT },
		};

		NvrhiGraphicsContext::FormatSampleCounts counts = {};
		for (UINT count = 2; count <= 16; count <<= 1)
		{
			for (const ColorFormat& color : k_ColorFormats)
			{
				if (formatSupports(color.Dxgi, k_ColorRequired, count))
					counts[static_cast<size_t>(color.Format)] |= count;
			}
			if (formatSupports(DXGI_FORMAT_D32_FLOAT, D3D12_FORMAT_SUPPORT1_DEPTH_STENCIL, count) && formatSupports(DXGI_FORMAT_R32_FLOAT, D3D12_FORMAT_SUPPORT1_MULTISAMPLE_LOAD, count))
				counts[static_cast<size_t>(TextureFormat::D32)] |= count;
		}
		return counts;
	}

	DirectX12GraphicsContext::DirectX12GraphicsContext(const GraphicsParams& params)
		: NvrhiGraphicsContext(params)
	{}

	void DirectX12GraphicsContext::Initialize()
	{
		UINT dxgiFactoryFlags = 0;

#if defined(DE_DEBUG)
		{
			ID3D12Debug* debugController = nullptr;
			if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debugController))))
			{
				debugController->EnableDebugLayer();
				debugController->Release();
				dxgiFactoryFlags |= DXGI_CREATE_FACTORY_DEBUG;
			}
		}
#endif

		HRESULT hr = CreateDXGIFactory2(dxgiFactoryFlags, IID_PPV_ARGS(&m_DXGIFactory));
		DE_CORE_ASSERT(SUCCEEDED(hr), "Failed to create DXGI factory.");

		m_DXGIAdapter = PickHardwareAdapter(m_DXGIFactory);
		if (!m_DXGIAdapter)
		{
			m_DXGIAdapter = PickWarpAdapter(m_DXGIFactory);
			if (m_DXGIAdapter)
				DE_CORE_WARN("DirectX 12: no hardware GPU supports feature level 12_0, falling back to WARP (software rendering).");
		}
		DE_CORE_ASSERT(m_DXGIAdapter, "No suitable DirectX 12 GPU found.");

		{
			DXGI_ADAPTER_DESC1 desc;
			m_DXGIAdapter->GetDesc1(&desc);
			char name[128] = {};
			WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, name, sizeof(name), nullptr, nullptr);
			DE_CORE_INFO("DirectX 12: using adapter '{}'", name);

			m_AdapterInfo.Name = name;
			m_AdapterInfo.VendorID = desc.VendorId;
			m_AdapterInfo.DeviceID = desc.DeviceId;
			m_AdapterInfo.DedicatedVideoMemory = desc.DedicatedVideoMemory;
			if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
				m_AdapterInfo.DeviceType = AdapterDeviceType::Software;
			else
				m_AdapterInfo.DeviceType = desc.DedicatedVideoMemory > 0 ? AdapterDeviceType::Discrete : AdapterDeviceType::Integrated;
		}

		hr = D3D12CreateDevice(m_DXGIAdapter, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&m_D3D12Device));
		DE_CORE_ASSERT(SUCCEEDED(hr), "Failed to create D3D12 device.");

#if defined(DE_DEBUG)
		{
			// Colour clears take a runtime colour and DXGI back buffers have no clear value, so no
			// colour target can match one; left on, this warning fires on every colour clear.
			ID3D12InfoQueue* infoQueue = nullptr;
			if (SUCCEEDED(m_D3D12Device->QueryInterface(IID_PPV_ARGS(&infoQueue))))
			{
				D3D12_MESSAGE_ID deniedIds[] = { D3D12_MESSAGE_ID_CLEARRENDERTARGETVIEW_MISMATCHINGCLEARVALUE };
				D3D12_INFO_QUEUE_FILTER filter = {};
				filter.DenyList.NumIDs = static_cast<UINT>(std::size(deniedIds));
				filter.DenyList.pIDList = deniedIds;
				infoQueue->AddStorageFilterEntries(&filter);
				infoQueue->Release();
			}
		}
#endif

		auto createQueue = [&](D3D12_COMMAND_LIST_TYPE type) -> ID3D12CommandQueue*
		{
			D3D12_COMMAND_QUEUE_DESC queueDesc = {};
			queueDesc.Type = type;
			queueDesc.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
			queueDesc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
			queueDesc.NodeMask = 0;

			ID3D12CommandQueue* queue = nullptr;
			HRESULT result = m_D3D12Device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&queue));
			DE_CORE_ASSERT(SUCCEEDED(result), "Failed to create D3D12 command queue.");
			return queue;
		};

		m_GraphicsQueue = createQueue(D3D12_COMMAND_LIST_TYPE_DIRECT);
		m_ComputeQueue = createQueue(D3D12_COMMAND_LIST_TYPE_COMPUTE);
		m_CopyQueue = createQueue(D3D12_COMMAND_LIST_TYPE_COPY);

		nvrhi::d3d12::DeviceDesc deviceDesc;
		deviceDesc.errorCB = &NvrhiMessageCallback::Get();
		deviceDesc.pDevice = m_D3D12Device;
		deviceDesc.pGraphicsCommandQueue = m_GraphicsQueue;
		deviceDesc.pComputeCommandQueue = m_ComputeQueue;
		deviceDesc.pCopyCommandQueue = m_CopyQueue;

		m_DeviceHandle = nvrhi::d3d12::createDevice(deviceDesc);
		DE_CORE_ASSERT(m_DeviceHandle, "Failed to create NVRHI D3D12 device.");

		SetSupportedSampleCounts(QuerySampleCounts(m_D3D12Device), "DirectX 12");

		DE_CORE_INFO("DirectX 12 graphics context initialized.");
	}

	void DirectX12GraphicsContext::Shutdown()
	{
		if (m_DeviceHandle)
		{
			m_DeviceHandle->waitForIdle();
			m_DeviceHandle = nullptr;
		}

		if (m_CopyQueue) { m_CopyQueue->Release(); m_CopyQueue = nullptr; }
		if (m_ComputeQueue) { m_ComputeQueue->Release(); m_ComputeQueue = nullptr; }
		if (m_GraphicsQueue) { m_GraphicsQueue->Release(); m_GraphicsQueue = nullptr; }
		if (m_D3D12Device) { m_D3D12Device->Release(); m_D3D12Device = nullptr; }
		if (m_DXGIAdapter) { m_DXGIAdapter->Release(); m_DXGIAdapter = nullptr; }
		if (m_DXGIFactory) { m_DXGIFactory->Release(); m_DXGIFactory = nullptr; }
	}

}
