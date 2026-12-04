#include "depch.h"
#include "DingoEngine/Graphics/IrradianceVolume.h"
#include "DingoEngine/Core/Crc32.h"
#include "DingoEngine/Core/FileSystem.h"
#include "DingoEngine/Core/IO.h"
#include "DingoEngine/Core/PathText.h"
#include "DingoEngine/Graphics/IrradianceVolumeFormat.h"

#include <cmath>
#include <cstring>
#include <string_view>

namespace Dingo
{

	namespace
	{
		constexpr char k_Magic[4] = { 'D', 'G', 'I', '1' };
		constexpr size_t k_HeaderSize = 72;
		constexpr size_t k_CrcOffset = 64;
		constexpr size_t k_ChannelEntrySize = 16;
		constexpr size_t k_SectionEntrySize = 24;
		constexpr uint32_t k_MaxChannels = 2 + IrradianceVolumeData::k_MaxSunChannels;

		class ByteWriter
		{
		public:
			template <typename T>
			void Put(const T& value)
			{
				const size_t at = m_Bytes.size();
				m_Bytes.resize(at + sizeof(T));
				std::memcpy(m_Bytes.data() + at, &value, sizeof(T));
			}

			void PutBytes(const void* data, size_t size)
			{
				const size_t at = m_Bytes.size();
				m_Bytes.resize(at + size);
				if (size > 0)
					std::memcpy(m_Bytes.data() + at, data, size);
			}

			void Align4()
			{
				while (m_Bytes.size() % 4 != 0)
					m_Bytes.push_back(0);
			}

			std::vector<uint8_t>& Bytes() { return m_Bytes; }

		private:
			std::vector<uint8_t> m_Bytes;
		};

		class ByteReader
		{
		public:
			ByteReader(const uint8_t* bytes, size_t size)
				: m_Bytes(bytes), m_Size(size)
			{
			}

			template <typename T>
			bool Get(T& value)
			{
				if (m_At > m_Size || m_Size - m_At < sizeof(T))
					return false;
				std::memcpy(&value, m_Bytes + m_At, sizeof(T));
				m_At += sizeof(T);
				return true;
			}

			bool GetBytes(void* out, size_t size)
			{
				if (m_At > m_Size || m_Size - m_At < size)
					return false;
				if (size > 0)
					std::memcpy(out, m_Bytes + m_At, size);
				m_At += size;
				return true;
			}

			size_t Remaining() const { return m_Size - m_At; }

		private:
			const uint8_t* m_Bytes;
			size_t m_Size;
			size_t m_At = 0;
		};

		std::vector<uint8_t> ProbeStatePayload(const IrradianceVolumeData& data)
		{
			ByteWriter writer;
			writer.PutBytes(data.ProbeState.data(), data.ProbeState.size() * sizeof(uint16_t));
			return std::move(writer.Bytes());
		}

		std::vector<uint8_t> ChannelShPayload(const IrradianceVolumeData& data)
		{
			ByteWriter writer;
			writer.PutBytes(data.ChannelSh.data(), data.ChannelSh.size() * sizeof(uint32_t));
			return std::move(writer.Bytes());
		}

		std::vector<uint8_t> VisibilityPayload(const IrradianceVolumeData& data)
		{
			ByteWriter writer;
			writer.Put(data.VisibilityTilesPerRow);
			writer.Put(data.GetVisibilityWidth());
			writer.Put(data.GetVisibilityHeight());
			writer.PutBytes(data.Visibility.data(), data.Visibility.size() * sizeof(uint16_t));
			writer.Align4();
			return std::move(writer.Bytes());
		}

		std::vector<uint8_t> BakeSettingsPayload(const IrradianceVolumeData& data)
		{
			const GIBakeSettings& bake = data.Bake;
			ByteWriter writer;
			writer.Put(bake.RaysPerProbe);
			writer.Put(bake.Bounces);
			writer.Put(bake.SunAngles);
			writer.Put(bake.Seed);
			writer.Put(static_cast<uint32_t>(bake.IncludeEmissive ? 1u : 0u));
			writer.Put(static_cast<uint32_t>(bake.SunDirections.size()));
			for (const glm::vec3& direction : bake.SunDirections)
			{
				writer.Put(direction.x);
				writer.Put(direction.y);
				writer.Put(direction.z);
			}
			writer.Put(data.NormalBias);
			writer.Put(data.ViewBias);
			return std::move(writer.Bytes());
		}

