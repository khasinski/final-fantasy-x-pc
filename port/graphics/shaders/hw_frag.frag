#version 450
/* Native hardware GPU renderer fragment shader (Metal / Vulkan / D3D12 via SDL3 GPU). */
#ifdef FOR_METAL
#define SAMPLED_TEX(n) layout(set = 0, binding = n) uniform sampler2D
#define FUNIFORMS layout(std140, set = 0, binding = 0) uniform
#else
#define SAMPLED_TEX(n) layout(set = 2, binding = n) uniform sampler2D
#define FUNIFORMS layout(std140, set = 3, binding = 0) uniform
#endif

SAMPLED_TEX(0) uTex;

FUNIFORMS FragParams {
    uvec4 flags;    /* x: gsFlags, y: tfx|(ate<<2)|(atst<<3)|(afail<<6)|(aref<<8)|(alphaMode<<16), z: wms|(wmt<<2)|(isRT<<4)|(rgb24<<5)|(aem<<6)|(of a frame<<7)|(ta0<<8), w: fogCol|(fix<<24) */
    vec4 texSize;   /* texW, texH, invTexW, invTexH */
    vec4 texClamp;  /* minu, maxu, minv, maxv */
};

layout(location = 0) in vec3 inSTQ;
layout(location = 1) in vec4 inColor;
layout(location = 2) in float inFog;

layout(location = 0) out vec4 outColor;

float wrapCoord(float coord, uint mode, float size, float invSize, float lo, float hi)
{
    if (mode == 0u) {
        return coord * invSize;
    }
    if (mode == 1u) {
        return clamp(coord, 0.5, size - 0.5) * invSize;
    }
    if (mode == 2u) {
        return clamp(coord, lo + 0.5, hi + 0.5) * invSize;
    }
    float f = coord - floor(coord);
    int c = int(floor(coord));
    int m = int(lo);
    int o = int(hi);
    int r;
    if (((m + 1) & m) != 0) {
        int span = m + 1;
        r = c - (c / span) * span;
        if (r < 0) {
            r += span;
        }
        r += o;
    } else {
        r = (c & m) | o;
    }
    return (float(r) + f) * invSize;
}

