Texture2D<float4> scene_tex : register(t0, space2);
SamplerState      scene_smp : register(s0, space2);

cbuffer UIGlassPSConstants : register(b0, space3) {
    float2 invScreenSize;
    float  timeSec;
    float  pad;
};

struct PS_INPUT {
    float4 pos         : SV_Position;
    float2 localPos    : TEXCOORD0;
    float2 halfSize    : TEXCOORD1;
    float2 screenUV    : TEXCOORD2;
    float4 tintColor   : TEXCOORD3;
    float4 borderColor : TEXCOORD4;
    float4 accentColor : TEXCOORD5;
    float4 params      : TEXCOORD6;
};

float sdRoundedBox(float2 p, float2 b, float r) {
    float rr = min(r, min(b.x, b.y));
    float2 q = abs(p) - b + rr;
    return length(max(q, 0.0f)) + min(max(q.x, q.y), 0.0f) - rr;
}

float hash21(float2 p) {
    p = frac(p * float2(127.1f, 311.7f));
    p += dot(p, p + 34.5f);
    return frac(p.x * p.y);
}

float noise2(float2 p) {
    float2 i = floor(p);
    float2 f = frac(p);
    float2 u = f * f * (3.0f - 2.0f * f);
    return lerp(lerp(hash21(i), hash21(i + float2(1.0f, 0.0f)), u.x),
                lerp(hash21(i + float2(0.0f, 1.0f)), hash21(i + float2(1.0f, 1.0f)), u.x), u.y);
}

float fbm3(float2 p) {
    float v = 0.0f;
    float a = 0.5f;
    [unroll]
    for (int i = 0; i < 3; ++i) {
        v += a * noise2(p);
        p = p * 2.04f + float2(11.3f, 7.9f);
        a *= 0.5f;
    }
    return v;
}

float3 sampleBlurredScene(float2 uv, float radiusPx) {
    float2 px = invScreenSize * radiusPx;
    float3 acc  = scene_tex.Sample(scene_smp, clamp(uv + float2( px.x,  px.y), 0.001f, 0.999f)).rgb;
    acc        += scene_tex.Sample(scene_smp, clamp(uv + float2(-px.x,  px.y), 0.001f, 0.999f)).rgb;
    acc        += scene_tex.Sample(scene_smp, clamp(uv + float2( px.x, -px.y), 0.001f, 0.999f)).rgb;
    acc        += scene_tex.Sample(scene_smp, clamp(uv + float2(-px.x, -px.y), 0.001f, 0.999f)).rgb;
    return acc * 0.25f;
}

