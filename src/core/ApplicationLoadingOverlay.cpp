// Application — ロード演出（LoadingOverlay）の配線。設計書 §5 / docs/LOADING_OVERLAY.md「配線（Application 側）」。
//   ・Attach は起動時 1 回。重ね窓・スレッドは最初のロードが始まるまで作らない。
//   ・メインスレッドの仕事は「コマンドを積む」だけ。窓・D3D11・D2D は専用スレッドが持つ（メインのスワップチェーンには触れない）。
//   ・--background / --headless: 窓は画面外（-20000）/ 窓なし（WARP）。
#include "core/ApplicationInternal.h"
#include "core/sub/LoadingState.h"
#include "core/loading/LoadingConfig.h"
#include "core/vfs/Vfs.h"
#include "editor/EditorLayer.h"

#include <Windows.h>

namespace dx12e
{
using namespace appdetail;

loading::OverlayRect Application::ComputeLoadingOverlayRect() const
{
    loading::OverlayRect r;
    if (!m_window || !m_window->GetHwnd()) return r;
    HWND hwnd = m_window->GetHwnd();
    int x = 0, y = 0, w = static_cast<int>(m_window->GetWidth()), h = static_cast<int>(m_window->GetHeight());
    if (!m_isGameMode && m_editorLayer)
    {
        const auto vpos  = m_editorLayer->GetViewportPos();
        const auto vsize = m_editorLayer->GetViewportSize();
        if (vsize.x > 1.0f && vsize.y > 1.0f)
        {
            x = static_cast<int>(vpos.x);
            y = static_cast<int>(vpos.y);
            w = static_cast<int>(vsize.x);
            h = static_cast<int>(vsize.y);
        }
    }
    POINT p{x, y};
    ClientToScreen(hwnd, &p);   // プロセスは Per-Monitor V2。物理 px のまま
    r.x = p.x; r.y = p.y; r.w = w; r.h = h;
    // --background は人の画面に重ね窓を出さない（確認用。窓は画面外に置く）
    if (m_window->IsBackground()) { r.x = -20000; r.y = -20000; }
    return r;
}

void Application::SyncLoadingOverlayViewport(bool force)
{
    const loading::OverlayRect r = ComputeLoadingOverlayRect();
    if (!force && r.x == Sub<LoadingState>().loadingOverlayRect.x && r.y == Sub<LoadingState>().loadingOverlayRect.y
        && r.w == Sub<LoadingState>().loadingOverlayRect.w && r.h == Sub<LoadingState>().loadingOverlayRect.h)
        return;
    Sub<LoadingState>().loadingOverlayRect = r;
    Sub<LoadingState>().loadingOverlay.SetViewport(r);
}

void Application::ReloadLoadingConfig()
{
    loading::LoadingConfig cfg;
    std::string err;
    std::vector<std::string> warnings;
    if (!loading::ReadLoadingConfig(cfg, err, &warnings))
    {
        Logger::Warn("loading.json を読めないので既定のロード画面を使います: {}", err);
        cfg = loading::LoadingConfig{};
    }
    for (const auto& w : warnings) Logger::Warn("loading.json: {}", w);
    Sub<LoadingState>().loadingConfig = cfg;
    Sub<LoadingState>().loadingOverlay.SetConfig(cfg);
}

void Application::InitLoadingOverlay()
{
    // ヘッドレス（窓を出さない実行）は hwnd を渡さず、窓なしの面（WARP）へ描く。
    HWND hwnd = (m_headless || !m_window) ? nullptr : m_window->GetHwnd();
    loading::LoadingConfig cfg;
    std::string err;
    std::vector<std::string> warnings;
    if (!loading::ReadLoadingConfig(cfg, err, &warnings))
    {
        Logger::Warn("loading.json を読めないので既定のロード画面を使います: {}", err);
        cfg = loading::LoadingConfig{};
    }
    for (const auto& w : warnings) Logger::Warn("loading.json: {}", w);
    Sub<LoadingState>().loadingConfig = cfg;

    Sub<LoadingState>().loadingOverlay.SetLog([](const std::string& s) { Logger::Info("{}", s); });
    Sub<LoadingState>().loadingOverlay.SetWaitForFirstPresent(true);   // 新シーンの最初のフレームを Present してから消す（SceneLoadReveal が通知）
    Sub<LoadingState>().loadingOverlayRect = ComputeLoadingOverlayRect();
    Sub<LoadingState>().loadingOverlay.Attach(Sub<LoadingState>().loadPipe, hwnd, Sub<LoadingState>().loadingOverlayRect, cfg);
    Logger::Info("ロード画面を有効にしました（style={}, skipBelowMs={}）", loading::StyleName(cfg.style), cfg.skipBelowMs);
}

void Application::ShutdownLoadingOverlay()
{
    Sub<LoadingState>().loadingOverlay.Detach();   // リスナーを外してスレッドを合流
}

// Lua の表（loadScene / fadeToScene / sceneTransition / transitionToScene の末尾）。次のロード 1 回だけ有効。
void Application::StashLoadOptions(const std::string& rel, const loading::OptionMap& om)
{
    std::vector<std::string> warn;
    Sub<LoadingState>().loadOptStash.Set(rel, loading::ParseLoadOptions(om, &warn));
    for (const auto& w : warn) Logger::Warn("loadScene のオプション: {}", w);
}

void Application::ApplyStashedLoadOptions(const std::string& rel)
{
    // 切替先が違う要求（別の要求が先に来た）には使わない。使っても使わなくても 1 回で捨てる。
    if (auto o = Sub<LoadingState>().loadOptStash.Take(rel)) Sub<LoadingState>().loadingOverlay.SetNextLoadOptions(*o);
}

} // namespace dx12e
