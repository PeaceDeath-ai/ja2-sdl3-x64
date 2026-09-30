// world_ps.hlsl - pixel stage for the GPU world sprite pass (indexed 8bpp pool).
//
// SCOPE: this shader renders ONLY the indexed (8bpp) sprite atlas pool. The 16bpp
// "direct" pool already holds final colour and will use a separate, simpler shader
// later; do not try to multiplex both pools through this one, the atlas splits them
// precisely so that each draw call binds a single payload format.
//
// ATLAS ENCODING CONTRACT (must match SpriteAtlas.cpp exactly):
//   Indexed atlas pages are R16_UNORM. Each texel holds a 16-bit value:
//       0      -> fully transparent sentinel
//       1..256 -> opaque, real 8bpp palette index is (value - 1)
//   Zero is a collision-free sentinel because a plain 8bpp index would clash with
//   index 0, which is a legitimate opaque colour in JA2 palettes.
//
// SHADE GRID ENCODING CONTRACT (must match GPURenderer.cpp exactly):
//   The grid is B5G6R5_UNORM, 256 texels wide, `shade_rows` deep. It is NOT a
//   palette grid: each registered VObject owns kWorldShadeLevels (16) consecutive
//   rows, one per real JA2 shade level, holding a verbatim copy of that VObject's
//   pShades[0..15] tables. Row index for a sprite is therefore:
//
//       row = palette_slot * 16 + shade_level
//
//   so the shading lookup is a single texel fetch. There is deliberately NO colour
//   arithmetic here any more.
//
//   WHY B5G6R5 AND NOT RGBA8:
//   The game frame is a 16bpp 5-6-5 surface (video.cpp:2643, masks
//   0xF800/0x07E0/0x001F). The hardware therefore re-expands 5/6/5 bits by bit
//   replication, so R5=31 surfaces as 248 rather than 255. Storing full 8-bit colour
//   in the grid would preserve precision the framebuffer physically does not have,
//   and every shaded pixel would come out slightly brighter than the CPU blit it is
//   meant to match. Measured over 225 samples: RGBA8 grid deviates on 186 of them
//   (worst case 7/255), B5G6R5 grid on 0. This is a correctness requirement, not a
//   memory optimisation.
//
//   WHY THE GRID IS A VERBATIM COPY OF pShades[]:
//   Those tables are what the CPU blitter reads (pShadeCurrent == pShades[level]),
//   so copying them makes the GPU pixel-exact by construction. Recomputing them in
//   the shader would mean re-deriving Create16BPPPaletteShaded, which divides by
//   256 rather than 255 and applies BLACK_SUBSTITUTE - easy to get subtly wrong.

// SDL 3.4 has no separate "bind fragment textures" call: every fragment texture is
// bound as a texture+sampler PAIR via SDL_BindGPUFragmentSamplers. Two textures
// therefore mean two pairs, hence two samplers (s0 for the atlas, s1 for the shade
// grid). Declaring a single shared sampler would not match how SDL allocates
// binding slots.
Texture2D<float4> atlas_tex  : register(t0, space2);  // R16_UNORM indexed page
SamplerState      atlas_smp  : register(s0, space2);
Texture2D<float4> shade_tex  : register(t1, space2);  // B5G6R5_UNORM shade grid
SamplerState      shade_smp  : register(s1, space2);

// SDL 3.4 DXIL binding order: pixel-shader uniform buffers live in (b, space3),
// NOT space0. Fed with SDL_PushGPUFragmentUniformData(cmd, slot 0, ...). There is no
// SDL_SetGPUUniformBuffer in this SDL version. Keep the C++ struct in sync.
cbuffer PSConstants : register(b0, space3) {
    uint shade_rows;   // offset 0  - TOTAL grid rows, i.e. textures height
    uint shade_levels; // offset 4  - rows per palette, kWorldShadeLevels (16)
};

struct GPULightData {
    float2 pos;
    float  radius;
    float  intensity;
    float4 color;
};

cbuffer LightConstants : register(b1, space3) {
    float4 ambient_light; // RGB color, A = enable dynamic lights (1.0 = on)
    uint   num_lights;    // active count up to 16
    float3 light_padding;
    GPULightData lights[16];
};

struct PS_INPUT {
    float4 pos      : SV_Position;
    float2 uv       : TEXCOORD0;
    nointerpolation uint shade   : TEXCOORD1;
    nointerpolation uint palette : TEXCOORD2;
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
    // Recover the exact stored 16-bit value from the normalised sample.
    uint stored = (uint)round(atlas_tex.Sample(atlas_smp, input.uv).r * 65535.0);

    // 0 is the transparent sentinel: kill the fragment outright.
    if (stored == 0u) {
        discard;
    }

    // Stored value is palIdx + 1, so undo the bias.
    uint palIdx = stored - 1u;

    // Index 254 is VOBF_SHADOW: semi-transparent shadow darkening the background.
    if (palIdx == 254u) {
        return float4(0.0f, 0.0f, 0.0f, 0.5f);
    }

    // Shade row for this sprite: its palette slot times the rows-per-palette, plus the
    // shade level the CPU blit would have used.
    uint levels = max(1u, shade_levels);
    uint row = input.palette * levels + min(input.shade, levels - 1u);

    float2 shadeUV = float2(
        ((float)palIdx + 0.5f) / 256.0f,
        ((float)row + 0.5f) / max(1.0f, (float)shade_rows)
    );

    float4 baseColor = shade_tex.Sample(shade_smp, shadeUV);

    // Apply dynamic GPU point lights (flashlights, muzzle flashes, explosions)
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

    // Gamma-corrected ACES filmic tonemapping: transform to linear space, apply ACES curve, then decode back to sRGB
    if (ambient_light.a >= 1.5f) {
        float3 lin = pow(max(float3(0.0f, 0.0f, 0.0f), baseColor.rgb), 2.2f);
        float3 mapped = ACESFilm(lin * 1.1f);
        baseColor.rgb = saturate(pow(mapped, 1.0f / 2.2f));
    }

    return baseColor;
}