		std::nullopt_t Fail(std::string* error, std::string_view message)
		{
			if (error)
				*error = message;
			return std::nullopt;
		}

		bool ReadBakeSettings(const uint8_t* bytes, size_t size, IrradianceVolumeData& data)
		{
			GIBakeSettings& bake = data.Bake;
			ByteReader reader(bytes, size);
			uint32_t includeEmissive = 0;
			uint32_t directionCount = 0;
			if (!reader.Get(bake.RaysPerProbe) || !reader.Get(bake.Bounces) || !reader.Get(bake.SunAngles) || !reader.Get(bake.Seed)
				|| !reader.Get(includeEmissive) || !reader.Get(directionCount))
				return false;
			if (directionCount > reader.Remaining() / 12)
				return false;
			bake.IncludeEmissive = includeEmissive != 0;
			bake.SunDirections.resize(directionCount);
			for (glm::vec3& direction : bake.SunDirections)
				if (!reader.Get(direction.x) || !reader.Get(direction.y) || !reader.Get(direction.z))
					return false;
			return reader.Get(data.NormalBias) && reader.Get(data.ViewBias) && std::isfinite(data.NormalBias) && std::isfinite(data.ViewBias);
		}

		bool IsFinite(const glm::vec3& v)
		{
			return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
		}
	}

	uint32_t IrradianceVolumeData::GetVisibilityHeight() const
	{
		if (VisibilityTilesPerRow == 0)
			return 0;
		return (GetProbeCount() + VisibilityTilesPerRow - 1) / VisibilityTilesPerRow * k_VisibilityTileSize;
	}

	bool IrradianceVolumeData::IsValid() const
	{
		const uint64_t probes = static_cast<uint64_t>(Counts.x) * Counts.y * Counts.z;
		if (probes == 0 || probes > k_MaxProbes || Channels.size() < 2 || Channels.size() > k_MaxChannels)
			return false;
		if (!IsFinite(LocalOrigin) || !IsFinite(Spacing) || !(Spacing.x > 0.0f && Spacing.y > 0.0f && Spacing.z > 0.0f))
			return false;
		if (Channels[0].Kind != GIChannelKind::Sky || Channels[1].Kind != GIChannelKind::Static)
			return false;
		for (size_t i = 2; i < Channels.size(); ++i)
		{
			const glm::vec3& direction = Channels[i].Direction;
			if (Channels[i].Kind != GIChannelKind::Sun || !IsFinite(direction) || std::abs(glm::length(direction) - 1.0f) > 1e-3f)
				return false;
		}
		if (VisibilityTilesPerRow != Internal::VisibilityTilesPerRow(static_cast<uint32_t>(probes)))
			return false;
		return ProbeState.size() == probes * 4
			&& ChannelSh.size() == probes * Channels.size() * Internal::k_DgiShWords
			&& Visibility.size() == static_cast<size_t>(GetVisibilityWidth()) * GetVisibilityHeight() * 2;
	}

	std::optional<IrradianceVolumeData> IrradianceVolumeData::Load(const std::filesystem::path& path)
	{
		const std::optional<std::vector<uint8_t>> bytes = FileSystem::ReadFileBytes(path);
		if (!bytes)
		{
			DE_CORE_WARN("IrradianceVolumeData: can't read '{}'", Internal::PathToUtf8(path));
			return std::nullopt;
		}
		std::string error;
		std::optional<IrradianceVolumeData> data = Internal::DecodeIrradianceVolume(bytes->data(), bytes->size(), &error);
		if (!data)
			DE_CORE_WARN("IrradianceVolumeData: '{}' {}", Internal::PathToUtf8(path), error);
		return data;
	}

