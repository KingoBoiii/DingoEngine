#include "depch.h"
#include "DingoEngine/Graphics/ColourGrade.h"
#include "DingoEngine/Graphics/HalfFloat.h"
#include "DingoEngine/Core/FileSystem.h"
#include "DingoEngine/Core/PathText.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>

namespace Dingo::Internal
{

	namespace
	{
		float Clamped(float value, float neutral, float low, float high)
		{
			return std::isfinite(value) ? std::clamp(value, low, high) : neutral;
		}

		glm::vec3 Clamped(const glm::vec3& value, float neutral, float low, float high)
		{
			return { Clamped(value.x, neutral, low, high), Clamped(value.y, neutral, low, high), Clamped(value.z, neutral, low, high) };
		}

		std::string_view Trimmed(std::string_view text)
		{
			const char* space = " \t\r\f\v";
			const size_t first = text.find_first_not_of(space);
			if (first == std::string_view::npos)
				return {};
			return text.substr(first, text.find_last_not_of(space) - first + 1);
		}

		std::vector<std::string_view> Tokens(std::string_view line)
		{
			std::vector<std::string_view> tokens;
			size_t at = 0;
			while (at < line.size())
			{
				const size_t start = line.find_first_not_of(" \t\r\f\v", at);
				if (start == std::string_view::npos)
					break;
				const size_t end = (std::min)(line.find_first_of(" \t\r\f\v", start), line.size());
				tokens.push_back(line.substr(start, end - start));
				at = end;
			}
			return tokens;
		}

		bool ParseFloat(std::string_view token, float& value)
		{
			if (!token.empty() && token.front() == '+')
				token.remove_prefix(1);
			const char* end = token.data() + token.size();
			const auto result = std::from_chars(token.data(), end, value);
			return result.ec == std::errc() && result.ptr == end && std::isfinite(value);
		}

		bool ParseFloats(const std::vector<std::string_view>& tokens, size_t first, float* values, size_t count)
		{
			if (tokens.size() != first + count)
				return false;
			for (size_t i = 0; i < count; ++i)
			{
				if (!ParseFloat(tokens[first + i], values[i]))
					return false;
			}
			return true;
		}

		bool IsLutSize(uint32_t size)
		{
			return size >= k_MinLutSize && size <= k_MaxLutSize;
		}
	}

	glm::vec3 BuildWhiteBalance(float temperature, float tint)
	{
		const float t = Clamped(temperature, 0.0f, -1.0f, 1.0f);
		const float g = Clamped(tint, 0.0f, -1.0f, 1.0f);
		if (t == 0.0f && g == 0.0f)
			return glm::vec3(1.0f);

		const glm::vec3 raw(std::exp2(0.4f * t + 0.15f * g), std::exp2(-0.3f * g), std::exp2(-0.4f * t + 0.15f * g));
		return raw / glm::dot(raw, k_Rec709Luma);
	}

	ColourGradeUniform PackColourGrade(const ColourGradeSettings& settings, uint32_t lutSize)
	{
		ColourGradeUniform uniform;
		if (!settings.Enabled)
			return uniform;

		uint32_t flags = 0;

		const float temperature = Clamped(settings.Temperature, 0.0f, -1.0f, 1.0f);
		const float tint = Clamped(settings.Tint, 0.0f, -1.0f, 1.0f);
		if (temperature != 0.0f || tint != 0.0f)
		{
			uniform.WhiteBalance = glm::vec4(BuildWhiteBalance(temperature, tint), 0.0f);
			flags |= ColourGradeWhiteBalance;
		}

		const glm::vec3 lift = Clamped(settings.Lift, 0.0f, -0.5f, 0.5f);
		const glm::vec3 gamma = Clamped(settings.Gamma, 1.0f, 0.2f, 5.0f);
		const glm::vec3 gain = Clamped(settings.Gain, 1.0f, 0.0f, 4.0f);
		if (lift != glm::vec3(0.0f) || gamma != glm::vec3(1.0f) || gain != glm::vec3(1.0f))
		{
			uniform.Lift = glm::vec4(lift, 0.0f);
			uniform.InverseGamma = glm::vec4(1.0f / gamma, 1.0f);
			uniform.Gain = glm::vec4(gain, 1.0f);
			flags |= ColourGradeLiftGammaGain;
		}

		const float contrast = Clamped(settings.Contrast, 1.0f, 0.5f, 2.0f);
		if (contrast != 1.0f)
		{
			uniform.Params.x = contrast;
			flags |= ColourGradeContrast;
		}

		const float saturation = Clamped(settings.Saturation, 1.0f, 0.0f, 2.0f);
		if (saturation != 1.0f)
		{
			uniform.Params.y = saturation;
			flags |= ColourGradeSaturation;
		}

		const float lutStrength = Clamped(settings.LutStrength, 0.0f, 0.0f, 1.0f);
		if (IsLutSize(lutSize) && lutStrength > 0.0f)
		{
			uniform.Lift.w = static_cast<float>(lutSize);
			uniform.Params.z = lutStrength;
			flags |= ColourGradeLut;
		}

		uniform.Params.w = static_cast<float>(flags);
		return uniform;
	}

