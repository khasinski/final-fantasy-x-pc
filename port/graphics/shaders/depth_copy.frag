#version 450
/* Copy a 1x band of a D32_FLOAT depth buffer into an R32_FLOAT color target for cross-API readback. */
#ifdef FOR_METAL
#define SAMPLED_TEX(n) layout(set = 0, binding = n) uniform sampler2D
#define UNIFORMS layout(std140, set = 0, binding = 0) uniform
#else
#define SAMPLED_TEX(n) layout(set = 2, binding = n) uniform sampler2D
#define UNIFORMS layout(std140, set = 3, binding = 0) uniform
#endif

SAMPLED_TEX(0) depthTex;
UNIFORMS DepthCopy {
    vec4 params; /* x: invSrcW, y: invSrcH, z: yOffset (logical rows), w: scale */
};

layout(location = 0) out vec4 outDepth;

void main()
{
    /* Logical pixel (lx, ly) maps to physical pixel (lx * scale + floor(scale / 2), ly * scale + floor(scale / 2)).
     * Add +0.5 to hit the exact center of that physical texel for NEAREST sampling. */
    vec2 logical = floor(gl_FragCoord.xy) + vec2(0.0, params.z);
    float sc = params.w;
    float halfOff = floor(sc * 0.5) + 0.5;
    vec2 uv = (logical * sc + vec2(halfOff)) * params.xy;
    outDepth = vec4(texture(depthTex, uv).r, 0.0, 0.0, 1.0);
}
