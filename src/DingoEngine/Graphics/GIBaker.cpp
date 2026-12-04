#include "depch.h"
#include "DingoEngine/Graphics/GIBaker.h"
#include "DingoEngine/Core/Jobs.h"
#include "DingoEngine/Graphics/GIShaderMath.h"
#include "DingoEngine/Graphics/IrradianceVolumeFormat.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>

namespace Dingo::Internal::GI
{

	namespace
	{
		constexpr float k_Pi = 3.14159265358979f;
		constexpr float k_Infinity = std::numeric_limits<float>::infinity();
		constexpr uint32_t k_RelocationRays = 64;
		constexpr uint32_t k_RelocationRounds = 4;
		constexpr float k_BackfaceInactive = 0.25f;
		constexpr float k_MaxOffsetFraction = 0.45f;
		constexpr float k_MinFrontfaceFraction = 0.2f;
		constexpr float k_NormalBiasFraction = 0.05f;
		constexpr float k_ViewBiasFraction = 0.2f;
		constexpr float k_MomentSharpness = 50.0f;
		constexpr float k_BackfaceDistanceScale = 0.2f;
		constexpr float k_MaxMomentDistance = 255.0f;
		constexpr uint32_t k_Tile = IrradianceVolumeData::k_VisibilityTileSize;
		constexpr uint32_t k_Interior = static_cast<uint32_t>(GlslGi::k_GIVisibilityInterior);
		constexpr uint64_t k_MaxCachedHits = 1ull << 26;
		constexpr uint32_t k_MaxChannels = 2 + IrradianceVolumeData::k_MaxSunChannels;
		constexpr uint32_t k_Coefficients = k_DgiShCoefficients;
		static_assert(static_cast<uint32_t>(GlslGi::k_GIVisibilityTile) == k_Tile && k_Interior + 2 == k_Tile);

		struct Triangle
		{
			glm::vec3 V0;
			glm::vec3 E1;
			glm::vec3 E2;
			glm::vec3 Normal;
			uint32_t Material;
		};

		struct Node
		{
			glm::vec3 Min;
			glm::vec3 Max;
			uint32_t First; // leaf: first triangle; interior: left child (right = First + 1)
			uint32_t Count; // 0 for an interior node
		};

		struct Material
		{
			glm::vec3 Albedo;
			glm::vec3 Emission;
		};

		struct RayHit
		{
			float Distance = k_Infinity; // negative for a back face
			glm::vec3 Normal{ 0.0f };
			uint32_t Material = 0;
		};

		struct CachedHit
		{
			float Distance; // +inf for a miss, negative for a back face
			uint32_t Normal; // octahedral, two 16-bit snorm
			uint32_t Material;
			uint32_t SunMask;
		};

		uint32_t PackOctNormal(const glm::vec3& n)
		{
			const glm::vec2 p = GlslGi::DE_GIOctEncode(n);
			const auto snorm = [](float v) { return static_cast<uint32_t>(static_cast<int32_t>(std::lround(glm::clamp(v, -1.0f, 1.0f) * 32767.0f)) & 0xFFFF); };
			return snorm(p.x) | (snorm(p.y) << 16);
		}

		glm::vec3 UnpackOctNormal(uint32_t packed)
		{
			const auto unsnorm = [](uint32_t v) { return static_cast<float>(static_cast<int16_t>(static_cast<uint16_t>(v))) / 32767.0f; };
			return GlslGi::DE_GIOctDecode(glm::vec2(unsnorm(packed & 0xFFFFu), unsnorm(packed >> 16)));
		}

		uint32_t Hash(uint32_t x)
		{
			x ^= x >> 16;
			x *= 0x7feb352du;
			x ^= x >> 15;
			x *= 0x846ca68bu;
			x ^= x >> 16;
			return x;
		}

		float HashToUnit(uint32_t x)
		{
			return static_cast<float>(Hash(x) >> 8) * (1.0f / 16777216.0f);
		}

		// Uniform random rotation from three uniforms (Shoemake).
		glm::mat3 ProbeRotation(uint32_t probe, uint32_t seed)
		{
			const uint32_t base = Hash(probe * 0x9E3779B9u ^ Hash(seed + 0x632BE5ABu));
			const float u1 = HashToUnit(base);
			const float u2 = HashToUnit(base + 1u);
			const float u3 = HashToUnit(base + 2u);
			const float a = std::sqrt(1.0f - u1);
			const float b = std::sqrt(u1);
			const float x = a * std::sin(2.0f * k_Pi * u2);
			const float y = a * std::cos(2.0f * k_Pi * u2);
			const float z = b * std::sin(2.0f * k_Pi * u3);
			const float w = b * std::cos(2.0f * k_Pi * u3);
			return glm::mat3(
				glm::vec3(1.0f - 2.0f * (y * y + z * z), 2.0f * (x * y + z * w), 2.0f * (x * z - y * w)),
				glm::vec3(2.0f * (x * y - z * w), 1.0f - 2.0f * (x * x + z * z), 2.0f * (y * z + x * w)),
				glm::vec3(2.0f * (x * z + y * w), 2.0f * (y * z - x * w), 1.0f - 2.0f * (x * x + y * y)));
		}

		glm::vec3 FibonacciDirection(uint32_t i, uint32_t count)
		{
			const float goldenConjugate = 0.6180339887498949f;
			const float t = static_cast<float>(i) * goldenConjugate;
			const float phi = 2.0f * k_Pi * (t - std::floor(t));
			const float cosTheta = 1.0f - (2.0f * static_cast<float>(i) + 1.0f) / static_cast<float>(count);
			const float sinTheta = std::sqrt(std::max(0.0f, 1.0f - cosTheta * cosTheta));
			return glm::vec3(std::cos(phi) * sinTheta, std::sin(phi) * sinTheta, cosTheta);
		}

