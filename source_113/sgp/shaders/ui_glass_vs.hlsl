cbuffer UIGlassVSConstants : register(b0, space1) {
    float4 ndc_rect;    // (left, top, right, bottom)
    float2 canvas_size; // (SCREEN_WIDTH, SCREEN_HEIGHT)
    float  timeSec;
    float  pad;
};

struct VS_INPUT {
    float4 inRect   : TEXCOORD0; // x, y, w, h in canvas coords
    float4 inTint   : TEXCOORD1; // r, g, b, alpha
    float4 inBorder : TEXCOORD2; // r, g, b, glowStrength
    float4 inAccent : TEXCOORD3; // r, g, b, accentStrength
    float4 inParams : TEXCOORD4; // x=cornerRadius, y=style, z=progress, w=segments
};

struct VS_OUTPUT {
    float4 pos         : SV_Position;
    float2 localPos    : TEXCOORD0;
    float2 halfSize    : TEXCOORD1;
    float2 screenUV    : TEXCOORD2;
    float4 tintColor   : TEXCOORD3;
    float4 borderColor : TEXCOORD4;
    float4 accentColor : TEXCOORD5;
    float4 params      : TEXCOORD6;
};

VS_OUTPUT vs_main(VS_INPUT input, uint id : SV_VertexID) {
    VS_OUTPUT output;

    float2 corner = float2((id & 1) ? 1.0f : -1.0f, (id >> 1) ? 1.0f : -1.0f);
    float2 halfSz = max(input.inRect.zw * 0.5f, float2(1.0f, 1.0f));
    float2 center = input.inRect.xy + halfSz;

    // Expand quad by 14 canvas pixels for soft drop shadow on floating cards/bars & radial ring
    float shadowPad = (input.inParams.y >= 2.5f && input.inParams.y < 4.5f) ? 0.0f : 14.0f;
    float2 local = corner * (halfSz + shadowPad);
    float2 pixelPos = center + local;
    float2 normPos = pixelPos / max(canvas_size, float2(1.0f, 1.0f));

    float ndcX = lerp(ndc_rect.x, ndc_rect.z, normPos.x);
    float ndcY = lerp(ndc_rect.y, ndc_rect.w, normPos.y);
    if (input.inParams.y >= 2.5f && input.inParams.y < 4.5f &&
        input.inRect.x <= 0.5f && input.inRect.y <= 0.5f &&
        input.inRect.z >= canvas_size.x - 1.0f && input.inRect.w >= canvas_size.y - 1.0f) {
        // Fullscreen backdrop & modal tint always spans the entire swapchain (no ultrawide edge gaps)
        ndcX = corner.x;
        ndcY = -corner.y;
    }

    output.pos         = float4(ndcX, ndcY, 0.0f, 1.0f);
    output.localPos    = local;
    output.halfSize    = halfSz;
    output.screenUV    = float2(ndcX * 0.5f + 0.5f, 0.5f - ndcY * 0.5f);
    output.tintColor   = input.inTint;
    output.borderColor = input.inBorder;
    output.accentColor = input.inAccent;
    output.params      = input.inParams;
    return output;
}
