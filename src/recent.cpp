// The little window the tray icon's left click opens: the latest screenshots, GIFs and videos, newest
// first, as a grid of big thumbnails. Click one to open it, drag it out to drop the file somewhere, or
// press the copy button that shows on the tile under the mouse to put it back on the clipboard. Videos
// also get a convert button (another size, or one for Discord). The buttons at the bottom open the folders.
#include "app.h"
#include "fluent.h"
#include "theme.h"

#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shellscalingapi.h>
#include <shlwapi.h>
#include <windowsx.h>
#include <wrl/client.h>

#include <algorithm>
#include <set>
#include <thread>

namespace {

constexpr wchar_t kClass[] = L"CaniveteRecent";
constexpr UINT WM_R_THUMBS = WM_APP + 1;
constexpr UINT_PTR kTimerCopied = 1;
constexpr size_t kMaxItems = 36;  // kept in the grid
constexpr int kCols = 3;
constexpr int kVisibleRows = 3;
// R.hot / R.down: 0..items-1 a tile, kHotCopy+n its copy button, 4000+n a video's convert button,
// 1000+n a folder button, 2000 the scroll bar.
constexpr int kHotFolder = 1000, kHotScroll = 2000, kHotCopy = 3000, kHotConvert = 4000;

struct Entry {
    std::wstring path, name, kind;
    FILETIME when{};
    HBITMAP thumb = nullptr;
};

struct State {
    HWND hwnd = nullptr;
    UINT dpi = 96;
    std::vector<Entry> items;
    int hot = -1;
    int gen = 0;
    ULONGLONG hiddenAt = 0;
    int down = -1;  // what the left button went down on
    POINT downAt{};
    bool dragging = false, dragged = false;
    int scroll = 0;       // pixels the grid is scrolled
    bool sbDrag = false;  // dragging the scroll bar
    int sbGrab = 0;
    int copied = -1;  // tile whose copy button shows a check mark for a moment
} R;

int Px(int v) { return MulDiv(v, static_cast<int>(R.dpi), 96); }

int WinW() { return Px(560); }
int Pad() { return Px(12); }
int Gap() { return Px(8); }
int Inset() { return Px(6); }  // thumbnail inside its tile (the hover fill shows around it)
int TileW() { return (WinW() - 2 * Pad() - (kCols - 1) * Gap()) / kCols; }
int ThumbW() { return TileW() - 2 * Inset(); }
int ThumbH() { return ThumbW() * 2 / 3; }
int TileH() { return Inset() + ThumbH() + Px(42); }
int RowH() { return TileH() + Gap(); }
int HeadH() { return Px(40); }
int FootH() { return Px(48); }
int Rows() { return (static_cast<int>(R.items.size()) + kCols - 1) / kCols; }
int VisRows() { return std::max(1, std::min(kVisibleRows, Rows())); }
int ListH() { return VisRows() * RowH(); }
int ContentH() { return Rows() * RowH(); }
int MaxScroll() { return std::max(0, ContentH() - ListH()); }
void SetScroll(int v) {
    v = std::clamp(v, 0, MaxScroll());
    if (v != R.scroll) {
        R.scroll = v;
        InvalidateRect(R.hwnd, nullptr, FALSE);
    }
}
// The scroll bar's track (in the right margin of the grid) and its thumb.
RECT SbTrack() {
    RECT c;
    GetClientRect(R.hwnd, &c);
    return RECT{c.right - Px(9), HeadH(), c.right - Px(3), HeadH() + ListH() - Gap()};
}
RECT SbThumb() {
    const RECT t = SbTrack();
    const int th = t.bottom - t.top;
    const int len = std::max(Px(28), th * ListH() / std::max(1, ContentH()));
    const int ms = MaxScroll();
    const int y = t.top + (ms ? (th - len) * R.scroll / ms : 0);
    return RECT{t.left, y, t.right, y + len};
}

bool IsKind(const std::wstring& ext, std::wstring& kind) {
    if (ext == L".gif") kind = L"GIF";
    else if (ext == L".webp") kind = L"WebP";
    else if (ext == L".mp4") kind = L"Video";
    else if (ext == L".png" || ext == L".jpg" || ext == L".jpeg") kind = L"Screenshot";
    else return false;
    return true;
}

void Scan(const std::wstring& dir, int depth, std::vector<Entry>& out) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        const std::wstring n = fd.cFileName;
        if (n == L"." || n == L"..") continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (depth > 0) Scan(dir + L"\\" + n, depth - 1, out);
            continue;
        }
        std::wstring ext = PathFindExtensionW(n.c_str()), kind;
        std::transform(ext.begin(), ext.end(), ext.begin(), ::towlower);
        if (!IsKind(ext, kind)) continue;
        Entry e;
        e.path = dir + L"\\" + n;
        e.name = n.substr(0, n.size() - ext.size());
        e.kind = kind;
        e.when = fd.ftLastWriteTime;
        out.push_back(std::move(e));
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

