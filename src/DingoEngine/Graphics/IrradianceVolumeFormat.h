#pragma once
#include "DingoEngine/Graphics/HalfFloat.h"
#include "DingoEngine/Graphics/IrradianceVolume.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

// The .dgi v2 layout, little-endian. A 72-byte header (magic "DGI1", version, counts, local origin, spacing,
// SH order, channel count, section count, bake hash, CRC-32 of the whole file with this field zeroed, a reserved word), then
// the channel table (kind, direction: 16 B each), the section table (kind, reserved, offset, size: 24 B
// each) and the section payloads, each 4-byte aligned.
namespace Dingo::Internal
{

	// Per channel per probe: SH L2, nine rgb coefficients as 27 half floats plus one zero half, two per word.
	constexpr uint32_t k_DgiShCoefficients = 9;
	constexpr uint32_t k_DgiShWords = 14;
	static_assert(k_DgiShWords * 2 == k_DgiShCoefficients * 3 + 1);

	enum class DgiSection : uint32_t
	{
		ProbeState = 0,
		ChannelSh = 1,
		Visibility = 2,
		BakeSettings = 3
	};

	struct DgiExtraSection
	{
		uint32_t Kind = 0;
		std::vector<uint8_t> Payload;
	};

	inline uint32_t VisibilityTilesPerRow(uint32_t probes)
	{
		uint32_t tiles = 1;
		while (static_cast<uint64_t>(tiles) * tiles < probes)
			++tiles;
		return tiles;
	}

	// Tests use extra to write sections this version doesn't know.
	std::vector<uint8_t> EncodeIrradianceVolume(const IrradianceVolumeData& data, const std::vector<DgiExtraSection>& extra = {});
	std::optional<IrradianceVolumeData> DecodeIrradianceVolume(const uint8_t* bytes, size_t size, std::string* error = nullptr);

	// FloatToHalf clamps negatives to 0; SH coefficients and offsets are signed.
	inline uint16_t FloatToSignedHalf(float value)
	{
		return value < 0.0f ? static_cast<uint16_t>(0x8000u | FloatToHalf(-value)) : FloatToHalf(value);
	}

	inline uint32_t PackHalf2(float low, float high)
	{
		return static_cast<uint32_t>(FloatToSignedHalf(low)) | (static_cast<uint32_t>(FloatToSignedHalf(high)) << 16);
	}

	inline float UnpackHalfWord(uint32_t word, int index)
	{
		return HalfToFloat(static_cast<uint16_t>(index == 0 ? (word & 0xFFFFu) : (word >> 16)));
	}

}
