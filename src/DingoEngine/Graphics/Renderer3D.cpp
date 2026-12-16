#include "depch.h"
#include "DingoEngine/Graphics/MaterialAccess.h"
#include "DingoEngine/Graphics/Renderer3D.h"
#include "DingoEngine/Graphics/Renderer3DAccess.h"
#include "DingoEngine/Graphics/UnmanagedShaderWatch.h"
#include "DingoEngine/Graphics/EngineShaders.h"
#include "DingoEngine/Graphics/EnvironmentAccess.h"
#include "DingoEngine/Graphics/EnvironmentShaders.h"
#include "DingoEngine/Graphics/FullscreenPass.h"
#include "DingoEngine/Graphics/GraphicsContext.h"
#include "DingoEngine/Graphics/LightMath.h"
#include "DingoEngine/Graphics/ShadowAtlasAllocator.h"
#include "DingoEngine/Graphics/ShadowTileCache.h"
#include "DingoEngine/Graphics/ParticleRenderer.h"
#include "DingoEngine/Graphics/PbrShaders.h"
#include "DingoEngine/Graphics/RendererBackend.h"
#include "DingoEngine/Graphics/PostProcess.h"
#include "DingoEngine/Graphics/PostProcessAccess.h"
#include "DingoEngine/Graphics/SkinnedVisibility.h"
#include "DingoEngine/Graphics/StaticBatchData.h"
#include "DingoEngine/Graphics/TextureReadback.h"
#include "DingoEngine/Graphics/VolumeNoise.h"

#include <glm/gtc/matrix_access.hpp>
#include <glm/gtc/matrix_inverse.hpp>

#include <glm/gtc/matrix_transform.hpp>

#include <array>
#include <cstring>
#include <type_traits>

#if defined(__SSE__) || defined(_M_X64) || defined(_M_IX86)
	#include <xmmintrin.h>
	#define DE_RENDERER3D_SSE 1
#endif

namespace
{
	// The transmittance under which a Raymarch volume's march stops: what it skips stays under 1/255 for light and scene colour up to about 3.9.
	constexpr float k_RaymarchEarlyOut = 0.001f;
	constexpr const char* k_LitShaderName = "Renderer3DMeshShader";
	constexpr const char* k_SkinnedLitShaderName = "Renderer3DSkinnedMeshShader";
	constexpr const char* k_InstancedLitShaderName = "Renderer3DInstancedMeshShader";

	Dingo::Shader* CreateLitShader(const char* name, const char* define = nullptr)
	{
		Dingo::ShaderParams params = Dingo::ShaderParams().SetName(name);
		if (define)
			params.AddDefine(define);
		return Dingo::Internal::CreateEngineShader(params, "Renderer3D_Lit.glsl");
	}

	// The camera is the one point a view-projection sends to clip (0, 0, k, 0), so it is the
	// inverse image of that direction. An orthographic camera sits at infinity: w is 0 there,
	// and the result is the direction towards it. A singular matrix gives an arbitrary result.
	glm::vec4 CameraPositionFromViewProjection(const glm::mat4& viewProjection)
	{
		const glm::vec4 eye = glm::inverse(viewProjection) * glm::vec4(0.0f, 0.0f, 1.0f, 0.0f);
		if (std::abs(eye.w) > 1e-6f)
			return glm::vec4(glm::vec3(eye) / eye.w, 1.0f);

		const float length = glm::length(glm::vec3(eye));
		return length > 0.0f ? glm::vec4(-glm::vec3(eye) / length, 0.0f) : glm::vec4(0.0f, 0.0f, 1.0f, 0.0f);
	}

	bool IsAffine(const glm::mat4& transform)
	{
		return transform[0][3] == 0.0f && transform[1][3] == 0.0f && transform[2][3] == 0.0f && transform[3][3] == 1.0f;
	}

	// glm's mat4 * vec4 at w = 1, in its order of operations, so every point comes out bit-identical.
	// GCC leaves glm's operator an out-of-line call in the per-vertex loops otherwise.
	struct PointTransform
	{
		explicit PointTransform(const glm::mat4& transform)
			: X(transform[0]), Y(transform[1]), Z(transform[2]), Origin(transform[3])
		{
		}

		glm::vec3 operator()(const glm::vec3& point) const
		{
			return (X * point.x + Y * point.y) + (Z * point.z + Origin);
		}

		glm::vec3 X;
		glm::vec3 Y;
		glm::vec3 Z;
		glm::vec3 Origin;
	};

	// The mesh's bounds placed by an affine transform, padded by far more than the rounding of either
	// this or the vertex transform, so the box holds every transformed vertex. Must match
	// AABB::Transformed's arithmetic and order: docs/performance.md gives games that for their own culling.
	Dingo::AABB WorldBounds(const Dingo::Mesh& mesh, const glm::mat4& transform)
	{
		const Dingo::AABB local(mesh.GetBoundsMin(), mesh.GetBoundsMax());
		if (local.IsEmpty())
			return local;

		const glm::vec3 reach = glm::max(glm::abs(local.Min), glm::abs(local.Max));
#ifdef DE_RENDERER3D_SSE
		const __m128 sign = _mm_set1_ps(-0.0f);
		const __m128 translation = _mm_loadu_ps(&transform[3][0]);
		__m128 low = translation;
		__m128 high = translation;
		__m128 magnitude = _mm_andnot_ps(sign, translation);
		for (int column = 0; column < 3; ++column)
		{
			const __m128 axis = _mm_loadu_ps(&transform[column][0]);
			const __m128 a = _mm_mul_ps(axis, _mm_set1_ps(local.Min[column]));
			const __m128 b = _mm_mul_ps(axis, _mm_set1_ps(local.Max[column]));
			// MINPS and MAXPS return their second operand on a tie or a NaN, as std::min and std::max return their first.
			low = _mm_add_ps(low, _mm_min_ps(b, a));
			high = _mm_add_ps(high, _mm_max_ps(b, a));
			magnitude = _mm_add_ps(magnitude, _mm_mul_ps(_mm_andnot_ps(sign, axis), _mm_set1_ps(reach[column])));
		}
		if ((_mm_movemask_ps(_mm_cmpgt_ps(low, high)) & 0x7) == 0)
		{
			const __m128 pad = _mm_mul_ps(magnitude, _mm_set1_ps(1e-5f));
			low = _mm_sub_ps(low, pad);
			high = _mm_add_ps(high, pad);
		}
		alignas(16) float lows[4];
		alignas(16) float highs[4];
		_mm_store_ps(lows, low);
		_mm_store_ps(highs, high);
		return Dingo::AABB(glm::vec3(lows[0], lows[1], lows[2]), glm::vec3(highs[0], highs[1], highs[2]));
#else
		Dingo::AABB placed = local.Transformed(transform);
		glm::vec3 magnitude = glm::abs(glm::vec3(transform[3]));
		for (int column = 0; column < 3; ++column)
			magnitude += glm::abs(glm::vec3(transform[column])) * reach[column];
		if (!glm::any(glm::greaterThan(placed.Min, placed.Max)))
		{
			const glm::vec3 pad = magnitude * 1e-5f;
			placed = Dingo::AABB(placed.Min - pad, placed.Max + pad);
		}
		return placed;
#endif
	}

	// Wholly behind the plane, by more than the GPU's own rounding of the same test could undo:
	// a culled mesh must be one that could not have drawn a pixel.
	bool BoxBehindPlane(const glm::vec4& plane, const Dingo::AABB& box)
	{
		const glm::vec3 normal(plane);
		const glm::vec3 farthest(normal.x >= 0.0f ? box.Max.x : box.Min.x, normal.y >= 0.0f ? box.Max.y : box.Min.y, normal.z >= 0.0f ? box.Max.z : box.Min.z);
		const float distance = glm::dot(normal, farthest) + plane.w;
		return distance < -1e-5f * (glm::dot(glm::abs(normal), glm::abs(farthest)) + std::abs(plane.w));
	}

	// Left, right, bottom and top: a view culls by its sides alone unless the far plane is known safe.
	// D3D clamps depth instead of clipping it, so geometry before the near plane still draws there.
	bool BoxOutsideSides(const std::array<glm::vec4, Dingo::Frustum::PlaneCount>& planes, const Dingo::AABB& box)
	{
		for (uint32_t plane = Dingo::Frustum::Left; plane <= Dingo::Frustum::Top; ++plane)
		{
			if (BoxBehindPlane(planes[plane], box))
				return true;
		}
		return false;
	}

	void GrowBounds(Dingo::AABB& box, bool& bounded, const Dingo::AABB& add, bool addBounded)
	{
		bounded = bounded && addBounded;
		if (add.IsEmpty())
			return;
		if (box.IsEmpty())
			box = add;
		else
			box = Dingo::AABB(glm::min(box.Min, add.Min), glm::max(box.Max, add.Max));
	}

	// BoxOutsideSides with the four sides in the lanes of one register, each lane in BoxBehindPlane's
	// arithmetic and order, so both cull the same boxes.
#ifdef DE_RENDERER3D_SSE
	class SidePlanes
	{
	public:
		explicit SidePlanes(const std::array<glm::vec4, Dingo::Frustum::PlaneCount>& planes)
		{
			m_X = _mm_loadu_ps(&planes[Dingo::Frustum::Left].x);
			m_Y = _mm_loadu_ps(&planes[Dingo::Frustum::Right].x);
			m_Z = _mm_loadu_ps(&planes[Dingo::Frustum::Bottom].x);
			m_W = _mm_loadu_ps(&planes[Dingo::Frustum::Top].x);
			_MM_TRANSPOSE4_PS(m_X, m_Y, m_Z, m_W);
			m_AbsW = _mm_andnot_ps(_mm_set1_ps(-0.0f), m_W);
		}

		// |n| * |f| is |n * f| exactly, so the scale reuses the distance's products.
		bool BoxOutside(const Dingo::AABB& box) const
		{
			const __m128 sign = _mm_set1_ps(-0.0f);
			const __m128 zero = _mm_setzero_ps();
			const auto farthest = [zero](__m128 normal, float low, float high)
			{
				const __m128 positive = _mm_cmpge_ps(normal, zero);
				return _mm_or_ps(_mm_and_ps(positive, _mm_set1_ps(high)), _mm_andnot_ps(positive, _mm_set1_ps(low)));
			};
			const __m128 x = _mm_mul_ps(m_X, farthest(m_X, box.Min.x, box.Max.x));
			const __m128 y = _mm_mul_ps(m_Y, farthest(m_Y, box.Min.y, box.Max.y));
			const __m128 z = _mm_mul_ps(m_Z, farthest(m_Z, box.Min.z, box.Max.z));
			const __m128 distance = _mm_add_ps(_mm_add_ps(_mm_add_ps(x, y), z), m_W);
			const __m128 scale = _mm_add_ps(_mm_add_ps(_mm_add_ps(_mm_andnot_ps(sign, x), _mm_andnot_ps(sign, y)), _mm_andnot_ps(sign, z)), m_AbsW);
			return _mm_movemask_ps(_mm_cmplt_ps(distance, _mm_mul_ps(_mm_set1_ps(-1e-5f), scale))) != 0;
		}

	private:
		__m128 m_X, m_Y, m_Z, m_W, m_AbsW;
	};
#else
	class SidePlanes
	{
	public:
		explicit SidePlanes(const std::array<glm::vec4, Dingo::Frustum::PlaneCount>& planes)
			: m_Planes(planes)
		{}

		bool BoxOutside(const Dingo::AABB& box) const { return BoxOutsideSides(m_Planes, box); }

	private:
		std::array<glm::vec4, Dingo::Frustum::PlaneCount> m_Planes;
	};
#endif

	bool BoxInside(const Dingo::AABB& box, const glm::vec3& low, const glm::vec3& high)
	{
		return glm::all(glm::greaterThanEqual(box.Min, low)) && glm::all(glm::lessThanEqual(box.Max, high));
	}

	bool IsDepthPastFarRejected(const Dingo::Material& material)
	{
		// Past the far plane Vulkan clips and D3D clamps the depth to 1, which Less never passes. D3D
		// adds the bias before clamping, so a biased material can still draw there.
		const Dingo::MaterialParams& params = material.GetParams();
		return params.DepthTest && params.DepthCompare == Dingo::DepthCompare::Less && params.DepthBias == 0 && params.SlopeScaledDepthBias == 0.0f;
	}

	// By the strongest channel, not luminance: a pure blue light is as strong as a pure green one
	// of the same intensity, so which of them a budget keeps comes down to distance.
	float Strength(const glm::vec3& color)
	{
		return std::max({ color.r, color.g, color.b });
	}

	using Dingo::Internal::IsFinite;

	float FiniteOr(float value, float fallback)
	{
		return std::isfinite(value) ? value : fallback;
	}

	float SrgbChannelToLinear(float c)
	{
		return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
	}

	float LinearChannelToSrgb(float c)
	{
		c = std::max(c, 0.0f);
		return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
	}

	glm::vec3 SrgbToLinear(const glm::vec3& c)
	{
		return glm::vec3(SrgbChannelToLinear(c.x), SrgbChannelToLinear(c.y), SrgbChannelToLinear(c.z));
	}

	glm::vec3 LinearToSrgb(const glm::vec3& c)
	{
		return glm::vec3(LinearChannelToSrgb(c.x), LinearChannelToSrgb(c.y), LinearChannelToSrgb(c.z));
	}

	// A lit material is known by its shader, and the renderer that draws it need not be the one that
	// created it.
	std::vector<const Dingo::Shader*> s_LitShaders;

	bool IsLitShader(const Dingo::Shader* shader)
	{
		return shader && (std::find(s_LitShaders.begin(), s_LitShaders.end(), shader) != s_LitShaders.end() || Dingo::Internal::IsPbrShader(shader));
	}

	bool IsPbrMaterial(const Dingo::Material& material)
	{
		return Dingo::Internal::IsPbrShader(material.GetShader());
	}

	uint32_t FloorPowerOfTwo(uint32_t value)
	{
		uint32_t power = 1;
		while (power * 2 <= value)
			power *= 2;
		return power;
	}

	// 0 at the cutoff, 1 from (1 + band) times it up, smooth between.
	float BudgetFade(float priority, float cutoff, float band)
	{
		if (!(cutoff > 0.0f))
			return 1.0f;
		const float t = std::clamp((priority / cutoff - 1.0f) / band, 0.0f, 1.0f);
		return t * t * (3.0f - 2.0f * t);
	}

	bool SphereTouchesBox(const glm::vec3& center, float radius, const glm::vec3& low, const glm::vec3& high)
	{
		const glm::vec3 nearest = glm::clamp(center, low, high);
		const glm::vec3 offset = nearest - center;
		return glm::dot(offset, offset) <= radius * radius;
	}

	// A tile wider than its cone by `guard` texels on each side, so a kernel near the cone's edge (or a cube
	// face's) reads depth that was rendered: 2 for the 4 x 4 texel PCF kernel.
	float TileHalfAngleTangent(float coneTangent, uint32_t size, uint32_t guard)
	{
		return coneTangent * static_cast<float>(size) / static_cast<float>(size - 2 * guard);
	}

	void FillObjectRecord(const Dingo::SurfaceOverride& surface, glm::vec4& emissive, glm::vec4& surfaceParams)
	{
		emissive = glm::vec4(IsFinite(surface.EmissiveColor) ? surface.EmissiveColor : glm::vec3(0.0f), FiniteOr(surface.EmissiveStrength, 0.0f));
		surfaceParams = glm::vec4(glm::clamp(FiniteOr(surface.Roughness, 0.5f), 0.0f, 1.0f), std::max(FiniteOr(surface.Specular, 0.0f), 0.0f), glm::clamp(FiniteOr(surface.Metallic, 0.0f), 0.0f, 1.0f), 0.0f);
	}

	uint32_t UsedSlots(const Dingo::Material& material)
	{
		return IsPbrMaterial(material) ? Dingo::Renderer3D::k_PbrTextureSlots : 1u;
	}

	// A lit shader declares one texture slot and a PBR shader five; a binding set naming more would
	// name bindings its layout lacks.
	bool BindsPastSlot(const Dingo::Material& material, uint32_t slots)
	{
		for (uint32_t slot = slots; slot < Dingo::Material::k_MaxTextureSlots; ++slot)
		{
			if (material.GetTexture(slot))
				return true;
		}
		for (uint32_t slot = slots; slot < Dingo::Material::k_MaxSamplerSlots; ++slot)
		{
			if (material.GetSampler(slot))
				return true;
		}
		return false;
	}

	bool BindsPastItsSlots(const Dingo::Material& material)
	{
		return BindsPastSlot(material, UsedSlots(material));
	}

	void WarnSlotsPast(const Dingo::Material& material)
	{
		const std::string& name = material.GetParams().DebugName;
		DE_CORE_WARN("Renderer3D: {} material '{}' has a texture or sampler past slot {}, which the {} shader has no binding for; it is not drawn until that slot is cleared.",
			IsPbrMaterial(material) ? "PBR" : "lit", name.empty() ? "<unnamed>" : name.c_str(), UsedSlots(material) - 1, IsPbrMaterial(material) ? "PBR" : "lit");
	}
}

namespace Dingo
{

	Renderer3D* Renderer3D::Create(const Renderer3DParams& params)
	{
		Renderer3D* renderer = new Renderer3D(params);
		renderer->Initialize();
		return renderer;
	}

	Renderer3D::Renderer3D(const Renderer3DParams& params)
		: m_Params(params)
		, m_RaymarchEarlyOut(k_RaymarchEarlyOut)
	{
		m_Params.Capabilities.VolumetricGrid = glm::uvec3(std::clamp(params.Capabilities.VolumetricGrid.x, 8u, 256u), std::clamp(params.Capabilities.VolumetricGrid.y, 8u, 256u), std::clamp(params.Capabilities.VolumetricGrid.z, 8u, 128u));
	}

	Renderer3D::~Renderer3D()
	{
		Shutdown();
	}

	void Renderer3D::Initialize()
	{
		m_Shader = CreateLitShader(k_LitShaderName);
		s_LitShaders.push_back(m_Shader);
		Internal::WatchUnmanagedShader(m_Shader);

		m_SkinnedLayout = VertexLayout()
			.SetStride(sizeof(SkinnedMeshVertex))
			.AddAttribute("a_Position", Format::RGB32_FLOAT, offsetof(SkinnedMeshVertex, Position))
			.AddAttribute("a_Normal", Format::RGB32_FLOAT, offsetof(SkinnedMeshVertex, Normal))
			.AddAttribute("a_TexCoord", Format::RG32_FLOAT, offsetof(SkinnedMeshVertex, TexCoord))
			.AddAttribute("a_Joints", Format::RGBA16_UINT, offsetof(SkinnedMeshVertex, Joints))
			.AddAttribute("a_Weights", Format::RGBA32_FLOAT, offsetof(SkinnedMeshVertex, Weights));

		// Vulkan takes locations from attribute order and warns about every one the vertex shader
		// skips, so the depth pass reads only what Renderer3D_Shadow.glsl declares.
		m_SkinnedShadowLayout = VertexLayout()
			.SetStride(sizeof(SkinnedMeshVertex))
			.AddAttribute("a_Position", Format::RGB32_FLOAT, offsetof(SkinnedMeshVertex, Position))
			.AddAttribute("a_Joints", Format::RGBA16_UINT, offsetof(SkinnedMeshVertex, Joints))
			.AddAttribute("a_Weights", Format::RGBA32_FLOAT, offsetof(SkinnedMeshVertex, Weights));
		m_SkinnedShadowLayerLayout = VertexLayout()
			.SetStride(sizeof(SkinnedMeshVertex))
			.AddAttribute("a_Position", Format::RGB32_FLOAT, offsetof(SkinnedMeshVertex, Position))
			.AddAttribute("a_Normal", Format::RGB32_FLOAT, offsetof(SkinnedMeshVertex, Normal))
			.AddAttribute("a_Joints", Format::RGBA16_UINT, offsetof(SkinnedMeshVertex, Joints))
			.AddAttribute("a_Weights", Format::RGBA32_FLOAT, offsetof(SkinnedMeshVertex, Weights));

		m_Layout = VertexLayout()
			.SetStride(sizeof(Vertex))
			.AddAttribute("a_Position", Format::RGB32_FLOAT, offsetof(Vertex, Position))
			.AddAttribute("a_Normal", Format::RGB32_FLOAT, offsetof(Vertex, Normal))
			.AddAttribute("a_Color", Format::RGBA32_FLOAT, offsetof(Vertex, Color))
			.AddAttribute("a_TexCoord", Format::RG32_FLOAT, offsetof(Vertex, TexCoord));
		m_LitLayout = VertexLayout(m_Layout)
			.AddAttribute("a_ObjectIndex", Format::R32_UINT, offsetof(Vertex, ObjectIndex));
		m_MeshLayout = VertexLayout()
			.SetStride(sizeof(MeshVertex))
			.AddAttribute("a_Position", Format::RGB32_FLOAT, offsetof(MeshVertex, Position))
			.AddAttribute("a_Normal", Format::RGB32_FLOAT, offsetof(MeshVertex, Normal))
			.AddAttribute("a_TexCoord", Format::RG32_FLOAT, offsetof(MeshVertex, TexCoord));
		m_MeshShadowLayout = VertexLayout()
			.SetStride(sizeof(MeshVertex))
			.AddAttribute("a_Position", Format::RGB32_FLOAT, offsetof(MeshVertex, Position));

		m_StaticShared = std::make_shared<Internal::StaticBatchShared>();
		m_ObjectRecords.assign(1, ObjectRecord{});
		m_ObjectCapacity = 256;
		const std::vector<ObjectRecord> noRecords(m_ObjectCapacity);
		m_ObjectBuffer = GraphicsBuffer::CreateStorageBuffer(m_ObjectCapacity * sizeof(ObjectRecord), "Renderer3D_ObjectData", noRecords.data());

		m_Material = CreateLitMaterial(MaterialParams().SetDebugName("Renderer3D_Material"));

		// Every EndScene writes it, and on Vulkan a volatile buffer only has room for the writes of
		// MaxWritesPerFrame scenes a frame before later ones are dropped.
		m_SceneUniformBuffer = GraphicsBuffer::Create(GraphicsBufferParams()
			.SetDebugName("Renderer3D_SceneUBO")
			.SetByteSize(sizeof(CameraData))
			.SetType(BufferType::UniformBuffer)
			.SetIsVolatile(true)
			.SetUpload(BufferUpload::Deferred)
			.SetMaxWritesPerFrame(k_MaxScenesPerFrame));

		// The lit shader binds the shadows always, so every scene writes them, cast or not.
		m_ShadowDataBuffer = GraphicsBuffer::Create(GraphicsBufferParams()
			.SetDebugName("Renderer3D_ShadowData")
			.SetByteSize(sizeof(ShadowData))
			.SetType(BufferType::UniformBuffer)
			.SetIsVolatile(true)
			.SetUpload(BufferUpload::Deferred)
			.SetMaxWritesPerFrame(k_MaxScenesPerFrame));
		m_ShadowSampler = Sampler::Create(SamplerParams().SetCompare(true));
		m_PlaceholderShadowAtlas = Texture::Create(TextureParams()
			.SetDebugName("Renderer3D_NoShadowAtlas")
			.SetWidth(1)
			.SetHeight(1)
			.SetFormat(TextureFormat::D32)
			.SetDimension(TextureDimension::Texture2D)
			.SetIsRenderTarget(true));
		SetShadowSettings(m_Params.Shadows);

		m_IblSpecular = Texture::Create(TextureParams()
			.SetDebugName("Renderer3D_IblSpecular")
			.SetWidth(Internal::k_IblFaceSize)
			.SetHeight(Internal::k_IblFaceSize)
			.SetMipLevels(Internal::k_IblMipLevels)
			.SetFormat(TextureFormat::RGBA16F)
			.SetDimension(TextureDimension::TextureCube));
		m_IblIrradiance = GraphicsBuffer::CreateStorageBuffer(Internal::k_IblIrradianceBytes, "Renderer3D_IblIrradiance");
		Internal::GetBrdfLut();
		CreateGlobalIlluminationResources();

		const uint16_t noFogTexel[4] = { 0x0000, 0x0000, 0x0000, 0x3C00 };
		m_VolumetricIntegrated = Texture::Create(TextureParams()
			.SetDebugName("Renderer3D_VolumetricIntegrated")
			.SetWidth(1)
			.SetHeight(1)
			.SetDepth(1)
			.SetFormat(TextureFormat::RGBA16F)
			.SetDimension(TextureDimension::Texture3D)
			.SetIsStorage(true)
			.SetInitialData(noFogTexel));
		m_VolumetricDataBuffer = GraphicsBuffer::Create(GraphicsBufferParams()
			.SetDebugName("Renderer3D_VolumetricData")
			.SetByteSize(sizeof(VolumetricData))
			.SetType(BufferType::UniformBuffer)
			.SetIsVolatile(true)
			.SetUpload(BufferUpload::Deferred)
			.SetMaxWritesPerFrame(k_MaxScenesPerFrame));
		m_FogVolumeBuffer = GraphicsBuffer::Create(GraphicsBufferParams()
			.SetDebugName("Renderer3D_FogVolumeData")
			.SetByteSize(sizeof(FogVolumeData))
			.SetType(BufferType::UniformBuffer)
			.SetIsVolatile(true)
			.SetUpload(BufferUpload::Deferred)
			.SetMaxWritesPerFrame(k_MaxScenesPerFrame));
		{
			const std::vector<uint8_t> noise = Internal::GenerateVolumeNoise();
			m_VolumeNoise = Texture::Create(TextureParams()
				.SetDebugName("Renderer3D_VolumeNoise")
				.SetWidth(Internal::k_VolumeNoiseSize)
				.SetHeight(Internal::k_VolumeNoiseSize)
				.SetDepth(Internal::k_VolumeNoiseSize)
				.SetFormat(TextureFormat::R8)
				.SetDimension(TextureDimension::Texture3D)
				.SetInitialData(noise.data()));
			m_VolumeNoiseSampler = Sampler::Create(SamplerParams().SetAddressMode(SamplerAddressMode::Wrap));
		}

		m_Particles = std::make_unique<Internal::ParticleRenderer>(std::clamp(m_Params.Capabilities.MaxParticles, 64u, k_MaxParticlesLimit));
		m_SkinnedVisibility = std::make_shared<Internal::SkinnedVisibility>();

		// Built-in unit primitives for the DrawBox/DrawSphere conveniences.
		m_BoxMesh = Mesh::CreateBox();
		m_SphereMesh = Mesh::CreateSphere(0.5f, 16, 16);
	}

	void Renderer3D::Shutdown()
	{
		m_Particles.reset();

		m_SceneStaticBatches.clear();
		m_StaticShadowDraws.clear();
		if (m_StaticShared)
		{
			for (Internal::StaticBatchData* batch : m_StaticShared->Live)
			{
				for (Internal::StaticCell& cell : batch->Cells)
				{
					DestroyAndDelete(cell.VertexBuffer);
					DestroyAndDelete(cell.IndexBuffer);
				}
			}
			for (auto& [buffer, frame] : m_StaticShared->Retired)
				DestroyAndDelete(buffer);
			m_StaticShared->Retired.clear();
			m_StaticShared->RendererAlive = false;
			m_StaticShared.reset();
		}

		DestroyAndDelete(m_ArenaVertexBuffer);
		DestroyAndDelete(m_ArenaIndexBuffer);
		for (auto& [buffer, frame] : m_RetiredArenaBuffers)
			DestroyAndDelete(buffer);
		m_RetiredArenaBuffers.clear();
		m_ArenaVertexCapacity = 0;
		m_ArenaIndexCapacity = 0;
		DestroyAndDelete(m_ObjectBuffer);
		m_ObjectCapacity = 0;
		m_ObjectRecords.clear();
		m_SceneVertices.clear();
		m_SceneIndices.clear();
		m_Batches.clear();
		m_LastBatch = nullptr;
		m_DrawOrder.clear();
		m_StaticSubmissions.clear();
		m_StaticSubmissionData.clear();
		m_SceneChunks.clear();
		m_DrawSlots.clear();
		m_ChunkDraws.clear();
		m_TranslucentSubmissions.clear();
		m_TranslucentVertices.clear();
		m_TranslucentIndices.clear();
		m_TranslucentChunks.clear();
		m_TranslucentDraws.clear();
		m_TranslucentMaterials.clear();

		delete m_BoxMesh;
		delete m_SphereMesh;
		m_BoxMesh = nullptr;
		m_SphereMesh = nullptr;

		for (auto& [id, entry] : m_SkinnedTwins)
			DestroyAndDelete(entry.Twin);
		m_SkinnedTwins.clear();
		for (auto& [id, entry] : m_InstancedTwins)
			DestroyAndDelete(entry.Twin);
		m_InstancedTwins.clear();
		for (auto& [id, entry] : m_SkyboxMaterials)
			DestroyAndDelete(entry.Sky);
		m_SkyboxMaterials.clear();
		m_InstanceGroups.clear();
		m_InstanceGroupLookup.Clear();
		m_InstanceRecords.clear();
		DestroyAndDelete(m_InstanceBuffer);
		m_InstanceCapacity = 0;
		DestroyAndDelete(m_InstanceDrawBuffer);
		Internal::UnwatchUnmanagedShader(m_InstancedShader);
		DestroyAndDelete(m_InstancedShader);
		m_SkinnedSubmissions.clear();
		m_SkinnedInstances.clear();
		m_SkinnedJoints.clear();
		m_UnskinnedPalettes.clear();
		DestroyAndDelete(m_SkinBuffer);
		DestroyAndDelete(m_SkinPaletteBuffer);
		m_SkinPaletteCapacity = 0;
		m_SkinPalette.clear();
		Internal::UnwatchUnmanagedShader(m_SkinnedShader);
		DestroyAndDelete(m_SkinnedShader);

		DestroyShadowMaterials();
		Internal::UnwatchUnmanagedShader(m_ShadowShader);
		Internal::UnwatchUnmanagedShader(m_SkinnedShadowShader);
		Internal::UnwatchUnmanagedShader(m_InstancedShadowShader);
		DestroyAndDelete(m_ShadowShader);
		DestroyAndDelete(m_SkinnedShadowShader);
		DestroyAndDelete(m_InstancedShadowShader);
		DestroyAndDelete(m_ShadowClearMaterial);
		Internal::UnwatchUnmanagedShader(m_ShadowClearShader);
		DestroyAndDelete(m_ShadowClearShader);
		DestroyAndDelete(m_ShadowLayerClearMaterial);
		Internal::UnwatchUnmanagedShader(m_ShadowLayerClearShader);
		DestroyAndDelete(m_ShadowLayerClearShader);
		for (auto& shaders : m_ShadowLayerShaders)
		{
			for (Shader*& shader : shaders)
			{
				Internal::UnwatchUnmanagedShader(shader);
				DestroyAndDelete(shader);
			}
		}
		DestroyAndDelete(m_ShadowLayer);
		DestroyAndDelete(m_ShadowLayerFar);
		InvalidateShadowCache();
		m_ShadowTileCache.reset();
		m_ShadowCasterRecords.clear();
		DestroyAndDelete(m_ShadowAtlas);
		DestroyAndDelete(m_PlaceholderShadowAtlas);
		DestroyAndDelete(m_ShadowSampler);
		DestroyAndDelete(m_IblSpecular);
		DestroyAndDelete(m_IblIrradiance);
		DestroyAndDelete(m_IblShRotate);
		m_IblSourceId = 0;
		m_IblSourceGeneration = 0;
		m_IblRotation = 0.0f;
		m_IblShRotateSourceId = 0;
		m_IblShRotateSourceGeneration = 0;
		DestroyAndDelete(m_ShadowDataBuffer);
		DestroyAndDelete(m_ShadowViewsBuffer);
		DestroyRaymarchResources();
		delete m_RaymarchCompositeShader;
		m_RaymarchCompositeShader = nullptr;
		DestroyVolumetricResources();
		DestroyGlobalIlluminationResources();
		DestroyAndDelete(m_VolumetricIntegrated);
		DestroyAndDelete(m_VolumetricDataBuffer);
		DestroyAndDelete(m_FogVolumeBuffer);
		DestroyAndDelete(m_VolumeNoise);
		DestroyAndDelete(m_VolumeNoiseSampler);

		DestroyAndDelete(m_ProbeMaterial);
		delete m_ProbeShader;
		m_ProbeShader = nullptr;
		DestroyAndDelete(m_ProbeBuffer);
		DestroyAndDelete(m_ProbeTarget);
		m_ProbeReadbacks.clear();
		m_ShadowProbes.clear();
		m_GpuProbeKeys.clear();

		DestroyAndDelete(m_SceneUniformBuffer);
		DestroyAndDelete(m_Material);
		std::erase(s_LitShaders, m_Shader);
		Internal::UnwatchUnmanagedShader(m_Shader);
		DestroyAndDelete(m_Shader);
	}

