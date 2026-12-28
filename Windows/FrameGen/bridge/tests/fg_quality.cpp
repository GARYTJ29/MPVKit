// Picture quality and speed of the bridge on a synthetic camera pan.
//
// A detailed background scrolls past a subject the camera follows (it stays
// put on screen) while a second object crosses the other way: fast global
// motion plus edges that cover and uncover background, where ghosting shows.
// The scene is computed, so the true in-between frames are known and every
// generated frame is compared with them.
//
// usage: fg_quality <runtime_dir as in stremio_fg.h> [mul=2] [pan px/frame=40] [size=1080] [cut] [flash] [save=<path>]
//   cut:   the scene changes in the middle; the generated frames there must
//          repeat the earlier frame
//   flash: alternating brightness, to check the cut detector ignores it
//   save:  writes the last generated frame as a PGM
// Prints PSNR (whole picture, around the objects, and along the screen edges), the share of pixels
// clearly wrong (> 24 of 255), and the same for a plain blend of the two real
// frames. Then the GPU time per real frame.

#include "stremio_fg.h"

#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <string>
#include <thread>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace {

int W = 1920, H = 1080;
constexpr int BW = 4096;  // background tile, wraps around
std::vector<float> g_background[2];
double g_pan = 40;

float hash(int x, int y, int seed)
{
    uint32_t h = uint32_t(x) * 374761393u + uint32_t(y) * 668265263u + uint32_t(seed) * 2246822519u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return float((h ^ (h >> 16)) & 0xFFFF) / 65535.0f;
}

float noise(float x, float y, int period, int seed)
{
    const int xi = int(std::floor(x)), yi = int(std::floor(y));
    float fx = x - xi, fy = y - yi;
    fx = fx * fx * (3 - 2 * fx);
    fy = fy * fy * (3 - 2 * fy);
    auto at = [&](int i, int j) { return hash((i % period + period) % period, j, seed); };
    const float a = at(xi, yi) * (1 - fx) + at(xi + 1, yi) * fx;
    const float b = at(xi, yi + 1) * (1 - fx) + at(xi + 1, yi + 1) * fx;
    return a * (1 - fy) + b * fy;
}

template <class F>
void rows(int n, F f)
{
    const int threads = 6;
    std::vector<std::thread> pool;
    for (int t = 0; t < threads; ++t)
        pool.emplace_back([=] {
            for (int y = n * t / threads; y < n * (t + 1) / threads; ++y)
                f(y);
        });
    for (auto& t : pool)
        t.join();
}

void make_background(int seed)
{
    auto& b = g_background[seed];
    b.resize(size_t(BW) * H);
    rows(H, [&](int y) {
        for (int x = 0; x < BW; ++x) {
            float v = 40 + 150 * noise(x / 128.0f, y / 128.0f, BW / 128, seed * 7 + 1) * 0.5f +
                      60 * noise(x / 32.0f, y / 32.0f, BW / 32, seed * 7 + 2) +
                      36 * noise(x / 8.0f, y / 8.0f, BW / 8, seed * 7 + 3);
            // Buildings with lit windows: hard edges and repetition.
            const int col = x / 256;
            const float top = H * (0.25f + 0.5f * hash(col, 0, seed + 9));
            if (y > top) {
                v = 50 + 70 * hash(col, 1, seed + 9) + 8 * noise(x / 4.0f, y / 4.0f, BW / 4, seed * 7 + 4);
                if (x % 32 > 10 && x % 32 < 24 && y % 44 > 12 && y % 44 < 34)
                    v = 90 + 130 * hash(x / 32, y / 44, seed + 11);
            }
            b[size_t(y) * BW + x] = std::min(v, 230.0f);
        }
    });
}

struct Box { double x, y, rx, ry; };
Box subject() { return {W * 0.5, H * 0.6, W * 0.07, H * 0.3}; }
Box crosser(double t) { return {W * 0.85 - std::fmod(t * g_pan * 0.5, W * 0.7), H * 0.35, W * 0.04, W * 0.04}; }

// Coverage of an ellipse with one pixel of edge softness.
float cover(const Box& b, int x, int y)
{
    const double dx = (x - b.x) / b.rx, dy = (y - b.y) / b.ry;
    return float(std::clamp((1.0 - std::sqrt(dx * dx + dy * dy)) * std::min(b.rx, b.ry) + 0.5, 0.0, 1.0));
}

