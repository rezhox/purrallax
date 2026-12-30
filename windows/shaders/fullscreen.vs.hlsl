struct VSOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
VSOut main(float2 p : POSITION, float2 uv : TEXCOORD0) {
    VSOut o;
    o.pos = float4(p, 0.f, 1.f);
    o.uv = uv;
    return o;
}
