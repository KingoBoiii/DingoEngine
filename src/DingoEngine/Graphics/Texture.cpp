#include "depch.h"
#include "DingoEngine/Core/FileReaders.h"
#include "DingoEngine/Graphics/Texture.h"
#include "DingoEngine/Graphics/GraphicsDevice.h"
#include "DingoEngine/Core/AssetPath.h"
#include "DingoEngine/Core/FileSystem.h"
#include "DingoEngine/Core/PathText.h"

#include "DingoEngine/Graphics/ColourGrade.h"
#include "DingoEngine/Graphics/HalfFloat.h"
#include "DingoEngine/Graphics/TextureLayout.h"
#include "TextureDestroyedHook.h"
#include "NVRHI/NvrhiTexture.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>

namespace Dingo
{

	namespace
	{
		using Internal::HalfToFloat;

		// The unsigned small floats of R11G11B10F: 5 exponent bits and no sign, like a half's top bits.
		float SmallFloatToFloat(uint32_t bits, uint32_t mantissaBits)
		{
			const uint32_t exponent = bits >> mantissaBits;
			const uint32_t mantissa = bits & ((1u << mantissaBits) - 1u);
			if (exponent == 0)
				return std::ldexp(static_cast<float>(mantissa), -14 - static_cast<int>(mantissaBits));
			if (exponent == 31)
				return mantissa ? NAN : INFINITY;
			return std::ldexp(static_cast<float>(mantissa | (1u << mantissaBits)), static_cast<int>(exponent) - 15 - static_cast<int>(mantissaBits));
		}

		template<typename T>
		T ReadAt(const uint8_t* bytes, size_t index)
		{
			T value;
			std::memcpy(&value, bytes + index * sizeof(T), sizeof(T));
			return value;
		}
	}

	glm::vec4 TexturePixels::GetPixel(uint32_t x, uint32_t y) const
	{
		const uint32_t bytesPerPixel = GetBytesPerPixel(Format);
		if (x >= Width || y >= Height || bytesPerPixel == 0 || Data.size() < static_cast<size_t>(Width) * Height * bytesPerPixel)
			return glm::vec4(0.0f);

		const uint8_t* pixel = Data.data() + (static_cast<size_t>(y) * Width + x) * bytesPerPixel;
		switch (Format)
		{
			case TextureFormat::RGBA8_UNORM:
				return glm::vec4(pixel[0], pixel[1], pixel[2], pixel[3]) / 255.0f;
			case TextureFormat::R8:
				return glm::vec4(pixel[0] / 255.0f, 0.0f, 0.0f, 1.0f);
			case TextureFormat::RGBA16F:
				return glm::vec4(HalfToFloat(ReadAt<uint16_t>(pixel, 0)), HalfToFloat(ReadAt<uint16_t>(pixel, 1)),
					HalfToFloat(ReadAt<uint16_t>(pixel, 2)), HalfToFloat(ReadAt<uint16_t>(pixel, 3)));
			case TextureFormat::R16F:
				return glm::vec4(HalfToFloat(ReadAt<uint16_t>(pixel, 0)), 0.0f, 0.0f, 1.0f);
			case TextureFormat::RG16F:
				return glm::vec4(HalfToFloat(ReadAt<uint16_t>(pixel, 0)), HalfToFloat(ReadAt<uint16_t>(pixel, 1)), 0.0f, 1.0f);
			case TextureFormat::R32F:
			case TextureFormat::D32:
				return glm::vec4(ReadAt<float>(pixel, 0), 0.0f, 0.0f, 1.0f);
			case TextureFormat::RGBA32F:
				return glm::vec4(ReadAt<float>(pixel, 0), ReadAt<float>(pixel, 1), ReadAt<float>(pixel, 2), ReadAt<float>(pixel, 3));
			case TextureFormat::R11G11B10F:
			{
				const uint32_t packed = ReadAt<uint32_t>(pixel, 0);
				return glm::vec4(SmallFloatToFloat(packed & 0x7FFu, 6), SmallFloatToFloat((packed >> 11) & 0x7FFu, 6),
					SmallFloatToFloat((packed >> 22) & 0x3FFu, 5), 1.0f);
			}
			default:
				return glm::vec4(0.0f);
		}
	}

