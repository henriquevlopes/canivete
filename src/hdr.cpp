// HDR monitors: with HDR on, a GDI grab of the screen looks washed out. For every monitor that has
// HDR on, the grabbed area is replaced with a copy taken through DXGI Desktop Duplication in 16-bit
// float (scRGB) and tone-mapped back to normal sRGB: SDR content keeps the brightness the user set
// with the "SDR content brightness" slider, HDR highlights are rolled off instead of clipped.
// Monitors without HDR keep the GDI pixels, so nothing changes for them.
#include "app.h"

#include <d3d11.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <memory>

using Microsoft::WRL::ComPtr;

namespace {

// SDR white level of a monitor in scRGB units (1.0 = 80 nits), from its GDI device name.
float SdrWhite(const wchar_t* gdiName) {
    UINT32 np = 0, nm = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &np, &nm) != ERROR_SUCCESS) return 1.f;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(np);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(nm);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, paths.data(), &nm, modes.data(), nullptr) != ERROR_SUCCESS)
        return 1.f;
    for (UINT32 i = 0; i < np; ++i) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME src{};
        src.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        src.header.size = sizeof(src);
        src.header.adapterId = paths[i].sourceInfo.adapterId;
        src.header.id = paths[i].sourceInfo.id;
        if (DisplayConfigGetDeviceInfo(&src.header) != ERROR_SUCCESS || wcscmp(src.viewGdiDeviceName, gdiName)) continue;
        DISPLAYCONFIG_SDR_WHITE_LEVEL wl{};
        wl.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL;
        wl.header.size = sizeof(wl);
        wl.header.adapterId = paths[i].targetInfo.adapterId;
        wl.header.id = paths[i].targetInfo.id;
        if (DisplayConfigGetDeviceInfo(&wl.header) == ERROR_SUCCESS && wl.SDRWhiteLevel >= 1000)
            return wl.SDRWhiteLevel / 1000.f;
    }
    return 1.f;
}

// Linear 0..1 -> sRGB byte, 4096 steps.
const BYTE* SrgbLut() {
    static BYTE lut[4097];
    static bool ready = false;
    if (!ready) {
        for (int i = 0; i <= 4096; ++i) {
            const double v = i / 4096.0;
            const double s = v <= 0.0031308 ? v * 12.92 : 1.055 * std::pow(v, 1 / 2.4) - 0.055;
            lut[i] = static_cast<BYTE>(std::clamp(std::lround(s * 255), 0L, 255L));
        }
        ready = true;
    }
    return lut;
}

float HalfToFloat(uint16_t h) {
    const uint32_t s = (h & 0x8000u) << 16, e = (h >> 10) & 0x1f, m = h & 0x3ffu;
    uint32_t f;
    if (e == 0) {
        if (m == 0) {
            f = s;
        } else {  // subnormal: tiny, only matters as "about zero"
            float v = std::ldexp(static_cast<float>(m), -24);
            return (h & 0x8000u) ? -v : v;
        }
    } else if (e == 31) {
        f = s | 0x7f800000u | (m << 13);
    } else {
        f = s | ((e + 112) << 23) | (m << 13);
    }
    float out;
    memcpy(&out, &f, 4);
    return out;
}

// Every half float -> float, built once (256 KB): a 4K screen is 25 million channel reads.
const float* HalfTable() {
    static std::vector<float> t;
    if (t.empty()) {
        t.resize(65536);
        for (uint32_t i = 0; i < 65536; ++i) t[i] = HalfToFloat(static_cast<uint16_t>(i));
    }
    return t.data();
}

// scRGB pixel (already divided by the SDR white) -> BGRX. Everything up to SDR white is kept exactly
// (so normal windows match a GDI grab); HDR highlights brighter than that are scaled down by their
// brightest channel, so they turn white-ish without changing hue.
uint32_t ToneMap(float r, float g, float b, const BYTE* lut) {
    r = std::max(r, 0.f);
    g = std::max(g, 0.f);
    b = std::max(b, 0.f);
    const float m = std::max({r, g, b});
    if (m > 1.f) {
        const float s = 1.f / m;
        r *= s;
        g *= s;
        b *= s;
    }
    auto q = [&](float v) { return static_cast<uint32_t>(lut[static_cast<int>(std::min(v, 1.f) * 4096 + 0.5f)]); };
    return (q(r) << 16) | (q(g) << 8) | q(b);
}

struct HdrOutput {
    RECT desk{};  // desktop coords, physical pixels
    wchar_t gdiName[32]{};
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<IDXGIOutput5> output;
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<IDXGIOutputDuplication> dup;
    ComPtr<ID3D11Texture2D> staging;
    bool haveFrame = false;
    float white = 1.f;
};

bool ForceInTests() {
    static const bool force = TestMode() && GetEnvironmentVariableW(L"CANIVETE_HDR_FORCE", nullptr, 0) > 0;
    return force;
}

}  // namespace

struct HdrGrab::Impl {
    std::vector<std::unique_ptr<HdrOutput>> outs;
};

HdrGrab::HdrGrab() = default;
HdrGrab::~HdrGrab() = default;

