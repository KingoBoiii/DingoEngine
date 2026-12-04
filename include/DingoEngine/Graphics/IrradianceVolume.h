#pragma once
#include <glm/glm.hpp>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <vector>

namespace Dingo
{

	/// How a GI volume is baked. Stored in the .dgi so a later bake can repeat it.
	struct GIBakeSettings
	{
		uint32_t RaysPerProbe = 256; ///< Rays traced from each probe, 16 to 4096.
		uint32_t Bounces = 3; ///< Indirect bounces after the direct one, 0 to 8.
		uint32_t SunAngles = 8; ///< Sun keys taken from a day/night path when SunDirections is empty, 1 to 16.
		uint32_t Seed = 0; ///< Seeds every probe's ray rotation; the same seed gives the same bake.
		bool IncludeEmissive = true; ///< Bake emissive surfaces into the Static channel.
		/// World-space directions the sun's light travels, one Sun channel each in path order (at most 16).
		std::vector<glm::vec3> SunDirections;
	};

	/// What a channel of an irradiance volume responds to.
	enum class GIChannelKind : uint32_t
	{
		Sky = 0, ///< A uniform sky of radiance 1, scaled at runtime by the live sky.
		Static = 1, ///< Emissive surfaces at their baked strength.
		Sun = 2 ///< Bounce light from a directional light of decoded colour 1 travelling along Direction.
	};

	/// One channel of an irradiance volume.
	struct GIChannel
	{
		GIChannelKind Kind = GIChannelKind::Sky; ///< What the channel responds to.
		glm::vec3 Direction{ 0.0f }; ///< For a Sun channel, the direction its light travels; zero otherwise.
	};

	/// A baked grid of irradiance probes, as stored in a .dgi file. Positions are relative to the
	/// volume's entity; probe (x, y, z) sits at LocalOrigin + (x, y, z) * Spacing plus its offset.
	/// Probe i is x + y * Counts.x + z * Counts.x * Counts.y. Every channel is SH L1 of irradiance / pi,
	/// already convolved, per unit of decoded light.
	struct IrradianceVolumeData
	{
		/// The highest .dgi version Load reads and the one Save writes.
		static constexpr uint32_t k_Version = 1;
		/// The most probes one volume may hold.
		static constexpr uint32_t k_MaxProbes = 65536;
		/// The most Sun channels one volume may hold.
		static constexpr uint32_t k_MaxSunChannels = 16;
		/// Edge of one probe's visibility tile in texels: 8 x 8 octahedral texels and a 1-texel border.
		static constexpr uint32_t k_VisibilityTileSize = 10;

		glm::uvec3 Counts{ 0u }; ///< Probes along each axis.
		glm::vec3 LocalOrigin{ 0.0f }; ///< Position of probe (0, 0, 0) before its offset.
		glm::vec3 Spacing{ 1.0f }; ///< Distance between neighbouring probes along each axis.
		std::vector<GIChannel> Channels; ///< The channels, in the order of ChannelSh.
		uint64_t BakeHash = 0; ///< Hash of the volume, settings and geometry the bake saw.
		GIBakeSettings Bake; ///< The settings the bake used.
		float NormalBias = 0.0f; ///< Metres along the surface normal the bake offset its bounce lookups; the runtime default.
		float ViewBias = 0.0f; ///< Metres towards the viewer the bake offset its bounce lookups; the runtime default.

		/// Four half floats per probe: offset x, y, z, then sky visibility in [0, 1] or -1 for an inactive probe.
		std::vector<uint16_t> ProbeState;
		/// Six words per probe per channel, channel-major: 12 half floats, coefficients 0..3 as rgb,
		/// two per word with the first in the low half.
		std::vector<uint32_t> ChannelSh;
		/// Probe tiles per row of the visibility atlas: ceil(sqrt(probe count)), so a full volume fits a 2560-texel square.
		uint32_t VisibilityTilesPerRow = 0;
		/// RG half-float atlas, rows first: per probe a tile of (mean distance, mean squared distance)
		/// towards each direction. Probe i's tile is at column i % VisibilityTilesPerRow, row i / VisibilityTilesPerRow.
		std::vector<uint16_t> Visibility;

		/// Counts.x * Counts.y * Counts.z.
		uint32_t GetProbeCount() const { return Counts.x * Counts.y * Counts.z; }
		/// See BakeHash.
		uint64_t GetBakeHash() const { return BakeHash; }
		/// Visibility atlas width in texels.
		uint32_t GetVisibilityWidth() const { return VisibilityTilesPerRow * k_VisibilityTileSize; }
		/// Visibility atlas height in texels.
		uint32_t GetVisibilityHeight() const;
		/// True when the grid is finite, the channels are Sky, Static, then up to k_MaxSunChannels Sun
		/// channels with unit directions, and every array has the size the counts and channels call for.
		bool IsValid() const;

		/// Reads a .dgi through the VirtualFileSystem. nullopt (logged) when it is missing, corrupt,
		/// or from a newer version. Sections it doesn't know are skipped.
		static std::optional<IrradianceVolumeData> Load(const std::filesystem::path& path);
		/// Writes a .dgi atomically, creating its directory. The same data always gives the same bytes.
		/// False (logged) on failure.
		bool Save(const std::filesystem::path& path) const;
	};

}