	Texture* Texture::CreateFromFile(const std::filesystem::path& filepath, const std::string& debugName)
	{
		if (!Internal::RequireGraphicsDevice("Texture::CreateFromFile"))
			return nullptr;

		const std::filesystem::path resolvedPath = Internal::ResolveRawAssetPath(filepath);

		uint32_t width = 0, height = 0, channels = 0;
		const uint8_t* data = Internal::ReadImage(resolvedPath, &width, &height, &channels, true, true);
		if (!data)
			return nullptr;

		// Upload() copies the pixels synchronously during Create(), so the CPU-side
		// buffer can (and must) be released here — it used to leak per load.
		Texture* texture = Create(TextureParams()
			.SetDebugName(debugName)
			.SetWidth(width)
			.SetHeight(height)
			.SetDimension(TextureDimension::Texture2D)
			.SetFormat(TextureFormat::RGBA8_UNORM)
			.SetIsRenderTarget(false)
			.SetInitialData(data));
		Internal::FreeImage(data);

		return texture;
	}

	Texture* Texture::CreateFromHdrFile(const std::filesystem::path& filepath, TextureFormat format, const std::string& debugName)
	{
		if (!Internal::RequireGraphicsDevice("Texture::CreateFromHdrFile"))
			return nullptr;

		if (format != TextureFormat::RGBA16F && format != TextureFormat::RGBA32F)
		{
			DE_CORE_ERROR("Texture::CreateFromHdrFile: '{}': format must be RGBA16F or RGBA32F.", debugName);
			return nullptr;
		}

		const std::filesystem::path resolvedPath = Internal::ResolveRawAssetPath(filepath);

		const std::optional<std::vector<uint8_t>> bytes = FileSystem::ReadFileBytes(resolvedPath);
		if (!bytes || bytes->empty())
		{
			DE_CORE_ERROR("Failed to load image: {}", Internal::PathToUtf8(resolvedPath));
			return nullptr;
		}
		if (!Internal::IsHdrImage(bytes->data(), bytes->size()))
		{
			DE_CORE_ERROR("Texture::CreateFromHdrFile: '{}' is not a Radiance .hdr image.", Internal::PathToUtf8(resolvedPath));
			return nullptr;
		}

		uint32_t width = 0, height = 0;
		const float* pixels = Internal::ReadImageHdrFromMemory(bytes->data(), bytes->size(), &width, &height, true);
		if (!pixels)
			return nullptr;

		const size_t count = static_cast<size_t>(width) * height * 4;
		std::vector<uint16_t> halves;
		const void* data = pixels;
		if (format == TextureFormat::RGBA16F)
		{
			halves.resize(count);
			for (size_t i = 0; i < count; ++i)
				halves[i] = Internal::FloatToHalf(pixels[i]);
			data = halves.data();
		}

		Texture* texture = Create(TextureParams()
			.SetDebugName(debugName)
			.SetWidth(width)
			.SetHeight(height)
			.SetDimension(TextureDimension::Texture2D)
			.SetFormat(format)
			.SetIsRenderTarget(false)
			.SetInitialData(data));
		Internal::FreeImageHdr(pixels);

		return texture;
	}

	Texture* Texture::CreateColourLutFromFile(const std::filesystem::path& filepath, const std::string& debugName)
	{
		if (!Internal::RequireGraphicsDevice("Texture::CreateColourLutFromFile"))
			return nullptr;

		const std::filesystem::path resolvedPath = Internal::ResolveRawAssetPath(filepath);
		std::string extension = Internal::PathToUtf8(resolvedPath.extension());
		std::transform(extension.begin(), extension.end(), extension.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; });