		class Bvh
		{
		public:
			void Build(std::vector<Triangle> triangles)
			{
				m_Triangles = std::move(triangles);
				m_Nodes.clear();
				if (m_Triangles.empty())
					return;
				m_Nodes.reserve(m_Triangles.size() * 2);
				m_Nodes.push_back({});
				BuildNode(0, 0, static_cast<uint32_t>(m_Triangles.size()));
			}

			RayHit Closest(const glm::vec3& origin, const glm::vec3& direction, float tMax) const
			{
				RayHit hit;
				if (m_Nodes.empty())
					return hit;
				const glm::vec3 inverse = InverseDirection(direction);
				float best = tMax;
				uint32_t stack[64];
				uint32_t depth = 0;
				stack[depth++] = 0;
				while (depth > 0)
				{
					const Node& node = m_Nodes[stack[--depth]];
					if (!HitsBox(node, origin, inverse, best))
						continue;
					if (node.Count > 0)
					{
						for (uint32_t i = node.First; i < node.First + node.Count; ++i)
						{
							float t;
							if (IntersectTriangle(m_Triangles[i], origin, direction, best, t))
							{
								best = t;
								const Triangle& triangle = m_Triangles[i];
								const bool back = glm::dot(direction, triangle.Normal) > 0.0f;
								hit.Distance = back ? -t : t;
								hit.Normal = triangle.Normal;
								hit.Material = triangle.Material;
							}
						}
					}
					else if (depth + 2 <= 64)
					{
						stack[depth++] = node.First;
						stack[depth++] = node.First + 1;
					}
				}
				return hit;
			}

			// Unit normals of the triangles that point lies on (within epsilon), with duplicates merged.
			std::vector<glm::vec3> TouchingNormals(const glm::vec3& point, float epsilon) const
			{
				std::vector<glm::vec3> normals;
				if (m_Nodes.empty())
					return normals;
				uint32_t stack[64];
				uint32_t depth = 0;
				stack[depth++] = 0;
				while (depth > 0)
				{
					const Node& node = m_Nodes[stack[--depth]];
					if (glm::any(glm::lessThan(point, node.Min - glm::vec3(epsilon))) || glm::any(glm::greaterThan(point, node.Max + glm::vec3(epsilon))))
						continue;
					if (node.Count == 0)
					{
						if (depth + 2 <= 64)
						{
							stack[depth++] = node.First;
							stack[depth++] = node.First + 1;
						}
						continue;
					}
					for (uint32_t i = node.First; i < node.First + node.Count; ++i)
					{
						const Triangle& triangle = m_Triangles[i];
						const glm::vec3 fromV0 = point - triangle.V0;
						if (std::abs(glm::dot(fromV0, triangle.Normal)) > epsilon)
							continue;
						const float d00 = glm::dot(triangle.E1, triangle.E1);
						const float d01 = glm::dot(triangle.E1, triangle.E2);
						const float d11 = glm::dot(triangle.E2, triangle.E2);
						const float d20 = glm::dot(fromV0, triangle.E1);
						const float d21 = glm::dot(fromV0, triangle.E2);
						const float denominator = d00 * d11 - d01 * d01;
						if (!(std::abs(denominator) > 0.0f))
							continue;
						const float v = (d11 * d20 - d01 * d21) / denominator;
						const float w = (d00 * d21 - d01 * d20) / denominator;
						const float tolerance = 1e-4f;
						if (v < -tolerance || w < -tolerance || v + w > 1.0f + tolerance)
							continue;
						bool known = false;
						for (const glm::vec3& normal : normals)
							known = known || glm::dot(normal, triangle.Normal) > 0.999f;
						if (!known)
							normals.push_back(triangle.Normal);
					}
				}
				return normals;
			}

			bool Occluded(const glm::vec3& origin, const glm::vec3& direction, float tMax) const
			{
				if (m_Nodes.empty())
					return false;
				const glm::vec3 inverse = InverseDirection(direction);
				uint32_t stack[64];
				uint32_t depth = 0;
				stack[depth++] = 0;
				while (depth > 0)
				{
					const Node& node = m_Nodes[stack[--depth]];
					if (!HitsBox(node, origin, inverse, tMax))
						continue;
					if (node.Count > 0)
					{
						for (uint32_t i = node.First; i < node.First + node.Count; ++i)
						{
							float t;
							if (IntersectTriangle(m_Triangles[i], origin, direction, tMax, t))
								return true;
						}
					}
					else if (depth + 2 <= 64)
					{
						stack[depth++] = node.First;
						stack[depth++] = node.First + 1;
					}
				}
				return false;
			}

		private:
			static glm::vec3 InverseDirection(const glm::vec3& d)
			{
				const auto inv = [](float v) { return std::abs(v) > 1e-20f ? 1.0f / v : (v >= 0.0f ? 1e20f : -1e20f); };
				return glm::vec3(inv(d.x), inv(d.y), inv(d.z));
			}

			static bool HitsBox(const Node& node, const glm::vec3& origin, const glm::vec3& inverse, float tMax)
			{
				const glm::vec3 t0 = (node.Min - origin) * inverse;
				const glm::vec3 t1 = (node.Max - origin) * inverse;
				const glm::vec3 tNear = glm::min(t0, t1);
				const glm::vec3 tFar = glm::max(t0, t1);
				const float enter = std::max(std::max(tNear.x, tNear.y), std::max(tNear.z, 0.0f));
				const float exit = std::min(std::min(tFar.x, tFar.y), std::min(tFar.z, tMax));
				return enter <= exit;
			}

