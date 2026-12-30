// Screen recording, GIF and MP4: a red border around the area, a small bar with the time and
// Stop / Cancel, and the capture thread. GIF: 25 frames a second, only changed tiles go to disk, then
// a save window offers three ready-made GIFs with their real file sizes. MP4: 30 frames a second
// straight into the H.264 encoder (video.cpp); Stop saves it to the screenshots folder at once.
// The border, bar and save window are hidden from screen capture, so they never end up in a recording.
// Pause (bar button or hotkey): the capture clock stops, so the paused time is simply not in the
// recording, and the sound (audio.cpp) leaves the same span out. "Show keys and clicks" (overlay.cpp)
// is drawn into each frame. The save window has a timeline (trim.cpp) to cut off the start or the end.
// Convert: the same save window on a video file that already exists, which is only ever read.
#include "app.h"
#include "fluent.h"
#include "theme.h"
#include "../res/resource.h"

#include <windowsx.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shellscalingapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <climits>
#include <cmath>
#include <thread>

namespace {

constexpr wchar_t kBarClass[] = L"CaniveteGifBar";
constexpr wchar_t kBorderClass[] = L"CaniveteGifBorder";
constexpr wchar_t kSaveClass[] = L"CaniveteGifSave";
constexpr UINT WM_REC_DONE = WM_APP + 40;     // capture thread finished; wParam 1 = hit the size limit
constexpr UINT WM_GIF_ENCODED = WM_APP + 41;  // wParam = preset index
constexpr UINT WM_THUMB = WM_APP + 42;        // lParam = a TrimThumb of the video being converted
constexpr int kFrameMs = 40;                  // 25 frames a second, the most any preset uses
constexpr int kVideoFps = 30;
constexpr uint64_t kMaxBytes = 12ull << 30;   // a GIF recording stops itself at 12 GB of changes (or when the disk is nearly full)
constexpr uint64_t kKeepFree = 2ull << 30;    // ... leaving this much free on the disk
constexpr COLORREF kRed = RGB(232, 44, 56);
constexpr DWORD kExcludeFromCapture = 0x11;   // WDA_EXCLUDEFROMCAPTURE
enum {
    IDC_STOP = 101,
    IDC_CANCELREC = 102,
    IDC_PAUSE = 103,
    IDC_KEYS = 104,
    IDC_PRESET0 = 110,
    IDC_DISCARD = 120,
    IDC_INFO = 121,
    IDC_UPLOADTOO = 122,
    IDC_TRIM = 123, IDC_HINT = 124,
};
constexpr UINT_PTR kTimerTick = 1, kTimerTestStop = 2;
constexpr int kPauseHotkey = 1;  // the bar's own hotkey id (pause / resume), only while recording
constexpr int kThumbMax = 200;   // timeline pictures kept; past that, every other one goes

double NowMs() {
    static const double freq = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return static_cast<double>(f.QuadPart) / 1000.0;
    }();
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return static_cast<double>(c.QuadPart) / freq;
}

struct Recording {
    RECT rect{};
    std::wstring file;  // the recording (.cgf, or the .mp4 being written)
    std::wstring stem;  // where its choices are made: this + "-discord.mp4" and so on
    bool existing = false;  // converting: `file` is the user's own video, never changed, moved or deleted
    int fps = kVideoFps;    // video
    GifWriter writer;
    bool video = false;
    Mp4Writer mp4;
    std::wstring error;  // video: what went wrong
    std::wstring soundInfo;  // video: what sound was recorded, for the log
    uint64_t frames = 0, dropped = 0;
    uint64_t maxBytes = kMaxBytes;  // GIF: the recording stops itself past this size
    std::thread thread;
    std::atomic<bool> stop{false};
    std::atomic<bool> started{false};
    double start = 0;  // NowMs() of the first frame
    uint32_t durationMs = 0;
    bool cancelled = false;
    bool fake = false;  // test mode: draw a moving test picture instead of grabbing the screen
    CaptureResult meta;  // app in front and size, for the file name
    // Pause: the bar asks, the capture thread does it (and keeps the paused time out of the clock).
    std::atomic<bool> pauseReq{false}, paused{false};
    std::atomic<uint32_t> activeMs{0};  // recording time so far, pauses left out (the bar's clock)
    double pausedMs = 0;                // capture thread: total time paused
    // Timeline pictures for the save window (capture thread; read once it has finished).
    std::vector<TrimThumb> thumbs;
    uint32_t thumbEvery = 100, nextThumb = 0;
    // Test mode hooks (environment): a pause at a recording time, and made-up keys and clicks.
    uint32_t testPauseAt = UINT32_MAX, testPauseFor = 0;
    struct TestInput {
        uint32_t ms;
        wchar_t kind;  // 'L' / 'R' click at pt, 'K' key combination
        POINT pt;
        Hotkey key;
    };
    std::vector<TestInput> testInput;
};

struct Encoded {
    std::wstring path;
    uint64_t size = 0;
    ULONGLONG ms = 0;
    bool done = false, ok = false;
};

// The save window's choices: the three presets, one made to fit in a Discord message, then (GIF recordings only)
// an animated WebP.
constexpr int kDiscord = kGifPresetCount;
constexpr int kWebp = kGifPresetCount + 1;
constexpr int kChoices = kGifPresetCount + 2;
constexpr int kWebpQuality = 80, kWebpFps = 15;
constexpr uint64_t kDiscordBytes = 19'500'000;  // Discord's free limit is 20 MB (since August 2026)

struct State {
    std::unique_ptr<Recording> rec;
    HWND bar = nullptr, save = nullptr;
    HWND borders[4]{};
    HFONT barFont = nullptr, barBody = nullptr, saveFont = nullptr, bigFont = nullptr;
    std::atomic<bool> cancelEncode[kChoices]{};
    std::atomic<int> percent[kChoices]{};  // how far each one is
    int chosen = -1;      // picked before it was ready: saved as soon as it is
    bool asking = false;  // the "Throw this recording away?" question is up
    std::thread encoders[kChoices];
    Encoded enc[kChoices];
    std::wstring note[kChoices];  // the text on each button now
    int def = 1;  // preset Enter takes
    double scale = 1;
    HWND trim = nullptr;               // the save window's timeline
    uint32_t trimFrom = 0, trimTo = 0;  // what it keeps (ms)
    std::thread thumbs;  // converting: reads the timeline pictures
    std::atomic<bool> cancelThumbs{false};
    bool pauseKey = false;             // the bar's pause hotkey is registered
} R;

int Px(double v) { return static_cast<int>(std::lround(v * R.scale)); }

std::wstring SizeText(uint64_t b) {
    wchar_t s[32];
    if (b >= 1024 * 1024) swprintf_s(s, L"%.1f MB", b / (1024.0 * 1024.0));
    else swprintf_s(s, L"%llu KB", std::max<uint64_t>(1, (b + 512) / 1024));
    return s;
}

uint64_t FileSize(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa)) return 0;
    return (static_cast<uint64_t>(fa.nFileSizeHigh) << 32) | fa.nFileSizeLow;
}

HFONT MessageFont(UINT dpi, double grow, bool bold) {
    NONCLIENTMETRICSW ncm{sizeof(ncm)};
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0, dpi);
    ncm.lfMessageFont.lfHeight = static_cast<LONG>(std::lround(ncm.lfMessageFont.lfHeight * grow));
    if (bold) ncm.lfMessageFont.lfWeight = FW_SEMIBOLD;
    return CreateFontIndirectW(&ncm.lfMessageFont);
}

UINT DpiAt(const RECT& r) {
    UINT dx = 96, dy = 96;
    if (FAILED(GetDpiForMonitor(MonitorFromRect(&r, MONITOR_DEFAULTTONEAREST), MDT_EFFECTIVE_DPI, &dx, &dy))) dx = 96;
    return dx;
}

RECT WorkAreaAt(const RECT& r) {
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(MonitorFromRect(&r, MONITOR_DEFAULTTONEAREST), &mi);
    return mi.rcWork;
}

// Where recordings live until saved. The test copy keeps its own, so it never touches the real one's.
std::wstring TempFolder() {
    wchar_t t[MAX_PATH];
    GetTempPathW(MAX_PATH, t);
    std::wstring dir = TestMode() ? AppDataDir() + L"\\gif-temp" : std::wstring(t) + L"Canivete";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}

// Leftovers of a recording that never finished (Canivete closed or crashed meanwhile).
void DeleteLeftovers() {
    const std::wstring dir = TempFolder();
    for (const wchar_t* pattern : {L"\\gif-*", L"\\vid-*"}) {
        WIN32_FIND_DATAW fd;
        HANDLE f = FindFirstFileW((dir + pattern).c_str(), &fd);
        if (f == INVALID_HANDLE_VALUE) continue;
        do DeleteFileW((dir + L"\\" + fd.cFileName).c_str());
        while (FindNextFileW(f, &fd));
        FindClose(f);
    }
}

void ProcessOf(HWND h, std::wstring& proc, std::wstring& title) {
    proc.clear();
    title.clear();
    if (!h) return;
    wchar_t buf[512];
    if (GetWindowTextW(h, buf, 512)) title = buf;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        DWORD n = 512;
        if (QueryFullProcessImageNameW(p, 0, buf, &n)) {
            std::wstring s = buf;
            s = s.substr(s.find_last_of(L'\\') + 1);
            if (s.size() > 4 && !_wcsicmp(s.c_str() + s.size() - 4, L".exe")) s.resize(s.size() - 4);
            proc = s;
        }
        CloseHandle(p);
    }
}

