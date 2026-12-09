#include "depch.h"
#include "DingoEngine/Scene/SceneSerializer.h"
#include "DingoEngine/Scene/SceneResources.h"
#include "DingoEngine/Scene/Scene.h"
#include "DingoEngine/Scene/Entity.h"
#include "DingoEngine/Scene/Components.h"
#include "DingoEngine/Scene/ComponentStorage.h"
#include "DingoEngine/Core/PathText.h"
#include "DingoEngine/Core/VirtualFileSystem.h"
#include "DingoEngine/Asset/AssetManager.h"
#include "DingoEngine/Asset/Prefab.h"
#include "DingoEngine/Asset/PrefabAccess.h"
#include "DingoEngine/Graphics/Model.h"
#include "DingoEngine/Graphics/Material.h"
#include "DingoEngine/Graphics/IrradianceVolume.h"
#include "DingoEngine/Graphics/Particles.h"
#include "DingoEngine/Audio/AudioEngine.h"

#include "DingoEngine/Scene/SceneData.h"
#include "DingoEngine/Scene/TypeName.h"
#include "DingoEngine/Scene/Systems/AudioSync.h"
#include "DingoEngine/Scene/Systems/HierarchySystem.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <functional>
#include <memory>
#include <typeindex>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Dingo
{

	namespace Internal
	{

		struct SceneSerializerAccess
		{
			static void ListCustomComponents(Entity entity, std::vector<std::uint32_t>& out) { SceneSerializer::ListCustomComponents(entity, out); }

			static SceneReadContext MakeContext(const std::unordered_map<UUID, UUID>& remap)
			{
				SceneReadContext context;
				context.m_Remap = &remap;
				return context;
			}
		};

	}

	namespace
	{

		struct WarnSet
		{
			std::unordered_set<std::string> Warned;
			// Replaces Warned when set, so a warning is not repeated by the next spawn of one prefab.
			std::unordered_set<std::string>* Shared = nullptr;
			std::string Component;
			std::string Owner;

			void WarnOnce(std::string message)
			{
				if (Memo().insert(message).second)
					DE_CORE_WARN("SceneSerializer: {}", message);
			}

			void Warn(std::string message)
			{
				if (!Owner.empty())
					message += " [" + Owner + "]";
				if (Memo().insert(message).second)
					DE_CORE_WARN("SceneSerializer: {}", message);
			}

			void WarnKeyed(std::string key, const std::string& message)
			{
				if (Memo().insert(std::move(key)).second)
					DE_CORE_WARN("SceneSerializer: {}", message);
			}

		private:
			std::unordered_set<std::string>& Memo() { return Shared ? *Shared : Warned; }
		};

		struct WriteCtx : WarnSet
		{
			const SceneResources* Resources = nullptr;
			// Keyed by address: every object stays live for the whole save, so no address is reused.
			std::unordered_map<const void*, std::string> References;
			// Set while writing a prefab: the UUIDs of the entities being written.
			const std::unordered_set<UUID>* Subtree = nullptr;

			void NoteEntityReference(std::string_view key, UUID id)
			{
				if (!Subtree || static_cast<uint64_t>(id) == 0 || Subtree->contains(id))
					return;
				const std::string field = Component + "." + std::string(key);
				WarnKeyed("outside:" + field, "'" + std::string(key) + "' in " + Component + " refers to entity " + std::to_string(static_cast<uint64_t>(id))
					+ ", which is not in the prefab; it is written as is, so every instance will point at entity " + std::to_string(static_cast<uint64_t>(id)));
			}
		};

		struct ReadCtx : WarnSet
		{
			SceneResources* Resources = nullptr;
			std::unordered_map<UUID, UUID> Remap;
			std::vector<std::pair<Entity, std::string>> PendingScripts;

			UUID Map(UUID id) const
			{
				const auto it = Remap.find(id);
				return it == Remap.end() ? id : it->second;
			}
		};

		template<typename E>
		struct EnumEntry
		{
			E Value;
			const char* Name;
		};

		template<typename E>
		struct EnumTable;

		template<> struct EnumTable<CameraComponent::ProjectionType>
		{
			static constexpr EnumEntry<CameraComponent::ProjectionType> Values[] = {
				{ CameraComponent::ProjectionType::Orthographic, "Orthographic" }, { CameraComponent::ProjectionType::Perspective, "Perspective" } };
		};

		template<> struct EnumTable<ToneMapOperator>
		{
			static constexpr EnumEntry<ToneMapOperator> Values[] = {
				{ ToneMapOperator::None, "None" }, { ToneMapOperator::Soft, "Soft" }, { ToneMapOperator::ACES, "ACES" }, { ToneMapOperator::Neutral, "Neutral" } };
		};

		template<> struct EnumTable<AntiAliasingMode>
		{
			static constexpr EnumEntry<AntiAliasingMode> Values[] = {
				{ AntiAliasingMode::None, "None" }, { AntiAliasingMode::FXAA, "FXAA" }, { AntiAliasingMode::MSAA, "MSAA" } };
		};

		template<> struct EnumTable<FxaaQuality>
		{
			static constexpr EnumEntry<FxaaQuality> Values[] = {
				{ FxaaQuality::Low, "Low" }, { FxaaQuality::Medium, "Medium" }, { FxaaQuality::High, "High" } };
		};

		template<> struct EnumTable<LightFalloffMode>
		{
			static constexpr EnumEntry<LightFalloffMode> Values[] = {
				{ LightFalloffMode::Spherical, "Spherical" }, { LightFalloffMode::GroundPlane, "GroundPlane" } };
		};

		template<> struct EnumTable<FogMode>
		{
			static constexpr EnumEntry<FogMode> Values[] = {
				{ FogMode::None, "None" }, { FogMode::Linear, "Linear" }, { FogMode::Exponential, "Exponential" }, { FogMode::ExponentialSquared, "ExponentialSquared" } };
		};

		template<> struct EnumTable<FogVolumeShape>
		{
			static constexpr EnumEntry<FogVolumeShape> Values[] = {
				{ FogVolumeShape::Box, "Box" }, { FogVolumeShape::Sphere, "Sphere" } };
		};

		template<> struct EnumTable<FogVolumeMode>
		{
			static constexpr EnumEntry<FogVolumeMode> Values[] = {
				{ FogVolumeMode::Froxel, "Froxel" }, { FogVolumeMode::Raymarch, "Raymarch" } };
		};

		template<> struct EnumTable<BodyType2D>
		{
			static constexpr EnumEntry<BodyType2D> Values[] = {
				{ BodyType2D::Static, "Static" }, { BodyType2D::Dynamic, "Dynamic" }, { BodyType2D::Kinematic, "Kinematic" } };
		};

		template<> struct EnumTable<BodyType3D>
		{
			static constexpr EnumEntry<BodyType3D> Values[] = {
				{ BodyType3D::Static, "Static" }, { BodyType3D::Dynamic, "Dynamic" }, { BodyType3D::Kinematic, "Kinematic" } };
		};

		template<> struct EnumTable<ConstraintType3D>
		{
			static constexpr EnumEntry<ConstraintType3D> Values[] = {
				{ ConstraintType3D::Fixed, "Fixed" }, { ConstraintType3D::Point, "Point" }, { ConstraintType3D::Hinge, "Hinge" },
				{ ConstraintType3D::SwingTwist, "SwingTwist" }, { ConstraintType3D::Distance, "Distance" }, { ConstraintType3D::Slider, "Slider" } };
		};

		template<> struct EnumTable<MotorMode3D>
		{
			static constexpr EnumEntry<MotorMode3D> Values[] = {
				{ MotorMode3D::Off, "Off" }, { MotorMode3D::Velocity, "Velocity" }, { MotorMode3D::Position, "Position" } };
		};

		template<> struct EnumTable<RootMotionMode>
		{
			static constexpr EnumEntry<RootMotionMode> Values[] = {
				{ RootMotionMode::Off, "Off" }, { RootMotionMode::XZ, "XZ" }, { RootMotionMode::Full, "Full" } };
		};

		template<> struct EnumTable<AnimatorCullingMode>
		{
			static constexpr EnumEntry<AnimatorCullingMode> Values[] = {
				{ AnimatorCullingMode::AlwaysAnimate, "AlwaysAnimate" }, { AnimatorCullingMode::PauseWhenCulled, "PauseWhenCulled" }, { AnimatorCullingMode::ReduceWhenCulled, "ReduceWhenCulled" } };
		};

		template<> struct EnumTable<ShadowCasting>
		{
			static constexpr EnumEntry<ShadowCasting> Values[] = {
				{ ShadowCasting::On, "On" }, { ShadowCasting::Off, "Off" }, { ShadowCasting::ShadowsOnly, "ShadowsOnly" } };
		};

		template<> struct EnumTable<AudioAttenuationModel>
		{
			static constexpr EnumEntry<AudioAttenuationModel> Values[] = {
				{ AudioAttenuationModel::None, "None" }, { AudioAttenuationModel::Inverse, "Inverse" },
				{ AudioAttenuationModel::Linear, "Linear" }, { AudioAttenuationModel::Exponential, "Exponential" } };
		};

		SaveData Num(float value)
		{
			if (!std::isfinite(value))
				return SaveData();

			char text[32];
			const char* end = std::to_chars(text, text + sizeof(text), value).ptr;
			double widened = 0.0;
			std::from_chars(text, end, widened);
			return SaveData(widened);
		}

		SaveData NumArray(const float* values, size_t count)
		{
			SaveData array = SaveData::MakeArray();
			for (size_t i = 0; i < count; i++)
			{
				SaveData number = Num(values[i]);
				if (number.IsNull())
					return SaveData();
				array.Push(std::move(number));
			}
			return array;
		}

		SaveData Put(float value) { return Num(value); }
		SaveData Put(bool value) { return SaveData(value); }
		SaveData Put(const std::string& value) { return SaveData(value); }
		SaveData Put(const glm::vec2& value) { return NumArray(&value.x, 2); }
		SaveData Put(const glm::vec3& value) { return NumArray(&value.x, 3); }
		SaveData Put(const glm::vec4& value) { return NumArray(&value.x, 4); }

		SaveData Put(const glm::quat& value)
		{
			const float components[4] = { value.x, value.y, value.z, value.w };
			return NumArray(components, 4);
		}

		SaveData Put(UUID value)
		{
			const uint64_t id = value;
			return id == 0 ? SaveData() : SaveData(std::to_string(id));
		}

		template<std::integral T> requires (!std::same_as<T, bool>)
		SaveData Put(T value) { return SaveData(value); }

		template<typename E> requires std::is_enum_v<E>
		SaveData Put(E value)
		{
			for (const EnumEntry<E>& entry : EnumTable<E>::Values)
			{
				if (entry.Value == value)
					return SaveData(std::string_view(entry.Name));
			}
			return SaveData();
		}

		bool ParseUuid(const SaveData& value, UUID& out)
		{
			if (value.IsInt())
			{
				out = UUID(static_cast<uint64_t>(value.AsInt()));
				return true;
			}

			if (value.IsString())
			{
				const std::string text = value.AsString();
				uint64_t number = 0;
				const auto result = std::from_chars(text.data(), text.data() + text.size(), number);
				if (result.ec == std::errc() && result.ptr == text.data() + text.size())
				{
					out = UUID(number);
					return true;
				}
			}

			return false;
		}

		// Resource references -------------------------------------------------

		template<typename T>
		inline constexpr bool k_IsResource = std::same_as<T, Mesh> || std::same_as<T, Material> || std::same_as<T, Texture>
			|| std::same_as<T, Font> || std::same_as<T, Model> || std::same_as<T, Environment>
			|| std::same_as<T, IrradianceVolume> || std::same_as<T, ParticleEffect> || std::same_as<T, AudioClip>;

		template<typename T>
		inline constexpr bool k_IsAssetBacked = std::same_as<T, Mesh> || std::same_as<T, Texture> || std::same_as<T, Font>
			|| std::same_as<T, Model> || std::same_as<T, Environment> || std::same_as<T, IrradianceVolume> || std::same_as<T, AudioClip>;

		template<typename F>
		struct ResourceField
		{
			static constexpr bool Is = false;
		};

		template<typename T> requires k_IsResource<T>
		struct ResourceField<T*>
		{
			static constexpr bool Is = true;
			using Type = T;
		};

		template<>
		struct ResourceField<std::shared_ptr<AudioClip>>
		{
			static constexpr bool Is = true;
			using Type = AudioClip;
		};

		// The one Texture* field that takes a 3D texture; every other one feeds a 2D sampler.
		inline constexpr std::string_view k_ColourLutField = "Lut";

		template<typename T>
		using ResourcePtr = std::conditional_t<std::same_as<T, AudioClip>, std::shared_ptr<T>, T*>;

		template<typename T>
		constexpr const char* ResourceName()
		{
			if constexpr (std::same_as<T, Mesh>) return "mesh";
			else if constexpr (std::same_as<T, Material>) return "material";
			else if constexpr (std::same_as<T, Texture>) return "texture";
			else if constexpr (std::same_as<T, Font>) return "font";
			else if constexpr (std::same_as<T, Model>) return "model";
			else if constexpr (std::same_as<T, Environment>) return "environment";
			else if constexpr (std::same_as<T, IrradianceVolume>) return "irradiance volume";
			else if constexpr (std::same_as<T, ParticleEffect>) return "particle effect";
			else return "audio clip";
		}

		template<typename T>
		constexpr AssetType ExpectedAssetType()
		{
			if constexpr (std::same_as<T, Texture>) return AssetType::Texture2D;
			else if constexpr (std::same_as<T, Font>) return AssetType::Font;
			else if constexpr (std::same_as<T, Environment>) return AssetType::Environment;
			else if constexpr (std::same_as<T, IrradianceVolume>) return AssetType::IrradianceVolume;
			else if constexpr (std::same_as<T, AudioClip>) return AssetType::AudioClip;
			else return AssetType::Model;
		}

		std::string FloatText(float value)
		{
			char text[32];
			return std::string(text, std::to_chars(text, text + sizeof(text), value).ptr);
		}

		bool IsPrimitiveExtent(float value) { return std::isfinite(value) && value > 0.0f && value <= SceneResources::k_MaxPrimitiveExtent; }

		bool IsDivisionCount(uint32_t value) { return value > 0 && value <= SceneResources::k_MaxSphereDivisions; }

		std::string OwnerText(Entity entity)
		{
			return "entity '" + entity.GetName() + "' " + std::to_string(static_cast<uint64_t>(entity.GetUUID()));
		}

		template<typename T>
		std::string ComputeReference(const T* object, const WriteCtx& ctx)
		{
			const SceneResources* resources = ctx.Resources;
			if (resources)
			{
				if (const std::string* name = resources->NameOf<T>(object))
					return "res:" + *name;
			}

			if constexpr (std::same_as<T, Mesh>)
			{
				const MeshPrimitive& primitive = object->GetPrimitive();
				if (primitive.Type == MeshPrimitiveKind::Box && IsPrimitiveExtent(primitive.A) && IsPrimitiveExtent(primitive.B) && IsPrimitiveExtent(primitive.C))
					return "box:" + FloatText(primitive.A) + "," + FloatText(primitive.B) + "," + FloatText(primitive.C);
				if (primitive.Type == MeshPrimitiveKind::Sphere && IsPrimitiveExtent(primitive.A) && IsDivisionCount(primitive.Rings) && IsDivisionCount(primitive.Segments))
					return "sphere:" + FloatText(primitive.A) + "," + std::to_string(primitive.Rings) + "," + std::to_string(primitive.Segments);
			}

			if constexpr (k_IsAssetBacked<T>)
			{
				AssetManager* assets = resources ? resources->GetAssets() : nullptr;
				if (assets)
				{
					AssetHandle handle = k_InvalidAsset;
					std::string suffix;
					if constexpr (std::same_as<T, Mesh>)
					{
						uint32_t subMesh = 0;
						handle = assets->FindModelOfMesh(object, &subMesh);
						suffix = "#" + std::to_string(subMesh);
					}
					else
					{
						handle = assets->FindHandle<T>(object);
					}

					if (const AssetMetadata* metadata = IsValidAssetHandle(handle) ? assets->GetMetadata(handle) : nullptr)
						return "asset:" + Internal::PathToGenericUtf8(metadata->FilePath) + suffix;
				}
			}

			return {};
		}

		template<typename T>
		std::string MakeReference(const T* object, WriteCtx& ctx)
		{
			if (const auto it = ctx.References.find(object); it != ctx.References.end())
				return it->second;

			std::string text = ComputeReference(object, ctx);
			if (!text.empty())
				ctx.References.emplace(object, text);
			return text;
		}

		std::vector<std::string_view> SplitCommas(std::string_view text)
		{
			std::vector<std::string_view> parts;
			size_t start = 0;
			while (true)
			{
				const size_t comma = text.find(',', start);
				if (comma == std::string_view::npos)
				{
					parts.push_back(text.substr(start));
					return parts;
				}
				parts.push_back(text.substr(start, comma - start));
				start = comma + 1;
			}
		}

		bool ParsePositiveFloat(std::string_view text, float& out)
		{
			const auto result = std::from_chars(text.data(), text.data() + text.size(), out);
			return result.ec == std::errc() && result.ptr == text.data() + text.size() && IsPrimitiveExtent(out);
		}

		bool ParsePositiveCount(std::string_view text, uint32_t& out)
		{
			const auto result = std::from_chars(text.data(), text.data() + text.size(), out);
			return result.ec == std::errc() && result.ptr == text.data() + text.size() && IsDivisionCount(out);
		}

		template<typename T>
		ResourcePtr<T> ResolveReference(std::string_view key, const std::string& text, ReadCtx& ctx)
		{
			const auto fail = [&](const std::string& reason) -> ResourcePtr<T>
			{
				ctx.Warn("'" + std::string(key) + "' in " + ctx.Component + ": " + reason + "; it stays null");
				return {};
			};

			const size_t colon = text.find(':');
			if (colon == std::string::npos)
				return fail("the reference '" + text + "' has no prefix (asset:, box:, sphere: or res:)");

			const std::string prefix = text.substr(0, colon);
			const std::string rest = text.substr(colon + 1);
			SceneResources* resources = ctx.Resources;

			if (prefix == "res")
			{
				if (!resources)
					return fail("'" + text + "' needs a SceneResources");

				ResourcePtr<T> found;
				if constexpr (std::same_as<T, AudioClip>)
					found = resources->FindAudioClip(rest);
				else
					found = resources->Find<T>(rest);
				if (!found)
					return fail("no " + std::string(ResourceName<T>()) + " is registered as '" + rest + "'");
				if constexpr (std::same_as<T, Texture>)
				{
					if (key != k_ColourLutField && found->GetParams().Dimension == TextureDimension::Texture3D)
						return fail("'" + rest + "' is a 3D texture, which only a Lut field takes");
				}
				return found;
			}

			if (prefix == "box" || prefix == "sphere")
			{
				if constexpr (std::same_as<T, Mesh>)
				{
					if (!resources)
						return fail("'" + text + "' needs a SceneResources");

					const std::vector<std::string_view> parts = SplitCommas(rest);
					if (prefix == "box")
					{
						float width = 0.0f, height = 0.0f, depth = 0.0f;
						if (parts.size() != 3 || !ParsePositiveFloat(parts[0], width) || !ParsePositiveFloat(parts[1], height) || !ParsePositiveFloat(parts[2], depth))
							return fail("'" + text + "' is not box:width,height,depth with numbers above 0 and up to " + FloatText(SceneResources::k_MaxPrimitiveExtent));
						Mesh* box = resources->GetBox(width, height, depth);
						return box ? box : fail("'" + text + "' could not be made (the SceneResources was moved from)");
					}

					float radius = 0.0f;
					uint32_t rings = 0, segments = 0;
					if (parts.size() != 3 || !ParsePositiveFloat(parts[0], radius) || !ParsePositiveCount(parts[1], rings) || !ParsePositiveCount(parts[2], segments))
						return fail("'" + text + "' is not sphere:radius,rings,segments with a radius up to " + FloatText(SceneResources::k_MaxPrimitiveExtent) + " and rings and segments from 1 to " + std::to_string(SceneResources::k_MaxSphereDivisions));
					Mesh* sphere = resources->GetSphere(radius, rings, segments);
					return sphere ? sphere : fail("'" + text + "' could not be made (the SceneResources was moved from)");
				}
				else
				{
					return fail("a " + prefix + " reference only fits a mesh");
				}
			}

			if (prefix == "asset")
			{
				if constexpr (k_IsAssetBacked<T>)
				{
					std::string path = rest;
					[[maybe_unused]] uint32_t subMesh = 0;
					if constexpr (std::same_as<T, Mesh>)
					{
						const size_t hash = rest.rfind('#');
						bool valid = false;
						if (hash != std::string::npos && hash + 1 < rest.size())
						{
							const char* end = rest.data() + rest.size();
							const auto result = std::from_chars(rest.data() + hash + 1, end, subMesh);
							valid = result.ec == std::errc() && result.ptr == end;
						}
						if (!valid)
							return fail("the mesh reference '" + text + "' needs a #submesh index");
						path.resize(hash);
					}

					AssetManager* assets = resources ? resources->GetAssets() : nullptr;
					if (!assets)
						return fail("'" + text + "' needs a SceneResources with an AssetManager");

					const AssetHandle handle = assets->Load(Internal::PathFromUtf8(path));
					if (!IsValidAssetHandle(handle))
						return fail("the asset '" + path + "' could not be loaded");

					const AssetMetadata* metadata = assets->GetMetadata(handle);
					bool colourLut = false;
					if constexpr (std::same_as<T, Texture>)
						colourLut = metadata && metadata->Type == AssetType::ColourLut;
					if (colourLut && key != k_ColourLutField)
						return fail("the asset '" + path + "' is a colour LUT, which only a Lut field takes");
					if (!metadata || (metadata->Type != ExpectedAssetType<T>() && !colourLut))
						return fail("the asset '" + path + "' is not a " + ResourceName<T>() + " asset");

					if constexpr (std::same_as<T, Mesh>)
					{
						const Model* model = assets->GetModel(handle);
						if (!model)
							return fail("the model '" + path + "' is not loaded");
						const std::vector<SubMesh>& subMeshes = model->GetSubMeshes();
						if (subMesh >= subMeshes.size())
							return fail("the model '" + path + "' has no submesh " + std::to_string(subMesh));
						return subMeshes[subMesh].Mesh;
					}
					else
					{
						ResourcePtr<T> loaded;
						if constexpr (std::same_as<T, AudioClip>)
							loaded = assets->GetAudioClip(handle);
						else if constexpr (std::same_as<T, Texture>)
							loaded = colourLut ? assets->GetColourLut(handle) : assets->GetTexture(handle);
						else
							loaded = assets->Get<T>(handle);
						if (!loaded)
							return fail("the asset '" + path + "' is not loaded yet; load assets before the scene");
						return loaded;
					}
				}
				else
				{
					return fail("a " + std::string(ResourceName<T>()) + " cannot be an asset");
				}
			}

			return fail("the prefix '" + prefix + ":' is not asset:, box:, sphere: or res:");
		}

		template<typename F>
		void TakeField(const SaveData& in, std::string_view key, F& field, ReadCtx& ctx)
		{
			const SaveData* value = in.Find(key);
			if (!value)
				return;

			if constexpr (ResourceField<F>::Is)
			{
				if (value->IsString())
					field = ResolveReference<typename ResourceField<F>::Type>(key, value->AsString(), ctx);
			}
			else if constexpr (std::same_as<F, AudioBusId>)
			{
				if (!value->IsString())
					return;
				const std::string name = value->AsString();
				AudioEngine* audio = ctx.Resources ? ctx.Resources->GetAudio() : nullptr;
				const AudioBusId bus = audio ? audio->FindBus(name) : k_InvalidBus;
				if (bus == k_InvalidBus)
					ctx.Warn("the bus '" + name + "' in " + ctx.Component + " does not exist; the sound plays on the master bus");
				field = bus == k_InvalidBus ? k_MasterBus : bus;
			}
			else if constexpr (std::is_enum_v<F>)
			{
				if (!value->IsString())
					return;
				const std::string name = value->AsString();
				for (const EnumEntry<F>& entry : EnumTable<F>::Values)
				{
					if (name == entry.Name)
					{
						field = entry.Value;
						return;
					}
				}
				ctx.Warn("unknown name '" + name + "' for '" + std::string(key) + "'; its default is kept");
			}
			else if constexpr (std::same_as<F, glm::quat>)
			{
				if (!value->IsArray())
					return;
				const glm::vec4 q = value->AsVec4(glm::vec4(0.0f));
				const float length = glm::length(q);
				field = (length > 0.0f && std::isfinite(length)) ? glm::quat(q.w, q.x, q.y, q.z) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
			}
			else if constexpr (std::same_as<F, UUID>)
			{
				UUID id;
				if (ParseUuid(*value, id))
					field = ctx.Map(id);
			}
			else
			{
				field = in.Get<F>(key, field);
			}
		}

		template<typename T>
		struct Fields;

		struct WriteIo
		{
			static constexpr bool Writing = true;
			SaveData& Out;
			WriteCtx& Ctx;

			template<typename F>
			void operator()(std::string_view key, F& field)
			{
				using Plain = std::remove_cv_t<F>;
				if constexpr (ResourceField<Plain>::Is)
				{
					using T = typename ResourceField<Plain>::Type;
					const T* object = nullptr;
					if constexpr (std::same_as<Plain, std::shared_ptr<AudioClip>>)
						object = field.get();
					else
						object = field;
					if (!object)
						return;
					if constexpr (std::same_as<T, Texture>)
					{
						if (key != k_ColourLutField && object->GetParams().Dimension == TextureDimension::Texture3D)
						{
							Ctx.Warn("'" + std::string(key) + "' in " + Ctx.Component + " holds a 3D texture, which only a Lut field takes; it was saved as null");
							return;
						}
					}

					std::string text = MakeReference<T>(object, Ctx);
					if (text.empty())
						Ctx.Warn("'" + std::string(key) + "' in " + Ctx.Component + " holds a " + ResourceName<T>() + " that is neither an asset nor registered; it was saved as null (register it with SceneResources::Add)");
					else
						Out[key] = std::move(text);
				}
				else if constexpr (std::same_as<Plain, AudioBusId>)
				{
					if (field == k_MasterBus)
						return;

					const AudioEngine* audio = Ctx.Resources ? Ctx.Resources->GetAudio() : nullptr;
					const std::string name = audio ? audio->GetBusName(field) : std::string();
					if (name.empty())
						Ctx.Warn("the bus in " + Ctx.Component + " has no name to save (no AudioEngine given, or the bus is gone); it was saved as the master bus");
					else
						Out[key] = name;
				}
				else
				{
					if constexpr (std::same_as<Plain, UUID>)
						Ctx.NoteEntityReference(key, field);

					SaveData value = Put(field);
					if (!value.IsNull())
					{
						Out[key] = std::move(value);
						return;
					}

					if constexpr (!std::same_as<F, UUID>)
						Ctx.Warn("'" + std::string(key) + "' in " + Ctx.Component + " has a non-finite number or an enum value with no name; it was not saved");
				}
			}

			template<typename F>
			void Sub(std::string_view key, F& field)
			{
				SaveData object = SaveData::MakeObject();
				WriteIo io{ object, Ctx };
				Fields<std::remove_const_t<F>>::Visit(io, field);
				Out[key] = std::move(object);
			}

			template<typename F>
			void Optional(std::string_view key, const std::optional<F>& field)
			{
				if (field)
					Sub(key, *field);
			}

			void Vec3List(std::string_view key, const std::vector<glm::vec3>& items)
			{
				SaveData array = SaveData::MakeArray();
				for (const glm::vec3& item : items)
					array.Push(Put(item));
				Out[key] = std::move(array);
			}

			template<typename F>
			void List(std::string_view key, const std::vector<F>& items)
			{
				SaveData array = SaveData::MakeArray();
				for (const F& item : items)
				{
					SaveData object = SaveData::MakeObject();
					WriteIo io{ object, Ctx };
					Fields<F>::Visit(io, item);
					array.Push(std::move(object));
				}
				Out[key] = std::move(array);
			}
		};

		struct ReadIo
		{
			static constexpr bool Writing = false;
			const SaveData& In;
			ReadCtx& Ctx;
			std::vector<std::string_view> Seen;
			const ReadIo* Parent = nullptr;
			std::string_view Key;

			template<typename F>
			void operator()(std::string_view key, F& field)
			{
				Seen.push_back(key);
				TakeField(In, key, field, Ctx);
			}

			template<typename F>
			void Sub(std::string_view key, F& field)
			{
				Seen.push_back(key);
				const SaveData* value = In.Find(key);
				if (value && value->IsObject())
				{
					ReadIo io{ *value, Ctx, {}, this, key };
					Fields<F>::Visit(io, field);
					io.WarnUnknown();
				}
			}

			template<typename F>
			void Optional(std::string_view key, std::optional<F>& field)
			{
				Seen.push_back(key);
				const SaveData* value = In.Find(key);
				if (value && value->IsObject())
				{
					F item;
					ReadIo io{ *value, Ctx, {}, this, key };
					Fields<F>::Visit(io, item);
					io.WarnUnknown();
					field = item;
				}
			}

			void Vec3List(std::string_view key, std::vector<glm::vec3>& items)
			{
				Seen.push_back(key);
				const SaveData* value = In.Find(key);
				if (!value)
					return;
				if (!value->IsArray())
				{
					Ctx.Warn("'" + std::string(key) + "' in " + Ctx.Component + " is not a list of [x, y, z]; it keeps its default");
					return;
				}

				items.clear();
				for (size_t i = 0; i < value->Size(); i++)
				{
					const SaveData& element = value->At(i);
					if (!element.IsArray() || element.Size() != 3)
					{
						Ctx.Warn("'" + std::string(key) + "' in " + Ctx.Component + " has an entry that is not [x, y, z]; it is skipped");
						continue;
					}
					const glm::vec3 item = element.AsVec3(glm::vec3(0.0f));
					if (!std::isfinite(item.x) || !std::isfinite(item.y) || !std::isfinite(item.z))
					{
						Ctx.Warn("'" + std::string(key) + "' in " + Ctx.Component + " has a non-finite entry; it is skipped");
						continue;
					}
					items.push_back(item);
				}
			}

			template<typename F>
			void List(std::string_view key, std::vector<F>& items)
			{
				Seen.push_back(key);
				const SaveData* value = In.Find(key);
				if (!value || !value->IsArray())
					return;

				items.clear();
				for (size_t i = 0; i < value->Size(); i++)
				{
					const SaveData& element = value->At(i);
					if (!element.IsObject())
						continue;
					F item;
					ReadIo io{ element, Ctx, {}, this, key };
					Fields<F>::Visit(io, item);
					io.WarnUnknown();
					items.push_back(item);
				}
			}

			void WarnUnknown() const
			{
				for (size_t i = 0; i < In.Size(); i++)
				{
					const std::string_view key = In.GetKey(i);
					if (std::find(Seen.begin(), Seen.end(), key) != Seen.end())
						continue;

					std::string path;
					for (const ReadIo* io = this; io->Parent; io = io->Parent)
						path = std::string(io->Key) + (path.empty() ? "" : "." + path);
					Ctx.Warn("unknown key '" + std::string(key) + "' in " + Ctx.Component + (path.empty() ? "" : "." + path) + " is ignored");
				}
			}
		};

		// Nested structs ------------------------------------------------------

		template<> struct Fields<ToneMapSettings>
		{
			static_assert(sizeof(ToneMapSettings) == 16, "ToneMapSettings changed: add the new field to its list below");

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io("Operator", c.Operator);
				io("Exposure", c.Exposure);
				io("Knee", c.Knee);
				io("WhitePoint", c.WhitePoint);
			}
		};

		template<> struct Fields<BloomSettings>
		{
			static_assert(sizeof(BloomSettings) == 20, "BloomSettings changed: add the new field to its list below");

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io("Enabled", c.Enabled);
				io("Intensity", c.Intensity);
				io("Threshold", c.Threshold);
				io("Knee", c.Knee);
				io("Radius", c.Radius);
			}
		};

		template<> struct Fields<AmbientOcclusionSettings>
		{
			static_assert(sizeof(AmbientOcclusionSettings) == 24, "AmbientOcclusionSettings changed: add the new field to its list below");

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io("Enabled", c.Enabled);
				io("Radius", c.Radius);
				io("Intensity", c.Intensity);
				io("Power", c.Power);
				io("Bias", c.Bias);
				io("HalfResolution", c.HalfResolution);
			}
		};

		template<> struct Fields<AntiAliasingSettings>
		{
			static_assert(sizeof(AntiAliasingSettings) == 12, "AntiAliasingSettings changed: add the new field to its list below");

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io("Mode", c.Mode);
				io("Fxaa", c.Fxaa);
				io("MsaaSamples", c.MsaaSamples);
			}
		};

		template<> struct Fields<DitherSettings>
		{
			static_assert(sizeof(DitherSettings) == 8, "DitherSettings changed: add the new field to its list below");

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io("Enabled", c.Enabled);
				io("Strength", c.Strength);
			}
		};

		template<> struct Fields<AutoExposureSettings>
		{
			static_assert(sizeof(AutoExposureSettings) == 44, "AutoExposureSettings changed: add the new field to its list below");

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io("Enabled", c.Enabled);
				io("MinLuminanceEV", c.MinLuminanceEV);
				io("MaxLuminanceEV", c.MaxLuminanceEV);
				io("LowPercentile", c.LowPercentile);
				io("HighPercentile", c.HighPercentile);
				io("CentreWeight", c.CentreWeight);
				io("Key", c.Key);
				io("MinExposure", c.MinExposure);
				io("MaxExposure", c.MaxExposure);
				io("AdaptToBrightSpeed", c.AdaptToBrightSpeed);
				io("AdaptToDarkSpeed", c.AdaptToDarkSpeed);
			}
		};

		template<> struct Fields<ColourGradeSettings>
		{
			static_assert(sizeof(ColourGradeSettings) == 72, "ColourGradeSettings changed: add the new field to its list below");

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io("Enabled", c.Enabled);
				io("Temperature", c.Temperature);
				io("Tint", c.Tint);
				io("Contrast", c.Contrast);
				io("Saturation", c.Saturation);
				io("Lift", c.Lift);
				io("Gamma", c.Gamma);
				io("Gain", c.Gain);
				io("Lut", c.Lut);
				io("LutStrength", c.LutStrength);
			}
		};

		template<> struct Fields<PostProcessSettings>
		{
			static_assert(sizeof(PostProcessSettings) == 200, "PostProcessSettings changed: add the new field to its list below");
			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io("Enabled", c.Enabled);
				io.Sub("Tone", c.Tone);
				io.Sub("Bloom", c.Bloom);
				io.Sub("AmbientOcclusion", c.AmbientOcclusion);
				io.Sub("AntiAliasing", c.AntiAliasing);
				io.Sub("Dither", c.Dither);
				io.Sub("AutoExposure", c.AutoExposure);
				io.Sub("Grade", c.Grade);
			}
		};

		template<> struct Fields<Fog>
		{
			static_assert(sizeof(Fog) == 32, "Fog changed: add the new field to its list below");

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io("Mode", c.Mode);
				io("Color", c.Color);
				io("Start", c.Start);
				io("End", c.End);
				io("Density", c.Density);
				io("MaxOpacity", c.MaxOpacity);
			}
		};

		template<> struct Fields<VolumetricFog>
		{
			static_assert(sizeof(VolumetricFog) == 76, "VolumetricFog changed: add the new field to its list below");

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io("Density", c.Density);
				io("BaseHeight", c.BaseHeight);
				io("HeightFalloff", c.HeightFalloff);
				io("Albedo", c.Albedo);
				io("Anisotropy", c.Anisotropy);
				io("AmbientIntensity", c.AmbientIntensity);
				io("LightIntensity", c.LightIntensity);
				io("ScatterTint", c.ScatterTint);
				io("OutsideShadowLight", c.OutsideShadowLight);
				io("NearDistance", c.NearDistance);
				io("MaxDistance", c.MaxDistance);
				io("Temporal", c.Temporal);
				io("LocalLightIntensity", c.LocalLightIntensity);
				io("MaxInScatter", c.MaxInScatter);
				io("ShadowSoftness", c.ShadowSoftness);
			}
		};

		template<> struct Fields<FogVolume>
		{
			static_assert(sizeof(FogVolume) == 156, "FogVolume changed: add the new field to its list below");

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io("Shape", c.Shape);
				io("Mode", c.Mode);
				io("HalfExtents", c.HalfExtents);
				io("Density", c.Density);
				io("Albedo", c.Albedo);
				io("Anisotropy", c.Anisotropy);
				io("ScatterTint", c.ScatterTint);
				io("OutsideShadowLight", c.OutsideShadowLight);
				io("AmbientIntensity", c.AmbientIntensity);
				io("LightIntensity", c.LightIntensity);
				io("LocalLightIntensity", c.LocalLightIntensity);
				io("EdgeFade", c.EdgeFade);
				io("HeightFadeStart", c.HeightFadeStart);
				io("HeightFadeEnd", c.HeightFadeEnd);
				io("HeightBandBottom", c.HeightBandBottom);
				io("HeightBandTop", c.HeightBandTop);
				io("HeightBandMultiplier", c.HeightBandMultiplier);
				io("HeightBandSoftness", c.HeightBandSoftness);
				io("NearFadeStart", c.NearFadeStart);
				io("NearFadeEnd", c.NearFadeEnd);
				io("NearFadeKeep", c.NearFadeKeep);
				io("FarFadeStart", c.FarFadeStart);
				io("FarFadeEnd", c.FarFadeEnd);
				io("FarFadeKeep", c.FarFadeKeep);
				io("MaxInScatter", c.MaxInScatter);
				io("RaymarchSteps", c.RaymarchSteps);
				io("NoiseScale", c.NoiseScale);
				io("NoiseVelocity", c.NoiseVelocity);
				io("NoiseMin", c.NoiseMin);
				io("NoiseMax", c.NoiseMax);
				io("ShadowSoftness", c.ShadowSoftness);
			}
		};

		template<> struct Fields<GIBakeSettings>
		{
			static_assert(sizeof(GIBakeSettings) - sizeof(std::vector<glm::vec3>) == 24, "GIBakeSettings changed: add the new field to its list below");

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io("RaysPerProbe", c.RaysPerProbe);
				io("Bounces", c.Bounces);
				io("SunAngles", c.SunAngles);
				io("Seed", c.Seed);
				io("IncludeEmissive", c.IncludeEmissive);
				io.Vec3List("SunDirections", c.SunDirections);
			}
		};

		template<> struct Fields<MotorParams3D>
		{
			static_assert(sizeof(MotorParams3D) == 12, "MotorParams3D changed: add the new field to its list below");

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io("Stiffness", c.Stiffness);
				io("Damping", c.Damping);
				io("MaxTorque", c.MaxTorque);
			}
		};

		template<> struct Fields<ParticleEventComponent::Binding>
		{
			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io("Event", c.Event);
				io("Emitter", c.Emitter);
				io("Count", c.Count);
				io("Range", c.Range);
			}
		};

		template<> struct Fields<SurfaceOverride>
		{
			static_assert(sizeof(SurfaceOverride) == 28, "SurfaceOverride changed: add the new field to its list below");

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io("EmissiveColor", c.EmissiveColor);
				io("EmissiveStrength", c.EmissiveStrength);
				io("Roughness", c.Roughness);
				io("Specular", c.Specular);
				io("Metallic", c.Metallic);
			}
		};

		template<> struct Fields<SoundAttenuation>
		{
			static_assert(sizeof(SoundAttenuation) == 24, "SoundAttenuation changed: add the new field to its list below");

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io("Model", c.Model);
				io("MinDistance", c.MinDistance);
				io("MaxDistance", c.MaxDistance);
				io("Rolloff", c.Rolloff);
				io("MinGain", c.MinGain);
				io("MaxGain", c.MaxGain);
			}
		};

		// The row table -------------------------------------------------------

		enum class RowKind
		{
			Identity, ///< Rebuilt from the entity's UUID and Name fields, never a component entry.
			Full      ///< Every field is saved.
		};

		template<typename T>
		struct BuiltinSerializer
		{
			static constexpr bool Defined = false;
		};

		template<RowKind K>
		struct Row
		{
			static constexpr bool Defined = true;
			static constexpr RowKind Kind = K;
			static constexpr bool Existing = false;
		};

