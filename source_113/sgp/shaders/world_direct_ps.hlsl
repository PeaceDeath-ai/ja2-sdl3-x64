// world_direct_ps.hlsl - pixel stage for the GPU world sprite pass (16bpp "direct" pool).
//
// WHY A SEPARATE SHADER
//   world_ps.hlsl serves the indexed 8bpp pool, whose texels are palette INDICES
//   that need a shade-grid lookup to become colour. The direct pool is the
//   opposite: the texels are already final colour. The atlas deliberately keeps
//   the two in separate page pools (SpriteAtlas.cpp m_IndexedPages / m_DirectPages)
//   precisely so a single draw call binds one payload format, so the two cannot be
//   multiplexed through one pixel stage.
//
// WHY THERE IS NO SHADE MATH HERE - THE MOST IMPORTANT THING IN THIS FILE
//   It is tempting to darken these sprites by shade level, and that would be wrong.
//   Shade is already baked into these pixels on the CPU side: 16bpp regions are
//   expanded through ConvertVObjectRegionTo16BPP() in vobject.cpp, which walks a
//   16bpp shade palette, and p16BPPObject[] holds one entry per (region, shade)
//   pair - Get16BPPObjectForIndex() matches on BOTH usRegionIndex and ubShadeLevel
//   for exactly that reason. By the time a direct sprite reaches the atlas, the
//   correct shade is in the RGB values.
//
//   Applying any brightness factor here would darken an already-shaded sprite a
//   second time, so a merc standing in shadow would be dimmer than the CPU blit it
//   is supposed to match. InShade is therefore deliberately ignored below. The
//   whole point of the shade grid for the indexed pool is parity with pShades[];
//   parity here comes from not touching the pixels at all.
//
// ATLAS ENCODING CONTRACT (must match SpriteAtlas.cpp exactly):
//   Direct pages are R8G8B8A8_UNORM. The uploader expands the source RGB565 to
//   full 8-bit channels and writes alpha 0xFF, so alpha is opaque throughout.
//   The same nearest sampler is used as the indexed pass: these are pixel-art
//   sprites and any filtering would soften them.
//
// SDL 3.4 binds every fragment texture as a texture+sampler PAIR via
// SDL_BindGPUFragmentSamplers, and a direct sprite needs only the page, so this
// shader declares a single pair. The indexed pass needs two because it also reads
// the shade grid. Slot 0 is the page in both, so the C++ side binds slot 0
// regardless of which pipeline is current.

Texture2D<float4> direct_tex : register(t0, space2);  // R8G8B8A8_UNORM direct page
SamplerState      direct_smp : register(s0, space2);

struct GPULightData {
    float2 pos;
    float  radius;
    float  intensity;
    float4 color;
};

cbuffer LightConstants : register(b0, space3) {
    float4 ambient_light;
    uint   num_lights;
    float3 light_padding;
    GPULightData lights[16];
};

struct PS_INPUT {
    float4 pos      : SV_Position;
    float2 uv       : TEXCOORD0;
    nointerpolation uint shade   : TEXCOORD1;  // ignored on purpose, see above
    nointerpolation uint palette : TEXCOORD2;  // ignored, no palette for direct sprites
};

// ACES filmic tonemapping curve for cinematic HDR look
float3 ACESFilm(float3 x) {
    float a = 2.51f;
    float b = 0.03f;
    float c = 2.43f;
    float d = 0.59f;
    float e = 0.14f;
    return saturate((x * (a * x + b)) / (x * (c * x + d) + e));
}

float4 ps_main(PS_INPUT input) : SV_Target {
    float4 baseColor = direct_tex.Sample(direct_smp, input.uv);
    if (ambient_light.a > 0.5f && num_lights > 0u) {
        float3 dynLight = float3(0.0f, 0.0f, 0.0f);
        uint count = min(num_lights, 16u);
        for (uint i = 0u; i < count; ++i) {
            float dist = distance(input.pos.xy, lights[i].pos);
            if (dist < lights[i].radius && lights[i].radius > 0.0f) {
                float atten = 1.0f - smoothstep(0.0f, lights[i].radius, dist);
                dynLight += lights[i].color.rgb * (atten * lights[i].intensity);
            }
        }
        baseColor.rgb = saturate(baseColor.rgb + dynLight * baseColor.rgb);
    }
    if (ambient_light.a >= 1.5f) {
        float3 lin = pow(max(float3(0.0f, 0.0f, 0.0f), baseColor.rgb), 2.2f);
        float3 mapped = ACESFilm(lin * 1.1f);
        baseColor.rgb = saturate(pow(mapped, 1.0f / 2.2f));
    }
    return baseColor;
}
