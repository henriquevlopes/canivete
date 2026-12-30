// MP4 video writer: H.264 through Media Foundation's sink writer. Frames come in as BGRX; they are
// turned into NV12 (BT.709, video range) here, so every encoder gets the same well-defined input.
// The graphics card's encoder is used when there is one (NVIDIA, AMD, Intel all ship one as a Media
// Foundation transform); otherwise Windows' own software encoder. Quality-based rate control is asked
// for first, so still screens cost almost nothing; encoders that refuse it use a bitrate scaled to size.
// Sound (audio.cpp) goes in as a second stream: 48 kHz stereo 16-bit PCM, encoded to AAC 192 kbps.
#include "app.h"

#include <codecapi.h>
#include <d3d11.h>
#include <d3d10.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <strmif.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <mutex>
#include <thread>

using Microsoft::WRL::ComPtr;

namespace {

UINT32 Bitrate(int w, int h, int fps, int quality) {
    // At quality 70 about 0.08 bits per pixel: 1080p at 30 fps is ~5 Mbps, plenty for screen content.
    const double bpp = 0.08 * std::clamp(quality, 10, 100) / 70.0;
    const double b = static_cast<double>(w) * h * fps * bpp;
    return static_cast<UINT32>(std::clamp(b, 0.3e6, 20e6));
}

void SetColorInfo(IMFMediaType* t) {
    t->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
    t->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
    t->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
    t->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709);
}

// BGRX -> NV12, BT.709 video range. Chroma is the average of each 2x2 block.
void ToNv12(const uint32_t* px, int w, int h, BYTE* dst) {
    BYTE* yPlane = dst;
    BYTE* uv = dst + static_cast<size_t>(w) * h;
    for (int y = 0; y < h; y += 2) {
        const uint32_t* r0 = px + static_cast<size_t>(y) * w;
        const uint32_t* r1 = r0 + w;
        BYTE* y0 = yPlane + static_cast<size_t>(y) * w;
        BYTE* y1 = y0 + w;
        BYTE* c = uv + static_cast<size_t>(y / 2) * w;
        for (int x = 0; x < w; x += 2) {
            int sr = 0, sg = 0, sb = 0;
            const uint32_t q[4] = {r0[x], r0[x + 1], r1[x], r1[x + 1]};
            BYTE* out[4] = {y0 + x, y0 + x + 1, y1 + x, y1 + x + 1};
            for (int k = 0; k < 4; ++k) {
                const int R = (q[k] >> 16) & 255, G = (q[k] >> 8) & 255, B = q[k] & 255;
                *out[k] = static_cast<BYTE>(((11966 * R + 40254 * G + 4064 * B + 32768) >> 16) + 16);
                sr += R;
                sg += G;
                sb += B;
            }
            // sums of 4: divide by 4 inside the shift (>> 18)
            c[x] = static_cast<BYTE>((-6596 * sr - 22189 * sg + 28785 * sb + (512 << 16) + 131072) >> 18);
            c[x + 1] = static_cast<BYTE>((28785 * sr - 26145 * sg - 2640 * sb + (512 << 16) + 131072) >> 18);
        }
    }
}

std::wstring EncoderName(IMFSinkWriter* w, DWORD stream) {
    ComPtr<IMFSinkWriterEx> ex;
    if (FAILED(w->QueryInterface(IID_PPV_ARGS(&ex)))) return L"?";
    for (DWORD i = 0;; ++i) {
        GUID cat{};
        ComPtr<IMFTransform> t;
        if (FAILED(ex->GetTransformForStream(stream, i, &cat, &t))) break;
        if (cat != MFT_CATEGORY_VIDEO_ENCODER) continue;
        ComPtr<IMFAttributes> a;
        wchar_t name[256] = L"";
        UINT32 n = 0;
        if (SUCCEEDED(t->GetAttributes(&a)) && a) a->GetString(MFT_FRIENDLY_NAME_Attribute, name, 256, &n);
        return name[0] ? name : L"encoder without a name";
    }
    return L"?";
}

}  // namespace

struct Mp4Writer::Impl {
    ComPtr<IMFSinkWriter> w;
    DWORD stream = 0;
    std::wstring path;
    int W = 0, H = 0, fps = 30;
    int quality = 70, audioKbps = 192;
    int kbps = 0;  // > 0: this exact bitrate (a size to stay under), no quality mode
    int rotation = 0;  // players turn the picture by this (phone videos), 0 / 90 / 180 / 270
    int gopSecs = 2;
    LONGLONG last = -1;
    bool hw = true;
    bool mfStarted = false;
    bool audio = false;  // has a sound stream
    DWORD audioStream = 0;
    LONGLONG audioLast = -1;
    std::mutex m;  // video and sound are written from different threads
};

static bool AddAudio(Mp4Writer::Impl& p) {
    ComPtr<IMFMediaType> out, in;
    MFCreateMediaType(&out);
    out->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    out->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
    out->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    out->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000);
    out->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
    // AAC encoder takes 96, 128, 160 or 192 kbps
    out->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, static_cast<UINT32>(p.audioKbps) * 125);
    out->SetUINT32(MF_MT_AAC_AUDIO_PROFILE_LEVEL_INDICATION, 0x29);
    if (FAILED(p.w->AddStream(out.Get(), &p.audioStream))) return false;
    MFCreateMediaType(&in);
    in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    in->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
    in->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    in->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000);
    in->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
    in->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 4);
    in->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 48000 * 4);
    return SUCCEEDED(p.w->SetInputMediaType(p.audioStream, in.Get(), nullptr));
}

Mp4Writer::Mp4Writer() : p_(std::make_unique<Impl>()) {}

Mp4Writer::~Mp4Writer() {
    p_->w.Reset();
    if (p_->mfStarted) MFShutdown();
}

