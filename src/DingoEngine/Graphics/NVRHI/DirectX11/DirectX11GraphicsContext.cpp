#include "depch.h"
#include "DirectX11GraphicsContext.h"

#include "DingoEngine/Graphics/NVRHI/NvrhiGraphicsContext.h"

namespace Dingo
{

	static NvrhiGraphicsContext::FormatSampleCounts QuerySampleCounts(ID3D11Device* device)
	{
		constexpr UINT k_ColorRequired = D3D11_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET | D3D11_FORMAT_SUPPORT_MULTISAMPLE_RESOLVE | D3D11_FORMAT_SUPPORT_MULTISAMPLE_LOAD;

		const auto formatSupports = [device](DXGI_FORMAT format, UINT required, UINT count)
		{
			UINT support = 0;
			UINT qualityLevels = 0;
			return SUCCEEDED(device->CheckFormatSupport(format, &support)) && (support & required) == required
				&& SUCCEEDED(device->CheckMultisampleQualityLevels(format, count, &qualityLevels)) && qualityLevels > 0;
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
			if (formatSupports(DXGI_FORMAT_D32_FLOAT, D3D11_FORMAT_SUPPORT_DEPTH_STENCIL, count) && formatSupports(DXGI_FORMAT_R32_FLOAT, D3D11_FORMAT_SUPPORT_MULTISAMPLE_LOAD, count))
				counts[static_cast<size_t>(TextureFormat::D32)] |= count;
		}
		return counts;
	}

	DirectX11GraphicsContext::DirectX11GraphicsContext(const GraphicsParams& params)
		: NvrhiGraphicsContext(params)
	{}

	void DirectX11GraphicsContext::Initialize()
	{
		UINT deviceFlags = 0;
#if defined(DE_DEBUG)
		deviceFlags |= D3D11_CREATE_DEVICE_DEBUG;
#endif

		D3D_FEATURE_LEVEL featureLevels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
		D3D_FEATURE_LEVEL chosenFeatureLevel;

		HRESULT hr = D3D11CreateDevice(
			nullptr,
			D3D_DRIVER_TYPE_HARDWARE,
			nullptr,
			deviceFlags,
			featureLevels, (UINT)std::size(featureLevels),
			D3D11_SDK_VERSION,
			&m_D3D11Device,
			&chosenFeatureLevel,
			&m_D3D11DeviceContext
		);
		DE_CORE_ASSERT(SUCCEEDED(hr), "Failed to create D3D11 device.");

		// Walk the DXGI chain to get IDXGIFactory2 for swap chain creation
		IDXGIDevice* dxgiDevice = nullptr;
		hr = m_D3D11Device->QueryInterface(IID_PPV_ARGS(&dxgiDevice));
		DE_CORE_ASSERT(SUCCEEDED(hr), "Failed to get IDXGIDevice from D3D11 device.");

		IDXGIAdapter* dxgiAdapter = nullptr;
		hr = dxgiDevice->GetAdapter(&dxgiAdapter);
		dxgiDevice->Release();
		DE_CORE_ASSERT(SUCCEEDED(hr), "Failed to get IDXGIAdapter.");

		{
			DXGI_ADAPTER_DESC desc;
			dxgiAdapter->GetDesc(&desc);
			char name[128] = {};
			WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, name, sizeof(name), nullptr, nullptr);
			DE_CORE_INFO("DirectX 11: using adapter '{}'", name);

			m_AdapterInfo.Name = name;
			m_AdapterInfo.VendorID = desc.VendorId;
			m_AdapterInfo.DeviceID = desc.DeviceId;
			m_AdapterInfo.DedicatedVideoMemory = desc.DedicatedVideoMemory;
			m_AdapterInfo.DeviceType = desc.DedicatedVideoMemory > 0 ? AdapterDeviceType::Discrete : AdapterDeviceType::Integrated;
		}

		IDXGIFactory* dxgiFactory = nullptr;
		hr = dxgiAdapter->GetParent(IID_PPV_ARGS(&dxgiFactory));
		dxgiAdapter->Release();
		DE_CORE_ASSERT(SUCCEEDED(hr), "Failed to get IDXGIFactory.");

		hr = dxgiFactory->QueryInterface(IID_PPV_ARGS(&m_DXGIFactory));
		dxgiFactory->Release();
		DE_CORE_ASSERT(SUCCEEDED(hr), "Failed to query IDXGIFactory2.");

		nvrhi::d3d11::DeviceDesc deviceDesc;
		deviceDesc.messageCallback = &NvrhiMessageCallback::Get();
		deviceDesc.context = m_D3D11DeviceContext;

		m_DeviceHandle = nvrhi::d3d11::createDevice(deviceDesc);
		DE_CORE_ASSERT(m_DeviceHandle, "Failed to create NVRHI D3D11 device.");

		SetSupportedSampleCounts(QuerySampleCounts(m_D3D11Device), "DirectX 11");

		DE_CORE_INFO("DirectX 11 graphics context initialized.");
	}

	void DirectX11GraphicsContext::Shutdown()
	{
		if (m_DeviceHandle)
		{
			m_DeviceHandle->waitForIdle();
			m_DeviceHandle = nullptr;
		}

		if (m_DXGIFactory) { m_DXGIFactory->Release(); m_DXGIFactory = nullptr; }
		if (m_D3D11DeviceContext) { m_D3D11DeviceContext->Release(); m_D3D11DeviceContext = nullptr; }
		if (m_D3D11Device) { m_D3D11Device->Release(); m_D3D11Device = nullptr; }
	}

}