	void Renderer3D::BeginScene(const PerspectiveCamera& camera)
	{
		BeginSceneInternal(camera.GetViewProjectionMatrix(), glm::vec4(camera.GetPosition(), 1.0f));
	}

	void Renderer3D::BeginScene(const glm::mat4& viewProjection)
	{
		BeginSceneInternal(viewProjection, CameraPositionFromViewProjection(viewProjection));
	}

	void Renderer3D::BeginSceneInternal(const glm::mat4& viewProjection, const glm::vec4& cameraPosition)
	{
		m_SceneActive = true;
		m_SceneSkipped = Renderer::IsFrameSkipped();
		if (m_SceneSkipped)
			return;

		m_CameraData.ViewProjection = viewProjection;
		m_CameraData.CameraPosition = cameraPosition;

		const uint64_t frame = Renderer::GetFrameIndex();
		m_SceneOfFrame = frame == m_SceneFrame ? m_SceneOfFrame + 1 : 0;
		m_SceneFrame = frame;

		m_Statistics = {};
		m_HasCasters = false;

		// Nothing tells the renderer when a material is deleted, so a batch that has sat unused for
		// a while is released, or every deleted material would keep an entry forever.
		m_LastBatch = nullptr;
		for (auto it = m_Batches.begin(); it != m_Batches.end();)
		{
			MaterialBatch& matBatch = it->second;
			matBatch.IdleScenes = matBatch.Enqueued ? 0 : matBatch.IdleScenes + 1;
			if (matBatch.IdleScenes > k_MaxIdleBatchScenes)
			{
				it = m_Batches.erase(it);
				continue;
			}
			matBatch.Enqueued = false;
			++it;
		}
		m_DrawOrder.clear();
		m_StaticSubmissions.clear();
		m_StaticSubmissionData.clear();
		m_ObjectRecords.resize(1);
		m_SceneStaticBatches.clear();
		if (m_StaticShared)
		{
			m_RetiredArenaBuffers.insert(m_RetiredArenaBuffers.end(), m_StaticShared->Retired.begin(), m_StaticShared->Retired.end());
			m_StaticShared->Retired.clear();
		}

		ReleaseIdleTwins(m_SkinnedTwins);
		ReleaseIdleTwins(m_InstancedTwins);
		ReleaseIdleSkyboxes();
		m_SkinnedSubmissions.clear();
		m_SkinnedInstances.clear();
		m_SkinnedJoints.clear();
		m_UnskinnedPalettes.clear();
		m_TranslucentSubmissions.clear();
		m_TranslucentVertices.clear();
		m_TranslucentIndices.clear();
	}

	void Renderer3D::EndScene()
	{
		if (!m_SceneActive)
			return; // guard against EndScene() without BeginScene() (or a double call)

		m_SceneActive = false;
		if (m_SceneSkipped)
		{
			ClearSceneLights();
			ResetLightScatter();
			if (m_Particles)
				m_Particles->ClearScene();
			m_SceneStaticBatches.clear();
			return;
		}

		DE_PROFILE_SCOPE("Renderer3D::EndScene");
		Renderer::BeginGpuTimer("Renderer3D");

		// Written into this frame's command list ahead of every draw that binds it
		// (CommandList::UploadBuffer, the same path material UBOs use).
		{
			DE_PROFILE_SCOPE("Renderer3D::ResolveSceneLights");
			ResolveSceneLights();
		}
		const SceneEnvironment environment = m_PendingEnvironment;
		const bool perspective = m_CameraData.CameraPosition.w > 0.5f;
		m_SkySun = glm::vec4(0.0f);
		if (environment.Environment && environment.Environment->IsProcedural())
			ApplyProceduralSun(environment);
		if (environment.Environment && Internal::EnvironmentAccess::NeedsBake(environment.Environment))
		{
			DE_PROFILE_SCOPE("Renderer3D::PrepareEnvironment");
			const uint64_t generation = Internal::EnvironmentAccess::GetBakeGeneration(environment.Environment);
			environment.Environment->Prepare();
			m_Statistics.EnvironmentBakes += Internal::EnvironmentAccess::GetBakeGeneration(environment.Environment) != generation ? 1 : 0;
		}
		const bool drawSky = environment.Environment && environment.DrawSkybox && environment.Environment->IsReady() && perspective;
		const bool environmentLit = PrepareEnvironmentLighting(environment);
		m_Statistics.EnvironmentLighting = environmentLit;
		m_CameraData.EnvironmentParams = glm::vec4(0.0f);
		if (environmentLit)
		{
			const float rotation = environment.Environment->IsProcedural() ? 0.0f : environment.Rotation;
			const float radians = glm::radians(-rotation);
			m_CameraData.EnvironmentParams = glm::vec4(1.0f, environment.Intensity * environment.LightingIntensity, std::cos(radians), std::sin(radians));
		}
		PrepareVolumetrics(perspective);
		{
			DE_PROFILE_SCOPE("Renderer3D::PrepareGlobalIllumination");
			PrepareGlobalIllumination();
		}
		m_Statistics.Fogged = m_CameraData.FogParams.w > 0.5f && perspective;
		if (m_Statistics.Fogged)
		{
			// Before ClearSceneLights drops the fog. A later unfogged scene of the same Begin leaves it,
			// so the fogged scene's distant pixels never take AO.
			PostProcessStack& post = Renderer::GetPostProcessStack();
			if (Internal::PostProcessAccess::HasHdrSceneTarget(post, Renderer::GetRenderTarget()))
			{
				Fog fog;
				fog.Mode = static_cast<FogMode>(static_cast<int>(m_CameraData.FogParams.w + 0.5f));
				fog.Start = m_CameraData.FogParams.x;
				fog.End = m_CameraData.FogParams.y;
				fog.Density = m_CameraData.FogParams.z;
				fog.MaxOpacity = m_CameraData.FogColor.a;
				post.SetAmbientOcclusionFog(fog);
			}
		}
		Renderer::Upload(m_SceneUniformBuffer, &m_CameraData, sizeof(CameraData));
		{
			DE_PROFILE_SCOPE("Renderer3D::PrepareSceneBounds");
			PrepareSceneBounds(GetCullView());
		}
		const bool shadows = PrepareShadows();
		Renderer::Upload(m_ShadowDataBuffer, &m_ShadowData, sizeof(ShadowData));
		ResolveShadowProbes();
		ClearSceneLights();
		PrepareShadowCulling();

		// Every draw's vertices go into the arena up front, so the shadow pass can draw them before
		// the lit pass does.
		{
			DE_PROFILE_SCOPE("Renderer3D::UploadBatches");
			m_ChunkDraws.clear();
			m_ShadowCasterRecords.clear();
			LayoutStaticSubmissions(shadows);
			CullSkinnedSubmissions(shadows);
			TransformStaticSubmissions();
			PrepareTranslucentPass(shadows);
			UploadScene();
		}

		UploadObjectRecords();
		UploadInstanceRecords();
		ResolveSkinnedBudget();
		UploadSkinPalette();
		UploadMaterialUniforms();
		if (shadows)
		{
			DrawShadowPass();
			DrawShadowProbes();
		}

		Texture* shadowAtlas = m_ShadowAtlas ? m_ShadowAtlas->GetDepthAttachment() : m_PlaceholderShadowAtlas;
		DispatchVolumetrics(shadowAtlas);
		UploadRaymarchResources();
		ResetLightScatter();
		const Framebuffer* skyTarget = Renderer::GetRenderTarget();
		const bool skyFirst = skyTarget && !skyTarget->GetParams().EnableDepth;
		if (drawSky && skyFirst)
			m_Statistics.Skybox = DrawSkybox(environment);
		{
			DE_PROFILE_SCOPE("Renderer3D::DrawBatches");
			for (const ChunkDraw& draw : m_ChunkDraws)
			{
				if (draw.Translucent || draw.Key.Shadows == ShadowCasting::ShadowsOnly)
					continue;

				// Bind the shared camera/light UBO at binding 0 for this material, then draw. A custom
				// material also drawn skinned would otherwise keep a skin buffer this renderer may free.
				const bool instanced = draw.Group != ~0u;
				Material* material = draw.Bound;
				if (!material)
					continue;
				Internal::MaterialAccess::SetSceneUniformBuffer(material, m_SceneUniformBuffer);
				Internal::MaterialAccess::SetSkinUniformBuffer(material, nullptr);
				Internal::MaterialAccess::SetSkinPaletteBuffer(material, nullptr);
				Internal::MaterialAccess::SetShadowResources(material, m_ShadowDataBuffer, shadowAtlas, m_ShadowSampler, m_ShadowLayer ? m_ShadowLayer->GetDepthAttachment() : m_PlaceholderShadowAtlas);
				Internal::MaterialAccess::SetEnvironmentResources(material, m_IblIrradiance, m_IblSpecular, Internal::GetBrdfLut(), Renderer::GetClampSampler());
				Internal::MaterialAccess::SetVolumetricResources(material, m_VolumetricIntegrated, Renderer::GetClampSampler());
				BindGlobalIllumination(material);
				Internal::MaterialAccess::SetObjectBuffer(material, m_ObjectBuffer);
				if (instanced)
				{
					const InstanceGroup& group = m_InstanceGroups[draw.Group];
					EnsureStaticBuffers(group.Mesh);
					Internal::MaterialAccess::SetInstanceBuffers(material, m_InstanceBuffer, m_InstanceDrawBuffer);
					SetInstanceDraw(material, group.FirstRecord, 1);
					Renderer::DrawIndexed(material, m_MeshLayout, group.Mesh->m_StaticVertexBuffer, group.Mesh->m_StaticIndexBuffer, group.Mesh->GetIndexCount(), group.Count);
					++m_Statistics.DrawCalls;
					++m_Statistics.InstancedDraws;
					if (IsPbrMaterial(*draw.Key.Material))
						++m_Statistics.PbrDraws;
					continue;
				}
				const VertexLayout& layout = IsLitShader(material->GetShader()) ? m_LitLayout : m_Layout;
				if (draw.VertexBuffer)
				{
					Renderer::DrawIndexed(material, layout, draw.VertexBuffer, draw.IndexBuffer, draw.IndexCount, 1, draw.FirstIndex);
					++m_Statistics.StaticDraws;
				}
				else
				{
					Renderer::DrawIndexed(material, layout, m_ArenaVertexBuffer, m_ArenaIndexBuffer, draw.IndexCount, 1, draw.FirstIndex);
				}
				++m_Statistics.DrawCalls;
				if (IsPbrMaterial(*material))
					++m_Statistics.PbrDraws;
			}
		}

		DrawSkinnedSubmissions();
		DrawGlobalIlluminationProbes();
		if (drawSky && !skyFirst)
			m_Statistics.Skybox = DrawSkybox(environment);
		DrawVolumeRaymarch(shadowAtlas);
		DrawTranslucentPass(shadowAtlas);
		m_StaticSubmissions.clear();
		m_StaticSubmissionData.clear();
		m_SkinnedSubmissions.clear();
		m_SkinnedInstances.clear();
		m_SkinnedJoints.clear();
		m_UnskinnedPalettes.clear();
		m_TranslucentSubmissions.clear();
		m_TranslucentVertices.clear();
		m_TranslucentIndices.clear();
		m_ObjectRecords.resize(1);
		m_SceneStaticBatches.clear();

		if (m_Particles)
			m_Particles->EndScene(m_CameraData.ViewProjection, m_VolumetricIntegrated, m_SceneVolumeParams, m_SceneVolumeGrid, m_Statistics);
		Renderer::EndGpuTimer();
	}

	uint32_t Renderer3D::AcquireDrawSlot(const BatchKey& key)
	{
		if (m_UsedDrawSlots == m_DrawSlots.size())
			m_DrawSlots.emplace_back();
		DrawSlot& slot = m_DrawSlots[m_UsedDrawSlots];
		slot.Key = key;
		slot.OpenChunk = ~0u;
		slot.Chunks.clear();
		slot.StaticDraws.clear();
		return m_UsedDrawSlots++;
	}

	void Renderer3D::PlaceInSlot(uint32_t slot, uint32_t vertexCount, uint32_t indexCount, uint32_t& chunk, uint32_t& chunkVertex, uint32_t& chunkIndex)
	{
		const Renderer3DCapabilities& caps = m_Params.Capabilities;
		DrawSlot& drawSlot = m_DrawSlots[slot];
		if (drawSlot.OpenChunk == ~0u || m_SceneChunks[drawSlot.OpenChunk].VertexCount + vertexCount > caps.MaxVertices ||
			m_SceneChunks[drawSlot.OpenChunk].IndexCount + indexCount > caps.MaxIndices)
		{
			drawSlot.OpenChunk = static_cast<uint32_t>(m_SceneChunks.size());
			drawSlot.Chunks.push_back(drawSlot.OpenChunk);
			m_SceneChunks.push_back({ slot });
		}

		SceneChunk& open = m_SceneChunks[drawSlot.OpenChunk];
		chunk = drawSlot.OpenChunk;
		chunkVertex = open.VertexCount;
		chunkIndex = open.IndexCount;
		open.VertexCount += vertexCount;
		open.IndexCount += indexCount;
	}

	void Renderer3D::SetCullingFrozen(bool frozen)
	{
		m_CullingFrozen = frozen;
		m_FrozenCullViews.clear();
	}

	Renderer3D::CullView Renderer3D::GetCullView()
	{
		CullView view{ m_CameraData.ViewProjection, m_CameraData.CameraPosition };
		if (m_CullingFrozen)
		{
			const size_t table = std::min<size_t>(m_SceneOfFrame, k_MaxScenesPerFrame - 1);
			if (m_FrozenCullViews.size() <= table)
				m_FrozenCullViews.resize(table + 1);
			if (!m_FrozenCullViews[table])
				m_FrozenCullViews[table] = view;
			view = *m_FrozenCullViews[table];
		}

		m_CullPlanes = Frustum::FromViewProjection(view.ViewProjection).GetPlanes();
		const Framebuffer* target = Renderer::GetRenderTarget();
		m_CullFarPlane = !target || target->GetParams().EnableDepth; // the swap chain always has one
		return view;
	}

	void Renderer3D::PrepareSceneBounds(const CullView& view)
	{
		const bool distances = m_CullingEnabled && view.CameraPosition.w > 0.5f;
		const glm::vec3 eye(view.CameraPosition);
		auto pastDistance = [distances, &eye](const AABB& bounds, float cullDistance)
		{
			if (!distances || !(cullDistance > 0.0f) || bounds.IsEmpty())
				return false;
			const glm::vec3 offset = glm::clamp(eye, bounds.Min, bounds.Max) - eye;
			return glm::dot(offset, offset) > cullDistance * cullDistance;
		};

		glm::vec3 low(std::numeric_limits<float>::max());
		glm::vec3 high(std::numeric_limits<float>::lowest());
		bool casters = false;

		// Only the shadow pass reads the casters' box.
		bool casting = m_ShadowLight >= 0;
		for (uint32_t slot = 0; slot < m_DrawnLocalLights && !casting; ++slot)
		{
			const LocalLightCandidate& light = m_LocalLights[m_VisibleLocalLights[slot]];
			casting = light.CastShadows && light.ShadowStrength > 0.0f;
		}

		// The rest pose's box bounds a skinned caster, padded by half its size for the animation.
		for (SkinnedSubmission& submission : m_SkinnedSubmissions)
		{
			submission.PastDistance = submission.Bounded && pastDistance(submission.CullBounds, submission.CullDistance);
			if (casting && submission.Shadows != ShadowCasting::Off && !submission.Bounds.IsEmpty())
			{
				low = glm::min(low, submission.Bounds.Min);
				high = glm::max(high, submission.Bounds.Max);
				casters = true;
			}
		}

		for (const std::shared_ptr<StaticBatch>& batch : m_SceneStaticBatches)
		{
			for (const Internal::StaticCell& cell : batch->m_Data->Cells)
			{
				for (const Internal::StaticCellRange& range : cell.Ranges)
				{
					if (!casting || range.Shadows == ShadowCasting::Off)
						continue;
					low = glm::min(low, range.CasterMin);
					high = glm::max(high, range.CasterMax);
					casters = true;
				}
			}
		}

		// A static caster's own vertices bound it, as if every one were transformed: the cascades fit
		// their depth to this box, so it must not change with what is culled. A mesh whose padded box
		// already lies inside needn't be transformed for it, and the farthest meshes go first so most do.
		auto foldVertices = [&low, &high, &casters](const Dingo::Mesh& mesh, const glm::mat4& transform)
		{
			const PointTransform place(transform);
			for (const MeshVertex& v : mesh.GetVertices())
			{
				const glm::vec3 position = place(v.Position);
				low = glm::min(low, position);
				high = glm::max(high, position);
			}
			casters = true;
		};

		const SidePlanes sides(m_CullPlanes);
		auto cameraSees = [this, &sides](const AABB& bounds, const Material* material)
		{
			if (!material->GetParams().FrustumCulled)
				return true;
			if (sides.BoxOutside(bounds))
				return false;
			return !(m_CullFarPlane && IsDepthPastFarRejected(*material) && BoxBehindPlane(m_CullPlanes[Frustum::Far], bounds));
		};

		std::array<int32_t, 6> extremes;
		extremes.fill(-1);
		for (uint32_t index = 0; index < m_StaticSubmissions.size(); ++index)
		{
			StaticSubmission& submission = m_StaticSubmissions[index];
			const StaticSubmissionData& data = m_StaticSubmissionData[index];
			if (!data.BoundsGiven)
			{
				submission.Bounded = IsAffine(data.Transform);
				submission.Bounds = submission.Bounded ? WorldBounds(*submission.Mesh, data.Transform) : AABB();
			}
			submission.PastDistance = submission.Bounded && pastDistance(submission.Bounds, data.CullDistance);
			submission.Seen = !m_CullingEnabled || !submission.Bounded || (!submission.PastDistance && cameraSees(submission.Bounds, data.Material));
			if (!casting || submission.Shadows == ShadowCasting::Off || submission.Mesh->GetVertices().empty())
				continue;

			if (!submission.Bounded)
			{
				foldVertices(*submission.Mesh, data.Transform);
				continue;
			}
			for (int axis = 0; axis < 3; ++axis)
			{
				int32_t& lowest = extremes[axis];
				int32_t& highest = extremes[axis + 3];
				if (lowest < 0 || submission.Bounds.Min[axis] < m_StaticSubmissions[lowest].Bounds.Min[axis])
					lowest = static_cast<int32_t>(index);
				if (highest < 0 || submission.Bounds.Max[axis] > m_StaticSubmissions[highest].Bounds.Max[axis])
					highest = static_cast<int32_t>(index);
			}
		}

		std::sort(extremes.begin(), extremes.end());
		for (size_t i = 0; i < extremes.size(); ++i)
		{
			if (extremes[i] >= 0 && (i == 0 || extremes[i] != extremes[i - 1]))
				foldVertices(*m_StaticSubmissions[extremes[i]].Mesh, m_StaticSubmissionData[extremes[i]].Transform);
		}
		for (uint32_t index = 0; index < m_StaticSubmissions.size(); ++index)
		{
			const StaticSubmission& submission = m_StaticSubmissions[index];
			if (!casting || submission.Shadows == ShadowCasting::Off || submission.Mesh->GetVertices().empty() || !submission.Bounded)
				continue;
			if (std::binary_search(extremes.begin(), extremes.end(), static_cast<int32_t>(index)))
				continue;
			if (!BoxInside(submission.Bounds, low, high))
				foldVertices(*submission.Mesh, m_StaticSubmissionData[index].Transform);
		}

		m_HasCasters = casters;
		if (casters)
		{
			m_CasterMin = low;
			m_CasterMax = high;
		}
	}

	void Renderer3D::PrepareShadowCulling()
	{
		m_ShadowCullViews.clear();
		m_ShadowCullLights.clear();
		for (uint32_t view = 0; view < m_ShadowViewCount; ++view)
			m_ShadowCullViews.push_back(Frustum::FromViewProjection(m_ShadowViews.Views[view].ViewProjection));
		if (m_ShadowViewCount == 0)
			return;

		const uint32_t cascades = static_cast<uint32_t>(std::max(m_ShadowData.ShadowCounts.x, 0));
		if (cascades > 0)
			m_ShadowCullLights.push_back({ glm::vec3(0.0f), 0.0f, m_ShadowViews.Views[0].Casters.x, 0, cascades });
		for (uint32_t slot = 0; slot < k_MaxLocalLights; ++slot)
		{
			const LocalShadowData& local = m_ShadowData.LocalShadows[slot];
			if (local.Record.x < 0.0f)
				continue;
			const uint32_t first = static_cast<uint32_t>(local.Record.x);
			const uint32_t count = static_cast<uint32_t>(local.Record.y);
			const glm::vec3 position(local.Position);
			// A view's far corners lie past the range (a spot's cone, a cube face's guard band).
			float reach = 0.0f;
			for (uint32_t view = first; view < first + count; ++view)
			{
				const glm::mat4 inverse = glm::inverse(m_ShadowViews.Views[view].ViewProjection);
				for (int corner = 0; corner < 4; ++corner)
				{
					const glm::vec4 world = inverse * glm::vec4(corner & 1 ? 1.0f : -1.0f, corner & 2 ? 1.0f : -1.0f, 1.0f, 1.0f);
					reach = std::max(reach, glm::length(glm::vec3(world) / world.w - position));
				}
			}
			m_ShadowCullLights.push_back({ position, reach * (1.0f + 1e-4f), m_ShadowViews.Views[first].Casters.x, first, count });
		}
	}

	bool Renderer3D::ReachesShadowView(const AABB& bounds, uint32_t shadowGroups) const
	{
		for (const ShadowCullLight& light : m_ShadowCullLights)
		{
			if ((light.CasterGroups & shadowGroups) == 0)
				continue;
			if (light.Reach > 0.0f && (glm::any(glm::greaterThan(bounds.Min, light.Position + light.Reach)) || glm::any(glm::lessThan(bounds.Max, light.Position - light.Reach))))
				continue;
			for (uint32_t view = light.FirstView; view < light.FirstView + light.ViewCount; ++view)
			{
				if (!BoxOutsideSides(m_ShadowCullViews[view].GetPlanes(), bounds))
					return true;
			}
		}
		return false;
	}

	bool Renderer3D::CameraSees(const AABB& bounds, const Material* material) const
	{
		if (!material->GetParams().FrustumCulled)
			return true;
		if (BoxOutsideSides(m_CullPlanes, bounds))
			return false;
		return !(m_CullFarPlane && IsDepthPastFarRejected(*material) && BoxBehindPlane(m_CullPlanes[Frustum::Far], bounds));
	}

	void Renderer3D::LayoutStaticSubmissions(bool shadows)
	{
		DE_CORE_ASSERT(m_StaticSubmissions.size() == m_StaticSubmissionData.size(), "Renderer3D: every static submission has exactly one data record.");
		m_SceneChunks.clear();
		m_UsedDrawSlots = 0;
		m_TranslucentMaterials.clear();

		// The lit batches take their slots first, in draw order.
		for (const BatchKey& key : m_DrawOrder)
		{
			MaterialBatch& batch = m_Batches[key];
			batch.Usable = false;
			batch.Slot = ~0u;
			Material* material = key.Material;
			if (IsLitShader(material->GetShader()))
			{
				// The binding set would name bindings the shader's layout lacks, which Vulkan does
				// not reject: drawing it is undefined behaviour, so the material is skipped.
				if (BindsPastItsSlots(*material))
				{
					if (!m_LitSlotsWarned)
					{
						WarnSlotsPast(*material);
						m_LitSlotsWarned = true;
					}
					continue;
				}
				PrepareLitMaterial(material);
			}
			else if (material->GetParams().Instancing && !CanInstance(material))
			{
				if (!m_InstanceMaterialWarned)
				{
					const std::string& name = material->GetParams().DebugName;
					DE_CORE_WARN("Renderer3D: material '{}' has Instancing set but its shader lacks the {} storage block or the {} uniform or push-constant block (Instancing.glsl), or puts one on a binding its textures or samplers use or past {}; its meshes are not drawn.",
						name.empty() ? "<unnamed>" : name.c_str(), Material::k_InstanceDataBlockName, Material::k_InstanceDrawBlockName, k_MaxSkinUniformBinding);
					m_InstanceMaterialWarned = true;
				}
				continue;
			}
			batch.Usable = true;
			if (key.Shadows != ShadowCasting::ShadowsOnly)
				batch.Slot = AcquireDrawSlot(key);
		}
		LayoutStaticBatches(shadows);

		// The shadow pass draws depth alone, in any order, so every caster the camera doesn't see
		// joins one batch per caster mask, whatever its material.
		std::vector<std::pair<uint32_t, uint32_t>>& shadowSlots = m_ShadowSlotScratch;
		shadowSlots.clear();
		auto shadowSlot = [this, &shadowSlots](uint32_t groups)
		{
			for (const auto& [slotGroups, slot] : shadowSlots)
			{
				if (slotGroups == groups)
					return slot;
			}
			const uint32_t slot = AcquireDrawSlot(BatchKey{ nullptr, ShadowCasting::ShadowsOnly, groups });
			shadowSlots.emplace_back(groups, slot);
			return slot;
		};

		const bool culling = m_CullingEnabled;
		uint64_t translucentVertices = 0;
		uint64_t translucentIndices = 0;
		for (uint32_t index = 0; index < m_StaticSubmissions.size(); ++index)
		{
			StaticSubmission& submission = m_StaticSubmissions[index];
			submission.Chunk = ~0u;
			submission.Slot = ~0u;
			submission.Group = ~0u;
			const uint32_t vertexCount = submission.Mesh->GetVertexCount();
			const uint32_t indexCount = submission.Mesh->GetIndexCount();
			if (vertexCount == 0 || indexCount == 0)
				continue;

			const bool casts = shadows && submission.Shadows != ShadowCasting::Off;
			const bool seen = submission.Seen;
			auto castIfReached = [&]()
			{
				if (!culling || !submission.Bounded || (!submission.PastDistance && ReachesShadowView(submission.Bounds, submission.ShadowGroups)))
				{
					submission.Slot = shadowSlot(submission.ShadowGroups);
					++m_Statistics.ShadowCasters;
				}
				else
				{
					++m_Statistics.CulledCasters;
				}
			};

			if (!submission.Batch)
			{
				const StaticSubmissionData& data = m_StaticSubmissionData[index];
				m_TranslucentSubmissions[data.Translucent].Culled = !seen;
				if (seen)
				{
					const uint64_t copies = casts && submission.Shadows == ShadowCasting::On ? 2 : 1;
					translucentVertices += copies * vertexCount;
					translucentIndices += copies * indexCount;
					if (IsTranslucentDrawable(data.Material))
						m_Statistics.ShadowCasters += static_cast<uint32_t>(copies - 1);
					continue;
				}
				++m_Statistics.CulledMeshes;
				if (casts && submission.Shadows == ShadowCasting::On && IsTranslucentDrawable(data.Material))
					castIfReached();
				continue;
			}

			const MaterialBatch& batch = *submission.Batch;
			if (!batch.Usable)
				continue;
			if (submission.Shadows == ShadowCasting::ShadowsOnly)
			{
				if (casts)
					castIfReached();
				continue;
			}
			if (seen)
			{
				submission.Slot = batch.Slot;
				m_Statistics.ShadowCasters += casts ? 1 : 0;
				continue;
			}
			++m_Statistics.CulledMeshes;
			if (casts)
				castIfReached();
		}

		// Placed in submission order, slot by slot, so a scene with nothing instanced is laid out exactly
		// as it would be without instancing.
		const bool grouped = GroupInstances(shadows);
		for (uint32_t index = 0; index < m_StaticSubmissions.size(); ++index)
		{
			StaticSubmission& submission = m_StaticSubmissions[index];
			if (submission.Slot == ~0u)
				continue;
			StaticSubmissionData& data = m_StaticSubmissionData[index];
			const bool casts = shadows && submission.Shadows != ShadowCasting::Off;
			if (grouped && submission.Group != ~0u)
			{
				InstanceGroup& group = m_InstanceGroups[submission.Group];
				if (group.Instanced)
				{
					data.Record = group.FirstRecord + group.Placed++;
					GrowBounds(group.Bounds, group.Bounded, submission.Bounds, submission.Bounded);
					++m_Statistics.InstancedMeshes;
					if (casts)
						RecordStaticShadowCaster(index, true);
					else if (submission.Shadows == ShadowCasting::Off && RecordsShadowReceivers() && IsShadowReceiverMaterial(submission.Batch->Material))
						RecordStaticShadowCaster(index, true, true);
					continue;
				}
				if (group.Dropped)
				{
					submission.Slot = ~0u;
					++m_Statistics.DroppedInstancedMeshes;
					continue;
				}
			}
			if (casts)
				RecordStaticShadowCaster(index, false);
			else if (submission.Shadows == ShadowCasting::Off && RecordsShadowReceivers() && IsShadowReceiverMaterial(submission.Batch->Material))
				RecordStaticShadowCaster(index, false, true);
			PlaceInSlot(submission.Slot, submission.Mesh->GetVertexCount(), submission.Mesh->GetIndexCount(), submission.Chunk, data.ChunkVertex, data.ChunkIndex);
			SceneChunk& placed = m_SceneChunks[submission.Chunk];
			GrowBounds(placed.Bounds, placed.Bounded, submission.Bounds, submission.Bounded);
		}

		uint32_t vertexTotal = 0;
		uint32_t indexTotal = 0;
		for (SceneChunk& chunk : m_SceneChunks)
		{
			chunk.FirstVertex = vertexTotal;
			chunk.FirstIndex = indexTotal;
			vertexTotal += chunk.VertexCount;
			indexTotal += chunk.IndexCount;
		}
		m_SceneVertexCount = vertexTotal;
		m_SceneIndexCount = indexTotal;

		const uint64_t vertexRoom = vertexTotal + translucentVertices;
		const uint64_t indexRoom = indexTotal + translucentIndices;
		ReserveArena(vertexRoom, indexRoom);
		if (m_SceneVertices.size() < vertexRoom)
			m_SceneVertices.resize(vertexRoom);
		if (m_SceneIndices.size() < indexRoom)
			m_SceneIndices.resize(indexRoom);

		for (uint32_t slot = 0; slot < m_UsedDrawSlots; ++slot)
		{
			const DrawSlot& drawSlot = m_DrawSlots[slot];
			m_ChunkDraws.insert(m_ChunkDraws.end(), drawSlot.StaticDraws.begin(), drawSlot.StaticDraws.end());
			for (const uint32_t chunk : drawSlot.Chunks)
			{
				ChunkDraw& draw = m_ChunkDraws.emplace_back(ChunkDraw{ drawSlot.Key, m_ArenaIndexBase + m_SceneChunks[chunk].FirstIndex, m_SceneChunks[chunk].IndexCount });
				draw.Bounds = m_SceneChunks[chunk].Bounds;
				draw.Bounded = m_SceneChunks[chunk].Bounded;
			}
			for (const uint32_t group : drawSlot.Groups)
			{
				ChunkDraw& draw = m_ChunkDraws.emplace_back(ChunkDraw{ drawSlot.Key, 0, 0, false, group });
				draw.Bounds = m_InstanceGroups[group].Bounds;
				draw.Bounded = m_InstanceGroups[group].Bounded;
			}
		}
		m_ChunkDraws.insert(m_ChunkDraws.end(), m_StaticShadowDraws.begin(), m_StaticShadowDraws.end());
	}