static bool TryOpen(Mp4Writer::Impl& p, bool hw, bool quality, std::wstring& info) {
    p.w.Reset();
    DeleteFileW(p.path.c_str());
    ComPtr<IMFAttributes> a;
    MFCreateAttributes(&a, 4);
    a->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, hw ? TRUE : FALSE);
    a->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_MPEG4);
    // Never make one stream wait for the other (they come from two threads); the encoders keep up.
    a->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, TRUE);
    // (MF_MPEG4SINK_MOOV_BEFORE_MDAT is left out on purpose: Finalize fails with access denied, and with
    // a read-write byte stream the file comes out unplayable.)
    if (FAILED(MFCreateSinkWriterFromURL(p.path.c_str(), nullptr, a.Get(), &p.w))) return false;

    ComPtr<IMFMediaType> out, in;
    MFCreateMediaType(&out);
    out->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    out->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    out->SetUINT32(MF_MT_AVG_BITRATE, (p.kbps > 0 ? static_cast<UINT32>(p.kbps) * 1000 : Bitrate(p.W, p.H, p.fps, p.quality)));
    out->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    out->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_High);
    MFSetAttributeSize(out.Get(), MF_MT_FRAME_SIZE, p.W, p.H);
    MFSetAttributeRatio(out.Get(), MF_MT_FRAME_RATE, p.fps, 1);
    MFSetAttributeRatio(out.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    if (p.rotation) out->SetUINT32(MF_MT_VIDEO_ROTATION, static_cast<UINT32>(p.rotation));
    SetColorInfo(out.Get());
    if (FAILED(p.w->AddStream(out.Get(), &p.stream))) return false;

    MFCreateMediaType(&in);
    in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    in->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    in->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    in->SetUINT32(MF_MT_DEFAULT_STRIDE, static_cast<UINT32>(p.W));
    MFSetAttributeSize(in.Get(), MF_MT_FRAME_SIZE, p.W, p.H);
    MFSetAttributeRatio(in.Get(), MF_MT_FRAME_RATE, p.fps, 1);
    MFSetAttributeRatio(in.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    SetColorInfo(in.Get());

    ComPtr<IMFAttributes> enc;
    MFCreateAttributes(&enc, 4);
    enc->SetUINT32(CODECAPI_AVEncMPVGOPSize, static_cast<UINT32>(p.fps * p.gopSecs));  // time between keyframes
    if (quality) {
        enc->SetUINT32(CODECAPI_AVEncCommonRateControlMode, eAVEncCommonRateControlMode_Quality);
        enc->SetUINT32(CODECAPI_AVEncCommonQuality, static_cast<UINT32>(p.quality));
    }
    if (FAILED(p.w->SetInputMediaType(p.stream, in.Get(), enc.Get()))) return false;
    if (p.audio && !AddAudio(p)) return false;
    if (FAILED(p.w->BeginWriting())) return false;

    std::wstring mode = L"bitrate " + std::to_wstring((p.kbps > 0 ? static_cast<UINT32>(p.kbps) * 1000 : Bitrate(p.W, p.H, p.fps, p.quality)) / 1000) + L" kbps";
    ComPtr<ICodecAPI> api;
    if (SUCCEEDED(p.w->GetServiceForStream(p.stream, GUID_NULL, IID_PPV_ARGS(&api))) && api) {
        VARIANT v;
        VariantInit(&v);
        if (SUCCEEDED(api->GetValue(&CODECAPI_AVEncCommonRateControlMode, &v)) && v.vt == VT_UI4 &&
            v.ulVal == eAVEncCommonRateControlMode_Quality)
            mode = L"quality " + std::to_wstring(p.quality);
        VariantClear(&v);
    }
    info = EncoderName(p.w.Get(), p.stream) + L", " + mode + (p.audio ? L", AAC sound" : L"");
    p.hw = hw;
    return true;
}

bool Mp4Writer::Open(const std::wstring& path, int w, int h, int fps, bool audio, std::wstring& info, int quality,
                     int audioKbps, int kbps, int rotation, int gopSecs) {
    Impl& p = *p_;
    if (w < 2 || h < 2 || (w & 1) || (h & 1)) return false;
    p.quality = std::clamp(quality, 1, 100);
    p.kbps = std::max(0, kbps);
    p.rotation = rotation;
    p.gopSecs = gopSecs;
    p.audioKbps = audioKbps <= 96 ? 96 : audioKbps <= 128 ? 128 : audioKbps <= 160 ? 160 : 192;
    if (!p.mfStarted) {
        if (FAILED(MFStartup(MF_VERSION, MFSTARTUP_LITE))) return false;
        p.mfStarted = true;
    }
    p.path = path;
    p.W = w;
    p.H = h;
    p.fps = fps;
    // Graphics-card encoder first, then Windows' software one; quality mode first, then a bitrate.
    // If nothing works with sound, a video without it is still better than none.
    for (bool a : {audio, false}) {
        p.audio = a;
        for (bool hw : {true, false})
            for (bool q : {true, false})
                if (!(q && p.kbps) && TryOpen(p, hw, q, info)) return true;
        if (!audio) break;
    }
    p.w.Reset();
    DeleteFileW(path.c_str());
    return false;
}

bool Mp4Writer::Frame(LONGLONG time100ns, const uint32_t* px) {
    return FrameNv12(time100ns, [&](uint8_t* d) { ToNv12(px, p_->W, p_->H, d); });
}

bool Mp4Writer::FrameNv12(LONGLONG time100ns, const std::function<void(uint8_t*)>& fill) {
    Impl& p = *p_;
    if (!p.w || time100ns <= p.last) return false;
    const DWORD bytes = static_cast<DWORD>(p.W) * p.H * 3 / 2;
    ComPtr<IMFMediaBuffer> buf;
    if (FAILED(MFCreateMemoryBuffer(bytes, &buf))) return false;
    BYTE* d = nullptr;
    if (FAILED(buf->Lock(&d, nullptr, nullptr))) return false;
    fill(d);
    buf->Unlock();
    buf->SetCurrentLength(bytes);
    ComPtr<IMFSample> s;
    MFCreateSample(&s);
    s->AddBuffer(buf.Get());
    s->SetSampleTime(time100ns);
    s->SetSampleDuration(10000000LL / p.fps);
    std::lock_guard<std::mutex> lock(p.m);
    if (!p.w) return false;
    HRESULT hr = p.w->WriteSample(p.stream, s.Get());
    if (FAILED(hr) && p.hw && p.last < 0) {
        // Some graphics-card encoders only fail on the first frame: start over with the software one.
        std::wstring info;
        if (TryOpen(p, false, true, info) || TryOpen(p, false, false, info)) {
            Log(L"Video: graphics-card encoder failed (0x%08X), using %s", static_cast<unsigned>(hr), info.c_str());
            hr = p.w->WriteSample(p.stream, s.Get());
        }
    }
    if (FAILED(hr)) return false;
    p.last = time100ns;
    return true;
}

bool Mp4Writer::HasAudio() const { return p_->w && p_->audio; }

bool Mp4Writer::Audio(LONGLONG time100ns, const int16_t* frames, UINT32 count) {
    Impl& p = *p_;
    if (!p.audio || !count || time100ns < p.audioLast) return false;
    const DWORD bytes = count * 4;
    ComPtr<IMFMediaBuffer> buf;
    if (FAILED(MFCreateMemoryBuffer(bytes, &buf))) return false;
    BYTE* d = nullptr;
    if (FAILED(buf->Lock(&d, nullptr, nullptr))) return false;
    memcpy(d, frames, bytes);
    buf->Unlock();
    buf->SetCurrentLength(bytes);
    ComPtr<IMFSample> s;
    MFCreateSample(&s);
    s->AddBuffer(buf.Get());
    s->SetSampleTime(time100ns);
    s->SetSampleDuration(static_cast<LONGLONG>(count) * 10000000LL / 48000);
    std::lock_guard<std::mutex> lock(p.m);
    if (!p.w) return false;
    if (FAILED(p.w->WriteSample(p.audioStream, s.Get()))) return false;
    p.audioLast = time100ns;
    return true;
}

bool Mp4Writer::Close() {
    Impl& p = *p_;
    std::lock_guard<std::mutex> lock(p.m);
    if (!p.w) return false;
    if (p.last < 0) {
        p.w.Reset();
        return false;
    }
    const HRESULT hr = p.w->Finalize();
    if (FAILED(hr)) Log(L"Video: finishing the file failed (0x%08X)", static_cast<unsigned>(hr));
    p.w.Reset();
    return SUCCEEDED(hr);
}

// ---- smaller copies -------------------------------------------------------------------------

// Measured on 10 s of 1080p (scrolling text / full-screen motion), as recorded: 1.8 / 24.5 MB.
// Balanced: 1.0 / 8.6 MB, text looks the same. Smallest: 0.8 / 0.75 MB. Halving the size only pays
// off with lots of motion: scrolling text came out bigger at half size, so calm recordings keep theirs.
const VideoPreset kVideoPresets[kVideoPresetCount] = {
    {L"smallest", L"Smallest file", L"lower quality", 50, 20, 96},
    {L"balanced", L"Balanced", L"a little softer", 100, 35, 128},
    {L"best", L"Best quality", L"as recorded", 100, 0, 192},
};

bool Mp4_IsBusy(uint64_t bytes, uint32_t ms, int w, int h) {
    // bits per pixel of the recording (quality 70): ~0.02 for scrolling text, ~0.3 for full motion
    if (!ms || w <= 0 || h <= 0) return false;
    return bytes * 8.0 / (ms / 1000.0 * 30.0 * w * h) > 0.08;
}

namespace {

// Shrinks a BGRX picture by averaging the source pixels under each target pixel.
void Downscale(const BYTE* src, LONG pitch, int sw, int sh, uint32_t* dst, int dw, int dh, int yBegin = 0,
               int yEnd = INT32_MAX) {
    std::vector<int> x0(static_cast<size_t>(dw) + 1);
    for (int x = 0; x <= dw; ++x) x0[x] = static_cast<int>(static_cast<int64_t>(x) * sw / dw);
    for (int y = yBegin; y < std::min(dh, yEnd); ++y) {
        const int ya = static_cast<int>(static_cast<int64_t>(y) * sh / dh);
        const int yb = std::max(ya + 1, static_cast<int>(static_cast<int64_t>(y + 1) * sh / dh));
        for (int x = 0; x < dw; ++x) {
            const int xa = x0[x], xb = std::max(xa + 1, x0[x + 1]);
            uint32_t r = 0, g = 0, b = 0;
            for (int yy = ya; yy < yb; ++yy) {
                const uint32_t* row = reinterpret_cast<const uint32_t*>(src + static_cast<ptrdiff_t>(yy) * pitch);
                for (int xx = xa; xx < xb; ++xx) {
                    r += (row[xx] >> 16) & 255;
                    g += (row[xx] >> 8) & 255;
                    b += row[xx] & 255;
                }
            }
            const uint32_t n = static_cast<uint32_t>((yb - ya) * (xb - xa));
            dst[static_cast<size_t>(y) * dw + x] = (((r + n / 2) / n) << 16) | (((g + n / 2) / n) << 8) | ((b + n / 2) / n);
        }
    }
}

struct MfScope {
    bool com = false, mf = false;
    MfScope() {
        com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
        mf = SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_LITE));
    }
    ~MfScope() {
        if (mf) MFShutdown();
        if (com) CoUninitialize();
    }
};

