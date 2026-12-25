// ===========================================================================
// Q2（UE 同等化の校正）: ライティング単位の切替 / 任意解像度のオフスクリーン撮影 / 線形 HDR スクリーンショットの進行管理
// ---------------------------------------------------------------------------
// 描画側の小さな差し込み（Application::PrepareFrame / RenderPostChain / FinishFinalScreenshot）は別の TU にあり、
// ここは「状態の進行」と「入力の検証」だけを持つ（共有ファイルの編集を最小にするため新しい TU に切り出した）。
// 純ロジック（サイズの解釈・上限・VRAM の見積）は core/OffscreenShot.h（tests/offscreen_shot_test.cpp）。
// ===========================================================================
#include "core/ApplicationInternal.h"
#include "core/sub/McpIoState.h"
#include "core/sub/PlayState.h"
#include "core/OffscreenShot.h"
#include "core/mcp/FleetGuard.h"
#include "core/mcp/McpImageEncode.h"
#include "renderer/FrameAccumPass.h"
#include "renderer/LinearCapturePass.h"

#include <algorithm>
#include <cctype>

namespace dx12e
{
using namespace appdetail;

// ---------------------------------------------------------------------------
// ライティング単位（0=従来 / 1=物理）。フォワード系のピクセルシェーダを *Phys_PS.cso へ差し替える。
// Run ループの先頭（フレーム外）で呼ぶ。切替は GPU 待ちを 1 回挟む（頻繁に切り替える用途ではない）。
// ---------------------------------------------------------------------------
bool Application::OffscreenCaptureFrame() const
{
    const McpFinalShot& fs = Sub<McpIoState>().finalShot;
    return fs.OffscreenActive() && fs.offApplied && m_offscreenOutRT != nullptr;
}

void Application::UpdateLightingUnits()
{
    if (!m_scene || !m_commandQueue || !m_graphicsDevice || !m_rootSignature) return;
    const int want = (m_scene->GetPostSettings().lightingUnits == 1) ? 1 : 0;
    if (want == m_lightingUnitsApplied) return;
    m_commandQueue->WaitIdle();
    m_lightingUnitsApplied = want;
    RecreateForwardPsos();
    RecreateSkinnedPsos();
    RecreateTerrainPsos();
    // ★時間方向に光を溜めているものは履歴を捨てる。単位が変わると同じ値の意味が数百倍変わる。
    //   シーンを開いた最初のフレームはまだ前のシーンの単位で描かれる（ここは Run ループの先頭でしか呼ばれない）ため、
    //   物理単位のシーンを開くと DDGI がカンデラ値を従来の減衰で照らした巨大な値をプローブに溜め、
    //   履歴 0.97 + 多重バウンスの再注入で数十秒白飛びしたままになった（MikuOblivion、2026-11-06）。
    if (m_ddgi)              m_ddgi->InvalidateHistory();
    if (m_volumetricFogPass) m_volumetricFogPass->InvalidateHistory();
    if (m_taaPass)           m_taaPass->InvalidateHistory();
    Logger::Info("ライティング単位: {}（フォワード系 PSO を差し替え、DDGI・フォグ・TAA の履歴を捨てました）", want == 1 ? "物理" : "従来");
}

// ---------------------------------------------------------------------------
// screenshot_final の format / formats / width / height を解釈して Sub<McpIoState>().finalShot へ入れる（検証つき）。
// 既定（何も指定しない）は従来どおり: PNG のみ・ビューポート矩形。--size があれば width/height の既定になる。
// ---------------------------------------------------------------------------
bool Application::SetupFinalShotOptions(const nlohmann::json& params, std::string& err)
{
    auto& fs = Sub<McpIoState>().finalShot;

    // ---- 出力形式 ----
    // W2-A13: "jpeg" を足した。jpeg は wantPng = true として扱う（McpFinalShot に欄を足さない。Application.h は凍結）。
    //   jpeg / maxEdge / crop の要求は McpImageEncode の表へ「遅延応答の鍵（client, 要求 id）」で置き、FinishFinalScreenshot が引く。
    mcpimg::FormatSel     fsel;
    mcpimg::EncodeParams  eparams;
    if (!mcpimg::ParseFormats(params, fsel, err)) return false;
    if (!mcpimg::ParseEncodeParams(params, fsel, eparams, err)) return false;
    fs.wantPng = fsel.png || fsel.jpeg;
    fs.wantPfm = fsel.pfm;
    fs.wantExr = fsel.exr;
    fs.offFormats.clear();
    {
        const std::pair<const char*, bool> names[] = {{"exr", fsel.exr}, {"jpeg", fsel.jpeg}, {"pfm", fsel.pfm}, {"png", fsel.png}};
        for (const auto& n : names)
            if (n.second) { if (!fs.offFormats.empty()) fs.offFormats += ","; fs.offFormats += n.first; }
    }

    // ---- 時間をかけて描く撮影 ----
    if (params.contains("accumulate"))
    {
        const nlohmann::json& a = params["accumulate"];
        if (!a.is_object()) { err = "accumulate must be an object {samples, shutter, fps, stride, steps, full, light}"; return false; }
        for (const auto& kv : a.items())
            if (kv.key() == "full" ? !kv.value().is_boolean() : !kv.value().is_number() ||
                (kv.key() != "samples" && kv.key() != "shutter" && kv.key() != "fps" && kv.key() != "stride" && kv.key() != "steps" && kv.key() != "light"))
            { err = "accumulate." + kv.key() + ": unknown key or wrong type (samples, shutter, fps, stride, steps, light = number / full = bool)"; return false; }
        vfx::ShotQuality q;
        const double n = a.value("samples", 16.0);
        q.shutter = a.value("shutter", q.shutter); q.fps = a.value("fps", q.fps); q.stride = a.value("stride", q.stride);
        q.steps = a.value("steps", q.steps); q.full = a.value("full", q.full); q.light = a.value("light", q.light);
        const auto in = [](double v, double lo, double hi) { return v >= lo && v <= hi; };   // NaN も落ちる
        if (!in(n, 1, vfx::kMaxShotSamples) || !in(q.shutter, 0, 1) || !in(q.fps, 1, 1000) || !in(q.stride, 0.05, 4) || !in(q.steps, 0.25, 16) || !(q.light == 0.0f || in(q.light, 0.25, 4)))
        {
            err = "accumulate: samples 1..256 / shutter 0..1 / fps 1..1000 / stride 0.05..4 / steps 0.25..16 / light 0 or 0.25..4";
            return false;
        }
        q.samples = static_cast<u32>(n);
        fs.accum = q;
    }

    // ---- 解像度 ----
    uint32_t w = 0, h = 0;
    if (params.contains("width"))  w = static_cast<uint32_t>((std::max)(0, params.value("width", 0)));
    if (params.contains("height")) h = static_cast<uint32_t>((std::max)(0, params.value("height", 0)));
    if ((w == 0) != (h == 0))
    {
        err = "width and height must be given together";
        return false;
    }
    if (w == 0 && offshot::Cli().w > 0) { w = offshot::Cli().w; h = offshot::Cli().h; }   // 起動引数 --size

    if (w > 0)
    {
        const bool lin = fs.WantLinear();
        offshot::Verdict v = offshot::Validate(w, h, lin);
        if (v == offshot::Verdict::Ok && m_graphicsDevice)
        {
            double usedMB = 0.0, budgetMB = 0.0;
            uint64_t avail = 0;
            if (fleet::QueryVideoMemoryMB(m_graphicsDevice->GetDevice(), usedMB, budgetMB) && budgetMB > usedMB)
                avail = static_cast<uint64_t>((budgetMB - usedMB) * 1024.0 * 1024.0);
            v = offshot::CheckVram(w, h, lin, avail);
        }
        if (v != offshot::Verdict::Ok) { err = offshot::Describe(v, w, h); return false; }
        fs.offW = w;
        fs.offH = h;
    }
    else if (fs.WantLinear())
    {
        // 解像度の指定なし: 線形 float はシーン RT（レンダー解像度）そのまま。大きすぎる場合だけ弾く。
        const uint32_t rw = m_renderW > 0 ? m_renderW : 1u, rh = m_renderH > 0 ? m_renderH : 1u;
        const offshot::Verdict v = offshot::Validate((std::max)(rw, offshot::kMinSide), (std::max)(rh, offshot::kMinSide), true);
        if (v != offshot::Verdict::Ok && v != offshot::Verdict::TooSmall) { err = offshot::Describe(v, rw, rh); return false; }
    }
    // 全ての検証を通ってから表へ置く（失敗した要求の取り残しを作らない）。旧の呼び出し（png / pfm / exr だけ）は何も置かない。
    if (fs.reply.client != 0 && (fsel.jpeg || eparams.HasShaping()))
        mcpimg::PutShotRequest(fs.reply.client, fs.reply.requestId, mcpimg::ShotRequest{fsel, eparams});
    return true;
}

// ---------------------------------------------------------------------------
// オフスクリーン撮影の進行。Run ループで UpdateRenderResolution() の直後に毎フレーム呼ぶ。
//   ① 解像度の切替を待つ（UpdateRenderResolution が offW x offH へ即時に切り替える）
//   ② 切り替わったら履歴を捨てて収束フレームを数え直す（決定論: 「同じ初期状態 + 同じフレーム数」）
//   ③ 数え終えたら Render の中で撮る（pending）
// 終了は Sub<McpIoState>().finalShot.reply の消去で自動（OffscreenActive() が false → UpdateRenderResolution が元の解像度へ戻す）。
// ---------------------------------------------------------------------------
void Application::ServiceOffscreenShot()
{
    auto& fs = Sub<McpIoState>().finalShot;
    if (!fs.AccumWanted()) Sub<McpIoState>().frameAccum.reset();   // 平均の置き場は、使い終わったら GPU の完了後に返る（DeferredRelease）
    if (!m_offscreenWasActive && !fs.OffscreenActive()) return;

    // 終了後の後始末: 出力先 RT を最小へ縮める（大きな RT を持ち続けない）
    if (!fs.OffscreenActive())
    {
        if (m_offscreenOutRT && m_offscreenOutRT->GetWidth() > 16)
        {
            m_commandQueue->WaitIdle();
            m_offscreenOutRT->Resize(*m_graphicsDevice, 16, 16);
        }
        return;   // m_offscreenWasActive は UpdateRenderResolution が落とす
    }

    if (!fs.offApplied)
    {
        // ★比べるのはポスト解像度（= 出力）。DLSS の間は内部解像度が品質モードで小さくなる。
        //   render_scale < 1（DLSS でない）のときは UpdateRenderResolution が 撮影解像度 × render_scale へ切り替えるので、期待値も同じ式で出す。
        {
            u32 ow = fs.offW, oh = fs.offH, opw = fs.offW, oph = fs.offH;
            if (DlssWanted() || (m_renderScale < 1.0f && fs.accum.samples == 0)) ComputeRenderSizes(fs.offW, fs.offH, ow, oh, opw, oph);
            if (m_postW != opw || m_postH != oph) return;   // まだ切り替わっていない
        }

        // 出力先（LDR。バックバッファと同じ形式）を用意する
        try
        {
            m_commandQueue->WaitIdle();
            if (!m_offscreenOutRT)
            {
                const float clear[4] = {0.0f, 0.0f, 0.0f, 1.0f};
                m_offscreenOutRT = std::make_unique<RenderTarget>();
                m_offscreenOutRT->Initialize(*m_graphicsDevice, m_offscreenRtvHeap.get(), m_srvHeap.get(),
                                             fs.offW, fs.offH, m_swapChain->GetFormat(), clear);
            }
            else if (m_offscreenOutRT->GetWidth() != fs.offW || m_offscreenOutRT->GetHeight() != fs.offH)
            {
                m_offscreenOutRT->Resize(*m_graphicsDevice, fs.offW, fs.offH);
            }
        }
        catch (const std::exception& e)
        {
            AbortOffscreenShot(std::string("offscreen output allocation failed: ") + e.what());
            return;
        }
        fs.offApplied = true;
        if (fs.deterministic)
        {
            BeginDeterministicHistory();   // DF-W1-R1B-03
            Sub<PlayState>().deterministicFramesLeft = fs.offSettle;
            Sub<PlayState>().deterministicCapture    = true;
        }
        else
        {
            fs.offFramesLeft = 2;   // 切替直後の 1 枚は履歴が無いので、2 フレーム描いてから撮る
        }
        return;
    }

    if (!fs.deterministic && fs.offFramesLeft > 0 && --fs.offFramesLeft == 0)
        fs.pending = true;
}

// オフスクリーン撮影を中止する（メモリ不足など）。応答はエラー、状態は元へ（解像度は次フレームに戻る）。
void Application::AbortOffscreenShot(const std::string& why)
{
    Logger::Warn("オフスクリーン撮影を中止しました: {}", why);
    if (Sub<McpIoState>().finalShot.reply.client != 0)
        FailMcp(Sub<McpIoState>().bridge.get(), Sub<McpIoState>().finalShot.reply, McpErr::Internal, why);
    Sub<McpIoState>().finalShot = {};
    Sub<PlayState>().deterministicCapture    = false;
    Sub<PlayState>().deterministicFramesLeft = 0;
}

// ---------------------------------------------------------------------------
// 線形 HDR の記録（RenderPostChain の自動露出と同じ位置から。要求のあるフレームだけ）。
// 失敗しても撮影全体は止めない（PNG は返る）。理由は Finish が応答に載せる。
// ---------------------------------------------------------------------------
bool Application::RecordLinearCapture(ID3D12GraphicsCommandList* cmd, D3D12_GPU_DESCRIPTOR_HANDLE srcSrv, u32 w, u32 h)
{
    auto& fs = Sub<McpIoState>().finalShot;
    fs.linearRecorded = false;
    fs.linearErr.clear();
    try
    {
        if (!m_linearCapture)
        {
            m_linearCapture = std::make_unique<LinearCapturePass>();
            m_linearCapture->Initialize(*m_graphicsDevice, PathResolver::ShaderDirW());
        }
        std::string err;
        if (!m_linearCapture->Record(*m_graphicsDevice, cmd, srcSrv, w, h, err))
        {
            fs.linearErr = err;
            return false;
        }
    }
    catch (const std::exception& e)
    {
        fs.linearErr = e.what();
        return false;
    }
    fs.linearRecorded = true;
    return true;
}

} // namespace dx12e
