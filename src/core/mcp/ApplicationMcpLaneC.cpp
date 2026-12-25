// ===========================================================================
// レーン C の MCP 登録口（W05-01b。EnsureMcpMethodTable() が呼ぶ）。
// 中身は各レーンが書く。Application.h は変えない（W7 まで凍結）。
// Application の private に触れる処理は core/AppAccess.h のレーン C のブロックへ宣言する。
// ===========================================================================
#include "core/ApplicationInternal.h"
#include "core/sub/LightingState.h"
#include "core/mcp/McpRegistrar.h"
#include "core/sub/GpuInstState.h"
#include "core/sub/McpJobState.h"
#include "core/sub/McpIoState.h"
#include "core/sub/PlayState.h"
#include "core/AppAccess.h"
#include "core/FrameStepLogic.h"
#include "core/QualityPresetApply.h"
#include "core/mcp/McpIblShot.h"
#include "renderer/atmosphere/IblRebakePolicy.h"
#include "renderer/QualityPreset.h"
#include "renderer/QualityPresetPlan.h"
#include "renderer/CsmStaticCache.h"        // W2-C5
#include "renderer/EpicCsm.h"               // W2-C6
#include "renderer/ClusterTableLayout.h"
#include "renderer/ClusteredLightCulling.h"
#include "graphics/RenderBackendExt.h"
#include "graphics/BarrierBatch.h"
#include "graphics/GpuMarker.h"
#include "graphics/GpuTimer.h"

#include <chrono>