void main()
{
    uint gsFlags = flags.x;
    vec4 col = inColor;

    if ((gsFlags & 1u) != 0u) {
        uint wms = flags.z & 3u;
        uint wmt = (flags.z >> 2u) & 3u;
        float invQ = (inSTQ.z > 1e-6) ? (1.0 / inSTQ.z) : 1.0;
        vec2 texCoord = inSTQ.xy * invQ;
        vec2 uv;
        uv.x = wrapCoord(texCoord.x, wms, texSize.x, texSize.z, texClamp.x, texClamp.y);
        uv.y = wrapCoord(texCoord.y, wmt, texSize.y, texSize.w, texClamp.z, texClamp.w);
        vec4 tex = texture(uTex, uv);
        if ((flags.z & 32u) != 0u) {
            /* A 24-bit view of a render target has no alpha of its own: the GS takes it from TEXA. */
            tex.a = (flags.z & 64u) != 0u && max(tex.r, max(tex.g, tex.b)) < 0.5 / 255.0 ? 0.0 : float(flags.z >> 8u & 255u) * (1.0 / 255.0);
        }
        uint tfx = flags.y & 3u;
        bool tcc = (gsFlags & 16u) != 0u;

        if (tfx == 0u) {
            col.rgb = tex.rgb * inColor.rgb * (255.0 / 128.0);
            col.a = tcc ? (tex.a * inColor.a * (255.0 / 128.0)) : inColor.a;
        } else if (tfx == 1u) {
            col.rgb = tex.rgb;
            col.a = tcc ? tex.a : inColor.a;
        } else if (tfx == 2u) {
            col.rgb = tex.rgb * inColor.rgb * (255.0 / 128.0) + vec3(inColor.a);
            col.a = tcc ? (inColor.a + tex.a) : inColor.a;
        } else {
            col.rgb = tex.rgb * inColor.rgb * (255.0 / 128.0) + vec3(inColor.a);
            col.a = tcc ? tex.a : inColor.a;
        }
    }

    col = clamp(col, 0.0, 1.0);

    uint ate = (flags.y >> 2u) & 1u;
    if (ate != 0u) {
        uint atst = (flags.y >> 3u) & 7u;
        uint afail = (flags.y >> 6u) & 3u;
        uint aref = (flags.y >> 8u) & 255u;
        uint a255 = uint(clamp(floor(col.a * 255.0 + 0.5), 0.0, 255.0));
        bool pass = true;

        if (atst == 0u) pass = false;
        else if (atst == 1u) pass = true;
        else if (atst == 2u) pass = (a255 < aref);
        else if (atst == 3u) pass = (a255 <= aref);
        else if (atst == 4u) pass = (a255 == aref);
        else if (atst == 5u) pass = (a255 >= aref);
        else if (atst == 6u) pass = (a255 > aref);
        else pass = (a255 != aref);

        uint fbOnlyPass = (flags.y >> 18u) & 3u;
        if (fbOnlyPass == 1u) {
            /* Pass 1 of AFAIL=FB_ONLY: keep only passing opaque pixels (writes color + depth) */
            if (!pass) discard;
        } else if (fbOnlyPass == 2u) {
            /* Pass 2 of AFAIL=FB_ONLY: keep only failing translucent pixels (writes color only, no depth) */
            if (pass) discard;
        } else if (!pass && (afail == 0u || (afail == 2u && atst != 0u))) {
            discard;
        }
    }

    if ((gsFlags & 2u) != 0u) {
        vec3 fogRgb = vec3(float(flags.w & 255u), float((flags.w >> 8u) & 255u), float((flags.w >> 16u) & 255u)) * (1.0 / 255.0);
        col.rgb = mix(fogRgb, col.rgb, clamp(inFog, 0.0, 1.0));
    }

    uint alphaMode = (flags.y >> 20u) & 7u;
    if ((flags.z & 128u) != 0u && (gsFlags & 4u) != 0u) {
        /* The picture of the last frame drawn again: the GS cuts fractions off where the hardware rounds, and over many frames
         * that adds up to a much darker picture. The blend rounds too, so half a step is taken away before it. */
        float share = alphaMode == 1u ? min(col.a * (255.0 / 128.0), 1.0) : float(flags.w >> 24u) * (1.0 / 128.0);
        col.rgb = floor(col.rgb * 255.0 + 0.01) * (1.0 / 255.0);
        if (share > 0.0) {
            col.rgb = max(col.rgb - vec3(0.498 / 255.0) / share, vec3(0.0));
        }
    }
    uint side = (flags.y >> 23u) & 3u;      /* 1: only alpha up to 128, 2: only above */
    if (side != 0u && (side == 2u) != (col.a * 255.0 > 128.5)) {
        discard;
    }
    if (alphaMode == 1u) {
        col.a = clamp(col.a * (255.0 / 128.0), 0.0, 1.0);
    } else if (alphaMode == 2u) {
        /* PS2 alpha 0x41: (Cd - Cs) * As + Cd => output (1 - Cs) * As multiplied by DST_COLOR + DST_COLOR */
        float as = clamp(col.a * (255.0 / 128.0), 0.0, 1.0);
        col.rgb = max(vec3(as) - col.rgb * as, vec3(0.0));
        col.a = as;
    } else if (alphaMode == 3u) {
        /* PS2 additive/subtractive with As in [0..255]/128 (up to 1.992x): pre-multiply RGB by unclamped As/128 */
        float as = col.a * (255.0 / 128.0);
        col.rgb = clamp(col.rgb * as, vec3(0.0), vec3(1.0));
        col.a = clamp(as, 0.0, 1.0);
    } else if (alphaMode == 4u) {
        /* PS2 src-alpha blend with As > 128: (Cs - Cd) * (1 + t) + Cd = Cs * (1 + t) - Cd * t */
        float as = col.a * (255.0 / 128.0);
        float t = clamp(as - 1.0, 0.0, 1.0);
        col.rgb = clamp(col.rgb * (1.0 + t), vec3(0.0), vec3(1.0));
        col.a = t;
    } else if (alphaMode == 5u) {
        /* What alphaMode 4 clipped */
        col.rgb = clamp(col.rgb * (col.a * (255.0 / 128.0)) - 1.0, vec3(0.0), vec3(1.0));
    } else if ((gsFlags & 512u) != 0u) {
        col.a = max(col.a, 128.0 / 255.0);
    }

    outColor = col;
}