// Luma of the scene at time t (in real frames).
void render(double t, int scene, float gain, std::vector<float>& out)
{
    out.resize(size_t(W) * H);
    const double shift = t * g_pan;
    const Box s = subject(), c = crosser(t);
    rows(H, [&](int y) {
        const float* bg = &g_background[scene][size_t(y) * BW];
        const int whole = int(std::floor(shift));
        const float f = float(shift - whole);
        for (int x = 0; x < W; ++x) {
            const int i = ((x + whole) % BW + BW) % BW;
            float v = bg[i] * (1 - f) + bg[(i + 1) % BW] * f;
            if (const float a = cover(s, x, y); a > 0)
                v += a * (150 + 40 * noise(x / 24.0f, y / 24.0f, 4096, 77) - v);
            if (const float a = cover(c, x, y); a > 0)
                v += a * (30 + 30 * float((int(x - c.x + 4096) / 16 + y / 16) & 1) - v);
            out[size_t(y) * W + x] = v * gain;
        }
    });
}

struct Score {
    double sum = 0, near_ = 0, edge = 0, bad = 0;
    size_t n = 0, nNear = 0, nEdge = 0;
    void add(const std::vector<float>& got, const std::vector<float>& want, double t)
    {
        const Box s = subject(), c = crosser(t);
        auto around = [&](const Box& b, int x, int y) {
            return std::fabs(x - b.x) < b.rx + 1.5 * g_pan + 16 && std::fabs(y - b.y) < b.ry + 16;
        };
        for (int y = 0; y < H; y += 2)
            for (int x = 0; x < W; ++x) {
                const size_t i = size_t(y) * W + x;
                const double e = double(got[i]) - want[i];
                sum += e * e;
                bad += std::fabs(e) > 24;
                ++n;
                if (x < W / 20 || x >= W - W / 20 || y < H / 20 || y >= H - H / 20) {
                    edge += e * e;
                    ++nEdge;
                }
                if (around(s, x, y) || around(c, x, y)) {
                    near_ += e * e;
                    ++nNear;
                }
            }
    }
    static double psnr(double sum, size_t n) { return n ? 10 * std::log10(255.0 * 255.0 / std::max(sum / n, 1e-6)) : 0; }
    void print(const char* name) const
    {
        std::printf("  %-10s PSNR %5.2f dB, objects %5.2f, screen edges %5.2f, wrong pixels %.3f%%\n", name,
                    psnr(sum, n), psnr(near_, nNear), psnr(edge, nEdge), 100.0 * bad / std::max<size_t>(n, 1));
    }
};

void log_cb(void*, int level, const char* msg)
{
    if (level <= SFG_LOG_WARN || std::getenv("SFG_VERBOSE"))
        std::printf("[fg %d] %s\n", level, msg);
}

}  // namespace