			static bool IntersectTriangle(const Triangle& triangle, const glm::vec3& origin, const glm::vec3& direction, float tMax, float& t)
			{
				const glm::vec3 p = glm::cross(direction, triangle.E2);
				const float determinant = glm::dot(triangle.E1, p);
				if (std::abs(determinant) < 1e-12f)
					return false;
				const float inverse = 1.0f / determinant;
				const glm::vec3 s = origin - triangle.V0;
				const float u = glm::dot(s, p) * inverse;
				if (u < 0.0f || u > 1.0f)
					return false;
				const glm::vec3 q = glm::cross(s, triangle.E1);
				const float v = glm::dot(direction, q) * inverse;
				if (v < 0.0f || u + v > 1.0f)
					return false;
				t = glm::dot(triangle.E2, q) * inverse;
				return t > 1e-5f && t < tMax;
			}

			void BuildNode(uint32_t nodeIndex, uint32_t first, uint32_t count)
			{
				glm::vec3 boundsMin(k_Infinity), boundsMax(-k_Infinity);
				glm::vec3 centroidMin(k_Infinity), centroidMax(-k_Infinity);
				for (uint32_t i = first; i < first + count; ++i)
				{
					const Triangle& triangle = m_Triangles[i];
					const glm::vec3 a = triangle.V0;
					const glm::vec3 b = triangle.V0 + triangle.E1;
					const glm::vec3 c = triangle.V0 + triangle.E2;
					boundsMin = glm::min(boundsMin, glm::min(a, glm::min(b, c)));
					boundsMax = glm::max(boundsMax, glm::max(a, glm::max(b, c)));
					const glm::vec3 centroid = (a + b + c) * (1.0f / 3.0f);
					centroidMin = glm::min(centroidMin, centroid);
					centroidMax = glm::max(centroidMax, centroid);
				}
				m_Nodes[nodeIndex].Min = boundsMin;
				m_Nodes[nodeIndex].Max = boundsMax;

				const glm::vec3 extent = centroidMax - centroidMin;
				if (count <= 4 || (extent.x <= 0.0f && extent.y <= 0.0f && extent.z <= 0.0f))
				{
					m_Nodes[nodeIndex].First = first;
					m_Nodes[nodeIndex].Count = count;
					return;
				}

				const int axis = extent.x >= extent.y && extent.x >= extent.z ? 0 : (extent.y >= extent.z ? 1 : 2);
				const uint32_t half = count / 2;
				const auto centroidOf = [axis](const Triangle& triangle) { return triangle.V0[axis] * 3.0f + triangle.E1[axis] + triangle.E2[axis]; };
				std::nth_element(m_Triangles.begin() + first, m_Triangles.begin() + first + half, m_Triangles.begin() + first + count,
					[&](const Triangle& a, const Triangle& b) { return centroidOf(a) < centroidOf(b); });

				const uint32_t left = static_cast<uint32_t>(m_Nodes.size());
				m_Nodes.push_back({});
				m_Nodes.push_back({});
				m_Nodes[nodeIndex].First = left;
				m_Nodes[nodeIndex].Count = 0;
				BuildNode(left, first, half);
				BuildNode(left + 1, first + half, count - half);
			}

			std::vector<Triangle> m_Triangles;
			std::vector<Node> m_Nodes;
		};

		uint64_t Fnv1a(uint64_t hash, const void* data, size_t size)
		{
			const uint8_t* bytes = static_cast<const uint8_t*>(data);
			for (size_t i = 0; i < size; ++i)
			{
				hash ^= bytes[i];
				hash *= 0x100000001B3ull;
			}
			return hash;
		}

		template <typename T>
		uint64_t Fnv1aValue(uint64_t hash, const T& value)
		{
			return Fnv1a(hash, &value, sizeof(T));
		}

		enum class Stage
		{
			Idle,
			BuildBvh,
			Trace,
			Bounce,
			Finalize,
			Done
		};
	}

	struct BakerState
	{
		BakeInput Input;
		Stage CurrentStage = Stage::Idle;
		bool Cancelled = false;

		glm::uvec3 Counts{ 0u };
		glm::vec3 Origin{ 0.0f };
		uint32_t Probes = 0;
		uint32_t Rays = 0;
		uint32_t Channels = 0;
		uint32_t Suns = 0;
		uint32_t Iterations = 0;
		float NormalBias = 0.0f;
		float ViewBias = 0.0f;
		float MinFrontface = 0.0f;
		float MaxDistance = 0.0f;
		uint64_t Hash = 0;

		Bvh Tree;
		std::vector<Material> Materials;
		std::vector<glm::vec3> Offsets;
		std::vector<uint8_t> Active;
		std::vector<float> SkyVisibility;
		std::vector<CachedHit> Hits;
		std::vector<float> Moments;
		uint32_t TilesPerRow = 0;
		uint32_t AtlasWidth = 0;
		uint32_t AtlasHeight = 0;
		std::vector<glm::vec3> Field;
		std::vector<glm::vec3> NextField;

		uint32_t NextProbe = 0;
		uint32_t Iteration = 0;
		IrradianceVolumeData Result;

		glm::vec3 GridPosition(uint32_t probe) const
		{
			const uint32_t x = probe % Counts.x;
			const uint32_t y = (probe / Counts.x) % Counts.y;
			const uint32_t z = probe / (Counts.x * Counts.y);
			return Origin + glm::vec3(static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)) * Input.Spacing;
		}

		glm::vec3 ProbePosition(uint32_t probe) const { return GridPosition(probe) + Offsets[probe]; }

		glm::vec3 RayDirection(const glm::mat3& rotation, uint32_t ray, uint32_t count) const { return rotation * FibonacciDirection(ray, count); }

