#version 450
/* Unified post-processing pass: 32-bit de-banding, AMD FidelityFX CAS, subtle bloom composite,
 * optional vibrance / color grading, and optional CRT / Trinitron scanlines. */
#ifdef FOR_METAL
#define SAMPLED_TEX(n) layout(set = 0, binding = n) uniform sampler2D
#define UNIFORMS layout(std140, set = 0, binding = 0) uniform
#else
#define SAMPLED_TEX(n) layout(set = 2, binding = n) uniform sampler2D
#define UNIFORMS layout(std140, set = 3, binding = 0) uniform
#endif

SAMPLED_TEX(0) sceneTex;
SAMPLED_TEX(1) bloomTex;
UNIFORMS PostParams {
    vec4 size;      /* invTexW, invTexH, uvMaxX, uvMaxY */
    vec4 effects;   /* casSharpness, bloomStrength, colorMode (0..3), crtMode (0..2) */
    vec4 extra;     /* gsScale, activeW, activeH, frameIndex */
    vec4 extra2;    /* aaMode (0=off, 1=FXAA, 2=FXAA High), 0, 0, 0 */
};

layout(location = 0) out vec4 color;

vec3 fetchScene(vec2 uv)
{
    vec2 halfPx = 0.5 * size.xy;
    vec2 uvMax = max(size.zw - halfPx, halfPx);
    return texture(sceneTex, clamp(uv, halfPx, uvMax)).rgb;
}

float hash12(vec2 p)
{
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}

float lumaOf(vec3 c)
{
    return dot(c, vec3(0.299, 0.587, 0.114));
}

/* FXAA 3.11-style edge-directed luma anti-aliasing reusing pre-fetched cardinal neighbors.
 * Returns edge blend strength in outEdgeBlend so CAS can avoid re-sharpening AA edges. */
vec3 applyFXAA(vec2 uv, vec3 rgbM, vec3 rgbN, vec3 rgbS, vec3 rgbW, vec3 rgbE, float mode, out float outEdgeBlend)
{
    vec2 rcp = size.xy;
    outEdgeBlend = 0.0;

    float lumaM = lumaOf(rgbM);
    float lumaN = lumaOf(rgbN);
    float lumaS = lumaOf(rgbS);
    float lumaW = lumaOf(rgbW);
    float lumaE = lumaOf(rgbE);

    float lumaMin = min(lumaM, min(min(lumaN, lumaS), min(lumaW, lumaE)));
    float lumaMax = max(lumaM, max(max(lumaN, lumaS), max(lumaW, lumaE)));
    float range = lumaMax - lumaMin;

    float edgeThresh = mode > 1.5 ? 0.0625 : 0.125;
    float edgeThreshMin = mode > 1.5 ? 0.0312 : 0.0625;
    if (range < max(edgeThreshMin, lumaMax * edgeThresh)) {
        return rgbM;
    }

    float lumaNW = lumaOf(fetchScene(uv + vec2(-rcp.x, -rcp.y)));
    float lumaNE = lumaOf(fetchScene(uv + vec2( rcp.x, -rcp.y)));
    float lumaSW = lumaOf(fetchScene(uv + vec2(-rcp.x,  rcp.y)));
    float lumaSE = lumaOf(fetchScene(uv + vec2( rcp.x,  rcp.y)));

    float lumaNS = lumaN + lumaS;
    float lumaWE = lumaW + lumaE;
    float lumaSub = 2.0 * (lumaNS + lumaWE) + (lumaNW + lumaNE + lumaSW + lumaSE);
    float subpixA = clamp(abs(lumaSub * (1.0 / 12.0) - lumaM) / range, 0.0, 1.0);
    float subpixB = (-2.0 * subpixA + 3.0) * subpixA * subpixA;
    float subpix = subpixB * subpixB * (mode > 1.5 ? 0.70 : 0.45);

    float edgeHorz = abs(-2.0 * lumaW + lumaNW + lumaSW) + abs(-2.0 * lumaM + lumaNS) * 2.0 + abs(-2.0 * lumaE + lumaNE + lumaSE);
    float edgeVert = abs(-2.0 * lumaN + lumaNW + lumaNE) + abs(-2.0 * lumaM + lumaWE) * 2.0 + abs(-2.0 * lumaS + lumaSW + lumaSE);
    bool horzSpan = edgeHorz >= edgeVert;

    float stepLen = horzSpan ? rcp.y : rcp.x;
    float luma1 = horzSpan ? lumaN : lumaW;
    float luma2 = horzSpan ? lumaS : lumaE;
    float grad1 = abs(luma1 - lumaM);
    float grad2 = abs(luma2 - lumaM);
    if (grad1 >= grad2) {
        stepLen = -stepLen;
    }
    float gradScaled = 0.25 * max(grad1, grad2);
    float lumaLocalAvg = 0.5 * ((grad1 >= grad2 ? luma1 : luma2) + lumaM);

    vec2 posB = uv;
    if (horzSpan) {
        posB.y += stepLen * 0.5;
    } else {
        posB.x += stepLen * 0.5;
    }
    vec2 offNP = horzSpan ? vec2(rcp.x, 0.0) : vec2(0.0, rcp.y);
    vec2 posN = posB - offNP;
    vec2 posP = posB + offNP;
    float lumaEndN = lumaOf(fetchScene(posN)) - lumaLocalAvg;
    float lumaEndP = lumaOf(fetchScene(posP)) - lumaLocalAvg;
    bool doneN = abs(lumaEndN) >= gradScaled;
    bool doneP = abs(lumaEndP) >= gradScaled;

    int maxSteps = mode > 1.5 ? 5 : 3;
    for (int i = 0; i < maxSteps; i++) {
        if (!doneN) {
            posN -= offNP * 1.5;
            lumaEndN = lumaOf(fetchScene(posN)) - lumaLocalAvg;
            doneN = abs(lumaEndN) >= gradScaled;
        }
        if (!doneP) {
            posP += offNP * 1.5;
            lumaEndP = lumaOf(fetchScene(posP)) - lumaLocalAvg;
            doneP = abs(lumaEndP) >= gradScaled;
        }
        if (doneN && doneP) {
            break;
        }
    }

    float distN = horzSpan ? (uv.x - posN.x) : (uv.y - posN.y);
    float distP = horzSpan ? (posP.x - uv.x) : (posP.y - uv.y);
    bool isCloserN = distN < distP;
    float distMin = min(distN, distP);
    float spanLen = max(distN + distP, 1e-5);
    bool goodSpan = ((isCloserN ? lumaEndN : lumaEndP) < 0.0) != (lumaM - lumaLocalAvg < 0.0);
    float edgeBlend = goodSpan ? (0.5 - distMin / spanLen) : 0.0;
    float finalOffset = max(edgeBlend, subpix);
    outEdgeBlend = finalOffset;

    vec2 finalUv = uv;
    if (horzSpan) {
        finalUv.y += finalOffset * stepLen;
    } else {
        finalUv.x += finalOffset * stepLen;
    }
    return fetchScene(finalUv);
}