// Test picture: a still gradient, a box moving across, and a counter, so frames change a little.
// The top-right corner is white for the first 100 ms of every whole second of real time (pauses
// included) and black otherwise: the test sound beeps on the same seconds (audio.cpp).
void DrawFake(Dib& d, double t, double wall) {
    for (int y = 0; y < d.h; ++y)
        for (int x = 0; x < d.w; ++x)
            d.bits[static_cast<size_t>(y) * d.w + x] =
                (static_cast<uint32_t>(x * 255 / std::max(1, d.w - 1)) << 16) |
                (static_cast<uint32_t>(y * 255 / std::max(1, d.h - 1)) << 8) | 0x60;
    const int bx = static_cast<int>(t / 8) % std::max(1, d.w - 60);
    RECT box{bx, d.h / 3, bx + 50, d.h / 3 + 50};
    SetDCBrushColor(d.dc, RGB(255, 255, 255));
    FillRect(d.dc, &box, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    wchar_t s[32];
    swprintf_s(s, L"%.1f s", t / 1000);
    SetBkMode(d.dc, TRANSPARENT);
    SetTextColor(d.dc, RGB(0, 0, 0));
    TextOutW(d.dc, 10, 10, s, static_cast<int>(wcslen(s)));
    static const bool noise = [] {  // tests: every pixel changes every frame (like a game)
        wchar_t v[8];
        return GetEnvironmentVariableW(L"CANIVETE_GIF_FAKE", v, 8) > 0 && !_wcsicmp(v, L"noise");
    }();
    if (noise) {
        GdiFlush();
        uint32_t rnd = static_cast<uint32_t>(wall * 1000) | 1;
        for (size_t i = 0, n = static_cast<size_t>(d.w) * d.h; i < n; ++i) {
            rnd ^= rnd << 13;
            rnd ^= rnd >> 17;
            rnd ^= rnd << 5;
            d.bits[i] = rnd & 0xFFFFFF;
        }
    }
    const int fs = std::min(32, std::min(d.w, d.h) / 4);
    RECT flash{d.w - fs, 0, d.w, fs};
    SetDCBrushColor(d.dc, std::fmod(wall, 1000.0) < 100 ? RGB(255, 255, 255) : RGB(0, 0, 0));
    FillRect(d.dc, &flash, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

// A small copy of a frame for the timeline (box filter, fits in 360 x 200).
Image MakeThumb(const uint32_t* px, int w, int h) {
    const double f = std::min({1.0, 360.0 / w, 200.0 / h});
    Image img;
    img.w = std::max(1, static_cast<int>(w * f));
    img.h = std::max(1, static_cast<int>(h * f));
    img.px.resize(static_cast<size_t>(img.w) * img.h);
    for (int y = 0; y < img.h; ++y) {
        const int y0 = y * h / img.h, y1 = std::max(y0 + 1, (y + 1) * h / img.h);
        for (int x = 0; x < img.w; ++x) {
            const int x0 = x * w / img.w, x1 = std::max(x0 + 1, (x + 1) * w / img.w);
            // at most 4 x 4 samples per output pixel: plenty for a preview
            const int sx = std::max(1, (x1 - x0) / 4), sy = std::max(1, (y1 - y0) / 4);
            uint32_t r = 0, g = 0, b = 0, n = 0;
            for (int yy = y0; yy < y1; yy += sy)
                for (int xx = x0; xx < x1; xx += sx) {
                    const uint32_t c = px[static_cast<size_t>(yy) * w + xx];
                    r += (c >> 16) & 255;
                    g += (c >> 8) & 255;
                    b += c & 255;
                    ++n;
                }
            img.px[static_cast<size_t>(y) * img.w + x] = (r / n) << 16 | (g / n) << 8 | (b / n);
        }
    }
    return img;
}

// Test mode: "300:L:40,40;600:K:Ctrl+B;900:R:100,60" (recording ms, then a click at a point in the
// area or a key combination) and "2000,1500" (pause at 2 s of recording, for 1.5 s).
void ReadTestHooks(Recording& rec) {
    if (!TestMode()) return;
    wchar_t buf[2048];
    if (GetEnvironmentVariableW(L"CANIVETE_REC_PAUSE", buf, 2048) > 0) {
        unsigned at = 0, len = 0;
        if (swscanf_s(buf, L"%u,%u", &at, &len) == 2) {
            rec.testPauseAt = at;
            rec.testPauseFor = len;
        }
    }
    if (GetEnvironmentVariableW(L"CANIVETE_REC_INPUT", buf, 2048) > 0) {
        std::wstring all = buf;
        size_t i = 0;
        while (i < all.size()) {
            size_t e = all.find(L';', i);
            if (e == std::wstring::npos) e = all.size();
            const std::wstring item = all.substr(i, e - i);
            i = e + 1;
            const size_t c1 = item.find(L':'), c2 = c1 == std::wstring::npos ? c1 : item.find(L':', c1 + 1);
            if (c2 == std::wstring::npos) continue;
            Recording::TestInput in{};
            in.ms = static_cast<uint32_t>(_wtoi(item.substr(0, c1).c_str()));
            in.kind = item[c1 + 1];
            const std::wstring arg = item.substr(c2 + 1);
            if (in.kind == L'K') {
                if (!_wcsicmp(arg.c_str(), L"Tab")) in.key = {0, VK_TAB};  // (not a hotkey name)
                else if (!_wcsicmp(arg.c_str(), L"Esc")) in.key = {0, VK_ESCAPE};
                else if (!ParseHotkey(arg, in.key)) continue;
            } else {
                int x = 0, y = 0;
                if (swscanf_s(arg.c_str(), L"%d,%d", &x, &y) != 2) continue;
                in.pt = {rec.rect.left + x, rec.rect.top + y};
            }
            rec.testInput.push_back(in);
        }
    }
}

// Test mode: a made-up key combination or click, as the hooks would pass it on.
void InjectTestInput(const Recording::TestInput& in) {
    if (in.kind != L'K') {
        Overlay_Click(in.pt, in.kind == L'R');
        return;
    }
    const std::pair<UINT, UINT> mods[] = {
        {MOD_CONTROL, VK_LCONTROL}, {MOD_ALT, VK_LMENU}, {MOD_SHIFT, VK_LSHIFT}, {MOD_WIN, VK_LWIN}};
    for (const auto& [m, vk] : mods)
        if (in.key.mods & m) Overlay_Key(vk, true);
    Overlay_Key(in.key.vk, true);
    Overlay_Key(in.key.vk, false);
    for (const auto& [m, vk] : mods)
        if (in.key.mods & m) Overlay_Key(vk, false);
}

// The capture thread: grabs the area on a fixed clock. GIF: every 40 ms, writes the tiles that
// changed. Video: 30 times a second, each frame goes to the encoder.
void CaptureLoop(Recording* rec, HWND notify, int delayMs) {
    const RECT r = rec->rect;
    const double period = rec->video ? 1000.0 / kVideoFps : kFrameMs;
    Dib d;
    bool full = false;
    std::unique_ptr<AudioCapture> audio;
    std::thread audioThread;
    std::atomic<bool> audioStop{false};
    if (rec->video) {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (g_settings.videoSound || g_settings.videoMic) {
            audio = std::make_unique<AudioCapture>();
            if (!audio->Open(g_settings.videoSound, g_settings.videoMic, g_settings.videoMicId, rec->soundInfo)) audio.reset();
            Log(L"Video sound: %s", rec->soundInfo.c_str());
        }
        std::wstring info;
        if (rec->mp4.Open(rec->file, r.right - r.left, r.bottom - r.top, kVideoFps, audio != nullptr, info))
            Log(L"Video encoder: %s", info.c_str());
        else
            rec->error = L"Windows couldn't start a video encoder for this area.";
        if (!rec->mp4.HasAudio()) audio.reset();
    }
    if (rec->error.empty() && d.Create(r.right - r.left, r.bottom - r.top)) {
        HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        if (!timer) timer = CreateWaitableTimerW(nullptr, TRUE, nullptr);
        auto wait = [&](double ms) {
            if (ms <= 0) return;
            LARGE_INTEGER due;
            due.QuadPart = -static_cast<LONGLONG>(ms * 10000);
            SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
            WaitForSingleObject(timer, 1000);
        };
        wait(delayMs);  // let the area picker fade away first
        HDC screen = GetDC(nullptr);
        HdrGrab hdr;  // monitors with HDR on: true colors instead of the washed-out GDI copy
        const bool hdrOn = !rec->fake && hdr.Open(r);
        rec->start = NowMs();
        rec->started = true;
        if (audio)
            audioThread = std::thread([&audio, &audioStop, rec] {
                CoInitializeEx(nullptr, COINIT_MULTITHREADED);
                audio->Run(std::llround(rec->start * 10000), audioStop,
                           [rec](LONGLONG t, const int16_t* f, UINT32 n) { rec->mp4.Audio(t, f, n); });
                CoUninitialize();
            });
        size_t nextInput = 0;
        bool testPaused = false;
        double testResumeAt = 0;
        for (uint64_t k = 0; !rec->stop; ++k) {
            if (!testPaused && rec->testPauseFor && rec->activeMs >= rec->testPauseAt) {
                testPaused = true;
                testResumeAt = NowMs() + rec->testPauseFor;
                rec->pauseReq = true;
                Log(L"Test: pause at %u ms for %u ms", rec->activeMs.load(), rec->testPauseFor);
            }
            if (rec->pauseReq) {  // paused: the clock stops until resumed (or stopped)
                const double p0 = NowMs();
                if (audio) audio->Pause(std::llround(p0 * 10000));
                Overlay_Paused(true);
                rec->paused = true;
                while (rec->pauseReq && !rec->stop) {
                    wait(10);
                    if (testPaused && testResumeAt && NowMs() >= testResumeAt) {
                        testResumeAt = 0;
                        rec->pauseReq = false;
                    }
                }
                const double p1 = NowMs();
                rec->pausedMs += p1 - p0;
                if (audio) audio->Resume(std::llround(p1 * 10000));
                Overlay_Paused(false);
                rec->paused = false;
                Log(L"Recording %s after %.0f ms paused", rec->stop ? L"stopped" : L"resumed", p1 - p0);
                if (rec->stop) break;
            }
            const double now = NowMs() - rec->start - rec->pausedMs;
            const double target = static_cast<double>(k) * period;
            if (target > now) wait(target - now);
            else if (now - target > period) {  // fell behind: skip
                const uint64_t nk = static_cast<uint64_t>(now / period);
                rec->dropped += nk - k;
                k = nk;
            }
            if (rec->stop || rec->pauseReq) {  // (a pause asked for while waiting: no frame)
                --k;
                if (rec->stop) break;
                continue;
            }
            const double wall = NowMs() - rec->start;
            const double t = wall - rec->pausedMs;
            rec->activeMs = static_cast<uint32_t>(t);
            for (; nextInput < rec->testInput.size() && rec->testInput[nextInput].ms <= t; ++nextInput)
                InjectTestInput(rec->testInput[nextInput]);
            if (rec->fake) {
                DrawFake(d, t, wall);
            } else {
                BitBlt(d.dc, 0, 0, d.w, d.h, screen, r.left, r.top, SRCCOPY);
                if (hdrOn) {
                    GdiFlush();
                    hdr.Fix(d, r, 100);
                }
                DrawCursorAt(d.dc, r.left, r.top);
            }
            GdiFlush();
            Overlay_Draw(d.bits, d.w, d.h);  // keys and clicks, when on
            if (t >= rec->nextThumb) {
                rec->thumbs.push_back({static_cast<uint32_t>(t), MakeThumb(d.bits, d.w, d.h)});
                rec->nextThumb = static_cast<uint32_t>(t) + rec->thumbEvery;
                if (rec->thumbs.size() >= kThumbMax) {  // long recording: keep every other one
                    std::vector<TrimThumb> half;
                    for (size_t i = 0; i < rec->thumbs.size(); i += 2) half.push_back(std::move(rec->thumbs[i]));
                    rec->thumbs = std::move(half);
                    rec->thumbEvery *= 2;
                }
            }
            if (rec->video) {
                if (!rec->mp4.Frame(static_cast<LONGLONG>(k) * 10000000LL / kVideoFps, d.bits)) {
                    rec->error = L"The video encoder stopped working.";
                    break;
                }
                ++rec->frames;
                continue;
            }
            rec->writer.Frame(static_cast<uint32_t>(t), d.bits);
            if (rec->writer.Bytes() > rec->maxBytes) {
                full = true;
                break;
            }
        }
        ReleaseDC(nullptr, screen);
        if (timer) CloseHandle(timer);
    }
    rec->durationMs = rec->started ? static_cast<uint32_t>(NowMs() - rec->start - rec->pausedMs) : 0;
    audioStop = true;
    if (audioThread.joinable()) audioThread.join();
    if (audio) {
        wchar_t s[128];
        swprintf_s(s, L", sound %.2f s (%llu ms silence added, %llu ms cut)", audio->Frames() / 48000.0,
                   audio->Padded() / 48, audio->Cut() / 48);
        rec->soundInfo += s;
    }
    if (rec->video) {
        if (!rec->mp4.Close() && rec->frames > 0 && rec->error.empty()) rec->error = L"The video file couldn't be finished.";
        CoUninitialize();
    } else {
        rec->writer.Close(rec->durationMs);
    }
    if (notify) PostMessageW(notify, WM_REC_DONE, full ? 1 : 0, 0);
}

// ---- save window -----------------------------------------------------------------------------

// The save window serves both GIFs and videos; these pick the right list of choices.
static_assert(kGifPresetCount == kVideoPresetCount, "the save window has one button per choice");
bool SavingVideo() { return R.rec && R.rec->video; }
int Shown() { return SavingVideo() ? kWebp : kChoices; }  // buttons in the window (no WebP for videos)
const wchar_t* PresetKey(int i) {
    if (i == kWebp) return L"webp";
    return i == kDiscord ? L"discord" : SavingVideo() ? kVideoPresets[i].key : kGifPresets[i].key;
}
const wchar_t* PresetTitle(int i) {
    if (i == kWebp) return L"WebP (much smaller)";
    return i == kDiscord ? L"For Discord" : SavingVideo() ? kVideoPresets[i].title : kGifPresets[i].title;
}

bool Converting() { return R.rec && R.rec->existing; }
bool Trimmed() { return R.rec && (R.trimFrom > 0 || R.trimTo < R.rec->durationMs); }

// Video "Best quality" keeps the recording as it is; cut, it is made again at high quality.
VideoPreset VideoChoice(int i) {
    VideoPreset p = kVideoPresets[i];
    if (!p.quality && Trimmed()) p.quality = 90;
    return p;
}

std::wstring Percent(int i) {
    const int p = R.percent[i];
    return p > 0 ? L" " + std::to_wstring(p) + L"%" : L"";
}

std::wstring Note(int i) {
    if (i == kDiscord || i == kWebp) {
        std::wstring s = i == kWebp ? L"15 frames a second, all colors, plays in browsers"
                                    : L"a video under 20 MB, plays right in the chat";
        const Encoded& e = R.enc[i];
        if (R.chosen >= 0 && R.chosen != i) return s;
        if (!e.done) s += L"   ·   making it…" + Percent(i);
        else if (!e.ok) s += i == kDiscord && e.size > kDiscordBytes ? L"   ·   too long, cut it below" : L"   ·   failed";
        else s += L"   ·   " + SizeText(e.size);
        return s;
    }
    std::wstring s = SavingVideo() ? kVideoPresets[i].note : kGifPresets[i].note;
    if (SavingVideo() && !kVideoPresets[i].quality && Trimmed()) s = L"made again at high quality";
    if (SavingVideo()) {  // the real picture size, which depends on the recording
        const int W = R.rec->rect.right - R.rec->rect.left, H = R.rec->rect.bottom - R.rec->rect.top;
        int w = 0, h = 0;
        Mp4_ShrinkSize(W, H, kVideoPresets[i].percent, Mp4_IsBusy(FileSize(R.rec->file), R.rec->durationMs, W, H), w, h);
        s = std::to_wstring(w) + L" × " + std::to_wstring(h) + L", " + s;
    }
    const Encoded& e = R.enc[i];
    if (Converting() && !kVideoPresets[i].quality && !Trimmed()) return s + L"   ·   this is the file you have";
    if (R.chosen >= 0 && R.chosen != i) return s;
    if (!e.done) s += (R.chosen == i ? L"   ·   making it…" : L"   ·   working out the size…") + Percent(i);
    else if (!e.ok) s += L"   ·   failed";
    else s += L"   ·   " + SizeText(e.size);
    return s;
}

void UpdateButton(int i) {
    HWND b = GetDlgItem(R.save, IDC_PRESET0 + i);
    const std::wstring note = Note(i);
    if (note != R.note[i]) {
        R.note[i] = note;
        SendMessageW(b, BCM_SETNOTE, 0, reinterpret_cast<LPARAM>(note.c_str()));
    }
    // Ready to press from the start: one that is still being made is saved when it is done.
    EnableWindow(b, R.chosen < 0 && (!R.enc[i].done || R.enc[i].ok));
}

void UpdateHint() {
    SetDlgItemTextW(R.save, IDC_HINT, R.chosen >= 0 ? L"Saved as soon as it is ready."
                                      : Converting() ? L"The original stays as it is." : L"Saved and copied.");
}

void UpdateInfo() {
    if (!R.save || !R.rec) return;
    const Recording& rec = *R.rec;
    wchar_t info[160];
    const int w = rec.rect.right - rec.rect.left, h = rec.rect.bottom - rec.rect.top;
    const wchar_t* pick = rec.video ? L"Pick a size:" : L"Pick a GIF:";
    if (Trimmed())
        swprintf_s(info, L"%.1f of %.1f seconds, %d × %d pixels. %s", (R.trimTo - R.trimFrom) / 1000.0,
                   rec.durationMs / 1000.0, w, h, pick);
    else
        swprintf_s(info, L"%.1f seconds, %d × %d pixels%s. %s", rec.durationMs / 1000.0, w, h,
                   rec.existing ? (L", " + SizeText(FileSize(rec.file))).c_str() : L"", pick);
    SetDlgItemTextW(R.save, IDC_INFO, info);
}

void StopEncoders() {
    for (std::atomic<bool>& c : R.cancelEncode) c = true;
    for (std::thread& t : R.encoders)
        if (t.joinable()) t.join();
    for (Encoded& e : R.enc)
        if (!e.path.empty() && (!R.rec || e.path != R.rec->file)) DeleteFileW(e.path.c_str());
}

// Makes the three choices for the part of the recording that is kept, all at once, so each
// button can show its real size. Called again whenever the timeline changes. except: one that is not made again.
void StartEncoders(int except = -1) {
    StopEncoders();
    R.chosen = -1;
    for (std::atomic<bool>& c : R.cancelEncode) c = false;
    const Recording& rec = *R.rec;
    const std::wstring file = rec.file, stem = rec.stem;
    HWND notify = R.save;
    const bool trimmed = Trimmed();
    const uint32_t from = R.trimFrom, to = R.trimTo >= rec.durationMs ? UINT32_MAX : R.trimTo;
    for (int i = 0; i < kChoices; ++i) {
        if (i != except) R.enc[i] = {};
        R.percent[i] = 0;
        UpdateButton(i);
    }
    UpdateHint();
    if (trimmed) Log(L"Trim: %u to %u ms of %u", R.trimFrom, R.trimTo, rec.durationMs);
    const LONGLONG from100 = static_cast<LONGLONG>(from) * 10000;
    const LONGLONG to100 = to == UINT32_MAX ? LLONG_MAX : static_cast<LONGLONG>(to) * 10000;
    // For Discord: the best that stays under the size limit.
    R.enc[kDiscord].path = stem + L"-discord.mp4";
    if (except != kDiscord) R.encoders[kDiscord] = std::thread([file, notify, from, to, from100, to100, video = rec.video,
                                        lenMs = R.trimTo - R.trimFrom] {
        Encoded& e = R.enc[kDiscord];
        const ULONGLONG t0 = GetTickCount64();
        std::wstring err;
        if (video) {
            e.ok = Mp4_Fit(file, e.path, kDiscordBytes, R.cancelEncode[kDiscord], err, e.size, from100, to100, &R.percent[kDiscord]);
            e.ms = GetTickCount64() - t0;
            if (!R.cancelEncode[kDiscord])
                Log(L"Discord: %s in %llu ms%s%s", SizeText(e.size).c_str(), e.ms, e.ok ? L"" : L", failed: ", err.c_str());
            e.done = true;
            PostMessageW(notify, WM_GIF_ENCODED, kDiscord, 0);
            return;
        }
        const double secs = std::max(1.0, lenMs / 1000.0);
        int kbps = std::clamp(static_cast<int>(kDiscordBytes * 8 * 0.93 / secs / 1000), 150, 8000);
        for (int attempt = 0; attempt < 3 && !R.cancelEncode[kDiscord]; ++attempt) {
            e.ok = Gif_ToMp4(file, e.path, kbps, R.cancelEncode[kDiscord], err, from, to);
            e.size = e.ok ? FileSize(e.path) : 0;
            if (!e.ok || e.size <= kDiscordBytes) break;
            kbps = std::max(100, static_cast<int>(kbps * 0.9 * kDiscordBytes / e.size));
            e.ok = false;
            err = L"still over the limit";
        }
        e.ms = GetTickCount64() - t0;
        if (!R.cancelEncode[kDiscord])
            Log(L"Discord: %s in %llu ms (%d kbps)%s%s", SizeText(e.size).c_str(), e.ms, kbps, e.ok ? L"" : L", failed: ",
                err.c_str());
        e.done = true;
        PostMessageW(notify, WM_GIF_ENCODED, kDiscord, 0);
    });
    if (rec.video) {
        for (int i = 0; i < kVideoPresetCount; ++i) {
            if (i == except) continue;
            const VideoPreset vp = VideoChoice(i);
            if (!vp.quality) {  // the recording as it is (nothing to convert when it is already a file)
                if (!rec.existing) R.enc[i].path = file;
                R.enc[i].size = FileSize(file);
                R.enc[i].ok = !rec.existing;
                R.enc[i].done = true;
                UpdateButton(i);
                continue;
            }
            R.enc[i].path = stem + L"-" + kVideoPresets[i].key + L".mp4";
            R.encoders[i] = std::thread([i, file, notify, vp, from100, to100] {
                Encoded& e = R.enc[i];
                const ULONGLONG t0 = GetTickCount64();
                std::wstring err;
                e.ok = Mp4_Shrink(file, vp, e.path, R.cancelEncode[i], err, from100, to100, &R.percent[i]);
                e.ms = GetTickCount64() - t0;
                e.size = e.ok ? FileSize(e.path) : 0;
                if (!R.cancelEncode[i])
                    Log(L"Video %s: %s in %llu ms%s%s", kVideoPresets[i].key, SizeText(e.size).c_str(), e.ms,
                        e.ok ? L"" : L", failed: ", err.c_str());
                e.done = true;
                PostMessageW(notify, WM_GIF_ENCODED, i, 0);
            });
        }
        return;
    }
    R.enc[kWebp].path = stem + L"-webp.webp";
    if (except != kWebp) R.encoders[kWebp] = std::thread([file, notify, from, to] {
        Encoded& e = R.enc[kWebp];
        const ULONGLONG t0 = GetTickCount64();
        std::wstring err;
        e.ok = Gif_ToWebp(file, e.path, R.cancelEncode[kWebp], err, from, to, kWebpQuality, kWebpFps);
        e.ms = GetTickCount64() - t0;
        e.size = e.ok ? FileSize(e.path) : 0;
        if (!R.cancelEncode[kWebp])
            Log(L"WebP: %s in %llu ms%s%s", SizeText(e.size).c_str(), e.ms, e.ok ? L"" : L", failed: ", err.c_str());
        e.done = true;
        PostMessageW(notify, WM_GIF_ENCODED, kWebp, 0);
    });
    for (int i = 0; i < kGifPresetCount; ++i) {
        if (i == except) continue;
        R.enc[i].path = stem + L"-" + kGifPresets[i].key + L".gif";
        R.encoders[i] = std::thread([i, file, notify, from, to] {
            Encoded& e = R.enc[i];
            const ULONGLONG t0 = GetTickCount64();
            std::wstring err;
            e.ok = Gif_Encode(file, kGifPresets[i], e.path, R.cancelEncode[i], err, from, to);
            e.ms = GetTickCount64() - t0;
            WIN32_FILE_ATTRIBUTE_DATA fa;
            if (e.ok && GetFileAttributesExW(e.path.c_str(), GetFileExInfoStandard, &fa))
                e.size = (static_cast<uint64_t>(fa.nFileSizeHigh) << 32) | fa.nFileSizeLow;
            if (!R.cancelEncode[i])
                Log(L"GIF %s: %s in %llu ms%s%s", kGifPresets[i].key, SizeText(e.size).c_str(), e.ms,
                    e.ok ? L"" : L", failed: ", err.c_str());
            e.done = true;
            PostMessageW(notify, WM_GIF_ENCODED, i, 0);
        });
    }
}

// A converted copy goes next to the original, named after it: "Clip (Discord).mp4".
std::wstring ConvertedPath(int i) {
    const std::wstring& f = R.rec->file;
    const wchar_t* tag = i == kDiscord ? L"Discord" : i == 0 ? L"smallest" : i == 1 ? L"balanced" : L"cut";
    return Output_FreePath(f.substr(0, f.find_last_of(L'.')) + L" (" + tag + L")", L".mp4");
}

void SaveChoice(int i) {
    Encoded& e = R.enc[i];
    if (!R.rec || (R.chosen >= 0 && R.chosen != i) || (e.done && !e.ok)) return;
    if (!e.done) {  // still being made: the others stop, so this one gets the whole computer, and it is saved when done
        if (R.chosen == i) return;
        R.chosen = i;
        for (int k = 0; k < kChoices; ++k)
            if (k != i) R.cancelEncode[k] = true;
        SetFocus(R.trim);  // the buttons go off; not on Cancel, where a second Enter would press it
        for (int k = 0; k < Shown(); ++k) UpdateButton(k);
        UpdateHint();
        Log(L"Picked before it was ready: %s (%d%%)", PresetKey(i), R.percent[i].load());
        return;
    }
    const bool video = R.rec->video || i == kDiscord;
    // Stop the other encoders first: a video's "as recorded" choice is the file they are reading.
    for (std::atomic<bool>& c : R.cancelEncode) c = true;
    for (std::thread& t : R.encoders)
        if (t.joinable()) t.join();
    const bool webp = i == kWebp;
    const bool convert = R.rec->existing;
    const std::wstring path = convert ? ConvertedPath(i) : Output_NewPath(R.rec->meta, video ? L".mp4" : webp ? L".webp" : L".gif");
    if (!MoveFileExW(e.path.c_str(), path.c_str(), MOVEFILE_COPY_ALLOWED | MOVEFILE_REPLACE_EXISTING)) {
        const std::wstring msg =
            std::wstring(video ? L"The video" : webp ? L"The WebP" : L"The GIF") + L" could not be saved to\n" + path;
        if (TestMode()) Log(L"%s", msg.c_str());
        else MessageBoxW(R.save, msg.c_str(), L"Canivete", MB_ICONWARNING);
        // The ones not finished yet were stopped: show which are still there to pick.
        for (int k = 0; k < kChoices; ++k)
            if (!R.enc[k].done || !FileSize(R.enc[k].path)) R.enc[k].ok = false, R.enc[k].done = true;
        R.chosen = -1;
        for (int k = 0; k < Shown(); ++k) UpdateButton(k);
        UpdateHint();
        return;
    }
    e.path.clear();  // moved: nothing left to clean up
    Output_CopyFile(path);
    if (!convert) {  // remembered for the next recording
        SaveSettingValue(R.rec->video ? L"Video" : L"Gif", L"Preset", PresetKey(i));
        (R.rec->video ? g_settings.videoPreset : g_settings.gifPreset) = PresetKey(i);
    }
    std::wstring what = SizeText(e.size);
    if (video) {
        const unsigned secs = (R.trimTo - R.trimFrom + 500) / 1000;
        wchar_t len[32];
        swprintf_s(len, L"%u:%02u, ", secs / 60, secs % 60);
        what = len + what;
        Log(L"Video %s (%s, %s, %u ms, sound: %s) -> %s", convert ? L"converted" : L"saved", PresetKey(i), SizeText(e.size).c_str(),
            R.trimTo - R.trimFrom, R.rec->soundInfo.empty() ? L"off" : R.rec->soundInfo.c_str(), path.c_str());
    } else
        Log(L"%s saved (%s, %s, %u ms) -> %s", webp ? L"WebP" : L"GIF", PresetKey(i), SizeText(e.size).c_str(), R.trimTo - R.trimFrom,
            path.c_str());
    HWND up = GetDlgItem(R.save, IDC_UPLOADTOO);
    if (up && SendMessageW(up, BM_GETCHECK, 0, 0) == BST_CHECKED) Upload_File(path, false);  // its own notices
    else
        Output_ShowFile(path, convert ? L"Video converted and copied" : video ? L"Video saved and copied" : webp ? L"WebP saved and copied" : L"GIF saved and copied",
                        path.substr(path.find_last_of(L'\\') + 1) + L"  (" + what + L")");
    DestroyWindow(R.save);
}

// The choice picked before it was ready is done: save it, or let the user pick another when it failed.
void ChosenDone() {
    const int i = R.chosen;
    if (i < 0 || !R.enc[i].done || R.asking) return;
    if (R.enc[i].ok) SaveChoice(i);
    else StartEncoders(i);
}

void Discard() {
    if (Converting()) {  // nothing is lost: the original stays where it is
        Log(L"Video conversion cancelled");
        DestroyWindow(R.save);
        return;
    }
    if (!TestMode()) {
        R.asking = true;
        const int a = MessageBoxW(R.save, L"Throw this recording away?", L"Canivete", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2);
        R.asking = false;
        if (a != IDYES) {
            ChosenDone();  // it may have become ready meanwhile
            return;
        }
    }
    Log(SavingVideo() ? L"Video recording discarded" : L"GIF recording discarded");
    DestroyWindow(R.save);
}

LRESULT CALLBACK SaveProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_GIF_ENCODED:
        if (wp < kChoices) UpdateButton(static_cast<int>(wp));
        if (static_cast<int>(wp) == R.chosen) ChosenDone();
        return 0;
    case WM_TIMER:  // how far each one is
        for (int i = 0; i < Shown(); ++i)
            if (!R.enc[i].done) UpdateButton(i);
        return 0;
    case WM_THUMB: {
        std::unique_ptr<TrimThumb> t(reinterpret_cast<TrimThumb*>(lp));
        if (Converting()) R.rec->thumbs.push_back(std::move(*t));
        if (R.trim) InvalidateRect(R.trim, nullptr, FALSE);
        return 0;
    }
    case WM_ERASEBKGND: {
        RECT rc;
        GetClientRect(h, &rc);
        FillRect(reinterpret_cast<HDC>(wp), &rc, Theme_Brush(Pal().window));
        return 1;
    }
    case WM_COMMAND: {
        const int id = LOWORD(wp);
        if (id == IDC_TRIM) {
            if (HIWORD(wp) == kTrimChanged && R.trim) {
                Trim_Get(R.trim, R.trimFrom, R.trimTo);
                UpdateInfo();
                StartEncoders();
            }
            return 0;
        }
        if (id >= IDC_PRESET0 && id < IDC_PRESET0 + Shown()) SaveChoice(id - IDC_PRESET0);
        else if (id == IDOK) SaveChoice(R.def);
        else if (id == IDC_DISCARD || id == IDCANCEL) Discard();
        else if (id == IDC_UPLOADTOO && HIWORD(wp) == BN_CLICKED && !Converting()) {  // remembered for next time
            const bool on = SendMessageW(reinterpret_cast<HWND>(lp), BM_GETCHECK, 0, 0) == BST_CHECKED;
            const bool video = SavingVideo();
            (video ? g_settings.uploadVideo : g_settings.uploadGif) = on;
            SaveSettingValue(L"Upload", video ? L"AutoVideo" : L"AutoGif", on ? L"1" : L"0");
        }
        return 0;
    }
    case WM_CLOSE:
        Discard();
        return 0;
    case WM_DPICHANGED: {  // dragged to a monitor with another scale: grow or shrink everything with it
        const int oldDpi = static_cast<int>(std::lround(R.scale * 96)), newDpi = HIWORD(wp);
        if (newDpi > 0 && newDpi != oldDpi) {
            R.scale = newDpi / 96.0;
            R.saveFont = Fluent_Font(kTypeBody, newDpi);
            R.bigFont = Fluent_Font(kTypeBodyStrong, newDpi);
            for (HWND c = GetWindow(h, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) {
                RECT cr;
                GetWindowRect(c, &cr);
                MapWindowPoints(nullptr, h, reinterpret_cast<POINT*>(&cr), 2);
                SetWindowPos(c, nullptr, MulDiv(cr.left, newDpi, oldDpi), MulDiv(cr.top, newDpi, oldDpi),
                             MulDiv(cr.right - cr.left, newDpi, oldDpi), MulDiv(cr.bottom - cr.top, newDpi, oldDpi),
                             SWP_NOZORDER | SWP_NOACTIVATE);
                SendMessageW(c, WM_SETFONT,
                             reinterpret_cast<WPARAM>(GetDlgCtrlID(c) == IDC_INFO ? R.bigFont : R.saveFont), FALSE);
            }
            if (R.trim) Trim_SetDpi(R.trim, newDpi);
        }
        const RECT* r = reinterpret_cast<const RECT*>(lp);
        SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        InvalidateRect(h, nullptr, TRUE);
        return 0;
    }
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
        SetBkMode(reinterpret_cast<HDC>(wp), TRANSPARENT);
        SetTextColor(reinterpret_cast<HDC>(wp), Pal().text);
        return reinterpret_cast<LRESULT>(Theme_Brush(Pal().window));
    case WM_DESTROY: {
        StopEncoders();
        R.cancelThumbs = true;
        if (R.thumbs.joinable()) R.thumbs.join();
        if (R.rec && !R.rec->existing) DeleteFileW(R.rec->file.c_str());
        R.trim = nullptr;  // (destroyed right after this; it no longer paints the pictures freed here)
        R.rec.reset();
        R.save = nullptr;
        R.saveFont = R.bigFont = nullptr;
        return 0;
    }
    }
    return DefWindowProcW(h, msg, wp, lp);
}

void OpenSaveWindow() {
    Recording& rec = *R.rec;
    const RECT area = rec.existing ? rec.meta.screenRect : rec.rect;
    const UINT dpi = DpiAt(area);
    R.scale = dpi / 96.0;
    const int W = Px(500), pad = Px(16), btnH = Px(58), trimH = Px(214);
    const bool canUpload = Upload_Ready();
    const int H = pad + Px(24) + Px(8) + Shown() * (btnH + Px(6)) + (canUpload ? Px(30) : 0) + Px(8) +
                  trimH + Px(12) + Px(32) + pad;
    RECT wr{0, 0, W, H};
    const DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU, ex = 0;  // a normal Windows 11 title bar
    AdjustWindowRectExForDpi(&wr, style, FALSE, ex, dpi);
    const RECT work = WorkAreaAt(area);
    const int ww = wr.right - wr.left, wh = wr.bottom - wr.top;
    const int x = work.left + (work.right - work.left - ww) / 2, y = work.top + (work.bottom - work.top - wh) / 2;
    // Enter takes the choice made last time.
    const std::wstring& last = rec.video ? g_settings.videoPreset : g_settings.gifPreset;
    R.def = 1;
    for (int i = 0; i < Shown(); ++i)
        if (last == PresetKey(i)) R.def = i;
    if (rec.existing) R.def = kDiscord;
    R.save = CreateWindowExW(ex, kSaveClass, rec.existing ? L"Convert video" : rec.video ? L"Save video" : L"Save GIF", style, x, y, ww, wh, nullptr,
                             nullptr, g_hinst, nullptr);
    R.saveFont = Fluent_Font(kTypeBody, dpi);  // shared fonts, never deleted
    R.bigFont = Fluent_Font(kTypeBodyStrong, dpi);

    R.trimFrom = 0;
    R.trimTo = rec.durationMs;
    HWND t = CreateWindowExW(0, WC_STATICW, L"", WS_CHILD | WS_VISIBLE | SS_NOPREFIX, pad, pad, W - 2 * pad, Px(22),
                             R.save, reinterpret_cast<HMENU>(IDC_INFO), g_hinst, nullptr);
    SendMessageW(t, WM_SETFONT, reinterpret_cast<WPARAM>(R.bigFont), FALSE);
    int by = pad + Px(32);
    for (int i = 0; i < Shown(); ++i) {
        HWND b = CreateWindowExW(0, WC_BUTTONW, PresetTitle(i),
                                 WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_DISABLED |
                                     (i == R.def ? BS_DEFCOMMANDLINK : BS_COMMANDLINK),
                                 pad, by, W - 2 * pad, btnH, R.save, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_PRESET0 + i)),
                                 g_hinst, nullptr);
        SendMessageW(b, WM_SETFONT, reinterpret_cast<WPARAM>(R.saveFont), FALSE);
        SendMessageW(b, BCM_SETNOTE, 0, reinterpret_cast<LPARAM>(Note(i).c_str()));
        by += btnH + Px(6);
    }
    if (canUpload) {
        const std::wstring label = L"Also upload to " + Upload_ServiceName() + L" and copy the link";
        HWND c = CreateWindowExW(0, WC_BUTTONW, label.c_str(), WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                                 pad, by + Px(2), W - 2 * pad, Px(24), R.save,
                                 reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_UPLOADTOO)), g_hinst, nullptr);
        SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(R.saveFont), FALSE);
        if (!rec.existing && Upload_Auto(rec.video ? UploadKind::Video : UploadKind::Gif)) SendMessageW(c, BM_SETCHECK, BST_CHECKED, 0);
        by += Px(30);
    }
    // The timeline: cut off the start or the end. The choices above are made again when it changes.
    R.trim = Trim_Create(R.save, IDC_TRIM, pad, by + Px(8), W - 2 * pad, trimH, &rec.thumbs, rec.durationMs,
                         rec.video ? rec.fps : 1000 / kFrameMs, dpi);
    SendMessageW(R.trim, WM_SETFONT, reinterpret_cast<WPARAM>(R.saveFont), FALSE);
    if (TestMode()) {  // "from,to" in ms: as if the handles were moved
        wchar_t tv[64];
        unsigned from = 0, to = 0;
        if (GetEnvironmentVariableW(L"CANIVETE_REC_TRIM", tv, 64) > 0 && swscanf_s(tv, L"%u,%u", &from, &to) == 2) {
            const int fps = rec.video ? rec.fps : 1000 / kFrameMs;
            Trim_Set(R.trim, Trim_SnapMs(from, fps), std::min(Trim_SnapMs(to, fps), rec.durationMs));
            Trim_Get(R.trim, R.trimFrom, R.trimTo);
        }
    }
    UpdateInfo();
    HWND d = CreateWindowExW(0, WC_BUTTONW, rec.existing ? L"Cancel" : L"Discard", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                             W - pad - Px(100), H - pad - Px(32), Px(100), Px(32), R.save,
                             reinterpret_cast<HMENU>(IDC_DISCARD), g_hinst, nullptr);
    SendMessageW(d, WM_SETFONT, reinterpret_cast<WPARAM>(R.saveFont), FALSE);
    HWND hint = CreateWindowExW(0, WC_STATICW, rec.existing ? L"The original stays as it is." : L"Saved and copied.",
                                WS_CHILD | WS_VISIBLE | SS_NOPREFIX | SS_ENDELLIPSIS, pad, H - pad - Px(26),
                                W - 3 * pad - Px(100), Px(22), R.save,
                                reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_HINT)), g_hinst, nullptr);
    SendMessageW(hint, WM_SETFONT, reinterpret_cast<WPARAM>(R.saveFont), FALSE);
    Theme_Window(R.save);
    Fluent_StyleWindow(R.save);
    ShowWindow(R.save, SW_SHOW);
    SetForegroundWindow(R.save);
    for (std::wstring& n : R.note) n.clear();
    StartEncoders();
    SetFocus(GetDlgItem(R.save, IDC_PRESET0 + R.def));
    SetTimer(R.save, 1, 300, nullptr);
    if (rec.existing) {
        R.cancelThumbs = false;
        R.thumbs = std::thread([file = rec.file, notify = R.save] {
            const ULONGLONG t0 = GetTickCount64();
            int n = 0;
            uint32_t last = 0;
            Mp4_Thumbs(file, R.cancelThumbs, [notify, &n, &last](TrimThumb&& t) {
                ++n;
                last = t.ms;
                auto p = std::make_unique<TrimThumb>(std::move(t));
                if (PostMessageW(notify, WM_THUMB, 0, reinterpret_cast<LPARAM>(p.get()))) p.release();
            });
            if (!R.cancelThumbs) Log(L"Timeline: %d pictures to %u ms in %llu ms", n, last, GetTickCount64() - t0);
        });
    }
}