// Shrinks one NV12 plane the same way: step 1 = brightness, step 2 = the two color values side by side.
void DownscaleRows(const BYTE* src, LONG pitch, int sw, int sh, BYTE* dst, int dw, int dh, int step, int yBegin, int yEnd) {
    std::vector<int> x0(static_cast<size_t>(dw) + 1);
    for (int x = 0; x <= dw; ++x) x0[x] = static_cast<int>(static_cast<int64_t>(x) * sw / dw);
    std::vector<uint32_t> col(static_cast<size_t>(sw) * step);
    for (int y = yBegin; y < yEnd; ++y) {
        const int ya = static_cast<int>(static_cast<int64_t>(y) * sh / dh);
        const int yb = std::max(ya + 1, static_cast<int>(static_cast<int64_t>(y + 1) * sh / dh));
        std::fill(col.begin(), col.end(), 0u);
        for (int yy = ya; yy < yb; ++yy) {
            const BYTE* row = src + static_cast<ptrdiff_t>(yy) * pitch;
            for (int i = 0; i < sw * step; ++i) col[i] += row[i];
        }
        BYTE* out = dst + static_cast<size_t>(y) * dw * step;
        for (int x = 0; x < dw; ++x) {
            const int xa = x0[x], xb = std::max(xa + 1, x0[x + 1]);
            const uint32_t n = static_cast<uint32_t>((yb - ya) * (xb - xa));
            for (int c = 0; c < step; ++c) {
                uint32_t v = 0;
                for (int xx = xa; xx < xb; ++xx) v += col[static_cast<size_t>(xx) * step + c];
                out[x * step + c] = static_cast<BYTE>((v + n / 2) / n);
            }
        }
    }
}