		glm::vec2 SampleMoments(uint32_t probe, const glm::vec3& direction) const
		{
			const glm::vec2 local = GlslGi::DE_GIAtlasTexel(direction, static_cast<int>(probe), static_cast<int>(TilesPerRow)) - glm::vec2(0.5f);
			const int x0 = static_cast<int>(std::floor(local.x));
			const int y0 = static_cast<int>(std::floor(local.y));
			const float fx = local.x - static_cast<float>(x0);
			const float fy = local.y - static_cast<float>(y0);
			const auto texel = [&](int x, int y) {
				const int cx = std::clamp(x, 0, static_cast<int>(AtlasWidth) - 1);
				const int cy = std::clamp(y, 0, static_cast<int>(AtlasHeight) - 1);
				const size_t index = (static_cast<size_t>(cy) * AtlasWidth + static_cast<size_t>(cx)) * 2;
				return glm::vec2(Moments[index], Moments[index + 1]);
			};
			const glm::vec2 top = glm::mix(texel(x0, y0), texel(x0 + 1, y0), fx);
			const glm::vec2 bottom = glm::mix(texel(x0, y0 + 1), texel(x0 + 1, y0 + 1), fx);
			return glm::mix(top, bottom, fy);
		}

		// The 8-probe cage around position: indices and normalised weights; count 0 when no probe contributes.
		uint32_t Cage(const glm::vec3& position, const glm::vec3& normal, const glm::vec3& toCamera, uint32_t indices[8], float weights[8]) const
		{
			const glm::vec3 biased = GlslGi::DE_GIBiasedPosition(position, normal, toCamera, NormalBias, ViewBias);
			const glm::vec3 grid = (biased - Origin) / Input.Spacing;
			const glm::ivec3 counts(Counts);
			const glm::ivec3 base = GlslGi::DE_GICageBase(grid, counts);
			const glm::vec3 alpha = GlslGi::DE_GICageAlpha(grid, base, counts);

			uint32_t count = 0;
			float total = 0.0f;
			for (int corner = 0; corner < 8; ++corner)
			{
				const uint32_t probe = static_cast<uint32_t>(GlslGi::DE_GIProbeIndex(GlslGi::DE_GICageCorner(base, corner, counts), counts));
				if (!Active[probe])
					continue;
				const glm::vec3 probePosition = ProbePosition(probe);
				const glm::vec3 fromProbe = biased - probePosition;
				const float fromProbeLength = glm::length(fromProbe);
				const glm::vec3 direction = fromProbeLength > 1e-12f ? fromProbe / fromProbeLength : glm::vec3(0.0f, 0.0f, 1.0f);
				const float weight = GlslGi::DE_GIProbeWeight(position, normal, biased, probePosition,
					GlslGi::DE_GICornerTrilinear(alpha, corner), SampleMoments(probe, direction));
				indices[count] = probe;
				weights[count] = weight;
				total += weight;
				++count;
			}
			if (total <= 0.0f)
				return 0;
			for (uint32_t i = 0; i < count; ++i)
				weights[i] /= total;
			return count;
		}

		glm::vec3 EvaluateField(const std::vector<glm::vec3>& field, uint32_t channel, uint32_t probe, const glm::vec3& normal) const
		{
			const glm::vec3* c = &field[(static_cast<size_t>(channel) * Probes + probe) * k_Coefficients];
			return GlslGi::DE_GIShL2IrradianceOverPi(c[0], c[1], c[2], c[3], c[4], c[5], c[6], c[7], c[8], normal);
		}

		// Abutting boxes (a wall's top under a ceiling slab) give a probe opposite normals that cancel in the sum and
		// leave it on a face, from which relocation escapes through the slab; pick the subset with fewest back faces.
		glm::vec3 NudgeOffFaces(uint32_t probe, const glm::mat3& rotation, const glm::vec3& limit) const
		{
			const glm::vec3 grid = GridPosition(probe);
			const std::vector<glm::vec3> normals = Tree.TouchingNormals(grid, 1e-4f);
			const uint32_t count = std::min(static_cast<uint32_t>(normals.size()), 6u);
			glm::vec3 best(0.0f);
			uint32_t bestBackfaces = (std::numeric_limits<uint32_t>::max)();
			for (uint32_t mask = (1u << count) - 1; mask > 0 && bestBackfaces > 0; --mask)
			{
				glm::vec3 offset(0.0f);
				for (uint32_t i = 0; i < count; ++i)
					if (mask & (1u << i))
						offset += normals[i] * MinFrontface;
				if (glm::any(glm::greaterThan(glm::abs(offset), limit)))
					continue;
				uint32_t backfaces = 0;
				for (uint32_t ray = 0; ray < k_RelocationRays && backfaces < bestBackfaces; ++ray)
					backfaces += Tree.Closest(grid + offset, RayDirection(rotation, ray, k_RelocationRays), k_Infinity).Distance < 0.0f ? 1u : 0u;
				if (backfaces < bestBackfaces)
				{
					bestBackfaces = backfaces;
					best = offset;
				}
			}
			return best;
		}