// ---- recording bar and border ----------------------------------------------------------------

void CloseRecordingWindows() {
    if (R.pauseKey && R.bar) UnregisterHotKey(R.bar, kPauseHotkey);
    R.pauseKey = false;
    Overlay_End();
    if (R.bar) DestroyWindow(R.bar);
    for (HWND& b : R.borders) {
        if (b) DestroyWindow(b);
        b = nullptr;
    }
    R.bar = nullptr;
    R.barFont = R.barBody = nullptr;
}

// Video: the save window offers the recording as it is plus two smaller copies.
void VideoDone() {
    Recording& rec = *R.rec;
    if (rec.cancelled || (rec.error.empty() && rec.durationMs < 100)) {
        DeleteFileW(rec.file.c_str());
        Log(L"Video recording cancelled");
        R.rec.reset();
        return;
    }
    if (!rec.error.empty()) {
        DeleteFileW(rec.file.c_str());
        Log(L"Video recording failed: %s", rec.error.c_str());
        Tray_Notify(L"Video recording failed", rec.error);
        R.rec.reset();
        return;
    }
    Log(L"Video recording stopped: %u ms, %llu frames (%llu skipped), %s, sound: %s", rec.durationMs, rec.frames,
        rec.dropped, SizeText(FileSize(rec.file)).c_str(), rec.soundInfo.empty() ? L"off" : rec.soundInfo.c_str());
    OpenSaveWindow();
}

