#pragma once
#include <glm/glm.hpp>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <vector>

namespace Dingo
{

	class GraphicsBuffer;
	class Texture;
	namespace Internal { struct IrradianceVolumeAccess; }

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
	/// Probe i is x + y * Counts.x + z * Counts.x * Counts.y. Every channel is SH L2 (nine coefficients) of irradiance / pi,
	/// already convolved, per unit of decoded light.
	struct IrradianceVolumeData
	{
		/// The only .dgi version Load reads and the one Save writes; an older bake has to be redone.
		static constexpr uint32_t k_Version = 2;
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
		/// Fourteen words per probe per channel, channel-major: 27 half floats, coefficients 0..8 as rgb
		/// (SH order l0; l1 m = -1, 0, 1; l2 m = -2..2), then one zero half; two per word with the first in the low half.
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

	/// How a scene lights with one irradiance volume; see Renderer3D::SubmitIrradianceVolume.
	struct GIVolumeSettings
	{
		float Intensity = 1.0f; ///< Multiplies all of the volume's light, 0 to 16.
		/// Metres a lookup moves along the surface normal before it samples, against leaks through
		/// thin walls; negative takes the bake's IrradianceVolumeData::NormalBias.
		float NormalBias = -1.0f;
		/// Metres a lookup moves towards the viewer before it samples; negative takes the bake's
		/// IrradianceVolumeData::ViewBias.
		float ViewBias = -1.0f;
		/// Where volumes overlap, the higher priority lights the point; at equal priority, the smaller volume.
		int32_t Priority = 0;
		/// Degrees a directional light may lie off the baked sun path and still bounce through the Sun
		/// channels, fading out at twice this. 0 takes half the angle between neighbouring sun keys,
		/// at least 5 degrees.
		float PathTolerance = 0.0f;
	};

	/// The GPU copy of an IrradianceVolumeData, which a Renderer3D scene lights with through
	/// Renderer3D::SubmitIrradianceVolume. The caller owns it; delete it before Renderer::Destroy, never
	/// between submitting it and that scene's EndScene, and not while a frame in flight still draws with it.
	class IrradianceVolume
	{
	public:
		/// Uploads `data`'s probes and visibility atlas (inside a frame into its command list, else
		/// at once or at the next frame's start). Returns nullptr (with an error) when there is no
		/// graphics device, as in a headless app, or `data` is not IsValid. The caller owns the result.
		[[nodiscard]] static IrradianceVolume* Create(const IrradianceVolumeData& data);

		/// Frees the GPU buffer and atlas.
		~IrradianceVolume();
		/// Not copyable: it owns GPU resources.
		IrradianceVolume(const IrradianceVolume&) = delete;
		/// Not copyable: it owns GPU resources.
		IrradianceVolume& operator=(const IrradianceVolume&) = delete;

		/// The data it was made from, without ChannelSh and Visibility, which live only on the GPU.
		const IrradianceVolumeData& GetData() const { return m_Data; }
		/// Never reused, unlike the address.
		uint64_t GetId() const { return m_Id; }
		/// Changes whenever the GPU data is replaced.
		uint64_t GetGeneration() const { return m_Generation; }

	private:
		IrradianceVolume() = default;
		bool Upload(const IrradianceVolumeData& data);

		friend struct Internal::IrradianceVolumeAccess;

	private:
		IrradianceVolumeData m_Data;
		GraphicsBuffer* m_Source = nullptr;
		Texture* m_Visibility = nullptr;
		uint64_t m_Id = 0;
		uint64_t m_Generation = 0;
	};

}