		void RelocateProbe(uint32_t probe, const glm::mat3& rotation)
		{
			const glm::vec3 limit = Input.Spacing * k_MaxOffsetFraction;
			glm::vec3 offset = NudgeOffFaces(probe, rotation, limit);
			for (uint32_t round = 0; round < k_RelocationRounds; ++round)
			{
				const glm::vec3 position = GridPosition(probe) + offset;
				uint32_t backfaces = 0;
				float closestBack = k_Infinity, closestFront = k_Infinity, farthestFront = 0.0f;
				glm::vec3 closestBackDirection(0.0f), closestFrontDirection(0.0f), farthestFrontDirection(0.0f);
				for (uint32_t ray = 0; ray < k_RelocationRays; ++ray)
				{
					const glm::vec3 direction = RayDirection(rotation, ray, k_RelocationRays);
					const RayHit hit = Tree.Closest(position, direction, k_Infinity);
					if (hit.Distance == k_Infinity)
						continue;
					if (hit.Distance < 0.0f)
					{
						++backfaces;
						if (-hit.Distance < closestBack)
						{
							closestBack = -hit.Distance;
							closestBackDirection = direction;
						}
						continue;
					}
					if (hit.Distance < closestFront)
					{
						closestFront = hit.Distance;
						closestFrontDirection = direction;
					}
					if (hit.Distance > farthestFront)
					{
						farthestFront = hit.Distance;
						farthestFrontDirection = direction;
					}
				}

				glm::vec3 candidate;
				if (static_cast<float>(backfaces) > k_BackfaceInactive * static_cast<float>(k_RelocationRays))
					candidate = offset + closestBackDirection * (closestBack + MinFrontface * 0.5f);
				else if (closestFront < MinFrontface && glm::dot(closestFrontDirection, farthestFrontDirection) <= 0.0f)
					candidate = offset + farthestFrontDirection * std::min(farthestFront, MinFrontface);
				else
					break;

				if (glm::any(glm::greaterThan(glm::abs(candidate), limit)))
					break;
				offset = candidate;
			}
			for (int axis = 0; axis < 3; ++axis)
				offset[axis] = HalfToFloat(FloatToSignedHalf(offset[axis]));
			Offsets[probe] = offset;
		}

		void TraceProbe(uint32_t probe)
		{
			const glm::mat3 rotation = ProbeRotation(probe, Input.Settings.Seed);
			RelocateProbe(probe, rotation);
			const glm::vec3 position = ProbePosition(probe);

			CachedHit* hits = &Hits[static_cast<size_t>(probe) * Rays];
			uint32_t backfaces = 0;
			uint32_t misses = 0;
			for (uint32_t ray = 0; ray < Rays; ++ray)
			{
				const glm::vec3 direction = RayDirection(rotation, ray, Rays);
				const RayHit hit = Tree.Closest(position, direction, k_Infinity);
				CachedHit& cached = hits[ray];
				cached.Distance = hit.Distance;
				cached.Normal = PackOctNormal(hit.Normal == glm::vec3(0.0f) ? -direction : hit.Normal);
				cached.Material = hit.Material;
				cached.SunMask = 0;
				if (hit.Distance == k_Infinity)
				{
					++misses;
					continue;
				}
				if (hit.Distance < 0.0f)
				{
					++backfaces;
					continue;
				}
				const glm::vec3 point = position + direction * hit.Distance;
				const glm::vec3 lifted = point + hit.Normal * (1e-3f + 1e-4f * hit.Distance);
				for (uint32_t sun = 0; sun < Suns; ++sun)
				{
					const glm::vec3 toSun = -Input.Settings.SunDirections[sun];
					if (glm::dot(hit.Normal, toSun) > 0.0f && !Tree.Occluded(lifted, toSun, k_Infinity))
						cached.SunMask |= 1u << sun;
				}
			}

			Active[probe] = static_cast<float>(backfaces) <= k_BackfaceInactive * static_cast<float>(Rays) ? 1 : 0;
			SkyVisibility[probe] = static_cast<float>(misses) / static_cast<float>(Rays);
			WriteMoments(probe, rotation, hits);
		}

		void WriteMoments(uint32_t probe, const glm::mat3& rotation, const CachedHit* hits)
		{
			std::vector<glm::vec3> directions(Rays);
			std::vector<float> distances(Rays);
			for (uint32_t ray = 0; ray < Rays; ++ray)
			{
				directions[ray] = RayDirection(rotation, ray, Rays);
				const float distance = hits[ray].Distance;
				distances[ray] = distance == k_Infinity ? MaxDistance : std::min(distance < 0.0f ? -distance * k_BackfaceDistanceScale : distance, MaxDistance);
			}

			const uint32_t tileX = (probe % TilesPerRow) * k_Tile;
			const uint32_t tileY = (probe / TilesPerRow) * k_Tile;
			const auto at = [&](uint32_t x, uint32_t y) { return (static_cast<size_t>(tileY + y) * AtlasWidth + tileX + x) * 2; };

			for (uint32_t y = 0; y < k_Interior; ++y)
			{
				for (uint32_t x = 0; x < k_Interior; ++x)
				{
					const glm::vec3 texelDirection = GlslGi::DE_GIVisibilityTexelDirection(static_cast<int>(x), static_cast<int>(y));
					float total = 0.0f, mean = 0.0f, meanSquared = 0.0f;
					float bestDot = -2.0f;
					uint32_t nearest = 0;
					for (uint32_t ray = 0; ray < Rays; ++ray)
					{
						const float cosine = glm::dot(texelDirection, directions[ray]);
						if (cosine > bestDot)
						{
							bestDot = cosine;
							nearest = ray;
						}
						if (cosine <= 0.0f)
							continue;
						const float weight = std::pow(cosine, k_MomentSharpness);
						total += weight;
						mean += weight * distances[ray];
						meanSquared += weight * distances[ray] * distances[ray];
					}
					if (total < 1e-6f)
					{
						mean = distances[nearest];
						meanSquared = mean * mean;
					}
					else
					{
						mean /= total;
						meanSquared /= total;
					}
					const size_t index = at(x + 1, y + 1);
					Moments[index] = HalfToFloat(FloatToHalf(mean));
					Moments[index + 1] = HalfToFloat(FloatToHalf(meanSquared));
				}
			}

			const auto copy = [&](uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy) {
				const size_t from = at(sx, sy);
				const size_t to = at(dx, dy);
				Moments[to] = Moments[from];
				Moments[to + 1] = Moments[from + 1];
			};
			for (uint32_t i = 1; i <= k_Interior; ++i)
			{
				copy(i, 0, k_Tile - 1 - i, 1);
				copy(i, k_Tile - 1, k_Tile - 1 - i, k_Interior);
				copy(0, i, 1, k_Tile - 1 - i);
				copy(k_Tile - 1, i, k_Interior, k_Tile - 1 - i);
			}
			copy(0, 0, k_Interior, k_Interior);
			copy(k_Tile - 1, 0, 1, k_Interior);
			copy(0, k_Tile - 1, k_Interior, 1);
			copy(k_Tile - 1, k_Tile - 1, 1, 1);
		}