	bool IrradianceVolumeData::Save(const std::filesystem::path& path) const
	{
		if (!IsValid())
		{
			DE_CORE_ERROR("IrradianceVolumeData: not saving '{}', its arrays don't match its counts", Internal::PathToUtf8(path));
			return false;
		}
		const std::vector<uint8_t> bytes = Internal::EncodeIrradianceVolume(*this);
		return IO::WriteFileAtomic(path, std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
	}

	namespace Internal
	{

		std::vector<uint8_t> EncodeIrradianceVolume(const IrradianceVolumeData& data, const std::vector<DgiExtraSection>& extra)
		{
			std::vector<std::pair<uint32_t, std::vector<uint8_t>>> sections;
			sections.emplace_back(static_cast<uint32_t>(DgiSection::ProbeState), ProbeStatePayload(data));
			sections.emplace_back(static_cast<uint32_t>(DgiSection::ChannelSh), ChannelShPayload(data));
			sections.emplace_back(static_cast<uint32_t>(DgiSection::Visibility), VisibilityPayload(data));
			sections.emplace_back(static_cast<uint32_t>(DgiSection::BakeSettings), BakeSettingsPayload(data));
			for (const DgiExtraSection& section : extra)
				sections.emplace_back(section.Kind, section.Payload);

			ByteWriter writer;
			writer.PutBytes(k_Magic, sizeof(k_Magic));
			writer.Put(IrradianceVolumeData::k_Version);
			writer.Put(data.Counts.x);
			writer.Put(data.Counts.y);
			writer.Put(data.Counts.z);
			writer.Put(data.LocalOrigin.x);
			writer.Put(data.LocalOrigin.y);
			writer.Put(data.LocalOrigin.z);
			writer.Put(data.Spacing.x);
			writer.Put(data.Spacing.y);
			writer.Put(data.Spacing.z);
			writer.Put(static_cast<uint32_t>(2));
			writer.Put(static_cast<uint32_t>(data.Channels.size()));
			writer.Put(static_cast<uint32_t>(sections.size()));
			writer.Put(data.BakeHash);
			writer.Put(static_cast<uint32_t>(0));
			writer.Put(static_cast<uint32_t>(0));

			for (const GIChannel& channel : data.Channels)
			{
				writer.Put(static_cast<uint32_t>(channel.Kind));
				writer.Put(channel.Direction.x);
				writer.Put(channel.Direction.y);
				writer.Put(channel.Direction.z);
			}

			uint64_t offset = k_HeaderSize + data.Channels.size() * k_ChannelEntrySize + sections.size() * k_SectionEntrySize;
			for (const auto& [kind, payload] : sections)
			{
				writer.Put(kind);
				writer.Put(static_cast<uint32_t>(0));
				writer.Put(offset);
				writer.Put(static_cast<uint64_t>(payload.size()));
				offset += (payload.size() + 3) & ~static_cast<uint64_t>(3);
			}
			for (const auto& [kind, payload] : sections)
			{
				writer.PutBytes(payload.data(), payload.size());
				writer.Align4();
			}

			std::vector<uint8_t>& bytes = writer.Bytes();
			const uint32_t crc = Crc32(bytes.data(), bytes.size());
			std::memcpy(bytes.data() + k_CrcOffset, &crc, sizeof(crc));
			return std::move(bytes);
		}

		std::optional<IrradianceVolumeData> DecodeIrradianceVolume(const uint8_t* bytes, size_t size, std::string* error)
		{
			if (size < k_HeaderSize || std::memcmp(bytes, k_Magic, sizeof(k_Magic)) != 0)
				return Fail(error, "is not a .dgi file");

			ByteReader reader(bytes, size);
			char magic[4];
			uint32_t version = 0, shOrder = 0, channelCount = 0, sectionCount = 0, crc = 0, reserved = 0;
			IrradianceVolumeData data;
			reader.GetBytes(magic, sizeof(magic));
			reader.Get(version);
			if (version == 0)
				return Fail(error, "has version 0");
			if (version > IrradianceVolumeData::k_Version)
				return Fail(error, "is from a newer engine (version " + std::to_string(version) + ")");
			if (version < IrradianceVolumeData::k_Version)
				return Fail(error, "is a version " + std::to_string(version) + " bake; rebake it");
			reader.Get(data.Counts.x);
			reader.Get(data.Counts.y);
			reader.Get(data.Counts.z);
			reader.Get(data.LocalOrigin.x);
			reader.Get(data.LocalOrigin.y);
			reader.Get(data.LocalOrigin.z);
			reader.Get(data.Spacing.x);
			reader.Get(data.Spacing.y);
			reader.Get(data.Spacing.z);
			reader.Get(shOrder);
			reader.Get(channelCount);
			reader.Get(sectionCount);
			reader.Get(data.BakeHash);
			reader.Get(crc);
			reader.Get(reserved);

			const uint8_t zero[4] = {};
			uint32_t actual = Crc32(bytes, k_CrcOffset);
			actual = Crc32(zero, sizeof(zero), actual);
			actual = Crc32(bytes + k_CrcOffset + 4, size - k_CrcOffset - 4, actual);
			if (actual != crc)
				return Fail(error, "is corrupt (CRC mismatch)");
			if (shOrder != 2)
				return Fail(error, "has SH order " + std::to_string(shOrder) + ", only 2 is supported");
			if (channelCount == 0 || channelCount > k_MaxChannels)
				return Fail(error, "has a bad channel count");
			if (sectionCount > reader.Remaining() / k_SectionEntrySize)
				return Fail(error, "has a bad section count");

			data.Channels.resize(channelCount);
			for (GIChannel& channel : data.Channels)
			{
				uint32_t kind = 0;
				if (!reader.Get(kind) || !reader.Get(channel.Direction.x) || !reader.Get(channel.Direction.y) || !reader.Get(channel.Direction.z))
					return Fail(error, "is truncated");
				if (kind > static_cast<uint32_t>(GIChannelKind::Sun))
					return Fail(error, "has an unknown channel kind");
				channel.Kind = static_cast<GIChannelKind>(kind);
			}

			const uint64_t probes = static_cast<uint64_t>(data.Counts.x) * data.Counts.y * data.Counts.z;
			if (probes == 0 || probes > IrradianceVolumeData::k_MaxProbes)
				return Fail(error, "has a bad probe count");

			bool haveState = false, haveSh = false, haveVisibility = false;
			for (uint32_t i = 0; i < sectionCount; ++i)
			{
				uint32_t kind = 0, sectionReserved = 0;
				uint64_t offset = 0, length = 0;
				if (!reader.Get(kind) || !reader.Get(sectionReserved) || !reader.Get(offset) || !reader.Get(length))
					return Fail(error, "is truncated");
				if (offset > size || length > size - offset)
					return Fail(error, "has a section past its end");
				const uint8_t* payload = bytes + offset;

				switch (static_cast<DgiSection>(kind))
				{
				case DgiSection::ProbeState:
					if (length != probes * 4 * sizeof(uint16_t))
						return Fail(error, "has a bad probe state section");
					data.ProbeState.resize(probes * 4);
					std::memcpy(data.ProbeState.data(), payload, length);
					haveState = true;
					break;
				case DgiSection::ChannelSh:
					if (length != probes * channelCount * k_DgiShWords * sizeof(uint32_t))
						return Fail(error, "has a bad channel section");
					data.ChannelSh.resize(probes * channelCount * k_DgiShWords);
					std::memcpy(data.ChannelSh.data(), payload, length);
					haveSh = true;
					break;
				case DgiSection::Visibility:
				{
					ByteReader section(payload, length);
					uint32_t width = 0, height = 0;
					if (!section.Get(data.VisibilityTilesPerRow) || !section.Get(width) || !section.Get(height)
						|| data.VisibilityTilesPerRow != VisibilityTilesPerRow(static_cast<uint32_t>(probes))
						|| width != data.GetVisibilityWidth() || height != data.GetVisibilityHeight())
						return Fail(error, "has a bad visibility section");
					data.Visibility.resize(static_cast<size_t>(width) * height * 2);
					if (!section.GetBytes(data.Visibility.data(), data.Visibility.size() * sizeof(uint16_t)))
						return Fail(error, "has a truncated visibility section");
					haveVisibility = true;
					break;
				}
				case DgiSection::BakeSettings:
					if (!ReadBakeSettings(payload, length, data))
						return Fail(error, "has a bad bake settings section");
					break;
				default:
					break;
				}
			}

			if (!haveState || !haveSh || !haveVisibility)
				return Fail(error, "is missing a section");
			if (!data.IsValid())
				return Fail(error, "has a bad grid or channel table");
			return data;
		}

	}

}