#define DE_SERIALIZER_ROW(Type, RowKindValue, JsonName) \
		template<> struct BuiltinSerializer<Type> : Row<RowKind::RowKindValue> { static constexpr const char* Name = JsonName; };

		DE_SERIALIZER_ROW(IDComponent, Identity, "ID")
		DE_SERIALIZER_ROW(TagComponent, Identity, "Tag")

#undef DE_SERIALIZER_ROW

		template<> struct BuiltinSerializer<SpriteRendererComponent> : Row<RowKind::Full>
		{
			static constexpr const char* Name = "SpriteRenderer";
			static_assert(sizeof(SpriteRendererComponent) == 24, "SpriteRendererComponent changed: add the new field to its list below");

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io("Color", c.Color);
				io("Texture", c.Texture);
			}
		};

		template<> struct BuiltinSerializer<TextComponent> : Row<RowKind::Full>
		{
			static constexpr const char* Name = "Text";
			static_assert(sizeof(TextComponent) - sizeof(std::string) == 32, "TextComponent changed: add the new field to its list below");

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io("Text", c.Text);
				io("Font", c.Font);
				io("Color", c.Color);
				io("Size", c.Size);
				io("Centered", c.Centered);
			}
		};

		template<> struct BuiltinSerializer<MeshRendererComponent> : Row<RowKind::Full>
		{
			static constexpr const char* Name = "MeshRenderer";
			static_assert(sizeof(MeshRendererComponent) == 88, "MeshRendererComponent changed: add the new field to its list below");

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io("Mesh", c.Mesh);
				io("Color", c.Color);
				io("Visible", c.Visible);
				io("Material", c.Material);
				io("Shadows", c.Shadows);
				io("ShadowGroups", c.ShadowGroups);
				io("CullDistance", c.CullDistance);
				io.Optional("Surface", c.Surface);
				io("Static", c.Static);
			}
		};

		template<> struct BuiltinSerializer<SkinnedMeshRendererComponent> : Row<RowKind::Full>
		{
			static constexpr const char* Name = "SkinnedMeshRenderer";
			static_assert(sizeof(SkinnedMeshRendererComponent) == 48, "SkinnedMeshRendererComponent changed: add the new field to its list below");

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io("Model", c.Model);
				io("Color", c.Color);
				io("Material", c.Material);
				io("Visible", c.Visible);
				io("Shadows", c.Shadows);
				io("ShadowGroups", c.ShadowGroups);
				io("CullDistance", c.CullDistance);
			}
		};

		template<> struct BuiltinSerializer<ParticleEmitterComponent> : Row<RowKind::Full>
		{
			static constexpr const char* Name = "ParticleEmitter";
			static_assert(sizeof(ParticleEmitterComponent) == 24, "ParticleEmitterComponent changed: add the new field to its list below");

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io("Effect", c.Effect);
				io("Playing", c.Playing);
				io("RateScale", c.RateScale);
				io("WorldSpace", c.WorldSpace);
			}
		};

		template<> struct BuiltinSerializer<MeshCollider3DComponent> : Row<RowKind::Full>
		{
			static constexpr const char* Name = "MeshCollider3D";
			static_assert(sizeof(MeshCollider3DComponent) == 24, "MeshCollider3DComponent changed: add the new field to its list below");

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io("Mesh", c.Mesh);
				io("Convex", c.Convex);
				io("Friction", c.Friction);
				io("Restitution", c.Restitution);
			}
		};

		template<> struct BuiltinSerializer<SkyboxComponent> : Row<RowKind::Full>
		{
			static constexpr const char* Name = "Skybox";
			static_assert(sizeof(SkyboxComponent) == 32, "SkyboxComponent changed: add the new field to its list below");

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io("Environment", c.Environment);
				io("Intensity", c.Intensity);
				io("Rotation", c.Rotation);
				io("Visible", c.Visible);
				io("Lighting", c.Lighting);
				io("LightingIntensity", c.LightingIntensity);
				io("FollowSun", c.FollowSun);
				io("TintSun", c.TintSun);
				io("Enabled", c.Enabled);
			}
		};

		template<> struct BuiltinSerializer<AudioSourceComponent> : Row<RowKind::Full>
		{
			static constexpr const char* Name = "AudioSource";
			static_assert(sizeof(AudioSourceComponent) == 64, "AudioSourceComponent changed: add the new field to its list below");

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io("Clip", c.Clip);
				io("Volume", c.Volume);
				io("Pitch", c.Pitch);
				io("Looping", c.Looping);
				io("Spatialized", c.Spatialized);
				io.Optional("Attenuation", c.Attenuation);
				io("PlayOnStart", c.PlayOnStart);
				io("Bus", c.Bus);
			}
		};

		template<> struct BuiltinSerializer<TransformComponent> : Row<RowKind::Full>
		{
			static constexpr const char* Name = "Transform";
			static constexpr bool Existing = true;
			static_assert(sizeof(TransformComponent) == 24, "TransformComponent changed: add the new field to its list below");

			static bool IsDefault(const TransformComponent& c)
			{
				return c.Position == glm::vec3(0.0f) && c.Rotation == 0.0f && c.Size == glm::vec2(1.0f);
			}

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io("Position", c.Position);
				io("Rotation", c.Rotation);
				io("Size", c.Size);
			}
		};

		template<> struct BuiltinSerializer<CircleRendererComponent> : Row<RowKind::Full>
		{
			static constexpr const char* Name = "CircleRenderer";
			static_assert(sizeof(CircleRendererComponent) == 24, "CircleRendererComponent changed: add the new field to its list below");

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io("Color", c.Color);
				io("Thickness", c.Thickness);
				io("Fade", c.Fade);
			}
		};

		template<> struct BuiltinSerializer<CameraComponent> : Row<RowKind::Full>
		{
			static constexpr const char* Name = "Camera";
			static_assert(sizeof(CameraComponent) == 32, "CameraComponent changed: add the new field to its list below");

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io("Type", c.Type);
				io("OrthographicSize", c.OrthographicSize);
				io("OrthoNear", c.OrthoNear);
				io("OrthoFar", c.OrthoFar);
				io("FOV", c.FOV);
				io("PerspNear", c.PerspNear);
				io("PerspFar", c.PerspFar);
				io("Primary", c.Primary);
			}
		};

		template<> struct BuiltinSerializer<PostProcessComponent> : Row<RowKind::Full>
		{
			static constexpr const char* Name = "PostProcess";
			// ResetAutoExposure is a one-frame request, never saved.
			static_assert(sizeof(PostProcessComponent) == 208, "PostProcessComponent changed: add the new field to its list below");

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io.Sub("Settings", c.Settings);
			}
		};

		template<> struct BuiltinSerializer<RigidBody2DComponent> : Row<RowKind::Full>
		{
			static constexpr const char* Name = "RigidBody2D";
			static_assert(sizeof(RigidBody2DComponent) == 8, "RigidBody2DComponent changed: add the new field to its list below");

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io("Type", c.Type);
				io("FixedRotation", c.FixedRotation);
				io("Interpolate", c.Interpolate);
			}
		};

		template<> struct BuiltinSerializer<BoxCollider2DComponent> : Row<RowKind::Full>
		{
			static constexpr const char* Name = "BoxCollider2D";
			static_assert(sizeof(BoxCollider2DComponent) == 28, "BoxCollider2DComponent changed: add the new field to its list below");

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io("Offset", c.Offset);
				io("HalfExtents", c.HalfExtents);
				io("Density", c.Density);
				io("Friction", c.Friction);
				io("Restitution", c.Restitution);
			}
		};

		template<> struct BuiltinSerializer<CircleCollider2DComponent> : Row<RowKind::Full>
		{
			static constexpr const char* Name = "CircleCollider2D";
			static_assert(sizeof(CircleCollider2DComponent) == 24, "CircleCollider2DComponent changed: add the new field to its list below");

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io("Offset", c.Offset);
				io("Radius", c.Radius);
				io("Density", c.Density);
				io("Friction", c.Friction);
				io("Restitution", c.Restitution);
			}
		};

		template<> struct BuiltinSerializer<Transform3DComponent> : Row<RowKind::Full>
		{
			static constexpr const char* Name = "Transform3D";
			static_assert(sizeof(Transform3DComponent) == 40, "Transform3DComponent changed: add the new field to its list below");

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io("Position", c.Position);
				io("Rotation", c.Rotation);
				io("Scale", c.Scale);
			}
		};

		template<> struct BuiltinSerializer<AnimatorComponent> : Row<RowKind::Full>
		{
			static constexpr const char* Name = "Animator";

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io("DefaultClip", c.DefaultClip);
				io("PlayOnStart", c.PlayOnStart);
				io("Speed", c.Speed);
				io("Enabled", c.Enabled);
				io("RootMotion", c.RootMotion);
				io("ApplyRootMotion", c.ApplyRootMotion);
				io("CullingMode", c.CullingMode);
			}
		};

		template<> struct BuiltinSerializer<ParticleEventComponent> : Row<RowKind::Full>
		{
			static constexpr const char* Name = "ParticleEvent";

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io.List("Bindings", c.Bindings);
			}
		};

		template<> struct BuiltinSerializer<RigidBody3DComponent> : Row<RowKind::Full>
		{
			static constexpr const char* Name = "RigidBody3D";
			static_assert(sizeof(RigidBody3DComponent) == 24, "RigidBody3DComponent changed: add the new field to its list below");

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io("Type", c.Type);
				io("ContinuousCollision", c.ContinuousCollision);
				io("IsSensor", c.IsSensor);
				io("QueryLayers", c.QueryLayers);
				io("Interpolate", c.Interpolate);
				io("CollisionGroup", c.CollisionGroup);
				io("CollideWithinGroup", c.CollideWithinGroup);
			}
		};

		template<> struct BuiltinSerializer<Constraint3DComponent> : Row<RowKind::Full>
		{
			static constexpr const char* Name = "Constraint3D";
			static_assert(sizeof(Constraint3DComponent) == 184, "Constraint3DComponent changed: add the new field to its list below");

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io("Type", c.Type);
				io("Other", c.Other);
				io("AnchorA", c.AnchorA);
				io("AnchorB", c.AnchorB);
				io("AxisA", c.AxisA);
				io("AxisB", c.AxisB);
				io("NormalAxisA", c.NormalAxisA);
				io("NormalAxisB", c.NormalAxisB);
				io("MinLimit", c.MinLimit);
				io("MaxLimit", c.MaxLimit);
				io("SwingLimitY", c.SwingLimitY);
				io("SwingLimitZ", c.SwingLimitZ);
				io("TwistMin", c.TwistMin);
				io("TwistMax", c.TwistMax);
				io("CollideConnected", c.CollideConnected);
				io("BreakForce", c.BreakForce);
				io("BreakTorque", c.BreakTorque);
				io("MotorMode", c.MotorMode);
				io.Sub("Motor", c.Motor);
				io.Sub("TwistMotor", c.TwistMotor);
				io("TargetRotation", c.TargetRotation);
				io("TargetAngularVelocity", c.TargetAngularVelocity);
			}
		};

		template<> struct BuiltinSerializer<RagdollComponent> : Row<RowKind::Full>
		{
			static constexpr const char* Name = "Ragdoll";

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io("Blend", c.Blend);
				io("Strength", c.Strength);
				io("DriveFrequency", c.DriveFrequency);
				io("DriveToAnimation", c.DriveToAnimation);
				io("TotalMass", c.TotalMass);
				io("CollideWithinRagdoll", c.CollideWithinRagdoll);
				io("Recipe", c.Recipe);
			}
		};

		template<> struct BuiltinSerializer<BoxCollider3DComponent> : Row<RowKind::Full>
		{
			static constexpr const char* Name = "BoxCollider3D";
			static_assert(sizeof(BoxCollider3DComponent) == 20, "BoxCollider3DComponent changed: add the new field to its list below");

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io("HalfExtents", c.HalfExtents);
				io("Friction", c.Friction);
				io("Restitution", c.Restitution);
			}
		};

		template<> struct BuiltinSerializer<SphereCollider3DComponent> : Row<RowKind::Full>
		{
			static constexpr const char* Name = "SphereCollider3D";
			static_assert(sizeof(SphereCollider3DComponent) == 12, "SphereCollider3DComponent changed: add the new field to its list below");

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io("Radius", c.Radius);
				io("Friction", c.Friction);
				io("Restitution", c.Restitution);
			}
		};

		template<> struct BuiltinSerializer<CapsuleCollider3DComponent> : Row<RowKind::Full>
		{
			static constexpr const char* Name = "CapsuleCollider3D";
			static_assert(sizeof(CapsuleCollider3DComponent) == 16, "CapsuleCollider3DComponent changed: add the new field to its list below");

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io("Radius", c.Radius);
				io("HalfHeight", c.HalfHeight);
				io("Friction", c.Friction);
				io("Restitution", c.Restitution);
			}
		};

		template<> struct BuiltinSerializer<CharacterController3DComponent> : Row<RowKind::Full>
		{
			static constexpr const char* Name = "CharacterController3D";
			static_assert(sizeof(CharacterController3DComponent) == 20, "CharacterController3DComponent changed: add the new field to its list below");

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io("Radius", c.Radius);
				io("Height", c.Height);
				io("StepHeight", c.StepHeight);
				io("MaxSlopeAngle", c.MaxSlopeAngle);
				io("CollideWithCharacters", c.CollideWithCharacters);
			}
		};

		template<> struct BuiltinSerializer<DirectionalLightComponent> : Row<RowKind::Full>
		{
			static constexpr const char* Name = "DirectionalLight";
			static_assert(sizeof(DirectionalLightComponent) == 56, "DirectionalLightComponent changed: add the new field to its list below");

			DE_SUPPRESS_DEPRECATED_BEGIN
			static float GetAmbient(const DirectionalLightComponent& c) { return c.Ambient; }
			static void SetAmbient(DirectionalLightComponent& c, float value) { c.Ambient = value; }
			DE_SUPPRESS_DEPRECATED_END

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io("Direction", c.Direction);
				io("Color", c.Color);
				io("Intensity", c.Intensity);
				io("CastShadows", c.CastShadows);
				io("ShadowStrength", c.ShadowStrength);
				io("ShadowCasterGroups", c.ShadowCasterGroups);
				io("VolumetricIntensity", c.VolumetricIntensity);
				io("ShadowCascadeUpdateInterval", c.ShadowCascadeUpdateInterval);
				io("SourceAngle", c.SourceAngle);

				float ambient = GetAmbient(c);
				if constexpr (Io::Writing)
				{
					if (ambient != 0.0f)
						io("Ambient", ambient);
				}
				else
				{
					io("Ambient", ambient);
					SetAmbient(c, ambient);
				}
			}
		};

		template<> struct BuiltinSerializer<AmbientLightComponent> : Row<RowKind::Full>
		{
			static constexpr const char* Name = "AmbientLight";
			static_assert(sizeof(AmbientLightComponent) == 16, "AmbientLightComponent changed: add the new field to its list below");

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io("Color", c.Color);
				io("Intensity", c.Intensity);
			}
		};

		template<> struct BuiltinSerializer<PointLightComponent> : Row<RowKind::Full>
		{
			static constexpr const char* Name = "PointLight";
			static_assert(sizeof(PointLightComponent) == 48, "PointLightComponent changed: add the new field to its list below");

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io("Color", c.Color);
				io("Intensity", c.Intensity);
				io("Range", c.Range);
				io("Enabled", c.Enabled);
				io("CastShadows", c.CastShadows);
				io("ShadowStrength", c.ShadowStrength);
				io("ShadowCasterGroups", c.ShadowCasterGroups);
				io("VolumetricIntensity", c.VolumetricIntensity);
				io("FalloffMode", c.FalloffMode);
				io("CoreRadius", c.CoreRadius);
				io("SourceRadius", c.SourceRadius);
			}
		};

		template<> struct BuiltinSerializer<SpotLightComponent> : Row<RowKind::Full>
		{
			static constexpr const char* Name = "SpotLight";
			static_assert(sizeof(SpotLightComponent) == 60, "SpotLightComponent changed: add the new field to its list below");

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io("Color", c.Color);
				io("Intensity", c.Intensity);
				io("Range", c.Range);
				io("InnerConeAngle", c.InnerConeAngle);
				io("OuterConeAngle", c.OuterConeAngle);
				io("Direction", c.Direction);
				io("Enabled", c.Enabled);
				io("CastShadows", c.CastShadows);
				io("ShadowStrength", c.ShadowStrength);
				io("ShadowCasterGroups", c.ShadowCasterGroups);
				io("VolumetricIntensity", c.VolumetricIntensity);
				io("SourceRadius", c.SourceRadius);
			}
		};

		template<> struct BuiltinSerializer<FogComponent> : Row<RowKind::Full>
		{
			static constexpr const char* Name = "Fog";
			static_assert(sizeof(FogComponent) == 116, "FogComponent changed: add the new field to its list below");

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io.Sub("Settings", c.Settings);
				io("UseClearColor", c.UseClearColor);
				io("Enabled", c.Enabled);
				io.Optional("Volumetric", c.Volumetric);
			}
		};

		template<> struct BuiltinSerializer<DayNightCycleComponent> : Row<RowKind::Full>
		{
			static constexpr const char* Name = "DayNightCycle";
			static_assert(sizeof(DayNightCycleComponent) == 120, "DayNightCycleComponent changed: add the new field to its list below");

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io("TimeOfDay", c.TimeOfDay);
				io("DayLength", c.DayLength);
				io("PathYaw", c.PathYaw);
				io("PathTilt", c.PathTilt);
				io("SunColor", c.SunColor);
				io("SunIntensity", c.SunIntensity);
				io("SunCastShadows", c.SunCastShadows);
				io("SunShadowStrength", c.SunShadowStrength);
				io("SunVolumetricIntensity", c.SunVolumetricIntensity);
				io("SunSourceAngle", c.SunSourceAngle);
				io("MoonColor", c.MoonColor);
				io("MoonIntensity", c.MoonIntensity);
				io("MoonVolumetricIntensity", c.MoonVolumetricIntensity);
				io("MoonCastShadows", c.MoonCastShadows);
				io("MoonShadowStrength", c.MoonShadowStrength);
				io("MoonSourceAngle", c.MoonSourceAngle);
				io("MoonPhase", c.MoonPhase);
				io("MoonDiscRadius", c.MoonDiscRadius);
				io("MoonDiscIntensity", c.MoonDiscIntensity);
				io("StarIntensity", c.StarIntensity);
				io("StarDensity", c.StarDensity);
				io("NightAmbientColor", c.NightAmbientColor);
				io("NightAmbientIntensity", c.NightAmbientIntensity);
				io("Enabled", c.Enabled);
			}
		};

		template<> struct BuiltinSerializer<FogVolumeComponent> : Row<RowKind::Full>
		{
			static constexpr const char* Name = "FogVolume";
			static_assert(sizeof(FogVolumeComponent) == 160, "FogVolumeComponent changed: add the new field to its list below");

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io.Sub("Settings", c.Settings);
				io("Enabled", c.Enabled);
			}
		};

		template<> struct BuiltinSerializer<GIVolumeComponent> : Row<RowKind::Full>
		{
			static constexpr const char* Name = "GIVolume";
			static_assert(sizeof(GIVolumeComponent) - sizeof(std::vector<glm::vec3>) == 80, "GIVolumeComponent changed: add the new field to its list below");

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io("Size", c.Size);
				io("Spacing", c.Spacing);
				io("Data", c.Data);
				io("Intensity", c.Intensity);
				io("NormalBias", c.NormalBias);
				io("ViewBias", c.ViewBias);
				io("Priority", c.Priority);
				io("PathTolerance", c.PathTolerance);
				io("Enabled", c.Enabled);
				io.Sub("Bake", c.Bake);
			}
		};

		template<> struct BuiltinSerializer<AudioListenerComponent> : Row<RowKind::Full>
		{
			static constexpr const char* Name = "AudioListener";
			static_assert(sizeof(AudioListenerComponent) == 1, "AudioListenerComponent changed: add the new field to its list below");

			template<typename Io, typename C> static void Visit(Io& io, C& c)
			{
				io("Primary", c.Primary);
			}
		};

		template<typename T>
		struct RowCheck
		{
			static_assert(BuiltinSerializer<T>::Defined, "A built-in component has no SceneSerializer row: add a BuiltinSerializer specialisation for it in SceneSerializer.cpp");
			static constexpr bool Value = true;
		};

		template<typename... Ts>
		constexpr bool CheckRows(Internal::TypeList<Ts...>)
		{
			return (RowCheck<Ts>::Value && ...);
		}

		template<typename... Ts>
		constexpr bool UniqueRowNames(Internal::TypeList<Ts...>)
		{
			const std::array<std::string_view, sizeof...(Ts)> names{ std::string_view(BuiltinSerializer<Ts>::Name)... };
			for (size_t i = 0; i < names.size(); i++)
			{
				for (size_t j = i + 1; j < names.size(); j++)
				{
					if (names[i] == names[j])
						return false;
				}
			}
			return true;
		}

		static_assert(CheckRows(Internal::BuiltinComponents{}));
		static_assert(UniqueRowNames(Internal::BuiltinComponents{}), "Two SceneSerializer rows share a JSON name");

		struct ComponentRow
		{
			const char* Name;
			RowKind Kind;
			void (*Write)(Entity, SaveData&, WriteCtx&);
			void (*Read)(Entity, const SaveData&, ReadCtx&);
		};

		template<typename T>
		void WriteFull(Entity entity, SaveData& components, WriteCtx& ctx)
		{
			using S = BuiltinSerializer<T>;
			if (!entity.HasComponent<T>())
				return;

			const T& component = entity.GetComponent<T>();
			if constexpr (requires { S::IsDefault(component); })
			{
				if (S::IsDefault(component))
					return;
			}

			ctx.Component = S::Name;
			SaveData object = SaveData::MakeObject();
			WriteIo io{ object, ctx };
			S::Visit(io, component);
			components[S::Name] = std::move(object);
		}

		template<typename T>
		void ReadFull(Entity entity, const SaveData& in, ReadCtx& ctx)
		{
			using S = BuiltinSerializer<T>;
			T value;
			if constexpr (S::Existing)
				value = entity.GetComponent<T>();

			ctx.Component = S::Name;
			ReadIo io{ in, ctx };
			S::Visit(io, value);
			io.WarnUnknown();

			if constexpr (S::Existing)
				entity.GetComponent<T>() = value;
			else
				entity.AddComponent<T>(value);
		}

		template<typename T>
		ComponentRow MakeRow()
		{
			using S = BuiltinSerializer<T>;
			ComponentRow row{ S::Name, S::Kind, nullptr, nullptr };
			if constexpr (S::Kind == RowKind::Full)
			{
				row.Write = &WriteFull<T>;
				row.Read = &ReadFull<T>;
			}
			return row;
		}

		template<typename... Ts>
		std::vector<ComponentRow> BuildRows(Internal::TypeList<Ts...>)
		{
			return { MakeRow<Ts>()... };
		}

		const std::vector<ComponentRow>& Rows()
		{
			static const std::vector<ComponentRow> s_Rows = BuildRows(Internal::BuiltinComponents{});
			return s_Rows;
		}

		const std::unordered_map<std::string_view, const ComponentRow*>& RowsByName()
		{
			static const std::unordered_map<std::string_view, const ComponentRow*> s_ByName = []
			{
				std::unordered_map<std::string_view, const ComponentRow*> byName;
				for (const ComponentRow& row : Rows())
				{
					if (row.Kind != RowKind::Identity)
						byName.emplace(row.Name, &row);
				}
				return byName;
			}();
			return s_ByName;
		}

		// Game components and scripts -----------------------------------------

		struct CustomRow
		{
			std::string Name;
			std::uint32_t TypeIndex;
			std::function<bool(Entity)> Has;
			std::function<void(Entity, SaveData&)> Write;
			std::function<void(Entity, const SaveData&, const SceneReadContext&)> Read;
		};

		struct CustomRegistry
		{
			std::vector<CustomRow> Rows;
			std::unordered_map<std::string, size_t> ByName;
			std::unordered_map<std::uint32_t, size_t> ByType;
		};

		CustomRegistry& Custom()
		{
			static CustomRegistry s_Registry;
			return s_Registry;
		}

		struct ScriptRow
		{
			std::string Name;
			std::type_index Type;
			std::function<void(Entity)> Attach;
		};

		struct ScriptRegistry
		{
			std::vector<ScriptRow> Rows;
			std::unordered_map<std::string, size_t> ByName;
			std::unordered_map<std::type_index, size_t> ByType;
		};

		ScriptRegistry& Scripts()
		{
			static ScriptRegistry s_Registry;
			return s_Registry;
		}

		void RegistrationRefused(std::string_view name, const char* reason)
		{
			DE_CORE_WARN("SceneSerializer: '{}' was not registered: {}", name, reason);
		}

		// Entities ------------------------------------------------------------

		SaveData WriteEntity(Entity entity, WriteCtx& ctx, bool writeParent = true)
		{
			ctx.Owner = OwnerText(entity);
			SaveData object = SaveData::MakeObject();
			object["UUID"] = std::to_string(static_cast<uint64_t>(entity.GetUUID()));
			object["Name"] = entity.GetName();

			const Entity parent = writeParent ? entity.GetParent() : Entity();
			if (parent)
			{
				object["Parent"] = std::to_string(static_cast<uint64_t>(parent.GetUUID()));
				const std::string joint = entity.GetParentJoint();
				if (!joint.empty())
					object["Joint"] = joint;
			}

			if (!entity.IsActive())
				object["Active"] = false;

			SaveData components = SaveData::MakeObject();
			for (const ComponentRow& row : Rows())
			{
				if (row.Write)
					row.Write(entity, components, ctx);
			}
			const CustomRegistry& custom = Custom();
			for (const CustomRow& row : custom.Rows)
			{
				if (!row.Has(entity))
					continue;
				ctx.Component = row.Name;
				SaveData fields = SaveData::MakeObject();
				row.Write(entity, fields);
				components[row.Name] = std::move(fields);
			}

			std::vector<std::uint32_t> present;
			Internal::SceneSerializerAccess::ListCustomComponents(entity, present);
			for (const std::uint32_t index : present)
			{
				if (custom.ByType.find(index) == custom.ByType.end())
					ctx.WarnOnce("a game component (type index " + std::to_string(index) + ") has no SceneSerializer::RegisterComponent registration and was skipped");
			}
			object["Components"] = std::move(components);

			if (const ScriptableEntity* script = entity.GetScript<ScriptableEntity>())
			{
				const std::type_index type(typeid(*script));
				const ScriptRegistry& scripts = Scripts();
				const auto it = scripts.ByType.find(type);
				if (it != scripts.ByType.end())
					object["Script"] = scripts.Rows[it->second].Name;
				else
					ctx.WarnOnce("script type " + Internal::ReadableTypeName(typeid(*script)) + " has no SceneSerializer::RegisterScript registration and was skipped");
			}
			ctx.Owner.clear();
			return object;
		}

		void WriteSubtree(Entity root, WriteCtx& ctx, SaveData& out, bool writeRootParent = true)
		{
			std::vector<Entity> pending{ root };
			bool isRoot = true;
			while (!pending.empty())
			{
				const Entity entity = pending.back();
				pending.pop_back();
				out.Push(WriteEntity(entity, ctx, writeRootParent || !isRoot));
				isRoot = false;

				const std::vector<Entity> children = entity.GetChildren();
				for (auto it = children.rbegin(); it != children.rend(); ++it)
					pending.push_back(*it);
			}
		}

		void ReadComponents(Entity entity, const SaveData& components, ReadCtx& ctx)
		{
			const auto& byName = RowsByName();
			for (size_t i = 0; i < components.Size(); i++)
			{
				const std::string_view name = components.GetKey(i);
				const auto it = byName.find(name);
				if (it == byName.end())
				{
					const CustomRegistry& custom = Custom();
					if (const auto game = custom.ByName.find(std::string(name)); game != custom.ByName.end())
					{
						const SaveData& fields = components.At(i);
						if (!fields.IsObject())
						{
							ctx.Warn("component '" + std::string(name) + "' is not an object and was skipped");
							continue;
						}
						ctx.Component = name;
						const SceneReadContext context = Internal::SceneSerializerAccess::MakeContext(ctx.Remap);
						const auto read = custom.Rows[game->second].Read;
						read(entity, fields, context);
						continue;
					}
					ctx.Warn("unknown component '" + std::string(name) + "' was skipped");
					continue;
				}

				const SaveData& value = components.At(i);
				if (!value.IsObject())
				{
					ctx.Warn("component '" + std::string(name) + "' is not an object and was skipped");
					continue;
				}

				it->second->Read(entity, value, ctx);
			}
		}

		bool IsAncestorOrSelf(Entity candidate, Entity entity)
		{
			const UUID target = entity.GetUUID();
			for (Entity walk = candidate; walk; walk = walk.GetParent())
			{
				if (walk.GetUUID() == target)
					return true;
			}
			return false;
		}

		enum class ReadMode
		{
			Scene,
			// One root: the first entity's Parent and Joint are ignored and any other entity left without a parent is parented to it.
			Prefab
		};

		// The entities created, in file order.
		std::vector<Entity> ReadEntities(Scene& scene, const SaveData& list, ReadCtx& ctx, ReadMode mode = ReadMode::Scene)
		{
			struct Created
			{
				Entity Handle;
				const SaveData* Source;
			};

			std::vector<Created> created;
			std::unordered_map<UUID, Entity> byFileId;

			for (size_t i = 0; i < list.Size(); i++)
			{
				const SaveData& source = list.At(i);
				if (!source.IsObject())
				{
					ctx.Warn("entity " + std::to_string(i) + " is not an object and was skipped");
					continue;
				}

				UUID fileId;
				if (const SaveData* idValue = source.Find("UUID"))
					ParseUuid(*idValue, fileId);

				UUID id = ctx.Map(fileId);
				if (static_cast<uint64_t>(id) == 0 || scene.GetEntityByUUID(id))
				{
					ctx.Warn("entity " + std::to_string(i) + " has a missing or duplicate UUID and got a new one");
					id = UUID::Generate();
				}

				Entity entity = scene.CreateEntityWithUUID(id, source.Get("Name", ""));
				if (!entity)
					continue;

				if (static_cast<uint64_t>(fileId) != 0)
					byFileId.emplace(fileId, entity);
				created.push_back({ entity, &source });

				// A prefab's file UUID is stable across spawns where the entity's own is not, so a warning is not repeated per instance.
				const std::string owner = mode == ReadMode::Prefab
					? "entity '" + entity.GetName() + "' " + std::to_string(static_cast<uint64_t>(fileId))
					: OwnerText(entity);

				if (const SaveData* components = source.Find("Components"))
				{
					if (components->IsObject())
					{
						ctx.Owner = owner;
						ReadComponents(entity, *components, ctx);
						ctx.Owner.clear();
					}
					else
						ctx.Warn("entity " + std::to_string(i) + " has a Components value that is not an object");
				}

				if (const SaveData* script = source.Find("Script"); script && !script->IsNull())
				{
					if (script->IsString())
						ctx.PendingScripts.emplace_back(entity, script->AsString());
					else
					{
						ctx.Owner = owner;
						ctx.Warn("the Script value is not a string and was skipped");
						ctx.Owner.clear();
					}
				}
			}

			const bool singleRoot = mode == ReadMode::Prefab && !created.empty();
			for (size_t i = singleRoot ? 1 : 0; i < created.size(); i++)
			{
				const Created& item = created[i];
				const SaveData* parentValue = item.Source->Find("Parent");
				const std::string stays = singleRoot ? "it is parented to the prefab's root" : "it stays a root";
				bool parented = false;

				if (parentValue && !parentValue->IsNull())
				{
					UUID parentFileId;
					if (!ParseUuid(*parentValue, parentFileId))
						ctx.Warn("entity '" + item.Handle.GetName() + "' has a Parent that is not a UUID; " + stays);
					else if (const auto it = byFileId.find(parentFileId); it == byFileId.end())
						ctx.Warn("entity '" + item.Handle.GetName() + "' names a parent that is not in the file; " + stays);
					else if (IsAncestorOrSelf(it->second, item.Handle))
						ctx.Warn("entity '" + item.Handle.GetName() + "' would be its own ancestor; " + stays);
					else
					{
						Entity child = item.Handle;
						child.SetParent(it->second, item.Source->Get("Joint", ""), false);
						parented = true;
					}
				}

				if (singleRoot && !parented)
				{
					Entity child = item.Handle;
					child.SetParent(created.front().Handle, std::string_view(), false);
				}
			}

			for (const Created& item : created)
			{
				if (!item.Source->Get("Active", true))
				{
					Entity entity = item.Handle;
					entity.SetActive(false);
				}
			}

			std::vector<Entity> entities;
			entities.reserve(created.size());
			for (const Created& item : created)
				entities.push_back(item.Handle);
			return entities;
		}

		size_t HierarchyDepth(Entity entity)
		{
			size_t depth = 0;
			for (Entity walk = entity.GetParent(); walk; walk = walk.GetParent())
				depth++;
			return depth;
		}

		void AttachPendingScripts(ReadCtx& ctx)
		{
			std::vector<std::pair<size_t, size_t>> order;
			order.reserve(ctx.PendingScripts.size());
			for (size_t i = 0; i < ctx.PendingScripts.size(); i++)
				order.emplace_back(ctx.PendingScripts[i].first.IsValid() ? HierarchyDepth(ctx.PendingScripts[i].first) : 0, i);
			std::stable_sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first < b.first; });

			const ScriptRegistry& scripts = Scripts();
			for (const auto& [depth, index] : order)
			{
				const auto& [entity, name] = ctx.PendingScripts[index];
				const auto it = scripts.ByName.find(name);
				if (it == scripts.ByName.end())
				{
					ctx.WarnOnce("script '" + name + "' has no SceneSerializer::RegisterScript registration and was skipped");
					continue;
				}
				if (entity.IsValid())
				{
					const auto attach = scripts.Rows[it->second].Attach;
					attach(entity);
				}
			}
			ctx.PendingScripts.clear();
		}

		// Mirror the member initialisers in Scene.h; a unit test loads a file with no Scene block to keep them equal.
		const glm::vec4 k_DefaultClearColor{ 0.0f, 0.0f, 0.0f, 1.0f };
		const glm::vec2 k_DefaultGravity2D{ 0.0f, -9.81f };
		const glm::vec3 k_DefaultGravity3D{ 0.0f, -9.81f, 0.0f };

		std::string MakeUnreadable(const std::filesystem::path& path, const std::string& reason)
		{
			return "cannot read '" + Internal::PathToUtf8(path) + "': " + reason;
		}

	}

	SaveData SceneSerializer::ToSaveData(const Scene& scene)
	{
		return ToSaveDataImpl(scene, nullptr);
	}

	SaveData SceneSerializer::ToSaveData(const Scene& scene, const SceneResources& resources)
	{
		return ToSaveDataImpl(scene, &resources);
	}

	SaveData SceneSerializer::ToSaveDataImpl(const Scene& scene, const SceneResources* resources)
	{
		Scene& mutableScene = const_cast<Scene&>(scene);
		WriteCtx ctx;
		ctx.Resources = resources;
		ctx.Component = "Scene";

		SaveData root = SaveData::MakeObject();
		root["Version"] = k_FormatVersion;

		SaveData settings = SaveData::MakeObject();
		WriteIo settingsIo{ settings, ctx };
		settingsIo("ClearColor", scene.GetClearColor());
		settingsIo("Gravity2D", scene.GetGravity2D());
		settingsIo("Gravity3D", scene.GetGravity3D());
		root["Scene"] = std::move(settings);

		SaveData entities = SaveData::MakeArray();
		const entt::sparse_set& ids = mutableScene.m_Data->Registry.storage<IDComponent>();
		for (size_t i = 0; i < ids.size(); i++)
		{
			const Entity entity = mutableScene.Wrap(static_cast<std::uint32_t>(ids[i]));
			if (!entity.GetParent())
				WriteSubtree(entity, ctx, entities);
		}
		root["Entities"] = std::move(entities);
		return root;
	}

	SaveData SceneSerializer::ToPrefabData(Entity root, std::string* error)
	{
		return ToPrefabDataImpl(root, nullptr, error);
	}

	SaveData SceneSerializer::ToPrefabData(Entity root, const SceneResources& resources, std::string* error)
	{
		return ToPrefabDataImpl(root, &resources, error);
	}

	SaveData SceneSerializer::ToPrefabDataImpl(Entity root, const SceneResources* resources, std::string* error)
	{
		if (!root.IsValid())
		{
			const std::string message = "cannot write a prefab: the root entity is not valid";
			DE_CORE_ERROR("SceneSerializer: {}", message);
			if (error)
				*error = message;
			return SaveData();
		}

		std::unordered_set<UUID> subtree;
		std::vector<Entity> pending{ root };
		while (!pending.empty())
		{
			const Entity entity = pending.back();
			pending.pop_back();
			subtree.insert(entity.GetUUID());
			for (const Entity& child : entity.GetChildren())
				pending.push_back(child);
		}

		WriteCtx ctx;
		ctx.Resources = resources;
		ctx.Subtree = &subtree;

		SaveData entities = SaveData::MakeArray();
		WriteSubtree(root, ctx, entities, false);

		SaveData data = SaveData::MakeObject();
		data["Version"] = k_FormatVersion;
		data["Entities"] = std::move(entities);
		return data;
	}

	bool SceneSerializer::SavePrefab(Entity root, const std::filesystem::path& path)
	{
		const SaveData data = ToPrefabDataImpl(root, nullptr, nullptr);
		return !data.IsNull() && data.WriteFile(path);
	}

	bool SceneSerializer::SavePrefab(Entity root, const std::filesystem::path& path, const SceneResources& resources)
	{
		const SaveData data = ToPrefabDataImpl(root, &resources, nullptr);
		return !data.IsNull() && data.WriteFile(path);
	}

	bool SceneSerializer::FromSaveData(Scene& scene, const SaveData& data, std::string* error)
	{
		return FromSaveDataImpl(scene, data, nullptr, error);
	}

	bool SceneSerializer::FromSaveData(Scene& scene, const SaveData& data, SceneResources& resources, std::string* error)
	{
		return FromSaveDataImpl(scene, data, &resources, error);
	}

	bool SceneSerializer::FromSaveDataImpl(Scene& scene, const SaveData& data, SceneResources* resources, std::string* error)
	{
		const auto fail = [error](std::string message)
		{
			DE_CORE_ERROR("SceneSerializer: {}", message);
			if (error)
				*error = std::move(message);
			return false;
		};

		if (scene.m_Data->Updating || scene.m_EachDepth > 0 || scene.m_Data->FlushingDestroys || scene.m_Data->Scripts.InCallback())
			return fail("the scene is updating, inside a View's Each or inside a script callback; load it between updates");

		if (!data.IsObject())
			return fail("not a scene file: the top level is not an object");

		const SaveData* version = data.Find("Version");
		if (!version || !version->IsInt())
			return fail("the scene file has no integer Version");
		if (version->AsInt() < 1 || version->AsInt() > k_FormatVersion)
			return fail("unsupported scene file version " + std::to_string(version->AsInt()) + "; this build reads 1 to " + std::to_string(k_FormatVersion));

		const SaveData* entities = data.Find("Entities");
		if (!entities || !entities->IsArray())
			return fail("the scene file has no Entities array");

		scene.Clear();

		ReadCtx ctx;
		ctx.Resources = resources;
		ctx.Component = "Scene";
		glm::vec4 clearColor = k_DefaultClearColor;
		glm::vec2 gravity2D = k_DefaultGravity2D;
		glm::vec3 gravity3D = k_DefaultGravity3D;
		if (const SaveData* settings = data.Find("Scene"); settings && settings->IsObject())
		{
			ReadIo io{ *settings, ctx };
			io("ClearColor", clearColor);
			io("Gravity2D", gravity2D);
			io("Gravity3D", gravity3D);
			io.WarnUnknown();
		}
		scene.SetClearColor(clearColor);
		scene.SetGravity(gravity2D);
		scene.SetGravity(gravity3D);

		ReadEntities(scene, *entities, ctx);
		AttachPendingScripts(ctx);
		return true;
	}

	bool SceneSerializer::RegisterComponentImpl(
		std::string_view name, std::uint32_t typeIndex, std::function<bool(Entity)> has,
		std::function<void(Entity, SaveData&)> write, std::function<void(Entity, const SaveData&, const SceneReadContext&)> read)
	{
		if (name.empty())
		{
			RegistrationRefused(name, "the name is empty");
			return false;
		}
		if (!has || !write || !read)
		{
			RegistrationRefused(name, "the write or read callback is empty");
			return false;
		}
		for (const ComponentRow& row : Rows())
		{
			if (name == row.Name)
			{
				RegistrationRefused(name, "that is the name of a built-in component");
				return false;
			}
		}

		CustomRegistry& registry = Custom();
		if (registry.ByName.find(std::string(name)) != registry.ByName.end())
		{
			RegistrationRefused(name, "the name is already registered");
			return false;
		}
		if (registry.ByType.find(typeIndex) != registry.ByType.end())
		{
			RegistrationRefused(name, "the component type is already registered under another name");
			return false;
		}

		registry.ByName.emplace(std::string(name), registry.Rows.size());
		registry.ByType.emplace(typeIndex, registry.Rows.size());
		registry.Rows.push_back({ std::string(name), typeIndex, std::move(has), std::move(write), std::move(read) });
		return true;
	}

	bool SceneSerializer::RegisterScriptImpl(std::string_view name, std::type_index type, std::function<void(Entity)> attach)
	{
		if (name.empty())
		{
			RegistrationRefused(name, "the name is empty");
			return false;
		}

		ScriptRegistry& registry = Scripts();
		if (registry.ByName.find(std::string(name)) != registry.ByName.end())
		{
			RegistrationRefused(name, "the name is already registered");
			return false;
		}
		if (registry.ByType.find(type) != registry.ByType.end())
		{
			RegistrationRefused(name, "the script type is already registered under another name");
			return false;
		}

		registry.ByName.emplace(std::string(name), registry.Rows.size());
		registry.ByType.emplace(type, registry.Rows.size());
		registry.Rows.push_back({ std::string(name), type, std::move(attach) });
		return true;
	}

	void SceneSerializer::ListCustomComponents(Entity entity, std::vector<std::uint32_t>& out)
	{
		if (!entity.m_Scene)
			return;
		const std::vector<std::unique_ptr<Internal::CustomComponentPoolBase>>& pools = entity.m_Scene->m_CustomPools;
		for (std::uint32_t index = 0; index < pools.size(); index++)
		{
			if (pools[index] && pools[index]->Contains(entity.m_Handle))
				out.push_back(index);
		}
	}

	SaveData SceneSerializer::UuidToSaveData(UUID id)
	{
		return Put(id);
	}

	UUID SceneSerializer::UuidFromSaveData(const SaveData* value)
	{
		UUID id;
		if (value)
			ParseUuid(*value, id);
		return id;
	}

	bool SceneSerializer::Save(const Scene& scene, const std::filesystem::path& path)
	{
		return ToSaveDataImpl(scene, nullptr).WriteFile(path);
	}

	bool SceneSerializer::Save(const Scene& scene, const std::filesystem::path& path, const SceneResources& resources)
	{
		return ToSaveDataImpl(scene, &resources).WriteFile(path);
	}

	bool SceneSerializer::Load(Scene& scene, const std::filesystem::path& path, std::string* error)
	{
		return LoadImpl(scene, path, nullptr, error);
	}

	bool SceneSerializer::Load(Scene& scene, const std::filesystem::path& path, SceneResources& resources, std::string* error)
	{
		return LoadImpl(scene, path, &resources, error);
	}

	namespace
	{
		// splitmix64's finaliser over both ids: fixed forever, since peers and saves rely on it.
		UUID DerivePrefabEntityId(UUID rootId, UUID fileId)
		{
			std::uint64_t x = static_cast<std::uint64_t>(rootId) ^ (static_cast<std::uint64_t>(fileId) * 0x9E3779B97F4A7C15ull);
			x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
			x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
			x ^= x >> 31;
			return UUID(x != 0 ? x : 1);
		}

		// Resolve misses a file that only has its .tmp or .bak left; ReadFile recovers from those, but
		// only if it starts from the VFS root's path and not the working directory's.
		std::filesystem::path RecoverableRootedPath(const std::filesystem::path& path)
		{
			const std::filesystem::path& root = VirtualFileSystem::GetRoot();
			if (root.empty() || !path.is_relative())
				return path;

			const std::filesystem::path rooted = root / path;
			std::error_code ec;
			for (const char* suffix : { ".tmp", ".bak" })
			{
				std::filesystem::path sibling = rooted;
				sibling += suffix;
				if (std::filesystem::exists(sibling, ec))
					return rooted;
			}
			return path;
		}
	}

	bool SceneSerializer::LoadImpl(Scene& scene, const std::filesystem::path& path, SceneResources* resources, std::string* error)
	{
		std::string readError;
		std::optional<SaveData> data;
		const std::optional<VfsResolvedPath> resolved = VirtualFileSystem::Resolve(path);
		// Only a packed file goes through the VFS bytes: a loose one keeps ReadFile's .bak/.tmp recovery.
		if (resolved && resolved->DiskPath.empty())
		{
			if (const std::optional<std::vector<uint8_t>> bytes = VirtualFileSystem::ReadBytes(path))
				data = SaveData::FromJson(std::string_view(reinterpret_cast<const char*>(bytes->data()), bytes->size()), &readError);
			else
				readError = "the package entry could not be read";
		}
		else
			data = SaveData::ReadFile(resolved ? resolved->DiskPath : RecoverableRootedPath(path), &readError);
		if (!data)
		{
			const std::string message = MakeUnreadable(path, readError);
			DE_CORE_ERROR("SceneSerializer: {}", message);
			if (error)
				*error = message;
			return false;
		}

		return FromSaveDataImpl(scene, *data, resources, error);
	}

	Entity Scene::Instantiate(const Prefab& prefab, const PrefabPlacement& placement)
	{
		return InstantiateImpl(prefab, nullptr, placement);
	}

	Entity Scene::Instantiate(const Prefab& prefab, SceneResources& resources, const PrefabPlacement& placement)
	{
		return InstantiateImpl(prefab, &resources, placement);
	}

	Entity Scene::InstantiateImpl(const Prefab& prefab, SceneResources* resources, const PrefabPlacement& placement)
	{
		if (prefab.GetVersion() > SceneSerializer::k_FormatVersion)
		{
			DE_CORE_ERROR("SceneSerializer: prefab '{}' has format version {}; this build reads 1 to {}", prefab.GetName(), prefab.GetVersion(), SceneSerializer::k_FormatVersion);
			return {};
		}

		const bool hasParent = !(placement.Parent == Entity());
		if (hasParent && !IsValid(placement.Parent))
		{
			DE_CORE_ERROR("SceneSerializer: cannot instantiate prefab '{}': the parent in the placement is not a valid entity of this scene", prefab.GetName());
			return {};
		}

		const SaveData* list = prefab.GetData().Find("Entities");
		if (!list || !list->IsArray())
			return {};

		ReadCtx ctx;
		ctx.Resources = resources;
		ctx.Component = "Prefab";
		ctx.Shared = &Internal::PrefabAccess::Warned(prefab);

		const bool fixedIds = static_cast<uint64_t>(placement.RootId) != 0;
		bool rootSeen = false;
		for (size_t i = 0; i < list->Size(); i++)
		{
			const SaveData& source = list->At(i);
			if (!source.IsObject())
				continue;

			UUID fileId;
			if (const SaveData* idValue = source.Find("UUID"))
				ParseUuid(*idValue, fileId);
			const bool isRoot = !rootSeen;
			rootSeen = true;
			if (static_cast<uint64_t>(fileId) == 0 || ctx.Remap.contains(fileId))
			{
				if (fixedIds)
				{
					DE_CORE_ERROR("SceneSerializer: cannot instantiate prefab '{}' with a RootId: an entity in the file has no UUID or a duplicate one", prefab.GetName());
					return {};
				}
				continue;
			}

			UUID fresh;
			if (fixedIds)
			{
				fresh = isRoot ? placement.RootId : DerivePrefabEntityId(placement.RootId, fileId);
				if (GetEntityByUUID(fresh))
				{
					DE_CORE_ERROR("SceneSerializer: cannot instantiate prefab '{}' with RootId {}: UUID {} is already in use in the scene", prefab.GetName(), static_cast<uint64_t>(placement.RootId), static_cast<uint64_t>(fresh));
					return {};
				}
			}
			else
			{
				fresh = UUID::Generate();
				while (GetEntityByUUID(fresh))
					fresh = UUID::Generate();
			}
			ctx.Remap.emplace(fileId, fresh);
		}

		const std::vector<Entity> entities = ReadEntities(*this, *list, ctx, ReadMode::Prefab);
		if (entities.empty())
		{
			ctx.PendingScripts.clear();
			return {};
		}

		Entity root = entities.front();
		if (hasParent)
			root.SetParent(placement.Parent, placement.Joint, false);

		if (root.HasComponent<Transform3DComponent>())
		{
			Transform3DComponent& transform = root.GetComponent<Transform3DComponent>();
			if (placement.Position)
				transform.Position = *placement.Position;
			if (placement.Rotation)
				transform.Rotation = *placement.Rotation;
		}
		else if (root.HasComponent<TransformComponent>())
		{
			TransformComponent& transform = root.GetComponent<TransformComponent>();
			if (placement.Position)
				transform.Position = *placement.Position;
			if (placement.Rotation2D)
				transform.Rotation = *placement.Rotation2D;
		}

		entt::registry& registry = m_Data->Registry;
		std::vector<Entity> ordered = entities;
		std::stable_sort(ordered.begin(), ordered.end(), [](const Entity& a, const Entity& b) { return HierarchyDepth(a) < HierarchyDepth(b); });
		for (const Entity& entity : ordered)
		{
			const entt::entity handle = static_cast<entt::entity>(entity.m_Handle);
			if (!registry.valid(handle) || Internal::HierarchySystem::IsInactive(registry, handle))
				continue;

			if (IsPhysicsRunning())
				CreateRigidBody(entity);

			const AudioSourceComponent* source = registry.try_get<AudioSourceComponent>(handle);
			if (m_IsRunning && m_Data->PlayOnStartDone && source && source->PlayOnStart && source->Clip)
				Internal::AudioSync::PlaySource(registry, handle);
		}

		AttachPendingScripts(ctx);
		return root;
	}

}