	bool Renderer3D::CanInstance(const Material* material) const
	{
		if (IsLitShader(material->GetShader()))
			return true;
		const Shader* shader = material->GetShader();
		if (!material->GetParams().Instancing || !shader)
			return false;

		// Vulkan numbers buffers, textures and samplers together, so a block on a bound texture's or
		// sampler's binding makes a binding set that silently draws nothing.
		auto free = [material](int32_t binding)
		{
			if (binding < 2)
				return false;
			const uint32_t slot = static_cast<uint32_t>(binding - 2) / 2;
			if ((binding - 2) % 2 == 1)
				return slot >= Material::k_MaxSamplerSlots || !material->GetSampler(slot);
			return slot >= Material::k_MaxTextureSlots || !material->GetTexture(slot);
		};
		if (!free(shader->FindStorageBufferBinding(Material::k_InstanceDataBlockName)))
			return false;
		// A stage still declaring the uniform form would bind a volatile buffer no draw writes.
		if (PushesInstanceDraw(shader))
			return shader->FindUniformBufferBinding(Material::k_InstanceDrawBlockName) < 0;
		const int32_t draw = shader->FindUniformBufferBinding(Material::k_InstanceDrawBlockName);
		return free(draw) && draw <= static_cast<int32_t>(k_MaxSkinUniformBinding);
	}

	bool Renderer3D::ForcesInstancing(const Material* material) const
	{
		return material->GetParams().Instancing && !IsLitShader(material->GetShader());
	}

	bool Renderer3D::GroupInstances(bool shadows)
	{
		m_InstanceGroups.clear();
		m_InstanceRecords.clear();
		for (uint32_t slot = 0; slot < m_UsedDrawSlots; ++slot)
		{
			m_DrawSlots[slot].Groups.clear();
			m_DrawSlots[slot].LastGroup = ~0u;
		}

		const Renderer3DCapabilities& caps = m_Params.Capabilities;
		bool forcing = false;
		for (uint32_t slot = 0; slot < m_UsedDrawSlots && !forcing; ++slot)
		{
			const Material* material = m_DrawSlots[slot].Key.Material;
			forcing = material && ForcesInstancing(material);
		}
		if (!caps.Instancing && !forcing)
			return false;

		DE_PROFILE_SCOPE("Renderer3D::GroupInstances");

		// Whether a mesh is instanced comes from its copies in the batch before culling, so the camera
		// never moves a copy between the GPU's transform and the CPU's, which round differently.
		const uint32_t threshold = std::max(caps.InstanceThreshold, 1u);
		m_InstanceCopyLookup.Clear();
		m_InstanceCopies.clear();
		const MaterialBatch* lastBatch = nullptr;
		uint64_t lastMesh = 0;
		uint32_t lastCopies = ~0u;
		for (StaticSubmission& submission : m_StaticSubmissions)
		{
			submission.Copies = ~0u;
			if (!submission.Batch || !submission.Batch->Usable || submission.Mesh->GetVertexCount() == 0 || submission.Mesh->GetIndexCount() == 0)
				continue;

			const uint64_t meshId = submission.Mesh->GetId();
			if (lastCopies == ~0u || lastBatch != submission.Batch || lastMesh != meshId)
			{
				const auto [index, inserted] = m_InstanceCopyLookup.TryEmplace(InstanceCopyKey{ submission.Batch, meshId }, static_cast<uint32_t>(m_InstanceCopies.size()));
				if (inserted)
				{
					// A batch casts one way, so its copies reach at most one lit slot and one shadow-only slot.
					InstanceCopies& added = m_InstanceCopies.emplace_back();
					added.Material = submission.Batch->Material;
					added.Mesh = submission.Mesh;
					const uint32_t lit = submission.Shadows != ShadowCasting::ShadowsOnly ? 1u : 0u;
					const uint32_t casts = shadows && submission.Shadows != ShadowCasting::Off ? 1u : 0u;
					added.LitWrites = lit + casts * lit;
					added.CasterWrites = casts;
				}
				lastBatch = submission.Batch;
				lastMesh = meshId;
				lastCopies = index;
			}
			++m_InstanceCopies[lastCopies].Count;
			submission.Copies = lastCopies;
		}
		for (InstanceCopies& copies : m_InstanceCopies)
		{
			const bool worth = caps.Instancing && (copies.Count >= threshold ||
				static_cast<uint64_t>(copies.Count) * copies.Mesh->GetVertexCount() > caps.MaxVertices);
			copies.Forced = ForcesInstancing(copies.Material);
			copies.Instanced = copies.Forced || (worth && CanInstance(copies.Material));
		}

		const uint64_t frame = Renderer::GetFrameIndex();
		if (frame != m_InstanceDrawFrame)
		{
			m_InstanceDrawFrame = frame;
			m_InstanceDrawsThisFrame = 0;
		}

		// The budget is booked before culling, in submission order, so culling never decides which meshes
		// fit. A forced material's lit draws have no CPU path, so they book first; its culled casters can
		// cast from the CPU, so they book with the rest.
		auto book = [&](uint32_t writes)
		{
			if (m_InstanceDrawsThisFrame + writes <= k_MaxInstancedDrawsPerFrame)
			{
				m_InstanceDrawsThisFrame += writes;
				return true;
			}
			DE_CORE_ASSERT(!caps.AssertOnOverflow,
				"Renderer3D: more instanced draws booked in a frame than k_MaxInstancedDrawsPerFrame and AssertOnOverflow is set.");
			if (!m_InstanceBudgetWarned)
			{
				DE_CORE_WARN("Renderer3D: more than {} instanced draws booked in one frame, culled copies included; the rest are batched on the CPU, and meshes of a material with Instancing are skipped.",
					k_MaxInstancedDrawsPerFrame);
				m_InstanceBudgetWarned = true;
			}
			return false;
		};
		for (InstanceCopies& copies : m_InstanceCopies)
		{
			if (copies.Instanced && copies.Forced && copies.LitWrites > 0 && !book(copies.LitWrites))
			{
				copies.Instanced = false;
				copies.Dropped = true;
			}
		}
		for (InstanceCopies& copies : m_InstanceCopies)
		{
			if (!copies.Instanced)
				continue;
			if (copies.Forced)
				copies.CastersInstanced = book(copies.CasterWrites);
			else
				copies.Instanced = copies.CastersInstanced = book(copies.LitWrites + copies.CasterWrites);
		}

		m_InstanceGroupLookup.Clear();
		for (StaticSubmission& submission : m_StaticSubmissions)
		{
			if (submission.Slot == ~0u || submission.Copies == ~0u)
				continue;

			const InstanceCopies& copies = m_InstanceCopies[submission.Copies];
			DrawSlot& slot = m_DrawSlots[submission.Slot];
			const bool litSlot = slot.Key.Material != nullptr;
			const bool dropped = litSlot && copies.Dropped;
			if (!dropped && !(litSlot ? copies.Instanced : copies.CastersInstanced))
				continue;

			const uint64_t meshId = submission.Mesh->GetId();
			uint32_t group = slot.LastGroup;
			if (group == ~0u || m_InstanceGroups[group].MeshId != meshId)
			{
				const auto [index, inserted] = m_InstanceGroupLookup.TryEmplace(InstanceGroupKey{ meshId, submission.Slot }, static_cast<uint32_t>(m_InstanceGroups.size()));
				if (inserted)
				{
					InstanceGroup& added = m_InstanceGroups.emplace_back();
					added.Slot = submission.Slot;
					added.Mesh = submission.Mesh;
					added.MeshId = meshId;
					added.Instanced = !dropped;
					added.Dropped = dropped;
				}
				group = index;
				slot.LastGroup = group;
			}
			++m_InstanceGroups[group].Count;
			submission.Group = group;
		}

		uint32_t records = 0;
		for (uint32_t index = 0; index < m_InstanceGroups.size(); ++index)
		{
			InstanceGroup& group = m_InstanceGroups[index];
			if (!group.Instanced)
				continue;
			group.FirstRecord = records;
			records += group.Count;
			m_DrawSlots[group.Slot].Groups.push_back(index);
		}

		m_InstanceRecords.resize(records);
		if (records > 0)
			EnsureInstancingResources();
		return true;
	}

	void Renderer3D::CullSkinnedSubmissions(bool shadows)
	{
		m_SkinnedInstanceLive.assign(m_SkinnedInstances.size(), 0);
		const bool culling = m_CullingEnabled;
		for (SkinnedSubmission& submission : m_SkinnedSubmissions)
		{
			submission.CameraCulled = false;
			submission.ShadowDrawn = false;
			if (submission.Shadows != ShadowCasting::ShadowsOnly)
			{
				const Material* requested = submission.Material ? submission.Material : m_Material;
				submission.CameraCulled = culling && submission.Bounded && (submission.PastDistance || !CameraSees(submission.CullBounds, requested));
				m_Statistics.CulledSkinned += submission.CameraCulled ? 1 : 0;
			}
			if (shadows && submission.Shadows != ShadowCasting::Off)
			{
				submission.ShadowDrawn = !culling || !submission.Bounded || (!submission.PastDistance && ReachesShadowView(submission.CullBounds, submission.ShadowGroups));
				m_Statistics.CulledCasters += submission.ShadowDrawn ? 0 : 1;
			}
			if (submission.ShadowDrawn || (submission.Shadows != ShadowCasting::ShadowsOnly && !submission.CameraCulled))
				m_SkinnedInstanceLive[submission.Instance] = 1;
		}

		// Before the budget: an instance it drops is still in view, so its animator keeps posing.
		const uint64_t frame = Renderer::GetFrameIndex();
		m_SkinnedVisibility->BeginScene(frame);
		for (size_t i = 0; i < m_SkinnedInstances.size(); ++i)
		{
			if (m_SkinnedInstanceLive[i])
				m_SkinnedVisibility->Record(frame, m_SkinnedInstances[i].Source);
		}
		for (const glm::mat4* palette : m_UnskinnedPalettes)
			m_SkinnedVisibility->Record(frame, palette);

		for (TranslucentSubmission& submission : m_TranslucentSubmissions)
		{
			if (submission.Skinned >= 0)
				submission.Culled = m_SkinnedSubmissions[submission.Skinned].CameraCulled;
		}
	}

	void Renderer3D::TransformStaticSubmissions()
	{
		DE_PROFILE_SCOPE("Renderer3D::TransformStaticSubmissions");
		auto writeVertices = [this](const StaticSubmission& submission, const StaticSubmissionData& data, Vertex* out)
		{
			TransformVertices(*submission.Mesh, data.Transform, data.Color, DynamicObjectIndex(data.Object), out);
		};

		uint32_t vertices = 0;
		uint32_t indices = 0;
		for (uint32_t s = 0; s < m_StaticSubmissions.size(); ++s)
		{
			const StaticSubmission& submission = m_StaticSubmissions[s];
			const bool instanced = submission.Group != ~0u && m_InstanceGroups[submission.Group].Instanced;
			if (!instanced && submission.Chunk == ~0u)
				continue;

			const StaticSubmissionData& data = m_StaticSubmissionData[s];
			if (instanced)
			{
				const glm::mat4& transform = data.Transform;
				const glm::mat3 normalMatrix = glm::inverseTranspose(glm::mat3(transform));
				InstanceRecord& record = m_InstanceRecords[data.Record];
				for (int i = 0; i < 3; ++i)
				{
					record.ModelRows[i] = glm::row(transform, i);
					record.NormalColumns[i] = glm::vec4(normalMatrix[i], 0.0f);
				}
				record.Color = data.Color;
				record.Misc = glm::uvec4(DynamicObjectIndex(data.Object), 0u, 0u, 0u);
				continue;
			}

			const SceneChunk& chunk = m_SceneChunks[submission.Chunk];
			const uint32_t firstVertex = chunk.FirstVertex + data.ChunkVertex;
			writeVertices(submission, data, m_SceneVertices.data() + firstVertex);

			const uint32_t base = m_ArenaVertexBase + firstVertex;
			uint32_t* out = m_SceneIndices.data() + chunk.FirstIndex + data.ChunkIndex;
			for (const uint32_t index : submission.Mesh->GetIndices())
				*out++ = index + base;
			vertices += submission.Mesh->GetVertexCount();
			indices += submission.Mesh->GetIndexCount();
		}

		// A translucent mesh is kept on its own, indexed from its first vertex, until the pass sorts it.
		m_TranslucentVertices.clear();
		m_TranslucentIndices.clear();
		size_t translucentVertexTotal = 0;
		size_t translucentIndexTotal = 0;
		for (const TranslucentSubmission& translucent : m_TranslucentSubmissions)
		{
			if (translucent.Static < 0 || translucent.Culled)
				continue;
			translucentVertexTotal += m_StaticSubmissions[translucent.Static].Mesh->GetVertexCount();
			translucentIndexTotal += m_StaticSubmissions[translucent.Static].Mesh->GetIndexCount();
		}
		m_TranslucentVertices.reserve(translucentVertexTotal);
		m_TranslucentIndices.reserve(translucentIndexTotal);
		for (TranslucentSubmission& translucent : m_TranslucentSubmissions)
		{
			if (translucent.Static < 0 || translucent.Culled)
				continue;

			const StaticSubmission& submission = m_StaticSubmissions[translucent.Static];
			const StaticSubmissionData& data = m_StaticSubmissionData[translucent.Static];
			translucent.VertexCount = submission.Mesh->GetVertexCount();
			translucent.IndexCount = submission.Mesh->GetIndexCount();
			translucent.FirstVertex = static_cast<uint32_t>(m_TranslucentVertices.size());
			translucent.FirstIndex = static_cast<uint32_t>(m_TranslucentIndices.size());
			m_TranslucentVertices.resize(m_TranslucentVertices.size() + translucent.VertexCount);
			writeVertices(submission, data, m_TranslucentVertices.data() + translucent.FirstVertex);
			m_TranslucentIndices.insert(m_TranslucentIndices.end(), submission.Mesh->GetIndices().begin(), submission.Mesh->GetIndices().end());

			glm::vec3 center = glm::vec3(data.Transform[3]);
			if (translucent.VertexCount > 0)
			{
				glm::vec3 sum(0.0f);
				for (uint32_t i = 0; i < translucent.VertexCount; ++i)
					sum += m_TranslucentVertices[translucent.FirstVertex + i].Position;
				center = sum / static_cast<float>(translucent.VertexCount);
			}
			translucent.SortKey = TranslucentSortKey(center);
			vertices += translucent.VertexCount;
			indices += translucent.IndexCount;
		}

		m_Statistics.VertexCount = vertices;
		m_Statistics.IndexCount = indices;
	}

	void Renderer3D::ReserveArena(uint64_t vertices, uint64_t indices)
	{
		const uint64_t frame = Renderer::GetFrameIndex();
		if (frame != m_ArenaFrame)
		{
			m_ArenaFrame = frame;
			m_ArenaVertexUsed = 0;
			m_ArenaIndexUsed = 0;
			std::erase_if(m_RetiredArenaBuffers, [frame](std::pair<GraphicsBuffer*, uint64_t>& retired)
			{
				if (retired.second + k_ArenaRetireFrames >= frame)
					return false;
				DestroyAndDelete(retired.first);
				return true;
			});
		}

		// A full arena is replaced mid-frame, so the scenes before keep drawing from the old one; the
		// new one has room for the whole frame, so the next frame fits.
		constexpr uint64_t k_MinimumArena = 65536;
		auto reserve = [this, frame](GraphicsBuffer*& buffer, uint64_t& capacity, uint64_t& used, uint64_t needed, bool indexBuffer)
		{
			if (used + needed <= capacity)
				return;
			if (buffer)
				m_RetiredArenaBuffers.emplace_back(buffer, frame);
			capacity = std::max({ capacity * 2, used + needed, k_MinimumArena });
			// BufferUpload::Deferred: the writes go into the frame's command list (as Renderer2D's batches
			// do) instead of each spinning up a throwaway command list and its own queue submit.
			buffer = indexBuffer
				? GraphicsBuffer::CreateIndexBuffer(sizeof(uint32_t) * capacity, IndexFormat::Uint32, nullptr, BufferUpload::Deferred, "Renderer3D_ArenaIB")
				: GraphicsBuffer::CreateVertexBuffer(sizeof(Vertex) * capacity, nullptr, BufferUpload::Deferred, "Renderer3D_ArenaVB");
			used = 0;
		};
		reserve(m_ArenaVertexBuffer, m_ArenaVertexCapacity, m_ArenaVertexUsed, vertices, false);
		reserve(m_ArenaIndexBuffer, m_ArenaIndexCapacity, m_ArenaIndexUsed, indices, true);
		m_ArenaVertexBase = static_cast<uint32_t>(m_ArenaVertexUsed);
		m_ArenaIndexBase = static_cast<uint32_t>(m_ArenaIndexUsed);
	}

	uint32_t Renderer3D::AppendToScene(const MeshChunk& chunk)
	{
		DE_CORE_ASSERT(m_SceneVertexCount + chunk.Vertices.size() <= m_SceneVertices.size() && m_SceneIndexCount + chunk.Indices.size() <= m_SceneIndices.size(),
			"Renderer3D: the translucent pass packed more than the scene reserved.");
		const uint32_t firstVertex = m_SceneVertexCount;
		const uint32_t firstIndex = m_SceneIndexCount;
		std::copy(chunk.Vertices.begin(), chunk.Vertices.end(), m_SceneVertices.begin() + firstVertex);
		const uint32_t base = m_ArenaVertexBase + firstVertex;
		uint32_t* out = m_SceneIndices.data() + firstIndex;
		for (const uint32_t index : chunk.Indices)
			*out++ = index + base;
		m_SceneVertexCount += static_cast<uint32_t>(chunk.Vertices.size());
		m_SceneIndexCount += static_cast<uint32_t>(chunk.Indices.size());
		return m_ArenaIndexBase + firstIndex;
	}

	uint32_t Renderer3D::DynamicObjectIndex(uint32_t object) const
	{
		return object == 0 ? 0 : object + static_cast<uint32_t>(m_StaticShared->Records.size()) - 1;
	}

	void Renderer3D::UploadObjectRecords()
	{
		static_assert(sizeof(Internal::StaticObjectRecord) == sizeof(ObjectRecord), "the static records share the object buffer");
		const uint64_t staticCount = m_StaticShared->Records.size();
		const uint64_t dynamicCount = m_ObjectRecords.size() - 1;
		if (staticCount <= 1 && dynamicCount == 0)
			return;

		// Replaced mid-frame like the arena, so the scenes before keep the records they drew with.
		const uint64_t total = staticCount + dynamicCount;
		if (total > m_ObjectCapacity)
		{
			m_RetiredArenaBuffers.emplace_back(m_ObjectBuffer, Renderer::GetFrameIndex());
			m_ObjectCapacity = std::max<uint64_t>(m_ObjectCapacity * 2, total);
			m_ObjectBuffer = GraphicsBuffer::CreateStorageBuffer(m_ObjectCapacity * sizeof(ObjectRecord), "Renderer3D_ObjectData");
			m_StaticRecordsUploaded = ~0ull;
		}
		if (staticCount > 1 && m_StaticRecordsUploaded != m_StaticShared->Revision)
		{
			Renderer::Upload(m_ObjectBuffer, m_StaticShared->Records.data() + 1, (staticCount - 1) * sizeof(ObjectRecord), sizeof(ObjectRecord));
			m_StaticRecordsUploaded = m_StaticShared->Revision;
		}
		if (dynamicCount > 0)
			Renderer::Upload(m_ObjectBuffer, m_ObjectRecords.data() + 1, dynamicCount * sizeof(ObjectRecord), staticCount * sizeof(ObjectRecord));
	}

	void Renderer3D::UploadInstanceRecords()
	{
		if (m_InstanceRecords.empty())
			return;

		// Replaced mid-frame like the arena, so the scenes before keep the records they drew with.
		if (m_InstanceRecords.size() > m_InstanceCapacity)
		{
			if (m_InstanceBuffer)
				m_RetiredArenaBuffers.emplace_back(m_InstanceBuffer, Renderer::GetFrameIndex());
			m_InstanceCapacity = std::max<uint64_t>({ m_InstanceCapacity * 2, m_InstanceRecords.size(), 1024 });
			m_InstanceBuffer = GraphicsBuffer::CreateStorageBuffer(m_InstanceCapacity * sizeof(InstanceRecord), "Renderer3D_InstanceData");
		}
		Renderer::Upload(m_InstanceBuffer, m_InstanceRecords.data(), m_InstanceRecords.size() * sizeof(InstanceRecord));
	}

	void Renderer3D::SetInstanceDraw(Material* material, uint32_t firstRecord, uint32_t views, uint32_t viewListBase)
	{
		const glm::uvec4 draw(firstRecord, views, viewListBase, 0u);
		if (PushesInstanceDraw(material->GetShader()))
			Internal::MaterialAccess::SetDrawConstants(material, draw);
		else
			Renderer::Upload(m_InstanceDrawBuffer, &draw, sizeof(draw));
	}

	void Renderer3D::EnsureInstancingResources()
	{
		if (m_InstanceDrawBuffer)
			return;

		m_InstanceDrawBuffer = GraphicsBuffer::Create(GraphicsBufferParams()
			.SetDebugName("Renderer3D_InstanceDraw")
			.SetByteSize(sizeof(glm::uvec4))
			.SetType(BufferType::UniformBuffer)
			.SetIsVolatile(true)
			.SetUpload(BufferUpload::Deferred)
			.SetMaxWritesPerFrame(k_MaxInstancedDrawsPerFrame));
	}

	void Renderer3D::EnsureStaticBuffers(const Mesh* mesh)
	{
		if (mesh->m_StaticVertexBuffer)
			return;

		const std::vector<MeshVertex>& vertices = mesh->GetVertices();
		const std::vector<uint32_t>& indices = mesh->GetIndices();
		mesh->m_StaticVertexBuffer = GraphicsBuffer::CreateVertexBuffer(vertices.size() * sizeof(MeshVertex), nullptr, BufferUpload::Deferred, "Renderer3D_MeshVB");
		mesh->m_StaticIndexBuffer = GraphicsBuffer::CreateIndexBuffer(indices.size() * sizeof(uint32_t), IndexFormat::Uint32, nullptr, BufferUpload::Deferred, "Renderer3D_MeshIB");
		Renderer::Upload(mesh->m_StaticVertexBuffer, vertices.data(), vertices.size() * sizeof(MeshVertex));
		Renderer::Upload(mesh->m_StaticIndexBuffer, indices.data(), indices.size() * sizeof(uint32_t));
	}

	Material* Renderer3D::ResolveInstancedMaterial(Material* material)
	{
		if (!IsLitShader(material->GetShader()))
			return material;

		if (IsPbrMaterial(*material))
		{
			if (Shader* pbr = Internal::GetPbrShader(Internal::PbrShaderVariant::Instanced))
				return GetTwin(m_InstancedTwins, material, pbr, "_Instanced");
		}

		if (!m_InstancedShader)
		{
			m_InstancedShader = CreateLitShader(k_InstancedLitShaderName, "DE_INSTANCED");
			Internal::WatchUnmanagedShader(m_InstancedShader);
		}
		return GetTwin(m_InstancedTwins, material, m_InstancedShader, "_Instanced");
	}

	void Renderer3D::UploadScene()
	{
		if (m_SceneVertexCount > 0)
			Renderer::Upload(m_ArenaVertexBuffer, m_SceneVertices.data(), sizeof(Vertex) * m_SceneVertexCount, sizeof(Vertex) * static_cast<uint64_t>(m_ArenaVertexBase));
		if (m_SceneIndexCount > 0)
			Renderer::Upload(m_ArenaIndexBuffer, m_SceneIndices.data(), sizeof(uint32_t) * m_SceneIndexCount, sizeof(uint32_t) * static_cast<uint64_t>(m_ArenaIndexBase));
		m_ArenaVertexUsed = m_ArenaVertexBase + m_SceneVertexCount;
		m_ArenaIndexUsed = m_ArenaIndexBase + m_SceneIndexCount;
	}

	float Renderer3D::TranslucentSortKey(const glm::vec3& point) const
	{
		const glm::vec4& camera = m_CameraData.CameraPosition;
		const glm::vec3 offset = point - glm::vec3(camera);
		const float key = camera.w > 0.5f ? glm::dot(offset, offset) : -glm::dot(point, glm::vec3(camera));
		return std::isfinite(key) ? key : 0.0f;
	}

	bool Renderer3D::IsTranslucentDrawable(Material* material)
	{
		const bool lit = IsLitShader(material->GetShader());
		if (!lit && !material->GetParams().Instancing)
			return true;
		for (const auto& [checked, usable] : m_TranslucentMaterials)
		{
			if (checked == material)
				return usable;
		}

		// The translucent pass sorts and batches its meshes on the CPU, which a shader that places
		// instances itself can't draw.
		if (!lit)
		{
			if (!m_InstanceTranslucentWarned)
			{
				const std::string& name = material->GetParams().DebugName;
				DE_CORE_WARN("Renderer3D: material '{}' is translucent and has Instancing set; the translucent pass draws no instances, so its meshes are not drawn.",
					name.empty() ? "<unnamed>" : name.c_str());
				m_InstanceTranslucentWarned = true;
			}
			m_TranslucentMaterials.emplace_back(material, false);
			return false;
		}

		const bool usable = !BindsPastItsSlots(*material);
		if (usable)
			PrepareLitMaterial(material);
		else if (!m_LitSlotsWarned)
		{
			WarnSlotsPast(*material);
			m_LitSlotsWarned = true;
		}
		m_TranslucentMaterials.emplace_back(material, usable);
		return usable;
	}