void DownscalePlane(const BYTE* src, LONG pitch, int sw, int sh, BYTE* dst, int dw, int dh, int step) {
    // A band of rows per thread (a few: other choices may be being made at the same time).
    const int n = std::clamp(static_cast<int>(std::thread::hardware_concurrency()) / 4, 1, 5);
    std::thread t[5];
    for (int i = 1; i < n; ++i)
        t[i] = std::thread([=] {
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
            DownscaleRows(src, pitch, sw, sh, dst, dw, dh, step, dh * i / n, dh * (i + 1) / n);
        });
    DownscaleRows(src, pitch, sw, sh, dst, dw, dh, step, 0, dh / n);
    for (int i = 1; i < n; ++i) t[i].join();
}

// A graphics card device for decoding, null when there is none (then the processor decodes).
ComPtr<IMFDXGIDeviceManager> VideoDevice() {
    ComPtr<ID3D11Device> dev;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0,
                                 D3D11_SDK_VERSION, &dev, nullptr, nullptr)))
        return nullptr;
    ComPtr<ID3D10Multithread> mt;
    if (SUCCEEDED(dev.As(&mt))) mt->SetMultithreadProtected(TRUE);
    UINT token = 0;
    ComPtr<IMFDXGIDeviceManager> m;
    if (FAILED(MFCreateDXGIDeviceManager(&token, &m)) || FAILED(m->ResetDevice(dev.Get(), token))) return nullptr;
    return m;
}

// A video file opened for reading, its picture decoded to RGB32 and every other stream still off.
// nv12: the decoder's own format instead (much faster), when its colors are the ones Mp4Writer writes.
struct Source {
    ComPtr<IMFSourceReader> r;
    DWORD vIdx = MAXDWORD, aIdx = MAXDWORD;
    int W = 0, H = 0, fps = 30;  // even: the encoders need it
    int rotation = 0;            // how far players turn the picture (phone videos)
    UINT32 fw = 0, fh = 0;       // decoded frame size (may be padded, e.g. 1088 for 1080)
    bool nv12 = false;
};

bool OpenSource(const std::wstring& src, Source& s, std::wstring& err, bool nv12 = false, IMFDXGIDeviceManager* gpu = nullptr) {
    ComPtr<IMFAttributes> a;
    MFCreateAttributes(&a, 3);
    if (!nv12) a->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);  // decoder output turned into RGB32
    if (nv12 && gpu) {
        a->SetUnknown(MF_SOURCE_READER_D3D_MANAGER, gpu);
        a->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
    }
    if (FAILED(MFCreateSourceReaderFromURL(src.c_str(), a.Get(), &s.r))) {
        err = L"can't read the recording";
        return false;
    }
    for (DWORD i = 0;; ++i) {
        ComPtr<IMFMediaType> t;
        if (FAILED(s.r->GetNativeMediaType(i, 0, &t))) break;
        GUID major{};
        t->GetGUID(MF_MT_MAJOR_TYPE, &major);
        if (major == MFMediaType_Video && s.vIdx == MAXDWORD) {
            s.vIdx = i;
            UINT32 w = 0, h = 0, n = 0, d = 0;
            MFGetAttributeSize(t.Get(), MF_MT_FRAME_SIZE, &w, &h);
            s.W = static_cast<int>(w);
            s.H = static_cast<int>(h);
            if (SUCCEEDED(MFGetAttributeRatio(t.Get(), MF_MT_FRAME_RATE, &n, &d)) && d && n)
                s.fps = std::clamp(static_cast<int>((n + d / 2) / d), 1, 120);
            s.rotation = static_cast<int>(MFGetAttributeUINT32(t.Get(), MF_MT_VIDEO_ROTATION, 0));
        } else if (major == MFMediaType_Audio && s.aIdx == MAXDWORD)
            s.aIdx = i;
    }
    if (s.vIdx == MAXDWORD || s.W < 2 || s.H < 2) {
        err = L"no picture in the recording";
        return false;
    }
    s.r->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
    s.r->SetStreamSelection(s.vIdx, TRUE);
    ComPtr<IMFMediaType> vt, cur;
    MFCreateMediaType(&vt);
    vt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    vt->SetGUID(MF_MT_SUBTYPE, nv12 ? MFVideoFormat_NV12 : MFVideoFormat_RGB32);
    if (FAILED(s.r->SetCurrentMediaType(s.vIdx, nullptr, vt.Get())) || FAILED(s.r->GetCurrentMediaType(s.vIdx, &cur))) {
        err = L"can't decode the picture";
        return false;
    }
    if (nv12 && !MFGetAttributeUINT32(cur.Get(), MF_MT_YUV_MATRIX, 0)) {
        // The file doesn't say which colors it has: the video itself may, known once a picture is decoded.
        for (int i = 0; i < 100; ++i) {
            DWORD flags = 0;
            ComPtr<IMFSample> pic;
            if (FAILED(s.r->ReadSample(s.vIdx, 0, nullptr, &flags, nullptr, &pic)) || (flags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_ENDOFSTREAM)))
                return false;
            if (pic) break;
        }
        PROPVARIANT start;
        PropVariantInit(&start);
        start.vt = VT_I8;
        cur.Reset();
        if (FAILED(s.r->GetCurrentMediaType(s.vIdx, &cur)) || FAILED(s.r->SetCurrentPosition(GUID_NULL, start))) return false;
    }
    MFGetAttributeSize(cur.Get(), MF_MT_FRAME_SIZE, &s.fw, &s.fh);
    if (nv12) {
        MFVideoArea crop{};  // a picture that doesn't start in the corner: the slow way knows about it
        const bool cropped = SUCCEEDED(cur->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, reinterpret_cast<UINT8*>(&crop), sizeof(crop), nullptr)) &&
                             (crop.OffsetX.value || crop.OffsetY.value);
        // An HD video that says nothing about its colors has BT.709 ones (Windows takes it the same way).
        const UINT32 matrix = MFGetAttributeUINT32(cur.Get(), MF_MT_YUV_MATRIX, s.fh >= 720 ? MFVideoTransferMatrix_BT709 : 0);
        if (cropped || matrix != MFVideoTransferMatrix_BT709 ||
            MFGetAttributeUINT32(cur.Get(), MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235) != MFNominalRange_16_235 ||
            MFGetAttributeUINT32(cur.Get(), MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive) == MFVideoInterlace_FieldInterleavedUpperFirst ||
            MFGetAttributeUINT32(cur.Get(), MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive) == MFVideoInterlace_FieldInterleavedLowerFirst)
            return false;
        s.nv12 = true;
    }
    s.W = std::min<int>(s.W, static_cast<int>(s.fw)) & ~1;
    s.H = std::min<int>(s.H, static_cast<int>(s.fh)) & ~1;
    return true;
}