void RecordingDone(bool full) {
    if (R.rec->thread.joinable()) R.rec->thread.join();
    CloseRecordingWindows();
    if (R.rec->video) {
        VideoDone();
        return;
    }
    if (R.rec->cancelled || R.rec->durationMs < 100) {
        DeleteFileW(R.rec->file.c_str());
        Log(L"GIF recording cancelled");
        R.rec.reset();
        return;
    }
    Log(L"GIF recording stopped: %u ms, %llu KB of changes", R.rec->durationMs, R.rec->writer.Bytes() / 1024);
    if (full) {
        Log(L"GIF recording hit the size limit (%s)", SizeText(R.rec->maxBytes).c_str());
        Tray_Notify(L"GIF recording stopped",
                    (L"The screen changed too much (" + SizeText(R.rec->writer.Bytes()) +
                     L" of changes), so it stopped itself. For games or full-screen video, record a video instead.")
                        .c_str());
    }
    OpenSaveWindow();
}

void TogglePause() {
    if (!R.rec || !R.rec->started || R.rec->stop) return;
    const bool p = !R.rec->pauseReq;
    R.rec->pauseReq = p;
    Log(p ? L"Recording paused" : L"Recording resumed");
    if (R.bar) InvalidateRect(R.bar, nullptr, FALSE);
}

