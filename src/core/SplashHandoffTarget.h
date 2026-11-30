#pragma once

// ===========================================================================
// 起動画面 → エディタの引き継ぎ（W2 BD-B5）の「目標を渡す側」。Application.cpp / ApplicationProject.cpp だけが include する（ImGui を引く）。
//   PublishHandoffTarget … Finish を呼ぶ時点（メイン窓はまだ隠れているが、ImGui は数フレーム描き済みでレイアウトが確定している）で、
//                          ロゴの矩形（EditorChrome / LauncherScreen の LogoRectScreen）を読んで SetHandoffTarget へ渡す。
//   TrackHandoffTarget   … メイン窓が出たあと（最大化でタイトルバーの位置が動く）、飛行が終わるまで毎フレーム矩形を読み直し、変われば渡し直す。
//                          起動画面の側は、飛行中の補正を速度の連続を保ったまま取り込む（SplashHandoff.h の Trajectory::Retarget）。
// 隠れた窓は最大化の前の位置・大きさなので、まだ表示されておらず最大化もされていないときは、最大化されたときの作業領域の左上へ換算する。
// ★窓は動かさない・前面へ出さない（読むだけ）。
// ===========================================================================

#include <Windows.h>

#include <cmath>

#include "core/SplashControl.h"
#include "core/SplashScreen.h"
#include "editor/EditorChrome.h"
#include "editor/LauncherScreen.h"

namespace dx12e::splash
{

namespace handoff_host
{
struct Tracking
{
    bool active = false;
    bool launcher = false;
    HWND hwnd = nullptr;
    HandoffTarget last{};
    int frames = 0;
    int settledFrame = -1;   // 窓が出て、ImGui のビューポートが実クライアント位置に追いついた最初のフレーム
};
inline Tracking& State()
{
    static Tracking t;
    return t;
}

// ImGui のメインビューポートの座標（物理 px）に足す、窓の最大化のずれ。表示済みか最大化済みなら 0。
inline void ExpectedShift(HWND hwnd, const ImGuiViewport* vp, float& dx, float& dy)
{
    dx = dy = 0.0f;
    if (!hwnd || !vp || IsWindowVisible(hwnd) || IsZoomed(hwnd) || IsIconic(hwnd)) return;
    MONITORINFO mi{ sizeof(mi) };
    const HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    if (!GetMonitorInfoW(mon, &mi)) return;
    dx = static_cast<float>(mi.rcWork.left) - vp->Pos.x;
    dy = static_cast<float>(mi.rcWork.top) - vp->Pos.y;
}

inline bool ReadTarget(HWND hwnd, bool launcher, HandoffTarget& out)
{
    if (!ImGui::GetCurrentContext()) return false;
    const ImRect r = launcher ? LauncherScreen::LogoRectScreen() : EditorChrome::LogoRectScreen();
    float dx = 0.f, dy = 0.f;
    ExpectedShift(hwnd, ImGui::GetMainViewport(), dx, dy);
    out.mainHwnd = hwnd;
    out.x = static_cast<int>(std::lround(r.Min.x + dx));
    out.y = static_cast<int>(std::lround(r.Min.y + dy));
    out.w = static_cast<int>(std::lround(r.Max.x - r.Min.x));
    out.h = static_cast<int>(std::lround(r.Max.y - r.Min.y));
    const UINT d = hwnd ? GetDpiForWindow(hwnd) : 96u;
    out.dpi = d > 0 ? static_cast<float>(d) / 96.0f : 1.0f;
    out.launcher = launcher;
    return out.w > 0 && out.h > 0;
}
inline bool Same(const HandoffTarget& a, const HandoffTarget& b) { return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h && a.launcher == b.launcher; }
} // namespace handoff_host

// 目標を読んで渡す（メインスレッド）。launcher = ランチャーのロゴへ飛ぶ。以降 TrackHandoffTarget が補正する。
inline void PublishHandoffTarget(HWND hwnd, bool launcher)
{
    handoff_host::Tracking& t = handoff_host::State();
    HandoffTarget tg;
    if (!handoff_host::ReadTarget(hwnd, launcher, tg)) return;
    SetHandoffTarget(tg);
    t.active = true;
    t.launcher = launcher;
    t.hwnd = hwnd;
    t.last = tg;
    t.frames = 0;
    t.settledFrame = -1;
}

// 毎フレーム（メインスレッド。PumpMainThread のあと）。飛行が終わる（phase >= 2）か、縮退（-1）か、起動画面が無くなったら止める。
inline void TrackHandoffTarget()
{
    handoff_host::Tracking& t = handoff_host::State();
    if (!t.active) return;
    const HandoffState hs = PollHandoff();
    if (hs.phase >= 2 || hs.phase < 0 || ++t.frames > 1200 || (!SplashScreen::IsShowing() && hs.phase == 0 && t.frames > 5))
    {
        t.active = false;
        return;
    }
    // 窓が出た直後は、ImGui がまだ新しい大きさで 1 フレームも描いていない（LogoRectScreen は隠れていた間の古い値）。
    // ビューポートが実クライアント位置に追いつき、そこからさらに 1 フレーム描くまでは、作業領域からの推定値を保つ
    if (t.hwnd && IsWindowVisible(t.hwnd) && ImGui::GetCurrentContext())
    {
        if (t.settledFrame < 0)
        {
            POINT o{ 0, 0 };
            ClientToScreen(t.hwnd, &o);
            const ImGuiViewport* vp = ImGui::GetMainViewport();
            if (vp && std::fabs(vp->Pos.x - static_cast<float>(o.x)) < 1.5f && std::fabs(vp->Pos.y - static_cast<float>(o.y)) < 1.5f)
                t.settledFrame = ImGui::GetFrameCount();
            return;
        }
        if (ImGui::GetFrameCount() <= t.settledFrame + 1) return;
    }
    HandoffTarget tg;
    if (!handoff_host::ReadTarget(t.hwnd, t.launcher, tg) || handoff_host::Same(tg, t.last)) return;
    SetHandoffTarget(tg);
    t.last = tg;
}

} // namespace dx12e::splash