uint32_t DurationMs(IMFSourceReader* r) {
    PROPVARIANT v;
    PropVariantInit(&v);
    uint32_t ms = 0;
    if (SUCCEEDED(r->GetPresentationAttribute(static_cast<DWORD>(MF_SOURCE_READER_MEDIASOURCE), MF_PD_DURATION, &v)) &&
        v.vt == VT_UI8)
        ms = static_cast<uint32_t>(v.uhVal.QuadPart / 10000);
    PropVariantClear(&v);
    return ms;
}

// The picture as players show it, for a video that carries a rotation.
Image Turned(Image in, int rotation) {
    if (rotation != 90 && rotation != 180 && rotation != 270) return in;
    Image out;
    out.w = rotation == 180 ? in.w : in.h;
    out.h = rotation == 180 ? in.h : in.w;
    out.px.resize(in.px.size());
    for (int y = 0; y < in.h; ++y)
        for (int x = 0; x < in.w; ++x) {
            const int ox = rotation == 90 ? in.h - 1 - y : rotation == 180 ? in.w - 1 - x : y;
            const int oy = rotation == 90 ? x : rotation == 180 ? in.h - 1 - y : in.w - 1 - x;
            out.px[static_cast<size_t>(oy) * out.w + ox] = in.px[static_cast<size_t>(y) * in.w + x];
        }
    return out;
}

}  // namespace

bool Mp4_Probe(const std::wstring& path, VideoInfo& info, std::wstring& err) {
    MfScope mf;
    Source s;
    if (!mf.mf || !OpenSource(path, s, err)) return false;
    info.w = s.W;
    info.h = s.H;
    if (s.rotation == 90 || s.rotation == 270) std::swap(info.w, info.h);
    info.fps = s.fps;
    info.sound = s.aIdx != MAXDWORD;
    info.durationMs = DurationMs(s.r.Get());
    // Some files open fine but can't be decoded by Windows: the first picture tells.
    for (;;) {
        DWORD flags = 0;
        ComPtr<IMFSample> sample;
        if (FAILED(s.r->ReadSample(s.vIdx, 0, nullptr, &flags, nullptr, &sample)) ||
            (flags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_ENDOFSTREAM))) {
            err = L"can't decode the picture";
            return false;
        }
        if (sample) return true;
    }
}

void Mp4_Thumbs(const std::wstring& path, const std::atomic<bool>& cancel, const std::function<void(TrimThumb&&)>& add) {
    MfScope mf;
    Source s;
    std::wstring err;
    if (!mf.mf || !OpenSource(path, s, err)) return;
    const LONGLONG step = std::max<LONGLONG>(100, DurationMs(s.r.Get()) / 100) * 10000;
    // Short videos are read through; in longer ones each picture is the keyframe a jump lands on.
    const bool jump = step > 6000000;
    const double f = std::min({1.0, 360.0 / std::max(s.W, s.H), 200.0 / std::min(s.W, s.H)});
    const int tw = std::max(1, static_cast<int>(s.W * f)), th = std::max(1, static_cast<int>(s.H * f));
    LONGLONG next = 0, last = -1;
    while (!cancel) {
        DWORD flags = 0;
        LONGLONG ts = 0;
        ComPtr<IMFSample> sample;
        if (FAILED(s.r->ReadSample(s.vIdx, 0, nullptr, &flags, &ts, &sample)) ||
            (flags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_ENDOFSTREAM)))
            return;
        if (!sample || (!jump && ts < next)) continue;
        ComPtr<IMFMediaBuffer> buf;
        BYTE* d = nullptr;
        LONG pitch = 0;
        if (ts > last && SUCCEEDED(sample->GetBufferByIndex(0, &buf))) {
            ComPtr<IMF2DBuffer> b2;
            const bool locked2d = SUCCEEDED(buf.As(&b2)) && SUCCEEDED(b2->Lock2D(&d, &pitch));
            if (!locked2d) {
                if (FAILED(buf->Lock(&d, nullptr, nullptr))) return;
                pitch = static_cast<LONG>(s.fw) * 4;
            }
            TrimThumb t;
            t.ms = static_cast<uint32_t>(ts / 10000);
            t.img.w = tw;
            t.img.h = th;
            t.img.px.resize(static_cast<size_t>(tw) * th);
            Downscale(d, pitch, s.W, s.H, t.img.px.data(), tw, th);
            if (locked2d) b2->Unlock2D();
            else buf->Unlock();
            t.img = Turned(std::move(t.img), s.rotation);
            add(std::move(t));
            last = ts;
        }
        next += step;
        if (jump) {
            PROPVARIANT v;
            PropVariantInit(&v);
            v.vt = VT_I8;
            v.hVal.QuadPart = next;
            if (FAILED(s.r->SetCurrentPosition(GUID_NULL, v))) return;
        }
    }
}