std::wstring Ago(const FILETIME& ft) {
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    auto u = [](const FILETIME& f) { return (static_cast<ULONGLONG>(f.dwHighDateTime) << 32) | f.dwLowDateTime; };
    const ULONGLONG s = u(now) > u(ft) ? (u(now) - u(ft)) / 10000000ULL : 0;
    wchar_t b[48];
    if (s < 60) return L"just now";
    if (s < 3600) swprintf_s(b, L"%llu min ago", s / 60);
    else if (s < 86400) swprintf_s(b, L"%llu h ago", s / 3600);
    else swprintf_s(b, L"%llu d ago", s / 86400);
    return b;
}

void Reload() {
    for (Entry& e : R.items)
        if (e.thumb) DeleteObject(e.thumb);
    R.items.clear();
    std::vector<Entry> all;
    std::set<std::wstring> seen;
    for (const std::wstring& d : {ScreenshotsDir(), GifsDir(), VideosDir()}) {
        std::wstring k = d;
        std::transform(k.begin(), k.end(), k.begin(), ::towlower);
        if (d.empty() || !seen.insert(k).second) continue;
        Scan(d, 1, all);
    }
    std::sort(all.begin(), all.end(),
              [](const Entry& a, const Entry& b) { return CompareFileTime(&a.when, &b.when) > 0; });
    if (all.size() > kMaxItems) all.resize(kMaxItems);
    R.items = std::move(all);
}

// Thumbnails the size of the tiles, made by the shell on a thread (Place() has set the DPI).
void LoadThumbs() {
    const int gen = ++R.gen;
    std::vector<std::wstring> paths;
    for (const Entry& e : R.items) paths.push_back(e.path);
    const HWND hw = R.hwnd;
    const SIZE box{ThumbW(), ThumbH()};
    const int icon = Px(48);
    std::thread([paths, gen, hw, box, icon]() {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        auto* res = new std::vector<HBITMAP>;
        for (const std::wstring& p : paths) {
            HBITMAP bmp = nullptr;
            Microsoft::WRL::ComPtr<IShellItemImageFactory> f;
            if (SUCCEEDED(SHCreateItemFromParsingName(p.c_str(), nullptr, IID_PPV_ARGS(&f))))
                f->GetImage(box, SIIGBF_THUMBNAILONLY, &bmp);  // fits the box, keeps the shape
            if (!bmp && f) f->GetImage(SIZE{icon, icon}, SIIGBF_ICONONLY, &bmp);
            res->push_back(bmp);
        }
        CoUninitialize();
        if (!PostMessageW(hw, WM_R_THUMBS, static_cast<WPARAM>(gen), reinterpret_cast<LPARAM>(res))) {
            for (HBITMAP b : *res)
                if (b) DeleteObject(b);
            delete res;
        }
    }).detach();
}

void Place() {
    POINT pt{};
    GetCursorPos(&pt);
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
    UINT dx = 96, dy = 96;
    if (FAILED(GetDpiForMonitor(mon, MDT_EFFECTIVE_DPI, &dx, &dy)) || !dx) dx = 96;
    R.dpi = dx;
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(mon, &mi);
    const int w = WinW(), m = Px(12);
    const int h = HeadH() + ListH() + FootH();
    const int x = std::min<int>(std::max<int>(pt.x - w / 2, mi.rcWork.left + m), mi.rcWork.right - w - m);
    SetWindowPos(R.hwnd, HWND_TOPMOST, x, mi.rcWork.bottom - h - m, w, h, SWP_SHOWWINDOW);
}