// The recording bar paints its own buttons (Windows 11 look); it never takes focus, so there are no child windows.
struct BarUi {
    int hot = -1, down = -1;  // index in the list below, -1 none
    bool keys = false;        // "Keys" switch
    bool track = false;
    bool confirm = false;     // Cancel was clicked: the bar asks before the recording is thrown away
} g_bar;
enum BarBtn { kBtnPause, kBtnKeys, kBtnStop, kBtnCancel, kBtnDiscard, kBtnKeep, kBtnCount };
constexpr int kBarW = 456, kBarH = 48, kBarCtlH = 32;

UINT BarDpi() { return static_cast<UINT>(std::lround(R.scale * 96)); }
RECT BarBtnRect(int i) {
    // The question's buttons: Keep covers where Stop and Cancel were, so a second click there is harmless.
    static const int x[kBtnCount] = {100, 188, 280, 368, 188, 280}, w[kBtnCount] = {80, 84, 80, 80, 84, 168};
    const int top = Px((kBarH - kBarCtlH) / 2.0);
    return {Px(x[i]), top, Px(x[i] + w[i]), top + Px(kBarCtlH)};
}
bool BarShown(int i) { return (i == kBtnDiscard || i == kBtnKeep) == g_bar.confirm; }
int BarHit(int x, int y) {
    const POINT p{x, y};
    for (int i = 0; i < kBtnCount; ++i) {
        const RECT r = BarBtnRect(i);
        if (BarShown(i) && PtInRect(&r, p)) return i;
    }
    return -1;
}

void PaintBarContent(HWND h, HDC dc) {
    RECT rc;
    GetClientRect(h, &rc);
    const Palette& p = Pal();
    const UINT dpi = BarDpi();
    FillRect(dc, &rc, Theme_Brush(p.highContrast ? p.base : p.card));
    if (!Fluent_IsWin11() || p.highContrast) {  // (Windows 11 draws its own border color around the rounded window)
        HBRUSH br = CreateSolidBrush(p.highContrast ? p.text : p.cardStroke);
        FrameRect(dc, &rc, br);
        DeleteObject(br);
    }
    SetBkMode(dc, TRANSPARENT);
    const int cy = (rc.bottom - rc.top) / 2, d = Px(10);
    // Grey dot and "…" until the first frame is taken (the video encoder needs a moment to start).
    // Paused: two bars instead of the dot, and "Paused" instead of the time (which stands still).
    const bool live = R.rec && R.rec->started;
    const bool paused = live && R.rec->paused;
    if (paused) {
        HBRUSH gb = CreateSolidBrush(p.text2);
        const RECT b1{Px(14), cy - d / 2, Px(14) + d * 2 / 5, cy + d / 2}, b2{Px(14) + d * 3 / 5, cy - d / 2, Px(14) + d, cy + d / 2};
        FillRect(dc, &b1, gb);
        FillRect(dc, &b2, gb);
        DeleteObject(gb);
    } else {
        Fluent_RoundRect(dc, {Px(14), cy - d / 2, Px(14) + d, cy + d / 2}, d / 2.0f, live ? kRed : p.textDis);
    }
    wchar_t s[32] = L"…";
    if (g_bar.confirm) {
        wcscpy_s(s, L"Throw it away?");
    } else if (paused) {
        wcscpy_s(s, L"Paused");
    } else if (live) {
        const unsigned secs = R.rec->activeMs / 1000;
        swprintf_s(s, L"%u:%02u", secs / 60, secs % 60);
    }
    HGDIOBJ oldF = SelectObject(dc, R.barFont);
    SetTextColor(dc, p.text);
    RECT tr{Px(32), 0, Px(g_bar.confirm ? 184 : 98), rc.bottom};
    DrawTextW(dc, s, -1, &tr, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX);
    SelectObject(dc, oldF);

    const bool pauseReq = R.rec && R.rec->pauseReq;
    for (int i = 0; i < kBtnCount; ++i) {
        if (!BarShown(i)) continue;
        const RECT r = BarBtnRect(i);
        const bool hot = g_bar.hot == i, down = g_bar.down == i && hot;
        if (i == kBtnKeys) {  // a switch with its label; the whole area reacts to the mouse
            if (hot) Fluent_RoundRect(dc, r, static_cast<float>(Px(4)), down ? p.subtlePressed : p.subtleHover);
            const SIZE ss = Fluent_SwitchSize(dpi);
            const RECT sr{r.left + Px(8), cy - ss.cy / 2, r.left + Px(8) + ss.cx, cy - ss.cy / 2 + ss.cy};
            Fluent_DrawSwitch(dc, sr, dpi, g_bar.keys, hot, true);
            SelectObject(dc, R.barBody);
            SetTextColor(dc, p.text);
            RECT lr{sr.right + Px(8), r.top, r.right, r.bottom};
            DrawTextW(dc, L"Keys", -1, &lr, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX);
            continue;
        }
        const wchar_t* text = i == kBtnPause     ? (pauseReq ? L"Resume" : L"Pause")
                              : i == kBtnStop    ? L"Stop"
                              : i == kBtnCancel  ? L"Cancel"
                              : i == kBtnDiscard ? L"Discard"
                                                 : L"Keep recording";
        const bool main = i == kBtnStop || i == kBtnKeep;
        Fluent_DrawButton(dc, r, dpi, text, main ? R.barFont : R.barBody, main, hot, down, true, false, DT_NOPREFIX);
    }
}

void PaintBar(HWND h, HDC dc) {  // double-buffered: no flicker on the 4 times a second the time changes
    RECT rc;
    GetClientRect(h, &rc);
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
    HGDIOBJ old = SelectObject(mem, bmp);
    PaintBarContent(h, mem);
    BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
}

void BarAction(int i) {
    if (i == kBtnStop) Recorder_Stop();
    else if (i == kBtnPause) TogglePause();
    else if (i == kBtnKeys) {
        g_bar.keys = !g_bar.keys;
        Overlay_SetOn(g_bar.keys);
    } else if ((i == kBtnCancel && R.rec && !R.rec->started) || (i == kBtnDiscard && R.rec)) {
        R.rec->cancelled = true;  // (Cancel before the first frame: nothing to lose, so no question)
        R.rec->stop = true;
    } else if (i == kBtnCancel || i == kBtnKeep) {
        g_bar.confirm = i == kBtnCancel;
        g_bar.hot = -1;
        if (R.bar) InvalidateRect(R.bar, nullptr, FALSE);
    }
}

