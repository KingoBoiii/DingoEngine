#include <doctest/doctest.h>

#include "DingoEngine/Asset/AssetTypes.h"
#include "DingoEngine/Core/Crc32.h"
#include "DingoEngine/Graphics/GIBaker.h"
#include "DingoEngine/Graphics/IrradianceVolumeFormat.h"

#include <cstring>
#include <filesystem>
#include <random>
#include <string>
#include <vector>

using namespace Dingo;
using namespace Dingo::Internal;

namespace
{
	IrradianceVolumeData SampleData()
	{
		GI::BakeInput input;
		input.Size = glm::vec3(2.0f, 1.0f, 1.0f);
		input.Spacing = glm::vec3(1.0f);
		input.Settings.RaysPerProbe = 32;
		input.Settings.Bounces = 1;
		input.Settings.Seed = 3;
		input.Settings.SunDirections = { glm::vec3(0.0f, -1.0f, 0.0f) };
		GI::BakeMesh floor;
		floor.Positions = { { -3.0f, -1.0f, -3.0f }, { -3.0f, -1.0f, 3.0f }, { 3.0f, -1.0f, 3.0f }, { 3.0f, -1.0f, -3.0f } };
		floor.Indices = { 0, 1, 2, 0, 2, 3 };
		input.Meshes.push_back(floor);
		GI::Baker baker;
		REQUIRE(baker.Begin(input));
		baker.Run();
		REQUIRE(baker.IsDone());
		return baker.GetResult();
	}

	void Recrc(std::vector<uint8_t>& bytes)
	{
		std::memset(bytes.data() + 64, 0, 4);
		const uint32_t crc = Crc32(bytes.data(), bytes.size());
		std::memcpy(bytes.data() + 64, &crc, 4);
	}

	bool SameData(const IrradianceVolumeData& a, const IrradianceVolumeData& b)
	{
		if (a.Channels.size() != b.Channels.size())
			return false;
		for (size_t i = 0; i < a.Channels.size(); ++i)
			if (a.Channels[i].Kind != b.Channels[i].Kind || a.Channels[i].Direction != b.Channels[i].Direction)
				return false;
		return a.Counts == b.Counts && a.LocalOrigin == b.LocalOrigin && a.Spacing == b.Spacing && a.BakeHash == b.BakeHash
			&& a.ProbeState == b.ProbeState && a.ChannelSh == b.ChannelSh && a.VisibilityTilesPerRow == b.VisibilityTilesPerRow
			&& a.Visibility == b.Visibility && a.Bake.RaysPerProbe == b.Bake.RaysPerProbe && a.Bake.Bounces == b.Bake.Bounces
			&& a.Bake.Seed == b.Bake.Seed && a.Bake.SunDirections == b.Bake.SunDirections
			&& a.NormalBias == b.NormalBias && a.ViewBias == b.ViewBias;
	}
}

TEST_CASE(".dgi: encode, decode and encode again gives the same bytes")
{
	const IrradianceVolumeData data = SampleData();
	REQUIRE(data.IsValid());
	const std::vector<uint8_t> first = EncodeIrradianceVolume(data);
	CHECK(std::memcmp(first.data(), "DGI1", 4) == 0);
	std::string error;
	const std::optional<IrradianceVolumeData> decoded = DecodeIrradianceVolume(first.data(), first.size(), &error);
	REQUIRE_MESSAGE(decoded.has_value(), error);
	CHECK(SameData(data, *decoded));
	CHECK(EncodeIrradianceVolume(*decoded) == first);
}

TEST_CASE(".dgi: Save and Load through a file")
{
	const IrradianceVolumeData data = SampleData();
	const std::filesystem::path path = std::filesystem::temp_directory_path()
		/ ("DingoUnitTests-gi-" + std::to_string(std::random_device()()) + ".dgi");
	REQUIRE(data.Save(path));
	const std::optional<IrradianceVolumeData> loaded = IrradianceVolumeData::Load(path);
	std::error_code ignored;
	std::filesystem::remove(path, ignored);
	REQUIRE(loaded.has_value());
	CHECK(SameData(data, *loaded));
}

TEST_CASE(".dgi: an unknown section is skipped")
{
	const IrradianceVolumeData data = SampleData();
	const std::vector<uint8_t> bytes = EncodeIrradianceVolume(data, { DgiExtraSection{ 99, { 1, 2, 3, 4, 5 } } });
	const std::optional<IrradianceVolumeData> decoded = DecodeIrradianceVolume(bytes.data(), bytes.size());
	REQUIRE(decoded.has_value());
	CHECK(SameData(data, *decoded));
}

TEST_CASE(".dgi: a newer or older version, an L1 file, a bad CRC and a truncated file are refused")
{
	const std::vector<uint8_t> good = EncodeIrradianceVolume(SampleData());
	std::string error;

	std::vector<uint8_t> newer = good;
	const uint32_t version = IrradianceVolumeData::k_Version + 1;
	std::memcpy(newer.data() + 4, &version, 4);
	Recrc(newer);
	CHECK_FALSE(DecodeIrradianceVolume(newer.data(), newer.size(), &error).has_value());
	CHECK(error.find("newer") != std::string::npos);

	std::vector<uint8_t> older = good;
	const uint32_t oldVersion = 1;
	std::memcpy(older.data() + 4, &oldVersion, 4);
	Recrc(older);
	CHECK_FALSE(DecodeIrradianceVolume(older.data(), older.size(), &error).has_value());
	CHECK(error.find("rebake") != std::string::npos);

	std::vector<uint8_t> l1 = good;
	const uint32_t shOrder = 1;
	std::memcpy(l1.data() + 44, &shOrder, 4);
	Recrc(l1);
	CHECK_FALSE(DecodeIrradianceVolume(l1.data(), l1.size(), &error).has_value());
	CHECK(error.find("SH order") != std::string::npos);

	std::vector<uint8_t> corrupt = good;
	corrupt[corrupt.size() / 2] ^= 0x40;
	CHECK_FALSE(DecodeIrradianceVolume(corrupt.data(), corrupt.size(), &error).has_value());
	CHECK(error.find("CRC") != std::string::npos);

	std::vector<uint8_t> truncated(good.begin(), good.begin() + static_cast<std::ptrdiff_t>(good.size() - 8));
	Recrc(truncated);
	CHECK_FALSE(DecodeIrradianceVolume(truncated.data(), truncated.size(), &error).has_value());

	CHECK_FALSE(DecodeIrradianceVolume(good.data(), 10, &error).has_value());
}

TEST_CASE(".dgi maps to the IrradianceVolume asset type in any case, and it has a name")
{
	CHECK(AssetTypeFromExtension(".dgi") == AssetType::IrradianceVolume);
	CHECK(AssetTypeFromExtension(".DGI") == AssetType::IrradianceVolume);
	CHECK(std::string(ToString(AssetType::IrradianceVolume)) == "IrradianceVolume");
}