float4 ps_main(PS_INPUT input) : SV_Target {
    float radius      = input.params.x;
    float style       = input.params.y;
    float rawProgress = input.params.z;
    float progress    = saturate(rawProgress);
    float segments    = input.params.w;

    // Style 3: Lightweight analytical dark fallback backdrop (no heavy per-pixel fBm noise)
    if (style > 2.5f && style < 3.5f) {
        float2 uv = saturate(input.screenUV);
        float vig = saturate(1.0f - dot(uv - 0.5f, uv - 0.5f) * 1.15f);
        int theme = (int)floor(segments + 0.5f);
        float3 baseCol;

        if (theme == 1) {
            baseCol = lerp(float3(0.012f, 0.022f, 0.042f), float3(0.022f, 0.048f, 0.084f), vig);
            float2 maj = abs(frac(input.pos.xy / 128.0f) - 0.5f);
            float majGrid = 1.0f - smoothstep(0.484f, 0.496f, max(maj.x, maj.y));
            baseCol += float3(0.05f, 0.18f, 0.32f) * majGrid * 0.18f;
            return float4(baseCol, saturate(input.tintColor.a));
        }
        else if (theme == 2) {
            baseCol = lerp(float3(0.010f, 0.016f, 0.030f), float3(0.020f, 0.040f, 0.074f), vig);
            float2 gm = abs(frac(input.pos.xy / 48.0f) - 0.5f);
            float grid2 = 1.0f - smoothstep(0.480f, 0.496f, max(gm.x, gm.y));
            baseCol += float3(0.07f, 0.20f, 0.40f) * grid2 * 0.08f;
            return float4(baseCol, saturate(input.tintColor.a));
        }

        baseCol = lerp(float3(0.014f, 0.018f, 0.026f), float3(0.032f, 0.044f, 0.064f), vig);
        float2 gx = abs(frac(input.pos.xy / 80.0f) - 0.5f);
        float grid = (1.0f - smoothstep(0.480f, 0.496f, max(gx.x, gx.y))) * 0.045f;
        baseCol += float3(0.14f, 0.28f, 0.42f) * grid;
        return float4(baseCol, saturate(input.tintColor.a));
    }

    // Style 4: Fast darkened vignette tint / modal backdrop (0 texture reads when alpha < 0.92)
    if (style >= 3.5f && style < 4.5f) {
        float2 d = input.screenUV - 0.5f;
        float distSq = dot(d, d);
        if (input.tintColor.a < 0.92f) {
            float vigDark = saturate(0.42f + distSq * 0.85f) * input.tintColor.a;
            return float4(float3(0.018f, 0.026f, 0.040f), vigDark);
        }
        float3 blurBg = sampleBlurredScene(input.screenUV, 3.5f);
        float vig = saturate(1.0f - distSq * 0.65f);
        float3 col = blurBg * (0.56f * vig) + input.tintColor.rgb * 0.24f;
        return float4(col, saturate(input.tintColor.a));
    }

    // Style 6: Animated Minimalist Tactical Holographic Reticle
    if (style >= 5.5f && style < 6.5f) {
        float outerR = min(input.halfSize.x, input.halfSize.y);
        float distC  = length(input.localPos);
        if (distC > outerR + 10.0f) discard;

        // Subtle breathing dispersion ring
        float breath = 1.0f + 0.024f * sin(timeSec * 3.8f);
        float ringR  = outerR * 0.92f * breath;
        float dRing  = abs(distC - ringR);
        float ringCore = 1.0f - smoothstep(0.45f, 1.35f, dRing);
        float ringGlow = exp(-dRing * 0.65f) * 0.30f;

        // 4 rotating tactical lock-on corner brackets (slow down as accuracy approaches lock)
        float theta = atan2(input.localPos.y, input.localPos.x);
        float rotSpeed = lerp(1.45f, 0.22f, progress);
        float arcMask = smoothstep(0.68f, 0.80f, abs(cos(2.0f * (theta + timeSec * rotSpeed))));
        float arcR = outerR + 3.2f - 1.2f * progress;
        float dArc = abs(distC - arcR);
        float brackets = (1.0f - smoothstep(0.45f, 1.35f, dArc)) * arcMask;
        float bracketsGlow = exp(-dArc * 0.85f) * arcMask * 0.28f;

        // Clean minimalist crosshair ticks with center gap
        float gapIn  = 4.0f;
        float gapOut = max(gapIn + 2.0f, ringR * 0.72f);
        float onAxisH = (1.0f - smoothstep(0.40f, 1.15f, abs(input.localPos.y))) *
                        smoothstep(gapIn - 0.5f, gapIn + 0.8f, abs(input.localPos.x)) *
                        (1.0f - smoothstep(gapOut - 0.8f, gapOut + 0.8f, abs(input.localPos.x)));
        float onAxisV = (1.0f - smoothstep(0.40f, 1.15f, abs(input.localPos.x))) *
                        smoothstep(gapIn - 0.5f, gapIn + 0.8f, abs(input.localPos.y)) *
                        (1.0f - smoothstep(gapOut - 0.8f, gapOut + 0.8f, abs(input.localPos.y)));
        float ticks = max(onAxisH, onAxisV) * 0.80f;

        // Crisp holographic center dot
        float dotCore = 1.0f - smoothstep(0.70f, 1.45f, distC);
        float dotGlow = exp(-distC * 1.15f) * 0.70f;

        // Optional aim-click ticks along bottom arc (segments >= 1.0)
        float aimTicks = 0.0f;
        if (segments >= 1.0f) {
            float pulse = 0.75f + 0.25f * sin(timeSec * 6.0f);
            float dAim = abs(distC - (ringR - 3.0f));
            float bottomArc = smoothstep(0.45f, 0.75f, sin(theta));
            float tickPat = smoothstep(0.35f, 0.65f, cos(theta * min(segments, 8.0f) * 3.0f));
            aimTicks = (1.0f - smoothstep(0.4f, 1.2f, dAim)) * bottomArc * tickPat * pulse * 0.85f;
        }

        float totalA = saturate(ringCore + ringGlow + brackets + bracketsGlow + ticks + dotCore + dotGlow + aimTicks);
        float3 col = input.accentColor.rgb * (0.95f + 0.25f * dotCore + 0.20f * ringCore) + input.borderColor.rgb * (brackets * 0.55f + aimTicks * 0.65f);
        return float4(col, totalA * saturate(input.tintColor.a));
    }

    // Style 5: Circular OLED Button & Segmented Radial Wheel Menu
    if (style >= 4.5f && style < 5.5f) {
        float outerR = min(input.halfSize.x, input.halfSize.y);
        float distC = length(input.localPos);

        // Mode A: Radial Wheel Ring (segments >= 2.0)
        if (segments >= 2.0f) {
            float innerR = outerR * 0.28f;
            float dRing = max(distC - outerR, innerR - distC);
            if (dRing > 13.5f) discard;

            float shadowA = (dRing > 0.0f) ? exp(-dRing * 0.30f) * 0.52f * input.tintColor.a : 0.0f;
            float ringMask = 1.0f - smoothstep(-0.75f, 0.75f, dRing);

            float3 sceneBlur = sampleBlurredScene(input.screenUV, 5.5f);
            float3 bodyCol = lerp(sceneBlur * 0.42f, input.tintColor.rgb * 1.05f, clamp(input.tintColor.a, 0.45f, 0.90f));

            // Angle 0 at 12 o'clock, increasing clockwise (matches C++ atan2(dx, -dy))
            float theta = atan2(input.localPos.x, -input.localPos.y);
            if (theta < 0.0f) theta += 6.2831853f;
            float sliceAngle = 6.2831853f / segments;
            float curSlice = floor(theta / sliceAngle);

            // Slice boundary grooves
            float inSlice = frac(theta / sliceAngle);
            float edgeAngularPx = min(inSlice, 1.0f - inSlice) * sliceAngle * max(distC, 1.0f);
            float divLine = 1.0f - smoothstep(0.6f, 1.8f, edgeAngularPx);
            bodyCol = lerp(bodyCol, input.borderColor.rgb * 0.55f, divLine * 0.55f);

            // Highlight hovered wedge when rawProgress >= 0
            if (rawProgress >= 0.0f) {
                float hovSlice = floor(saturate(rawProgress) * segments);
                if (abs(curSlice - hovSlice) < 0.5f) {
                    float radGrad = saturate((distC - innerR) / max(outerR - innerR, 1.0f));
                    bodyCol += input.accentColor.rgb * (0.28f + 0.22f * radGrad);
                }
            }

            // Crisp outer & inner neon ring rims
            float rimMask = smoothstep(-1.8f, -0.3f, dRing) * (1.0f - smoothstep(-0.2f, 0.8f, dRing));
            bodyCol = lerp(bodyCol, input.borderColor.rgb, saturate(rimMask * input.borderColor.a));

            float outAlpha = saturate(max(ringMask * max(input.tintColor.a, 0.88f), shadowA));
            return float4(lerp(float3(0.0f, 0.0f, 0.0f), bodyCol, ringMask), outAlpha);
        }

        // Mode B: Circular Corner Trigger Button (segments < 2.0)
        float dCirc = distC - outerR;
        if (dCirc > 13.5f) discard;
        float shadowC = (dCirc > 0.0f) ? exp(-dCirc * 0.30f) * 0.52f * input.tintColor.a : 0.0f;
        float circMask = 1.0f - smoothstep(-0.75f, 0.75f, dCirc);

        float3 sceneBlur = sampleBlurredScene(input.screenUV, 5.0f);
        float3 col = lerp(sceneBlur * 0.42f, input.tintColor.rgb * 1.10f, clamp(input.tintColor.a, 0.45f, 0.90f));
        // Subtle glowing stacked-layers diamond glyph inside button
        float2 ap = abs(input.localPos);
        float diamond1 = abs((ap.x + ap.y) - outerR * 0.44f);
        float diamond2 = abs((ap.x + ap.y) - outerR * 0.22f);
        float glyph = (1.0f - smoothstep(0.8f, 1.8f, diamond1)) * 0.85f + (1.0f - smoothstep(0.8f, 1.8f, diamond2)) * 0.55f;
        col += input.accentColor.rgb * glyph * 0.75f;

        float ringRim = smoothstep(-1.8f, -0.3f, dCirc) * (1.0f - smoothstep(-0.2f, 0.8f, dCirc));
        float pulse = (rawProgress > 0.5f) ? (0.95f + 0.35f * sin(timeSec * 4.0f)) : 1.0f;
        col = lerp(col, input.borderColor.rgb * pulse, saturate(ringRim * input.borderColor.a));

        float outAlpha = saturate(max(circMask * max(input.tintColor.a, 0.90f), shadowC));
        return float4(lerp(float3(0.0f, 0.0f, 0.0f), col, circMask), outAlpha);
    }

    float dist = sdRoundedBox(input.localPos, input.halfSize, radius);

    // Style 2: Glowing neon progress bar (supports both horizontal & vertical meters!)
    if (style > 1.5f && style < 2.5f) {
        if (dist > 3.0f) discard;
        float bodyMask = 1.0f - smoothstep(-0.65f, 0.65f, dist);
        float shMask = (dist > 0.0f) ? exp(-dist * 0.85f) * 0.42f : 0.0f;

        float u = saturate((input.localPos.x + input.halfSize.x) / max(input.halfSize.x * 2.0f, 1.0f));
        float v = saturate((input.localPos.y + input.halfSize.y) / max(input.halfSize.y * 2.0f, 1.0f));
        bool isVert = (input.halfSize.y > input.halfSize.x * 1.25f);
        float axis = isVert ? (1.0f - v) : u;
        float crossAxis = isVert ? u : v;

        float3 trackCol = float3(0.022f, 0.028f, 0.038f);
        float fillMask = 1.0f - smoothstep(progress - 0.015f, progress + 0.005f, axis);
        float sheen = 0.85f + 0.32f * (1.0f - crossAxis);
        float headGlow = exp(-abs(axis - progress) * 28.0f) * step(0.02f, progress) * 0.48f;
        float3 fillCol = input.accentColor.rgb * (sheen + headGlow);

        // Optional clean segment dividers (e.g. 50-AP blocks)
        float segGap = 1.0f;
        if (segments >= 2.0f) {
            float sPhase = abs(frac(axis * segments) - 0.5f);
            segGap = smoothstep(0.40f, 0.48f, sPhase);
            segGap = 1.0f - segGap * 0.65f;
        }

        float3 barRgb = lerp(trackCol, fillCol, fillMask) * segGap;
        float rim = smoothstep(-1.4f, -0.1f, dist) * 0.35f;
        barRgb += input.borderColor.rgb * rim;

        float outAlpha = max(bodyMask * input.tintColor.a, shMask);
        float3 outRgb = (dist <= 0.0f) ? barRgb : float3(0.0f, 0.0f, 0.0f);
        return float4(outRgb, outAlpha);
    }

    // Style 0 & 1: Floating OLED Frosted Glass Panel (+ Active animated neon sheen for style 1)
    if (dist > 13.5f) discard;

    // Soft drop shadow outside the rounded rectangle
    float shadowAlpha = (dist > 0.0f) ? exp(-dist * 0.28f) * 0.48f * input.tintColor.a : 0.0f;
    float innerMask = 1.0f - smoothstep(-0.75f, 0.75f, dist);

    // Fast single-tap tinted OLED glass underneath (no expensive 9-tap loop)
    float3 sceneBlur = scene_tex.Sample(scene_smp, clamp(input.screenUV, 0.001f, 0.999f)).rgb;
    float2 normLocal = input.localPos / max(input.halfSize, float2(1.0f, 1.0f));
    float gradY = saturate(0.5f - normLocal.y * 0.5f);

    // Deep dark OLED graphite glass tint
    float3 glassTint = input.tintColor.rgb * lerp(0.86f, 1.16f, gradY);
    float3 bodyCol = lerp(sceneBlur * 0.44f, glassTint, clamp(input.tintColor.a, 0.45f, 0.92f));

    // Top specular glass edge highlight + subtle accent top glow
    float topHighlight = smoothstep(-1.0f, -0.45f, normLocal.y) * smoothstep(2.6f, 0.6f, input.halfSize.y + input.localPos.y);
    bodyCol += float3(0.09f, 0.12f, 0.17f) * topHighlight;
    bodyCol += input.accentColor.rgb * (input.accentColor.a * 0.16f * pow(saturate(gradY), 2.0f));

    // Crisp 1.2px neon/metallic border with lightweight animation on active cards (style == 1)
    float borderBand = smoothstep(-1.6f, -0.45f, dist) * (1.0f - smoothstep(-0.35f, 0.65f, dist));
    float borderPulse = 1.0f;
    if (style > 0.5f && style < 1.5f) {
        float sweep = 0.5f + 0.5f * sin((normLocal.x + normLocal.y) * 2.2f - timeSec * 2.6f);
        borderPulse = lerp(0.90f, 1.38f, sweep * input.borderColor.a);
    }
    bodyCol = lerp(bodyCol, input.borderColor.rgb * borderPulse, saturate(borderBand * input.borderColor.a));

    float outAlpha = saturate(max(innerMask * max(input.tintColor.a, 0.88f), shadowAlpha));
    float3 outColor = lerp(float3(0.0f, 0.0f, 0.0f), bodyCol, innerMask);
    return float4(outColor, outAlpha);
}