LRESULT CALLBACK BarProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        PaintBar(h, dc);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_TIMER:
        if (wp == kTimerTick) {
            RECT tr{0, 0, Px(100), Px(kBarH)};
            InvalidateRect(h, &tr, FALSE);
        } else if (wp == kTimerTestStop) {
            KillTimer(h, kTimerTestStop);
            Recorder_Stop();
        }
        return 0;
    case WM_HOTKEY:
        if (wp == kPauseHotkey) TogglePause();
        return 0;
    case WM_MOUSEMOVE: {
        const int hit = BarHit(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        if (!g_bar.track) {
            TRACKMOUSEEVENT te{sizeof(te), TME_LEAVE, h, 0};
            g_bar.track = TrackMouseEvent(&te) != 0;
        }
        if (hit != g_bar.hot) {
            g_bar.hot = hit;
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        g_bar.track = false;
        if (g_bar.hot != -1) {
            g_bar.hot = -1;
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
        g_bar.down = BarHit(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        if (g_bar.down >= 0) SetCapture(h);
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_LBUTTONUP: {
        const int was = g_bar.down, hit = BarHit(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        g_bar.down = -1;
        if (GetCapture() == h) ReleaseCapture();
        InvalidateRect(h, nullptr, FALSE);
        if (was >= 0 && was == hit) BarAction(was);
        return 0;
    }
    case WM_REC_DONE:
        RecordingDone(wp != 0);
        return 0;
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;  // clicking Stop must not take focus from the app being recorded
    }
    return DefWindowProcW(h, msg, wp, lp);
}
// ---- area setup: adjust the area (and type an exact size) before the recording starts ----------------

constexpr wchar_t kEdgeClass[] = L"CaniveteGifEdge";
constexpr wchar_t kSetupClass[] = L"CaniveteGifSetup";
enum { IDC_SETW = 130, IDC_SETH = 131, IDC_SETREC = 132, IDC_SETCANCEL = 133, IDC_SETLOCK = 134 };
constexpr int kMinSide = 16;

struct Setup {
    HWND wnd = nullptr, edW = nullptr, edH = nullptr;
    HWND edges[4]{};  // top, bottom, left, right: drag to resize
    RECT rect{}, vr{};
    bool video = false, busy = false;
    bool lock = false;   // "Lock" box: keep the width : height shape
    double aspect = 0;   // that shape, taken when the box is ticked
    int dragMask = 0;  // 1 left, 2 right, 4 top, 8 bottom
    bool moving = false;
    POINT moveStart{};
    RECT moveRect{}, dragStart{};
    HWND prevFg = nullptr;
} SU;

int SetupEdgeThickness() { return std::max(6, Px(6)); }

// Snap to the edges of the monitor and of its work area (taskbar). move: the whole area slides to a
// line; otherwise only the edges being dragged (mask) are pulled to a line.
void SnapRect(RECT& r, bool move, int mask = 0) {
    const RECT work = WorkAreaAt(r);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(MonitorFromRect(&r, MONITOR_DEFAULTTONEAREST), &mi);
    const int xs[4] = {mi.rcMonitor.left, mi.rcMonitor.right, work.left, work.right};
    const int ys[4] = {mi.rcMonitor.top, mi.rcMonitor.bottom, work.top, work.bottom};
    const int thr = std::max(10, Px(14));
    auto pull = [&](int edge, const int* lines) {  // distance to the closest line, 0 if none close enough
        int best = 0, bd = thr + 1;
        for (int i = 0; i < 4; ++i) {
            const int d = lines[i] - edge;
            if (std::abs(d) < bd) { bd = std::abs(d); best = d; }
        }
        return bd <= thr ? best : 0;
    };
    if (move) {
        int dx = pull(r.left, xs), dr = pull(r.right, xs);
        if (dx == 0 || (dr != 0 && std::abs(dr) < std::abs(dx))) dx = dr;
        int dy = pull(r.top, ys), db = pull(r.bottom, ys);
        if (dy == 0 || (db != 0 && std::abs(db) < std::abs(dy))) dy = db;
        OffsetRect(&r, dx, dy);
        return;
    }
    if (mask & 1) r.left += pull(r.left, xs);
    if (mask & 2) r.right += pull(r.right, xs);
    if (mask & 4) r.top += pull(r.top, ys);
    if (mask & 8) r.bottom += pull(r.bottom, ys);
}

void SetupUpdateEdits() {
    if (!SU.wnd) return;
    SU.busy = true;
    SetWindowTextW(SU.edW, std::to_wstring(SU.rect.right - SU.rect.left).c_str());
    SetWindowTextW(SU.edH, std::to_wstring(SU.rect.bottom - SU.rect.top).c_str());
    SU.busy = false;
}

void SetupLayout() {
    const int t = SetupEdgeThickness();
    const RECT& r = SU.rect;
    const RECT sides[4] = {{r.left, r.top, r.right, r.top + t},  // inside the area, so it stays on screen at the edges
                           {r.left, r.bottom - t, r.right, r.bottom},
                           {r.left, r.top + t, r.left + t, r.bottom - t},
                           {r.right - t, r.top + t, r.right, r.bottom - t}};
    for (int i = 0; i < 4; ++i)
        SetWindowPos(SU.edges[i], HWND_TOPMOST, sides[i].left, sides[i].top, sides[i].right - sides[i].left,
                     sides[i].bottom - sides[i].top, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    RECT wr;
    GetWindowRect(SU.wnd, &wr);
    const int bw = wr.right - wr.left, bh = wr.bottom - wr.top;
    const RECT work = WorkAreaAt(r);
    int x = std::clamp(static_cast<int>(r.left), static_cast<int>(work.left), static_cast<int>(work.right) - bw);
    int y = r.bottom + t + Px(6);
    if (y + bh > work.bottom) y = r.top - t - Px(6) - bh;
    if (y < work.top) y = r.bottom - bh - Px(8);
    SetWindowPos(SU.wnd, HWND_TOPMOST, x, y, bw, bh, SWP_NOACTIVATE);
}

void SetupClose() {
    for (HWND& e : SU.edges) {
        if (e) DestroyWindow(e);
        e = nullptr;
    }
    if (SU.wnd) DestroyWindow(SU.wnd);
    SU.wnd = SU.edW = SU.edH = nullptr;
    SU.dragMask = 0;
    SU.moving = false;
}

int ReadEdit(HWND e) {
    wchar_t s[16];
    GetWindowTextW(e, s, 16);
    return _wtoi(s);
}

// The typed width and height become the area's size (kept on screen), the top left corner staying put.
void SetupApplyEdits(int changed = 0) {
    int w = ReadEdit(SU.edW), h = ReadEdit(SU.edH);
    const int vw = SU.vr.right - SU.vr.left, vh = SU.vr.bottom - SU.vr.top;
    RECT& r = SU.rect;
    if (SU.lock && SU.aspect > 0 && changed) {  // locked shape: the other side follows
        if (changed == IDC_SETW) h = static_cast<int>(std::lround(w / SU.aspect));
        else w = static_cast<int>(std::lround(h * SU.aspect));
        if (w > vw || h > vh) {  // too big for the screen: scale both down
            const double f = std::min(static_cast<double>(vw) / w, static_cast<double>(vh) / h);
            w = static_cast<int>(w * f);
            h = static_cast<int>(h * f);
        }
        SU.busy = true;
        if (changed == IDC_SETW) SetWindowTextW(SU.edH, std::to_wstring(h).c_str());
        else SetWindowTextW(SU.edW, std::to_wstring(w).c_str());
        SU.busy = false;
    }
    if (w >= kMinSide && w <= vw) {
        r.left = std::clamp(static_cast<int>(r.left), static_cast<int>(SU.vr.left), static_cast<int>(SU.vr.right) - w);
        r.right = r.left + w;
    }
    if (h >= kMinSide && h <= vh) {
        r.top = std::clamp(static_cast<int>(r.top), static_cast<int>(SU.vr.top), static_cast<int>(SU.vr.bottom) - h);
        r.bottom = r.top + h;
    }
    SetupLayout();
}

void SetupGo() {
    if (!SU.wnd) return;
    // The area as set up is used exactly as it is; no window is brought forward (what is behind it stays).
    const RECT r = SU.rect;
    const bool video = SU.video;
    SetupClose();
    Recorder_Start(r, video);
}

int EdgeMask(HWND h, POINT p) {
    const int idx = static_cast<int>(GetWindowLongPtrW(h, GWLP_USERDATA));
    RECT wr;
    GetWindowRect(h, &wr);
    const int c = SetupEdgeThickness() * 2;
    if (idx == 2) return 1;
    if (idx == 3) return 2;
    int m = idx == 0 ? 4 : 8;
    if (p.x < wr.left + c) m |= 1;
    else if (p.x >= wr.right - c) m |= 2;
    return m;
}

LRESULT CALLBACK EdgeProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_SETCURSOR: {
        POINT p;
        GetCursorPos(&p);
        const int m = EdgeMask(h, p);
        const wchar_t* c = (m == 5 || m == 10) ? IDC_SIZENWSE : (m == 6 || m == 9) ? IDC_SIZENESW : (m & 3) ? IDC_SIZEWE : IDC_SIZENS;
        SetCursor(LoadCursorW(nullptr, c));
        return TRUE;
    }
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_LBUTTONDOWN: {
        POINT p;
        GetCursorPos(&p);
        SU.dragMask = EdgeMask(h, p);
        SU.dragStart = SU.rect;
        SetCapture(h);
        return 0;
    }
    case WM_MOUSEMOVE:
        if (SU.dragMask && GetCapture() == h) {
            POINT p;
            GetCursorPos(&p);
            RECT& r = SU.rect;
            if (SU.dragMask & 1) r.left = std::clamp(static_cast<int>(p.x), static_cast<int>(SU.vr.left), static_cast<int>(r.right) - kMinSide);
            if (SU.dragMask & 2) r.right = std::clamp(static_cast<int>(p.x), static_cast<int>(r.left) + kMinSide, static_cast<int>(SU.vr.right));
            if (SU.dragMask & 4) r.top = std::clamp(static_cast<int>(p.y), static_cast<int>(SU.vr.top), static_cast<int>(r.bottom) - kMinSide);
            if (SU.dragMask & 8) r.bottom = std::clamp(static_cast<int>(p.y), static_cast<int>(r.top) + kMinSide, static_cast<int>(SU.vr.bottom));
            if (SU.lock || GetKeyState(VK_SHIFT) < 0) {  // Lock box or Shift: keep the shape
                const RECT o = SU.dragStart;
                const double ow = o.right - o.left, oh = o.bottom - o.top, aspect = SU.lock && SU.aspect > 0 ? SU.aspect : ow / oh;
                const int mk = SU.dragMask;
                const bool hor = (mk & 3) != 0, ver = (mk & 12) != 0;
                double w = r.right - r.left, h = r.bottom - r.top;
                if (hor && (!ver || std::abs(w - ow) / ow >= std::abs(h - oh) / oh)) h = w / aspect;
                else w = h * aspect;
                const bool anchorRight = (mk & 1) != 0, anchorBottom = (mk & 4) != 0;
                const double maxW = anchorRight ? o.right - SU.vr.left : SU.vr.right - o.left;
                const double maxH = anchorBottom ? o.bottom - SU.vr.top : SU.vr.bottom - o.top;
                const double f = std::min({1.0, maxW / w, maxH / h});
                w = std::max<double>(kMinSide, w * f);
                h = std::max<double>(kMinSide, h * f);
                const int iw = static_cast<int>(std::lround(w)), ih = static_cast<int>(std::lround(h));
                r.left = anchorRight ? o.right - iw : o.left;
                r.right = r.left + iw;
                r.top = anchorBottom ? o.bottom - ih : o.top;
                r.bottom = r.top + ih;
            } else {
                SnapRect(r, false, SU.dragMask);
            }
            SetupLayout();
            SetupUpdateEdits();
        }
        return 0;
    case WM_LBUTTONUP:
        SU.dragMask = 0;
        if (GetCapture() == h) ReleaseCapture();
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

// Tab / Shift+Tab move between the setup controls (there is no dialog loop to do it). ref 1 = a button:
// it only gets the Tab handling, its Enter and Esc stay as they are.
LRESULT CALLBACK SetupEditProc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR ref) {
    if (wp == VK_TAB || (msg == WM_CHAR && wp == L'\t')) {
        if (msg == WM_KEYDOWN) {
            if (HWND next = GetNextDlgTabItem(SU.wnd, h, GetKeyState(VK_SHIFT) < 0)) {
                SetFocus(next);
                wchar_t cls[16];
                GetClassNameW(next, cls, 16);
                if (!_wcsicmp(cls, L"Edit")) SendMessageW(next, EM_SETSEL, 0, -1);
            }
        }
        if (msg == WM_KEYDOWN || msg == WM_CHAR) return 0;
    }
    if (ref == 0 && (msg == WM_KEYDOWN || msg == WM_CHAR) && (wp == VK_RETURN || wp == VK_ESCAPE)) {
        if (msg == WM_KEYDOWN) {
            if (wp == VK_RETURN) SetupGo();
            else SetupClose();
        }
        return 0;
    }
    return DefSubclassProc(h, msg, wp, lp);
}

LRESULT CALLBACK SetupProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_ERASEBKGND: {
        RECT rc;
        GetClientRect(h, &rc);
        FillRect(reinterpret_cast<HDC>(wp), &rc, Theme_Brush(Pal().window));
        return 1;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, Pal().text2);
        HGDIOBJ old = SelectObject(dc, Fluent_Font(kTypeBody, BarDpi()));
        HBRUSH dot = CreateSolidBrush(Pal().text2);  // grip: 2 x 3 dots, then "Move"
        for (int cx = 0; cx < 2; ++cx)
            for (int cy = 0; cy < 3; ++cy) {
                const int d = std::max(2, Px(3)), x = Px(10) + cx * Px(6), y = Px(15) + cy * Px(9);
                const RECT dr{x, y, x + d, y + d};
                FillRect(dc, &dr, dot);
            }
        DeleteObject(dot);
        RECT tr{Px(28), 0, Px(68), Px(52)};
        DrawTextW(dc, L"Move", -1, &tr, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX);
        SelectObject(dc, old);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {  // the bar itself drags the area
            POINT p;
            GetCursorPos(&p);
            ScreenToClient(h, &p);
            if (!ChildWindowFromPoint(h, p) || ChildWindowFromPoint(h, p) == h) {
                SetCursor(LoadCursorW(nullptr, IDC_SIZEALL));
                return TRUE;
            }
        }
        break;
    case WM_LBUTTONDOWN:
        GetCursorPos(&SU.moveStart);
        SU.moveRect = SU.rect;
        SU.moving = true;
        SetCapture(h);
        return 0;
    case WM_MOUSEMOVE:
        if (SU.moving && GetCapture() == h) {
            POINT p;
            GetCursorPos(&p);
            const int w = SU.moveRect.right - SU.moveRect.left, hh = SU.moveRect.bottom - SU.moveRect.top;
            const int x = std::clamp(static_cast<int>(SU.moveRect.left) + static_cast<int>(p.x - SU.moveStart.x),
                                     static_cast<int>(SU.vr.left), static_cast<int>(SU.vr.right) - w);
            const int y = std::clamp(static_cast<int>(SU.moveRect.top) + static_cast<int>(p.y - SU.moveStart.y),
                                     static_cast<int>(SU.vr.top), static_cast<int>(SU.vr.bottom) - hh);
            SU.rect = {x, y, x + w, y + hh};
            SnapRect(SU.rect, true);
            SetupLayout();
        }
        return 0;
    case WM_LBUTTONUP:
        SU.moving = false;
        if (GetCapture() == h) ReleaseCapture();
        return 0;
    case WM_COMMAND: {
        const int id = LOWORD(wp);
        if (id == IDC_SETREC) SetupGo();
        else if (id == IDC_SETCANCEL) SetupClose();
        else if (id == IDC_SETLOCK && HIWORD(wp) == BN_CLICKED) {  // keep the shape the area has now
            SU.lock = SendMessageW(reinterpret_cast<HWND>(lp), BM_GETCHECK, 0, 0) == BST_CHECKED;
            SU.aspect = static_cast<double>(SU.rect.right - SU.rect.left) / std::max<LONG>(1, SU.rect.bottom - SU.rect.top);
        } else if ((id == IDC_SETW || id == IDC_SETH) && HIWORD(wp) == EN_CHANGE && !SU.busy) SetupApplyEdits(id);
        else if ((id == IDC_SETW || id == IDC_SETH) && HIWORD(wp) == EN_KILLFOCUS) SetupUpdateEdits();
        return 0;
    }
    case WM_CLOSE:
        SetupClose();
        return 0;
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
        SetBkMode(reinterpret_cast<HDC>(wp), TRANSPARENT);
        SetTextColor(reinterpret_cast<HDC>(wp), Pal().text);
        return reinterpret_cast<LRESULT>(Theme_Brush(Pal().window));
    }
    return DefWindowProcW(h, msg, wp, lp);
}

void RegisterClasses() {
    static bool done = false;
    if (done) return;
    done = true;
    WNDCLASSEXW wc{sizeof(wc)};
    wc.hInstance = g_hinst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = BarProc;
    wc.lpszClassName = kBarClass;
    RegisterClassExW(&wc);
    wc.style = 0;
    wc.lpfnWndProc = SetupProc;
    wc.lpszClassName = kSetupClass;
    RegisterClassExW(&wc);
    wc.lpfnWndProc = EdgeProc;
    wc.lpszClassName = kEdgeClass;
    wc.hbrBackground = CreateSolidBrush(kRed);
    RegisterClassExW(&wc);
    wc.hbrBackground = nullptr;
    wc.style = 0;
    wc.lpfnWndProc = DefWindowProcW;
    wc.lpszClassName = kBorderClass;
    wc.hbrBackground = CreateSolidBrush(kRed);
    RegisterClassExW(&wc);
    wc.lpfnWndProc = SaveProc;
    wc.lpszClassName = kSaveClass;
    wc.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
    LoadIconMetric(g_hinst, MAKEINTRESOURCEW(IDI_APP), LIM_LARGE, &wc.hIcon);
    LoadIconMetric(g_hinst, MAKEINTRESOURCEW(IDI_APP), LIM_SMALL, &wc.hIconSm);
    RegisterClassExW(&wc);
}

void ShowRecordingWindows(const RECT& r) {
    const UINT dpi = DpiAt(r);
    R.scale = dpi / 96.0;
    const DWORD ex = WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
    // Border just outside the area.
    const int t = std::max(2, Px(2));
    const RECT sides[4] = {{r.left, r.top, r.right, r.top + t},  // inside the area (excluded from the recording)
                           {r.left, r.bottom - t, r.right, r.bottom},
                           {r.left, r.top + t, r.left + t, r.bottom - t},
                           {r.right - t, r.top + t, r.right, r.bottom - t}};
    for (int i = 0; i < 4; ++i) {
        const RECT& s = sides[i];
        R.borders[i] = CreateWindowExW(ex | WS_EX_LAYERED | WS_EX_TRANSPARENT, kBorderClass, L"", WS_POPUP, s.left, s.top,
                                       s.right - s.left, s.bottom - s.top, nullptr, nullptr, g_hinst, nullptr);
        SetLayeredWindowAttributes(R.borders[i], 0, 230, LWA_ALPHA);
        SetWindowDisplayAffinity(R.borders[i], kExcludeFromCapture);
        ShowWindow(R.borders[i], SW_SHOWNOACTIVATE);
    }
    // Bar: below the area, else above it, else inside its bottom edge.
    const int bw = Px(kBarW), bh = Px(kBarH);
    const RECT work = WorkAreaAt(r);
    int x = std::clamp(static_cast<int>(r.left), static_cast<int>(work.left), static_cast<int>(work.right) - bw);
    int y = r.bottom + t + Px(6);
    if (y + bh > work.bottom) y = r.top - t - Px(6) - bh;
    if (y < work.top) y = r.bottom - bh - Px(8);
    R.bar = CreateWindowExW(ex, kBarClass, R.rec && R.rec->video ? L"Canivete video recording" : L"Canivete GIF recording",
                            WS_POPUP, x, y, bw, bh, nullptr, nullptr,
                            g_hinst, nullptr);
    // (Screenshot tool only: in test mode CANIVETE_BAR_VISIBLE=1 lets PrintWindow see the bar.)
    if (!(TestMode() && GetEnvironmentVariableW(L"CANIVETE_BAR_VISIBLE", nullptr, 0) > 0))
        SetWindowDisplayAffinity(R.bar, kExcludeFromCapture);
    R.barFont = Fluent_Font(kTypeBodyStrong, dpi);  // shared fonts, never deleted
    R.barBody = Fluent_Font(kTypeBody, dpi);
    g_bar = BarUi{};
    const bool video = R.rec && R.rec->video;
    // Show keys and clicks: as set for this kind of recording; the check box turns it on or off.
    const bool keys = video ? g_settings.videoShowKeys : g_settings.gifShowKeys;
    Overlay_Begin(r, video ? g_settings.videoAllKeys : g_settings.gifAllKeys, dpi);
    Hotkey hk;
    for (const std::wstring* k : {&g_settings.hkGif, &g_settings.hkVideo, &g_settings.hkGifPause, &g_settings.hkVideoPause})
        if (ParseHotkey(*k, hk)) Overlay_Ignore(hk);
    Overlay_SetOn(keys);
    g_bar.keys = keys;
    // The pause hotkey is only taken while recording (tests never take hotkeys).
    if (!TestMode() && ParseHotkey(video ? g_settings.hkVideoPause : g_settings.hkGifPause, hk) && hk.vk) {
        R.pauseKey = RegisterHotKey(R.bar, kPauseHotkey, hk.mods, hk.vk) != 0;
        if (!R.pauseKey) Log(L"Pause hotkey %s is taken by another app", HotkeyText(hk).c_str());
    }
    Theme_Window(R.bar);
    Fluent_StylePopup(R.bar);  // rounded corners and the border color (never part of the recording: excluded above)
    ShowWindow(R.bar, SW_SHOWNOACTIVATE);
    SetTimer(R.bar, kTimerTick, 250, nullptr);
}

std::unique_ptr<Recording> NewRecording(const RECT& r, bool video) {
    auto rec = std::make_unique<Recording>();
    rec->rect = r;
    rec->video = video;
    rec->file = TempFolder() + (video ? L"\\vid-" : L"\\gif-") + std::to_wstring(GetTickCount64()) + (video ? L".mp4" : L".cgf");
    rec->stem = rec->file.substr(0, rec->file.size() - 4);
    wchar_t fake[8];
    rec->fake = TestMode() && GetEnvironmentVariableW(L"CANIVETE_GIF_FAKE", fake, 8) > 0;
    ProcessOf(GetForegroundWindow(), rec->meta.processName, rec->meta.windowTitle);
    rec->meta.screenRect = r;
    rec->meta.img.w = r.right - r.left;
    rec->meta.img.h = r.bottom - r.top;
    if (!video && !rec->writer.Open(rec->file, r.right - r.left, r.bottom - r.top)) return nullptr;
    if (!video) {  // the recording may use the disk down to kKeepFree, up to kMaxBytes
        ULARGE_INTEGER avail{};
        if (GetDiskFreeSpaceExW(TempFolder().c_str(), &avail, nullptr, nullptr))
            rec->maxBytes = std::clamp(avail.QuadPart > kKeepFree ? avail.QuadPart - kKeepFree : 0, 256ull << 20, kMaxBytes);
        wchar_t mb[16];
        if (TestMode() && GetEnvironmentVariableW(L"CANIVETE_GIF_MAX_MB", mb, 16) > 0)
            rec->maxBytes = static_cast<uint64_t>(_wtoi(mb)) << 20;
    }
    ReadTestHooks(*rec);
    return rec;
}

}  // namespace

void Recorder_Start(const RECT& area, bool video) {
    RECT r = area;
    if (video) {  // video encoders need an even width and height
        r.right -= (r.right - r.left) & 1;
        r.bottom -= (r.bottom - r.top) & 1;
    }
    if (R.rec || r.right - r.left < 2 || r.bottom - r.top < 2) return;
    if (video && (r.right - r.left < 16 || r.bottom - r.top < 16)) {
        Tray_Notify(L"Video not recorded", L"The area is too small for a video (16 x 16 pixels at least).");
        return;
    }
    RegisterClasses();
    if (!R.save) DeleteLeftovers();
    R.rec = NewRecording(r, video);
    if (!R.rec) {
        Tray_Notify(L"GIF recording failed", L"Couldn't create the recording file in the temp folder.");
        return;
    }
    Log(L"%s recording started: %dx%d at %d,%d", video ? L"Video" : L"GIF", r.right - r.left, r.bottom - r.top, r.left,
        r.top);
    ShowRecordingWindows(r);
    R.rec->thread = std::thread(CaptureLoop, R.rec.get(), R.bar, 150);
}

// The area was picked: show it with drag handles and a width x height box, and wait for Record.
void Recorder_Prepare(const RECT& area, bool video) {
    if (R.rec || SU.wnd) return;
    if (TestMode() && GetEnvironmentVariableW(L"CANIVETE_REC_SETUP", nullptr, 0) == 0) {  // tests record at once
        Recorder_Start(area, video);
        return;
    }
    RegisterClasses();
    SU.rect = area;
    SU.vr = VirtualScreenRect();
    SU.video = video;
    SU.moving = false;
    SU.dragMask = 0;
    SU.lock = false;
    SU.aspect = 0;
    HWND fg = GetForegroundWindow();
    DWORD pid = 0;
    if (fg) GetWindowThreadProcessId(fg, &pid);
    SU.prevFg = (fg && pid != GetCurrentProcessId()) ? fg : nullptr;
    const UINT dpi = DpiAt(area);
    R.scale = dpi / 96.0;
    const DWORD ex = WS_EX_TOPMOST | WS_EX_TOOLWINDOW;
    for (int i = 0; i < 4; ++i) {
        SU.edges[i] = CreateWindowExW(ex | WS_EX_NOACTIVATE | WS_EX_LAYERED, kEdgeClass, L"", WS_POPUP, 0, 0, 1, 1, nullptr,
                                      nullptr, g_hinst, nullptr);
        SetWindowLongPtrW(SU.edges[i], GWLP_USERDATA, i);
        SetLayeredWindowAttributes(SU.edges[i], 0, 220, LWA_ALPHA);
    }
    const int bw = Px(534), bh = Px(52);
    SU.wnd = CreateWindowExW(ex, kSetupClass, video ? L"Canivete video setup" : L"Canivete GIF setup", WS_POPUP, 0, 0, bw, bh,
                             nullptr, nullptr, g_hinst, nullptr);
    HFONT font = Fluent_Font(kTypeBody, dpi);
    auto add = [&](const wchar_t* cls, const wchar_t* text, DWORD style, int x, int w, int id) {
        HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, Px(x), Px(11), Px(w), Px(30), SU.wnd,
                                 reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), g_hinst, nullptr);
        SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(font), FALSE);
        return c;
    };
    SU.edW = add(WC_EDITW, L"", WS_TABSTOP | ES_NUMBER | ES_CENTER | ES_AUTOHSCROLL, 70, 60, IDC_SETW);
    add(WC_STATICW, L"×", SS_CENTER | SS_CENTERIMAGE, 132, 18, 0);
    SU.edH = add(WC_EDITW, L"", WS_TABSTOP | ES_NUMBER | ES_CENTER | ES_AUTOHSCROLL, 152, 60, IDC_SETH);
    add(WC_STATICW, L"px", SS_LEFT | SS_CENTERIMAGE, 218, 24, 0);
    add(WC_BUTTONW, L"Lock", WS_TABSTOP | BS_AUTOCHECKBOX, 246, 60, IDC_SETLOCK);
    add(WC_BUTTONW, L"Record", WS_TABSTOP | BS_PUSHBUTTON, 314, 100, IDC_SETREC);
    add(WC_BUTTONW, L"Cancel", WS_TABSTOP | BS_PUSHBUTTON, 422, 100, IDC_SETCANCEL);
    for (HWND e : {SU.edW, SU.edH}) {
        SendMessageW(e, EM_LIMITTEXT, 5, 0);
        SetWindowSubclass(e, SetupEditProc, 1, 0);
    }
    for (int id : {IDC_SETLOCK, IDC_SETREC, IDC_SETCANCEL})
        SetWindowSubclass(GetDlgItem(SU.wnd, id), SetupEditProc, 1, 1);
    SetupUpdateEdits();
    Theme_Window(SU.wnd);
    Fluent_StylePopup(SU.wnd);
    ShowWindow(SU.wnd, SW_SHOW);
    SetupLayout();
    SetForegroundWindow(SU.wnd);
    SetFocus(SU.edW);
    SendMessageW(SU.edW, EM_SETSEL, 0, -1);
    Log(L"%s setup: %dx%d at %d,%d", video ? L"Video" : L"GIF", area.right - area.left, area.bottom - area.top, area.left,
        area.top);
}