/* Gentle thresholded de-banding for smooth skies, water, and dark gradients without blurring edges. */
vec3 applyDebandFromAvg(vec3 c, vec3 avg)
{
    vec3 diff = abs(c - avg);
    float maxDiff = max(diff.r, max(diff.g, diff.b));
    float threshold = 4.0 / 255.0;
    float blend = 1.0 - smoothstep(threshold * 0.35, threshold, maxDiff);
    vec3 res = mix(c, avg, blend * 0.75);
    /* Subtle triangular dither to prevent 8-bit re-quantization banding */
    float n1 = hash12(gl_FragCoord.xy + vec2(extra.w * 0.17, 0.0));
    float n2 = hash12(gl_FragCoord.xy + vec2(0.0, extra.w * 0.23 + 17.0));
    res += (n1 - n2) * (0.45 / 255.0);
    return clamp(res, 0.0, 1.0);
}

vec3 applyDeband(vec2 uv, vec3 c)
{
    float radius = max(extra.x, 1.0) * 1.5;
    vec2 o = size.xy * radius;
    vec3 a = fetchScene(uv + vec2( o.x,  o.y));
    vec3 b = fetchScene(uv + vec2(-o.x,  o.y));
    vec3 d = fetchScene(uv + vec2( o.x, -o.y));
    vec3 e = fetchScene(uv + vec2(-o.x, -o.y));
    return applyDebandFromAvg(c, (a + b + d + e) * 0.25);
}

/* AMD FidelityFX Contrast Adaptive Sharpening reusing pre-fetched cardinal neighbors. */
vec3 applyCAS(vec2 uv, vec3 c, vec3 n, vec3 s, vec3 w, vec3 e, float sharpness, out vec3 diagAvg)
{
    vec2 dx = vec2(size.x, 0.0);
    vec2 dy = vec2(0.0, size.y);

    vec3 nw = fetchScene(uv - dx - dy);
    vec3 ne = fetchScene(uv + dx - dy);
    vec3 sw = fetchScene(uv - dx + dy);
    vec3 se = fetchScene(uv + dx + dy);
    diagAvg = (nw + ne + sw + se) * 0.25;

    vec3 mn = min(min(min(n, s), min(e, w)), c);
    vec3 mn2 = min(mn, min(min(nw, ne), min(sw, se)));
    mn += mn2;

    vec3 mx = max(max(max(n, s), max(e, w)), c);
    vec3 mx2 = max(mx, max(max(nw, ne), max(sw, se)));
    mx += mx2;

    vec3 rcpM = 1.0 / max(mx, vec3(1e-5));
    vec3 amp = clamp(min(mn, 2.0 - mx) * rcpM, 0.0, 1.0);
    amp = sqrt(amp);

    float peak = -1.0 / mix(8.0, 5.0, clamp(sharpness, 0.0, 1.0));
    vec3 wt = amp * peak;
    vec3 rcpW = 1.0 / (1.0 + 4.0 * wt);
    return clamp((c + (n + s + e + w) * wt) * rcpW, 0.0, 1.0);
}