		void ShadeProbe(uint32_t probe)
		{
			glm::vec3* out = nullptr;
			if (!Active[probe])
			{
				for (uint32_t channel = 0; channel < Channels; ++channel)
				{
					out = &NextField[(static_cast<size_t>(channel) * Probes + probe) * k_Coefficients];
					std::fill(out, out + k_Coefficients, glm::vec3(0.0f));
				}
				return;
			}

			const glm::mat3 rotation = ProbeRotation(probe, Input.Settings.Seed);
			const glm::vec3 position = ProbePosition(probe);
			const CachedHit* hits = &Hits[static_cast<size_t>(probe) * Rays];
			const bool bounce = Iteration > 0;
			const bool emissive = Input.Settings.IncludeEmissive;

			glm::vec3 sums[k_MaxChannels * k_Coefficients];
			glm::vec3 radiance[k_MaxChannels];
			std::fill(sums, sums + Channels * k_Coefficients, glm::vec3(0.0f));
			for (uint32_t ray = 0; ray < Rays; ++ray)
			{
				const glm::vec3 direction = RayDirection(rotation, ray, Rays);
				const CachedHit& hit = hits[ray];
				std::fill(radiance, radiance + Channels, glm::vec3(0.0f));
				if (hit.Distance == k_Infinity)
					radiance[0] = glm::vec3(1.0f);
				else if (hit.Distance > 0.0f)
				{
					const Material& material = Materials[hit.Material];
					const glm::vec3 normal = UnpackOctNormal(hit.Normal);
					if (emissive)
						radiance[1] = material.Emission;
					for (uint32_t sun = 0; sun < Suns; ++sun)
						if (hit.SunMask & (1u << sun))
							radiance[2 + sun] = material.Albedo * std::max(0.0f, glm::dot(normal, -Input.Settings.SunDirections[sun]));

					if (bounce)
					{
						uint32_t indices[8];
						float weights[8];
						const glm::vec3 point = position + direction * hit.Distance;
						const uint32_t count = Cage(point, normal, -direction, indices, weights);
						for (uint32_t i = 0; i < count; ++i)
							for (uint32_t channel = 0; channel < Channels; ++channel)
								radiance[channel] += material.Albedo * (weights[i] * EvaluateField(Field, channel, indices[i], normal));
					}
				}

				float basis[k_Coefficients];
				for (uint32_t k = 0; k < k_Coefficients; ++k)
					basis[k] = GlslGi::DE_GIShProjectionWeight(static_cast<int>(k), direction);
				for (uint32_t channel = 0; channel < Channels; ++channel)
					for (uint32_t k = 0; k < k_Coefficients; ++k)
						sums[channel * k_Coefficients + k] += radiance[channel] * basis[k];
			}

			const float scale = 4.0f * k_Pi / static_cast<float>(Rays);
			for (uint32_t channel = 0; channel < Channels; ++channel)
			{
				out = &NextField[(static_cast<size_t>(channel) * Probes + probe) * k_Coefficients];
				for (uint32_t k = 0; k < k_Coefficients; ++k)
					out[k] = sums[channel * k_Coefficients + k] * scale;
			}
		}

