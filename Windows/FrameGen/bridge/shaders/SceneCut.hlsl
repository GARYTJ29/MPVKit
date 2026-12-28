// Is this pair of real frames a cut? flags[0] (64-bit) = 1 if so; the generated
// frames are then replaced through predication, without a CPU readback.
//
// Both frames are averaged down to 64x36 luma cells. Each 8x6-cell block of the
// current frame is searched in the previous one (about a fifth of the picture
// either way), mostly ignoring brightness. Whatever moved finds itself again,
// after a cut hardly anything does: the score is what is left unexplained,
// relative to the contrast there was to explain.
//
// Threshold from 8 minutes of film (Tears of Steel, Sintel trailer): it misses
// about 3 of 100 cuts, mostly between similar pictures, and takes the odd light
// flash for one, which only repeats a frame. Veyra's own test (histogram and
// frame difference) found 7.
Texture2D<float4> previousFrame : register(t0);
Texture2D<float4> currentFrame : register(t1);
RWByteAddressBuffer flags : register(u0);
SamplerState pointClamp : register(s0);
SamplerState linearClamp : register(s1);

cbuffer Constants : register(b0)
{
    float noise;  // contrast per cell that doesn't count, of 255
};

static const float kCutScore = 0.64;
static const uint kColumns = 64, kRows = 36, kCells = kColumns * kRows;
static const uint kBlockW = 8, kBlockH = 6, kBlockCells = kBlockW * kBlockH;
static const uint kBlocksX = kColumns / kBlockW, kBlocks = kCells / kBlockCells;
static const int kReachX = 12, kReachY = 6;
static const uint kShiftsX = 2 * kReachX + 1, kShifts = kShiftsX * (2 * kReachY + 1);
static const uint kTaps = 6;

groupshared float before[kCells];
groupshared float now[kCells];
groupshared float mean[kBlocks];
groupshared float contrast[kBlocks];
groupshared uint best[kBlocks];  // error * 128 in the high half, contrast * 256 of that match in the low

float cell(Texture2D<float4> frame, uint2 at)
{
    float sum = 0;
    for (uint y = 0; y < kTaps; ++y)
        for (uint x = 0; x < kTaps; ++x) {
            const float2 uv = (float2(at) + (float2(x, y) + 0.5) / kTaps) / float2(kColumns, kRows);
            sum += dot(frame.SampleLevel(linearClamp, uv, 0).rgb, float3(0.2126, 0.7152, 0.0722));
        }
    return saturate(sum / (kTaps * kTaps)) * 255.0;
}

uint2 origin(uint block) { return uint2(block % kBlocksX, block / kBlocksX) * uint2(kBlockW, kBlockH); }

[numthreads(256, 1, 1)]
void main(uint index : SV_GroupIndex)
{
    for (uint i = index; i < kCells; i += 256) {
        const uint2 at = uint2(i % kColumns, i / kColumns);
        before[i] = cell(previousFrame, at);
        now[i] = cell(currentFrame, at);
    }
    GroupMemoryBarrierWithGroupSync();

    if (index < kBlocks) {
        const uint2 o = origin(index);
        float sum = 0, spread = 0;
        uint c;
        for (c = 0; c < kBlockCells; ++c)
            sum += now[(o.y + c / kBlockW) * kColumns + o.x + c % kBlockW];
        sum /= kBlockCells;
        for (c = 0; c < kBlockCells; ++c)
            spread += abs(now[(o.y + c / kBlockW) * kColumns + o.x + c % kBlockW] - sum);
        mean[index] = sum;
        contrast[index] = spread / kBlockCells;
        best[index] = 0xFFFFFFFF;
    }
    GroupMemoryBarrierWithGroupSync();

    for (uint job = index; job < kBlocks * kShifts; job += 256) {
        const uint block = job / kShifts, shift = job % kShifts;
        const uint2 o = origin(block);
        const int2 p = int2(o) + int2(shift % kShiftsX, shift / kShiftsX) - int2(kReachX, kReachY);
        if (any(p < 0) || p.x + kBlockW > kColumns || p.y + kBlockH > kRows)
            continue;
        float average = 0, error = 0, spread = 0;
        uint c;
        for (c = 0; c < kBlockCells; ++c)
            average += before[(p.y + c / kBlockW) * kColumns + p.x + c % kBlockW];
        average /= kBlockCells;
        for (c = 0; c < kBlockCells; ++c) {
            const float a = before[(p.y + c / kBlockW) * kColumns + p.x + c % kBlockW] - average;
            const float b = now[(o.y + c / kBlockW) * kColumns + o.x + c % kBlockW] - mean[block];
            error += abs(a - b);
            spread += abs(a);
        }
        error = error / kBlockCells + 0.1 * abs(average - mean[block]);
        InterlockedMin(best[block], (uint(error * 128.0) << 16) | uint(spread / kBlockCells * 256.0));
    }
    GroupMemoryBarrierWithGroupSync();

    if (index == 0) {
        float unexplained = 0, total = 0;
        for (uint b = 0; b < kBlocks; ++b) {
            unexplained += float(best[b] >> 16) / 128.0;
            total += max(contrast[b], float(best[b] & 0xFFFF) / 256.0) + noise;
        }
        flags.Store2(0, uint2(unexplained > kCutScore * total ? 1u : 0u, 0u));
    }
}
