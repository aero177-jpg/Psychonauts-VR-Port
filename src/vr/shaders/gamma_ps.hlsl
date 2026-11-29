// The game's gamma ramp (its Brightness setting, SetGammaRamp) applied to the
// eye images (brightness.cpp): each channel of the back buffer copy (s0)
// looked up in a 256 x 1 texture of the ramp (s1), the entry for value v at
// its texel centre (v * 255 + 0.5) / 256. The back buffer holds gamma-encoded
// colour, as the ramp expects.
//
// Build (from the repository root; the output is checked in):
//   fxc /nologo /T ps_2_0 /E main /Vn kGammaPs /Fh src\vr\shaders\gamma_ps.h src\vr\shaders\gamma_ps.hlsl

sampler2D scene : register(s0);
sampler2D ramp : register(s1);

float4 main(float2 uv : TEXCOORD0) : COLOR0
{
    const float k = 255.0 / 256.0;
    const float b = 0.5 / 256.0;
    float3 c = tex2D(scene, uv).rgb;
    float r = tex2D(ramp, float2(c.r * k + b, 0.5)).r;
    float g = tex2D(ramp, float2(c.g * k + b, 0.5)).g;
    float bl = tex2D(ramp, float2(c.b * k + b, 0.5)).b;
    return float4(r, g, bl, 1.0);
}