bool Recorder_Active() { return R.rec != nullptr || SU.wnd != nullptr; }

void Recorder_Stop() {
    if (SU.wnd) {  // the hotkey again, while the area is being adjusted: cancel
        SetupClose();
        return;
    }
    if (R.save) {
        SetForegroundWindow(R.save);
        return;
    }
    if (R.rec) R.rec->stop = true;  // the thread finishes the file and tells the bar
}

HWND Recorder_Window() { return R.save; }

void Recorder_Shutdown() {
    SetupClose();
    if (R.save) DestroyWindow(R.save);  // joins the encoders, deletes temp files
    if (R.rec) {
        R.rec->cancelled = true;
        R.rec->stop = true;
        if (R.rec->thread.joinable()) R.rec->thread.join();
        if (!R.rec->existing) DeleteFileW(R.rec->file.c_str());
        R.rec.reset();
    }
    CloseRecordingWindows();
}

void Recorder_Convert(const std::wstring& path) {
    if (Recorder_Active()) {
        if (R.save) SetForegroundWindow(R.save);
        else Tray_Notify(L"Can't convert now", L"Finish the recording first.");
        return;
    }
    const std::wstring name = path.substr(path.find_last_of(L'\\') + 1);
    VideoInfo info;
    std::wstring err;
    if (!Mp4_Probe(path, info, err) || info.durationMs < 100 || info.w < 16 || info.h < 16) {
        Log(L"Convert: %s can't be used (%s)", path.c_str(), err.empty() ? L"too short or too small" : err.c_str());
        Tray_Notify(L"Can't convert this video", name + L" could not be read, or is too short.");
        return;
    }
    RegisterClasses();
    DeleteLeftovers();
    auto rec = std::make_unique<Recording>();
    rec->existing = rec->video = true;
    rec->file = path;
    rec->stem = TempFolder() + L"\\vid-" + std::to_wstring(GetTickCount64());
    rec->rect = {0, 0, info.w, info.h};
    rec->fps = info.fps;
    rec->durationMs = info.durationMs;
    if (info.sound) rec->soundInfo = L"from the original";
    POINT pt{};
    GetCursorPos(&pt);  // the window opens on this monitor
    rec->meta.screenRect = {pt.x, pt.y, pt.x + 1, pt.y + 1};
    R.rec = std::move(rec);
    Log(L"Convert: %s, %dx%d, %d fps, %u ms, %s, sound: %s", path.c_str(), info.w, info.h, info.fps, info.durationMs,
        SizeText(FileSize(path)).c_str(), info.sound ? L"yes" : L"no");
    OpenSaveWindow();
}