void Mp4_ShrinkSize(int w, int h, int percent, bool busy, int& outW, int& outH) {
    double f = busy ? std::clamp(percent, 1, 100) / 100.0 : 1.0;
    f = std::max(f, std::min(1.0, 640.0 / std::max(1, std::max(w, h))));  // never below 640 on the long side
    outW = f >= 1.0 ? w : std::max(16, static_cast<int>(std::lround(w * f)) & ~1);
    outH = f >= 1.0 ? h : std::max(16, static_cast<int>(std::lround(h * f)) & ~1);
}

void Mp4_FitSize(int w, int h, int fps, int kbps, int& outW, int& outH) {
    // About 0.07 bits per pixel keeps moving pictures clean; fewer pixels when the bitrate is low.
    const double room = kbps * 1000.0 / (std::max(1, fps) * 0.07);
    double f = std::min(1.0, std::sqrt(room / std::max(1.0, static_cast<double>(w) * h)));
    f = std::max(f, std::min(1.0, 640.0 / std::max(1, std::max(w, h))));  // never below 640 on the long side
    outW = std::max(16, static_cast<int>(w * f)) & ~1;
    outH = std::max(16, static_cast<int>(h * f)) & ~1;
}

void Mp4_Downscale(const uint32_t* src, int sw, int sh, uint32_t* dst, int dw, int dh) {
    // A band of rows per thread (a few: the GIFs are being made at the same time).
    const int n = std::clamp(static_cast<int>(std::thread::hardware_concurrency()) / 5, 1, 4);
    std::thread t[4];
    for (int i = 1; i < n; ++i)
        t[i] = std::thread([=] {
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
            Downscale(reinterpret_cast<const BYTE*>(src), sw * 4, sw, sh, dst, dw, dh, dh * i / n, dh * (i + 1) / n);
        });
    Downscale(reinterpret_cast<const BYTE*>(src), sw * 4, sw, sh, dst, dw, dh, 0, dh / n);
    for (int i = 1; i < n; ++i) t[i].join();
}

namespace {
const wchar_t kTooBig[] = L"still over the limit";

// Size of a file that may still be being written (the folder's own listing lags behind).
uint64_t SizeNow(const std::wstring& path) {
    HANDLE f = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    LARGE_INTEGER n{};
    if (f == INVALID_HANDLE_VALUE) return 0;
    GetFileSizeEx(f, &n);
    CloseHandle(f);
    return static_cast<uint64_t>(n.QuadPart);
}

// H.264 with AAC sound (or none) in an .mp4: plays in Discord as it is. ms: how long it is.
bool PlaysAnywhere(const std::wstring& path, uint32_t& ms) {
    ComPtr<IMFSourceReader> r;
    if (FAILED(MFCreateSourceReaderFromURL(path.c_str(), nullptr, &r))) return false;
    ms = DurationMs(r.Get());
    bool video = false;
    for (DWORD i = 0;; ++i) {
        ComPtr<IMFMediaType> t;
        if (FAILED(r->GetNativeMediaType(i, 0, &t))) break;
        GUID major{}, sub{};
        t->GetGUID(MF_MT_MAJOR_TYPE, &major);
        t->GetGUID(MF_MT_SUBTYPE, &sub);
        if (major == MFMediaType_Video) {
            if (sub != MFVideoFormat_H264 && sub != MFVideoFormat_H264_ES) return false;
            video = true;
        } else if (major == MFMediaType_Audio && sub != MFAudioFormat_AAC)
            return false;
    }
    return video && path.size() > 4 && !_wcsicmp(path.c_str() + path.size() - 4, L".mp4");
}
}  // namespace

