#include "DungeonResources.h"

namespace
{
	// Unlit "glow" material for the treasures: tints the mesh's vertex colour toward a
	// glow colour by a pulsing intensity. Showcases a custom per-mesh shader that reads
	// the engine scene UBO at binding 0 (for the view-projection) plus its own material
	// uniform at binding 1.
	constexpr const char* k_GlowShaderSource = R"(
#type vertex
#version 450

layout(location = 0) in vec3 a_Position;
layout(location = 1) in vec3 a_Normal;
layout(location = 2) in vec4 a_Color;

layout(std140, binding = 0) uniform CameraData
{
	mat4 ViewProjection;
	vec4 LightDirection;
	vec4 Ambient;
};

layout(location = 0) out vec4 v_Color;
layout(location = 1) out vec3 v_Normal;

void main()
{
	gl_Position = ViewProjection * vec4(a_Position, 1.0);
	v_Color = a_Color;
	v_Normal = a_Normal;
}

#type fragment
#version 450

layout(location = 0) in vec4 v_Color;
layout(location = 1) in vec3 v_Normal;

layout(std140, binding = 1) uniform GlowParams
{
	vec4 GlowColor; // rgb tint
	vec4 Params;    // x = intensity
};

layout(location = 0) out vec4 o_Color;

void main()
{
	// Emissive tint toward GlowColor by the pulsing intensity, with a touch of facet
	// shading from the normal (which also keeps the shared layout's normal consumed).
	float facet = 0.8 + 0.2 * (normalize(v_Normal).y * 0.5 + 0.5);
	vec3 color = mix(v_Color.rgb, GlowColor.rgb, clamp(Params.x, 0.0, 1.0)) * facet;
	o_Color = vec4(color, v_Color.a);
}
)";

	// CPU mirror of the binding-1 UBO above (std140: two vec4s).
	struct GlowParams
	{
		glm::vec4 GlowColor{ 1.0f, 0.95f, 0.55f, 1.0f };
		glm::vec4 Params{ 0.0f };
	};
}

namespace Dingo
{

	DungeonResources::~DungeonResources()
	{
		Destroy();
	}

	void DungeonResources::Create()
	{
		Application& app = Application::Get();
		m_SceneResources = SceneResources(&app.GetAssetManager(), &app.GetAudioEngine());

		// Custom per-mesh material for the treasures. SetUniform now so the binding-1 UBO exists
		// before the first draw.
		m_GlowShader = Shader::CreateFromSource("TreasureGlowShader", k_GlowShaderSource);
		m_GlowMaterial = Material::Create(MaterialParams()
			.SetDebugName("TreasureGlow")
			.SetShader(m_GlowShader)
			.SetCullMode(CullMode::None));
		m_GlowMaterial->SetUniform(GlowParams{});
		m_SceneResources.Add("treasure-glow", m_GlowMaterial);
	}

	bool DungeonResources::LoadPrefabs()
	{
		AssetManager& assets = Application::Get().GetAssetManager();
		const auto load = [&assets](const char* path) { return assets.GetPrefab(assets.Load(path)); };

		m_Prefabs.Floor = load("prefabs/floor.dprefab");
		m_Prefabs.Wall = load("prefabs/wall.dprefab");
		m_Prefabs.Player = load("prefabs/player.dprefab");
		m_Prefabs.Skeleton = load("prefabs/skeleton.dprefab");
		m_Prefabs.Treasure = load("prefabs/treasure.dprefab");
		return m_Prefabs.Floor && m_Prefabs.Wall && m_Prefabs.Player && m_Prefabs.Skeleton && m_Prefabs.Treasure;
	}

	void DungeonResources::Destroy()
	{
		if (m_GlowMaterial)
			m_SceneResources.Remove<Material>("treasure-glow");
		DestroyAndDelete(m_GlowMaterial);
		DestroyAndDelete(m_GlowShader);
		m_Prefabs = {};
	}

	void DungeonResources::SetGlowIntensity(float intensity)
	{
		if (!m_GlowMaterial)
			return;

		GlowParams params;
		params.Params.x = intensity;
		m_GlowMaterial->SetUniform(params);
	}

}
