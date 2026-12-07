#pragma once
#include "DingoEngine/Graphics/HdrOutputMath.h"
#include "DingoEngine/Graphics/Enums/TextureFormat.h"

#include <dxgi1_6.h>
#include <nvrhi/nvrhi.h>

#include <array>
#include <optional>

namespace Dingo::Internal
{

	struct DxgiOutput
	{
		DXGI_FORMAT Format = DXGI_FORMAT_R8G8B8A8_UNORM;
		DXGI_COLOR_SPACE_TYPE ColorSpace = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
		nvrhi::Format RhiFormat = nvrhi::Format::RGBA8_UNORM;
	};

	inline DxgiOutput GetDxgiOutput(HdrOutputFormat output)
	{
		switch (output)
		{
			case HdrOutputFormat::Hdr10: return { DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020, nvrhi::Format::R10G10B10A2_UNORM };
			case HdrOutputFormat::ScRgb: return { DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709, nvrhi::Format::RGBA16_FLOAT };
			case HdrOutputFormat::Sdr: break;
		}
		return {};
	}

	inline TextureFormat GetDxgiOutputTextureFormat(HdrOutputFormat output)
	{
		switch (output)
		{
			case HdrOutputFormat::Hdr10: return TextureFormat::Unknown;
			case HdrOutputFormat::ScRgb: return TextureFormat::RGBA16F;
			case HdrOutputFormat::Sdr: break;
		}
		return TextureFormat::RGBA8_UNORM;
	}

	// The output to try first while the display is in HDR mode. Whether the swap chain can present
	// it is only known after ResizeBuffers, so the order to try comes from GetDxgiOutputCandidates.
	inline HdrOutputFormat ChooseDxgiOutput(const HdrOutputSettings& request, const DisplayHdrInfo& display, bool canPresentHdr)
	{
		if (request.Mode == HdrOutputMode::Off || !canPresentHdr)
			return HdrOutputFormat::Sdr;
		return ChooseHdrOutput(request.Mode, display.Known && display.HdrOn, true, true);
	}

	inline std::array<HdrOutputFormat, 3> GetDxgiOutputCandidates(HdrOutputFormat wanted)
	{
		switch (wanted)
		{
			case HdrOutputFormat::Hdr10: return { HdrOutputFormat::Hdr10, HdrOutputFormat::ScRgb, HdrOutputFormat::Sdr };
			case HdrOutputFormat::ScRgb: return { HdrOutputFormat::ScRgb, HdrOutputFormat::Hdr10, HdrOutputFormat::Sdr };
			case HdrOutputFormat::Sdr: break;
		}
		return { HdrOutputFormat::Sdr, HdrOutputFormat::Sdr, HdrOutputFormat::Sdr };
	}

	inline bool SameDisplay(const DisplayHdrInfo& a, const DisplayHdrInfo& b)
	{
		return a.Known == b.Known && a.HdrOn == b.HdrOn && a.Peak == b.Peak && a.Min == b.Min && a.FullFrame == b.FullFrame && a.SdrWhite == b.SdrWhite;
	}

	inline bool CanPresentColorSpace(IDXGISwapChain3* swapChain, DXGI_COLOR_SPACE_TYPE colorSpace)
	{
		UINT support = 0;
		return SUCCEEDED(swapChain->CheckColorSpaceSupport(colorSpace, &support)) && (support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT);
	}

	// Sends HDR10 metadata in HDR and clears it in SDR; skips a send whose values match the last one.
	inline void UpdateDxgiHdrMetadata(IDXGISwapChain4* swapChain, HdrOutputFormat output, const HdrNits& nits, const DisplayHdrInfo& display,
		std::optional<std::array<float, 4>>& lastKey)
	{
		if (!swapChain)
			return;

		if (output == HdrOutputFormat::Sdr)
		{
			if (lastKey)
				swapChain->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_NONE, 0, nullptr);
			lastKey.reset();
			return;
		}

		const std::array<float, 4> key = { nits.Peak, nits.PaperWhite, display.Min, display.FullFrame };
		if (lastKey == key)
			return;
		lastKey = key;

		auto chromaticity = [](float value) { return static_cast<UINT16>(value * 50000.0f + 0.5f); };
		const float fullFrame = display.FullFrame > 0.0f ? (std::min)(display.FullFrame, nits.Peak) : nits.Peak;

		DXGI_HDR_METADATA_HDR10 metadata = {};
		metadata.RedPrimary[0] = chromaticity(0.708f);
		metadata.RedPrimary[1] = chromaticity(0.292f);
		metadata.GreenPrimary[0] = chromaticity(0.170f);
		metadata.GreenPrimary[1] = chromaticity(0.797f);
		metadata.BluePrimary[0] = chromaticity(0.131f);
		metadata.BluePrimary[1] = chromaticity(0.046f);
		metadata.WhitePoint[0] = chromaticity(0.3127f);
		metadata.WhitePoint[1] = chromaticity(0.3290f);
		metadata.MaxMasteringLuminance = static_cast<UINT>(nits.Peak * 10000.0f + 0.5f);
		metadata.MinMasteringLuminance = static_cast<UINT>((std::max)(display.Min, 0.0f) * 10000.0f + 0.5f);
		metadata.MaxContentLightLevel = static_cast<UINT16>(nits.Peak + 0.5f);
		metadata.MaxFrameAverageLightLevel = static_cast<UINT16>(fullFrame + 0.5f);
		swapChain->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_HDR10, sizeof(metadata), &metadata);
	}

}