RECT TileRect(int i) {
    const int x = Pad() + (i % kCols) * (TileW() + Gap());
    const int y = HeadH() + (i / kCols) * RowH() - R.scroll;
    return RECT{x, y, x + TileW(), y + TileH()};
}
RECT ThumbRect(int i) {
    const RECT t = TileRect(i);
    return RECT{t.left + Inset(), t.top + Inset(), t.right - Inset(), t.top + Inset() + ThumbH()};
}
// The copy button: the top-right corner of the thumbnail.
RECT CopyRect(int i) {
    const RECT t = ThumbRect(i);
    const int s = Px(32), m = Px(6);
    return RECT{t.right - m - s, t.top + m, t.right - m, t.top + m + s};
}

// The convert button: left of the copy button, only on videos.
bool CanConvert(int i) { return FeatureOn(kFeatVideo) && R.items[i].kind == L"Video"; }
RECT ConvertRect(int i) {
    RECT r = CopyRect(i);
    OffsetRect(&r, -(r.right - r.left) - Px(4), 0);
    return r;
}

RECT ButtonRect(int n) {
    RECT c;
    GetClientRect(R.hwnd, &c);
    const int pad = Px(12), gap = Px(8), label = Px(96);  // "Open folder" on the left
    const int bw = (c.right - 2 * pad - label - 2 * gap) / 3;
    const int x = pad + label + n * (bw + gap);
    return RECT{x, c.bottom - FootH() + Px(8), x + bw, c.bottom - Px(8)};
}

int HitTest(POINT p) {
    for (int n = 0; n < 3; ++n) {
        RECT r = ButtonRect(n);
        if (PtInRect(&r, p)) return kHotFolder + n;
    }
    if (p.y < HeadH() || p.y >= HeadH() + ListH()) return -1;
    if (MaxScroll() > 0 && p.x >= SbTrack().left - Px(3)) return kHotScroll;
    for (size_t i = 0; i < R.items.size(); ++i) {
        const int n = static_cast<int>(i);
        RECT r = TileRect(n);
        if (!PtInRect(&r, p)) continue;
        RECT c = CopyRect(n), v = ConvertRect(n);
        if (CanConvert(n) && PtInRect(&v, p)) return kHotConvert + n;
        return PtInRect(&c, p) ? kHotCopy + n : n;
    }
    return -1;
}

int TileOf(int hit) {
    return hit >= kHotConvert ? hit - kHotConvert : hit >= kHotCopy ? hit - kHotCopy : hit >= 0 && hit < kHotFolder ? hit : -1;
}

void DrawThumb(HDC mem, HDC dc, const Entry& e, const RECT& tr) {
    const Palette& p = Pal();
    Fluent_RoundRect(mem, tr, static_cast<float>(Px(4)), p.ctlFill, p.cardStroke);
    if (!e.thumb) return;
    BITMAP bm{};
    GetObjectW(e.thumb, sizeof(bm), &bm);
    if (bm.bmWidth <= 0 || bm.bmHeight <= 0) return;
    const int bw = tr.right - tr.left, bh = tr.bottom - tr.top;
    // Fit the box, never bigger than it came (a file-type icon stays icon-sized).
    const double sc = std::min({static_cast<double>(bw) / bm.bmWidth, static_cast<double>(bh) / bm.bmHeight, 1.0});
    const int w = std::max(1, static_cast<int>(bm.bmWidth * sc)), h = std::max(1, static_cast<int>(bm.bmHeight * sc));
    HDC src = CreateCompatibleDC(dc);
    HGDIOBJ os = SelectObject(src, e.thumb);
    BLENDFUNCTION bf{AC_SRC_OVER, 0, 255, bm.bmBitsPixel == 32 ? static_cast<BYTE>(AC_SRC_ALPHA) : BYTE(0)};
    AlphaBlend(mem, tr.left + (bw - w) / 2, tr.top + (bh - h) / 2, w, h, src, 0, 0, bm.bmWidth, bm.bmHeight, bf);
    SelectObject(src, os);
    DeleteDC(src);
}

