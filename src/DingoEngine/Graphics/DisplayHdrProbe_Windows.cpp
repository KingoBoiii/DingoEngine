#include "depch.h"
#include "DingoEngine/Graphics/DisplayHdrProbe.h"

#if defined(DE_PLATFORM_WINDOWS)

#include <GLFW/glfw3.h>
#include <GLFW/glfw3native.h>
#include <dxgi1_6.h>

#include <chrono>
#include <optional>

namespace Dingo::Internal
{

	namespace
	{

		template<typename T>
		void SafeRelease(T*& object)
		{
			if (object)
			{
				object->Release();
				object = nullptr;
			}
		}

		// Every adapter, since hybrid laptops wire the outputs to the integrated GPU.
		IDXGIOutput6* FindOutput(IDXGIFactory1* factory, HMONITOR monitor)
		{
			IDXGIAdapter1* adapter = nullptr;
			for (UINT adapterIndex = 0; SUCCEEDED(factory->EnumAdapters1(adapterIndex, &adapter)); adapterIndex++)
			{
				IDXGIOutput* output = nullptr;
				for (UINT outputIndex = 0; SUCCEEDED(adapter->EnumOutputs(outputIndex, &output)); outputIndex++)
				{
					DXGI_OUTPUT_DESC desc = {};
					IDXGIOutput6* output6 = nullptr;
					if (SUCCEEDED(output->GetDesc(&desc)) && desc.Monitor == monitor)
						output->QueryInterface(IID_PPV_ARGS(&output6));
					SafeRelease(output);
					if (output6)
					{
						SafeRelease(adapter);
						return output6;
					}
				}
				SafeRelease(adapter);
			}
			return nullptr;
		}

		struct DisplayTarget
		{
			LUID AdapterId = {};
			UINT32 Id = 0;
		};

		std::optional<DisplayTarget> FindDisplayTarget(HMONITOR monitor)
		{
			MONITORINFOEXW monitorInfo = {};
			monitorInfo.cbSize = sizeof(monitorInfo);
			if (!GetMonitorInfoW(monitor, &monitorInfo))
				return std::nullopt;

			std::vector<DISPLAYCONFIG_PATH_INFO> paths;
			std::vector<DISPLAYCONFIG_MODE_INFO> modes;
			LONG result = ERROR_INSUFFICIENT_BUFFER;
			for (int attempt = 0; attempt < 4 && result == ERROR_INSUFFICIENT_BUFFER; attempt++)
			{
				UINT32 pathCount = 0;
				UINT32 modeCount = 0;
				if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) != ERROR_SUCCESS)
					return std::nullopt;
				paths.resize(pathCount);
				modes.resize(modeCount);
				result = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(), &modeCount, modes.data(), nullptr);
				paths.resize(pathCount);
			}
			if (result != ERROR_SUCCESS)
				return std::nullopt;

			for (const DISPLAYCONFIG_PATH_INFO& path : paths)
			{
				DISPLAYCONFIG_SOURCE_DEVICE_NAME source = {};
				source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
				source.header.size = sizeof(source);
				source.header.adapterId = path.sourceInfo.adapterId;
				source.header.id = path.sourceInfo.id;
				if (DisplayConfigGetDeviceInfo(&source.header) == ERROR_SUCCESS && wcscmp(source.viewGdiDeviceName, monitorInfo.szDevice) == 0)
					return DisplayTarget{ path.targetInfo.adapterId, path.targetInfo.id };
			}
			return std::nullopt;
		}

		float QuerySdrWhiteNits(const DisplayTarget& target)
		{
			DISPLAYCONFIG_SDR_WHITE_LEVEL whiteLevel = {};
			whiteLevel.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL;
			whiteLevel.header.size = sizeof(whiteLevel);
			whiteLevel.header.adapterId = target.AdapterId;
			whiteLevel.header.id = target.Id;
			if (DisplayConfigGetDeviceInfo(&whiteLevel.header) != ERROR_SUCCESS)
				return 0.0f;
			// The level is in thousandths of the 80-nit sRGB reference white.
			return static_cast<float>(whiteLevel.SDRWhiteLevel) * 80.0f / 1000.0f;
		}

	}

	struct DisplayHdrProbe::Impl
	{
		IDXGIFactory1* Factory = nullptr;
		HMONITOR Monitor = nullptr;
		std::optional<DisplayTarget> Target;
		float SdrWhite = 0.0f;
		std::chrono::steady_clock::time_point LastSdrWhiteCheck;

		~Impl() { SafeRelease(Factory); }
	};

	DisplayHdrProbe::DisplayHdrProbe()
		: m_Impl(std::make_unique<Impl>())
	{}

	DisplayHdrProbe::~DisplayHdrProbe() = default;

	DisplayHdrInfo DisplayHdrProbe::Probe(GLFWwindow* window)
	{
		DisplayHdrInfo info;
		HWND hwnd = window ? glfwGetWin32Window(window) : nullptr;
		if (!hwnd)
			return info;

		const HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
		m_Impl->Monitor = monitor;
		m_Impl->Target = FindDisplayTarget(monitor);
		m_Impl->SdrWhite = m_Impl->Target ? QuerySdrWhiteNits(*m_Impl->Target) : 0.0f;
		m_Impl->LastSdrWhiteCheck = std::chrono::steady_clock::now();

		// A stale factory still lists the outputs as they were before an HDR toggle or a display change.
		if (!m_Impl->Factory || !m_Impl->Factory->IsCurrent())
		{
			SafeRelease(m_Impl->Factory);
			if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&m_Impl->Factory))))
				return info;
		}

		IDXGIOutput6* output = FindOutput(m_Impl->Factory, monitor);
		if (!output)
			return info;

		DXGI_OUTPUT_DESC1 desc = {};
		const HRESULT hr = output->GetDesc1(&desc);
		SafeRelease(output);
		if (FAILED(hr))
			return info;

		info.Known = true;
		info.HdrOn = desc.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
		info.Peak = desc.MaxLuminance;
		info.Min = desc.MinLuminance;
		info.FullFrame = desc.MaxFullFrameLuminance;
		info.SdrWhite = m_Impl->SdrWhite;
		return info;
	}

	bool DisplayHdrProbe::Changed(GLFWwindow* window)
	{
		HWND hwnd = window ? glfwGetWin32Window(window) : nullptr;
		if (!hwnd)
			return false;

		if (MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST) != m_Impl->Monitor)
			return true;
		if (m_Impl->Factory && !m_Impl->Factory->IsCurrent())
			return true;

		// Windows' SDR content brightness slider leaves the DXGI factory current, so it is read directly.
		const auto now = std::chrono::steady_clock::now();
		if (m_Impl->Target && now - m_Impl->LastSdrWhiteCheck >= std::chrono::seconds(1))
		{
			m_Impl->LastSdrWhiteCheck = now;
			return QuerySdrWhiteNits(*m_Impl->Target) != m_Impl->SdrWhite;
		}
		return false;
	}

}

#endif
