#version 450
/* Native 3D static map vertex shader (Metal / Vulkan / D3D12 via SDL3 GPU).
 * Transforms cached local-space map geometry directly on GPU with native hardware 3D
 * frustum clipping and perspective-correct UV interpolation, feeding hw_frag / hw_frag_opaque. */
#ifdef FOR_METAL
#define VUNIFORMS layout(std140, set = 0, binding = 0) uniform
#else
#define VUNIFORMS layout(std140, set = 1, binding = 0) uniform
#endif

VUNIFORMS Vert3dParams {
    mat4 mvp;       /* matrices->screen (column-major) */
    vec4 vp;        /* x: 2/fbW, y: 2/fbH, z: ofxPx*(2/fbW)+1, w: 1+ofyPx*(2/fbH) */
    vec4 fogTex;    /* x: fog[0]/255, y: fog[1]/255, z: invZMax, w: 0 */
    vec4 texSize;   /* x: texW, y: texH, z: 0, w: 0 */
    vec4 tint;      /* color multiplier (1,1,1,1 when adjustColour==0) */
    vec4 bias;      /* color bias / 255 (0,0,0,0 when adjustColour==0) */
};

layout(location = 0) in vec3 inPos;   /* local 3D float x, y, z */
layout(location = 1) in vec2 inUV;    /* normalized s, t (st / 4096.0) */
layout(location = 2) in vec4 inColor; /* normalized RGBA (0..1) */

layout(location = 0) out vec3 outSTQ;
layout(location = 1) out vec4 outColor;
layout(location = 2) out float outFog;

void main()
{
    vec4 p4 = mvp * vec4(inPos, 1.0);
    float clipX = p4.x * vp.x - p4.w * vp.z;
    float clipY = p4.w * vp.w - p4.y * vp.y;
    float clipZ = (p4.w > 0.0) ? (floor(p4.z / p4.w) * fogTex.z * p4.w) : (p4.z * fogTex.z);

    gl_Position = vec4(clipX, clipY, clipZ, p4.w);
    outSTQ = vec3(inUV * texSize.xy, 1.0);
    outColor = clamp(inColor * tint + bias, 0.0, 1.0);
    outFog = clamp(p4.w * fogTex.x + 1.0, fogTex.y, 1.0);
}