/* Optional saturation-aware vibrance and subtle micro-contrast. */
vec3 applyColorGrade(vec3 c, float mode)
{
    float vib = mode > 2.5 ? 0.24 : 0.12;
    float contrast = mode > 2.5 ? 0.10 : 0.05;
    float luma = dot(c, vec3(0.2126, 0.7152, 0.0722));
    float mx = max(c.r, max(c.g, c.b));
    float mn = min(c.r, min(c.g, c.b));
    float sat = mx - mn;
    float boost = vib * (1.0 - sat * 0.65);
    c = mix(vec3(luma), c, 1.0 + boost);
    c = clamp(c, 0.0, 1.0);
    vec3 scurve = c * c * (3.0 - 2.0 * c);
    return clamp(mix(c, scurve, contrast), 0.0, 1.0);
}

/* Optional CRT scanlines and Sony Trinitron aperture grille. */
vec3 applyCRT(vec3 c, float mode)
{
    float scale = max(extra.x, 1.0);
    float scanPos = fract(gl_FragCoord.y / scale);
    float dist = abs(scanPos - 0.5) * 2.0;
    float luma = dot(c, vec3(0.2126, 0.7152, 0.0722));
    float beamWidth = mix(0.65, 1.05, luma);
    float scan = exp(-dist * dist * (mode > 1.5 ? 2.6 : 1.5) / beamWidth);
    float scanFloor = mode > 1.5 ? 0.66 : 0.80;
    c *= mix(scanFloor, 1.08, scan);

    if (mode > 1.5) {
        /* Subtle Sony Trinitron vertical aperture grille triad mask */
        float triad = mod(floor(gl_FragCoord.x), 3.0);
        vec3 mask = triad < 0.5 ? vec3(1.06, 0.96, 0.96)
                  : triad < 1.5 ? vec3(0.96, 1.06, 0.96)
                                : vec3(0.96, 0.96, 1.06);
        c *= mask;
        /* Soft CRT corner vignette */
        vec2 norm = (gl_FragCoord.xy / max(extra.yz, vec2(1.0))) * 2.0 - 1.0;
        float vig = 1.0 - dot(norm, norm) * 0.08;
        c *= clamp(vig, 0.82, 1.0);
    }
    return clamp(c, 0.0, 1.0);
}

void main()
{
    vec2 uv = gl_FragCoord.xy * size.xy;
    vec3 col = fetchScene(uv);
    vec3 diagAvg = col;
    bool ranCas = false;
    bool needCard = (extra2.x >= 0.5) || (effects.x > 0.001);
    vec3 n = col, s = col, w = col, e = col;
    float aaEdge = 0.0;

    if (needCard) {
        vec2 dx = vec2(size.x, 0.0);
        vec2 dy = vec2(0.0, size.y);
        n = fetchScene(uv - dy);
        s = fetchScene(uv + dy);
        w = fetchScene(uv - dx);
        e = fetchScene(uv + dx);
    }
    if (extra2.x >= 0.5) {
        col = applyFXAA(uv, col, n, s, w, e, extra2.x, aaEdge);
    }
    if (effects.x > 0.001) {
        float casAmt = effects.x * (1.0 - clamp(aaEdge * 1.5, 0.0, 0.85));
        if (casAmt > 0.01) {
            col = applyCAS(uv, col, n, s, w, e, casAmt, diagAvg);
            ranCas = true;
        }
    }
    if (effects.z >= 0.5) {
        col = ranCas ? applyDebandFromAvg(col, diagAvg) : applyDeband(uv, col);
    }
    if (effects.y > 0.001) {
        vec2 bloomUv = gl_FragCoord.xy / max(extra.yz, vec2(1.0));
        vec3 bloom = texture(bloomTex, clamp(bloomUv, vec2(0.0), vec2(1.0))).rgb;
        col = clamp(col + bloom * effects.y * (1.0 - col * 0.25), 0.0, 1.0);
    }
    if (effects.z >= 1.5) {
        col = applyColorGrade(col, effects.z);
    }
    if (effects.w >= 0.5) {
        col = applyCRT(col, effects.w);
    }
    color = vec4(col, 1.0);
}
