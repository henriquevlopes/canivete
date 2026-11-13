// The little window the tray icon's left click opens: the latest screenshots, GIFs and videos, newest
// first, with a thumbnail each. Click one to open it; the buttons at the bottom open the three folders.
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
constexpr size_t kMaxRows = 8;

struct Entry {
    std::wstring path, name, kind;
    FILETIME when{};
    HBITMAP thumb = nullptr;
};

struct State {
    HWND hwnd = nullptr;
    UINT dpi = 96;
    std::vector<Entry> items;
    int hot = -1;  // 0..items-1 a row, 1000+n a folder button
    int gen = 0;
    ULONGLONG hiddenAt = 0;
} R;

int Px(int v) { return MulDiv(v, static_cast<int>(R.dpi), 96); }

int RowH() { return Px(56); }
int HeadH() { return Px(40); }
int FootH() { return Px(48); }

bool IsKind(const std::wstring& ext, std::wstring& kind) {
    if (ext == L".gif") kind = L"GIF";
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
    if (all.size() > kMaxRows) all.resize(kMaxRows);
    R.items = std::move(all);
    const int gen = ++R.gen;
    std::vector<std::wstring> paths;
    for (const Entry& e : R.items) paths.push_back(e.path);
    const HWND hw = R.hwnd;
    const int px = Px(48);
    std::thread([paths, gen, hw, px]() {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        auto* res = new std::vector<HBITMAP>;
        for (const std::wstring& p : paths) {
            HBITMAP bmp = nullptr;
            Microsoft::WRL::ComPtr<IShellItemImageFactory> f;
            if (SUCCEEDED(SHCreateItemFromParsingName(p.c_str(), nullptr, IID_PPV_ARGS(&f))))
                f->GetImage(SIZE{px, px}, SIIGBF_THUMBNAILONLY, &bmp);
            if (!bmp && f) f->GetImage(SIZE{px, px}, SIIGBF_ICONONLY, &bmp);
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
    const int w = Px(380), m = Px(12);
    const int rows = std::max<int>(1, static_cast<int>(R.items.size()));
    const int h = HeadH() + rows * RowH() + FootH();
    const int x = std::min<int>(std::max<int>(pt.x - w / 2, mi.rcWork.left + m), mi.rcWork.right - w - m);
    SetWindowPos(R.hwnd, HWND_TOPMOST, x, mi.rcWork.bottom - h - m, w, h, SWP_SHOWWINDOW);
}

RECT RowRect(int i) {
    RECT c;
    GetClientRect(R.hwnd, &c);
    return RECT{0, HeadH() + i * RowH(), c.right, HeadH() + (i + 1) * RowH()};
}

RECT ButtonRect(int n) {
    RECT c;
    GetClientRect(R.hwnd, &c);
    const int pad = Px(12), gap = Px(8);
    const int bw = (c.right - 2 * pad - 2 * gap) / 3;
    const int x = pad + n * (bw + gap);
    return RECT{x, c.bottom - FootH() + Px(8), x + bw, c.bottom - Px(8)};
}

int HitTest(POINT p) {
    for (int n = 0; n < 3; ++n) {
        RECT r = ButtonRect(n);
        if (PtInRect(&r, p)) return 1000 + n;
    }
    for (size_t i = 0; i < R.items.size(); ++i) {
        RECT r = RowRect(static_cast<int>(i));
        if (PtInRect(&r, p)) return static_cast<int>(i);
    }
    return -1;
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
        RECT er = RowRect(0);
        er.left = pad;
        DrawTextW(mem, L"Nothing yet. Take a screenshot, GIF or video.", -1, &er,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    }
    for (size_t i = 0; i < R.items.size(); ++i) {
        const Entry& e = R.items[i];
        RECT row = RowRect(static_cast<int>(i));
        if (R.hot == static_cast<int>(i)) {
            RECT hl = row;
            InflateRect(&hl, -Px(6), -Px(2));
            Fluent_RoundRect(mem, hl, static_cast<float>(Px(6)), p.subtleHover);
        }
        const int th = Px(44);
        RECT tr{pad, row.top + (RowH() - th) / 2, pad + th, row.top + (RowH() - th) / 2 + th};
        if (e.thumb) {
            BITMAP bm{};
            GetObjectW(e.thumb, sizeof(bm), &bm);
            HDC src = CreateCompatibleDC(dc);
            HGDIOBJ os = SelectObject(src, e.thumb);
            const double sc = std::min(static_cast<double>(th) / bm.bmWidth, static_cast<double>(th) / bm.bmHeight);
            const int w = static_cast<int>(bm.bmWidth * sc), h = static_cast<int>(bm.bmHeight * sc);
            BLENDFUNCTION bf{AC_SRC_OVER, 0, 255, bm.bmBitsPixel == 32 ? static_cast<BYTE>(AC_SRC_ALPHA) : BYTE(0)};
            AlphaBlend(mem, tr.left + (th - w) / 2, tr.top + (th - h) / 2, w, h, src, 0, 0, bm.bmWidth, bm.bmHeight, bf);
            SelectObject(src, os);
            DeleteDC(src);
        } else {
            Fluent_RoundRect(mem, tr, static_cast<float>(Px(4)), p.ctlFill);
        }
        const int tx = tr.right + Px(12);
        RECT n1{tx, row.top + Px(8), rc.right - pad, row.top + Px(28)};
        SelectObject(mem, Fluent_Font(kTypeBody, R.dpi));
        SetTextColor(mem, p.text);
        DrawTextW(mem, e.name.c_str(), -1, &n1, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
        RECT n2{tx, row.top + Px(29), rc.right - pad, row.top + Px(49)};
        SetTextColor(mem, p.grey);
        const std::wstring sub = e.kind + L"  ·  " + Ago(e.when);
        DrawTextW(mem, sub.c_str(), -1, &n2, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    }
    const wchar_t* labels[3] = {L"Screenshots", L"GIFs", L"Videos"};
    for (int n = 0; n < 3; ++n)
        Fluent_DrawButton(mem, ButtonRect(n), R.dpi, labels[n], Fluent_Font(kTypeBody, R.dpi), false,
                          R.hot == 1000 + n, false, true, false);
    SelectObject(mem, of);
    BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
}

void Hide() {
    if (IsWindowVisible(R.hwnd)) {
        ShowWindow(R.hwnd, SW_HIDE);
        R.hiddenAt = GetTickCount64();
    }
}

void OpenDir(const std::wstring& d) {
    SHCreateDirectoryExW(nullptr, d.c_str(), nullptr);
    ShellExecuteW(nullptr, L"open", d.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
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
    case WM_ACTIVATE:
        if (LOWORD(wp) == WA_INACTIVE) Hide();
        return 0;
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) Hide();
        return 0;
    case WM_MOUSEMOVE: {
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
        const int hit = HitTest(POINT{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
        if (hit >= 1000) {
            Hide();
            OpenDir(hit == 1000 ? ScreenshotsDir() : hit == 1001 ? GifsDir() : VideosDir());
        } else if (hit >= 0 && hit < static_cast<int>(R.items.size())) {
            const std::wstring path = R.items[hit].path;
            Hide();
            ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }
        return 0;
    }
    case WM_SETCURSOR:
        SetCursor(LoadCursorW(nullptr, R.hot >= 0 ? IDC_HAND : IDC_ARROW));
        return TRUE;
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
    Reload();
    Place();
    SetForegroundWindow(R.hwnd);
    SetFocus(R.hwnd);
}