	std::optional<LutData> ParseCubeLut(std::string_view text, std::string& error)
	{
		uint32_t size = 0;
		size_t count = 0;
		size_t expected = 0;
		LutData lut;
		uint32_t lineNumber = 0;

		const auto fail = [&](const std::string& reason) -> std::optional<LutData>
		{
			error = "line " + std::to_string(lineNumber) + ": " + reason;
			return std::nullopt;
		};

		if (text.starts_with("\xEF\xBB\xBF"))
			text.remove_prefix(3);

		size_t at = 0;
		while (at <= text.size())
		{
			const size_t newline = (std::min)(text.find('\n', at), text.size());
			std::string_view line = text.substr(at, newline - at);
			at = newline + 1;
			++lineNumber;

			const size_t hash = line.find('#');
			if (hash != std::string_view::npos)
				line = line.substr(0, hash);
			line = Trimmed(line);
			if (line.empty())
				continue;

			const std::vector<std::string_view> tokens = Tokens(line);
			const std::string_view keyword = tokens[0];
			if (keyword == "TITLE")
				continue;
			if (keyword == "LUT_1D_SIZE")
				return fail("a 1D LUT (LUT_1D_SIZE) is not supported; only 3D LUTs are");
			if (keyword == "LUT_3D_SIZE")
			{
				uint32_t value = 0;
				const char* end = tokens.size() == 2 ? tokens[1].data() + tokens[1].size() : nullptr;
				const std::from_chars_result parsed = end ? std::from_chars(tokens[1].data(), end, value) : std::from_chars_result{};
				if (!end || parsed.ptr != end || parsed.ec != std::errc())
					return fail("LUT_3D_SIZE needs one whole number from " + std::to_string(k_MinLutSize) + " to " + std::to_string(k_MaxLutSize));
				if (size != 0)
					return fail("LUT_3D_SIZE is given twice");
				if (!IsLutSize(value))
					return fail("LUT_3D_SIZE " + std::to_string(value) + " is outside " + std::to_string(k_MinLutSize) + " to " + std::to_string(k_MaxLutSize));
				size = value;
				expected = static_cast<size_t>(size) * size * size;
				lut.Texels.resize(expected * 4 * sizeof(uint16_t));
				continue;
			}
			if (keyword == "DOMAIN_MIN" || keyword == "DOMAIN_MAX")
			{
				const float want = keyword == "DOMAIN_MIN" ? 0.0f : 1.0f;
				float values[3];
				if (!ParseFloats(tokens, 1, values, 3) || values[0] != want || values[1] != want || values[2] != want)
					return fail(std::string(keyword) + " must be " + (want == 0.0f ? "0 0 0" : "1 1 1") + "; only a 0..1 domain is supported");
				continue;
			}
			if (keyword == "LUT_3D_INPUT_RANGE")
			{
				float values[2];
				if (!ParseFloats(tokens, 1, values, 2) || values[0] != 0.0f || values[1] != 1.0f)
					return fail("LUT_3D_INPUT_RANGE must be 0 1; only a 0..1 domain is supported");
				continue;
			}
			if ((keyword[0] >= 'A' && keyword[0] <= 'Z') || (keyword[0] >= 'a' && keyword[0] <= 'z'))
				continue;

			float rgb[3];
			if (!ParseFloats(tokens, 0, rgb, 3))
				return fail("'" + std::string(line) + "' is not three numbers");
			if (size == 0)
				return fail("a value comes before LUT_3D_SIZE");
			if (count == expected)
				return fail("more than " + std::to_string(expected) + " values for LUT_3D_SIZE " + std::to_string(size));

			const uint16_t texel[4] = {
				FloatToHalf(std::clamp(rgb[0], 0.0f, 65000.0f)),
				FloatToHalf(std::clamp(rgb[1], 0.0f, 65000.0f)),
				FloatToHalf(std::clamp(rgb[2], 0.0f, 65000.0f)),
				FloatToHalf(1.0f) };
			std::memcpy(lut.Texels.data() + count * sizeof(texel), texel, sizeof(texel));
			++count;
		}

		if (size == 0)
			return fail("no LUT_3D_SIZE");
		if (count != expected)
			return fail(std::to_string(count) + " values where LUT_3D_SIZE " + std::to_string(size) + " needs " + std::to_string(expected));

		lut.Size = size;
		lut.Format = TextureFormat::RGBA16F;
		error.clear();
		return lut;
	}