		std::string error;
		std::optional<Internal::LutData> lut;
		if (extension == ".cube")
		{
			const std::optional<std::vector<uint8_t>> bytes = FileSystem::ReadFileBytes(resolvedPath);
			if (!bytes)
			{
				DE_CORE_ERROR("Texture::CreateColourLutFromFile: '{}' could not be read.", Internal::PathToUtf8(resolvedPath));
				return nullptr;
			}
			lut = Internal::ParseCubeLut(std::string_view(reinterpret_cast<const char*>(bytes->data()), bytes->size()), error);
		}
		else
		{
			const std::optional<ImageData> image = FileSystem::ReadImage(resolvedPath, false, true);
			if (!image)
				return nullptr;
			lut = Internal::SplitLutStrip(image->Width, image->Height, image->Channels == 4 ? image->Pixels.data() : nullptr, error);
		}

		if (!lut)
		{
			DE_CORE_ERROR("Texture::CreateColourLutFromFile: '{}': {}", Internal::PathToUtf8(resolvedPath), error);
			return nullptr;
		}

		return Create(TextureParams()
			.SetDebugName(debugName)
			.SetWidth(lut->Size)
			.SetHeight(lut->Size)
			.SetDepth(lut->Size)
			.SetDimension(TextureDimension::Texture3D)
			.SetFormat(lut->Format)
			.SetIsRenderTarget(false)
			.SetInitialData(lut->Texels.data()));
	}

	Texture* Texture::CreateFromData(uint32_t width, uint32_t height, const void* data, TextureFormat format, const std::string& debugName)
	{
		return Create(TextureParams()
			.SetDebugName(debugName)
			.SetWidth(width)
			.SetHeight(height)
			.SetDimension(TextureDimension::Texture2D)
			.SetFormat(format)
			.SetIsRenderTarget(false)
			.SetInitialData(data));
	}

	Texture* Texture::Create(const TextureParams& params)
	{
		if (!Internal::RequireGraphicsDevice("Texture::Create"))
			return nullptr;

		TextureParams normalized = params;
		std::string error;
		if (!Internal::NormalizeTextureParams(normalized, error))
		{
			DE_CORE_ERROR("Texture::Create: '{}': {}.", params.DebugName, error);
			return nullptr;
		}

		Texture* texture = new NvrhiTexture(normalized);
		texture->Initialize();
		if (normalized.InitialData)
			texture->Upload(normalized.InitialData);
		return texture;
	}

	void Texture::SaveToFile(const std::filesystem::path& path, std::function<void(bool)> done)
	{
		const bool flip = !m_Params.IsRenderTarget;
		ReadPixels([path, flip, done = std::move(done)](const TexturePixels& pixels)
		{
			const bool rgba8 = pixels.Format == TextureFormat::RGBA8_UNORM;
			const bool saved = rgba8 && !pixels.Data.empty() && FileSystem::WriteImage(path, pixels.Width, pixels.Height, 4, pixels.Data.data(), flip);
			if (done)
				done(saved);
		});
	}

	uint32_t Texture::NextGeneration()
	{
		static std::atomic<uint32_t> s_Next{ 1 };
		return s_Next.fetch_add(1, std::memory_order_relaxed);
	}

	uint64_t Texture::AllocateId()
	{
		static std::atomic<uint64_t> s_NextId{ 1 };
		return s_NextId.fetch_add(1, std::memory_order_relaxed);
	}

	namespace Internal
	{

		namespace
		{
			std::atomic<TextureDestroyedCallback> s_TextureDestroyedCallback{ nullptr };
		}

		void SetTextureDestroyedCallback(TextureDestroyedCallback callback)
		{
			s_TextureDestroyedCallback.store(callback, std::memory_order_release);
		}

		void NotifyTextureDestroyed(const Texture* texture)
		{
			if (const TextureDestroyedCallback callback = s_TextureDestroyedCallback.load(std::memory_order_acquire))
				callback(texture);
		}

	}

}