	void Renderer3D::PrepareTranslucentPass(bool shadows)
	{
		m_TranslucentDraws.clear();
		// A stable sort of what is left orders it as sorting everything and then dropping the culled would.
		std::erase_if(m_TranslucentSubmissions, [](const TranslucentSubmission& submission) { return submission.Culled; });
		if (m_TranslucentSubmissions.empty())
			return;

		DE_PROFILE_SCOPE("Renderer3D::PrepareTranslucentPass");
		std::stable_sort(m_TranslucentSubmissions.begin(), m_TranslucentSubmissions.end(),
			[](const TranslucentSubmission& a, const TranslucentSubmission& b) { return a.SortKey > b.SortKey; });

		auto drawable = [this](Material* material) { return IsTranslucentDrawable(material); };

		const Renderer3DCapabilities& caps = m_Params.Capabilities;
		uint32_t chunksInUse = 0;
		auto startChunk = [this, &chunksInUse]()
		{
			if (chunksInUse == m_TranslucentChunks.size())
				m_TranslucentChunks.emplace_back();
			MeshChunk& chunk = m_TranslucentChunks[chunksInUse++];
			chunk.Vertices.clear();
			chunk.Indices.clear();
		};
		// Returns the chunk the mesh landed in and where its indices start there. With backFacesFirst its
		// triangles facing away from the camera go first, so a mesh that draws both sides never blends
		// its far side over its near side. The vertex normals decide, since a mirrored transform turns
		// the winding inside out but leaves them pointing outwards.
		const glm::vec4& camera = m_CameraData.CameraPosition;
		auto facesAway = [&camera](const Vertex& a, const Vertex& b, const Vertex& c)
		{
			const glm::vec3 center = (a.Position + b.Position + c.Position) / 3.0f;
			const glm::vec3 toCamera = camera.w > 0.5f ? glm::vec3(camera) - center : glm::vec3(camera);
			return glm::dot(a.Normal + b.Normal + c.Normal, toCamera) < 0.0f;
		};
		auto append = [&](const TranslucentSubmission& submission, uint32_t& firstIndex, bool backFacesFirst)
		{
			MeshChunk* chunk = &m_TranslucentChunks[chunksInUse - 1];
			if (chunk->Vertices.size() + submission.VertexCount > caps.MaxVertices || chunk->Indices.size() + submission.IndexCount > caps.MaxIndices)
			{
				startChunk();
				chunk = &m_TranslucentChunks[chunksInUse - 1];
			}

			const uint32_t vertexOffset = static_cast<uint32_t>(chunk->Vertices.size());
			firstIndex = static_cast<uint32_t>(chunk->Indices.size());
			const auto vertices = m_TranslucentVertices.begin() + submission.FirstVertex;
			chunk->Vertices.insert(chunk->Vertices.end(), vertices, vertices + submission.VertexCount);
			const uint32_t* indices = m_TranslucentIndices.data() + submission.FirstIndex;
			if (!backFacesFirst)
			{
				for (uint32_t i = 0; i < submission.IndexCount; ++i)
					chunk->Indices.push_back(indices[i] + vertexOffset);
				return chunksInUse - 1;
			}

			const Vertex* meshVertices = m_TranslucentVertices.data() + submission.FirstVertex;
			const uint32_t triangleIndices = submission.IndexCount - submission.IndexCount % 3;
			m_TranslucentNearIndices.clear();
			for (uint32_t i = 0; i < triangleIndices; i += 3)
			{
				const uint32_t a = indices[i], b = indices[i + 1], c = indices[i + 2];
				const bool inRange = a < submission.VertexCount && b < submission.VertexCount && c < submission.VertexCount;
				std::vector<uint32_t>& destination = inRange && facesAway(meshVertices[a], meshVertices[b], meshVertices[c]) ? chunk->Indices : m_TranslucentNearIndices;
				destination.push_back(a + vertexOffset);
				destination.push_back(b + vertexOffset);
				destination.push_back(c + vertexOffset);
			}
			chunk->Indices.insert(chunk->Indices.end(), m_TranslucentNearIndices.begin(), m_TranslucentNearIndices.end());
			for (uint32_t i = triangleIndices; i < submission.IndexCount; ++i)
				chunk->Indices.push_back(indices[i] + vertexOffset);
			return chunksInUse - 1;
		};

		// Depth-only, so the casters need no order: chunks apart from the lit ones, one run of chunks
		// per caster mask, since each mask draws with its own shadow material.
		std::vector<TranslucentCasterRun>& casterRuns = m_TranslucentCasterRuns;
		casterRuns.clear();
		if (shadows)
		{
			std::vector<uint32_t>& groups = m_TranslucentCasterGroups;
			groups.clear();
			for (const TranslucentSubmission& submission : m_TranslucentSubmissions)
			{
				if (submission.Skinned < 0 && submission.Shadows == ShadowCasting::On && submission.IndexCount > 0 &&
					std::find(groups.begin(), groups.end(), submission.ShadowGroups) == groups.end())
					groups.push_back(submission.ShadowGroups);
			}
			for (const uint32_t group : groups)
			{
				TranslucentCasterRun run;
				run.ShadowGroups = group;
				for (const TranslucentSubmission& submission : m_TranslucentSubmissions)
				{
					if (submission.Skinned >= 0 || submission.Shadows != ShadowCasting::On || submission.ShadowGroups != group ||
						submission.IndexCount == 0 || !drawable(submission.Material))
						continue;
					if (run.ChunkEnd == 0)
					{
						startChunk();
						run.FirstChunk = chunksInUse - 1;
					}
					uint32_t firstIndex = 0;
					append(submission, firstIndex, false);
					if (submission.Static >= 0)
					{
						RecordStaticShadowCaster(static_cast<uint32_t>(submission.Static), false);
						const StaticSubmission& caster = m_StaticSubmissions[static_cast<uint32_t>(submission.Static)];
						GrowBounds(run.Bounds, run.Bounded, caster.Bounds, caster.Bounded);
					}
					else
					{
						run.Bounded = false;
					}
					run.ChunkEnd = chunksInUse;
				}
				if (run.ChunkEnd > 0)
					casterRuns.push_back(run);
			}
		}

		bool litChunkStarted = false;
		for (uint32_t index = 0; index < m_TranslucentSubmissions.size(); ++index)
		{
			const TranslucentSubmission& submission = m_TranslucentSubmissions[index];
			if (submission.Skinned >= 0)
			{
				m_TranslucentDraws.push_back({ submission.Material, submission.Skinned, 0, 0, 0, 1 });
				continue;
			}
			if (submission.IndexCount == 0 || !drawable(submission.Material))
				continue;

			if (!litChunkStarted)
			{
				startChunk();
				litChunkStarted = true;
			}
			uint32_t firstIndex = 0;
			const uint32_t chunk = append(submission, firstIndex, submission.Material->GetParams().CullMode == CullMode::None);
			if (!m_TranslucentDraws.empty())
			{
				TranslucentDraw& last = m_TranslucentDraws.back();
				if (last.Skinned < 0 && last.Material == submission.Material && last.Chunk == chunk && last.FirstIndex + last.IndexCount == firstIndex)
				{
					last.IndexCount += submission.IndexCount;
					++last.Meshes;
					continue;
				}
			}
			m_TranslucentDraws.push_back({ submission.Material, -1, chunk, firstIndex, submission.IndexCount, 1 });
		}

		std::vector<uint32_t>& chunkStarts = m_TranslucentChunkStarts;
		chunkStarts.assign(chunksInUse, 0);
		for (uint32_t chunk = 0; chunk < chunksInUse; ++chunk)
		{
			if (!m_TranslucentChunks[chunk].Indices.empty())
				chunkStarts[chunk] = AppendToScene(m_TranslucentChunks[chunk]);
		}
		for (const TranslucentCasterRun& run : casterRuns)
		{
			for (uint32_t chunk = run.FirstChunk; chunk < run.ChunkEnd; ++chunk)
			{
				const MeshChunk& casters = m_TranslucentChunks[chunk];
				if (!casters.Indices.empty())
				{
					ChunkDraw& draw = m_ChunkDraws.emplace_back(ChunkDraw{ BatchKey{ nullptr, ShadowCasting::On, run.ShadowGroups }, chunkStarts[chunk], static_cast<uint32_t>(casters.Indices.size()), true });
					draw.Bounds = run.Bounds;
					draw.Bounded = run.Bounded;
				}
			}
		}
		for (TranslucentDraw& draw : m_TranslucentDraws)
		{
			if (draw.Skinned < 0)
				draw.FirstIndex += chunkStarts[draw.Chunk];
		}
	}

	void Renderer3D::DrawTranslucentPass(Texture* shadowAtlas)
	{
		if (m_TranslucentDraws.empty())
			return;

		DE_PROFILE_SCOPE("Renderer3D::DrawTranslucentPass");
		// AO from the opaque depth behind them would darken them, as it would particles.
		PostProcessStack& post = Renderer::GetPostProcessStack();
		if (Internal::PostProcessAccess::HasHdrSceneTarget(post, Renderer::GetRenderTarget()))
			post.ApplyAmbientOcclusion();

		SkinUploads uploads;
		for (const TranslucentDraw& draw : m_TranslucentDraws)
		{
			if (draw.Skinned >= 0)
			{
				if (const uint32_t draws = DrawSkinnedSubmission(m_SkinnedSubmissions[draw.Skinned], uploads, shadowAtlas, true))
				{
					++m_Statistics.TranslucentMeshes;
					m_Statistics.TranslucentDraws += draws;
				}
				continue;
			}

			Material* material = draw.Material;
			Internal::MaterialAccess::SetSceneUniformBuffer(material, m_SceneUniformBuffer);
			Internal::MaterialAccess::SetSkinUniformBuffer(material, nullptr);
			Internal::MaterialAccess::SetSkinPaletteBuffer(material, nullptr);
			Internal::MaterialAccess::SetShadowResources(material, m_ShadowDataBuffer, shadowAtlas, m_ShadowSampler, m_ShadowLayer ? m_ShadowLayer->GetDepthAttachment() : m_PlaceholderShadowAtlas);
			Internal::MaterialAccess::SetEnvironmentResources(material, m_IblIrradiance, m_IblSpecular, Internal::GetBrdfLut(), Renderer::GetClampSampler());
			Internal::MaterialAccess::SetVolumetricResources(material, m_VolumetricIntegrated, Renderer::GetClampSampler());
			BindGlobalIllumination(material);
			Internal::MaterialAccess::SetObjectBuffer(material, m_ObjectBuffer);
			const VertexLayout& layout = IsLitShader(material->GetShader()) ? m_LitLayout : m_Layout;
			Renderer::DrawIndexed(material, layout, m_ArenaVertexBuffer, m_ArenaIndexBuffer, draw.IndexCount, 1, draw.FirstIndex);
			++m_Statistics.DrawCalls;
			++m_Statistics.TranslucentDraws;
			m_Statistics.TranslucentMeshes += draw.Meshes;
			if (IsPbrMaterial(*material))
				++m_Statistics.PbrDraws;
		}
		m_TranslucentDraws.clear();
	}

	std::shared_ptr<ParticleEmitter> Renderer3D::CreateParticleEmitter(const ParticleEffect* effect)
	{
		DE_CORE_ASSERT(m_Particles, "Renderer3D::CreateParticleEmitter after Shutdown.");
		return m_Particles->CreateEmitter(effect);
	}

	bool Renderer3D::OwnsParticleEmitter(const ParticleEmitter& emitter) const
	{
		return m_Particles && m_Particles->Owns(emitter);
	}

	void Renderer3D::SubmitParticles(ParticleEmitter& emitter, const glm::mat4& transform, float deltaTime)
	{
		if (!m_SceneActive || m_SceneSkipped || !m_Particles)
			return;
		m_Particles->Submit(emitter, transform, deltaTime);
	}

	GraphicsBuffer* Renderer3D::GetParticlePool() const
	{
		return m_Particles ? m_Particles->GetPool() : nullptr;
	}

	uint32_t Renderer3D::GetParticlePoolCapacity() const
	{
		return m_Particles ? m_Particles->GetCapacity() : 0;
	}

	uint32_t Renderer3D::GetParticlePoolUsed() const
	{
		return m_Particles ? m_Particles->GetUsed() : 0;
	}

	void Renderer3D::SubmitSkinnedMesh(const Mesh* mesh, const glm::mat4& transform, std::span<const glm::mat4> joints, const glm::vec4& color, Material* material, ShadowCasting shadows, uint32_t shadowGroups, float cullDistance)
	{
		if (!m_SceneActive || m_SceneSkipped || !mesh)
			return;
		if (shadows == ShadowCasting::Off)
			shadowGroups = 1;

		const uint32_t jointCount = mesh->GetSkinJointCount();
		const char* fallbackReason = (!mesh->HasSkin() || mesh->GetIndices().empty()) ? "" :
			jointCount > k_MaxSkinJoints ? "uses more joints than one draw can skin" :
			joints.size() < jointCount ? "was given fewer joints than it uses" : nullptr;
		if (fallbackReason)
		{
			if (*fallbackReason && !m_SkinFallbackWarned)
			{
				DE_CORE_WARN("Renderer3D: a skinned mesh {} ({} joints, {} passed, at most {} a draw); it is drawn in its rest pose without skinning.",
					fallbackReason, jointCount, joints.size(), k_MaxSkinJoints);
				m_SkinFallbackWarned = true;
			}

			// A skinned shader can't draw the static vertex stream.
			const Shader* shader = material ? material->GetShader() : nullptr;
			const bool skinnedOnly = IsSkinningShader(shader);
			SubmitMesh(mesh, transform, color, skinnedOnly ? nullptr : material, shadows, shadowGroups, cullDistance);
			// Its rest pose doesn't show the palette, but a socket or a body on a joint still reads it.
			if (!joints.empty())
				m_UnskinnedPalettes.push_back(joints.data());
			return;
		}

		// The rest pose's box, padded by half its size for the animation, bounds the mesh for the casters'
		// box; culling pads a thin side as much as the longest, since a limb can swing out along it.
		AABB bounds;
		AABB cullBounds;
		if (mesh->GetBoundsMin().x <= mesh->GetBoundsMax().x)
		{
			glm::vec3 low(std::numeric_limits<float>::max());
			glm::vec3 high(std::numeric_limits<float>::lowest());
			for (int corner = 0; corner < 8; ++corner)
			{
				const glm::vec3 local((corner & 1) ? mesh->GetBoundsMax().x : mesh->GetBoundsMin().x,
					(corner & 2) ? mesh->GetBoundsMax().y : mesh->GetBoundsMin().y,
					(corner & 4) ? mesh->GetBoundsMax().z : mesh->GetBoundsMin().z);
				const glm::vec3 world = glm::vec3(transform * glm::vec4(local, 1.0f));
				low = glm::min(low, world);
				high = glm::max(high, world);
			}
			if (low.x <= high.x)
			{
				const glm::vec3 pad = (high - low) * 0.5f;
				bounds = AABB(low - pad, high + pad);
				const glm::vec3 swing = glm::vec3((std::max)({ pad.x, pad.y, pad.z })) - pad;
				cullBounds = AABB(bounds.Min - swing, bounds.Max + swing);
			}
		}

		bool shared = false;
		if (!m_SkinnedInstances.empty())
		{
			const SkinnedInstance& last = m_SkinnedInstances.back();
			const uint32_t overlap = std::min(last.JointCount, jointCount);
			shared = last.Source == joints.data() && last.Transform == transform && last.Color == color &&
				std::memcmp(m_SkinnedJoints.data() + last.FirstJoint, joints.data(), overlap * sizeof(glm::mat4)) == 0;
		}
		if (!shared)
		{
			SkinnedInstance& instance = m_SkinnedInstances.emplace_back();
			instance.Source = joints.data();
			instance.Transform = transform;
			instance.Color = color;
			instance.FirstJoint = static_cast<uint32_t>(m_SkinnedJoints.size());
		}

		// The instance is the last one added, so its joints end the arena and can grow in place.
		SkinnedInstance& instance = m_SkinnedInstances.back();
		if (jointCount > instance.JointCount)
		{
			m_SkinnedJoints.insert(m_SkinnedJoints.end(), joints.begin() + instance.JointCount, joints.begin() + jointCount);
			instance.JointCount = jointCount;
		}

		SkinnedSubmission& submission = m_SkinnedSubmissions.emplace_back();
		submission.Mesh = mesh;
		submission.Material = material;
		submission.Instance = static_cast<uint32_t>(m_SkinnedInstances.size() - 1);
		submission.Shadows = shadows;
		submission.ShadowGroups = shadowGroups;
		submission.CullDistance = cullDistance;
		submission.Bounds = bounds;
		submission.CullBounds = cullBounds;
		submission.Bounded = !bounds.IsEmpty() && IsAffine(transform);

		const Material* requested = material ? material : m_Material;
		if (requested->IsTranslucent() && shadows != ShadowCasting::ShadowsOnly)
		{
			m_SkinnedSubmissions.back().Translucent = true;

			// One key for an instance's translucent meshes keeps them adjacent through the stable sort,
			// so the pass uploads its palette once and the skin buffer's writes stay within budget.
			const uint32_t instanceIndex = static_cast<uint32_t>(m_SkinnedInstances.size() - 1);
			std::optional<float> sortKey;
			for (auto it = m_TranslucentSubmissions.rbegin(); it != m_TranslucentSubmissions.rend(); ++it)
			{
				if (it->Skinned < 0)
					continue;
				if (m_SkinnedSubmissions[it->Skinned].Instance == instanceIndex)
					sortKey = it->SortKey;
				break;
			}
			if (!sortKey)
			{
				glm::vec3 center = glm::vec3(transform[3]);
				if (mesh->GetBoundsMin().x <= mesh->GetBoundsMax().x)
					center = glm::vec3(transform * glm::vec4((mesh->GetBoundsMin() + mesh->GetBoundsMax()) * 0.5f, 1.0f));
				sortKey = TranslucentSortKey(center);
			}

			TranslucentSubmission& translucent = m_TranslucentSubmissions.emplace_back();
			translucent.Material = material;
			translucent.Skinned = static_cast<int32_t>(m_SkinnedSubmissions.size() - 1);
			translucent.Shadows = shadows;
			translucent.ShadowGroups = shadowGroups;
			translucent.SortKey = *sortKey;
		}
	}

	uint32_t Renderer3D::GetSkinnedInstanceBudget() const
	{
		return std::clamp(m_Params.Capabilities.MaxSkinnedInstances, 1u, k_MaxSkinnedInstancesLimit);
	}

	void Renderer3D::EnsureSkinningResources()
	{
		if (m_SkinnedShader)
			return;

		m_SkinnedShader = CreateLitShader(k_SkinnedLitShaderName, "DE_SKINNED");
		Internal::WatchUnmanagedShader(m_SkinnedShader);
	}

	bool Renderer3D::IsSkinningShader(const Shader* shader)
	{
		return shader && (shader->FindUniformBufferBinding(Internal::k_SkinDataBlockName) >= 0 || UsesSkinPalette(shader));
	}

	bool Renderer3D::UsesSkinPalette(const Shader* shader)
	{
		return shader && shader->FindPushConstantBlockSize(Material::k_SkinDrawBlockName) >= sizeof(glm::uvec4);
	}

	bool Renderer3D::PushesInstanceDraw(const Shader* shader)
	{
		return shader && shader->FindPushConstantBlockSize(Material::k_InstanceDrawBlockName) >= sizeof(glm::uvec4);
	}

	bool Renderer3D::HasUsableSkinBlock(const Material* material)
	{
		// The binding must not collide with the scene and material blocks or with a texture or
		// sampler the material binds, or its binding set fails and the mesh silently vanishes.
		auto freeBinding = [material](int32_t binding)
		{
			if (binding < 2)
				return false;
			const uint32_t slot = static_cast<uint32_t>(binding - 2) / 2;
			const bool samplerBinding = (binding - 2) % 2 == 1;
			if (samplerBinding ? slot >= Material::k_MaxSamplerSlots : slot >= Material::k_MaxTextureSlots)
				return true;
			return samplerBinding ? !material->GetSampler(slot) : !material->GetTexture(slot);
		};
		const Shader* shader = material->GetShader();
		if (UsesSkinPalette(shader))
			return freeBinding(shader->FindStorageBufferBinding(Material::k_SkinPaletteBlockName));
		const int32_t binding = shader ? shader->FindUniformBufferBinding(Internal::k_SkinDataBlockName) : -1;
		return binding <= static_cast<int32_t>(k_MaxSkinUniformBinding) && freeBinding(binding);
	}

	Material* Renderer3D::ResolveSkinnedMaterial(Material* material)
	{
		Material* requested = material ? material : m_Material;
		if (IsLitShader(requested->GetShader()))
		{
			Shader* shader = IsPbrMaterial(*requested) ? Internal::GetPbrShader(Internal::PbrShaderVariant::Skinned) : nullptr;
			return GetTwin(m_SkinnedTwins, requested, shader ? shader : m_SkinnedShader, "_Skinned");
		}

		const bool palette = UsesSkinPalette(requested->GetShader());
		const bool usable = HasUsableSkinBlock(requested);
		if (usable && !palette && !m_SkinDataWarned)
		{
			const std::string& name = requested->GetParams().DebugName;
			DE_CORE_WARN("Renderer3D: material '{}' skins through the deprecated SkinData block, which goes in 2.0; declare Skinning.glsl's DE_SKIN_PALETTE blocks instead.",
				name.empty() ? "<unnamed>" : name.c_str());
			m_SkinDataWarned = true;
		}
		if (usable)
			return requested;

		if (!m_SkinMaterialWarned)
		{
			const std::string& name = requested->GetParams().DebugName;
			DE_CORE_WARN("Renderer3D: material '{}' has neither the DE_SkinDraw push-constant block with DE_SkinPalette at a free binding nor a SkinData uniform block at a free binding from 2 to {}, so skinned meshes drawn with it use the default lit material.",
				name.empty() ? "<unnamed>" : name.c_str(), k_MaxSkinUniformBinding);
			m_SkinMaterialWarned = true;
		}
		return GetTwin(m_SkinnedTwins, m_Material, m_SkinnedShader, "_Skinned");
	}

	void Renderer3D::ReleaseIdleTwins(TwinMap& twins)
	{
		for (auto it = twins.begin(); it != twins.end();)
		{
			SkinnedTwin& entry = it->second;
			entry.IdleScenes = entry.Used ? 0 : entry.IdleScenes + 1;
			entry.Used = false;
			if (entry.IdleScenes > k_MaxIdleBatchScenes)
			{
				DestroyAndDelete(entry.Twin);
				it = twins.erase(it);
				continue;
			}
			++it;
		}
	}

	Material* Renderer3D::GetTwin(TwinMap& twins, Material* source, Shader* shader, const char* suffix)
	{
		SkinnedTwin& entry = twins[source->GetId()];
		if (entry.Twin && entry.Twin->GetShader() != shader)
			DestroyAndDelete(entry.Twin);
		if (!entry.Twin)
		{
			MaterialParams twinParams = source->GetParams();
			twinParams.SetDebugName(twinParams.DebugName + suffix).SetShader(shader);
			entry.Twin = Material::Create(twinParams);
		}
		entry.Used = true;

		Material* twin = entry.Twin;
		// A slot's pointer changing rebuilds the twin's pipelines, so an empty source slot maps to
		// the same default PrepareLitMaterial would put there.
		twin->SetEmissiveColor(source->GetEmissiveColor());
		twin->SetEmissiveStrength(source->GetEmissiveStrength());
		twin->SetRoughness(source->GetRoughness());
		twin->SetSpecular(source->GetSpecular());
		if (Internal::IsPbrShader(shader))
		{
			for (uint32_t slot = 0; slot < k_PbrTextureSlots; ++slot)
			{
				twin->SetTexture(slot, source->GetTexture(slot) ? source->GetTexture(slot) : Renderer::GetWhiteTexture());
				twin->SetSampler(slot, source->GetSampler(slot) ? source->GetSampler(slot) : Internal::GetPbrSampler());
			}
			twin->SetBaseColor(source->GetBaseColor());
			twin->SetMetallic(source->GetMetallic());
			twin->SetOcclusion(source->GetOcclusion());
			twin->SetNormalScale(source->GetNormalScale());
			twin->SetFlatNormals(source->GetFlatNormals());
			twin->SetTwoSidedNormals(source->GetTwoSidedNormals());
			twin->SetAmbientFloor(source->GetAmbientFloor());
		}
		else
		{
			twin->SetTexture(0, source->GetTexture(0) ? source->GetTexture(0) : Renderer::GetWhiteTexture());
			twin->SetSampler(0, source->GetSampler(0) ? source->GetSampler(0) : Renderer::GetClampSampler());
		}
		PrepareLitMaterial(twin);
		return twin;
	}

	std::shared_ptr<const Internal::SkinnedVisibility> Renderer3D::GetSkinnedVisibility() const
	{
		return m_SkinnedVisibility;
	}

	uint32_t Renderer3D::GetSkinnedInstancesThisFrame() const
	{
		return m_SkinnedFrameIndex == Renderer::GetFrameIndex() ? m_SkinnedInstancesThisFrame : 0;
	}

	void Renderer3D::ResolveSkinnedBudget()
	{
		m_SkinnedInstanceDropped.assign(m_SkinnedInstances.size(), 0);
		if (m_SkinnedSubmissions.empty())
			return;

		// The skin buffer's writes are a per-frame budget, shared by every scene in the frame.
		const uint64_t frameIndex = Renderer::GetFrameIndex();
		if (frameIndex != m_SkinnedFrameIndex)
		{
			m_SkinnedFrameIndex = frameIndex;
			m_SkinnedInstancesThisFrame = 0;
			m_SkinDataInstancesThisFrame = 0;
		}

		// A SkinData shader's instances are a budget of their own, decided here so every pass agrees.
		// A material ResolveSkinnedMaterial replaces with the default twin draws through the arena.
		m_SkinnedInstanceSkinData.assign(m_SkinnedInstances.size(), 0);
		for (const SkinnedSubmission& submission : m_SkinnedSubmissions)
		{
			const Material* requested = submission.Material ? submission.Material : m_Material;
			if (submission.Shadows != ShadowCasting::ShadowsOnly && !submission.CameraCulled &&
				!IsLitShader(requested->GetShader()) && !UsesSkinPalette(requested->GetShader()) && HasUsableSkinBlock(requested))
				m_SkinnedInstanceSkinData[submission.Instance] = 1;
		}

		// An instance is drawn whole or not at all, so a character never loses some of its parts.
		const uint32_t budget = GetSkinnedInstanceBudget();
		for (uint32_t instance = 0; instance < m_SkinnedInstances.size(); ++instance)
		{
			if (!m_SkinnedInstanceLive[instance])
				continue;
			const bool skinData = m_SkinnedInstanceSkinData[instance] != 0;
			if (skinData && m_SkinDataInstancesThisFrame >= Internal::k_MaxSkinDataInstances)
			{
				m_SkinnedInstanceDropped[instance] = 1;
				if (!m_SkinDataBudgetWarned)
				{
					DE_CORE_WARN("Renderer3D: more than {} skinned instances in one frame drawn with a SkinData shader; the rest are skipped. Define DE_SKIN_PALETTE before including Skinning.glsl to take the whole budget.",
						Internal::k_MaxSkinDataInstances);
					m_SkinDataBudgetWarned = true;
				}
				continue;
			}
			if (m_SkinnedInstancesThisFrame < budget)
			{
				++m_SkinnedInstancesThisFrame;
				m_SkinDataInstancesThisFrame += skinData ? 1 : 0;
				++m_Statistics.SkinnedInstances;
				m_Statistics.SkinnedJoints += m_SkinnedInstances[instance].JointCount;
				continue;
			}

			m_SkinnedInstanceDropped[instance] = 1;
			DE_CORE_ASSERT(!m_Params.Capabilities.AssertOnOverflow,
				"Renderer3D: more skinned instances in a frame than MaxSkinnedInstances and AssertOnOverflow is set.");

			if (!m_SkinnedBudgetWarned)
			{
				DE_CORE_WARN("Renderer3D: more than {} skinned instances in one frame; the rest are skipped. Raise Renderer3DCapabilities.MaxSkinnedInstances (at most {}).",
					budget, k_MaxSkinnedInstancesLimit);
				m_SkinnedBudgetWarned = true;
			}
		}
	}

	void Renderer3D::UploadSkinPalette()
	{
		m_SkinPalette.clear();
		for (uint32_t index = 0; index < m_SkinnedInstances.size(); ++index)
		{
			if (!m_SkinnedInstanceLive[index] || m_SkinnedInstanceDropped[index])
				continue;

			SkinnedInstance& instance = m_SkinnedInstances[index];
			instance.PaletteBase = static_cast<uint32_t>(m_SkinPalette.size());
			const glm::mat3 normalMatrix = glm::inverseTranspose(glm::mat3(instance.Transform));
			for (int column = 0; column < 4; ++column)
				m_SkinPalette.push_back(instance.Transform[column]);
			for (int column = 0; column < 3; ++column)
				m_SkinPalette.emplace_back(normalMatrix[column], 0.0f);
			m_SkinPalette.push_back(instance.Color);
			DE_CORE_ASSERT(m_SkinPalette.size() == instance.PaletteBase + k_SkinPaletteHeader, "Renderer3D: the skin arena's instance header must match Skinning.glsl.");
			for (uint32_t joint = 0; joint < instance.JointCount; ++joint)
			{
				const glm::mat4& matrix = m_SkinnedJoints[instance.FirstJoint + joint];
				for (int column = 0; column < 4; ++column)
					m_SkinPalette.push_back(matrix[column]);
			}
		}
		if (m_SkinPalette.empty())
			return;

		if (m_SkinPalette.size() > m_SkinPaletteCapacity)
		{
			if (m_SkinPaletteBuffer)
				m_RetiredArenaBuffers.emplace_back(m_SkinPaletteBuffer, Renderer::GetFrameIndex());
			m_SkinPaletteCapacity = std::max<uint64_t>({ m_SkinPaletteCapacity * 2, m_SkinPalette.size(), 16384 });
			m_SkinPaletteBuffer = GraphicsBuffer::CreateStorageBuffer(m_SkinPaletteCapacity * sizeof(glm::vec4), "Renderer3D_SkinPalette");
		}
		const uint64_t bytes = m_SkinPalette.size() * sizeof(glm::vec4);
		Renderer::Upload(m_SkinPaletteBuffer, m_SkinPalette.data(), bytes);
		m_Statistics.SkinPaletteBytes += static_cast<uint32_t>(bytes);
	}

	void Renderer3D::BindSkinInstance(Material* material, uint32_t instance, SkinUploads& uploads)
	{
		if (UsesSkinPalette(material->GetShader()))
		{
			Internal::MaterialAccess::SetSkinUniformBuffer(material, nullptr);
			Internal::MaterialAccess::SetSkinPaletteBuffer(material, m_SkinPaletteBuffer);
			Internal::MaterialAccess::SetDrawConstants(material, glm::uvec4(m_SkinnedInstances[instance].PaletteBase, 0u, 0u, 0u));
			return;
		}

		if (uploads.Data != instance)
		{
			// An admitted instance writes it once in the opaque pass and once in the translucent one.
			if (!m_SkinBuffer)
			{
				const uint32_t writes = 2 * (std::min)(GetSkinnedInstanceBudget(), Internal::k_MaxSkinDataInstances);
				m_SkinBuffer = GraphicsBuffer::Create(GraphicsBufferParams()
					.SetDebugName("Renderer3D_SkinUBO")
					.SetByteSize(sizeof(SkinData))
					.SetType(BufferType::UniformBuffer)
					.SetIsVolatile(true)
					.SetUpload(BufferUpload::Deferred)
					.SetMaxWritesPerFrame(writes));
				m_FullSkinUploads = GraphicsContext::Get().GetParams().GraphicsAPI == GraphicsAPI::DirectX11;
			}
			uploads.Data = instance;
			UploadSkinData(m_SkinnedInstances[instance]);
		}
		Internal::MaterialAccess::SetSkinPaletteBuffer(material, nullptr);
		Internal::MaterialAccess::SetSkinUniformBuffer(material, m_SkinBuffer);
	}

	void Renderer3D::UploadSkinData(const SkinnedInstance& instance)
	{
		m_SkinData.Model = instance.Transform;
		m_SkinData.NormalMatrix = glm::mat4(glm::inverseTranspose(glm::mat3(instance.Transform)));
		m_SkinData.Color = instance.Color;
		std::copy_n(m_SkinnedJoints.begin() + instance.FirstJoint, instance.JointCount, m_SkinData.Joints);
		const uint64_t uploadSize = m_FullSkinUploads ? sizeof(SkinData) : offsetof(SkinData, Joints) + instance.JointCount * sizeof(glm::mat4);
		Renderer::Upload(m_SkinBuffer, &m_SkinData, uploadSize);
	}

	void Renderer3D::EnsureSkinBuffers(const Mesh* mesh)
	{
		if (mesh->m_SkinVertexBuffer)
			return;

		const std::vector<SkinnedMeshVertex>& vertices = mesh->GetSkinVertices();
		const std::vector<uint32_t>& indices = mesh->GetIndices();
		mesh->m_SkinVertexBuffer = GraphicsBuffer::CreateVertexBuffer(vertices.size() * sizeof(SkinnedMeshVertex), nullptr, BufferUpload::Deferred, "Renderer3D_SkinVB");
		mesh->m_SkinIndexBuffer = GraphicsBuffer::CreateIndexBuffer(indices.size() * sizeof(uint32_t), IndexFormat::Uint32, nullptr, BufferUpload::Deferred, "Renderer3D_SkinIB");
		Renderer::Upload(mesh->m_SkinVertexBuffer, vertices.data(), vertices.size() * sizeof(SkinnedMeshVertex));
		Renderer::Upload(mesh->m_SkinIndexBuffer, indices.data(), indices.size() * sizeof(uint32_t));
	}

	void Renderer3D::UploadMaterialUniforms()
	{
		for (ChunkDraw& draw : m_ChunkDraws)
		{
			if (draw.Translucent || draw.Key.Shadows == ShadowCasting::ShadowsOnly)
				continue;
			draw.Bound = draw.Group != ~0u ? ResolveInstancedMaterial(draw.Key.Material) : draw.Key.Material;
			Internal::MaterialAccess::UploadUniforms(draw.Bound);
		}

		for (const TranslucentDraw& draw : m_TranslucentDraws)
		{
			if (draw.Skinned < 0)
				Internal::MaterialAccess::UploadUniforms(draw.Material);
		}

		for (SkinnedSubmission& submission : m_SkinnedSubmissions)
		{
			if (submission.CameraCulled || m_SkinnedInstanceDropped[submission.Instance] || submission.Shadows == ShadowCasting::ShadowsOnly)
				continue;
			const Material* requested = submission.Material ? submission.Material : m_Material;
			if (IsLitShader(requested->GetShader()) && BindsPastItsSlots(*requested))
				continue;
			EnsureSkinningResources();
			submission.Bound = ResolveSkinnedMaterial(submission.Material);
			Internal::MaterialAccess::UploadUniforms(submission.Bound);
		}
	}

