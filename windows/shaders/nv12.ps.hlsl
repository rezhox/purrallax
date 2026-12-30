cbuffer Params { float2 uv_scale; float2 uv_offset; };
Texture2DArray tex_y : register(t0);
Texture2DArray tex_uv : register(t1);
SamplerState samp : register(s0);
struct VSOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
float4 main(VSOut i) : SV_TARGET {
    float2 uv = i.uv * uv_scale + uv_offset;
    float y = (tex_y.Sample(samp, float3(uv, 0.f)).r - (16.f / 255.f)) * (255.f / 219.f);
    float2 c = (tex_uv.Sample(samp, float3(uv, 0.f)).rg - (128.f / 255.f)) * (255.f / 224.f);
    return float4(saturate(float3(
        y + 1.5748f * c.y,
        y - 0.1873f * c.x - 0.4681f * c.y,
        y + 1.8556f * c.x)), 1.f);
}
