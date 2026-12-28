// Real frame -> optical flow input. The flow extent is the video's, or half of
// it above 1080p; the bilinear tap is then an exact 2x2 average.
Texture2D<float4> frame : register(t0);
RWTexture2D<unorm float4> output : register(u0);
SamplerState pointClamp : register(s0);
SamplerState linearClamp : register(s1);
cbuffer Constants : register(b0) { uint flowW; uint flowH; };

[numthreads(16, 16, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= flowW || id.y >= flowH) return;
    const float2 uv = (float2(id.xy) + 0.5) / float2(flowW, flowH);
    output[id.xy] = float4(frame.SampleLevel(linearClamp, uv, 0).rgb, 1.0);
}