	void Renderer3D::DrawSkinnedSubmissions()
	{
		if (m_SkinnedSubmissions.empty())
			return;

		DE_PROFILE_SCOPE("Renderer3D::DrawSkinnedSubmissions");
		Texture* shadowAtlas = m_ShadowAtlas ? m_ShadowAtlas->GetDepthAttachment() : m_PlaceholderShadowAtlas;
		SkinUploads uploads;
		for (const SkinnedSubmission& submission : m_SkinnedSubmissions)
		{
			if (!submission.Translucent)
				DrawSkinnedSubmission(submission, uploads, shadowAtlas, false);
		}
	}

	uint32_t Renderer3D::DrawSkinnedSubmission(const SkinnedSubmission& submission, SkinUploads& uploads, Texture* shadowAtlas, bool backFacesFirst)
	{
		if (submission.CameraCulled)
			return 0;
		if (m_SkinnedInstanceDropped[submission.Instance])
		{
			++m_Statistics.DroppedSkinnedDraws;
			return 0;
		}
		if (submission.Shadows == ShadowCasting::ShadowsOnly)
			return 0;

		// The same rule as the static path, so a material draws the same way skinned or not.
		Material* requested = submission.Material ? submission.Material : m_Material;
		if (IsLitShader(requested->GetShader()) && BindsPastItsSlots(*requested))
		{
			if (!m_LitSlotsWarned)
			{
				WarnSlotsPast(*requested);
				m_LitSlotsWarned = true;
			}
			return 0;
		}

		Material* material = submission.Bound;
		if (!material)
			return 0;
		BindSkinInstance(material, submission.Instance, uploads);
		const Mesh* mesh = submission.Mesh;
		EnsureSkinBuffers(mesh);

		Internal::MaterialAccess::SetSceneUniformBuffer(material, m_SceneUniformBuffer);
		Internal::MaterialAccess::SetShadowResources(material, m_ShadowDataBuffer, shadowAtlas, m_ShadowSampler, m_ShadowLayer ? m_ShadowLayer->GetDepthAttachment() : m_PlaceholderShadowAtlas);
		Internal::MaterialAccess::SetEnvironmentResources(material, m_IblIrradiance, m_IblSpecular, Internal::GetBrdfLut(), Renderer::GetClampSampler());
		Internal::MaterialAccess::SetVolumetricResources(material, m_VolumetricIntegrated, Renderer::GetClampSampler());
		BindGlobalIllumination(material);
		Internal::MaterialAccess::SetObjectBuffer(material, m_ObjectBuffer);

		// The skinned vertices exist only on the GPU, so a two-sided mesh's sides are split by culling:
		// the far side in a draw of its own before the near side. A mirrored instance transform, or a
		// material whose front faces are clockwise, swaps them; a joint that mirrors isn't noticed.
		uint32_t draws = 1;
		const MaterialParams& params = material->GetParams();
		if (backFacesFirst && params.CullMode == CullMode::None)
		{
			const bool mirrored = glm::determinant(glm::mat3(m_SkinnedInstances[submission.Instance].Transform)) < 0.0f;
			const bool frontCulledFirst = mirrored != params.FrontCounterClockwise;
			Renderer::DrawIndexed(material, frontCulledFirst ? CullMode::Front : CullMode::Back, m_SkinnedLayout, mesh->m_SkinVertexBuffer, mesh->m_SkinIndexBuffer, mesh->GetIndexCount());
			Renderer::DrawIndexed(material, frontCulledFirst ? CullMode::Back : CullMode::Front, m_SkinnedLayout, mesh->m_SkinVertexBuffer, mesh->m_SkinIndexBuffer, mesh->GetIndexCount());
			draws = 2;
		}
		else
		{
			Renderer::DrawIndexed(material, m_SkinnedLayout, mesh->m_SkinVertexBuffer, mesh->m_SkinIndexBuffer, mesh->GetIndexCount());
		}

		m_Statistics.DrawCalls += draws;
		m_Statistics.SkinnedDraws += draws;
		if (IsPbrMaterial(*requested))
			m_Statistics.PbrDraws += draws;
		++m_Statistics.SubmittedMeshes;
		return draws;
	}

	Material* Renderer3D::CreateLitMaterial(MaterialParams params) const
	{
		params.SetShader(m_Shader).SetCullMode(CullMode::None);
		Material* material = Material::Create(params);
		PrepareLitMaterial(material);
		return material;
	}

	Material* Renderer3D::CreatePbrMaterial(const PbrMaterialParams& params) const
	{
		return Internal::CreatePbrMaterial(params);
	}

	void Renderer3D::PrepareLitMaterial(Material* material) const
	{
		if (IsPbrMaterial(*material))
		{
			Internal::PreparePbrMaterial(material);
			return;
		}

		// The lit shader always samples an albedo texture, and a material's binding set has to
		// match the shader's exactly.
		if (!material->GetTexture(0))
			material->SetTexture(0, Renderer::GetWhiteTexture());
		if (!material->GetSampler(0))
			material->SetSampler(0, Renderer::GetClampSampler());

		// Rebuilt every scene: SetRoughness and the other surface setters only change the
		// material's params, never its uniform data.
		// A fully fogged fragment must leave its target as the fog left it: Additive adds black to it and
		// Multiply multiplies it by white.
		const BlendMode blend = material->GetParams().BlendMode;
		const float fogTarget = blend == BlendMode::Additive ? 1.0f : blend == BlendMode::Multiply ? 2.0f : 0.0f;

		LitMaterialData data;
		const glm::vec3& emissiveColor = material->GetEmissiveColor();
		data.EmissiveColor = glm::vec4(IsFinite(emissiveColor) ? emissiveColor : glm::vec3(0.0f), 0.0f);
		data.Surface = glm::vec4(
			FiniteOr(material->GetEmissiveStrength(), 0.0f),
			glm::clamp(FiniteOr(material->GetRoughness(), 0.5f), 0.0f, 1.0f),
			std::max(FiniteOr(material->GetSpecular(), 0.0f), 0.0f),
			fogTarget);

		// SetUniform forces a re-upload, and every upload spends one of the buffer's writes for the
		// frame, so a material drawn in several scenes of a frame only rewrites what changed.
		const std::vector<uint8_t>& current = Internal::MaterialAccess::GetUniformCPUData(material);
		if (current.size() == sizeof(data) && std::memcmp(current.data(), &data, sizeof(data)) == 0)
			return;
		material->SetUniform(data);
	}

	void Renderer3D::Clear(const glm::vec4& clearColor)
	{
		Renderer::Clear(clearColor);
	}

	bool Renderer3D::SubmitLight(const DirectionalLight& light)
	{
		m_SceneLightSubmitted = true;
		m_LastSubmittedLight = {};
		if (!IsFinite(light.Direction) || !IsFinite(light.Color * light.Intensity))
			return false;

		int& count = m_CameraData.LightCounts.x;
		if (count >= static_cast<int>(k_MaxDirectionalLights))
		{
			DE_CORE_ASSERT(!m_Params.Capabilities.AssertOnOverflow,
				"Renderer3D: more directional lights than k_MaxDirectionalLights and AssertOnOverflow is set.");

			if (!m_DirectionalOverflowWarned)
			{
				DE_CORE_WARN("Renderer3D: a scene submitted more than {} directional lights; the extra ones are dropped.", k_MaxDirectionalLights);
				m_DirectionalOverflowWarned = true;
			}
			++m_DroppedLights;
			return false;
		}

		// A strength of 0 draws no shadow, so it renders no cascades, as a local light skips its slot.
		const float shadowStrength = glm::clamp(FiniteOr(light.ShadowStrength, 1.0f), 0.0f, 1.0f);
		if (light.CastShadows && shadowStrength > 0.0f)
		{
			if (m_ShadowLight < 0)
			{
				m_ShadowLight = count;
				m_ShadowStrength = shadowStrength;
				m_ShadowCascadeInterval = light.ShadowCascadeUpdateInterval;
				m_ShadowCasterGroups = light.ShadowCasterGroups;
				m_ShadowSourceTangent = std::tan(glm::radians(std::clamp(FiniteOr(light.SourceAngle, 0.0f), 0.0f, 20.0f)) * 0.5f);
			}
			else if (!m_SecondShadowLightWarned)
			{
				DE_CORE_WARN("Renderer3D: a scene has more than one directional light with CastShadows; only the first casts shadows.");
				m_SecondShadowLightWarned = true;
			}
		}

		m_CameraData.DirectionalLights[count] = { glm::vec4(light.Direction, 0.0f), glm::vec4(light.Color * light.Intensity, 0.0f) };
		m_FogVolumeData.DirectionalScatter[count] = std::max(FiniteOr(light.VolumetricIntensity, 1.0f), 0.0f);
		m_LastSubmittedLight = { count, true };
		++count;
		return true;
	}

	template<typename LightType>
	bool Renderer3D::SubmitLocalLight(const LightType& light)
	{
		m_SceneLightSubmitted = true;
		m_LastSubmittedLight = {};
		if (!Internal::IsUsableLight(light))
			return false;

		LocalLightCandidate* candidate = AddLocalLight();
		if (!candidate)
			return false;
		m_LastSubmittedLight = { static_cast<int32_t>(m_LocalLights.size() - 1), false };

		const Internal::LightCone cone = Internal::GetLightCone(light);
		candidate->Data.PositionRange = glm::vec4(light.Position, light.Range);
		candidate->Data.Color = glm::vec4(light.Color * light.Intensity, cone.Scale);
		candidate->Data.SpotDirection = glm::vec4(cone.Axis + Internal::GetGroundPlaneMarker(light), cone.Offset);
		candidate->Brightness = Strength(light.Color) * light.Intensity;
		candidate->CastShadows = light.CastShadows;
		candidate->ShadowCasterGroups = light.ShadowCasterGroups;
		candidate->ShadowStrength = glm::clamp(FiniteOr(light.ShadowStrength, 1.0f), 0.0f, 1.0f);
		candidate->VolumetricIntensity = std::max(FiniteOr(light.VolumetricIntensity, 1.0f), 0.0f);
		candidate->SourceRadius = std::clamp(FiniteOr(light.SourceRadius, 0.0f), 0.0f, light.Range);
		if constexpr (std::is_same_v<LightType, SpotLight>)
		{
			// Past 75 degrees one perspective view would need too wide a field of view.
			candidate->OuterConeAngle = glm::clamp(light.OuterConeAngle, 1.0f, 179.0f);
			candidate->ShadowFaces = candidate->OuterConeAngle > 75.0f ? 6u : 1u;
		}
		else
		{
			candidate->ShadowFaces = 6;
		}
		return true;
	}

	bool Renderer3D::SubmitLight(const PointLight& light)
	{
		return SubmitLocalLight(light);
	}

	bool Renderer3D::SubmitLight(const SpotLight& light)
	{
		return SubmitLocalLight(light);
	}

	Renderer3D::LocalLightCandidate* Renderer3D::AddLocalLight()
	{
		// Pending lights only clear at EndScene, so code that submits lights every frame but never
		// ends a scene would otherwise grow this without bound.
		if (m_LocalLights.size() >= k_MaxPendingLocalLights)
		{
			if (!m_PendingOverflowWarned)
			{
				DE_CORE_WARN("Renderer3D: {} point and spot lights are waiting for an EndScene; further ones are ignored.", k_MaxPendingLocalLights);
				m_PendingOverflowWarned = true;
			}
			return nullptr;
		}
		return &m_LocalLights.emplace_back();
	}

	void Renderer3D::SetAmbientLight(const glm::vec3& color, float intensity)
	{
		m_SceneLightSubmitted = true;
		if (IsFinite(color * intensity))
			m_CameraData.AmbientColor = glm::vec4(color * intensity, 0.0f);
	}

	bool Renderer3D::SetFog(const Fog& fog)
	{
		if (fog.Mode == FogMode::None)
		{
			ClearFog();
			return true;
		}

		const bool known = fog.Mode == FogMode::Linear || fog.Mode == FogMode::Exponential || fog.Mode == FogMode::ExponentialSquared;
		const bool finite = IsFinite(fog.Color) && std::isfinite(fog.Start) && std::isfinite(fog.End) && std::isfinite(fog.Density) && std::isfinite(fog.MaxOpacity);
		const bool usable = known && finite && fog.Density >= 0.0f && (fog.Mode != FogMode::Linear || fog.End > fog.Start);
		if (!usable)
		{
			if (!m_FogWarned)
			{
				DE_CORE_WARN("Renderer3D: a fog was ignored: it needs finite values, a Density of at least 0 and, for Linear, an End past its Start.");
				m_FogWarned = true;
			}
			return false;
		}

		m_CameraData.FogColor = glm::vec4(fog.Color, std::clamp(fog.MaxOpacity, 0.0f, 1.0f));
		m_CameraData.FogParams = glm::vec4(fog.Start, fog.End, fog.Density, static_cast<float>(fog.Mode));
		return true;
	}

	void Renderer3D::ClearFog()
	{
		m_CameraData.FogColor = glm::vec4(0.0f);
		m_CameraData.FogParams = glm::vec4(0.0f);
	}

	bool Renderer3D::SetVolumetricFog(const VolumetricFog& fog)
	{
		const bool finite = std::isfinite(fog.Density) && std::isfinite(fog.BaseHeight) && std::isfinite(fog.HeightFalloff) && IsFinite(fog.Albedo)
			&& std::isfinite(fog.Anisotropy) && std::isfinite(fog.AmbientIntensity) && std::isfinite(fog.LightIntensity)
			&& std::isfinite(fog.NearDistance) && std::isfinite(fog.MaxDistance) && IsFinite(fog.ScatterTint) && std::isfinite(fog.OutsideShadowLight)
			&& std::isfinite(fog.LocalLightIntensity) && std::isfinite(fog.MaxInScatter) && std::isfinite(fog.ShadowSoftness);
		const bool usable = finite && fog.Density >= 0.0f && fog.HeightFalloff >= 0.0f && fog.AmbientIntensity >= 0.0f && fog.LightIntensity >= 0.0f
			&& fog.LocalLightIntensity >= 0.0f && fog.MaxInScatter >= 0.0f && fog.ShadowSoftness >= 0.0f
			&& fog.NearDistance > 0.0f && fog.MaxDistance > fog.NearDistance && glm::all(glm::greaterThanEqual(fog.ScatterTint, glm::vec3(0.0f)));
		if (!usable)
		{
			if (!m_VolumetricFogWarned)
			{
				DE_CORE_WARN("Renderer3D: a volumetric fog was ignored: it needs finite values, no negative Density, HeightFalloff, intensity, MaxInScatter, ShadowSoftness or ScatterTint, a NearDistance above 0 and a MaxDistance past it.");
				m_VolumetricFogWarned = true;
			}
			return false;
		}

		m_VolumetricFog = fog;
		m_VolumetricFog.Anisotropy = std::clamp(fog.Anisotropy, -0.95f, 0.95f);
		m_VolumetricFog.Albedo = glm::clamp(fog.Albedo, glm::vec3(0.0f), glm::vec3(1.0f));
		m_VolumetricFog.OutsideShadowLight = std::clamp(fog.OutsideShadowLight, 0.0f, 1.0f);
		m_VolumetricFogSet = true;
		return true;
	}

	void Renderer3D::ClearVolumetricFog()
	{
		m_VolumetricFog = {};
		m_VolumetricFogSet = false;
	}

	bool Renderer3D::SubmitFogVolume(const FogVolume& volume, const glm::mat4& transform)
	{
		const auto finite = [](std::initializer_list<float> values)
		{
			return std::all_of(values.begin(), values.end(), [](float value) { return std::isfinite(value); });
		};
		const auto nonNegative = [](std::initializer_list<float> values)
		{
			return std::all_of(values.begin(), values.end(), [](float value) { return value >= 0.0f; });
		};

		bool usable = volume.Shape >= FogVolumeShape::Box && volume.Shape <= FogVolumeShape::Sphere
			&& volume.Mode >= FogVolumeMode::Froxel && volume.Mode <= FogVolumeMode::Raymarch
			&& finite({ volume.HalfExtents.x, volume.HalfExtents.y, volume.HalfExtents.z, volume.Density, volume.Albedo.x, volume.Albedo.y, volume.Albedo.z, volume.Anisotropy,
				volume.ScatterTint.x, volume.ScatterTint.y, volume.ScatterTint.z, volume.OutsideShadowLight, volume.AmbientIntensity, volume.LightIntensity, volume.LocalLightIntensity,
				volume.EdgeFade, volume.HeightFadeStart, volume.HeightFadeEnd, volume.HeightBandBottom, volume.HeightBandTop, volume.HeightBandMultiplier, volume.HeightBandSoftness,
				volume.NearFadeStart, volume.NearFadeEnd, volume.NearFadeKeep, volume.FarFadeStart, volume.FarFadeEnd, volume.FarFadeKeep, volume.MaxInScatter,
				volume.NoiseScale, volume.NoiseVelocity.x, volume.NoiseVelocity.y, volume.NoiseVelocity.z, volume.NoiseMin, volume.NoiseMax, volume.ShadowSoftness })
			&& nonNegative({ volume.Density, volume.ScatterTint.x, volume.ScatterTint.y, volume.ScatterTint.z, volume.AmbientIntensity, volume.LightIntensity, volume.LocalLightIntensity,
				volume.EdgeFade, volume.HeightBandMultiplier, volume.HeightBandSoftness, volume.MaxInScatter, volume.NoiseMin, volume.NoiseMax, volume.ShadowSoftness })
			&& volume.HalfExtents.x > 0.0f && volume.HalfExtents.y > 0.0f && volume.HalfExtents.z > 0.0f && volume.NoiseScale > 0.0f;

		if (usable)
		{
			const glm::dmat3 axes(transform);
			const double determinant = glm::determinant(axes);
			usable = transform[0][3] == 0.0f && transform[1][3] == 0.0f && transform[2][3] == 0.0f && transform[3][3] == 1.0f;
			for (int column = 0; column < 4 && usable; ++column)
				usable = finite({ transform[column].x, transform[column].y, transform[column].z, transform[column].w });
			for (int column = 0; column < 3 && usable; ++column)
				usable = glm::length(axes[column]) > 1e-6;
			usable = usable && std::isfinite(determinant) && std::abs(determinant) > 1e-12;
		}

		if (!usable)
		{
			if (!m_FogVolumeWarned)
			{
				DE_CORE_WARN("Renderer3D: a fog volume was ignored: it needs finite values, no negative Density, intensity, EdgeFade, ScatterTint, noise value, MaxInScatter or ShadowSoftness, HalfExtents and NoiseScale above 0, a known Shape and Mode, and an affine transform that keeps every axis.");
				m_FogVolumeWarned = true;
			}
			return false;
		}

		if (m_FogVolumes.size() >= k_MaxPendingFogVolumes)
		{
			if (!m_FogVolumePendingWarned)
			{
				DE_CORE_WARN("Renderer3D: {} fog volumes are waiting for an EndScene; further ones are ignored.", k_MaxPendingFogVolumes);
				m_FogVolumePendingWarned = true;
			}
			return false;
		}

		SubmittedFogVolume& submitted = m_FogVolumes.emplace_back();
		submitted.Settings = volume;
		submitted.Settings.Albedo = glm::clamp(volume.Albedo, glm::vec3(0.0f), glm::vec3(1.0f));
		submitted.Settings.Anisotropy = std::clamp(volume.Anisotropy, -0.95f, 0.95f);
		submitted.Settings.OutsideShadowLight = std::clamp(volume.OutsideShadowLight, 0.0f, 1.0f);
		submitted.Settings.NearFadeKeep = std::clamp(volume.NearFadeKeep, 0.0f, 1.0f);
		submitted.Settings.FarFadeKeep = std::clamp(volume.FarFadeKeep, 0.0f, 1.0f);
		submitted.Settings.RaymarchSteps = std::clamp(volume.RaymarchSteps, 1u, 64u);
		submitted.World = transform;
		return true;
	}

	void Renderer3D::ResetLightScatter()
	{
		m_FogVolumeData.DirectionalScatter = glm::vec4(1.0f);
		for (glm::vec4& scatter : m_FogVolumeData.LocalScatter)
			scatter = glm::vec4(1.0f);
	}

	void Renderer3D::SetVolumetricGrid(const glm::uvec3& grid)
	{
		const glm::uvec3 clamped(std::clamp(grid.x, 8u, 256u), std::clamp(grid.y, 8u, 256u), std::clamp(grid.z, 8u, 128u));
		if (clamped == m_Params.Capabilities.VolumetricGrid)
			return;
		m_Params.Capabilities.VolumetricGrid = clamped;
		InvalidateVolumetricHistory();
		if (m_VolumetricScatter[0])
			EnsureVolumetricResources();
	}

	bool Renderer3D::SetEnvironment(const SceneEnvironment& environment)
	{
		if (!environment.Environment)
		{
			ClearEnvironment();
			return true;
		}
		if (!std::isfinite(environment.Intensity) || environment.Intensity < 0.0f || !std::isfinite(environment.Rotation)
			|| !std::isfinite(environment.LightingIntensity) || environment.LightingIntensity < 0.0f)
		{
			if (!m_EnvironmentWarned)
			{
				DE_CORE_WARN("Renderer3D: an environment was ignored: its Intensity and LightingIntensity must be finite and at least 0, and its Rotation finite.");
				m_EnvironmentWarned = true;
			}
			return false;
		}
		m_PendingEnvironment = environment;
		return true;
	}

	void Renderer3D::ClearEnvironment()
	{
		m_PendingEnvironment = {};
	}

	void Renderer3D::ReleaseIdleSkyboxes()
	{
		for (auto it = m_SkyboxMaterials.begin(); it != m_SkyboxMaterials.end();)
		{
			SkyboxEntry& entry = it->second;
			entry.IdleScenes = entry.Used ? 0 : entry.IdleScenes + 1;
			entry.Used = false;
			if (entry.IdleScenes > k_MaxIdleBatchScenes)
			{
				DestroyAndDelete(entry.Sky);
				it = m_SkyboxMaterials.erase(it);
				continue;
			}
			++it;
		}
	}

	bool Renderer3D::PrepareEnvironmentLighting(const SceneEnvironment& environment)
	{
		if (!environment.Environment || !environment.Lighting || !environment.Environment->IsReady() || !m_IblSpecular || !m_IblIrradiance || !Internal::GetBrdfLut())
			return false;

		const Environment* source = environment.Environment;
		const uint64_t generation = Internal::EnvironmentAccess::GetBakeGeneration(source);
		const float rotation = source->IsProcedural() ? 0.0f : environment.Rotation;
		if (m_IblSourceId == source->GetId() && m_IblSourceGeneration == generation && m_IblRotation == rotation)
			return true;

		Texture* specular = Internal::EnvironmentAccess::GetSpecular(source);
		GraphicsBuffer* irradiance = Internal::EnvironmentAccess::GetIrradiance(source);
		Internal::CommandList* list = Internal::RendererBackend::TryGetRecordingCommandList();
		if (!specular || !irradiance || !list || Renderer::IsFrameSkipped())
			return false;

		const bool specularChanged = m_IblSourceId != source->GetId() || m_IblSourceGeneration != generation;
		if (rotation == 0.0f)
			list->CopyBuffer(m_IblIrradiance, irradiance, Internal::k_IblIrradianceBytes);
		else
		{
			Shader* shader = Internal::GetEnvironmentShader(Internal::EnvironmentShaderVariant::ShRotate);
			if (!shader)
				return false;
			if (!m_IblShRotate)
			{
				m_IblShRotate = ComputePass::Create(ComputePassParams().SetDebugName("Renderer3D IBL SH rotate").SetShader(shader));
				m_IblShRotate->SetStorageBuffer(2, m_IblIrradiance);
			}
			if (m_IblShRotateSourceId != source->GetId() || m_IblShRotateSourceGeneration != generation)
			{
				m_IblShRotate->SetStorageBuffer(1, irradiance);
				m_IblShRotateSourceId = source->GetId();
				m_IblShRotateSourceGeneration = generation;
			}
			const float radians = glm::radians(-rotation);
			const float push[4] = { std::cos(radians), std::sin(radians), 0.0f, 0.0f };
			m_IblShRotate->SetPushConstants(push, sizeof(push));
			if (!Renderer::Dispatch(m_IblShRotate, 1, 1, 1))
				return false;
		}
		if (specularChanged)
		{
			list->CopyTexture(m_IblSpecular, specular);
			++m_Statistics.EnvironmentLightingCopies;
		}
		m_IblSourceId = source->GetId();
		m_IblSourceGeneration = generation;
		m_IblRotation = rotation;
		return true;
	}

	void Renderer3D::ApplyProceduralSun(const SceneEnvironment& environment)
	{
		Environment* sky = environment.Environment;
		glm::vec3 travel = sky->GetSky()->SunDirection;
		const int directionalCount = m_CameraData.LightCounts.x;
		if (directionalCount > 0)
		{
			int main = m_ShadowLight >= 0 && m_ShadowLight < directionalCount ? m_ShadowLight : 0;
			// A casting moon takes the shadow slot at night; the sky must keep following the sun.
			if (main != 0 && environment.Moon && IsFinite(environment.Moon->Direction) && glm::dot(environment.Moon->Direction, environment.Moon->Direction) > 1.0e-12f)
			{
				const glm::vec3 lightDirection = glm::vec3(m_CameraData.DirectionalLights[main].Direction);
				if (IsFinite(lightDirection) && glm::dot(lightDirection, lightDirection) > 1.0e-12f
					&& glm::dot(glm::normalize(lightDirection), glm::normalize(environment.Moon->Direction)) > 0.99999f)
					main = 0;
			}
			DirectionalLightData& light = m_CameraData.DirectionalLights[main];
			const glm::vec3 direction = glm::vec3(light.Direction);
			if (IsFinite(direction) && glm::dot(direction, direction) > 1.0e-12f)
			{
				if (environment.FollowSun)
				{
					Internal::EnvironmentAccess::SetSunDirection(sky, direction);
					travel = direction;
				}
				if (environment.TintSun)
				{
					const glm::vec3 transmittance = sky->GetSunTransmittance(direction);
					light.Color = glm::vec4(LinearToSrgb(SrgbToLinear(glm::vec3(light.Color)) * transmittance), light.Color.a);
				}
			}
		}
		m_SkySun = glm::vec4(travel, 1.0f);
	}

	bool Renderer3D::DrawSkybox(const SceneEnvironment& environment)
	{
		DE_PROFILE_SCOPE("Renderer3D::DrawSkybox");
		Texture* cube = environment.Environment->GetCubeMap();
		Shader* shader = Internal::GetEnvironmentShader(Internal::EnvironmentShaderVariant::Skybox);
		if (!cube || !shader)
			return false;

		SkyboxEntry& entry = m_SkyboxMaterials[cube->GetId()];
		if (!entry.Sky)
		{
			entry.Sky = Material::Create(MaterialParams()
				.SetDebugName("Renderer3D_Skybox")
				.SetShader(shader)
				.SetCullMode(CullMode::None)
				.SetBlendMode(BlendMode::Opaque)
				.SetDepthTest(true)
				.SetDepthWrite(false)
				.SetDepthCompare(DepthCompare::LessEqual)
				.SetUniformWritesPerFrame(k_MaxScenesPerFrame));
			entry.Sky->SetTexture(0, cube);
			entry.Sky->SetSampler(0, Renderer::GetClampSampler());
		}
		entry.Used = true;

		const Environment* source = environment.Environment;
		const float radians = glm::radians(source->IsProcedural() ? 0.0f : -environment.Rotation);
		SkyboxData data;
		data.InverseViewProjection = glm::mat4(glm::inverse(glm::dmat4(m_CameraData.ViewProjection)));
		data.Params = glm::vec4(std::cos(radians), std::sin(radians), environment.Intensity, 0.0f);
		if (source->IsProcedural() && m_SkySun.w > 0.5f && source->GetSky()->SunDiscRadius > 0.0f)
		{
			const ProceduralSky& sky = *source->GetSky();
			const glm::vec3 travel = glm::vec3(m_SkySun);
			const float groundRatio = Internal::EnvironmentAccess::GetGroundRatio(sky);
			const glm::vec3 radiance = SrgbToLinear(sky.SunColor) * (sky.SunIntensity * sky.SunDiscIntensity * environment.Intensity) * source->GetSunTransmittance(travel);
			data.Sun = glm::vec4(-glm::normalize(travel), std::cos(glm::radians(sky.SunDiscRadius)));
			data.SunDisc = glm::vec4(radiance, -std::sqrt(std::max(1.0f - groundRatio * groundRatio, 0.0f)));
		}
		if (source->IsProcedural() && environment.Moon)
		{
			const SkyMoon& moon = *environment.Moon;
			const glm::vec3 travel = moon.Direction;
			const bool valid = IsFinite(travel) && glm::dot(travel, travel) > 1.0e-12f && IsFinite(moon.Color) &&
				std::isfinite(moon.Intensity) && std::isfinite(moon.DiscRadius) && std::isfinite(moon.Phase);
			if (valid && moon.Intensity > 0.0f && moon.DiscRadius > 0.0f)
			{
				const float groundRatio = Internal::EnvironmentAccess::GetGroundRatio(*source->GetSky());
				const glm::vec3 radiance = SrgbToLinear(glm::max(moon.Color, glm::vec3(0.0f))) * (moon.Intensity * environment.Intensity);
				data.Moon = glm::vec4(-glm::normalize(travel), std::cos(glm::radians(std::min(moon.DiscRadius, 10.0f))));
				data.MoonDisc = glm::vec4(radiance, 6.2831853f * moon.Phase);
				data.SunDisc.w = -std::sqrt(std::max(1.0f - groundRatio * groundRatio, 0.0f));
			}
		}
		if (source->IsProcedural() && environment.Stars)
		{
			const SkyStars& stars = *environment.Stars;
			if (std::isfinite(stars.Intensity) && std::isfinite(stars.Density) && stars.Intensity > 0.0f && stars.Density > 0.0f)
			{
				const float groundRatio = Internal::EnvironmentAccess::GetGroundRatio(*source->GetSky());
				data.Stars = glm::vec4(stars.Intensity * environment.Intensity, std::min(stars.Density, 4.0f),
					-std::sqrt(std::max(1.0f - groundRatio * groundRatio, 0.0f)), 0.0f);
			}
		}
		if (m_SceneVolumeParams.x > 0.5f)
			data.Volume = glm::vec4(1.0f, 1.0f - 0.5f / m_SceneVolumeGrid.z, 0.0f, 0.0f);
		Internal::MaterialAccess::SetVolumetricResources(entry.Sky, m_VolumetricIntegrated, nullptr);
		entry.Sky->SetUniform(data);
		Renderer::Draw(entry.Sky, 3);
		return true;
	}

	uint32_t Renderer3D::GetLocalLightBudget() const
	{
		return std::min(m_Params.Capabilities.MaxLocalLights, k_MaxLocalLights);
	}

