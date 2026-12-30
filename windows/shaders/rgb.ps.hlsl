cbuffer Params { float2 uv_scale; float2 uv_offset; };
Texture2D tex;
SamplerState samp;
struct VSOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
float4 main(VSOut i) : SV_TARGET {
    return float4(tex.Sample(samp, i.uv * uv_scale + uv_offset).rgb, 1.f);
}