// Finds the monitors with HDR on that overlap r (none: Fix does nothing, and costs nothing).
bool HdrGrab::Open(const RECT& r) {
    p_.reset();
    ComPtr<IDXGIFactory1> f;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&f)))) return false;
    auto impl = std::make_unique<Impl>();
    ComPtr<IDXGIAdapter1> a;
    for (UINT i = 0; f->EnumAdapters1(i, a.ReleaseAndGetAddressOf()) != DXGI_ERROR_NOT_FOUND; ++i) {
        ComPtr<IDXGIOutput> o;
        for (UINT j = 0; a->EnumOutputs(j, o.ReleaseAndGetAddressOf()) != DXGI_ERROR_NOT_FOUND; ++j) {
            ComPtr<IDXGIOutput6> o6;
            DXGI_OUTPUT_DESC1 d{};
            if (FAILED(o.As(&o6)) || FAILED(o6->GetDesc1(&d)) || !d.AttachedToDesktop) continue;
            const bool hdr = d.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
            if (!hdr && !ForceInTests()) continue;
            if (d.Rotation != DXGI_MODE_ROTATION_IDENTITY && d.Rotation != DXGI_MODE_ROTATION_UNSPECIFIED) continue;
            RECT x;
            if (!IntersectRect(&x, &d.DesktopCoordinates, &r)) continue;
            auto h = std::make_unique<HdrOutput>();
            h->desk = d.DesktopCoordinates;
            wcscpy_s(h->gdiName, d.DeviceName);
            h->adapter = a;
            if (FAILED(o.As(&h->output))) continue;
            impl->outs.push_back(std::move(h));
        }
    }
    if (impl->outs.empty()) return false;
    for (auto& h : impl->outs) {
        const D3D_FEATURE_LEVEL fl[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
        if (FAILED(D3D11CreateDevice(h->adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                     fl, 3, D3D11_SDK_VERSION, &h->dev, nullptr, &h->ctx)))
            continue;
        const DXGI_FORMAT fmt = DXGI_FORMAT_R16G16B16A16_FLOAT;
        const HRESULT hr = h->output->DuplicateOutput1(h->dev.Get(), 0, 1, &fmt, &h->dup);
        if (FAILED(hr)) {
            Log(L"HDR grab: duplicating %s failed (0x%08x)", h->gdiName, static_cast<unsigned>(hr));
            h->dup.Reset();
            continue;
        }
        h->white = SdrWhite(h->gdiName);
    }
    p_ = std::move(impl);
    return true;
}

// Replaces the HDR monitors' part of d (which holds the area r) with the tone-mapped copy.
// waitMs: how long to wait for the first frame (later calls reuse the last frame when nothing changed).
int HdrGrab::Fix(Dib& d, const RECT& r, int waitMs) {
    if (!p_) return 0;
    int fixed = 0;
    const BYTE* lut = SrgbLut();
    const float* hf = HalfTable();
    for (auto& h : p_->outs) {
        if (!h->dup) continue;
        DXGI_OUTDUPL_FRAME_INFO fi{};
        ComPtr<IDXGIResource> res;
        HRESULT hr = h->dup->AcquireNextFrame(h->haveFrame ? 0 : static_cast<UINT>(waitMs), &fi, &res);
        if (SUCCEEDED(hr)) {
            ComPtr<ID3D11Texture2D> tex;
            if (SUCCEEDED(res.As(&tex))) {
                D3D11_TEXTURE2D_DESC td{};
                tex->GetDesc(&td);
                if (td.Format != DXGI_FORMAT_R16G16B16A16_FLOAT) {
                    h->dup->ReleaseFrame();
                    h->dup.Reset();
                    continue;
                }
                if (!h->staging) {
                    td.Usage = D3D11_USAGE_STAGING;
                    td.BindFlags = 0;
                    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                    td.MiscFlags = 0;
                    if (FAILED(h->dev->CreateTexture2D(&td, nullptr, &h->staging))) {
                        h->dup->ReleaseFrame();
                        h->dup.Reset();
                        continue;
                    }
                }
                h->ctx->CopyResource(h->staging.Get(), tex.Get());
                h->haveFrame = true;
            }
            h->dup->ReleaseFrame();
        } else if (hr == DXGI_ERROR_ACCESS_LOST) {
            h->dup.Reset();  // mode change, secure desktop...: keep the GDI pixels from here on
            continue;
        }
        if (!h->haveFrame) continue;

        RECT x;
        if (!IntersectRect(&x, &h->desk, &r)) continue;
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(h->ctx->Map(h->staging.Get(), 0, D3D11_MAP_READ, 0, &m))) continue;
        const float inv = 1.f / h->white;
        for (int y = x.top; y < x.bottom; ++y) {
            const auto* src = reinterpret_cast<const uint16_t*>(static_cast<const BYTE*>(m.pData) +
                                                                static_cast<size_t>(y - h->desk.top) * m.RowPitch) +
                              static_cast<size_t>(x.left - h->desk.left) * 4;
            uint32_t* dst = d.bits + static_cast<size_t>(y - r.top) * d.w + (x.left - r.left);
            for (int i = 0, n = x.right - x.left; i < n; ++i, src += 4)
                dst[i] = ToneMap(hf[src[0]] * inv, hf[src[1]] * inv, hf[src[2]] * inv, lut);
        }
        h->ctx->Unmap(h->staging.Get(), 0);
        ++fixed;
    }
    return fixed;
}
