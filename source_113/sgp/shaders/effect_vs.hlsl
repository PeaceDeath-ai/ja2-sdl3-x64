cbuffer EffectVSConstants : register(b0, space1) {
    float4 ndc_rect;    // (x0, y0, x1, y1)
    float2 canvas_size;
    float2 padding;
};

struct VS_INPUT {
    float2 inPos    : TEXCOORD0;
    float2 inSize   : TEXCOORD1;
    float4 inColor  : TEXCOORD2;
    float4 inParams : TEXCOORD3;
};

struct VS_OUTPUT {
    float4 pos      : SV_Position;
    float2 uv       : TEXCOORD0; // [-1, 1] relative to center
    float4 color    : TEXCOORD1;
    float4 params   : TEXCOORD2;
};

VS_OUTPUT vs_main(VS_INPUT input, uint id : SV_VertexID) {
    VS_OUTPUT output;
    
    // Quad corners in [-1, 1] range: 0=(-1,-1), 1=(1,-1), 2=(-1,1), 3=(1,1)
    float2 corner = float2((id & 1) ? 1.0f : -1.0f, (id >> 1) ? 1.0f : -1.0f);
    output.uv = corner;
    
    float2 pixelPos = input.inPos + corner * input.inSize;
    float2 normPos = pixelPos / canvas_size;
    
    float ndcX = lerp(ndc_rect.x, ndc_rect.z, normPos.x);
    float ndcY = lerp(ndc_rect.y, ndc_rect.w, normPos.y);
    
    output.pos = float4(ndcX, ndcY, 0.0f, 1.0f);
    output.color = input.inColor;
    output.params = input.inParams;
    
    return output;
}