int wmain(int argc, wchar_t** argv)
{
    if (argc < 2) {
        std::printf("usage: fg_quality <runtime_dir> [mul] [pan] [size] [cut] [flash] [save=<path>]\n");
        return 2;
    }
    const int multiplier = argc > 2 ? _wtoi(argv[2]) : 2;
    g_pan = argc > 3 ? _wtof(argv[3]) : 40;
    H = argc > 4 ? _wtoi(argv[4]) : 1080;
    W = H * 16 / 9;
    bool cut = false, flash = false;
    std::wstring save;
    for (int i = 5; i < argc; ++i) {
        const std::wstring a = argv[i];
        cut |= a == L"cut";
        flash |= a == L"flash";
        if (a.starts_with(L"save="))
            save = a.substr(5);
    }
    make_background(0);
    make_background(1);

    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr,
                                 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx)))
        return 1;
    ComPtr<ID3D10Multithread> mt;
    if (SUCCEEDED(dev.As(&mt)))
        mt->SetMultithreadProtected(TRUE);

    sfg_create_info ci{};
    ci.api_version = SFG_API_VERSION;
    ci.device = dev.Get();
    ci.runtime_dir = argv[1];
    ci.width = W;
    ci.height = H;
    ci.dxgi_format = DXGI_FORMAT_NV12;
    ci.colorspace = SFG_CSP_BT709;
    ci.multiplier = multiplier;
    ci.log = log_cb;
    sfg_context* fg = sfg_create(&ci);
    if (!fg) {
        std::printf("sfg_create failed\n");
        return 1;
    }
    const int mul = sfg_multiplier(fg);

    constexpr int FRAMES = 14, SLICES = 4;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = W;
    td.Height = H;
    td.MipLevels = 1;
    td.ArraySize = SLICES;
    td.Format = DXGI_FORMAT_NV12;
    td.SampleDesc.Count = 1;
    td.BindFlags = D3D11_BIND_DECODER | D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> pool, staging;
    std::vector<ComPtr<ID3D11Texture2D>> outs(mul - 1);
    std::vector<ID3D11Texture2D*> outPtrs;
    if (FAILED(dev->CreateTexture2D(&td, nullptr, &pool)))
        return 1;
    td.ArraySize = 1;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    for (auto& o : outs) {
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &o)))
            return 1;
        outPtrs.push_back(o.Get());
    }
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(dev->CreateTexture2D(&td, nullptr, &staging)))
        return 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.CPUAccessFlags = 0;

    auto wait = [&] {
        D3D11_QUERY_DESC qd{D3D11_QUERY_EVENT, 0};
        ComPtr<ID3D11Query> q;
        dev->CreateQuery(&qd, &q);
        ctx->End(q.Get());
        while (ctx->GetData(q.Get(), nullptr, 0, 0) == S_FALSE)
            Sleep(0);
    };
    std::vector<uint8_t> nv12(size_t(W) * H * 3 / 2, 128);
    auto upload = [&](const std::vector<float>& luma, int slice) {
        for (size_t i = 0; i < luma.size(); ++i)
            nv12[i] = uint8_t(luma[i] + 0.5f);
        D3D11_SUBRESOURCE_DATA init{nv12.data(), UINT(W), 0};
        ComPtr<ID3D11Texture2D> src;
        if (SUCCEEDED(dev->CreateTexture2D(&td, &init, &src)))
            ctx->CopySubresourceRegion(pool.Get(), UINT(slice), 0, 0, 0, src.Get(), 0, nullptr);
    };
    std::vector<float> got(size_t(W) * H);
    auto read = [&](ID3D11Texture2D* tex) {
        ctx->CopyResource(staging.Get(), tex);
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m)))
            return;
        for (int y = 0; y < H; ++y)
            for (int x = 0; x < W; ++x)
                got[size_t(y) * W + x] = static_cast<const uint8_t*>(m.pData)[size_t(y) * m.RowPitch + x];
        ctx->Unmap(staging.Get(), 0);
    };

    Score made, blended;
    std::vector<float> now, before, want, mix;
    int failures = 0;
    for (int k = 0; k < FRAMES; ++k) {
        const int scene = cut && k >= FRAMES / 2 ? 1 : 0;
        const float gain = flash && (k & 1) ? 0.8f : 1.0f;
        render(k, scene, gain, now);
        upload(now, k % SLICES);
        const int n = sfg_push(fg, pool.Get(), k % SLICES, k == 0, outPtrs.data(), int(outPtrs.size()));
        if (n < 0) {
            std::printf("frame %d: sfg_push failed\n", k);
            sfg_destroy(fg);
            return 1;
        }
        const bool atCut = cut && k == FRAMES / 2;
        for (int i = 0; i < n && k >= 4; ++i) {
            const float t = float(i + 1) / mul;
            read(outPtrs[i]);
            if (atCut) {
                Score held;
                held.add(got, before, k - 1);
                held.print("at cut");
                failures += Score::psnr(held.sum, held.n) < 40;
                continue;
            }
            render(k - 1 + t, scene, flash ? 0.9f : 1.0f, want);
            made.add(got, want, k - 1 + t);
            mix.resize(now.size());
            for (size_t p = 0; p < now.size(); ++p)
                mix[p] = before[p] * (1 - t) + now[p] * t;
            blended.add(mix, want, k - 1 + t);
        }
        before.swap(now);
    }
    made.print("generated");
    blended.print("blend");
    if (!save.empty()) {
        if (FILE* f = _wfopen(save.c_str(), L"wb")) {
            std::fprintf(f, "P5\n%d %d\n255\n", W, H);
            for (float v : got)
                std::fputc(int(v), f);
            std::fclose(f);
        }
    }

    // Speed, with frames already on the GPU and the next one only sent once
    // this one is done.
    wait();
    double ms = 0, worst = 0;
    constexpr int TIMED = 60;
    for (int k = 0; k < TIMED + 10; ++k) {
        const auto t0 = std::chrono::steady_clock::now();
        if (sfg_push(fg, pool.Get(), k % 2, false, outPtrs.data(), int(outPtrs.size())) < 0) {
            std::printf("timed frame %d: sfg_push failed\n", k);
            return 1;
        }
        wait();
        const double d = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        if (k >= 10) {
            ms += d;
            worst = std::max(worst, d);
        }
    }
    std::printf("  time       %.2f ms per real frame, worst %.2f\n", ms / TIMED, worst);
    sfg_destroy(fg);
    if (failures)
        std::printf("FAIL: a scene cut was blended\n");
    return failures ? 1 : 0;
}
