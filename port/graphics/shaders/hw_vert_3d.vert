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
    vec4 fogTex;    /* x: fog[0]/255, y: fog[1]/255, z: invZMax, w: envEnabled (0 or 1) */
    vec4 texSize;   /* x: texW, y: texH, z: colorAnimWeight, w: 0 */
    vec4 tint;      /* color multiplier (1,1,1,1 when adjustColour==0) */
    vec4 bias;      /* color bias / 255 (0,0,0,0 when adjustColour==0) */
    mat4 envMat;    /* matrices->texture (column-major, upper 3x3 used when fogTex.w != 0) */
};

layout(location = 0) in vec3 inPos;    /* local 3D float x, y, z */
layout(location = 1) in vec3 inUV;     /* normalized s, t, 0 (or local 3D normal when fogTex.w != 0) */
layout(location = 2) in vec4 inColor;  /* normalized RGBA (0..1) */
layout(location = 3) in vec4 inColor2; /* secondary RGBA for anim==4 interpolation */

layout(location = 0) out vec3 outSTQ;
layout(location = 1) out vec4 outColor;
layout(location = 2) out float outFog;

void main()
{
    vec4 p4 = mvp * vec4(inPos, 1.0);
    float clipX, clipY, clipZ;
    if (p4.w > 0.0) {
        float invW = 1.0 / p4.w;
        float qx = trunc(p4.x * invW * 16.0) * (1.0 / 16.0);
        float qy = trunc(p4.y * invW * 16.0) * (1.0 / 16.0);
        float qz = trunc(p4.z * invW);
        clipX = (qx * vp.x - vp.z) * p4.w;
        clipY = (vp.w - qy * vp.y) * p4.w;
        clipZ = (qz * fogTex.z) * p4.w;
    } else {
        clipX = p4.x * vp.x - p4.w * vp.z;
        clipY = p4.w * vp.w - p4.y * vp.y;
        clipZ = p4.z * fogTex.z;
    }

    gl_Position = vec4(clipX, clipY, clipZ, p4.w);
    vec2 uv = inUV.xy;
    if (fogTex.w != 0.0) {
        vec3 n = (envMat * vec4(inUV, 0.0)).xyz;
        uv = trunc(vec2((n.x + 1.0) * 0.5, (n.z + 1.0) * 0.5) * 4096.0) * (1.0 / 4096.0);
    }
    outSTQ = vec3(uv * texSize.xy, 1.0);
    vec4 baseCol = mix(inColor, inColor2, texSize.z);
    outColor = clamp(baseCol * tint + bias, 0.0, 1.0);
    outFog = clamp(p4.w * fogTex.x + 1.0, fogTex.y, 1.0);
}