	std::optional<LutData> SplitLutStrip(uint32_t width, uint32_t height, const uint8_t* rgba, std::string& error)
	{
		if (!rgba || !IsLutSize(height) || width != height * height)
		{
			error = "a strip LUT is N*N pixels wide and N tall, N from " + std::to_string(k_MinLutSize) + " to " + std::to_string(k_MaxLutSize)
				+ "; this image is " + std::to_string(width) + " x " + std::to_string(height);
			return std::nullopt;
		}

		const uint32_t size = height;
		LutData lut;
		lut.Size = size;
		lut.Format = TextureFormat::RGBA16F;
		lut.Texels.resize(static_cast<size_t>(size) * size * size * 4 * sizeof(uint16_t));
		const uint16_t one = FloatToHalf(1.0f);
		for (uint32_t b = 0; b < size; ++b)
		{
			for (uint32_t g = 0; g < size; ++g)
			{
				for (uint32_t r = 0; r < size; ++r)
				{
					const uint8_t* source = rgba + (static_cast<size_t>(g) * width + static_cast<size_t>(b) * size + r) * 4;
					const uint16_t texel[4] = { FloatToHalf(source[0] / 255.0f), FloatToHalf(source[1] / 255.0f), FloatToHalf(source[2] / 255.0f), one };
					std::memcpy(lut.Texels.data() + (((static_cast<size_t>(b) * size + g) * size) + r) * sizeof(texel), texel, sizeof(texel));
				}
			}
		}
		error.clear();
		return lut;
	}

	std::optional<LutData> ReadColourLutFile(const std::filesystem::path& path, std::string& error)
	{
		std::string extension = PathToUtf8(path.extension());
		std::transform(extension.begin(), extension.end(), extension.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; });

		if (extension == ".cube")
		{
			const std::optional<std::vector<uint8_t>> bytes = FileSystem::ReadFileBytes(path);
			if (!bytes)
			{
				error = "the file could not be read";
				return std::nullopt;
			}
			return ParseCubeLut(std::string_view(reinterpret_cast<const char*>(bytes->data()), bytes->size()), error);
		}

		const std::optional<ImageData> image = FileSystem::ReadImage(path, false, true);
		if (!image)
		{
			error = "the image could not be read";
			return std::nullopt;
		}
		return SplitLutStrip(image->Width, image->Height, image->Channels == 4 ? image->Pixels.data() : nullptr, error);
	}

	TextureParams MakeColourLutParams(const LutData& lut, const std::string& debugName)
	{
		return TextureParams()
			.SetDebugName(debugName)
			.SetWidth(lut.Size)
			.SetHeight(lut.Size)
			.SetDepth(lut.Size)
			.SetDimension(TextureDimension::Texture3D)
			.SetFormat(lut.Format)
			.SetIsRenderTarget(false)
			.SetInitialData(lut.Texels.data());
	}

}
