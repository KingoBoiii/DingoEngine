#pragma once
#include "Defs/BuildDefs.h"
#include "Defs/CropDefs.h"
#include "Defs/ItemDefs.h"
#include "Defs/VillagerDefs.h"
#include "GameTuning.h"
#include "Placing/BuildController.h"
#include "Save/SaveGame.h"
#include "Sim/SimTypes.h"
#include "World/GridRules.h"
#include "World/TileGrid.h"

#include <DingoNet/Bytes.h>
#include <DingoNet/Messages.h>

#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace Dingo
{

	// Hearthvale's co-op wire, ids 0x40-0x4A (the Replicator owns 0xE0-0xE7). Reliable messages stay under
	// COOP_CHUNK_BYTES; the start save is split to fit. Deltas, digests and packs go through the NetScene's ordered
	// sends, so a late joiner gets them only after its snapshot.
	// Bump when a message's layout or ordering changes: a peer on another one is turned away.
	inline constexpr uint16_t COOP_PROTOCOL = 2;
	inline constexpr size_t COOP_CHUNK_BYTES = 60000;
	inline constexpr uint16_t COOP_MAX_START_CHUNKS = 16;

	namespace CoopWire
	{
		inline void WriteBlob(Net::ByteWriter& writer, const std::string& blob)
		{
			writer.U32(static_cast<uint32_t>(blob.size()));
			for (const char c : blob)
				writer.U8(static_cast<uint8_t>(c));
		}

		inline bool ReadBlob(Net::ByteReader& reader, std::string& blob)
		{
			const uint32_t size = reader.U32();
			if (!reader.Ok() || size > reader.Remaining())
				return false;
			blob.resize(size);
			for (uint32_t i = 0; i < size; ++i)
				blob[i] = static_cast<char>(reader.U8());
			return reader.Ok();
		}

		inline bool Finite(float value) { return std::isfinite(value); }

		inline bool InWorld(float value)
		{
			constexpr float LIMIT = static_cast<float>(VALLEY_SIZE) * TILE_SIZE + 8.0f;
			return std::isfinite(value) && std::fabs(value) <= LIMIT;
		}
	}

	struct StartChunkMsg
	{
		static constexpr uint8_t Id = 0x40;
		static constexpr Net::Direction Dir = Net::Direction::ToClients;
		static constexpr Net::Delivery Send = Net::Delivery::Reliable;
		static constexpr const char* Name = "CoopStartChunk";

		uint16_t Index = 0;
		uint16_t Count = 0;
		std::string Blob;

		void Write(Net::ByteWriter& writer) const
		{
			writer.U16(Index);
			writer.U16(Count);
			CoopWire::WriteBlob(writer, Blob);
		}
		bool Read(Net::ByteReader& reader)
		{
			Index = reader.U16();
			Count = reader.U16();
			return CoopWire::ReadBlob(reader, Blob) && Count > 0 && Count <= COOP_MAX_START_CHUNKS && Index < Count && Blob.size() <= COOP_CHUNK_BYTES;
		}
	};

	struct ReadyMsg
	{
		static constexpr uint8_t Id = 0x41;
		static constexpr Net::Direction Dir = Net::Direction::ToHost;
		static constexpr Net::Delivery Send = Net::Delivery::Reliable;
		static constexpr const char* Name = "CoopReady";

		void Write(Net::ByteWriter&) const {}
		bool Read(Net::ByteReader&) { return true; }
	};

	struct ActionCmdMsg
	{
		static constexpr uint8_t Id = 0x42;
		static constexpr Net::Direction Dir = Net::Direction::ToHost;
		static constexpr Net::Delivery Send = Net::Delivery::Reliable;
		static constexpr const char* Name = "CoopActionCmd";

		static constexpr uint8_t USE = 1;
		static constexpr uint8_t INTERACT = 2;
		static constexpr uint8_t USE_HELD = 4;

		AimInput Aim;
		uint8_t Pulses = 0;
		BuildMode Mode = BuildMode::Tools;
		BuildId Buildable = BuildId::Count;
		uint8_t Rotation = 0;
		// CropId::Count when no seed is chosen.
		CropId Seed = CropId::Count;
		uint8_t Selected = 0;
		bool HoldToPlace = false;

		void Write(Net::ByteWriter& writer) const
		{
			writer.F32(Aim.Feet.x);
			writer.F32(Aim.Feet.y);
			writer.F32(Aim.Yaw);
			writer.U8(Aim.HasMouse ? 1 : 0);
			writer.F32(Aim.MouseGround.x);
			writer.F32(Aim.MouseGround.y);
			writer.U8(Pulses);
			writer.U8(static_cast<uint8_t>(Mode));
			writer.U8(static_cast<uint8_t>(Buildable));
			writer.U8(Rotation);
			writer.U8(static_cast<uint8_t>(Seed));
			writer.U8(Selected);
			writer.U8(HoldToPlace ? 1 : 0);
		}
		bool Read(Net::ByteReader& reader)
		{
			Aim.Feet.x = reader.F32();
			Aim.Feet.y = reader.F32();
			Aim.Yaw = reader.F32();
			Aim.HasMouse = reader.U8() != 0;
			Aim.MouseGround.x = reader.F32();
			Aim.MouseGround.y = reader.F32();
			Pulses = reader.U8();
			const uint8_t mode = reader.U8();
			const uint8_t buildable = reader.U8();
			Rotation = reader.U8();
			const uint8_t seed = reader.U8();
			Selected = reader.U8();
			HoldToPlace = reader.U8() != 0;
			if (mode > static_cast<uint8_t>(BuildMode::Build) || buildable >= BUILD_COUNT || Rotation > 3 || seed > CROP_COUNT || Selected >= HOTBAR_SLOTS)
				return false;
			Mode = static_cast<BuildMode>(mode);
			Buildable = static_cast<BuildId>(buildable);
			Seed = static_cast<CropId>(seed);
			return CoopWire::InWorld(Aim.Feet.x) && CoopWire::InWorld(Aim.Feet.y) && CoopWire::Finite(Aim.Yaw)
				&& CoopWire::InWorld(Aim.MouseGround.x) && CoopWire::InWorld(Aim.MouseGround.y);
		}
	};

	enum class FarmOp : uint8_t { BuyItem, BuyPlan, SellItem, Ship, Retrieve, BoardGive, Gift, Talk, FestivalAck, Count };

	struct FarmCmdMsg
	{
		static constexpr uint8_t Id = 0x43;
		static constexpr Net::Direction Dir = Net::Direction::ToHost;
		static constexpr Net::Delivery Send = Net::Delivery::Reliable;
		static constexpr const char* Name = "CoopFarmCmd";

		FarmOp Op = FarmOp::BuyItem;
		ItemId Item = ItemId::Count;
		BuildId Build = BuildId::Count;
		VillagerId Villager = VillagerId::Count;
		int32_t Count = 0;

		void Write(Net::ByteWriter& writer) const
		{
			writer.U8(static_cast<uint8_t>(Op));
			writer.U16(static_cast<uint16_t>(Item));
			writer.U8(static_cast<uint8_t>(Build));
			writer.U8(static_cast<uint8_t>(Villager));
			writer.U32(static_cast<uint32_t>(Count));
		}
		bool Read(Net::ByteReader& reader)
		{
			const uint8_t op = reader.U8();
			const uint16_t item = reader.U16();
			const uint8_t build = reader.U8();
			const uint8_t villager = reader.U8();
			Count = static_cast<int32_t>(reader.U32());
			if (op >= static_cast<uint8_t>(FarmOp::Count) || item > ITEM_COUNT || build > BUILD_COUNT || villager > VILLAGER_COUNT)
				return false;
			const bool counted = op == static_cast<uint8_t>(FarmOp::BuyItem) || op == static_cast<uint8_t>(FarmOp::SellItem)
				|| op == static_cast<uint8_t>(FarmOp::Ship) || op == static_cast<uint8_t>(FarmOp::Retrieve);
			if (Count < (counted ? 1 : 0) || Count > 999)
				return false;
			Op = static_cast<FarmOp>(op);
			Item = static_cast<ItemId>(item);
			Build = static_cast<BuildId>(build);
			Villager = static_cast<VillagerId>(villager);
			return true;
		}
	};

	struct BedCmdMsg
	{
		static constexpr uint8_t Id = 0x44;
		static constexpr Net::Direction Dir = Net::Direction::ToHost;
		static constexpr Net::Delivery Send = Net::Delivery::Reliable;
		static constexpr const char* Name = "CoopBedCmd";

		bool InBed = false;

		void Write(Net::ByteWriter& writer) const { writer.U8(InBed ? 1 : 0); }
		bool Read(Net::ByteReader& reader) { InBed = reader.U8() != 0; return true; }
	};

	struct PoseMsg
	{
		static constexpr uint8_t Id = 0x45;
		static constexpr Net::Direction Dir = Net::Direction::ToHost;
		static constexpr Net::Delivery Send = Net::Delivery::UnreliableSequenced;
		static constexpr const char* Name = "CoopPose";

		glm::vec2 Feet{ 0.0f };
		float Yaw = 0.0f;

		void Write(Net::ByteWriter& writer) const
		{
			writer.F32(Feet.x);
			writer.F32(Feet.y);
			writer.F32(Yaw);
		}
		bool Read(Net::ByteReader& reader)
		{
			Feet.x = reader.F32();
			Feet.y = reader.F32();
			Yaw = reader.F32();
			return CoopWire::InWorld(Feet.x) && CoopWire::InWorld(Feet.y) && CoopWire::Finite(Yaw);
		}
	};

	struct FarmerPose
	{
		int Seat = -1;
		glm::vec2 Feet{ 0.0f };
		float Yaw = 0.0f;
		bool InBed = false;
	};

	struct PosesMsg
	{
		static constexpr uint8_t Id = 0x46;
		static constexpr Net::Direction Dir = Net::Direction::ToClients;
		static constexpr Net::Delivery Send = Net::Delivery::UnreliableSequenced;
		static constexpr const char* Name = "CoopPoses";

		std::vector<FarmerPose> Farmers;

		void Write(Net::ByteWriter& writer) const
		{
			writer.U8(static_cast<uint8_t>(Farmers.size()));
			for (const FarmerPose& farmer : Farmers)
			{
				writer.U8(static_cast<uint8_t>(farmer.Seat));
				writer.F32(farmer.Feet.x);
				writer.F32(farmer.Feet.y);
				writer.F32(farmer.Yaw);
				writer.U8(farmer.InBed ? 1 : 0);
			}
		}
		bool Read(Net::ByteReader& reader)
		{
			const uint8_t count = reader.U8();
			if (count > 32)
				return false;
			Farmers.resize(count);
			for (FarmerPose& farmer : Farmers)
			{
				farmer.Seat = reader.U8();
				farmer.Feet.x = reader.F32();
				farmer.Feet.y = reader.F32();
				farmer.Yaw = reader.F32();
				farmer.InBed = reader.U8() != 0;
				if (!CoopWire::Finite(farmer.Feet.x) || !CoopWire::Finite(farmer.Feet.y) || !CoopWire::Finite(farmer.Yaw))
					return false;
			}
			return true;
		}
	};

	struct TileWrite
	{
		uint16_t X = 0;
		uint16_t Y = 0;
		Tile Value;
	};

	struct WorldDeltaMsg
	{
		static constexpr uint8_t Id = 0x47;
		static constexpr Net::Direction Dir = Net::Direction::ToClients;
		static constexpr Net::Delivery Send = Net::Delivery::Reliable;
		static constexpr const char* Name = "CoopWorldDelta";

		static constexpr uint8_t DAY_ROLLED = 1;
		static constexpr uint8_t TIME_PAUSED = 2;

		static constexpr size_t HEADER_BYTES = 4 + 4 + 1 + 8 + 1 + 4 + 2 + 2 + 2 + 1;
		static constexpr size_t REMOVED_BYTES = 4;
		static constexpr size_t ADDED_BYTES = 15;
		static constexpr size_t TILE_BYTES = 17;
		static constexpr size_t PART_BYTES = 5;

		int32_t Day = 0;
		int32_t Tick = 0;
		Weather Today = Weather::Clear;
		uint64_t HostStep = 0;
		uint8_t Flags = 0;
		uint32_t NextOccupantId = 1;
		std::vector<uint32_t> Removed;
		std::vector<Occupant> Added;
		std::vector<TileWrite> Tiles;
		// (StatePart, compact JSON) pairs.
		std::vector<std::pair<uint8_t, std::string>> Parts;

		void Write(Net::ByteWriter& writer) const
		{
			writer.U32(static_cast<uint32_t>(Day));
			writer.U32(static_cast<uint32_t>(Tick));
			writer.U8(static_cast<uint8_t>(Today));
			writer.U64(HostStep);
			writer.U8(Flags);
			writer.U32(NextOccupantId);
			writer.U16(static_cast<uint16_t>(Removed.size()));
			for (const uint32_t id : Removed)
				writer.U32(id);
			writer.U16(static_cast<uint16_t>(Added.size()));
			for (const Occupant& occupant : Added)
			{
				writer.U32(occupant.Id);
				writer.U8(static_cast<uint8_t>(occupant.Kind));
				writer.U16(occupant.DefId);
				writer.I16(occupant.X);
				writer.I16(occupant.Y);
				writer.U8(occupant.W);
				writer.U8(occupant.H);
				writer.U8(occupant.Rotation);
				writer.U8(occupant.Variant);
			}
			writer.U16(static_cast<uint16_t>(Tiles.size()));
			for (const TileWrite& tile : Tiles)
			{
				writer.U16(tile.X);
				writer.U16(tile.Y);
				writer.U8(static_cast<uint8_t>(tile.Value.GroundState));
				writer.U32(tile.Value.Occupant);
				writer.U8(tile.Value.Crop.Def);
				writer.U8(tile.Value.Crop.Stage);
				writer.U8(tile.Value.Crop.DaysWatered);
				writer.U32(static_cast<uint32_t>(tile.Value.Crop.PlantedDay));
				writer.U8(tile.Value.Built);
			}
			writer.U8(static_cast<uint8_t>(Parts.size()));
			for (const auto& [part, json] : Parts)
			{
				writer.U8(part);
				CoopWire::WriteBlob(writer, json);
			}
		}
		bool Read(Net::ByteReader& reader)
		{
			Day = static_cast<int32_t>(reader.U32());
			Tick = static_cast<int32_t>(reader.U32());
			const uint8_t weather = reader.U8();
			HostStep = reader.U64();
			Flags = reader.U8();
			NextOccupantId = reader.U32();
			if (weather > static_cast<uint8_t>(Weather::Snow) || Day < 0 || Tick < 0 || Tick >= DAY_TICKS)
				return false;
			Today = static_cast<Weather>(weather);

			const uint16_t removed = reader.U16();
			if (removed * REMOVED_BYTES > reader.Remaining())
				return false;
			Removed.resize(removed);
			for (uint32_t& id : Removed)
				id = reader.U32();

			const uint16_t added = reader.U16();
			if (added * ADDED_BYTES > reader.Remaining())
				return false;
			Added.resize(added);
			for (Occupant& occupant : Added)
			{
				occupant.Id = reader.U32();
				const uint8_t kind = reader.U8();
				occupant.DefId = reader.U16();
				occupant.X = reader.I16();
				occupant.Y = reader.I16();
				occupant.W = reader.U8();
				occupant.H = reader.U8();
				occupant.Rotation = reader.U8();
				occupant.Variant = reader.U8();
				if (!GridRules::OccupantFieldsValid(kind, occupant.DefId, occupant.W, occupant.H, occupant.Rotation))
					return false;
				occupant.Kind = static_cast<OccupantKind>(kind);
			}

			const uint16_t tiles = reader.U16();
			if (tiles * TILE_BYTES > reader.Remaining())
				return false;
			Tiles.resize(tiles);
			for (TileWrite& tile : Tiles)
			{
				tile.X = reader.U16();
				tile.Y = reader.U16();
				const uint8_t ground = reader.U8();
				tile.Value.Occupant = reader.U32();
				tile.Value.Crop.Def = reader.U8();
				tile.Value.Crop.Stage = reader.U8();
				tile.Value.Crop.DaysWatered = reader.U8();
				tile.Value.Crop.PlantedDay = static_cast<int32_t>(reader.U32());
				tile.Value.Built = reader.U8();
				const bool crop = !tile.Value.Crop.Present() || GridRules::CropFieldsValid(tile.Value.Crop.Def, tile.Value.Crop.Stage);
				if (ground > static_cast<uint8_t>(Ground::Blocked) || !crop || tile.Value.Built > BUILD_COUNT)
					return false;
				tile.Value.GroundState = static_cast<Ground>(ground);
			}

			const uint8_t parts = reader.U8();
			Parts.resize(parts);
			for (auto& [part, json] : Parts)
			{
				part = reader.U8();
				if (part >= static_cast<uint8_t>(StatePart::Count) || !CoopWire::ReadBlob(reader, json))
					return false;
			}
			return reader.Ok();
		}
	};

	// The order the digest's parts travel in.
	enum class DigestPart : uint8_t { Grid, Bin, Board, Bonds, Herd, Wallet, Time, Pack, Count };

	struct DigestMsg
	{
		static constexpr uint8_t Id = 0x48;
		static constexpr Net::Direction Dir = Net::Direction::ToClients;
		static constexpr Net::Delivery Send = Net::Delivery::Reliable;
		static constexpr const char* Name = "CoopDigest";

		uint64_t HostStep = 0;
		// The seat's FarmCmds the host had applied; a client with more in flight skips the compare.
		uint32_t FarmCmdsApplied = 0;
		uint64_t Hashes[static_cast<size_t>(DigestPart::Count)] = {};

		void Write(Net::ByteWriter& writer) const
		{
			writer.U64(HostStep);
			writer.U32(FarmCmdsApplied);
			for (const uint64_t hash : Hashes)
				writer.U64(hash);
		}
		bool Read(Net::ByteReader& reader)
		{
			HostStep = reader.U64();
			FarmCmdsApplied = reader.U32();
			for (uint64_t& hash : Hashes)
				hash = reader.U64();
			return true;
		}
	};

	struct PackDeltaMsg
	{
		static constexpr uint8_t Id = 0x49;
		static constexpr Net::Direction Dir = Net::Direction::ToClients;
		static constexpr Net::Delivery Send = Net::Delivery::Reliable;
		static constexpr const char* Name = "CoopPackDelta";

		std::string Json;

		void Write(Net::ByteWriter& writer) const { CoopWire::WriteBlob(writer, Json); }
		bool Read(Net::ByteReader& reader) { return CoopWire::ReadBlob(reader, Json); }
	};

	struct SayMsg
	{
		static constexpr uint8_t Id = 0x4A;
		static constexpr Net::Direction Dir = Net::Direction::ToClients;
		static constexpr Net::Delivery Send = Net::Delivery::Reliable;
		static constexpr const char* Name = "CoopSay";

		std::string Text;

		void Write(Net::ByteWriter& writer) const { writer.Str(Text); }
		bool Read(Net::ByteReader& reader) { Text = reader.Str(); return true; }
	};

}