void Paint(HDC dc) {
    RECT rc;
    GetClientRect(R.hwnd, &rc);
    const Palette& p = Pal();
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
    HGDIOBJ old = SelectObject(mem, bmp);
    HBRUSH bg = CreateSolidBrush(p.card);
    FillRect(mem, &rc, bg);
    DeleteObject(bg);
    SetBkMode(mem, TRANSPARENT);
    const int pad = Px(14);
    HGDIOBJ of = SelectObject(mem, Fluent_Font(kTypeBodyStrong, R.dpi));
    SetTextColor(mem, p.text);
    RECT hr{pad, 0, rc.right - pad, HeadH()};
    DrawTextW(mem, L"Recent captures", -1, &hr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    if (R.items.empty()) {
        SelectObject(mem, Fluent_Font(kTypeBody, R.dpi));
        SetTextColor(mem, p.grey);
        RECT er{pad, HeadH(), rc.right - pad, HeadH() + ListH()};
        DrawTextW(mem, L"Nothing yet. Take a screenshot, GIF or video.", -1, &er,
                  DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    const int clip = SaveDC(mem);
    IntersectClipRect(mem, 0, HeadH(), rc.right, HeadH() + ListH());
    const int hotTile = TileOf(R.hot);
    for (size_t i = 0; i < R.items.size(); ++i) {
        const int n = static_cast<int>(i);
        const Entry& e = R.items[i];
        const RECT tile = TileRect(n);
        if (tile.bottom < HeadH() || tile.top > HeadH() + ListH()) continue;
        const bool hot = hotTile == n || TileOf(R.down) == n;
        if (hot) Fluent_RoundRect(mem, tile, static_cast<float>(Px(8)), p.subtleHover);
        DrawThumb(mem, dc, e, ThumbRect(n));
        const int tx = tile.left + Px(8), tr = tile.right - Px(8);
        const int ty = tile.top + Inset() + ThumbH() + Px(4);
        RECT n1{tx, ty, tr, ty + Px(18)};
        SelectObject(mem, Fluent_Font(kTypeCaption, R.dpi));
        SetTextColor(mem, p.text);
        DrawTextW(mem, e.name.c_str(), -1, &n1, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
        RECT n2{tx, ty + Px(17), tr, ty + Px(35)};
        SetTextColor(mem, p.grey);
        const std::wstring sub =  // over the convert button: what it does
            R.hot == kHotConvert + n ? L"Convert, e.g. for Discord" : e.kind + L"  ·  " + Ago(e.when);
        DrawTextW(mem, sub.c_str(), -1, &n2, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
        // The copy button only on the tile under the mouse (and while its check mark shows).
        if (hot || R.copied == n) {
            auto button = [&](const RECT& br, int id, wchar_t glyph, COLORREF color) {
                const bool bhot = R.hot == id, pressed = R.down == id && bhot;
                const COLORREF fill = pressed ? Fluent_Mix(p.card, p.text, 0.14f)
                                      : bhot  ? Fluent_Mix(p.card, p.text, 0.08f)
                                              : p.card;
                Fluent_RoundRect(mem, br, static_cast<float>(Px(4)), fill, p.cardStroke);
                Fluent_DrawGlyph(mem, br, glyph, 16, R.dpi, color);
            };
            const bool done = R.copied == n;
            button(CopyRect(n), kHotCopy + n, done ? Glyph::CheckMark : Glyph::Copy, done ? p.success : p.text);
            if (CanConvert(n)) button(ConvertRect(n), kHotConvert + n, Glyph::Switch, p.text);
        }
    }
    RestoreDC(mem, clip);
    if (MaxScroll() > 0) {
        const RECT th = SbThumb();
        Fluent_RoundRect(mem, th, static_cast<float>(Px(3)), R.sbDrag || R.hot == kHotScroll ? p.text2 : p.textDis);
    }
    // The buttons open the folders in Explorer: say so.
    const RECT b0 = ButtonRect(0);
    RECT lr{Px(14), b0.top, b0.left - Px(8), b0.bottom};
    SelectObject(mem, Fluent_Font(kTypeBody, R.dpi));
    SetTextColor(mem, p.text2);
    DrawTextW(mem, L"Open folder", -1, &lr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    const wchar_t* labels[3] = {L"Screenshots", L"GIFs", L"Videos"};
    for (int n = 0; n < 3; ++n)
        Fluent_DrawButton(mem, ButtonRect(n), R.dpi, labels[n], Fluent_Font(kTypeBody, R.dpi), false,
                          R.hot == kHotFolder + n, false, true, false);
    SelectObject(mem, of);
    BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
}

void Hide() {
    if (R.dragging) return;
    if (IsWindowVisible(R.hwnd)) {
        ShowWindow(R.hwnd, SW_HIDE);
        R.hiddenAt = GetTickCount64();
    }
}

void OpenDir(const std::wstring& d) {
    SHCreateDirectoryExW(nullptr, d.c_str(), nullptr);
    ShellExecuteW(nullptr, L"open", d.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void OpenItem(const std::wstring& path) {
    Log(L"Recent: open %s", path.c_str());
    // A test copy only says what it would open: it must not start the user's photo or video app.
    if (!TestMode()) ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

// Back on the clipboard as right after the capture: a screenshot as the picture, a GIF, WebP or video
// as the file (what chats, mail and Explorer take; a picture of it would lose the animation).
void CopyItem(int i) {
    if (i < 0 || i >= static_cast<int>(R.items.size())) return;
    const Entry& e = R.items[i];
    bool ok = false;
    if (e.kind == L"Screenshot") {
        Image img;
        ok = LoadImageFile(e.path, img);
        if (ok) Output_CopyImage(img);
    } else {
        ok = GetFileAttributesW(e.path.c_str()) != INVALID_FILE_ATTRIBUTES && Output_CopyFile(e.path);
    }
    Log(L"Recent: copy %s %s (%s)", e.kind.c_str(), ok ? L"done" : L"FAILED", e.path.c_str());
    if (!ok) {
        Tray_Notify(L"Couldn't copy", e.name + L" could not be read.");
        return;
    }
    R.copied = i;
    SetTimer(R.hwnd, kTimerCopied, 1200, nullptr);
    InvalidateRect(R.hwnd, nullptr, FALSE);
}

LRESULT CALLBACK Proc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_R_THUMBS: {
        std::unique_ptr<std::vector<HBITMAP>> res(reinterpret_cast<std::vector<HBITMAP>*>(lp));
        if (static_cast<int>(wp) != R.gen || res->size() != R.items.size()) {
            for (HBITMAP b : *res)
                if (b) DeleteObject(b);
            return 0;
        }
        for (size_t i = 0; i < res->size(); ++i) R.items[i].thumb = (*res)[i];
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    case WM_TIMER:
        if (wp == kTimerCopied) {
            KillTimer(h, kTimerCopied);
            R.copied = -1;
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    case WM_ACTIVATE:
        if (LOWORD(wp) == WA_INACTIVE) Hide();
        return 0;
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) Hide();
        return 0;
    case WM_LBUTTONDOWN: {
        const POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        if (MaxScroll() > 0 && p.x >= SbTrack().left - Px(3) && p.y >= HeadH() && p.y < HeadH() + ListH()) {
            const RECT th = SbThumb();
            if (p.y < th.top || p.y >= th.bottom) {  // click in the track: thumb jumps there
                const RECT t = SbTrack();
                const int len = th.bottom - th.top;
                SetScroll(MulDiv(p.y - t.top - len / 2, MaxScroll(), std::max<int>(1, t.bottom - t.top - len)));
            }
            R.sbGrab = p.y - SbThumb().top;
            R.sbDrag = true;
            R.down = -1;
            SetCapture(h);
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        const int hit = HitTest(p);
        R.down = TileOf(hit) >= 0 ? hit : -1;
        R.downAt = p;
        if (R.down >= 0) {
            SetCapture(h);
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    }
    case WM_MOUSEWHEEL:
        SetScroll(R.scroll - GET_WHEEL_DELTA_WPARAM(wp) * RowH() / WHEEL_DELTA);
        return 0;
    case WM_MOUSEMOVE: {
        if (R.sbDrag) {
            const RECT t = SbTrack(), th = SbThumb();
            const int len = th.bottom - th.top;
            SetScroll(MulDiv(GET_Y_LPARAM(lp) - R.sbGrab - t.top, MaxScroll(), std::max<int>(1, t.bottom - t.top - len)));
            return 0;
        }
        if (R.down >= 0 && R.down < kHotFolder && (wp & MK_LBUTTON)) {  // a tile (not its copy button) dragged out
            const int dx = GET_X_LPARAM(lp) - R.downAt.x, dy = GET_Y_LPARAM(lp) - R.downAt.y;
            if (abs(dx) > GetSystemMetrics(SM_CXDRAG) || abs(dy) > GetSystemMetrics(SM_CYDRAG)) {
                const int i = R.down;
                R.down = -1;
                ReleaseCapture();
                if (i < static_cast<int>(R.items.size())) {
                    const std::wstring path = R.items[i].path;
                    R.dragging = true;
                    Output_DragFile(path);
                    R.dragging = false;
                    R.dragged = true;
                    Hide();
                }
                return 0;
            }
        }
        const int hot = HitTest(POINT{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
        if (hot != R.hot) {
            R.hot = hot;
            InvalidateRect(h, nullptr, FALSE);
        }
        TRACKMOUSEEVENT t{sizeof(t), TME_LEAVE, h, 0};
        TrackMouseEvent(&t);
        return 0;
    }
    case WM_MOUSELEAVE:
        R.hot = -1;
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_LBUTTONUP: {
        if (GetCapture() == h) ReleaseCapture();
        if (R.sbDrag) {
            R.sbDrag = false;
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        const int down = R.down;
        R.down = -1;
        InvalidateRect(h, nullptr, FALSE);
        if (R.dragged) {
            R.dragged = false;
            return 0;
        }
        int hit = HitTest(POINT{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
        if (TileOf(hit) >= 0 && hit != down) hit = -1;  // pressed on one thing, let go on another
        if (hit >= kHotConvert) {
            const std::wstring path = R.items[hit - kHotConvert].path;
            Hide();
            Recorder_Convert(path);
        } else if (hit >= kHotCopy) {
            CopyItem(hit - kHotCopy);  // the window stays open: the check mark says it worked
        } else if (hit >= kHotFolder && hit < kHotScroll) {
            Hide();
            OpenDir(hit == kHotFolder ? ScreenshotsDir() : hit == kHotFolder + 1 ? GifsDir() : VideosDir());
        } else if (hit >= 0 && hit < static_cast<int>(R.items.size())) {
            const std::wstring path = R.items[hit].path;
            Hide();
            OpenItem(path);
        }
        return 0;
    }
    case WM_SETCURSOR:
        SetCursor(LoadCursorW(nullptr, (R.hot >= 0 && R.hot != kHotScroll) ? IDC_HAND : IDC_ARROW));
        return TRUE;
    case WM_PRINTCLIENT:
        Paint(reinterpret_cast<HDC>(wp));
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        Paint(dc);
        EndPaint(h, &ps);
        return 0;
    }
    }
    return DefWindowProcW(h, m, wp, lp);
}

}  // namespace

void Recent_Toggle() {
    if (!R.hwnd) {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.lpfnWndProc = Proc;
        wc.hInstance = g_hinst;
        wc.lpszClassName = kClass;
        RegisterClassExW(&wc);
        R.hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, kClass, L"Canivete", WS_POPUP, 0, 0, 1, 1, nullptr,
                                 nullptr, g_hinst, nullptr);
        if (!R.hwnd) return;
        Fluent_StylePopup(R.hwnd);
        if (!TestMode()) SetWindowDisplayAffinity(R.hwnd, WDA_EXCLUDEFROMCAPTURE);
    }
    // The click on the tray icon took the focus from the window and hid it: that click closes it.
    if (IsWindowVisible(R.hwnd) || GetTickCount64() - R.hiddenAt < 400) {
        Hide();
        return;
    }
    R.hot = -1;
    R.down = -1;
    R.scroll = 0;
    R.sbDrag = false;
    R.copied = -1;
    KillTimer(R.hwnd, kTimerCopied);
    Reload();
    Place();
    LoadThumbs();
    SetForegroundWindow(R.hwnd);
    SetFocus(R.hwnd);
    if (TestMode() && !R.items.empty()) {  // where things are, for the UI test
        const RECT t = TileRect(0), c = CopyRect(0);
        Log(L"Recent shown: %zu items, dpi %u, tile0 %d,%d-%d,%d copy0 %d,%d-%d,%d", R.items.size(), R.dpi, t.left,
            t.top, t.right, t.bottom, c.left, c.top, c.right, c.bottom);
    }
}
