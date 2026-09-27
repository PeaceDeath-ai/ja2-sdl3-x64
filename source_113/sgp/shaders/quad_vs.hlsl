cbuffer Frame : register(b0, space1) {
    float4 ndc_rect;
};

struct VSOutput {
    float4 pos : SV_Position;
    float2 uv : TEXCOORD;
};

VSOutput vs_main(uint id : SV_VertexID) {
    VSOutput output;
    float2 uv = float2(id & 1, id >> 1);
    output.uv = uv;
    output.pos = float4(
        ndc_rect.x + (ndc_rect.z - ndc_rect.x) * uv.x,
        ndc_rect.y + (ndc_rect.w - ndc_rect.y) * uv.y,
        0.0, 1.0
    );
    return output;
}