	void Renderer3D::SetLightBudgetFade(float band)
	{
		m_Params.Capabilities.LightBudgetFade = std::clamp(FiniteOr(band, 0.0f), 0.0f, 4.0f);
	}

	void Renderer3D::SetDirectionalLight(const glm::vec3& direction, float ambient)
	{
		m_Params.LightDirection = direction;
		m_Params.Ambient = ambient;
	}

	void Renderer3D::ClearSceneLights()
	{
		m_CameraData.AmbientColor = glm::vec4(0.0f);
		m_CameraData.EnvironmentParams = glm::vec4(0.0f);
		m_CameraData.VolumeParams = glm::vec4(0.0f);
		m_CameraData.VolumeGrid = glm::vec4(0.0f);
		m_CameraData.LightCounts = glm::ivec4(0);
		m_LocalLights.clear();
		m_SceneLightSubmitted = false;
		m_DroppedLights = 0;
		m_ShadowLight = -1;
		m_ShadowSourceTangent = 0.0f;
		m_ShadowCasterGroups = 0xFFFFFFFFu;
		m_LastSubmittedLight = {};
		m_ShadowProbes.clear();
		ClearFog();
		ClearVolumetricFog();
		m_FogVolumes.clear();
		m_GIVolumes.clear();
		m_CameraData.GIParams = glm::vec4(0.0f);
		ClearEnvironment();
	}

	void Renderer3D::ResolveSceneLights()
	{
		if (!m_SceneLightSubmitted)
		{
			// The default light's ambient + (1 - ambient) * N·L, as one white light over a white
			// ambient.
			const float ambient = m_Params.Ambient;
			m_CameraData.AmbientColor = glm::vec4(glm::vec3(ambient), 0.0f);
			m_CameraData.DirectionalLights[0] = { glm::vec4(m_Params.LightDirection, 0.0f), glm::vec4(glm::vec3(1.0f - ambient), 0.0f) };
			m_CameraData.LightCounts.x = 1;
		}

		const int directionalCount = m_CameraData.LightCounts.x;
		m_CameraData.LightDirection = directionalCount > 0 ? m_CameraData.DirectionalLights[0].Direction : glm::vec4(m_Params.LightDirection, 0.0f);
		const glm::vec4& ambientColor = m_CameraData.AmbientColor;
		m_CameraData.Ambient = glm::vec4(std::max({ ambientColor.r, ambientColor.g, ambientColor.b }), 0.0f, 0.0f, 0.0f);

		const Frustum frustum = Frustum::FromViewProjection(m_CameraData.ViewProjection);
		const glm::vec4& camera = m_CameraData.CameraPosition;

		m_VisibleLocalLights.clear();
		for (uint32_t index = 0; index < m_LocalLights.size(); ++index)
		{
			LocalLightCandidate& candidate = m_LocalLights[index];
			const glm::vec3 position = glm::vec3(candidate.Data.PositionRange);
			const float range = candidate.Data.PositionRange.w;
			if (!frustum.Intersects(position, range))
				continue;

			// How bright the light looks from the camera: full strength while the camera is inside
			// its range, then falling with the distance from the range's edge. Every light whose
			// range holds the camera scores the same, so Nearness breaks those ties.
			const float distance = camera.w > 0.0f ? glm::distance(glm::vec3(camera), position) : 0.0f;
			const float gap = std::max(distance - range, 0.0f);
			candidate.Score = candidate.Brightness / (1.0f + gap * gap);
			candidate.Nearness = distance / range;
			candidate.Priority = candidate.Score / (1.0f + candidate.Nearness);
			m_VisibleLocalLights.push_back(index);
		}

		const uint32_t visibleCount = static_cast<uint32_t>(m_VisibleLocalLights.size());
		const uint32_t budget = GetLocalLightBudget();
		const float fadeBand = m_Params.Capabilities.LightBudgetFade;
		uint32_t localCount = visibleCount;
		float fadeCutoff = 0.0f;
		if (visibleCount > budget)
		{
			DE_CORE_ASSERT(!m_Params.Capabilities.AssertOnOverflow,
				"Renderer3D: more point and spot lights in view than MaxLocalLights and AssertOnOverflow is set.");

			if (fadeBand > 0.0f)
			{
				// One past the budget, so the first dropped light's priority is known: a drawn light
				// fades out as it nears it, and is dark by the time the two trade places.
				std::partial_sort(m_VisibleLocalLights.begin(), m_VisibleLocalLights.begin() + budget + 1, m_VisibleLocalLights.end(),
					[this](uint32_t a, uint32_t b)
					{
						const float priorityA = m_LocalLights[a].Priority;
						const float priorityB = m_LocalLights[b].Priority;
						if (priorityA != priorityB)
							return priorityA > priorityB;
						return a < b;
					});
				fadeCutoff = m_LocalLights[m_VisibleLocalLights[budget]].Priority;
			}
			else
			{
				std::partial_sort(m_VisibleLocalLights.begin(), m_VisibleLocalLights.begin() + budget, m_VisibleLocalLights.end(),
					[this](uint32_t a, uint32_t b)
					{
						const LocalLightCandidate& lightA = m_LocalLights[a];
						const LocalLightCandidate& lightB = m_LocalLights[b];
						if (lightA.Score != lightB.Score)
							return lightA.Score > lightB.Score;
						if (lightA.Nearness != lightB.Nearness)
							return lightA.Nearness < lightB.Nearness;
						return a < b;
					});
			}

			if (!m_LocalOverflowWarned)
			{
				DE_CORE_WARN("Renderer3D: {} point and spot lights reach the view but MaxLocalLights is {}; the dimmest are dropped. Raise Renderer3DCapabilities.MaxLocalLights (at most {}) or use fewer lights.",
					visibleCount, budget, k_MaxLocalLights);
				m_LocalOverflowWarned = true;
			}

			m_DroppedLights += visibleCount - budget;
			localCount = budget;
		}

		for (uint32_t slot = 0; slot < localCount; ++slot)
		{
			const LocalLightCandidate& candidate = m_LocalLights[m_VisibleLocalLights[slot]];
			LocalLightData& data = m_CameraData.LocalLights[slot];
			data = candidate.Data;
			m_FogVolumeData.LocalScatter[slot / 4][slot % 4] = candidate.VolumetricIntensity;
			if (fadeCutoff > 0.0f)
			{
				const float fade = BudgetFade(candidate.Priority, fadeCutoff, fadeBand);
				data.Color = glm::vec4(glm::vec3(data.Color) * fade, data.Color.w);
				m_Statistics.FadedLights += fade < 1.0f ? 1 : 0;
			}
		}
		m_CameraData.LightCounts.y = static_cast<int>(localCount);
		m_DrawnLocalLights = localCount;

		m_Statistics.DirectionalLights = static_cast<uint32_t>(directionalCount);
		m_Statistics.LocalLights = localCount;
		m_Statistics.CulledLights = static_cast<uint32_t>(m_LocalLights.size()) - visibleCount;
		m_Statistics.DroppedLights = m_DroppedLights;
	}

	void Renderer3D::SubmitMesh(const Mesh* mesh, const glm::mat4& transform, const glm::vec4& color, Material* material, ShadowCasting shadows, uint32_t shadowGroups, float cullDistance, const SurfaceOverride* surface)
	{
		SubmitMeshWithBounds(mesh, transform, color, material, shadows, shadowGroups, cullDistance, surface, nullptr, false);
	}

	bool Internal::Renderer3DAccess::WorldBounds(const Mesh& mesh, const glm::mat4& transform, AABB& bounds)
	{
		const bool bounded = IsAffine(transform);
		bounds = bounded ? ::WorldBounds(mesh, transform) : AABB();
		return bounded;
	}

	void Renderer3D::SubmitMeshWithBounds(const Mesh* mesh, const glm::mat4& transform, const glm::vec4& color, Material* material, ShadowCasting shadows,
		uint32_t shadowGroups, float cullDistance, const SurfaceOverride* surface, const AABB* bounds, bool bounded)
	{
		// The arena layout reserves nothing for an empty mesh, so no pass may draw one.
		if (!m_SceneActive || m_SceneSkipped || !mesh || mesh->GetVertexCount() == 0 || mesh->GetIndexCount() == 0)
			return;
		if (shadows == ShadowCasting::Off)
			shadowGroups = 1;

		// EnqueueBatch's last-key hit, spelled out here because compilers keep the call otherwise.
		Material* batchMaterial = material ? material : m_Material;
		MaterialBatch* batch = m_LastBatch;
		if (batch && BatchKey{ batchMaterial, shadows, shadowGroups } == m_LastBatchKey)
			batchMaterial = m_LastBatchMaterial;
		else
			batch = EnqueueBatch(batchMaterial, shadows, shadowGroups);

		// A mesh bigger than one draw fits no batch at all, so spilling cannot help.
		const Renderer3DCapabilities& caps = m_Params.Capabilities;
		if (mesh->GetVertexCount() > caps.MaxVertices || mesh->GetIndexCount() > caps.MaxIndices)
		{
			// DE_CORE_ASSERT takes a plain message, not a format string — the vert/index
			// counts are in the warn below.
			DE_CORE_ASSERT(!caps.AssertOnOverflow,
				"Renderer3D mesh exceeds a single batch's capacity and AssertOnOverflow is set. Raise Renderer3DCapabilities or submit a smaller mesh.");

			if (!m_MeshOverflowWarned)
			{
				DE_CORE_WARN("Renderer3D mesh exceeds a single batch's capacity ({} verts / {} indices); dropping this mesh. Raise Renderer3DCapabilities.MaxVertices/MaxIndices.",
					caps.MaxVertices, caps.MaxIndices);
				m_MeshOverflowWarned = true;
			}
			++m_Statistics.DroppedMeshes;
			return;
		}

		StaticSubmission& submission = m_StaticSubmissions.emplace_back();
		StaticSubmissionData& data = m_StaticSubmissionData.emplace_back(transform, color, batchMaterial, cullDistance);
		submission.Mesh = mesh;
		submission.Shadows = shadows;
		submission.ShadowGroups = shadowGroups;
		if (bounds)
		{
			submission.Bounds = *bounds;
			submission.Bounded = bounded;
			data.BoundsGiven = true;
		}
		if (surface && shadows != ShadowCasting::ShadowsOnly && IsLitShader(batchMaterial->GetShader()))
		{
			data.Object = static_cast<uint32_t>(m_ObjectRecords.size());
			ObjectRecord& record = m_ObjectRecords.emplace_back();
			FillObjectRecord(*surface, record.Emissive, record.Surface);
			++m_Statistics.SurfaceOverrides;
		}
		if (batch->Translucent)
		{
			// Its place in the translucent list keeps its submission order among the skinned ones.
			data.Translucent = static_cast<int32_t>(m_TranslucentSubmissions.size());
			TranslucentSubmission& translucent = m_TranslucentSubmissions.emplace_back();
			translucent.Material = batchMaterial;
			translucent.Static = static_cast<int32_t>(m_StaticSubmissions.size() - 1);
			translucent.VertexCount = mesh->GetVertexCount();
			translucent.IndexCount = mesh->GetIndexCount();
			translucent.Shadows = shadows;
			translucent.ShadowGroups = shadowGroups;
		}
		else
		{
			submission.Batch = batch;
		}

		++m_Statistics.SubmittedMeshes;
	}

	Renderer3D::MaterialBatch* Renderer3D::EnqueueBatch(Material*& material, ShadowCasting shadows, uint32_t shadowGroups)
	{
		if (!material)
			material = m_Material;
		const BatchKey key{ material, shadows, shadowGroups };
		// SubmitMeshWithBounds repeats this hit path inline; keep the two in step.
		if (m_LastBatch && key == m_LastBatchKey)
		{
			material = m_LastBatchMaterial;
			return m_LastBatch;
		}
		MaterialBatch* batch = &m_Batches[key];
		if (!batch->Enqueued)
		{
			// A skinned shader can't draw the static vertex stream, and no skin block is bound here.
			const Shader* shader = material->GetShader();
			batch->Enqueued = true;
			batch->SkinnedOnly = material != m_Material && IsSkinningShader(shader);
			batch->Translucent = !batch->SkinnedOnly && shadows != ShadowCasting::ShadowsOnly && material->IsTranslucent();
			if (!batch->SkinnedOnly && !batch->Translucent)
				m_DrawOrder.push_back(BatchKey{ material, shadows, shadowGroups });
			else if (batch->SkinnedOnly && !m_SkinnedOnlyWarned)
			{
				const std::string& name = material->GetParams().DebugName;
				DE_CORE_WARN("Renderer3D: material '{}' has a skinned shader, so the static meshes given it draw with the default material.", name.empty() ? "<unnamed>" : name.c_str());
				m_SkinnedOnlyWarned = true;
			}
		}
		if (batch->SkinnedOnly)
		{
			material = m_Material;
			batch = &m_Batches[BatchKey{ m_Material, shadows, shadowGroups }];
			if (!batch->Enqueued)
			{
				batch->Enqueued = true;
				m_DrawOrder.push_back(BatchKey{ m_Material, shadows, shadowGroups });
			}
		}
		batch->Material = material;
		m_LastBatchKey = key;
		m_LastBatch = batch;
		m_LastBatchMaterial = material;
		return batch;
	}

	void Renderer3D::TransformVertices(const Mesh& mesh, const glm::mat4& transform, const glm::vec4& color, uint32_t object, Vertex* out)
	{
		// Normals need the inverse-transpose so non-uniform scale (stretched walls)
		// doesn't skew them; positions just use the model matrix.
		const glm::mat3 normalMatrix = glm::inverseTranspose(glm::mat3(transform));
		const PointTransform place(transform);
		for (const MeshVertex& v : mesh.GetVertices())
		{
			out->Position = place(v.Position);
			out->Normal = normalMatrix * v.Normal;
			out->Color = color;
			out->TexCoord = v.TexCoord;
			out->ObjectIndex = object;
			++out;
		}
	}

	std::shared_ptr<StaticBatch> Renderer3D::CreateStaticBatch(const StaticBatchParams& params)
	{
		DE_CORE_ASSERT(m_StaticShared, "Renderer3D::CreateStaticBatch after Shutdown.");
		auto data = std::make_unique<Internal::StaticBatchData>();
		data->Shared = m_StaticShared;
		data->Id = ++m_StaticShared->BatchCount;
		data->CellSize = std::isfinite(params.CellSize) && params.CellSize > 0.0f ? params.CellSize : 32.0f;
		return std::shared_ptr<StaticBatch>(new StaticBatch(std::move(data)));
	}

	bool Renderer3D::OwnsStaticBatch(const StaticBatch& batch) const
	{
		return m_StaticShared && batch.m_Data->Shared == m_StaticShared;
	}

	bool Renderer3D::BakesLoose(const StaticMesh& mesh) const
	{
		const Material* material = mesh.Material ? mesh.Material : m_Material;
		const Shader* shader = material->GetShader();
		const Renderer3DCapabilities& caps = m_Params.Capabilities;
		return (material != m_Material && IsSkinningShader(shader)) ||
			(mesh.Shadows != ShadowCasting::ShadowsOnly && material->IsTranslucent()) || ForcesInstancing(material) ||
			mesh.Mesh->GetVertexCount() > caps.MaxVertices || mesh.Mesh->GetIndexCount() > caps.MaxIndices || !IsAffine(mesh.Transform);
	}

	void Renderer3D::SubmitStaticBatch(StaticBatch& batch)
	{
		if (!m_SceneActive || m_SceneSkipped)
			return;
		if (!OwnsStaticBatch(batch))
		{
			if (!m_StaticOwnerWarned)
			{
				DE_CORE_WARN("Renderer3D: a static batch was submitted to a renderer that didn't make it; it is not drawn.");
				m_StaticOwnerWarned = true;
			}
			return;
		}

		DE_PROFILE_SCOPE("Renderer3D::SubmitStaticBatch");
		Internal::StaticBatchData& data = *batch.m_Data;
		PrepareStaticBatch(data);

		for (const Internal::StaticCell& cell : data.Cells)
		{
			for (const Internal::StaticCellRange& range : cell.Ranges)
			{
				Material* material = range.Material;
				EnqueueBatch(material, range.Shadows, range.ShadowGroups);
				m_Statistics.SubmittedMeshes += range.Meshes;
				m_Statistics.StaticMeshes += range.Meshes;
				m_Statistics.SurfaceOverrides += range.Surfaces;
			}
		}
		for (const StaticMeshId id : data.Loose)
		{
			const StaticMesh& mesh = data.Entries[id].Desc;
			SubmitMesh(mesh.Mesh, mesh.Transform, mesh.Color, mesh.Material, mesh.Shadows, mesh.ShadowGroups, 0.0f, mesh.Surface ? &*mesh.Surface : nullptr);
		}
		m_SceneStaticBatches.push_back(batch.shared_from_this());
	}

	void Renderer3D::PrepareStaticBatch(Internal::StaticBatchData& data)
	{
		data.LastBaked.clear();

		// A hot-reloaded mesh keeps its address and gets a new id.
		if (data.MeshRevision != Mesh::GetReinitializeCount())
		{
			data.MeshRevision = Mesh::GetReinitializeCount();
			for (StaticMeshId id = 0; id < data.Entries.size(); ++id)
			{
				const Internal::StaticBatchEntry& entry = data.Entries[id];
				if (entry.Live && !entry.Queued && entry.Desc.Mesh && entry.Desc.Mesh->GetId() != entry.MeshId)
				{
					data.Detach(id);
					data.MarkPending(id);
				}
			}
		}

		for (const StaticMeshId id : data.Pending)
		{
			Internal::StaticBatchEntry& entry = data.Entries[id];
			if (!entry.Queued)
				continue;
			entry.Queued = false;
			if (!entry.Live || !entry.Desc.Mesh)
				continue;

			const StaticMesh& mesh = entry.Desc;
			entry.MeshId = mesh.Mesh->GetId();
			if (mesh.Mesh->GetVertexCount() == 0 || mesh.Mesh->GetIndexCount() == 0)
				continue;

			glm::vec3 centre(0.0f);
			const bool loose = BakesLoose(mesh);
			if (!loose)
				centre = WorldBounds(*mesh.Mesh, mesh.Transform).GetCenter() / data.CellSize;
			if (loose || !IsFinite(centre) || glm::any(glm::greaterThan(glm::abs(centre), glm::vec3(1e9f))))
			{
				entry.Loose = true;
				data.Loose.push_back(id);
				continue;
			}

			const glm::ivec3 coord(glm::floor(centre));
			const uint32_t slot = data.FreeCells.empty() ? static_cast<uint32_t>(data.Cells.size()) : data.FreeCells.back();
			const auto [it, inserted] = data.CellLookup.try_emplace(coord, slot);
			if (inserted)
			{
				if (slot == data.Cells.size())
					data.Cells.emplace_back();
				else
					data.FreeCells.pop_back();
				data.Cells[slot] = {};
				data.Cells[slot].Coord = coord;
			}
			Internal::StaticCell& cell = data.Cells[it->second];
			cell.Members.insert(std::lower_bound(cell.Members.begin(), cell.Members.end(), id), id);
			cell.Dirty = true;
			entry.Cell = it->second;
		}
		data.Pending.clear();

		data.OccupiedCells = 0;
		for (uint32_t slot = 0; slot < data.Cells.size(); ++slot)
		{
			Internal::StaticCell& cell = data.Cells[slot];
			if (!cell.Dirty)
			{
				data.OccupiedCells += cell.Members.empty() ? 0 : 1;
				continue;
			}
			BakeStaticCell(data, cell);
			if (cell.Members.empty())
			{
				data.CellLookup.erase(cell.Coord);
				data.FreeCells.push_back(slot);
				continue;
			}
			++data.OccupiedCells;
		}
	}

	void Renderer3D::BakeStaticCell(Internal::StaticBatchData& data, Internal::StaticCell& cell)
	{
		DE_PROFILE_SCOPE("Renderer3D::BakeStaticCell");
		Internal::StaticBatchShared& shared = *data.Shared;
		const uint64_t frame = Renderer::GetFrameIndex();
		for (GraphicsBuffer* buffer : { cell.VertexBuffer, cell.IndexBuffer })
		{
			if (buffer)
				m_RetiredArenaBuffers.emplace_back(buffer, frame);
		}
		cell.VertexBuffer = nullptr;
		cell.IndexBuffer = nullptr;
		shared.Release(cell.RecordStart, cell.RecordCount);
		cell.RecordStart = 0;
		cell.RecordCount = 0;
		cell.Ranges.clear();
		cell.Dirty = false;
		cell.BakeSerial = ++data.BakeCount;
		data.LastBaked.push_back(cell.Coord);
		++m_Statistics.StaticCellsBaked;
		if (cell.Members.empty())
			return;

		struct Group
		{
			Material* Material = nullptr;
			ShadowCasting Shadows = ShadowCasting::On;
			uint32_t ShadowGroups = 1;
			std::vector<StaticMeshId> Members;
		};
		std::vector<Group> groups;
		uint64_t vertexTotal = 0;
		uint64_t indexTotal = 0;
		uint32_t records = 0;
		for (const StaticMeshId id : cell.Members)
		{
			const StaticMesh& mesh = data.Entries[id].Desc;
			Material* material = mesh.Material ? mesh.Material : m_Material;
			const uint32_t shadowGroups = mesh.Shadows == ShadowCasting::Off ? 1u : mesh.ShadowGroups;
			auto group = std::find_if(groups.begin(), groups.end(), [&](const Group& g) { return g.Material == material && g.Shadows == mesh.Shadows && g.ShadowGroups == shadowGroups; });
			if (group == groups.end())
				group = groups.insert(groups.end(), Group{ material, mesh.Shadows, shadowGroups, {} });
			group->Members.push_back(id);
			vertexTotal += mesh.Mesh->GetVertexCount();
			indexTotal += mesh.Mesh->GetIndexCount();
			if (mesh.Surface && mesh.Shadows != ShadowCasting::ShadowsOnly && IsLitShader(material->GetShader()))
				++records;
		}

		cell.RecordStart = shared.Allocate(records);
		cell.RecordCount = records;
		if (records > 0)
			++shared.Revision;

		std::vector<Vertex> vertices(vertexTotal);
		std::vector<uint32_t> indices(indexTotal);
		const Renderer3DCapabilities& caps = m_Params.Capabilities;
		uint32_t vertexCursor = 0;
		uint32_t indexCursor = 0;
		uint32_t record = cell.RecordStart;
		for (const Group& group : groups)
		{
			const bool lit = IsLitShader(group.Material->GetShader());
			Internal::StaticCellRange* range = nullptr;
			uint32_t rangeVertices = 0;
			for (const StaticMeshId id : group.Members)
			{
				const StaticMesh& mesh = data.Entries[id].Desc;
				const uint32_t vertexCount = mesh.Mesh->GetVertexCount();
				const uint32_t indexCount = mesh.Mesh->GetIndexCount();
				if (!range || rangeVertices + vertexCount > caps.MaxVertices || range->IndexCount + indexCount > caps.MaxIndices)
				{
					range = &cell.Ranges.emplace_back();
					range->Material = group.Material;
					range->Shadows = group.Shadows;
					range->ShadowGroups = group.ShadowGroups;
					range->FirstIndex = indexCursor;
					range->CasterMin = glm::vec3(std::numeric_limits<float>::max());
					range->CasterMax = glm::vec3(std::numeric_limits<float>::lowest());
					rangeVertices = 0;
				}

				uint32_t object = 0;
				if (mesh.Surface && mesh.Shadows != ShadowCasting::ShadowsOnly && lit)
				{
					object = record++;
					Internal::StaticObjectRecord& baked = shared.Records[object];
					FillObjectRecord(*mesh.Surface, baked.Emissive, baked.Surface);
					++range->Surfaces;
				}

				Vertex* out = vertices.data() + vertexCursor;
				TransformVertices(*mesh.Mesh, mesh.Transform, mesh.Color, object, out);
				if (group.Shadows != ShadowCasting::Off)
				{
					for (uint32_t i = 0; i < vertexCount; ++i)
					{
						range->CasterMin = glm::min(range->CasterMin, out[i].Position);
						range->CasterMax = glm::max(range->CasterMax, out[i].Position);
					}
				}
				const AABB bounds = WorldBounds(*mesh.Mesh, mesh.Transform);
				range->Bounds = range->Meshes == 0 ? bounds : AABB(glm::min(range->Bounds.Min, bounds.Min), glm::max(range->Bounds.Max, bounds.Max));

				uint32_t* indexOut = indices.data() + indexCursor;
				for (const uint32_t index : mesh.Mesh->GetIndices())
					*indexOut++ = index + vertexCursor;
				vertexCursor += vertexCount;
				indexCursor += indexCount;
				rangeVertices += vertexCount;
				range->IndexCount += indexCount;
				++range->Meshes;
			}
		}

		// BufferUpload::Deferred: written in the frame's command list, ahead of the draws that read it.
		cell.VertexBuffer = GraphicsBuffer::CreateVertexBuffer(sizeof(Vertex) * vertices.size(), nullptr, BufferUpload::Deferred, "Renderer3D_StaticCellVB");
		cell.IndexBuffer = GraphicsBuffer::CreateIndexBuffer(sizeof(uint32_t) * indices.size(), IndexFormat::Uint32, nullptr, BufferUpload::Deferred, "Renderer3D_StaticCellIB");
		Renderer::Upload(cell.VertexBuffer, vertices.data(), sizeof(Vertex) * vertices.size());
		Renderer::Upload(cell.IndexBuffer, indices.data(), sizeof(uint32_t) * indices.size());
	}

	void Renderer3D::LayoutStaticBatches(bool shadows)
	{
		m_StaticShadowDraws.clear();
		if (m_SceneStaticBatches.empty())
			return;

		DE_PROFILE_SCOPE("Renderer3D::LayoutStaticBatches");
		const bool culling = m_CullingEnabled;
		for (const std::shared_ptr<StaticBatch>& batch : m_SceneStaticBatches)
		{
			const Internal::StaticBatchData& batchData = *batch->m_Data;
			for (uint32_t cellIndex = 0; cellIndex < batchData.Cells.size(); ++cellIndex)
			{
				const Internal::StaticCell& cell = batchData.Cells[cellIndex];
				for (uint32_t rangeIndex = 0; rangeIndex < cell.Ranges.size(); ++rangeIndex)
				{
					const Internal::StaticCellRange& range = cell.Ranges[rangeIndex];
					// A shader reloaded into a skinned one redirects the key to the default material, leaving
					// this key's slot from an earlier scene.
					const BatchKey key{ range.Material, range.Shadows, range.ShadowGroups };
					const MaterialBatch& materialBatch = m_Batches[key];
					if (!materialBatch.Enqueued || materialBatch.SkinnedOnly || materialBatch.Translucent || !materialBatch.Usable)
						continue;

					ChunkDraw draw{ key, range.FirstIndex, range.IndexCount };
					draw.VertexBuffer = cell.VertexBuffer;
					draw.IndexBuffer = cell.IndexBuffer;
					draw.Bounds = range.Bounds;
					draw.Bounded = true;
					const bool casts = shadows && range.Shadows != ShadowCasting::Off;
					auto recordCaster = [&]()
					{
						if (!m_ShadowCacheEnabled)
							return;
						uint64_t key = Internal::ShadowCombine(batchData.Id, (static_cast<uint64_t>(cellIndex) << 32) | rangeIndex);
						key = Internal::ShadowCombine(key, cell.BakeSerial);
						AddShadowCaster(range.Bounds, true, range.ShadowGroups, Internal::ShadowCombine(key, range.ShadowGroups));
					};
					auto castIfReached = [&]()
					{
						if (!culling || ReachesShadowView(range.Bounds, range.ShadowGroups))
						{
							recordCaster();
							ChunkDraw caster = draw;
							caster.Key = BatchKey{ nullptr, ShadowCasting::ShadowsOnly, range.ShadowGroups };
							m_StaticShadowDraws.push_back(caster);
							m_Statistics.ShadowCasters += range.Meshes;
						}
						else
						{
							m_Statistics.CulledCasters += range.Meshes;
						}
					};

					if (range.Shadows == ShadowCasting::ShadowsOnly)
					{
						if (casts)
							castIfReached();
						continue;
					}
					if (!culling || CameraSees(range.Bounds, range.Material))
					{
						m_DrawSlots[materialBatch.Slot].StaticDraws.push_back(draw);
						if (casts)
						{
							recordCaster();
						}
						else if (range.Shadows == ShadowCasting::Off && RecordsShadowReceivers() && IsShadowReceiverMaterial(materialBatch.Material))
						{
							uint64_t key = Internal::ShadowCombine(batchData.Id, (static_cast<uint64_t>(cellIndex) << 32) | rangeIndex);
							key = Internal::ShadowCombine(key, cell.BakeSerial);
							AddShadowCaster(range.Bounds, true, ~0u, Internal::ShadowCombine(key, 0), true);
						}
						m_Statistics.ShadowCasters += casts ? range.Meshes : 0;
						continue;
					}
					m_Statistics.CulledMeshes += range.Meshes;
					if (casts)
						castIfReached();
				}
			}
		}
	}

	void Renderer3D::SetShadowSettings(const Renderer3DShadowSettings& settings)
	{
		Renderer3DShadowSettings clamped = settings;
		clamped.AtlasSize = FloorPowerOfTwo(std::clamp(settings.AtlasSize, 2048u, 8192u));
		clamped.CascadeCount = std::clamp(settings.CascadeCount, 1u, k_MaxShadowCascades);
		clamped.CascadeResolution = FloorPowerOfTwo(std::clamp(settings.CascadeResolution, 64u, clamped.AtlasSize / 2));
		clamped.MaxDistance = std::max(FiniteOr(settings.MaxDistance, 60.0f), 0.01f);
		clamped.SplitLambda = std::clamp(FiniteOr(settings.SplitLambda, 0.75f), 0.0f, 1.0f);
		clamped.CascadeBlend = std::clamp(FiniteOr(settings.CascadeBlend, 0.1f), 0.0f, 0.5f);
		clamped.SlopeBias = std::max(FiniteOr(settings.SlopeBias, 2.0f), 0.0f);
		clamped.NormalBias = std::max(FiniteOr(settings.NormalBias, 1.5f), 0.0f);
		clamped.LocalShadowResolution = FloorPowerOfTwo(std::clamp(settings.LocalShadowResolution, 128u, clamped.AtlasSize / 2));
		clamped.CascadeUpdateInterval = std::clamp(settings.CascadeUpdateInterval, 1u, k_MaxCascadeUpdateInterval);
		if (static_cast<uint32_t>(settings.Filter) > static_cast<uint32_t>(ShadowFilter::Hard))
			clamped.Filter = ShadowFilter::PCF;
		if (static_cast<uint32_t>(settings.SoftQuality) > static_cast<uint32_t>(ShadowSoftQuality::High))
			clamped.SoftQuality = ShadowSoftQuality::Medium;
		clamped.MaxPenumbraRadius = std::clamp(FiniteOr(settings.MaxPenumbraRadius, 0.5f), 0.01f, 4.0f);

		// The biases are baked into the shadow pipelines.
		const bool biasChanged = clamped.DepthBias != m_Params.Shadows.DepthBias || clamped.SlopeBias != m_Params.Shadows.SlopeBias;
		const Renderer3DShadowSettings& old = m_Params.Shadows;
		// A setting not compared here only reaches the lit shader (NormalBias, the filter and the debug tints) or, for the
		// update interval, only decides which scenes redraw a cascade. The filter also sets a local light's guard band,
		// which its tiles' keys see.
		const bool tilesChanged = clamped.AtlasSize != old.AtlasSize || clamped.CascadeCount != old.CascadeCount ||
			clamped.CascadeResolution != old.CascadeResolution || clamped.MaxDistance != old.MaxDistance || clamped.SplitLambda != old.SplitLambda ||
			clamped.CascadeBlend != old.CascadeBlend || clamped.DepthBias != old.DepthBias || clamped.SlopeBias != old.SlopeBias ||
			clamped.LocalShadowResolution != old.LocalShadowResolution;
		m_Params.Shadows = clamped;
		if (tilesChanged)
			InvalidateShadowCache();
		if (biasChanged)
			DestroyShadowMaterials();
		if (m_ShadowAtlas && m_ShadowAtlas->GetWidth() != clamped.AtlasSize)
			m_ShadowAtlas->Resize(clamped.AtlasSize, clamped.AtlasSize);
	}