namespace dx12e
{
namespace
{
nlohmann::json QualityPresetJson(QualityPresetId id)
{
    const QualityPreset& p = GetPreset(id);
    nlohmann::json j = nlohmann::json::object();
    j["preset"]    = p.mcpName;
    j["label"]     = p.label;
    j["hasBudget"] = p.hasBudget;
    if (p.hasBudget)
    {
        j["targetFps"] = p.targetFps;
        j["output"]    = { {"width", p.outW}, {"height", p.outH} };
        j["p95Ms"]     = p.p95Ms;
        j["p99Ms"]     = p.p99Ms;
        j["vfx"]       = { {"emissionMultiplier", p.emissionMultiplier}, {"maxParticles", p.maxParticles} };
    }
    return j;
}

const char* UpscalerName(QualityUpscaler u)
{
    switch (u) { case QualityUpscaler::Off: return "off"; case QualityUpscaler::Taa: return "taa"; case QualityUpscaler::Dlss: return "dlss"; }
    return "off";
}
const char* ColumnName(QualityColumn c)
{
    switch (c) { case QualityColumn::Dlss: return "dlss"; case QualityColumn::Taau: return "taau"; case QualityColumn::TaaNative: return "taaNative"; default: break; }
    return "";
}

// 今の caps で入る構成（縮退つき）。get / set の両方が返す。
nlohmann::json QualityPlanJson(const QualityPlan& p, bool matchesScene)
{
    nlohmann::json j = nlohmann::json::object();
    j["caps"]        = { {"dxr", p.caps.dxr}, {"dlss", p.caps.dlss} };
    j["upscaler"]    = UpscalerName(p.upscaler);
    if (p.upscaler == QualityUpscaler::Dlss) j["dlssQuality"] = upscale::QualityName(upscale::ClampQuality(p.dlssQuality));
    j["shadingRevision"] = p.shadingRevision;
    if (p.keepShadingRevision) j["keepShadingRevision"] = true;   // W2-C6: High はシーンの値を保つ（他のプリセットは従来の返り値のまま）
    j["shadows"]     = { {"pcss", p.pcss}, {"dynamicCsm", p.epicDynamicCsm}, {"rtSun", p.rtShadow}, {"contact", p.contactShadow} };
    if (p.staticCacheMode != 0) j["shadows"]["staticCacheMode"] = p.staticCacheMode;   // W2-C6: 0 のプリセットは従来の返り値のまま
    j["gi"]          = { {"ddgi", p.ddgi}, {"ssgi", p.ssgi}, {"ssao", p.ssao} };
    if (p.ssilvb) j["gi"]["ssilvb"] = { {"sliceCount", p.lvbSlices}, {"sliceSteps", p.lvbSteps} };   // 使わないプリセットは従来の返り値のまま
    j["reflections"] = { {"ssr", p.ssr}, {"rt", p.rtReflect}, {"rtHalfRes", p.rtReflectHalfRes} };
    if (p.setRenderScale) j["renderScale"] = p.renderScale;
    const QualityPreset& pre = GetPreset(p.id);
    if (pre.hasBudget)
    {
        // 合否の列: DLSS があれば dlss（W1 の合否）。無ければ taaNative（記録のみ）。
        j["budgetColumn"] = ColumnName(p.column);
        j["budgetGated"]  = qualityplan::IsGated(pre, p.column);
        j["budgetTotalMs"] = pre.Column(p.column).totalMs;
        j["vram"] = { {"capGb", pre.hasVramCap ? nlohmann::json(pre.vramCapGb) : nlohmann::json(nullptr)},
                      {"marginGb", pre.vramMarginGb}, {"precheckGb", pre.vramPrecheckGb} };
    }
    nlohmann::json deg = nlohmann::json::array();
    for (u8 i = 0; i < p.degradeCount; ++i) deg.push_back({ {"row", p.degrades[i].row}, {"text", p.degrades[i].text} });
    j["degrades"]     = deg;
    j["matchesScene"] = matchesScene;   // false = 選んだ後にシーンの設定を手で変えた（または別のシーンを開いた）
    return j;
}

// 「自動」の状態（段・理由・掛けている調整）。選んでいなくても、選んだらどの段になるかを返す。
//   自動のとき preset は "auto"、basePreset が段の土台（perf_gate などが読んだ値をそのまま set へ戻せるように）。
void AddQualityAutoJson(nlohmann::json& j, const Application& app)
{
    const bool on = IsQualityAuto(app);
    const QualityAutoDecision d = CurrentQualityAuto(app);
    const QualityAutoTier& t = GetQualityAutoTiers()[d.tier];
    j["basePreset"] = j["preset"];
    if (on) { j["preset"] = "auto"; j["label"] = "自動"; }
    const QualityTuning q = t.tune, none;
    nlohmann::json tune = nlohmann::json::object();
    if (q.rtReflectMaxRoughness != none.rtReflectMaxRoughness) tune["rtReflectMaxRoughness"] = q.rtReflectMaxRoughness;
    if (q.rtReflectHalfRes)                                    tune["rtReflectHalfRes"]      = true;
    if (q.ddgiBudgetMs != none.ddgiBudgetMs)                   tune["ddgiBudgetMs"]          = q.ddgiBudgetMs;
    if (q.fogSlices != none.fogSlices)                         tune["fogSlices"]             = q.fogSlices;
    if (q.cloudSteps != none.cloudSteps)                       tune["cloudSteps"]            = q.cloudSteps;
    if (q.dlssQuality != none.dlssQuality)                     tune["dlssQuality"]           = upscale::QualityName(upscale::ClampQuality(q.dlssQuality));
    if (q.rtReflectFullRes)                                    tune["rtReflectFullRes"]      = true;
    if (q.ddgiBudgetMinMs != none.ddgiBudgetMinMs)             tune["ddgiBudgetMinMs"]       = q.ddgiBudgetMinMs;
    if (q.fogSlicesMin != none.fogSlicesMin)                   tune["fogSlicesMin"]          = q.fogSlicesMin;
    if (q.cloudStepsMin != none.cloudStepsMin)                 tune["cloudStepsMin"]         = q.cloudStepsMin;
    if (q.dlaaMaxPixels != none.dlaaMaxPixels)                 tune["dlaaMaxPixels"]         = q.dlaaMaxPixels;
    if (q.dlssQualityMin != none.dlssQualityMin)               tune["dlssQualityMin"]        = upscale::QualityName(upscale::ClampQuality(q.dlssQualityMin));
    j["auto"] = { {"enabled", on}, {"tier", t.id}, {"label", t.label}, {"basePreset", GetPreset(t.base).mcpName}, {"reason", d.reason},
                  {"score", std::round(d.score * 10.0f) / 10.0f}, {"knownGpu", d.known}, {"laptop", d.laptop}, {"tune", tune} };
}

// FU-E-24: freeze_time が立てた状態の記録（Application.h は凍結なので、この TU に持つ。エンジンは 1 つ）。
// 状態の持ち主はここ 1 か所（FrameStepLogic.h の FreezeModel）。m_deterministicCapture / paused は
// FreezeApply が毎フレームこの約束に合わせる（撮影の中断・Play/Stop・MCP 切断の後始末もここへ集約）。
FreezeModel g_freeze;
std::chrono::steady_clock::time_point g_lastConnected{};   // 値初期化（動的初期化を増やさない）。freeze_time / frame_step の呼び出しと接続中に更新する
} // namespace

bool AppAccess::TimeFrozen(const Application& app)
{
    return g_freeze.WantPin() && app.Sub<PlayState>().deterministicCapture;
}

bool AppAccess::FreezePinsRender(const Application&)
{
    return g_freeze.WantPin();
}

void AppAccess::FreezeApply(Application& app, bool restartHistory, bool releasedNow)
{
    if (!g_freeze.frozen && !g_freeze.ownsCapture && !releasedNow) return;   // 何も張っていない（通常はここで抜ける）
    const auto now = std::chrono::steady_clock::now();
    const bool connected = !app.Sub<McpIoState>().bridge || app.Sub<McpIoState>().bridge->ClientCount() > 0;
    if (connected) g_lastConnected = now;

    FreezeView v;
    v.captureOn       = app.Sub<PlayState>().deterministicCapture;
    v.shotInFlight    = app.Sub<McpIoState>().finalShot.reply.client != 0 || app.Sub<McpIoState>().finalShot.pending || app.Sub<McpIoState>().finalShot.captured   // ★deterministic / wantSceneRt は撮影後も残る印なので見ない（reply.client が撮影中の印）
                        || app.Sub<McpJobState>().perceive != nullptr || app.Sub<PlayState>().deterministicFramesLeft > 0;
    v.playing         = app.m_engineMode == Application::EngineMode::Playing && !app.m_isGameMode;
    v.paused          = app.m_editorCtx && app.m_editorCtx->paused;
    v.stepping        = app.Sub<McpIoState>().stepFramesLeft > 0 || app.Sub<McpIoState>().stepReply.client != 0;
    v.disconnectedSec = std::chrono::duration<double>(now - g_lastConnected).count();

    const FreezePlan p = PlanFreeze(g_freeze, v, restartHistory, releasedNow);
    if (p.releaseFreeze)
    {
        g_freeze.frozen = false;
        Logger::Info("freeze_time: MCP が {} 秒切れていたので凍結を解いた", kFreezeLeaseSec);
    }
    if (p.invalidateHistory) app.InvalidateTemporalHistory();   // 固定を張る前に履歴を捨て、固定ジッタで収束させ直す
    if (p.setCapture)
    {
        app.Sub<PlayState>().deterministicCapture = p.captureValue;
        g_freeze.ownsCapture       = p.captureValue;
    }
    if (p.setPaused && app.m_editorCtx) app.m_editorCtx->paused = p.pausedValue;
}

void AppAccess::FreezeTick(Application& app)
{
    FreezeApply(app, false, false);
}

void McpRegistrar::RegisterLaneC(Application& app, McpContext& ctx)
{
    using namespace appdetail;
    AppAccess::RegisterCfMcp(app);   // get_vram_budget / get_rt_stats / get・set_frame_latency（定義は下の lane-C:cf。呼び出しが抜けていて unknown method になっていた）
    // W1-C7: 品質プリセット。set は計画をシーンの設定へ書く（Undo は呼び出し 1 回分）。get は今の構成と縮退を返す。
    app.McpDefine("get_quality_preset", "", MCP_REG_HANDLER
        {
            resp["ok"]     = true;
            resp["result"] = QualityPresetJson(GetQualityPreset(app));
            AddQualityAutoJson(resp["result"], app);
            resp["result"]["plan"] = QualityPlanJson(CurrentQualityPlan(app), QualityMatchesScene(app));
        });
    app.McpDefine("set_quality_preset", "preset:string", MCP_REG_HANDLER
        {
            const std::string name = params.value("preset", std::string());
            QualityPresetId id{};
            const bool wantAuto = name == "auto";
            if (!wantAuto && !ParseQualityPreset(name.c_str(), id))
                throw McpError(McpErr::InvalidParam, "preset は auto | low | medium | high | epic | cinematic",
                               "例: preset:'epic'");
            if (!(wantAuto ? SetQualityAuto(app, /*recordUndo*/ true) : SetQualityPreset(app, id, /*recordUndo*/ true)))
                throw McpError(McpErr::Internal, "品質プリセットを設定できなかった", "もう一度試す");
            resp["ok"]     = true;
            resp["result"] = QualityPresetJson(GetQualityPreset(app));
            AddQualityAutoJson(resp["result"], app);
            resp["result"]["applied"] = true;
            resp["result"]["plan"]    = QualityPlanJson(CurrentQualityPlan(app), QualityMatchesScene(app));
            resp["result"]["note"]    = "シーンの設定へ反映した（Undo 1 回分）。アップスケーラ・解像度は次のフレームから";
        });

    // ---- FU-E-24: 時間を止めて 1 フレームずつ進める口（NB3 の「静止した 8 フレーム」を決定論で撮るため）----
    //   step_frames は「N フレーム待つだけ」で、応答を待つ間も時間は流れる（deterministic:true + hold も Play 中のシミュだけ）。
    //   freeze_time   … 時間依存を止める: Play 中のシミュ（EditorContext::paused）と、描画の時間依存
    //                   （決定論キャプチャと同じ固定: totalTime・TAA ジッタ・フォグ/SSGI の位相・パーティクルの dt・大気/雲）。
    //   frame_step    … 凍結したまま N フレーム（固定 dt）だけ進めて、また止める。凍結していなければ自動で凍結する。
    //   ★screenshot_final {deterministic:true} は撮影の後に決定論キャプチャを解除する。解除されたら freeze_time の応答が
    //     frozen:false（renderPinned:false）で知らせる。frame_step は毎回張り直す。
    static const auto freezeInfo = [](Application& app) {
        nlohmann::json j = nlohmann::json::object();
        const bool simHeld = app.m_editorCtx && app.m_editorCtx->paused && app.m_engineMode == Application::EngineMode::Playing
                             && !app.m_isGameMode;
        j["frozen"]       = g_freeze.frozen;
        j["renderPinned"] = app.Sub<PlayState>().deterministicCapture && g_freeze.WantPin();
        j["pinRender"]    = g_freeze.pinRender;
        j["simHeld"]      = simHeld;
        j["mode"]         = app.m_engineMode == Application::EngineMode::Playing ? "Playing" : "Editor";
        return j;
    };
    // 凍結する（張り直す）。実行中の撮影と衝突させない。
    static const auto engageFreeze = [](Application& app, bool pinRender) {
        if (app.Sub<McpIoState>().finalShot.reply.client != 0 || app.Sub<McpJobState>().perceive != nullptr)
            throw McpError(McpErr::ModeConflict, "撮影（screenshot_final / perceive）の最中は凍結を変えられない",
                           "撮影の応答を待ってから呼ぶ");
        g_freeze.frozen    = true;
        g_freeze.pinRender = pinRender;
        AppAccess::FreezeApply(app, /*restartHistory*/ true, /*releasedNow*/ false);
    };
    app.McpDefine("freeze_time", "frozen:bool,pinRender:bool", MCP_REG_HANDLER
        {
            g_lastConnected = std::chrono::steady_clock::now();   // 最後の呼び出しからリースを数える（接続を毎回切る fleet でも保つ）
            // 引数なしは状態の読み取り。frozen:true で止める（既定）/ false で解除。
            if (!params.contains("frozen") && !params.contains("pinRender"))
            {
                resp["ok"]     = true;
                resp["result"] = freezeInfo(app);
                return;
            }
            if (app.Sub<McpIoState>().stepReply.client != 0)
                throw McpError(McpErr::ModeConflict, "step_frames / frame_step の応答待ちの間は凍結を変えられない",
                               "応答を待ってから呼ぶ");
            const bool freeze = params.value("frozen", true);
            if (freeze)
            {
                engageFreeze(app, params.value("pinRender", true));
            }
            else
            {
                if (app.Sub<McpIoState>().finalShot.reply.client != 0 || app.Sub<McpJobState>().perceive != nullptr)
                    throw McpError(McpErr::ModeConflict, "撮影の最中は凍結を解除できない", "撮影の応答を待ってから呼ぶ");
                g_freeze.frozen = false;
                AppAccess::FreezeApply(app, /*restartHistory*/ false, /*releasedNow*/ true);   // 固定と paused を戻す
            }
            resp["ok"]     = true;
            resp["result"] = freezeInfo(app);
            resp["result"]["note"] = freeze
                ? "止めた。frame_step で 1 フレームずつ進める（描画を固定している間の撮影は常に決定論経路）。解除は frozen:false"
                : "解除した。時間は実時間で流れる";
        });
    app.McpDefine("frame_step", "frames:int,dt:number,pinRender:bool", MCP_REG_HANDLER
        {
            g_lastConnected = std::chrono::steady_clock::now();
            if (app.Sub<McpIoState>().stepReply.client != 0)
                throw McpError(McpErr::ModeConflict, "a step is already pending; retry shortly",
                               "前の step_frames / frame_step の応答を待ってから呼ぶ");
            const FrameStepRequest req = ParseFrameStepRequest(params.value("frames", 1), params.contains("dt"),
                                                               params.value("dt", 1.0 / 60.0));
            if (!req.ok) throw McpError(McpErr::InvalidParam, req.error, "dt は 1/60 = 0.016667 が既定");
            // 凍結していない / 解除されていたら張り直す（途中で screenshot_final が決定論キャプチャを解いた場合など）。
            engageFreeze(app, params.value("pinRender", g_freeze.frozen ? g_freeze.pinRender : true));
            // ここから N フレームだけ進める（step_frames の deterministic + hold と同じ機構。終わると Application が止め直す）。
            if (app.m_editorCtx) app.m_editorCtx->paused = false;
            app.Sub<McpIoState>().stepHold = true;
            app.m_gameClock.SetFixedDelta(req.dt);
            app.Sub<McpIoState>().stepFixedDt         = true;
            app.Sub<McpIoState>().stepFramesLeft      = req.frames;
            app.Sub<McpIoState>().stepFramesRequested = req.frames;
            app.Sub<McpIoState>().stepExtra           = { {"frozen", true}, {"renderPinned", app.Sub<PlayState>().deterministicCapture && g_freeze.WantPin()},
                                         {"api", "frame_step"},
                                         {"note", g_freeze.pinRender
                                             ? "描画の時間は固定（Editor では絵は変わらない）。dt が効くのは Play 中のシミュだけ"
                                             : "描画の時間は固定していない"} };
            app.Sub<McpIoState>().stepReply = deferred;
            isDeferred     = true;
        });
}

// ---------------------------------------------------------------------------
// W1-FU-E-30: screenshot / screenshot_final の IBL 待ちの応答欄（McpIblShot.h）。
// ---------------------------------------------------------------------------
namespace mcpibl
{
namespace
{
struct ShotState
{
    bool requested = false;   // waitIblRebake:true で頼まれた
    int  waitFrames = 0;      // 依頼時点で足した待ちフレーム数（0 = 待つ必要が無かった）
};
ShotState g_shot;
} // namespace

void Arm(bool requested, int waitFrames)
{
    g_shot.requested  = requested;
    g_shot.waitFrames = waitFrames;
}

void Append(Application& app, nlohmann::json& reply)
{
    const ShotState st = g_shot;
    g_shot = {};
    // 撮影が終わった今、焼き直しがまだ残っているか（待ったのに未了のまま = IBL が古い絵）を取り直す。
    const bool pendingAtCapture = st.requested && AppAccess::IblRebakeWaitFrames(app) > 0;
    reply["iblRebakePending"]          = st.waitFrames > 0;
    reply["iblWaitFrames"]             = st.waitFrames;
    reply["iblRebakePendingAtCapture"] = pendingAtCapture;
    const std::string prefix = atmosphere::IblShotNote(st.requested, st.waitFrames, pendingAtCapture);
    if (!prefix.empty())
    {
        const std::string old = reply.value("note", std::string());
        reply["note"] = prefix + old;
    }
}
} // namespace mcpibl

// ---- W2-C1: W2 の口の空の定義（本体は後の項目が入れる。空の間は何も記録せず、perf_stats の返り値も 1 バイトも変わらない）----
// C5: 静的 CSM 層。
//   Tick（フレーム外）: staticCacheMode / 解像度に合わせて層を作る・捨てる。D16 の動的 CSM の PSO（W1-C6 の Epic 構成）が使える間だけ作る。
//   Record（フレーム内）: 描き直す片を CsmStaticCache が決め、ここが RenderDepthOnlyScene で描く。静的層を書くのはこの 2 か所だけ。
namespace
{
// slot11 の t49 を、全フレームのテーブルへ書く（res = null なら HLSL の宣言と同じ型のヌル SRV に戻す）。
// 呼ぶ側は GPU が止まっている（WaitIdle の後）こと。作成時と解放時だけ。毎フレーム録画の途中では書かない（静的な記述子のテーブルの規則）。
void WriteCsmStaticT49(ClusteredLightCulling* cl, DescriptorHeap* heap, ID3D12Device* dev, ID3D12Resource* res)
{
    if (!cl || !cl->IsReady() || !heap || !dev) return;
    constexpr u32 off = ClusterTableOffsetOf(49);
    for (u32 f = 0; f < ClusteredLightCulling::kFrameCount; ++f)
    {
        const u32 block = cl->GetSrvTableIndex(f);
        if (block == DescriptorHeap::kInvalidIndex) continue;
        const D3D12_CPU_DESCRIPTOR_HANDLE dst = heap->GetCpuHandle(block + off);
        if (!res) { ClusteredLightCulling::WriteDummySrv(dev, ClusterDummyKindAt(off), dst); continue; }
        D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
        sv.Format = DXGI_FORMAT_R16_UNORM;
        sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
        sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        sv.Texture2DArray.MipLevels = 1;
        sv.Texture2DArray.ArraySize = csmcache::kCascades;
        dev->CreateShaderResourceView(res, &sv, dst);
    }
}
bool g_csmT49Written = false;   // t49 が実体を指している間 true
}

void AppAccess::CsmStaticCacheTick(Application& app)
{
    if (!app.m_scene || !app.m_graphicsDevice || !app.m_srvHeap || !app.m_commandQueue) return;
    CsmStaticCache* cache = (app.m_backendExt && app.m_backendExt->csmCache) ? app.m_backendExt->csmCache.get() : nullptr;
    const auto writeT49 = [&app](ID3D12Resource* r)
    {
        WriteCsmStaticT49(app.Sub<LightingState>().clusteredLighting.get(), app.m_srvHeap.get(), app.m_graphicsDevice->GetDevice(), r);
    };
    const ShadowPcssSettings& pc = app.m_scene->GetShadowPcssSettings();
    const bool epicOk = app.m_backendExt && app.m_backendExt->epicCsm.active && app.m_backendExt->epicCsm.psosValid;
    const u32 wantMode = (pc.staticCacheMode != 0 && epicOk && app.m_scene->GetShadowsEnabled()) ? pc.staticCacheMode : 0u;
    const u32 wantRes  = csmcache::EffectiveRes(wantMode, pc.staticCacheRes);
    if (wantMode == 0)
    {
        if (cache && cache->Created())
        {
            app.m_commandQueue->WaitIdle();
            writeT49(nullptr);   // 解放の前にヌルへ戻す（解放済みのリソースを指す記述子を残さない）
            g_csmT49Written = false;
            cache->Release(app.m_srvHeap.get());
            Logger::Info("CSM 静的層: 解放");
        }
        return;   // 既定（mode 0 かつ未作成）はここで何もしない
    }
    if (cache && cache->Created() && cache->Mode() == wantMode && cache->Res() == wantRes)
    {
        // クラスタのテーブルが後から用意された場合の取りこぼし
        if (!g_csmT49Written && app.Sub<LightingState>().clusteredLighting && app.Sub<LightingState>().clusteredLighting->IsReady())
        {
            app.m_commandQueue->WaitIdle();
            writeT49(cache->Resource());
            g_csmT49Written = true;
        }
        return;
    }
    app.m_commandQueue->WaitIdle();   // 差し替える前に、前のフレームが読み終わっていること
    if (g_csmT49Written) { writeT49(nullptr); g_csmT49Written = false; }   // 作り直す前にヌルへ戻す
    if (!app.m_backendExt->csmCache) app.m_backendExt->csmCache.reset(new CsmStaticCache());
    if (app.m_backendExt->csmCache->Create(app.m_graphicsDevice->GetDevice(), app.m_srvHeap.get(), wantMode, wantRes) &&
        app.Sub<LightingState>().clusteredLighting && app.Sub<LightingState>().clusteredLighting->IsReady())
    {
        writeT49(app.m_backendExt->csmCache->Resource());
        g_csmT49Written = true;
    }
}

namespace
{
u64 Fnv(u64 h, const void* p, size_t n)
{
    const auto* b = static_cast<const unsigned char*>(p);
    for (size_t i = 0; i < n; ++i) { h ^= b[i]; h *= 1099511628211ull; }
    return h;
}
}

void AppAccess::CsmStaticCacheRecord(Application& app, ID3D12GraphicsCommandList* cmd, u32 frameIndex, const DirectX::XMFLOAT3& lightDir,
                                     const DirectX::XMFLOAT4X4& view, const DirectX::XMFLOAT3& camPos, f32 camNear)
{
    using namespace DirectX;
    CsmStaticCache* cache = (app.m_backendExt && app.m_backendExt->csmCache) ? app.m_backendExt->csmCache.get() : nullptr;
    if (!cache || !cache->Created() || !app.m_scene) return;
    EpicCsmState& epic = app.m_backendExt->epicCsm;
    if (!epic.active || !epic.psosValid || !epic.stat) return;

    static u32 s_frame = 0;
    const u32 frame = ++s_frame;
    const ShadowPcssSettings& pc = app.m_scene->GetShadowPcssSettings();
    const bool sunContinuous = app.m_scene->GetAtmosphereSettings().sunMode == 1;
    cache->BeginFrame(frame, app.m_sceneGeneration, lightDir, sunContinuous, camPos, pc.staticCacheDebugFreeze);

    // 各動的カスケードの球（中心 = カメラ軸上の区間の中央、半径 = ComputeCascades の値）
    const XMFLOAT3 fwd{view._13, view._23, view._33};
    f32 prevFar = camNear;
    for (u32 c = 0; c < csmcache::kCascades; ++c)
    {
        const f32 farD = app.m_cascadeSplitsView[c];
        if (app.m_cascadeRadius[c] > 0.0f && farD < 1e8f)
        {
            const f32 mid = 0.5f * (prevFar + farD);
            cache->SetCascade(c, {camPos.x + fwd.x * mid, camPos.y + fwd.y * mid, camPos.z + fwd.z * mid}, app.m_cascadeRadius[c]);
        }
        prevFar = farD;
    }

    // 描画物 → 静的層の候補（静的な不透明・スキンドでない・動いていない）
    static std::vector<CsmStaticCache::ItemIn> items;
    static std::vector<u8> flags;
    items.resize(app.m_drawItems.size());
    for (size_t i = 0; i < app.m_drawItems.size(); ++i)
    {
        const DrawItem& d = app.m_drawItems[i];
        CsmStaticCache::ItemIn& o = items[i];
        o.eligible = d.renderer && d.renderer->castShadows && d.alphaClass != 2u && !d.vg && !d.hasNodeAnim && !d.rtDynamic
                  && IsRaytracedItem(d, /*skinnedInTlas*/ false);
        if (!o.eligible) { o.key = 0; continue; }
        u64 k = Fnv(1469598103934665603ull, &d.e, sizeof(d.e));
        k = Fnv(k, &d.guid, sizeof(d.guid));
        k = Fnv(k, &d.instanceIndex, sizeof(d.instanceIndex));
        o.key = k;
        o.worldHash = Fnv(1469598103934665603ull, &d.world, sizeof(d.world));
        o.center = d.center; o.radius = d.radius;
    }
    // GPU インスタンス群（境界が分からない）: 内容が変わったら静的層を作り直す
    //   moved は「前フレームから」だけなので、更新が描画より遅い群で true / false が交互になる。個々の物と同じ 120 フレームの
    //   ヒステリシス（CsmStaticCache::UpdateGroups）を通し、静的な群の集合が変わったときだけ全面を作り直す。
    static std::vector<CsmStaticCache::GroupIn> groupsIn;
    static std::vector<u8> groupFlags;
    groupsIn.resize(app.Sub<GpuInstState>().frame.size());
    for (size_t i = 0; i < app.Sub<GpuInstState>().frame.size(); ++i)
    {
        const GpuInstFrameGroup& g = app.Sub<GpuInstState>().frame[i];
        CsmStaticCache::GroupIn& o = groupsIn[i];
        o.key = Fnv(Fnv(1469598103934665603ull, &g.e, sizeof(g.e)), &g.guid, sizeof(g.guid));
        u64 h = Fnv(1469598103934665603ull, &g.guid, sizeof(g.guid));
        h = Fnv(h, &g.count, sizeof(g.count));
        h = Fnv(h, &g.groupWorld, sizeof(g.groupWorld));
        const void* sp = g.set.get();
        o.contentHash = Fnv(h, &sp, sizeof(sp));
        o.moved = g.moved;
    }
    const bool groupChanged = cache->UpdateGroups(frame, groupsIn, groupFlags);
    cache->UpdateItems(frame, items, flags, groupChanged);

    static std::vector<CsmStaticCache::Work> work;
    cache->CollectWork(frame, work);
    D3D12_GPU_DESCRIPTOR_HANDLE srvGpu{};
    if (cache->SrvIndex() != 0xFFFFFFFFu) srvGpu = app.m_srvHeap->GetGpuHandle(cache->SrvIndex());

    if (!work.empty())
    {
        GpuMarker::Begin(cmd, app.m_gpuTimer.get(), GpuTimer::ShadowCsm);   // 静的層の描き直しは ShadowCsm の葉に入れる（新しいスコープは作らない）
        app.m_commandList->SetDescriptorHeap(app.m_srvHeap->GetHeap());
        app.m_commandList->SetRootSignature(*app.m_rootSignature);
        app.m_commandList->TransitionResource(cache->Resource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_DEPTH_WRITE);
        const Application::DepthMaskPsos maskPsos{epic.maskStat.get(), epic.maskInst.get(), epic.maskSkin.get()};
        const u32 res = cache->Res();
        const u32 drawsBefore = app.m_statDraws;
        auto* savedBucket = app.m_passBucket;
        app.m_passBucket = &app.m_passShadow;
        for (const CsmStaticCache::Work& w : work)
        {
            D3D12_VIEWPORT vp{};
            vp.Width = static_cast<f32>(res); vp.Height = static_cast<f32>(res); vp.MaxDepth = 1.0f;
            const D3D12_RECT rc{static_cast<LONG>(w.piece.px.x0), static_cast<LONG>(w.piece.px.y0), static_cast<LONG>(w.piece.px.x1), static_cast<LONG>(w.piece.px.y1)};
            cmd->RSSetViewports(1, &vp);
            cmd->RSSetScissorRects(1, &rc);
            const D3D12_CPU_DESCRIPTOR_HANDLE dsv = cache->Dsv(w.cascade);
            cmd->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 1, &rc);   // 片の矩形だけ消す（帯の外の深度は壊さない）
            cmd->OMSetRenderTargets(0, nullptr, FALSE, &dsv);
            auto& ov = cache->Override();
            ov.filter = CsmStaticCache::PassOverride::Filter::StaticOnly;
            ov.hasCull = true;
            ov.cullViewProj = w.cullViewProj;
            app.RenderDepthOnlyScene(XMLoadFloat4x4(&w.viewProj), *epic.stat, *epic.skin, /*updateSkinning*/ false, frameIndex, /*lodBias*/ 1,
                                     epic.inst.get(), /*prepass*/ nullptr, /*skipRtCovered*/ false, w.texel, &maskPsos);
            ov = CsmStaticCache::PassOverride{};
        }
        app.m_passBucket = savedBucket;
        cache->MutableStats().lastFrameStaticDraws = app.m_statDraws - drawsBefore;
        app.m_commandList->TransitionResource(cache->Resource(), D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        GpuMarker::End(cmd, app.m_gpuTimer.get(), GpuTimer::ShadowCsm);
    }
    cache->RefreshView(srvGpu);
    // t49 は作成時 / 解放時に CsmStaticCacheTick が全フレームのテーブルへ書く（録画中のテーブルは書き換えない）
}

nlohmann::json AppAccess::CsmStaticCacheStats(const Application& app)
{
    nlohmann::json j = nlohmann::json::object();
    const CsmStaticCache* c = (app.m_backendExt && app.m_backendExt->csmCache) ? app.m_backendExt->csmCache.get() : nullptr;
    j["active"] = c && c->Created();
    if (!c || !c->Created()) return j;
    const auto& s = c->GetStats();
    j["mode"] = c->Mode();
    j["res"] = c->Res();
    j["bytes"] = c->Bytes();
    // W2-C6: 影の VRAM の合計（動的 CSM + 静的層）。High（2048 D16 x3 + 4096 D16 x3）= 120MiB が目標（旧経路 64MiB）。
    const bool epicOn = app.m_backendExt && app.m_backendExt->epicCsm.active;
    j["dynamicBytes"] = epiccsm::MapBytes(epicOn, app.m_shadowMapSize);
    j["totalShadowBytes"] = epiccsm::MapBytes(epicOn, app.m_shadowMapSize) + c->Bytes();
    j["validMask"] = c->ValidMask();
    j["fullRedraws"] = s.fullRedraws;
    j["stripUpdates"] = s.stripUpdates;
    j["dirtyUpdates"] = s.dirtyUpdates;
    j["bandTexels"] = s.bandTexels;       // 帯・矩形で描き直した画素の累計
    j["staticItems"] = s.staticItems;
    j["eligibleItems"] = s.eligibleItems;
    j["lastFramePieces"] = s.lastFramePieces;
    j["lastFrameTexels"] = s.lastFrameTexels;
    j["lastFrameStaticDraws"] = s.lastFrameStaticDraws;
    j["rollingRefreshes"] = s.rollingRefreshes;
    j["lastInvalidate"] = csmcache::InvalidateName(s.lastInvalidate);
    nlohmann::json inv = nlohmann::json::object();
    for (size_t i = 1; i < static_cast<size_t>(csmcache::Invalidate::Count); ++i)
        inv[csmcache::InvalidateName(static_cast<csmcache::Invalidate>(i))] = s.invalidations[i];
    j["invalidations"] = inv;
    nlohmann::json cas = nlohmann::json::array();
    for (u32 k = 0; k < csmcache::kCascades; ++k)
        cas.push_back({{"valid", c->CascadeValid(k)}, {"originX", c->Origin(k).x}, {"originY", c->Origin(k).y}, {"texelMeters", c->Texel(k)}});
    j["cascades"] = cas;
    return j;
}
// perf_stats に C / CF の欄を足す口（ApplicationMcpEditor.cpp の perf_stats の本体の末尾から呼ぶ）。
static void CfAppendPerfStats(nlohmann::json& out);   // 定義は lane-C:cf（W2-CF2）
void AppAccess::AppendPerfStatsLaneC(Application& app, nlohmann::json& out)
{
    AppAccess::AppendPerfStatsCf(app, out);   // W2-CF1（CF の 1 行）: psoCache の欄（定義は ApplicationPipeline.cpp の lane-C:cf）
    CfAppendPerfStats(out);
}

// W2-C1b: 今フレーム TAAU で描くか（Application::DlssWanted の TAAU 版）。TAAU を選んでいない既定では最初の比較で false を返す。
//   TaaPass が TAAU の解決を持つまでは TaauResolveCapable が false なので、TAAU を選んでも従来の TAA のまま（内部解像度も変わらない）。
bool AppAccess::TaauWanted(const Application& app)
{
    if (!app.m_scene || app.Sub<McpIoState>().finalShot.AccumWanted()) return false;   // 時間をかけて描く撮影は、出力と同じ解像度で描いて平均する
    const TaaSettings& t = app.m_scene->GetTaaSettings();
    if (!t.enabled || (t.upscaler != static_cast<int>(upscale::Kind::Taau) && !DrsResolvesByTaau())) return false;   // 頼まれていない（動的解像度の間は TAAU で解く）
    if (!TaauResolveCapable(app)) return false;
    if (!app.m_taaPass || !app.m_taaPass->IsReady() || !app.m_velocityPSO || !app.m_velocityPSOSkinned) return false;
    if ((app.m_editorCtx && app.m_editorCtx->view2D) || !app.m_camera || app.m_camera->IsOrthographic()) return false;
    return true;
}

// W2-A5: EditorGridOverlayActive の本体は mcp/ApplicationMcpLaneA.cpp（lane-A:av）へ移した（C1b の仮の定義はここから消した）。

// ==== lane-C:cf begin ====
// CF（W2 の副レーン）の MCP / AppAccess の定義はここへ足す（lane-C の外・兄弟。入れ子にしない）。
// W2-CF2: perf_stats の barrierCalls / barriers（BarrierBatch の累計。Owner 別。2 点の差で 1 フレームあたりを出す）。
static void CfAppendPerfStats(nlohmann::json& out)
{
    nlohmann::json bb = nlohmann::json::object();
    bb["forceLegacy"] = BarrierBatch::ForceLegacyGlobal();
    const struct { const char* name; BarrierBatch::Owner o; } rows[] = {
        {"vg", BarrierBatch::Owner::Vg}, {"instanceGpu", BarrierBatch::Owner::InstanceGpu}, {"other", BarrierBatch::Owner::Other}};
    u64 calls = 0, bars = 0;
    for (const auto& r : rows)
    {
        const BarrierBatch::Stats s = BarrierBatch::GetStats(r.o);
        bb[r.name] = {{"barrierCalls", s.calls}, {"barriers", s.barriers}};
        calls += s.calls;
        bars += s.barriers;
    }
    out["barrierCalls"] = calls;
    out["barriers"] = bars;
    out["barrierBatch"] = bb;
}
// C1 の空の定義（本体は CF の項目が入れる）。
// C4: 波面方式の画面空間影（RT の画面パスの直後に C1b の RQ-C17 が呼ぶ）。
// W2-C4: AppAccess::ScreenSpaceShadowRun の本体は core/ApplicationScreenShadow.cpp（C の所有ファイルへ include を足さないため、ここには置かない）。
// W2-CF3: 本体は graphics/VramBudget.cpp（C の所有ファイルへ include を足さないため、ここは宣言だけ）。
nlohmann::json VramBudgetReport();
// W2-CF5: get/set_frame_latency の返り値（waitable swapchain の最大遅延 N と、待ち / Present の統計）。
static nlohmann::json FrameLatencyJson(const SwapChain* sc)
{
    nlohmann::json j = nlohmann::json::object();
    if (!sc) { j["available"] = false; return j; }
    const FrameLatencyStats& st = sc->LatencyStats();
    j["available"]     = true;
    j["waitable"]      = sc->IsWaitable();
    j["n"]             = sc->GetFrameLatency();
    j["min"]           = kFrameLatencyMin;
    j["max"]           = kFrameLatencyMax;
    j["default"]       = kFrameLatencyDefault;
    j["waitTimeoutMs"] = kFrameLatencyWaitTimeoutMs;
    j["occluded"]      = sc->Occluded();
    j["wait"] = { {"count", st.waits}, {"timeouts", st.timeouts}, {"polled", st.polled},
                  {"skippedUnpaired", st.skippedUnpaired}, {"skippedLost", st.skippedLost},
                  {"lastUs", st.lastWaitUs}, {"avgUs", st.AvgWaitUs()}, {"maxUs", st.maxWaitUs} };
    j["present"] = { {"count", st.presents}, {"occluded", st.occludedPresents},
                     {"lastUs", st.lastPresentUs}, {"avgUs", st.AvgPresentUs()},
                     {"inputToPresentLastUs", st.lastInputToPresentUs}, {"inputToPresentAvgUs", st.AvgInputToPresentUs()},
                     {"inputToPresentSamples", st.inputToPresentSamples} };
    return j;
}

// W2-CF6: get_rt_stats の返り値（レイトレの加速構造のメモリと、静的 BLAS のコンパクションの状況）。
static nlohmann::json RtStatsJson(const RaytracingScene* rt)
{
    nlohmann::json j = nlohmann::json::object();
    if (!rt || !rt->IsInitialized()) { j["available"] = false; return j; }
    const RaytracingScene::Stats& s = rt->GetStats();
    const u64 before = s.blasBytes + s.compactSavedBytes;   // コンパクションが無かった場合の BLAS の合計
    j["available"]    = true;
    j["blasCount"]    = s.blasCount;
    j["blasBytes"]    = s.blasBytes;          // 今の合計（コンパクション後）
    j["blasBytesUncompacted"] = before;       // コンパクション前の合計（blasBytes + 減らした分）
    j["blasTriangles"] = s.blasTriangles;
    j["tlasBytes"]    = s.tlasBytes;
    j["scratchBytes"] = s.scratchBytes;
    j["instanceDescBytes"] = s.instanceDescBytes;
    j["skinnedBlasBytes"]  = s.skinnedBlasBytes;   // スキンドはコンパクションしない（毎フレーム作り直す）
    j["bytesPerTriangle"]  = s.blasTriangles ? static_cast<double>(s.blasBytes) / static_cast<double>(s.blasTriangles) : 0.0;
    j["instances"]    = s.instances;
    j["compaction"] = {
        {"active", s.compactionActive},
        {"compactedBlasCount", s.compactedBlasCount},
        {"pendingBlasCount", s.compactPendingCount},        // COMPACTED_SIZE の読み戻し待ち / コピー待ち
        {"savedBytes", s.compactSavedBytes},
        {"savedPercent", before ? 100.0 * static_cast<double>(s.compactSavedBytes) / static_cast<double>(before) : 0.0},
        {"copiedThisFrame", s.compactedThisFrame},
        {"tlasReuseFrames", s.tlasReuseFrames},
    };
    return j;
}

// W2-CF3: CF の MCP method の登録（RegisterMcpLaneCMethods の末尾から呼ぶ）。
void AppAccess::RegisterCfMcp(Application& app)
{
    // W2-CF6: 加速構造のメモリと静的 BLAS のコンパクションの状況（読み取り専用）。
    app.McpDefine("get_rt_stats", "", [&app](const nlohmann::json&, nlohmann::json& resp, const std::string&,
                                             McpDeferred&, bool&, bool) -> void
        {
            resp["ok"]     = true;
            resp["result"] = RtStatsJson(app.m_rtScene.get());
        });
    app.McpDefine("get_vram_budget", "", [](const nlohmann::json&, nlohmann::json& resp, const std::string&,
                                            McpDeferred&, bool&, bool) -> void
        {
            resp["ok"]     = true;
            resp["result"] = VramBudgetReport();
        });
    // W2-CF5: waitable swapchain の最大フレーム遅延 N（1..3。既定 3）。reset:true で統計を 0 に戻す。
    app.McpDefine("get_frame_latency", "", [&app](const nlohmann::json&, nlohmann::json& resp, const std::string&,
                                                     McpDeferred&, bool&, bool) -> void
        {
            resp["ok"]     = true;
            resp["result"] = FrameLatencyJson(app.m_swapChain.get());
        });
    app.McpDefine("set_frame_latency", "n:int,reset:bool", [&app](const nlohmann::json& params, nlohmann::json& resp, const std::string&,
                                                                     McpDeferred&, bool&, bool) -> void
        {
            if (!app.m_swapChain)
                throw appdetail::McpError(appdetail::McpErr::InvalidParam, "swapchain が無い", "ウィンドウ付きで起動してください");
            if (!params.contains("n") && !params.value("reset", false))
                throw appdetail::McpError(appdetail::McpErr::InvalidParam, "need n (1..3)", "例: n:2（入力から表示までの遅延が減る）/ n:3（既定）");
            if (params.contains("n"))
                app.m_swapChain->SetFrameLatency(static_cast<u32>(appdetail::McpFloatParam(params, "n", static_cast<f32>(kFrameLatencyDefault),
                                                                                static_cast<f32>(kFrameLatencyMin), static_cast<f32>(kFrameLatencyMax))));
            if (params.value("reset", false)) app.m_swapChain->ResetLatencyStats();
            resp["ok"]     = true;
            resp["result"] = FrameLatencyJson(app.m_swapChain.get());
        });
}
// ==== lane-C:cf end ====

} // namespace dx12e