		void Finalize()
		{
			IrradianceVolumeData& data = Result;
			data.Counts = Counts;
			data.LocalOrigin = Origin;
			data.Spacing = Input.Spacing;
			data.BakeHash = Hash;
			data.Bake = Input.Settings;
			data.NormalBias = NormalBias;
			data.ViewBias = ViewBias;
			data.Channels.clear();
			data.Channels.push_back({ GIChannelKind::Sky, glm::vec3(0.0f) });
			data.Channels.push_back({ GIChannelKind::Static, glm::vec3(0.0f) });
			for (const glm::vec3& direction : Input.Settings.SunDirections)
				data.Channels.push_back({ GIChannelKind::Sun, direction });

			data.ProbeState.resize(static_cast<size_t>(Probes) * 4);
			for (uint32_t probe = 0; probe < Probes; ++probe)
			{
				uint16_t* state = &data.ProbeState[static_cast<size_t>(probe) * 4];
				state[0] = FloatToSignedHalf(Offsets[probe].x);
				state[1] = FloatToSignedHalf(Offsets[probe].y);
				state[2] = FloatToSignedHalf(Offsets[probe].z);
				state[3] = FloatToSignedHalf(Active[probe] ? SkyVisibility[probe] : -1.0f);
			}

			data.ChannelSh.resize(static_cast<size_t>(Probes) * Channels * k_DgiShWords);
			for (uint32_t channel = 0; channel < Channels; ++channel)
			{
				for (uint32_t probe = 0; probe < Probes; ++probe)
				{
					const glm::vec3* c = &Field[(static_cast<size_t>(channel) * Probes + probe) * k_Coefficients];
					float halves[2 * k_DgiShWords] = {};
					for (uint32_t k = 0; k < k_Coefficients; ++k)
						for (int component = 0; component < 3; ++component)
							halves[k * 3 + component] = c[k][component];
					uint32_t* words = &data.ChannelSh[(static_cast<size_t>(channel) * Probes + probe) * k_DgiShWords];
					for (uint32_t word = 0; word < k_DgiShWords; ++word)
						words[word] = PackHalf2(halves[word * 2], halves[word * 2 + 1]);
				}
			}

			data.VisibilityTilesPerRow = TilesPerRow;
			data.Visibility.resize(Moments.size());
			for (size_t i = 0; i < Moments.size(); ++i)
				data.Visibility[i] = FloatToHalf(Moments[i]);
		}
	};

	bool ComputeGrid(const glm::vec3& size, const glm::vec3& spacing, glm::uvec3& counts, glm::vec3& localOrigin)
	{
		for (int axis = 0; axis < 3; ++axis)
		{
			if (!(spacing[axis] > 0.0f) || !(size[axis] >= 0.0f) || !std::isfinite(size[axis]) || !std::isfinite(spacing[axis]))
				return false;
			const float steps = std::floor(size[axis] / spacing[axis] + 0.5f);
			if (steps > static_cast<float>(IrradianceVolumeData::k_MaxProbes))
				return false;
			counts[axis] = static_cast<uint32_t>(steps) + 1u;
			localOrigin[axis] = -0.5f * static_cast<float>(counts[axis] - 1u) * spacing[axis];
		}
		return true;
	}

	Baker::Baker() = default;
	Baker::~Baker() = default;

	bool Baker::Begin(BakeInput input, std::string* error)
	{
		const auto fail = [&](const std::string& message) {
			if (error)
				*error = message;
			m_State.reset();
			return false;
		};

		auto state = std::make_unique<BakerState>();
		GIBakeSettings& settings = input.Settings;
		settings.RaysPerProbe = std::clamp(settings.RaysPerProbe, 16u, 4096u);
		settings.Bounces = std::min(settings.Bounces, 8u);
		settings.SunAngles = std::clamp(settings.SunAngles, 1u, 16u);
		if (settings.SunDirections.size() > IrradianceVolumeData::k_MaxSunChannels)
			return fail("more than 16 sun directions");
		for (glm::vec3& direction : settings.SunDirections)
		{
			const float length = glm::length(direction);
			if (!(length > 1e-6f) || !std::isfinite(length))
				return fail("a sun direction is zero or not finite");
			direction /= length;
		}

		for (int axis = 0; axis < 3; ++axis)
			if (input.Spacing[axis] > 0.0f && std::isfinite(input.Size[axis]) && input.Size[axis] / input.Spacing[axis] > static_cast<float>(IrradianceVolumeData::k_MaxProbes))
				return fail("the volume needs more than " + std::to_string(IrradianceVolumeData::k_MaxProbes) + " probes along one axis");
		if (!ComputeGrid(input.Size, input.Spacing, state->Counts, state->Origin))
			return fail("the volume size or spacing is invalid");
		const uint64_t probes = static_cast<uint64_t>(state->Counts.x) * state->Counts.y * state->Counts.z;
		if (probes > IrradianceVolumeData::k_MaxProbes)
			return fail("the volume needs " + std::to_string(probes) + " probes, more than " + std::to_string(IrradianceVolumeData::k_MaxProbes));

		if (probes * settings.RaysPerProbe > k_MaxCachedHits)
			return fail("probes x rays per probe is " + std::to_string(probes * settings.RaysPerProbe) + ", more than " + std::to_string(k_MaxCachedHits) + "; lower RaysPerProbe or widen Spacing");
		state->Probes = static_cast<uint32_t>(probes);
		state->Rays = settings.RaysPerProbe;
		state->Suns = static_cast<uint32_t>(settings.SunDirections.size());
		state->Channels = 2 + state->Suns;
		state->Iterations = settings.Bounces + 1;
		const float minSpacing = std::min(input.Spacing.x, std::min(input.Spacing.y, input.Spacing.z));
		state->NormalBias = k_NormalBiasFraction * minSpacing;
		state->ViewBias = k_ViewBiasFraction * minSpacing;
		state->MinFrontface = k_MinFrontfaceFraction * minSpacing;
		const glm::vec3 extent = glm::vec3(state->Counts - glm::uvec3(1u)) * input.Spacing;
		state->MaxDistance = std::min(std::max(glm::length(extent), glm::length(input.Spacing)), k_MaxMomentDistance);

		uint64_t hash = 0xCBF29CE484222325ull;
		hash = Fnv1aValue(hash, input.Size);
		hash = Fnv1aValue(hash, input.Spacing);
		hash = Fnv1aValue(hash, settings.RaysPerProbe);
		hash = Fnv1aValue(hash, settings.Bounces);
		hash = Fnv1aValue(hash, settings.SunAngles);
		hash = Fnv1aValue(hash, settings.Seed);
		hash = Fnv1aValue(hash, static_cast<uint32_t>(settings.IncludeEmissive));
		hash = Fnv1a(hash, settings.SunDirections.data(), settings.SunDirections.size() * sizeof(glm::vec3));
		for (const BakeMesh& mesh : input.Meshes)
		{
			hash = Fnv1a(hash, mesh.Positions.data(), mesh.Positions.size() * sizeof(glm::vec3));
			hash = Fnv1a(hash, mesh.Indices.data(), mesh.Indices.size() * sizeof(uint32_t));
			hash = Fnv1aValue(hash, mesh.Albedo);
			hash = Fnv1aValue(hash, mesh.Emission);
		}
		state->Hash = hash;

		state->Input = std::move(input);
		state->CurrentStage = Stage::BuildBvh;
		m_State = std::move(state);
		return true;
	}

	bool Baker::Step(double budgetMs)
	{
		if (!m_State)
			return true;
		BakerState& s = *m_State;
		const auto start = std::chrono::steady_clock::now();
		const auto elapsedMs = [&]() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count(); };
		const uint32_t batch = std::max(64u, (Jobs::GetWorkerCount() + 1) * 8u);

		while (!s.Cancelled && s.CurrentStage != Stage::Done)
		{
			switch (s.CurrentStage)
			{
			case Stage::BuildBvh:
			{
				std::vector<Triangle> triangles;
				s.Materials.clear();
				for (const BakeMesh& mesh : s.Input.Meshes)
				{
					const uint32_t material = static_cast<uint32_t>(s.Materials.size());
					s.Materials.push_back({ glm::clamp(mesh.Albedo, glm::vec3(0.0f), glm::vec3(0.9f)), glm::max(mesh.Emission, glm::vec3(0.0f)) });
					for (size_t i = 0; i + 2 < mesh.Indices.size(); i += 3)
					{
						const uint32_t a = mesh.Indices[i], b = mesh.Indices[i + 1], c = mesh.Indices[i + 2];
						if (a >= mesh.Positions.size() || b >= mesh.Positions.size() || c >= mesh.Positions.size())
							continue;
						Triangle triangle;
						triangle.V0 = mesh.Positions[a];
						triangle.E1 = mesh.Positions[b] - triangle.V0;
						triangle.E2 = mesh.Positions[c] - triangle.V0;
						const glm::vec3 cross = glm::cross(triangle.E1, triangle.E2);
						const float area = glm::length(cross);
						if (!(area > 1e-12f) || !std::isfinite(area))
							continue;
						triangle.Normal = cross / area;
						triangle.Material = material;
						triangles.push_back(triangle);
					}
				}
				s.Tree.Build(std::move(triangles));

				s.Offsets.assign(s.Probes, glm::vec3(0.0f));
				s.Active.assign(s.Probes, 0);
				s.SkyVisibility.assign(s.Probes, 0.0f);
				s.Hits.resize(static_cast<size_t>(s.Probes) * s.Rays);
				s.TilesPerRow = VisibilityTilesPerRow(s.Probes);
				s.AtlasWidth = s.TilesPerRow * k_Tile;
				s.AtlasHeight = (s.Probes + s.TilesPerRow - 1) / s.TilesPerRow * k_Tile;
				s.Moments.assign(static_cast<size_t>(s.AtlasWidth) * s.AtlasHeight * 2, 0.0f);
				s.Field.assign(static_cast<size_t>(s.Channels) * s.Probes * k_Coefficients, glm::vec3(0.0f));
				s.NextField = s.Field;
				s.NextProbe = 0;
				s.Iteration = 0;
				s.CurrentStage = Stage::Trace;
				break;
			}
			case Stage::Trace:
			case Stage::Bounce:
			{
				const uint32_t begin = s.NextProbe;
				const uint32_t end = std::min(s.Probes, begin + batch);
				const bool trace = s.CurrentStage == Stage::Trace;
				Jobs::ParallelFor(end - begin, 2, [&](uint32_t from, uint32_t to) {
					for (uint32_t probe = begin + from; probe < begin + to; ++probe)
					{
						if (trace)
							s.TraceProbe(probe);
						else
							s.ShadeProbe(probe);
					}
				});
				s.NextProbe = end;
				if (s.NextProbe < s.Probes)
					break;
				s.NextProbe = 0;
				if (trace)
				{
					s.CurrentStage = Stage::Bounce;
					break;
				}
				std::swap(s.Field, s.NextField);
				if (++s.Iteration >= s.Iterations)
					s.CurrentStage = Stage::Finalize;
				break;
			}
			case Stage::Finalize:
				s.Finalize();
				s.Hits.clear();
				s.Hits.shrink_to_fit();
				s.CurrentStage = Stage::Done;
				break;
			default:
				s.CurrentStage = Stage::Done;
				break;
			}
			if (elapsedMs() >= budgetMs)
				break;
		}
		return s.Cancelled || s.CurrentStage == Stage::Done;
	}

	void Baker::Run()
	{
		Step(std::numeric_limits<double>::infinity());
	}

	void Baker::Cancel()
	{
		if (m_State)
			m_State->Cancelled = true;
	}

	bool Baker::IsDone() const
	{
		return m_State && !m_State->Cancelled && m_State->CurrentStage == Stage::Done;
	}

	float Baker::GetProgress() const
	{
		if (!m_State)
			return 0.0f;
		const BakerState& s = *m_State;
		if (s.CurrentStage == Stage::Done)
			return 1.0f;
		const float traceCost = 4.0f;
		const float total = traceCost + static_cast<float>(s.Iterations);
		const float fraction = s.Probes > 0 ? static_cast<float>(s.NextProbe) / static_cast<float>(s.Probes) : 0.0f;
		switch (s.CurrentStage)
		{
		case Stage::Trace:
			return traceCost * fraction / total;
		case Stage::Bounce:
			return (traceCost + static_cast<float>(s.Iteration) + fraction) / total;
		case Stage::Finalize:
			return 0.99f;
		default:
			return 0.0f;
		}
	}

	const IrradianceVolumeData& Baker::GetResult() const
	{
		static const IrradianceVolumeData s_Empty;
		return IsDone() ? m_State->Result : s_Empty;
	}

	glm::vec3 Baker::SampleField(uint32_t channel, const glm::vec3& position, const glm::vec3& normal, const glm::vec3& toCamera) const
	{
		if (!IsDone() || channel >= m_State->Channels)
			return glm::vec3(0.0f);
		uint32_t indices[8];
		float weights[8];
		const uint32_t count = m_State->Cage(position, normal, toCamera, indices, weights);
		glm::vec3 result(0.0f);
		for (uint32_t i = 0; i < count; ++i)
			result += weights[i] * m_State->EvaluateField(m_State->Field, channel, indices[i], normal);
		return result;
	}

	float Baker::GetNormalBias() const
	{
		return m_State ? m_State->NormalBias : 0.0f;
	}

	float Baker::GetViewBias() const
	{
		return m_State ? m_State->ViewBias : 0.0f;
	}

}
