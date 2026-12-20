// One draw per compressed texture. The triangles are already in clip space.
struct Interpolants {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

Interpolants vsMain(float2 position : POSITION, float2 uv : TEXCOORD0) {
    Interpolants v;
    v.position = float4(position, 0.5, 1.0);
    v.uv = uv;
    return v;
}

Texture2D<float4> blockTexture : register(t0);
SamplerState pointClamp : register(s0);

float4 psMain(Interpolants v) : SV_Target0 {
    return blockTexture.Sample(pointClamp, v.uv);
}