bool Mp4_Fit(const std::wstring& src, const std::wstring& outPath, uint64_t maxBytes, const std::atomic<bool>& cancel,
             std::wstring& err, uint64_t& size, LONGLONG from, LONGLONG to, std::atomic<int>* percentDone) {
    std::atomic<int> own{0};
    if (!percentDone) percentDone = &own;
    size = 0;
    const uint64_t srcBytes = SizeNow(src);
    uint32_t ms = 0;
    bool plays = false;
    {
        MfScope mf;
        if (mf.mf) plays = PlaysAnywhere(src, ms);
    }
    const LONGLONG whole = std::max<LONGLONG>(1, ms * 10000LL);
    const bool cut = from > 0 || to < whole - 500000;  // (the timeline ends within a frame of the video)
    if (plays && !cut && srcBytes && srcBytes <= maxBytes && CopyFileW(src.c_str(), outPath.c_str(), FALSE)) {
        size = srcBytes;
        Log(L"Small enough as it is");
        return true;
    }
    const double part = std::clamp(static_cast<double>(std::min(to, whole) - from) / whole, 0.0, 1.0);
    // Measured on 2560x1392 screen recordings: the size goes up about 2.8% with each step of quality, and recordings
    // are made at 70. The whole picture at quality 5 is easier to read than a smaller one of the same size.
    constexpr double kStep = 0.028;
    constexpr int kLowest = 5, kHighest = 70;
    const double target = maxBytes * 0.92;
    double q = kHighest + std::log(target / std::max(1.0, srcBytes * part)) / kStep;
    int percent = 100, bestQ = 0;
    // Too long for that: a smaller picture, at a quality that keeps its edges clean (size goes with its width).
    constexpr int kSmallerQuality = 40;
    const auto smaller = [&](double atLowest) {
        percent = std::clamp(static_cast<int>(percent * 0.9 * target / atLowest), 10, 90);
        q = kSmallerQuality;
    };
    const double guess = srcBytes * part * std::exp((kLowest - kHighest) * kStep);
    if (guess > target * 1.6) smaller(guess);
    double lowQ = 0, lowSize = 0, highQ = 0, highSize = 0;  // the nearest that fits, and that doesn't
    std::wstring best;
    for (int attempt = 0; attempt < 5 && !cancel; ++attempt) {
        const int quality = std::clamp(static_cast<int>(std::lround(q)), kLowest, kHighest);
        if (best.size() && (quality <= bestQ || (highQ > 0 && quality >= highQ))) break;  // nothing between them
        VideoPreset vp{L"discord", L"", L"", percent, quality, 96};
        vp.maxBytes = maxBytes;
        const std::wstring file = best.empty() ? outPath : outPath + L".try.mp4";
        *percentDone = 0;
        const bool ok = Mp4_Shrink(src, vp, file, cancel, err, from, to, percentDone);
        if (!ok && err != kTooBig) break;
        size = ok ? SizeNow(file) : 0;
        const bool fits = ok && size <= maxBytes;
        // One stopped halfway: what it would have come to.
        const double full = ok ? static_cast<double>(size) : maxBytes * 100.0 / std::max(3, percentDone->load());
        Log(L"Fit: %d%% size, quality %d: %.1f MB%s", percent, quality, full / 1e6, ok ? L"" : L" (guessed, stopped)");
        if (fits) {
            if (!best.empty() && !MoveFileExW(file.c_str(), outPath.c_str(), MOVEFILE_REPLACE_EXISTING)) DeleteFileW(file.c_str());
            best = outPath;
            bestQ = quality;
            lowQ = quality;
            lowSize = full;
            if (quality == kHighest || full > maxBytes * (percent < 100 ? 0.6 : 0.75)) break;
        } else {
            DeleteFileW(file.c_str());
            size = static_cast<uint64_t>(full);
            highQ = quality;
            highSize = full;
            if (quality == kLowest && best.empty()) {
                smaller(full);
                highQ = 0;
                continue;
            }
        }
        if (lowQ > 0 && highQ > lowQ && highSize > lowSize)
            q = lowQ + (highQ - lowQ) * std::log(target / lowSize) / std::log(highSize / lowSize);
        else
            q = quality + std::log(target / full) / kStep;
    }
    if (!best.empty()) {
        size = SizeNow(outPath);
        err.clear();
        return !cancel;
    }
    // Very long: a bitrate and the picture size that goes with it.
    int kbps = std::clamp(static_cast<int>(maxBytes * 8 * 0.93 / std::max(1.0, whole * part / 1e7) / 1000) - 96, 100, 8000);
    for (int attempt = 0; attempt < 2 && !cancel && (err.empty() || err == kTooBig); ++attempt) {
        const bool ok = Mp4_Shrink(src, {L"discord", L"", L"", 100, 70, 96, kbps}, outPath, cancel, err, from, to, percentDone);
        if (!ok) break;
        size = SizeNow(outPath);
        if (size <= maxBytes) return true;
        DeleteFileW(outPath.c_str());
        kbps = std::max(100, static_cast<int>(kbps * 0.9 * maxBytes / size));
        err = kTooBig;
    }
    if (cancel) DeleteFileW(outPath.c_str());
    return false;
}