void Recorder_ConvertPick() {
    static bool open = false;
    if (open) return;
    if (Recorder_Active()) {
        Recorder_Convert(L"");  // brings the open window forward, or says to finish the recording first
        return;
    }
    using Microsoft::WRL::ComPtr;
    ComPtr<IFileOpenDialog> d;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d)))) return;
    DWORD o = 0;
    d->GetOptions(&o);
    d->SetOptions(o | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST);
    d->SetTitle(L"Video to convert");
    const COMDLG_FILTERSPEC f[] = {{L"Videos", L"*.mp4;*.mov;*.m4v;*.wmv;*.avi;*.mkv"}, {L"All files", L"*.*"}};
    d->SetFileTypes(2, f);
    ComPtr<IShellItem> start, item;
    if (SUCCEEDED(SHCreateItemFromParsingName(VideosDir().c_str(), nullptr, IID_PPV_ARGS(&start)))) d->SetFolder(start.Get());
    open = true;
    const bool ok = SUCCEEDED(d->Show(nullptr)) && SUCCEEDED(d->GetResult(&item));
    open = false;
    PWSTR p = nullptr;
    if (!ok || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &p))) return;
    const std::wstring path = p;
    CoTaskMemFree(p);
    Recorder_Convert(path);
}

void Recorder_Test(const RECT& r, int ms, bool video) {
    Recorder_Start(r, video);
    if (R.bar) SetTimer(R.bar, kTimerTestStop, ms, nullptr);
}

int Recorder_BenchVideo(const RECT& area, int ms, const std::wstring& outPath) {
    RECT r = area;
    r.right -= (r.right - r.left) & 1;
    r.bottom -= (r.bottom - r.top) & 1;
    auto rec = NewRecording(r, true);
    const double t0 = NowMs();
    rec->thread = std::thread(CaptureLoop, rec.get(), nullptr, 0);
    Sleep(ms);
    rec->stop = true;
    rec->thread.join();
    const double total = NowMs() - t0;
    bool ok = rec->error.empty() && MoveFileExW(rec->file.c_str(), outPath.c_str(), MOVEFILE_COPY_ALLOWED | MOVEFILE_REPLACE_EXISTING);
    uint64_t size = 0;
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (ok && GetFileAttributesExW(outPath.c_str(), GetFileExInfoStandard, &fa))
        size = (static_cast<uint64_t>(fa.nFileSizeHigh) << 32) | fa.nFileSizeLow;
    FILETIME c, e, k, u;
    GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u);
    const double cpuMs = ((static_cast<uint64_t>(k.dwHighDateTime) << 32 | k.dwLowDateTime) +
                          (static_cast<uint64_t>(u.dwHighDateTime) << 32 | u.dwLowDateTime)) / 10000.0;
    Log(L"Video bench: %dx%d, %u ms recorded (%.0f ms with setup), %llu frames, %llu skipped, CPU %.0f ms (%.0f%% of one core), %s%s%s",
        r.right - r.left, r.bottom - r.top, rec->durationMs, total, rec->frames, rec->dropped, cpuMs, 100 * cpuMs / total,
        ok ? SizeText(size).c_str() : L"FAILED", rec->error.empty() ? L"" : L": ", rec->error.c_str());
    Log(L"Video bench sound: %s", rec->soundInfo.empty() ? L"off" : rec->soundInfo.c_str());
    DeleteFileW(rec->file.c_str());
    return ok ? 0 : 3;
}

int Recorder_BenchFit(const std::wstring& in, const std::wstring& out, int fromMs, int toMs) {
    std::atomic<bool> cancel{false};
    std::wstring err;
    uint64_t size = 0;
    const double t0 = NowMs();
    const bool ok = Mp4_Fit(in, out, kDiscordBytes, cancel, err, size, fromMs * 10000LL, toMs ? toMs * 10000LL : LLONG_MAX);
    Log(L"Video fit: %s in %.0f ms%s%s", SizeText(size).c_str(), NowMs() - t0, ok ? L"" : L", FAILED: ", err.c_str());
    return ok ? 0 : 3;
}

int Recorder_BenchShrink(const std::wstring& in, const std::wstring& out, const VideoPreset& p, int fromMs, int toMs) {
    std::atomic<bool> cancel{false};
    std::wstring err;
    const double t0 = NowMs();
    const bool ok = Mp4_Shrink(in, p, out, cancel, err, fromMs * 10000LL, toMs ? toMs * 10000LL : LLONG_MAX);
    const double ms = NowMs() - t0;
    Log(L"Video shrink: %d%% size, quality %d, sound %d kbps: %s in %.0f ms%s%s", p.percent, p.quality, p.audioKbps,
        ok ? SizeText(FileSize(out)).c_str() : L"FAILED", ms, ok ? L"" : L": ", err.c_str());
    return ok ? 0 : 3;
}

int Recorder_Bench(const RECT& r, int ms, const std::wstring& outDir) {
    auto rec = NewRecording(r, false);
    if (!rec) return 2;
    rec->thread = std::thread(CaptureLoop, rec.get(), nullptr, 0);
    Sleep(ms);
    rec->stop = true;
    rec->thread.join();
    std::wstring report = L"recording " + std::to_wstring(rec->durationMs) + L" ms, " + SizeText(rec->writer.Bytes()) +
                          L" of changes\r\n";
    std::atomic<bool> cancel{false};
    Encoded enc[kGifPresetCount];
    std::thread th[kGifPresetCount];
    for (int i = 0; i < kGifPresetCount; ++i) {
        enc[i].path = outDir + L"\\" + kGifPresets[i].key + L".gif";
        th[i] = std::thread([&, i] {
            const ULONGLONG t0 = GetTickCount64();
            std::wstring err;
            enc[i].ok = Gif_Encode(rec->file, kGifPresets[i], enc[i].path, cancel, err);
            enc[i].ms = GetTickCount64() - t0;
            WIN32_FILE_ATTRIBUTE_DATA fa;
            if (GetFileAttributesExW(enc[i].path.c_str(), GetFileExInfoStandard, &fa))
                enc[i].size = (static_cast<uint64_t>(fa.nFileSizeHigh) << 32) | fa.nFileSizeLow;
        });
    }
    for (std::thread& t : th) t.join();
    for (int i = 0; i < kGifPresetCount; ++i)
        report += std::wstring(kGifPresets[i].key) + L": " + (enc[i].ok ? SizeText(enc[i].size) : L"FAILED") + L" in " +
                  std::to_wstring(enc[i].ms) + L" ms\r\n";
    // The recording is kept next to the GIFs, to encode again with --gif-encode.
    MoveFileExW(rec->file.c_str(), (outDir + L"\\recording.cgf").c_str(), MOVEFILE_COPY_ALLOWED | MOVEFILE_REPLACE_EXISTING);
    DeleteFileW(rec->file.c_str());
    Log(L"GIF bench: %s", report.c_str());
    FILE* f = nullptr;
    if (!_wfopen_s(&f, (outDir + L"\\bench.txt").c_str(), L"wb, ccs=UTF-8") && f) {
        fputws(report.c_str(), f);
        fclose(f);
    }
    return 0;
}
