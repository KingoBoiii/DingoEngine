#pragma once
#include <glm/glm.hpp>
#include <glm/gtc/bitfield.hpp>

#include <cstdint>

// The GI shader math (Brdf, Environment, Ibl, GlobalIlluminationMath) compiled as C++ over GLM, as namespace
// GlslGi in an anonymous namespace: the baker, the CPU compose and the unit tests run the text the shaders run.
#pragma push_macro("min")
#pragma push_macro("max")
#undef min
#undef max
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
namespace
{
namespace GlslGi
{
	using glm::vec2;
	using glm::vec3;
	using glm::vec4;
	using glm::abs;
	using glm::asin;
	using glm::atan;
	using glm::bitfieldReverse;
	using glm::clamp;
	using glm::cos;
	using glm::dot;
	using glm::exp2;
	using glm::floor;
	using glm::ivec3;
	using glm::length;
	using glm::log2;
	using glm::max;
	using glm::min;
	using glm::mix;
	using glm::normalize;
	using glm::pow;
	using glm::sin;
	using glm::sqrt;
	using glm::step;
	using uint = std::uint32_t;

#include "DingoEngine/Graphics/Shaders/Brdf.glsl"
#include "DingoEngine/Graphics/Shaders/Environment.glsl"
#include "DingoEngine/Graphics/Shaders/Ibl.glsl"
#include "DingoEngine/Graphics/Shaders/GlobalIlluminationMath.glsl"
}
}
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
#pragma pop_macro("max")
#pragma pop_macro("min")
