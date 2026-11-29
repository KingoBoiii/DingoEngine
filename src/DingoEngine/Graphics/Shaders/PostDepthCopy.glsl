// The post chain's copy of the scene depth into an R32F target, for passes that read the depth while
// drawing into the scene target with its depth bound (soft particles). With DE_DEPTH_RESTORE it
// writes the scene depth into the caller's depth instead, through a Multiply blend of white, so the
// caller's colour is left as it is. With DE_DEPTH_MULTISAMPLE the source is a multisampled depth
// texture and sample 0 is copied.

#type vertex
#version 450
#include <DingoEngine/Fullscreen.glsl>

#type fragment
#version 450
#extension GL_EXT_samplerless_texture_functions : require

#ifdef DE_DEPTH_MULTISAMPLE
layout(binding = 1) uniform texture2DMS u_Depth;
#else
layout(binding = 1) uniform texture2D u_Depth;
layout(binding = 2) uniform sampler u_DepthSampler;
#endif

layout(location = 0) in vec2 v_TexCoord;
layout(location = 0) out vec4 o_Depth;

void main()
{
#ifdef DE_DEPTH_MULTISAMPLE
	ivec2 size = textureSize(u_Depth);
	float depth = texelFetch(u_Depth, min(ivec2(v_TexCoord * vec2(size)), size - 1), 0).r;
#else
	float depth = textureLod(sampler2D(u_Depth, u_DepthSampler), v_TexCoord, 0.0).r;
#endif
#ifdef DE_DEPTH_RESTORE
	gl_FragDepth = depth;
	o_Depth = vec4(1.0);
#else
	o_Depth = vec4(depth, 0.0, 0.0, 1.0);
#endif
}