	void Renderer3D::InvalidateShadowCache()
	{
		++m_ShadowCacheEpoch;
		if (m_ShadowTileCache)
			m_ShadowTileCache->Reset();
	}

	void Renderer3D::EnsureShadowResources()
	{
		if (!m_ShadowAtlas)
		{
			m_ShadowAtlas = Framebuffer::Create(FramebufferParams()
				.SetDebugName("Renderer3D_ShadowAtlas")
				.SetWidth(static_cast<int32_t>(m_Params.Shadows.AtlasSize))
				.SetHeight(static_cast<int32_t>(m_Params.Shadows.AtlasSize))
				.SetDepthSampleable(true));
			m_ShadowTileCache = std::make_unique<Internal::ShadowTileCache>();
			++m_ShadowCacheEpoch;

			m_ShadowViewsBuffer = GraphicsBuffer::Create(GraphicsBufferParams()
				.SetDebugName("Renderer3D_ShadowViews")
				.SetByteSize(sizeof(ShadowViews))
				.SetType(BufferType::UniformBuffer)
				.SetIsVolatile(true)
				.SetUpload(BufferUpload::Deferred)
				.SetMaxWritesPerFrame(k_MaxScenesPerFrame));

			m_ShadowShader = Internal::CreateEngineShader(ShaderParams().SetName("Renderer3DShadow"), "Renderer3D_Shadow.glsl");
			Internal::WatchUnmanagedShader(m_ShadowShader);
		}
	}

	Material* Renderer3D::GetShadowMaterial(ShadowVariant variant, uint32_t shadowGroups, ShadowPass pass)
	{
		const bool skinned = variant == ShadowVariant::Skinned;
		const bool instanced = variant == ShadowVariant::Instanced;
		const size_t index = static_cast<size_t>(variant);
		std::unordered_map<uint32_t, Material*>& materials = pass != ShadowPass::Atlas
			? m_ShadowLayerMaterials[pass == ShadowPass::Layer ? 1 : 0][index]
			: (skinned ? m_SkinnedShadowMaterials : instanced ? m_InstancedShadowMaterials : m_ShadowMaterials);
		Material*& material = materials[shadowGroups];
		if (!material)
		{
			constexpr const char* names[3][3] = {
				{ "Renderer3D_Shadow", "Renderer3D_SkinnedShadow", "Renderer3D_InstancedShadow" },
				{ "Renderer3D_ShadowLayerFar", "Renderer3D_SkinnedShadowLayerFar", "Renderer3D_InstancedShadowLayerFar" },
				{ "Renderer3D_ShadowLayer", "Renderer3D_SkinnedShadowLayer", "Renderer3D_InstancedShadowLayer" } };
			Shader* shader = pass != ShadowPass::Atlas ? m_ShadowLayerShaders[pass == ShadowPass::Layer ? 1 : 0][index]
				: skinned ? m_SkinnedShadowShader : instanced ? m_InstancedShadowShader : m_ShadowShader;
			material = Material::Create(MaterialParams()
				.SetDebugName(names[static_cast<size_t>(pass)][index])
				.SetShader(shader)
				.SetCullMode(CullMode::None)
				.SetBlendMode(BlendMode::Opaque)
				.SetDepthCompare(pass == ShadowPass::Atlas ? DepthCompare::Less : DepthCompare::Greater)
				.SetDepthBias(m_Params.Shadows.DepthBias, m_Params.Shadows.SlopeBias));
			material->SetUniform(glm::uvec4(shadowGroups, 0u, 0u, 0u));
		}
		Internal::MaterialAccess::SetSceneUniformBuffer(material, m_ShadowViewsBuffer);
		if (skinned)
			Internal::MaterialAccess::SetSkinPaletteBuffer(material, m_SkinPaletteBuffer);
		if (instanced)
			Internal::MaterialAccess::SetInstanceBuffers(material, m_InstanceBuffer, m_InstanceDrawBuffer);
		if (pass == ShadowPass::Layer)
			Internal::MaterialAccess::SetShadowResources(material, nullptr, m_ShadowAtlas->GetDepthAttachment(), nullptr, m_ShadowLayerFar->GetDepthAttachment());
		return material;
	}

	uint64_t Renderer3D::ShadowLayerGenerations() const
	{
		uint64_t generations = Internal::ShadowCombine(0x4C41594552ull, m_ShadowLayerClearShader ? m_ShadowLayerClearShader->GetGeneration() : 0);
		for (const auto& shaders : m_ShadowLayerShaders)
		{
			for (const Shader* shader : shaders)
				generations = Internal::ShadowCombine(generations, shader ? shader->GetGeneration() : 0);
		}
		return generations;
	}

	// The layer's shaders are made all at once the first time it is wanted, so their generations, which a cascade's key
	// holds, don't change again on the scene after.
	bool Renderer3D::ShadowLayerWanted()
	{
		const Renderer3DShadowSettings& settings = m_Params.Shadows;
		if (m_ShadowLight < 0 || settings.Filter != ShadowFilter::PCSS || m_ShadowSourceTangent <= 0.0f || !settings.SecondDepthLayer || !m_ShadowLayerEnabled)
			return false;
		if (!m_ShadowLayerClearShader)
		{
			m_ShadowLayerClearShader = Internal::CreateEngineShader(ShaderParams().SetName("Renderer3DShadowLayerClear").AddDefine("DE_SHADOW_CLEAR"), "Renderer3D_ShadowLayer.glsl");
			Internal::WatchUnmanagedShader(m_ShadowLayerClearShader);
			constexpr const char* variants[3] = { nullptr, "DE_SKINNED", "DE_INSTANCED" };
			for (size_t pass = 0; pass < 2; ++pass)
			{
				for (size_t variant = 0; variant < 3; ++variant)
				{
					ShaderParams params = ShaderParams().SetName(pass == 0 ? "Renderer3DShadowLayerFar" : "Renderer3DShadowLayer");
					if (pass == 0)
						params.AddDefine("DE_SHADOW_LAYER_FAR");
					if (variants[variant])
						params.AddDefine(variants[variant]);
					Shader*& shader = m_ShadowLayerShaders[pass][variant];
					shader = Internal::CreateEngineShader(params, "Renderer3D_ShadowLayer.glsl");
					Internal::WatchUnmanagedShader(shader);
				}
			}
		}
		if (m_ShadowLayerBroken && ShadowLayerGenerations() != m_ShadowLayerBrokenGenerations)
			m_ShadowLayerBroken = false;
		return !m_ShadowLayerBroken;
	}

	void Renderer3D::DestroyShadowMaterials()
	{
		InvalidateShadowCache();
		for (auto& [groups, material] : m_ShadowMaterials)
			DestroyAndDelete(material);
		for (auto& [groups, material] : m_SkinnedShadowMaterials)
			DestroyAndDelete(material);
		for (auto& [groups, material] : m_InstancedShadowMaterials)
			DestroyAndDelete(material);
		m_ShadowMaterials.clear();
		m_SkinnedShadowMaterials.clear();
		m_InstancedShadowMaterials.clear();
		for (auto& passMaterials : m_ShadowLayerMaterials)
		{
			for (auto& materials : passMaterials)
			{
				for (auto& [groups, material] : materials)
					DestroyAndDelete(material);
				materials.clear();
			}
		}
	}

	bool Renderer3D::PrepareShadows()
	{
		m_ShadowData = ShadowData();
		m_ShadowViewCount = 0;
		m_ShadowLayerSeed = 0;
		if (!m_HasCasters)
			return false;
		if (!GraphicsContext::Get().SupportsClipDistance())
		{
			if (!m_NoClipDistanceWarned)
			{
				DE_CORE_WARN("Renderer3D: this GPU has no shaderClipDistance, which the shadow pass needs to keep each view inside its atlas tile; shadows are off.");
				m_NoClipDistanceWarned = true;
			}
			return false;
		}

		const Renderer3DShadowSettings& settings = m_Params.Shadows;
		Internal::ShadowAtlasAllocator allocator(settings.AtlasSize);
		m_CascadeInterval = 1;
		m_CascadeReused.fill(false);
		m_ShadowLayerSeed = ShadowLayerWanted() ? Internal::ShadowCombine(ShadowLayerGenerations(), 1) : 0;
		const bool cascades = m_ShadowLight >= 0 && PrepareCascades(allocator);
		PrepareLocalShadows(allocator);
		if (m_ShadowViewCount == 0)
			return false;

		// The buddy allocator places the cascades first, inside the atlas's top-left square of their side; the layer
		// holds that square texel for texel.
		const uint32_t cascadeCount = cascades ? static_cast<uint32_t>(m_ShadowData.ShadowCounts.x) : 0u;
		const uint32_t layerSide = settings.CascadeCount == 1 ? settings.CascadeResolution : settings.CascadeResolution * 2;
		for (uint32_t view = 0; view < cascadeCount; ++view)
		{
			const ShadowViewRect& rect = m_ShadowViewRects[view];
			if (rect.Corner.x + rect.Size > layerSide || rect.Corner.y + rect.Size > layerSide)
				m_ShadowLayerSeed = 0;
		}
		if (cascadeCount == 0)
			m_ShadowLayerSeed = 0;
		m_ShadowLayerScale = settings.AtlasSize / layerSide;

		m_ShadowData.ShadowCounts.z = (cascades && settings.DebugCascades ? 1 : 0) | (cascades && settings.DebugPenumbra ? 2 : 0);
		if (m_ShadowLayerSeed != 0)
			m_ShadowData.ShadowCounts.z |= 4;
		m_ShadowData.ShadowFilterParams = glm::vec4(static_cast<float>(settings.Filter), static_cast<float>(settings.SoftQuality),
			settings.MaxPenumbraRadius, cascades ? m_ShadowSourceTangent : 0.0f);
		m_ShadowData.ShadowParams.y = settings.NormalBias;
		m_ShadowData.ShadowParams.z = 1.0f / static_cast<float>(settings.AtlasSize);
		m_Statistics.ShadowViews = m_ShadowViewCount;
		EnsureShadowResources();
		if (m_ShadowLayerSeed != 0)
		{
			for (auto [target, name] : { std::pair{ &m_ShadowLayerFar, "Renderer3D_ShadowLayerFar" }, std::pair{ &m_ShadowLayer, "Renderer3D_ShadowLayer" } })
			{
				if (!*target)
				{
					*target = Framebuffer::Create(FramebufferParams()
						.SetDebugName(name)
						.SetWidth(static_cast<int32_t>(layerSide))
						.SetHeight(static_cast<int32_t>(layerSide))
						.SetDepthSampleable(true));
				}
				else if ((*target)->GetWidth() != layerSide)
				{
					(*target)->Resize(layerSide, layerSide);
				}
			}
			if (!m_ShadowLayerFar || !m_ShadowLayerFar->GetDepthAttachment() || !m_ShadowLayer || !m_ShadowLayer->GetDepthAttachment())
			{
				DE_CORE_WARN("Renderer3D: could not make the second shadow depth layer ({0} x {0} D32, twice); PCSS reads one layer.", layerSide);
				DestroyAndDelete(m_ShadowLayerFar);
				DestroyAndDelete(m_ShadowLayer);
				m_ShadowLayerSeed = 0;
				m_ShadowData.ShadowCounts.z &= ~4;
				m_ShadowLayerBroken = true;
				m_ShadowLayerBrokenGenerations = ShadowLayerGenerations();
			}
		}
		return true;
	}

	void Renderer3D::AddShadowTile(const glm::mat4& viewProjection, const glm::uvec2& corner, uint32_t size, const glm::vec4& params, uint32_t casterGroups)
	{
		const float atlasSize = static_cast<float>(m_Params.Shadows.AtlasSize);
		const float half = static_cast<float>(size) * 0.5f;
		const float tileScale = static_cast<float>(size) / atlasSize;
		const glm::vec2 tileCenter(
			(static_cast<float>(corner.x) + half) / atlasSize * 2.0f - 1.0f,
			1.0f - (static_cast<float>(corner.y) + half) / atlasSize * 2.0f);

		m_ShadowViews.Views[m_ShadowViewCount] = { viewProjection, glm::vec4(tileCenter, tileScale, tileScale), glm::uvec4(casterGroups, 0u, 0u, 0u) };
		m_ShadowViewRects[m_ShadowViewCount] = { corner, size };
		m_ShadowData.Tiles[m_ShadowViewCount] = { viewProjection,
			glm::vec4(static_cast<float>(corner.x) / atlasSize, static_cast<float>(corner.y) / atlasSize, tileScale, tileScale), params };
		++m_ShadowViewCount;
	}

	bool Renderer3D::PrepareCascades(Internal::ShadowAtlasAllocator& allocator)
	{
		const Renderer3DShadowSettings& settings = m_Params.Shadows;
		const glm::mat4 inverse = glm::inverse(m_CameraData.ViewProjection);
		auto unproject = [&inverse](float x, float y, float z)
		{
			const glm::vec4 point = inverse * glm::vec4(x, y, z, 1.0f);
			return glm::vec3(point) / point.w;
		};

		// The view's frustum corner rays, near (z = 0) to far (z = 1).
		const glm::vec2 cornersXY[4] = { { -1.0f, -1.0f }, { 1.0f, -1.0f }, { 1.0f, 1.0f }, { -1.0f, 1.0f } };
		glm::vec3 nearCorners[4], farCorners[4];
		for (int i = 0; i < 4; ++i)
		{
			nearCorners[i] = unproject(cornersXY[i].x, cornersXY[i].y, 0.0f);
			farCorners[i] = unproject(cornersXY[i].x, cornersXY[i].y, 1.0f);
		}
		const glm::vec3 nearCenter = unproject(0.0f, 0.0f, 0.0f);
		const glm::vec3 farCenter = unproject(0.0f, 0.0f, 1.0f);
		if (!IsFinite(nearCenter) || !IsFinite(farCenter) || glm::length(farCenter - nearCenter) < 1e-6f)
			return false;

		const bool perspective = m_CameraData.CameraPosition.w > 0.5f;
		const glm::vec3 forward = glm::normalize(farCenter - nearCenter);
		const glm::vec3 origin = perspective ? glm::vec3(m_CameraData.CameraPosition) : nearCenter;
		const float nearDepth = std::max(glm::dot(nearCenter - origin, forward), 0.0f);
		const float farDepth = std::min(glm::dot(farCenter - origin, forward), settings.MaxDistance);
		if (farDepth <= nearDepth)
			return false;

		const glm::vec3 lightDirection = glm::normalize(glm::vec3(m_CameraData.DirectionalLights[m_ShadowLight].Direction));
		if (!IsFinite(lightDirection))
			return false;

		const uint32_t cascadeCount = perspective ? settings.CascadeCount : 1u;
		const uint32_t resolution = settings.CascadeResolution;

		const uint32_t interval = std::clamp(m_ShadowCascadeInterval != 0 ? m_ShadowCascadeInterval : settings.CascadeUpdateInterval, 1u, k_MaxCascadeUpdateInterval);
		m_CascadeInterval = interval;
		const uint64_t frame = Renderer::GetFrameIndex();
		std::array<CascadeStore, k_MaxShadowCascades>* stores = nullptr;
		if (interval > 1)
		{
			const size_t table = std::min<size_t>(m_SceneOfFrame, k_MaxScenesPerFrame - 1);
			if (m_CascadeStores.size() <= table)
				m_CascadeStores.resize(table + 1);
			stores = &m_CascadeStores[table];
		}

		// A point along a corner ray at a depth along the view: depth is linear along every ray.
		auto atDepth = [&](int corner, float depth)
		{
			const float nearAlong = glm::dot(nearCorners[corner] - origin, forward);
			const float farAlong = glm::dot(farCorners[corner] - origin, forward);
			const float t = farAlong - nearAlong > 1e-6f ? (depth - nearAlong) / (farAlong - nearAlong) : 0.0f;
			return nearCorners[corner] + (farCorners[corner] - nearCorners[corner]) * t;
		};

		const glm::vec3 up = std::abs(lightDirection.y) > 0.99f ? glm::vec3(1.0f, 0.0f, 0.0f) : glm::vec3(0.0f, 1.0f, 0.0f);
		float sliceStart = nearDepth;
		uint32_t made = 0;
		for (uint32_t cascade = 0; cascade < cascadeCount; ++cascade)
		{
			// The practical split scheme: a blend of even and logarithmic splits.
			const float fraction = static_cast<float>(cascade + 1) / static_cast<float>(cascadeCount);
			const float even = nearDepth + (farDepth - nearDepth) * fraction;
			const float logarithmic = nearDepth > 1e-3f ? nearDepth * std::pow(farDepth / nearDepth, fraction) : even;
			const float sliceEnd = cascade + 1 == cascadeCount ? farDepth : glm::mix(even, logarithmic, settings.SplitLambda);

			glm::vec3 corners[8];
			glm::vec3 center(0.0f);
			for (int corner = 0; corner < 4; ++corner)
			{
				corners[corner] = atDepth(corner, sliceStart);
				corners[corner + 4] = atDepth(corner, sliceEnd);
			}
			for (const glm::vec3& corner : corners)
				center += corner / 8.0f;

			// A sphere's size doesn't change as the camera turns, and rounding it up keeps float noise
			// from changing it either: with the texel snap below, a still light's shadows don't shimmer.
			float radius = 0.0f;
			for (const glm::vec3& corner : corners)
				radius = std::max(radius, glm::length(corner - center));
			radius = std::ceil(radius * 16.0f) / 16.0f;

			// A cascade that waits between turns is fitted wider, so the view can move inside the tile it keeps.
			const bool waits = stores && cascade > 0;
			const float fit = waits ? std::ceil(radius * 1.15f * 16.0f) / 16.0f : radius;

			const glm::mat4 view = glm::lookAt(center, center + lightDirection, up);

			// From the casters nearest the light to the far side of the slice.
			float casterReach = -fit;
			for (int corner = 0; corner < 8; ++corner)
			{
				const glm::vec3 point((corner & 1) ? m_CasterMax.x : m_CasterMin.x, (corner & 2) ? m_CasterMax.y : m_CasterMin.y, (corner & 4) ? m_CasterMax.z : m_CasterMin.z);
				casterReach = std::min(casterReach, glm::dot(point - center, lightDirection));
			}
			const glm::mat4 projection = glm::orthoRH_ZO(-fit, fit, -fit, fit, casterReach - 1.0f, fit + 1.0f);
			glm::mat4 viewProjection = projection * view;

			const float halfResolution = static_cast<float>(resolution) * 0.5f;
			const glm::vec4 projectedOrigin = viewProjection * glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
			const glm::vec2 snapped = glm::round(glm::vec2(projectedOrigin) * halfResolution) / halfResolution;
			viewProjection[3][0] += snapped.x - projectedOrigin.x;
			viewProjection[3][1] += snapped.y - projectedOrigin.y;

			glm::uvec2 corner;
			if (!allocator.Allocate(resolution, corner))
				break;

			glm::vec4 tileParams(sliceEnd, 2.0f * fit / static_cast<float>(resolution), 0.0f, 0.0f);
			if (waits)
			{
				CascadeStore& store = (*stores)[cascade];
				if ((frame + cascade) % interval != 0 && CascadeStoreHolds(store, frame, interval, lightDirection, resolution, corner, center, radius))
				{
					viewProjection = store.ViewProjection;
					tileParams = store.Params;
					tileParams.x = sliceEnd;
					m_CascadeReused[cascade] = true;
				}
				else
				{
					store = {};
					store.ViewProjection = viewProjection;
					store.Params = tileParams;
					store.LightDirection = lightDirection;
					store.FitRadius = fit;
					store.Resolution = resolution;
					store.Frame = frame;
					store.Valid = true;
				}
			}

			AddShadowTile(viewProjection, corner, resolution, tileParams, m_ShadowCasterGroups);
			m_Statistics.ShadowCascadeEnds[cascade] = sliceEnd;
			++made;
			sliceStart = sliceEnd;
		}

		if (made == 0)
			return false;

		m_ShadowData.ShadowCounts.x = static_cast<int>(made);
		m_ShadowData.ShadowCounts.y = m_ShadowLight;
		m_ShadowData.ShadowOrigin = glm::vec4(origin, 0.0f);
		m_ShadowData.ShadowForward = glm::vec4(forward, settings.CascadeBlend);
		m_ShadowData.ShadowParams.x = m_ShadowStrength;
		m_ShadowData.ShadowParams.w = farDepth;
		m_Statistics.ShadowCascades = made;
		return true;
	}

	bool Renderer3D::CascadeStoreHolds(const CascadeStore& store, uint64_t frame, uint32_t interval, const glm::vec3& lightDirection,
		uint32_t resolution, const glm::uvec2& corner, const glm::vec3& center, float radius) const
	{
		if (!store.Valid || !store.KeyKnown || !m_ShadowCacheEnabled || !m_ShadowTileCache || frame < store.Frame || frame - store.Frame >= interval)
			return false;
		if (store.LightDirection != lightDirection || store.Resolution != resolution)
			return false;
		if (store.LayerSeed != m_ShadowLayerSeed || !m_ShadowTileCache->IsCached(corner, resolution, store.Key))
			return false;

		// The slice's sphere must sit inside the kept tile clear of its edge, where the lit pass's normal offset still samples it.
		const float margin = (m_Params.Shadows.NormalBias + 2.0f) * 2.0f / static_cast<float>(resolution);
		const glm::vec4 projected = store.ViewProjection * glm::vec4(center, 1.0f);
		if (std::max(std::abs(projected.x), std::abs(projected.y)) + radius / store.FitRadius > 1.0f - margin)
			return false;
		if ((store.ViewProjection * glm::vec4(center + lightDirection * radius, 1.0f)).z > 1.0f)
			return false;

		// A caster that has moved nearer the light than the tile's near plane would be clipped out of it.
		if (m_HasCasters)
		{
			for (int i = 0; i < 8; ++i)
			{
				const glm::vec3 point((i & 1) ? m_CasterMax.x : m_CasterMin.x, (i & 2) ? m_CasterMax.y : m_CasterMin.y, (i & 4) ? m_CasterMax.z : m_CasterMin.z);
				if ((store.ViewProjection * glm::vec4(point, 1.0f)).z < 0.0f)
					return false;
			}
		}
		return true;
	}

	void Renderer3D::PrepareLocalShadows(Internal::ShadowAtlasAllocator& allocator)
	{
		// Tiers are remembered by submission index, which only names the same light while the scene
		// submits the same lights in the same order, and per scene of the frame, so a main view and a
		// minimap with as many lights don't overwrite each other's every frame.
		const size_t table = std::min<size_t>(m_SceneOfFrame, k_MaxScenesPerFrame - 1);
		if (m_LocalShadowTiers.size() <= table)
			m_LocalShadowTiers.resize(table + 1);
		std::vector<uint8_t>& tiers = m_LocalShadowTiers[table];
		if (tiers.size() != m_LocalLights.size())
			tiers.assign(m_LocalLights.size(), 0xFF);

		const Renderer3DShadowSettings& settings = m_Params.Shadows;
		const uint32_t cap = std::min(m_Params.Capabilities.MaxShadowedLocalLights, k_MaxShadowedLocalLights);
		const float fadeBand = m_Params.Capabilities.LightBudgetFade;

		// The drawn casting lights. One whose range holds no caster can't be shadowed.
		std::array<uint32_t, k_MaxLocalLights> casting{};
		uint32_t castingCount = 0;
		for (uint32_t slot = 0; slot < m_DrawnLocalLights; ++slot)
		{
			const LocalLightCandidate& light = m_LocalLights[m_VisibleLocalLights[slot]];
			if (!light.CastShadows || light.ShadowStrength <= 0.0f)
				continue;
			if (!SphereTouchesBox(glm::vec3(light.Data.PositionRange), light.Data.PositionRange.w, m_CasterMin, m_CasterMax))
				continue;
			casting[castingCount++] = slot;
		}
		if (castingCount == 0)
			return;

		// Ranked as the budget ranks: ResolveSceneLights sorts the drawn slots only when the budget
		// overflows, and the slots themselves must keep their order, which the lit shader sums in.
		std::sort(casting.begin(), casting.begin() + castingCount, [this, fadeBand](uint32_t slotA, uint32_t slotB)
		{
			const uint32_t a = m_VisibleLocalLights[slotA];
			const uint32_t b = m_VisibleLocalLights[slotB];
			const LocalLightCandidate& lightA = m_LocalLights[a];
			const LocalLightCandidate& lightB = m_LocalLights[b];
			if (fadeBand > 0.0f)
			{
				if (lightA.Priority != lightB.Priority)
					return lightA.Priority > lightB.Priority;
				return a < b;
			}
			if (lightA.Score != lightB.Score)
				return lightA.Score > lightB.Score;
			if (lightA.Nearness != lightB.Nearness)
				return lightA.Nearness < lightB.Nearness;
			return a < b;
		});

		if (castingCount > cap)
		{
			m_Statistics.UnshadowedLights += castingCount - cap;
			if (!m_UnshadowedWarned)
			{
				DE_CORE_WARN("Renderer3D: {} point and spot lights with CastShadows are drawn but MaxShadowedLocalLights is {}; the lowest-ranked ones light unshadowed. Raise Renderer3DCapabilities.MaxShadowedLocalLights (at most {}).",
					castingCount, cap, k_MaxShadowedLocalLights);
				m_UnshadowedWarned = true;
			}
		}
		const float shadowCutoff = fadeBand > 0.0f && castingCount > cap ? m_LocalLights[m_VisibleLocalLights[casting[cap]]].Priority : 0.0f;

		auto tierFor = [](uint32_t rank) -> uint8_t { return rank < 2 ? 0 : rank < 6 ? 1 : 2; };

		static const glm::vec3 k_FaceDirections[6] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };
		static const glm::vec3 k_FaceUps[6] = { { 0, 1, 0 }, { 0, 1, 0 }, { 0, 0, 1 }, { 0, 0, 1 }, { 0, 1, 0 }, { 0, 1, 0 } };

		int shadowed = 0;
		for (uint32_t rank = 0; rank < std::min(castingCount, cap); ++rank)
		{
			const uint32_t slot = casting[rank];
			const uint32_t index = m_VisibleLocalLights[slot];
			const LocalLightCandidate& light = m_LocalLights[index];

			uint8_t tier = tierFor(rank);
			const uint8_t previous = tiers[index];
			if (previous != 0xFF && previous != tier && (tierFor(rank > 0 ? rank - 1 : 0) == previous || tierFor(rank + 1) == previous))
				tier = previous;
			tiers[index] = tier;

			const glm::vec3 position(light.Data.PositionRange);
			const float range = light.Data.PositionRange.w;
			const float nearPlane = std::max(0.05f, range * 0.002f);
			const uint32_t baseSize = light.ShadowFaces == 6 ? settings.LocalShadowResolution / 2 : settings.LocalShadowResolution;
			const uint32_t wanted = std::max(baseSize >> tier, 64u);
			const bool soft = settings.Filter == ShadowFilter::PCSS && light.SourceRadius > 0.0f;

			const uint32_t firstTile = m_ShadowViewCount;
			bool complete = true;
			for (uint32_t face = 0; face < light.ShadowFaces; ++face)
			{
				uint32_t size = wanted;
				glm::uvec2 corner;
				while (!allocator.Allocate(size, corner))
				{
					size /= 2;
					if (size < 64)
						break;
				}
				if (size < 64)
				{
					complete = false;
					break;
				}

				glm::vec3 direction, up;
				float tangent = 1.0f;
				if (light.ShadowFaces == 6)
				{
					direction = k_FaceDirections[face];
					up = k_FaceUps[face];
				}
				else
				{
					direction = glm::vec3(light.Data.SpotDirection);
					up = std::abs(direction.y) > 0.99f ? glm::vec3(1.0f, 0.0f, 0.0f) : glm::vec3(0.0f, 1.0f, 0.0f);
					tangent = std::tan(glm::radians(light.OuterConeAngle));
				}
				// A PCSS kernel reaches up to size / 16 texels (Shadows.glsl) past a point that the normal offset may
				// already have pushed NormalBias texels (times up to sqrt 3, a face's corner) over the face's edge; the
				// guard band must hold both, or a cube's seam shows and a cone's rim clamps.
				const uint32_t guard = soft ? size / 16 + 2 + static_cast<uint32_t>(std::ceil(settings.NormalBias * 1.75f)) : 2;
				const float halfTangent = TileHalfAngleTangent(tangent, size, guard);
				const glm::mat4 projection = glm::perspectiveRH_ZO(2.0f * std::atan(halfTangent), 1.0f, nearPlane, range);
				const glm::mat4 view = glm::lookAt(position, position + direction, up);
				AddShadowTile(projection * view, corner, size, glm::vec4(0.0f, 2.0f * halfTangent / static_cast<float>(size), 1.0f, nearPlane), light.ShadowCasterGroups);
			}

			if (!complete)
			{
				m_ShadowViewCount = firstTile;
				++m_Statistics.UnshadowedLights;
				if (!m_AtlasFullWarned)
				{
					DE_CORE_WARN("Renderer3D: the shadow atlas ({} x {}) has no room left for a casting point or spot light, which lights unshadowed. Raise Renderer3DShadowSettings.AtlasSize or lower LocalShadowResolution.",
						settings.AtlasSize, settings.AtlasSize);
					m_AtlasFullWarned = true;
				}
				continue;
			}

			const float fade = shadowCutoff > 0.0f ? BudgetFade(light.Priority, shadowCutoff, fadeBand) : 1.0f;
			m_ShadowData.LocalShadows[slot].Record = glm::vec4(static_cast<float>(firstTile), static_cast<float>(light.ShadowFaces), light.ShadowStrength * fade, light.SourceRadius);
			m_ShadowData.LocalShadows[slot].Position = glm::vec4(position, range);
			++shadowed;
		}

