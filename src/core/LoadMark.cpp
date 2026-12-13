#include "core/LoadMark.h"

#include "core/Logger.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <thread>

namespace dx12e::loadmark
{

namespace
{
using Clock = std::chrono::steady_clock;

std::thread           g_thread;
std::atomic<bool>     g_stop{false};
std::atomic<bool>     g_ready{false};      // 窓を作って最初の点を描き終えた（または作れなかった）
std::atomic<int>      g_frames{0};
std::atomic<int>      g_readback{-1};      // 最初の描画の直後に点の中心をその窓の DC から読み戻した色（0xRRGGBB。取れなければ -1）
Clock::time_point     g_t0;

const wchar_t* kClassName = L"Dx12eLoadMark";

LRESULT CALLBACK MarkProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_ERASEBKGND) return 1;                       // 黒地は自分で塗る（ちらつかせない）
    if (m == WM_MOUSEACTIVATE) return MA_NOACTIVATE;        // フォーカスを奪わない
    if (m == WM_NCHITTEST) return HTTRANSPARENT;            // マウスも通す
    return DefWindowProcW(h, m, w, l);
}

// 点の明るさ: 暗い灰色 ↔ 少し明るい灰色を 1.6 秒周期でゆっくり往復（急な点滅はしない）。
int Level(double sec)
{
    const double k = 0.5 - 0.5 * std::cos(sec * 2.0 * 3.14159265358979 / 1.6);   // 0..1
    return static_cast<int>(52.0 + 118.0 * k);
}

void Draw(HWND hwnd, double sec, bool readback)
{
    RECT rc{};
    if (!GetClientRect(hwnd, &rc)) return;
    const int w = rc.right - rc.left, h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return;
    HDC dc = GetDC(hwnd);
    if (!dc) return;
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateCompatibleBitmap(dc, w, h);
    HGDIOBJ old = SelectObject(mem, bmp);
    // 黒地 + 右下寄りの小さな四角（短辺の 1.3%・最小 8 px）。ちらつかないよう裏のビットマップへ描いてから 1 回で転送する。
    HBRUSH black = CreateSolidBrush(RGB(0, 0, 0));
    FillRect(mem, &rc, black);
    DeleteObject(black);
    const int s  = std::max(8, std::min(w, h) * 13 / 1000);
    const int cx = w - std::max(24, w * 5 / 100);
    const int cy = h - std::max(24, h * 8 / 100);
    const int g  = Level(sec);
    HBRUSH dot = CreateSolidBrush(RGB(g, g, g));
    RECT d{ cx - s / 2, cy - s / 2, cx - s / 2 + s, cy - s / 2 + s };
    FillRect(mem, &d, dot);
    DeleteObject(dot);
    BitBlt(dc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
    if (readback)
    {
        const COLORREF c = GetPixel(mem, cx, cy);   // 自分で描いたビットマップを読み戻すだけ（画面のキャプチャはしない。描画の確認用）
        g_readback.store(c == CLR_INVALID ? -1 : static_cast<int>(GetRValue(c) << 16 | GetGValue(c) << 8 | GetBValue(c)));
    }
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
    ReleaseDC(hwnd, dc);
    g_frames.fetch_add(1);
}

void ThreadMain(HWND owner)
{
    WNDCLASSEXW wc{};
    wc.cbSize        = sizeof(wc);
    wc.lpfnWndProc   = MarkProc;
    wc.hInstance     = GetModuleHandleW(nullptr);
    wc.hCursor       = nullptr;
    wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    wc.lpszClassName = kClassName;
    RegisterClassExW(&wc);

    // ゲームの窓（owner）のクライアント領域とぴったり重なる、枠なし・タスクバーに出ない・フォーカスを取らない窓。
    // D3D12 のスワップチェーンを持つ窓には GDI で描いても見えないので、別の窓にする（所有窓なので常に owner の手前）。
    RECT rc{};
    GetClientRect(owner, &rc);
    POINT tl{ 0, 0 };
    ClientToScreen(owner, &tl);
    if (IsIconic(owner) || rc.right - rc.left <= 0 || rc.bottom - rc.top <= 0)
    {
        // 最小化されたまま起動する窓（--background の確認用）: 人の画面の外に、窓と同じ向きの大きさで置く（見えない）
        rc = RECT{ 0, 0, 1280, 720 };
        tl = POINT{ -20000, -20000 };
    }
    HWND win = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, kClassName, L"", WS_POPUP,
                               tl.x, tl.y, rc.right - rc.left, rc.bottom - rc.top, owner, nullptr, wc.hInstance, nullptr);
    if (!win)
    {
        g_ready.store(true);
        return;
    }
    ShowWindow(win, SW_SHOWNOACTIVATE);
    bool first = true;
    while (!g_stop.load())
    {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
        Draw(win, std::chrono::duration<double>(Clock::now() - g_t0).count(), first);
        if (first) { first = false; g_ready.store(true); }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    DestroyWindow(win);
    UnregisterClassW(kClassName, wc.hInstance);
}
} // namespace

void Start(HWND hwnd)
{
    if (!hwnd || g_thread.joinable()) return;
    g_stop = false;
    g_ready = false;
    g_frames = 0;
    g_readback = -1;
    g_t0 = Clock::now();
    g_thread = std::thread(ThreadMain, hwnd);
    for (int i = 0; i < 60 && !g_ready.load(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    const int rb = g_readback.load();
    Logger::Info("読み込み表示: 黒地に小さな点の窓を出しました（{:.0f} ms。点の中心の色 {:06X}）",
                 std::chrono::duration<double, std::milli>(Clock::now() - g_t0).count(), rb < 0 ? 0u : static_cast<unsigned>(rb));
}

void Stop()
{
    if (!g_thread.joinable()) return;
    g_stop = true;
    g_thread.join();
    Logger::Info("読み込み表示: 終了（{} 回描画）", g_frames.load());
}

} // namespace dx12e::loadmark