// from / to (100 ns) trim the video: frames are kept by their time (to the frame), sound to the
// sample, and both move up by `from`, so they stay in step.
bool Mp4_Shrink(const std::wstring& src, const VideoPreset& vp, const std::wstring& outPath,
                const std::atomic<bool>& cancel, std::wstring& err, LONGLONG from, LONGLONG to,
                std::atomic<int>* percentDone) {
    from = std::max<LONGLONG>(0, from);
    if (to <= from) to = from + 1;
    MfScope mf;
    if (!mf.mf) {
        err = L"Media Foundation didn't start";
        return false;
    }
    bool ok = false;
    {
        // Fastest first: decoded by the graphics card, by the processor, then through RGB (any other colors).
        const ComPtr<IMFDXGIDeviceManager> gpu = VideoDevice();
        Source in;
        if (!(gpu && OpenSource(src, in, err, true, gpu.Get())) && !(in = {}, OpenSource(src, in, err, true)) &&
            !(in = {}, OpenSource(src, in, err)))
            return false;
        IMFSourceReader* const r = in.r.Get();
        const DWORD vIdx = in.vIdx, aIdx = in.aIdx;
        const int W = in.W, H = in.H, fps = in.fps;
        const UINT32 fw = in.fw;
        bool sound = false;
        if (aIdx != MAXDWORD) {
            ComPtr<IMFMediaType> at;
            MFCreateMediaType(&at);
            at->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
            at->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
            at->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
            at->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000);
            at->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
            at->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 4);
            at->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 48000 * 4);
            r->SetStreamSelection(aIdx, TRUE);
            sound = SUCCEEDED(r->SetCurrentMediaType(aIdx, nullptr, at.Get()));
            if (!sound) r->SetStreamSelection(aIdx, FALSE);
        }

        bool busy = false;
        LONGLONG kept = to - from;  // of the part that is kept
        {
            WIN32_FILE_ATTRIBUTE_DATA fa;
            const uint32_t ms = DurationMs(r);
            kept = std::max<LONGLONG>(1, std::min(to, ms * 10000LL) - from);
            if (ms && GetFileAttributesExW(src.c_str(), GetFileExInfoStandard, &fa))
                busy = Mp4_IsBusy((static_cast<uint64_t>(fa.nFileSizeHigh) << 32) | fa.nFileSizeLow, ms, W, H);
        }
        int ow = W, oh = H;
        if (vp.videoKbps > 0) Mp4_FitSize(W, H, fps, vp.videoKbps, ow, oh);
        else if (vp.maxBytes) Mp4_ShrinkSize(W, H, vp.percent, true, ow, oh);
        else Mp4_ShrinkSize(W, H, vp.percent, busy, ow, oh);

        Mp4Writer w;
        std::wstring info;
        if (!w.Open(outPath, ow, oh, fps, sound, info, vp.quality ? vp.quality : 70, vp.audioKbps, vp.videoKbps,
                    in.rotation, vp.maxBytes ? 10 : 2)) {  // fewer keyframes: more room for the picture
            err = L"no encoder";
            return false;
        }
        sound = sound && w.HasAudio();
        std::vector<uint32_t> frame(in.nv12 ? 0 : static_cast<size_t>(ow) * oh);
        bool vEnd = false, aEnd = !sound, failed = false;
        uint64_t frames = 0;
        const LONGLONG half = 10000000LL / fps / 2;  // a frame belongs to the time nearest to it
        const LONGLONG fromS = from * 48000 / 10000000, toS = to == LLONG_MAX ? LLONG_MAX : to * 48000 / 10000000;
        while (!(vEnd && aEnd)) {
            if (cancel) {
                err = L"cancelled";
                failed = true;
                break;
            }
            DWORD idx = 0, flags = 0;
            LONGLONG ts = 0;
            ComPtr<IMFSample> s;
            if (FAILED(r->ReadSample(static_cast<DWORD>(MF_SOURCE_READER_ANY_STREAM), 0, &idx, &flags, &ts, &s)) ||
                (flags & MF_SOURCE_READERF_ERROR)) {
                err = L"reading the recording failed";
                failed = true;
                break;
            }
            if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
                if (idx == vIdx) vEnd = true;
                else aEnd = true;
            }
            if (!s) continue;
            if (vp.maxBytes && idx == vIdx && frames % 60 == 59 && SizeNow(outPath) > vp.maxBytes) {
                err = kTooBig;
                failed = true;
                break;
            }
            ComPtr<IMFMediaBuffer> buf;
            if (FAILED(s->GetBufferByIndex(0, &buf))) continue;
            if (idx == vIdx) {
                if (ts < from - half) continue;
                if (to != LLONG_MAX && ts >= to - half) {
                    vEnd = true;  // past the end: the rest is not needed
                    r->SetStreamSelection(vIdx, FALSE);
                    continue;
                }
                if (percentDone) *percentDone = static_cast<int>(std::clamp<LONGLONG>((ts - from) * 100 / kept, 0, 99));
                if (in.nv12) {
                    ComPtr<IMF2DBuffer2> b;
                    BYTE *y = nullptr, *start = nullptr;
                    LONG pitch = 0;
                    DWORD size = 0;
                    if (FAILED(buf.As(&b)) || FAILED(b->Lock2DSize(MF2DBuffer_LockFlags_Read, &y, &pitch, &start, &size))) {
                        err = L"reading a frame failed";
                        failed = true;
                        break;
                    }
                    const BYTE* uv = y + static_cast<ptrdiff_t>(pitch) * (size / pitch * 2 / 3);  // rows may be padded
                    if (w.FrameNv12(std::max<LONGLONG>(0, ts - from), [&](uint8_t* d) {
                            uint8_t* duv = d + static_cast<size_t>(ow) * oh;
                            if (ow == W && oh == H) {
                                for (int i = 0; i < H; ++i) memcpy(d + static_cast<size_t>(i) * W, y + static_cast<ptrdiff_t>(i) * pitch, W);
                                for (int i = 0; i < H / 2; ++i) memcpy(duv + static_cast<size_t>(i) * W, uv + static_cast<ptrdiff_t>(i) * pitch, W);
                            } else {
                                DownscalePlane(y, pitch, W, H, d, ow, oh, 1);
                                DownscalePlane(uv, pitch, W / 2, H / 2, duv, ow / 2, oh / 2, 2);
                            }
                        }))
                        ++frames;
                    b->Unlock2D();
                    continue;
                }
                ComPtr<IMF2DBuffer> b2;
                BYTE* scan0 = nullptr;
                LONG pitch = 0;
                const bool locked2d = SUCCEEDED(buf.As(&b2)) && SUCCEEDED(b2->Lock2D(&scan0, &pitch));
                if (!locked2d) {
                    if (FAILED(buf->Lock(&scan0, nullptr, nullptr))) continue;
                    pitch = static_cast<LONG>(fw) * 4;
                }
                if (ow == W && oh == H)
                    for (int y = 0; y < H; ++y)
                        memcpy(&frame[static_cast<size_t>(y) * ow], scan0 + static_cast<ptrdiff_t>(y) * pitch,
                               static_cast<size_t>(W) * 4);
                else
                    Downscale(scan0, pitch, W, H, frame.data(), ow, oh);
                if (locked2d) b2->Unlock2D();
                else buf->Unlock();
                if (w.Frame(std::max<LONGLONG>(0, ts - from), frame.data())) ++frames;
            } else if (idx == aIdx && sound) {
                BYTE* d = nullptr;
                DWORD len = 0;
                if (FAILED(buf->Lock(&d, nullptr, &len))) continue;
                // This packet's samples, cut to [from, to) to the sample.
                const LONGLONG s0 = (ts * 48000 + 5000000) / 10000000, s1 = s0 + len / 4;
                const LONGLONG k0 = std::max(s0, fromS), k1 = std::min(s1, toS);
                if (k1 > k0)
                    w.Audio((k0 - fromS) * 10000000 / 48000, reinterpret_cast<const int16_t*>(d) + (k0 - s0) * 2,
                            static_cast<UINT32>(k1 - k0));
                buf->Unlock();
                if (s0 >= toS) {
                    aEnd = true;
                    r->SetStreamSelection(aIdx, FALSE);
                }
            }
        }
        if (!failed && frames == 0) {
            err = L"no frames";
            failed = true;
        }
        if (!failed) {
            ok = w.Close();
            Log(L"Video made: %llu frames, %dx%d, read %s, %s", frames, ow, oh,
                !in.nv12 ? L"as RGB" : L"as NV12", info.c_str());
            if (!ok) err = L"finishing the file failed";
        }
        // (when failed, the writer is dropped unfinished here and the file deleted below)
    }
    if (!ok) DeleteFileW(outPath.c_str());
    return ok;
}