		m_ShadowData.ShadowCounts.w = shadowed;
		m_Statistics.ShadowedLights = static_cast<uint32_t>(shadowed);
	}

	void Renderer3D::DrawShadowPass()
	{
		DE_PROFILE_SCOPE("Renderer3D::DrawShadowPass");
		ResolveShadowCache();
		m_ShadowInstancesDrawn = 0;
		Renderer::BeginGpuTimer("Shadows");

		if (m_DrawViewCount == 0)
		{
			for (const SkinnedSubmission& submission : m_SkinnedSubmissions)
				m_Statistics.ShadowCasters += SkinnedShadowDrawn(submission) ? 1 : 0;
			Renderer::EndGpuTimer();
			return;
		}

		Internal::RenderTargetScope scope(m_ShadowAtlas);
		BuildShadowViewLists();
		Renderer::Upload(m_ShadowViewsBuffer, &m_ShadowDrawViews, sizeof(ShadowViews));
		if (m_DrawViewCount == m_ShadowViewCount)
		{
			Renderer::Clear(m_ShadowAtlas, glm::vec4(0.0f));
			m_ShadowTileCache->Reset();
		}
		else
		{
			ClearShadowTiles();
		}

		bool drawn = m_ShadowClearMaterial == nullptr || m_ShadowClearMaterial->GetShader()->IsValid();
		for (size_t index = 0; index < m_ChunkDraws.size(); ++index)
		{
			const ChunkDraw& draw = m_ChunkDraws[index];
			const ShadowViewList list = m_ChunkViewLists[index];
			if (draw.Key.Shadows == ShadowCasting::Off || list.Count == 0)
				continue;

			if (draw.Group != ~0u)
			{
				if (!m_InstancedShadowShader)
				{
					m_InstancedShadowShader = Internal::CreateEngineShader(ShaderParams().SetName("Renderer3DInstancedShadow").AddDefine("DE_INSTANCED"), "Renderer3D_Shadow.glsl");
					Internal::WatchUnmanagedShader(m_InstancedShadowShader);
				}
				const InstanceGroup& group = m_InstanceGroups[draw.Group];
				EnsureStaticBuffers(group.Mesh);
				Material* shadowMaterial = GetShadowMaterial(ShadowVariant::Instanced, draw.Key.ShadowGroups);
				drawn = drawn && shadowMaterial->GetShader()->IsValid();
				SetInstanceDraw(shadowMaterial, group.FirstRecord, list.Count, list.Base);
				Renderer::DrawIndexed(shadowMaterial, m_MeshShadowLayout, group.Mesh->m_StaticVertexBuffer, group.Mesh->m_StaticIndexBuffer,
					group.Mesh->GetIndexCount(), group.Count * list.Count);
				m_ShadowInstancesDrawn += group.Count * list.Count;
				++m_Statistics.ShadowDrawCalls;
				++m_Statistics.InstancedShadowDraws;
				continue;
			}

			Material* staticMaterial = GetShadowMaterial(ShadowVariant::Static, draw.Key.ShadowGroups);
			drawn = drawn && staticMaterial->GetShader()->IsValid();
			Internal::MaterialAccess::SetDrawConstants(staticMaterial, glm::uvec4(list.Base, 0u, 0u, 0u));
			Renderer::DrawIndexed(staticMaterial, m_Layout, draw.VertexBuffer ? draw.VertexBuffer : m_ArenaVertexBuffer,
				draw.IndexBuffer ? draw.IndexBuffer : m_ArenaIndexBuffer, draw.IndexCount, list.Count, draw.FirstIndex);
			m_ShadowInstancesDrawn += list.Count;
			++m_Statistics.ShadowDrawCalls;
		}

		bool skinnedCasts = false;
		for (const SkinnedSubmission& submission : m_SkinnedSubmissions)
			skinnedCasts = skinnedCasts || SkinnedShadowDrawn(submission);

		if (skinnedCasts)
		{
			EnsureSkinningResources();
			if (!m_SkinnedShadowShader)
			{
				m_SkinnedShadowShader = Internal::CreateEngineShader(ShaderParams().SetName("Renderer3DSkinnedShadow").AddDefine("DE_SKINNED"), "Renderer3D_Shadow.glsl");
				Internal::WatchUnmanagedShader(m_SkinnedShadowShader);
			}
			for (size_t index = 0; index < m_SkinnedSubmissions.size(); ++index)
			{
				const SkinnedSubmission& submission = m_SkinnedSubmissions[index];
				if (!SkinnedShadowDrawn(submission))
					continue;

				++m_Statistics.ShadowCasters;
				const ShadowViewList list = m_SkinnedViewLists[index];
				if (list.Count == 0)
					continue;
				EnsureSkinBuffers(submission.Mesh);
				Material* shadowMaterial = GetShadowMaterial(ShadowVariant::Skinned, submission.ShadowGroups);
				drawn = drawn && shadowMaterial->GetShader()->IsValid();
				Internal::MaterialAccess::SetDrawConstants(shadowMaterial, glm::uvec4(m_SkinnedInstances[submission.Instance].PaletteBase, list.Base, 0u, 0u));
				Renderer::DrawIndexed(shadowMaterial, m_SkinnedShadowLayout, submission.Mesh->m_SkinVertexBuffer, submission.Mesh->m_SkinIndexBuffer, submission.Mesh->GetIndexCount(), list.Count);
				m_ShadowInstancesDrawn += list.Count;
				++m_Statistics.ShadowDrawCalls;
			}
		}

		if (m_LayerViewCount > 0)
			drawn = DrawShadowLayer(skinnedCasts) && drawn;

		if (m_ShadowCacheEnabled)
		{
			if (!drawn)
			{
				m_ShadowTileCache->Reset();
			}
			else
			{
				for (uint32_t draw = 0; draw < m_DrawViewCount; ++draw)
				{
					const uint32_t view = m_ShadowDrawSource[draw];
					m_ShadowTileCache->Commit(m_ShadowViewRects[view].Corner, m_ShadowViewRects[view].Size, m_ShadowViewKeys[view]);
				}
			}
		}

		Renderer::EndGpuTimer();
	}

	// Bytes 0 to m_DrawViewCount - 1 list every dirty slot; a draw that reaches fewer gets its own run after them, shared
	// with every draw reaching the same slots. A slot is dropped only where the draw's box lies outside the view's sides,
	// where the tile-edge clip distances would discard every vertex anyway, so the atlas is unchanged.
	void Renderer3D::BuildShadowViewLists()
	{
		m_ShadowViewListLookup.clear();
		m_ShadowViewListBytes = m_DrawViewCount;
		auto writeByte = [this](uint32_t entry, uint32_t slot)
		{
			uint32_t& word = m_ShadowDrawViews.ViewLists[entry >> 4][(entry >> 2) & 3];
			const uint32_t shift = (entry & 3) * 8;
			word = (word & ~(0xFFu << shift)) | (slot << shift);
		};
		for (uint32_t slot = 0; slot < m_DrawViewCount; ++slot)
		{
			writeByte(slot, slot);
			const uint32_t view = m_ShadowDrawSource[slot];
			m_ShadowSlotLights[slot] = ~0u;
			for (uint32_t light = 0; light < m_ShadowCullLights.size(); ++light)
			{
				if (view >= m_ShadowCullLights[light].FirstView && view < m_ShadowCullLights[light].FirstView + m_ShadowCullLights[light].ViewCount)
				{
					m_ShadowSlotLights[slot] = light;
					break;
				}
			}
		}

		m_ChunkViewLists.resize(m_ChunkDraws.size());
		for (size_t index = 0; index < m_ChunkDraws.size(); ++index)
		{
			const ChunkDraw& draw = m_ChunkDraws[index];
			m_ChunkViewLists[index] = draw.Key.Shadows == ShadowCasting::Off ? ShadowViewList{} : ShadowViewListFor(draw.Bounds, draw.Bounded, draw.Key.ShadowGroups);
		}
		m_SkinnedViewLists.resize(m_SkinnedSubmissions.size());
		for (size_t index = 0; index < m_SkinnedSubmissions.size(); ++index)
		{
			const SkinnedSubmission& submission = m_SkinnedSubmissions[index];
			m_SkinnedViewLists[index] = SkinnedShadowDrawn(submission) ? ShadowViewListFor(SkinnedShadowBounds(submission), submission.Bounded, submission.ShadowGroups) : ShadowViewList{};
		}

		for (const auto& [mask, base] : m_ShadowViewListLookup)
		{
			uint32_t entry = base;
			for (uint32_t slot = 0; slot < m_DrawViewCount; ++slot)
			{
				if ((mask[slot >> 6] >> (slot & 63)) & 1u)
					writeByte(entry++, slot);
			}
		}
	}

	Renderer3D::ShadowViewList Renderer3D::ShadowViewListFor(const AABB& bounds, bool bounded, uint32_t casterGroups)
	{
		const ShadowViewList all{ 0, m_DrawViewCount };
		if (!m_ShadowViewListsEnabled)
			return all;

		const bool culled = m_CullingEnabled && bounded;
		std::array<uint64_t, 2> mask{};
		uint32_t count = 0;
		for (uint32_t slot = 0; slot < m_DrawViewCount; ++slot)
		{
			if ((m_ShadowDrawViews.Views[slot].Casters.x & casterGroups) == 0)
				continue;
			if (culled && m_ShadowSlotLights[slot] != ~0u)
			{
				const ShadowCullLight& light = m_ShadowCullLights[m_ShadowSlotLights[slot]];
				if (light.Reach > 0.0f && (glm::any(glm::greaterThan(bounds.Min, light.Position + light.Reach)) || glm::any(glm::lessThan(bounds.Max, light.Position - light.Reach))))
					continue;
				if (BoxOutsideSides(m_ShadowCullViews[m_ShadowDrawSource[slot]].GetPlanes(), bounds))
					continue;
			}
			mask[slot >> 6] |= uint64_t(1) << (slot & 63);
			++count;
		}

		if (count == m_DrawViewCount)
			return all;
		if (count == 0)
			return {};
		for (const auto& [known, base] : m_ShadowViewListLookup)
		{
			if (known == mask)
				return { base, count };
		}
		if (m_ShadowViewListBytes + count > k_ShadowViewListVec4s * 16)
			return all;
		m_ShadowViewListLookup.emplace_back(mask, m_ShadowViewListBytes);
		const ShadowViewList list{ m_ShadowViewListBytes, count };
		m_ShadowViewListBytes += count;
		return list;
	}

	// The dirty cascades again, with the casters layer 1 just drew: into the far target, then into the layer, which reads
	// it and layer 1. On a failure the layer is cleared to 1, which is never a caster, so PCSS reads as a single layer
	// until a layer shader changes.
	bool Renderer3D::DrawShadowLayer(bool skinnedCasts)
	{
		if (!m_ShadowLayerClearMaterial)
		{
			m_ShadowLayerClearMaterial = Material::Create(MaterialParams()
				.SetDebugName("Renderer3D_ShadowLayerClear")
				.SetShader(m_ShadowLayerClearShader)
				.SetCullMode(CullMode::None)
				.SetBlendMode(BlendMode::Opaque)
				.SetDepthCompare(DepthCompare::Always));
		}
		Internal::MaterialAccess::SetSceneUniformBuffer(m_ShadowLayerClearMaterial, m_ShadowViewsBuffer);

		bool drawn = m_ShadowLayerClearShader->IsValid();
		for (ShadowPass pass : { ShadowPass::LayerFar, ShadowPass::Layer })
		{
			Internal::RenderTargetScope scope(pass == ShadowPass::Layer ? m_ShadowLayer : m_ShadowLayerFar);
			Renderer::Draw(m_ShadowLayerClearMaterial, 6, m_LayerViewCount);
			for (const ChunkDraw& draw : m_ChunkDraws)
			{
				const bool receiver = draw.Key.Shadows == ShadowCasting::Off;
				if (receiver && (pass != ShadowPass::LayerFar || !DrawsAsShadowReceiver(draw)))
					continue;
				const uint32_t groups = receiver ? ~0u : draw.Key.ShadowGroups;

				if (draw.Group != ~0u)
				{
					const InstanceGroup& group = m_InstanceGroups[draw.Group];
					EnsureStaticBuffers(group.Mesh);
					Material* layerMaterial = GetShadowMaterial(ShadowVariant::Instanced, groups, pass);
					drawn = drawn && layerMaterial->GetShader()->IsValid();
					SetInstanceDraw(layerMaterial, group.FirstRecord, m_LayerViewCount);
					Renderer::DrawIndexed(layerMaterial, m_MeshLayout, group.Mesh->m_StaticVertexBuffer, group.Mesh->m_StaticIndexBuffer,
						group.Mesh->GetIndexCount(), group.Count * m_LayerViewCount);
					continue;
				}

				Material* layerMaterial = GetShadowMaterial(ShadowVariant::Static, groups, pass);
				drawn = drawn && layerMaterial->GetShader()->IsValid();
				Renderer::DrawIndexed(layerMaterial, m_Layout, draw.VertexBuffer ? draw.VertexBuffer : m_ArenaVertexBuffer,
					draw.IndexBuffer ? draw.IndexBuffer : m_ArenaIndexBuffer, draw.IndexCount, m_LayerViewCount, draw.FirstIndex);
			}

			if (skinnedCasts)
			{
				for (const SkinnedSubmission& submission : m_SkinnedSubmissions)
				{
					if (!SkinnedShadowDrawn(submission))
						continue;

					Material* layerMaterial = GetShadowMaterial(ShadowVariant::Skinned, submission.ShadowGroups, pass);
					drawn = drawn && layerMaterial->GetShader()->IsValid();
					Internal::MaterialAccess::SetDrawConstants(layerMaterial, glm::uvec4(m_SkinnedInstances[submission.Instance].PaletteBase, 0u, 0u, 0u));
					Renderer::DrawIndexed(layerMaterial, m_SkinnedShadowLayerLayout, submission.Mesh->m_SkinVertexBuffer, submission.Mesh->m_SkinIndexBuffer, submission.Mesh->GetIndexCount(), m_LayerViewCount);
				}
			}
		}

		if (!drawn)
		{
			DE_CORE_WARN("Renderer3D: a second shadow depth layer shader did not compile; PCSS reads one layer until it does.");
			Renderer::Clear(m_ShadowLayer, glm::vec4(0.0f));
			m_ShadowLayerBroken = true;
			m_ShadowLayerBrokenGenerations = ShadowLayerGenerations();
		}
		return drawn;
	}

	bool Renderer3D::SkinnedShadowDrawn(const SkinnedSubmission& submission) const
	{
		// The lit pass's skip rule, so a mesh it doesn't draw leaves no shadow without a body.
		const Material* material = submission.Material ? submission.Material : m_Material;
		return submission.ShadowDrawn && !m_SkinnedInstanceDropped[submission.Instance] &&
			!(IsLitShader(material->GetShader()) && BindsPastItsSlots(*material));
	}

	void Renderer3D::AddShadowCaster(const AABB& bounds, bool bounded, uint32_t groups, uint64_t key, bool receiver)
	{
		m_ShadowCasterRecords.push_back({ bounds, groups, bounded, receiver, key });
	}

	bool Renderer3D::RecordsShadowReceivers() const
	{
		return m_ShadowCacheEnabled && m_ShadowLayerSeed != 0;
	}

	// The far pass finds where the light lands, so a lit surface that casts no shadow (a ground left out of the
	// casters) still bounds the layer from below. Only lit materials: an unlit backdrop takes no shadow and would
	// push the far pass past the real receiver.
	bool Renderer3D::IsShadowReceiverMaterial(const Material* material)
	{
		return material && !material->IsTranslucent() && IsLitShader(material->GetShader());
	}

	bool Renderer3D::DrawsAsShadowReceiver(const ChunkDraw& draw) const
	{
		return draw.Key.Shadows == ShadowCasting::Off && !draw.Translucent && IsShadowReceiverMaterial(draw.Key.Material);
	}

	void Renderer3D::RecordStaticShadowCaster(uint32_t index, bool instanced, bool receiver)
	{
		if (!m_ShadowCacheEnabled)
			return;
		const StaticSubmission& submission = m_StaticSubmissions[index];
		const StaticSubmissionData& data = m_StaticSubmissionData[index];
		uint64_t key = Internal::ShadowHashWords(&data.Transform, sizeof(glm::mat4), submission.Mesh->GetId());
		key = Internal::ShadowCombine(key, data.Material ? data.Material->GetId() : 0);
		key = Internal::ShadowCombine(key, (static_cast<uint64_t>(submission.ShadowGroups) << 8) | (static_cast<uint64_t>(submission.Shadows) << 1) | (instanced ? 1u : 0u));
		AddShadowCaster(submission.Bounds, submission.Bounded, receiver ? ~0u : submission.ShadowGroups, key, receiver);
	}

	void Renderer3D::RecordSkinnedShadowCasters()
	{
		m_SkinnedPaletteKeys.assign(m_SkinnedInstances.size(), 0);
		for (const SkinnedSubmission& submission : m_SkinnedSubmissions)
		{
			if (!SkinnedShadowDrawn(submission))
				continue;

			uint64_t& pose = m_SkinnedPaletteKeys[submission.Instance];
			if (pose == 0)
			{
				const SkinnedInstance& instance = m_SkinnedInstances[submission.Instance];
				const glm::vec4* rows = m_SkinPalette.data() + instance.PaletteBase;
				pose = Internal::ShadowHashWords(rows, 4 * sizeof(glm::vec4), 1);
				pose = Internal::ShadowHashWords(rows + k_SkinPaletteHeader, instance.JointCount * 4 * sizeof(glm::vec4), pose) | 1;
			}
			uint64_t key = Internal::ShadowCombine(pose, submission.Mesh->GetId());
			key = Internal::ShadowCombine(key, submission.ShadowGroups);
			AddShadowCaster(SkinnedShadowBounds(submission), submission.Bounded, submission.ShadowGroups, key);
		}
	}

	// The draw isn't clipped to these bounds, so a pose that swings past the culling guess must still reach the tile's key.
	AABB Renderer3D::SkinnedShadowBounds(const SkinnedSubmission& submission)
	{
		const glm::vec3 margin = (submission.CullBounds.Max - submission.CullBounds.Min) * 0.5f;
		return AABB(submission.CullBounds.Min - margin, submission.CullBounds.Max + margin);
	}

	void Renderer3D::ResolveShadowCache()
	{
		DE_PROFILE_SCOPE("Renderer3D::ResolveShadowCache");
		m_DrawViewCount = 0;
		m_LayerViewCount = 0;
		const uint32_t views = m_ShadowViewCount;

		std::array<Internal::ShadowKeyBuilder, k_MaxShadowTiles> builders;
		if (m_ShadowCacheEnabled)
		{
			RecordSkinnedShadowCasters();

			uint64_t seed = Internal::ShadowCombine(m_ShadowCacheEpoch, m_ShadowShader ? m_ShadowShader->GetGeneration() : 0);
			seed = Internal::ShadowCombine(seed, m_InstancedShadowShader ? m_InstancedShadowShader->GetGeneration() : 0);
			seed = Internal::ShadowCombine(seed, m_SkinnedShadowShader ? m_SkinnedShadowShader->GetGeneration() : 0);
			seed = Internal::ShadowCombine(seed, m_ShadowClearShader ? m_ShadowClearShader->GetGeneration() : 0);
			for (uint32_t view = 0; view < views; ++view)
			{
				const bool cascade = view < static_cast<uint32_t>(std::max(m_ShadowData.ShadowCounts.x, 0));
				uint64_t tile = Internal::ShadowHashWords(&m_ShadowViews.Views[view], sizeof(ShadowViewData), cascade ? Internal::ShadowCombine(seed, m_ShadowLayerSeed) : seed);
				tile = Internal::ShadowCombine(tile, (static_cast<uint64_t>(m_ShadowViewRects[view].Corner.x) << 40) ^ (static_cast<uint64_t>(m_ShadowViewRects[view].Corner.y) << 20) ^ m_ShadowViewRects[view].Size);
				builders[view] = Internal::ShadowKeyBuilder(tile);
			}

			std::array<bool, k_MaxShadowTiles> covered{};
			const bool culling = m_CullingEnabled;
			const uint32_t cascadeViews = static_cast<uint32_t>(std::max(m_ShadowData.ShadowCounts.x, 0));
			for (const ShadowCasterRecord& record : m_ShadowCasterRecords)
			{
				const bool bounded = culling && record.Bounded;
				for (const ShadowCullLight& light : m_ShadowCullLights)
				{
					if ((light.CasterGroups & record.Groups) == 0)
						continue;
					if (bounded && light.Reach > 0.0f && (glm::any(glm::greaterThan(record.Bounds.Min, light.Position + light.Reach)) || glm::any(glm::lessThan(record.Bounds.Max, light.Position - light.Reach))))
						continue;
					const uint32_t lastView = record.Receiver ? std::min(light.FirstView + light.ViewCount, cascadeViews) : light.FirstView + light.ViewCount;
					for (uint32_t view = light.FirstView; view < lastView; ++view)
					{
						if (!bounded || !BoxOutsideSides(m_ShadowCullViews[view].GetPlanes(), record.Bounds))
							builders[view].AddCaster(record.Key);
					}
				}
			}
			for (const ShadowCullLight& light : m_ShadowCullLights)
			{
				for (uint32_t view = light.FirstView; view < light.FirstView + light.ViewCount; ++view)
					covered[view] = true;
			}
			for (uint32_t view = 0; view < views; ++view)
			{
				if (covered[view] || (view < k_MaxShadowCascades && m_CascadeReused[view]))
					continue;
				for (const ShadowCasterRecord& record : m_ShadowCasterRecords)
				{
					if (!record.Receiver || view < cascadeViews)
						builders[view].AddCaster(record.Key);
				}
			}
		}

		for (uint32_t view = 0; view < views; ++view)
		{
			bool dirty = true;
			if (m_ShadowCacheEnabled)
			{
				m_ShadowViewKeys[view] = builders[view].Finish();
				if (m_CascadeInterval > 1 && view > 0 && view < static_cast<uint32_t>(m_ShadowData.ShadowCounts.x))
				{
					CascadeStore& store = m_CascadeStores[std::min<size_t>(m_SceneOfFrame, k_MaxScenesPerFrame - 1)][view];
					if (m_CascadeReused[view])
					{
						m_ShadowViewKeys[view] = store.Key;
					}
					else
					{
						store.Key = m_ShadowViewKeys[view];
						store.LayerSeed = m_ShadowLayerSeed;
						store.KeyKnown = true;
					}
				}
				dirty = !m_ShadowTileCache->IsCached(m_ShadowViewRects[view].Corner, m_ShadowViewRects[view].Size, m_ShadowViewKeys[view]);
			}
			if (!dirty)
				continue;
			m_ShadowDrawViews.Views[m_DrawViewCount] = m_ShadowViews.Views[view];
			m_ShadowDrawSource[m_DrawViewCount] = view;
			if (m_ShadowLayerSeed != 0 && view < static_cast<uint32_t>(m_ShadowData.ShadowCounts.x))
			{
				m_ShadowDrawViews.Views[m_DrawViewCount].Casters.y = m_ShadowLayerScale;
				++m_LayerViewCount;
			}
			++m_DrawViewCount;
		}
		m_Statistics.ShadowViewsDrawn = m_DrawViewCount;
		m_Statistics.ShadowLayerViewsDrawn = m_LayerViewCount;
		m_Statistics.ShadowTilesCached = views - m_DrawViewCount;
	}

	void Renderer3D::ClearShadowTiles()
	{
		if (!m_ShadowClearShader)
		{
			m_ShadowClearShader = Internal::CreateEngineShader(ShaderParams().SetName("Renderer3DShadowClear").AddDefine("DE_SHADOW_CLEAR"), "Renderer3D_Shadow.glsl");
			Internal::WatchUnmanagedShader(m_ShadowClearShader);
		}
		if (!m_ShadowClearMaterial)
		{
			m_ShadowClearMaterial = Material::Create(MaterialParams()
				.SetDebugName("Renderer3D_ShadowClear")
				.SetShader(m_ShadowClearShader)
				.SetCullMode(CullMode::None)
				.SetBlendMode(BlendMode::Opaque)
				.SetDepthCompare(DepthCompare::Always));
		}
		Internal::MaterialAccess::SetSceneUniformBuffer(m_ShadowClearMaterial, m_ShadowViewsBuffer);
		Renderer::Draw(m_ShadowClearMaterial, 6, m_DrawViewCount);
	}

	bool Renderer3D::AddShadowProbe(ShadowProbeLight light, const glm::vec3& point, uint64_t key, float clearance)
	{
		if (!light.IsValid() || !IsFinite(point) || !std::isfinite(clearance))
			return false;
		if (m_ShadowProbes.size() >= k_MaxShadowProbes)
		{
			if (!m_ProbeOverflowWarned)
			{
				DE_CORE_WARN("Renderer3D: more than {} shadow probes in one scene; the rest are ignored.", k_MaxShadowProbes);
				m_ProbeOverflowWarned = true;
			}
			return false;
		}
		m_ShadowProbes.push_back({ light, point, key, (std::max)(clearance, 0.0f) });
		return true;
	}

	std::optional<float> Renderer3D::GetShadowProbeResult(uint64_t key) const
	{
		const auto it = m_ProbeAnswers->ByKey.find(key);
		if (it == m_ProbeAnswers->ByKey.end())
			return std::nullopt;
		return it->second.Value;
	}

	void Renderer3D::ResolveShadowProbes()
	{
		m_GpuProbeKeys.clear();
		if (m_ShadowProbes.empty())
			return;

		const uint64_t frame = Renderer::GetFrameIndex();
		std::unordered_map<uint64_t, ShadowProbeAnswer>& answers = m_ProbeAnswers->ByKey;
		if (frame - m_ProbePruneFrame > 256)
		{
			m_ProbePruneFrame = frame;
			std::erase_if(answers, [frame](const auto& entry) { return entry.second.Frame + 600 < frame; });
		}

		std::vector<int32_t> slotOf(m_LocalLights.size(), -1);
		for (uint32_t slot = 0; slot < m_DrawnLocalLights; ++slot)
			slotOf[m_VisibleLocalLights[slot]] = static_cast<int32_t>(slot);

		for (const ShadowProbe& probe : m_ShadowProbes)
		{
			float light = -1.0f;
			bool shadowed = false;
			if (probe.Light.Directional)
			{
				shadowed = m_ShadowData.ShadowCounts.x > 0 && probe.Light.Index == m_ShadowData.ShadowCounts.y;
			}
			else if (static_cast<size_t>(probe.Light.Index) < slotOf.size())
			{
				const int32_t slot = slotOf[probe.Light.Index];
				shadowed = slot >= 0 && m_ShadowData.LocalShadows[slot].Record.x >= 0.0f;
				light = static_cast<float>(slot);
			}

			// What is drawn: no shadow, so the whole light.
			if (!shadowed)
			{
				ShadowProbeAnswer& answer = answers[probe.Key];
				answer = { 1.0f, frame };
				continue;
			}

			glm::vec3 point = probe.Point;
			if (probe.Clearance > 0.0f)
			{
				if (probe.Light.Directional)
				{
					const glm::vec3 travel(m_CameraData.DirectionalLights[probe.Light.Index].Direction);
					if (glm::dot(travel, travel) > 0.0f)
						point -= glm::normalize(travel) * probe.Clearance;
				}
				else
				{
					const glm::vec3 toLight = glm::vec3(m_LocalLights[probe.Light.Index].Data.PositionRange) - point;
					const float distance = glm::length(toLight);
					if (distance > 0.0f)
						point += toLight * ((std::min)(probe.Clearance, distance) / distance);
				}
			}

			m_ShadowProbeData.Probes[m_GpuProbeKeys.size()] = glm::vec4(point, light);
			m_GpuProbeKeys.push_back(probe.Key);
		}
		// The probe pass shades all k_MaxShadowProbes pixels and indexes the shadow buffers by each
		// probe's w, so an unused entry must hold a valid light: on Vulkan an index past the arrays
		// loses the device.
		std::fill(std::begin(m_ShadowProbeData.Probes) + m_GpuProbeKeys.size(), std::end(m_ShadowProbeData.Probes), glm::vec4(0.0f, 0.0f, 0.0f, -1.0f));
		m_Statistics.ShadowProbes = static_cast<uint32_t>(m_GpuProbeKeys.size());
	}

	void Renderer3D::DrawShadowProbes()
	{
		if (m_GpuProbeKeys.empty())
			return;

		DE_PROFILE_SCOPE("Renderer3D::DrawShadowProbes");
		auto readback = std::ranges::find_if(m_ProbeReadbacks, [](const std::shared_ptr<Internal::TextureReadback>& candidate) { return !candidate->IsBusy(); });
		if (readback == m_ProbeReadbacks.end())
		{
			if (m_ProbeReadbacks.size() >= k_MaxProbeReadbacks)
				return;
			m_ProbeReadbacks.push_back(Internal::TextureReadback::Create());
			readback = m_ProbeReadbacks.end() - 1;
		}

		if (!m_ProbeShader)
		{
			m_ProbeShader = new Internal::FullscreenShader("Renderer3DShadowProbe", "Renderer3D_ShadowProbe.glsl");
			m_ProbeMaterial = m_ProbeShader->CreateMaterial("Renderer3D_ShadowProbe");
			m_ProbeBuffer = GraphicsBuffer::Create(GraphicsBufferParams()
				.SetDebugName("Renderer3D_ShadowProbes")
				.SetByteSize(sizeof(ShadowProbeData))
				.SetType(BufferType::UniformBuffer)
				.SetIsVolatile(true)
				.SetUpload(BufferUpload::Deferred)
				.SetMaxWritesPerFrame(k_MaxScenesPerFrame));
			m_ProbeTarget = Framebuffer::Create(FramebufferParams()
				.SetDebugName("Renderer3D_ShadowProbeTarget")
				.SetWidth(static_cast<int32_t>(k_MaxShadowProbes))
				.SetHeight(1)
				.AddAttachment({ TextureFormat::R8 }));
		}

		Renderer::Upload(m_ProbeBuffer, &m_ShadowProbeData, sizeof(ShadowProbeData));
		Internal::MaterialAccess::SetSceneUniformBuffer(m_ProbeMaterial, m_ProbeBuffer);
		Internal::MaterialAccess::SetShadowResources(m_ProbeMaterial, m_ShadowDataBuffer, m_ShadowAtlas->GetDepthAttachment(), m_ShadowSampler);
		Internal::DrawFullscreen(m_ProbeMaterial, m_ProbeTarget);

		// The copy is recorded here, so the next scene's probes can draw into the same target.
		const std::weak_ptr<ShadowProbeAnswers> answers = m_ProbeAnswers;
		(*readback)->Read(m_ProbeTarget->GetAttachment(0), [answers, keys = m_GpuProbeKeys, frame = Renderer::GetFrameIndex()](const TexturePixels& pixels)
		{
			const std::shared_ptr<ShadowProbeAnswers> target = answers.lock();
			if (!target || pixels.Data.empty())
				return;
			for (uint32_t i = 0; i < keys.size() && i < pixels.Width; ++i)
				target->ByKey[keys[i]] = { pixels.GetPixel(i, 0).r, frame };
		});
	}

	void Renderer3D::DrawBox(const glm::mat4& transform, const glm::vec4& color)
	{
		SubmitMesh(m_BoxMesh, transform, color);
	}

	void Renderer3D::DrawSphere(const glm::mat4& transform, const glm::vec4& color)
	{
		SubmitMesh(m_SphereMesh, transform, color);
	}

}
