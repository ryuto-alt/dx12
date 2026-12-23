// ===========================================================================
// 動的解像度（DRS）の Application 側。
//   制御（GPU 時間 → 段階）… renderer/DynamicResolution.h（純関数）
//   RT の差し替え           … graphics/ResolutionLevels.h（段階ごとのテクスチャを同じヒープに重ねる。VRAM は最大の段階 1 組ぶん）
//   ここ                    … 動かす条件・開始時の準備（全段階を 1 度作る）・段階の適用・計測の対応づけ・設定と状態
//
// 出力（ポスト後段）は常に表示解像度。内部解像度の絵は DLSS、使えない / 選んでいないときは TAAU で表示解像度へ解く
// （どちらも履歴が表示解像度なので、内部解像度が変わっても残像も飛びも出ない）。
// 上限の既定は「自動」= OFF のときに使う内部解像度（DLSS は品質モード、TAAU は taauScale、それ以外は render_scale）。
// ON にしても OFF より細かくは描かず、重いときだけ下げる。上限を明示したときだけ、余った時間をその倍率まで画質に回す。
// 既定 OFF。設定は settings.json（drs_enabled / drs_target_ms / drs_min_scale / drs_max_scale）で、シーンには書かない。
// OFF・決定論キャプチャ・オフスクリーン撮影・画面分割・2D / 正射・TAA 無効のときは従来の経路（UpdateRenderResolution）がそのまま動く。
// ===========================================================================
#include "core/ApplicationInternal.h"
#include "core/AppAccess.h"
#include "core/PathTracerHost.h"
#include "core/sub/LoadingState.h"
#include "core/sub/McpIoState.h"
#include "core/sub/PlayState.h"
#include "core/sub/VgState.h"
#include "graphics/DeferredRelease.h"
#include "graphics/ResolutionLevels.h"
#include "renderer/DynamicResolution.h"
#include "renderer/HiZPass.h"
#include "renderer/QualityLimits.h"
#include "renderer/TaauMath.h"

#include <array>
#include <chrono>
#include <string>

namespace dx12e
{
struct AppAccess::DrsImpl
{
    using Clock = std::chrono::steady_clock;
    static constexpr u32 kSlots   = GpuTimer::kFrames;
    static constexpr u32 kHistory = 512;

    struct FrameRec { u64 frame = 0; float gpuMs = 0, scale = 1, intervalMs = 0, fenceMs = 0, applyMs = 0, cpuMs = 0; bool switched = false; };

    struct State
    {
        drs::Params     params;
        bool            loaded = false;
        bool            active = false;
        bool            restart = false;  // 上限 / 下限が変わった = 次の Update で組み直す
        std::string     reason = "OFF";
        drs::Controller ctl;
        std::vector<float> levels;
        std::vector<std::pair<u32, u32>> dims;
        int             level = 0;        // 今の RT の段階
        float           forced = 0.0f;    // 検証用: 0 より大きければ、制御せずこの倍率に一番近い段階へ固定
        u32             outW = 0, outH = 0;
        u32             offW = 0, offH = 0;   // OFF ならこの大きさで描く（上限が自動のときの上限）
        bool            dlss = false;
        upscale::DlssQuality dlssQuality{};   // 開始したときの品質（受け取れる内部解像度の範囲が品質で変わる）
        const void*     passes[7]{};      // 後から作られた機能（遅延初期化）を見つける
        LeveledTexture  depth;
        u32             baseDepthSrv = 0xFFFFFFFFu;
        u32             seenW = 0, seenH = 0;
        int             stable = 0;
        // 計測
        int             slotLevel[kSlots]{};
        FrameRec        slotRec[kSlots]{};
        std::array<FrameRec, kHistory> hist{};
        u64             histCount = 0;
        float           gpuMs = 0.0f, applyMs = 0.0f, maxApplyMs = 0.0f;
        bool            switchedNow = false;
        u64             switches = 0, warmups = 0;
        float           warmupMs = 0.0f;
        Clock::time_point lastFrame{};
        int             lastSlot = -1;    // 直前のフレームの枠（CPU 時間はフレームが終わってから分かる）
    };
    static inline State s;

    static void Load(Application& a)
    {
        drs::Params p;
        p.enabled  = a.PersistGet("drs_enabled", 0.0) != 0.0;
        p.targetMs = static_cast<float>(a.PersistGet("drs_target_ms", p.targetMs));
        p.minScale = static_cast<float>(a.PersistGet("drs_min_scale", p.minScale));
        p.maxScale = static_cast<float>(a.PersistGet("drs_max_scale", p.maxScale));
        s.params = drs::Sanitize(p);
        s.loaded = true;
    }

    // 動かせない理由（空 = 動かせる）
    static std::string Blocked(const Application& a)
    {
        if (!s.params.enabled) return "OFF";
        if (!a.m_scene || !a.m_camera || !a.m_graphicsDevice || !a.m_commandQueue || !a.m_gpuTimer) return "準備中";
        if (a.m_showLauncher || a.m_loading || a.Sub<LoadingState>().sceneLoadJob) return "読み込み中";
        if (a.Sub<PlayState>().deterministicCapture) return "決定論キャプチャ中";
        // オフスクリーン撮影は、出力と同じ大きさならそのまま動かし続ける（画面と同じ絵を撮れる。決定論は上で止めている）
        const auto& fs = a.Sub<McpIoState>().finalShot;
        if (fs.OffscreenActive() && !(s.active && fs.offW == s.outW && fs.offH == s.outH)) return "オフスクリーン撮影中";
        if (a.SplitScreenCount() >= 2) return "画面分割中";
        if (a.m_ptHost && a.m_ptHost->Busy()) return "パストレーサーの実行中";
        if ((a.m_editorCtx && a.m_editorCtx->view2D) || a.m_camera->IsOrthographic()) return "正射 / 2D ビュー";
        const TaaSettings& t = a.m_scene->GetTaaSettings();
        if (!t.enabled) return "TAA が無効（時間方向の解決が要る。get_taa / set_taa）";
        if (!a.m_taaPass || !a.m_taaPass->IsReady() || !a.m_taaPass->TaauReady() || !a.m_velocityPSO || !a.m_velocityPSOSkinned)
            return "TAAU の解決が使えない";
        return {};
    }

    static void Passes(const Application& a, const void* (&p)[7])
    {
        p[0] = a.m_upscaler.get(); p[1] = a.m_screenSpaceGi.get(); p[2] = a.m_rtScreenPass.get();
        p[3] = a.m_rtReflection.get(); p[4] = a.Sub<VgState>().hiZ.get(); p[5] = a.m_contactShadowPass.get();
        p[6] = (a.m_screenSpaceGi && a.m_screenSpaceGi->Lighting().InUse()) ? &a.m_screenSpaceGi->Lighting() : nullptr;   // SSILVB は使い始めてから作る
    }

    // 主ビューの深度を今の段階の大きさへ
    static void ResizeDepth(Application& a, u32 w, u32 h)
    {
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        d.Width = w; d.Height = h; d.DepthOrArraySize = 1; d.MipLevels = 1;
        d.Format = DXGI_FORMAT_R32_TYPELESS;
        d.SampleDesc = {1, 0};
        d.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
        D3D12_CLEAR_VALUE cv{};
        cv.Format = DXGI_FORMAT_D32_FLOAT;
        cv.DepthStencil = {1.0f, 0};
        const bool first = s.depth.Empty();
        bool created = false;
        auto* dev = a.m_graphicsDevice->GetDevice();
        LeveledTexture::Entry* e = s.depth.Use(dev, d, &cv, D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_DEPTH_WRITE,
                                               a.m_srvHeap.get(), 1, created);
        if (!e) ThrowIfFailed(E_OUTOFMEMORY);
        if (first)
        {
            s.baseDepthSrv = a.m_depthSrvIndex;
            if (a.m_depthBuffer) DeferredRelease::Defer(std::move(a.m_depthBuffer), nullptr);
        }
        a.m_depthBuffer   = e->res;
        a.m_depthSrvIndex = e->desc;
        if (created)
        {
            e->res->SetName(L"SceneDepth");
            D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
            sv.Format                  = DXGI_FORMAT_R32_FLOAT;
            sv.ViewDimension           = D3D12_SRV_DIMENSION_TEXTURE2D;
            sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            sv.Texture2D.MipLevels     = 1;
            dev->CreateShaderResourceView(e->res.Get(), &sv, a.m_srvHeap->GetCpuHandle(e->desc));
        }
        D3D12_DEPTH_STENCIL_VIEW_DESC dv{};
        dv.Format        = DXGI_FORMAT_D32_FLOAT;
        dv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
        dev->CreateDepthStencilView(e->res.Get(), &dv, a.m_dsvHandle);
    }

    // 内部解像度の RT を段階 lv へ差し替える。GPU は待たない（全段階を準備済みなら確保も無い）。
    static void ApplyLevel(Application& a, int lv)
    {
        const u32 w = s.dims[static_cast<size_t>(lv)].first, h = s.dims[static_cast<size_t>(lv)].second;
        GraphicsDevice& dev = *a.m_graphicsDevice;
        reslevel::SetCurrent(w, h);
        {
            reslevel::Scope scope;
            ResizeDepth(a, w, h);
            if (a.m_sceneRT)           a.m_sceneRT->Resize(dev, w, h);
            if (a.m_ssaoPass)          a.m_ssaoPass->Resize(dev, w, h);
            if (a.m_hiZPass)           a.m_hiZPass->Resize(dev, w, h);
            if (a.Sub<VgState>().hiZ)  a.Sub<VgState>().hiZ->Resize(dev, w, h);
            if (a.m_contactShadowPass) a.m_contactShadowPass->Resize(dev, w, h);
            if (a.m_distortRT)         a.m_distortRT->Resize(dev, w, h);
            if (a.m_taaPass)           a.m_taaPass->Resize(dev, w, h);
            if (a.m_gbufferRT)         a.m_gbufferRT->Resize(dev, w, h);
            if (a.m_screenSpaceGi)     a.m_screenSpaceGi->Resize(dev, w, h);
            if (a.m_rtScreenPass)      a.m_rtScreenPass->Resize(dev, w, h);
            if (a.m_rtReflection)      a.m_rtReflection->Resize(dev, w, h);
        }
        if (a.m_upscaler) a.m_upscaler->SetRenderSize(w, h);
        // 前フレームの Hi-Z は大きさが違うので、この 1 フレームだけ使わない（遮蔽カリングが弱まるだけで絵は同じ）
        a.m_foliageHzbValid = false;
        a.Sub<VgState>().hiZHistory = false;
        a.m_renderW = a.m_pendingRenderW = w;
        a.m_renderH = a.m_pendingRenderH = h;
        a.m_renderResizeSettle = 0;
        s.level = lv;
    }

    static void Activate(Application& a, u32 outW, u32 outH)
    {
        const auto t0 = Clock::now();
        a.m_commandQueue->WaitIdle();   // ここだけ GPU を待つ（開始時の 1 回）

        // ポスト後段・アップスケーラを「出力 = 表示解像度」に合わせる（従来の経路。同じ大きさなら何もしない）
        const bool autoMax = s.params.maxScale <= 0.0f;
        OffSize(a, outW, outH, s.offW, s.offH);
        const drs::Params rp = drs::Resolve(s.params, static_cast<float>(s.offW) / static_cast<float>(outW));
        const float topScale = rp.maxScale;
        const u32 capW = autoMax ? s.offW : 0u, capH = autoMax ? s.offH : 0u;
        const u32 maxW = drs::CappedDim(outW, topScale, capW), maxH = drs::CappedDim(outH, topScale, capH);
        a.ApplyRenderResolution(maxW, maxH, outW, outH);

        s.dlss = a.DlssWanted();
        s.dlssQuality = WantedQuality(a, outW, outH);
        s.levels.clear();
        s.dims.clear();
        u32 nW = 0, nH = 0, xW = 0, xH = 0;
        const bool range = s.dlss && a.m_upscaler->DlssRenderRange(outW, outH,
            s.dlssQuality, nW, nH, xW, xH);
        for (const float sc : drs::MakeLevels(rp))
        {
            const u32 w = drs::CappedDim(outW, sc, capW), h = drs::CappedDim(outH, sc, capH);
            if (range && (w < nW || h < nH || w > xW || h > xH)) continue;   // DLSS が機能を作り直さずに受け取れる範囲だけ
            s.levels.push_back(sc);
            s.dims.push_back({w, h});
        }
        if (s.levels.empty()) { s.levels.push_back(topScale); s.dims.push_back({maxW, maxH}); }
        const int top = static_cast<int>(s.levels.size()) - 1;

        reslevel::Begin(s.dims.back().first, s.dims.back().second);
        reslevel::SetWarming(true);
        // 大きい段階から順に全部作る（最初の 1 枚で最大のヒープを取る）。切り替えのときに確保が走らないようにするため。
        for (int i = top; i >= 0; --i) ApplyLevel(a, i);
        ApplyLevel(a, top);
        reslevel::SetWarming(false);
        if (a.m_upscaler)
        {
            a.m_upscaler->Resize(s.dims.back().first, s.dims.back().second, outW, outH);
            a.m_upscaler->SetDynamic(s.dims.back().first, s.dims.back().second);
        }
        a.InvalidateTemporalHistory(/*includeDdgi*/ false);

        s.ctl.Reset(s.levels, s.params.targetMs);
        for (int& l : s.slotLevel) l = -1;
        s.outW = outW; s.outH = outH;
        Passes(a, s.passes);
        s.active = true;
        ++s.warmups;
        s.warmupMs = std::chrono::duration<float, std::milli>(Clock::now() - t0).count();
        const reslevel::Stats st = reslevel::GetStats();
        Logger::Info("動的解像度: 開始（出力 {}x{}、内部 {}x{} 〜 {}x{} の {} 段階、目標 {:.1f} ms、{}、RT のヒープ {:.0f} MB、準備 {:.0f} ms）",
                     outW, outH, s.dims.front().first, s.dims.front().second, s.dims.back().first, s.dims.back().second, s.levels.size(),
                     s.params.targetMs, s.dlss ? "DLSS" : "TAAU", static_cast<double>(st.heapBytes) / (1024.0 * 1024.0), s.warmupMs);
    }

    static void Deactivate(Application& a, const std::string& why)
    {
        a.m_commandQueue->WaitIdle();
        reslevel::End();
        if (!s.depth.Empty())
        {
            s.depth.Reset();
            a.m_depthBuffer.Reset();
            a.m_depthSrvIndex = s.baseDepthSrv;
        }
        s.active = false;
        s.stable = 0;
        a.m_renderW = 0;             // 続く従来の経路に、同じ大きさでも必ず作り直させる（重ねた RT を普通の RT へ戻す）
        a.m_renderResFlush = true;
        Logger::Info("動的解像度: 終了（{}）", why);
    }

    // DLAA は入力の大きさが固定なので、動的解像度の間は Quality の機能として作る
    static upscale::DlssQuality Quality(upscale::DlssQuality q)
    {
        return q == upscale::DlssQuality::Dlaa ? upscale::DlssQuality::Quality : q;
    }

    // シーンの品質に「自動」の段の調整を掛けた後の値（描画側の df.quality と同じ）
    static upscale::DlssQuality WantedQuality(const Application& a, u32 outW, u32 outH)
    {
        return Quality(upscale::ClampQuality(qualitytuning::DlssQuality(a.m_scene->GetTaaSettings().dlssQuality, outW, outH)));
    }

    // 動的解像度を使わないときに UpdateRenderResolution が選ぶ内部解像度（同じ純関数 PlanRenderSizes で出す）。
    // シーンの設定をそのまま読む: 動いている間の TaauWanted / DrsDlssQuality は動的解像度の都合で変わるので使わない。
    static void OffSize(const Application& a, u32 outW, u32 outH, u32& w, u32& h)
    {
        const TaaSettings& t = a.m_scene->GetTaaSettings();
        upscale::RenderPlanIn in;
        in.dispW = outW;
        in.dispH = outH;
        in.renderScale = a.m_renderScale;
        if (a.DlssWanted())
        {
            in.kind = upscale::Kind::Dlss;
            a.m_upscaler->DlssRenderSize(outW, outH, upscale::ClampQuality(qualitytuning::DlssQuality(t.dlssQuality, outW, outH)), in.dlssRenderW, in.dlssRenderH);
        }
        else if (t.upscaler == static_cast<int>(upscale::Kind::Taau))
        {
            in.kind = upscale::Kind::Taau;
            in.taauScale = t.v2.taauScale;
        }
        const upscale::RenderPlanOut o = upscale::PlanRenderSizes(in);
        w = (std::max)(16u, o.renderW);
        h = (std::max)(16u, o.renderH);
    }

    static int NearestLevel(float scale)
    {
        int best = 0;
        for (size_t i = 1; i < s.levels.size(); ++i)
            if (std::fabs(s.levels[i] - scale) < std::fabs(s.levels[static_cast<size_t>(best)] - scale)) best = static_cast<int>(i);
        return best;
    }

    // UpdateRenderResolution の先頭（フレーム外）。true = 内部解像度はこちらで決めた（従来の経路を通らない）
    static bool Update(Application& a, u32 dispW, u32 dispH)
    {
        if (!s.loaded) Load(a);
        if (!s.params.enabled && !s.active) { s.reason = "OFF"; return false; }

        const bool fixedView = a.m_viewSizeW > 0 && a.m_viewSizeH > 0;
        const u32 outW = (std::max)(16u, fixedView ? a.m_viewSizeW : dispW);
        const u32 outH = (std::max)(16u, fixedView ? a.m_viewSizeH : dispH);
        std::string why = Blocked(a);
        if (s.active)
        {
            const void* now[7];
            Passes(a, now);
            if (why.empty() && s.restart) why = "上限 / 下限が変わった";
            s.restart = false;
            if (why.empty() && (outW != s.outW || outH != s.outH)) why = "出力の大きさが変わった";
            if (why.empty() && a.DlssWanted() != s.dlss)           why = "アップスケーラが変わった";
            if (why.empty() && s.dlss && WantedQuality(a, outW, outH) != s.dlssQuality) why = "DLSS の品質が変わった";
            if (why.empty() && s.params.maxScale <= 0.0f)
            {
                u32 w = 0, h = 0;
                OffSize(a, outW, outH, w, h);
                if (w != s.offW || h != s.offH) why = "OFF のときの内部解像度（自動の上限）が変わった";
            }
            if (why.empty() && !std::equal(std::begin(now), std::end(now), std::begin(s.passes))) why = "描画機能が増えた";
            if (!why.empty())
            {
                Deactivate(a, why);
                s.reason = why;
                if (!a.Sub<PlayState>().deterministicCapture) return false;
                // 決定論キャプチャの始まりで止まった: 履歴を初期化した後に RT を作り直すと、その分だけ蓄積がずれて OFF のときと違う絵になる。
                // 従来の経路で作り直してから、もう一度同じ初期状態にする（まだ 1 フレームも描いていない。命令の処理はこの手前）。
                a.UpdateRenderResolution();
                a.BeginDeterministicHistory();
                return true;
            }

            if (a.Sub<McpIoState>().finalShot.OffscreenActive()) a.m_offscreenWasActive = true;   // 撮影後の後始末（ServiceOffscreenShot）を通す

            const int want = (s.forced > 0.0f) ? NearestLevel(s.forced) : s.ctl.Level();
            s.switchedNow = false;
            s.applyMs = 0.0f;
            if (want != s.level)
            {
                const auto t0 = Clock::now();
                ApplyLevel(a, want);
                s.applyMs = std::chrono::duration<float, std::milli>(Clock::now() - t0).count();
                s.maxApplyMs = (std::max)(s.maxApplyMs, s.applyMs);
                s.switchedNow = true;
                ++s.switches;
            }
            a.m_renderResFlush = false;
            return true;
        }

        if (outW != s.seenW || outH != s.seenH) { s.seenW = outW; s.seenH = outH; s.stable = 0; }
        if (!why.empty()) { s.reason = why; s.stable = 0; return false; }
        // 窓の大きさを変えている間や、機能の初回の確保が続く間は待つ
        if (a.m_renderW == 0 || ++s.stable < 12) { s.reason = "開始待ち"; return false; }
        try { Activate(a, outW, outH); }
        catch (const std::exception& e)
        {
            Logger::Error("動的解像度: 開始に失敗したので OFF にする（{}）", e.what());
            s.params.enabled = false;
            reslevel::SetWarming(false);
            Deactivate(a, "開始に失敗");
            s.reason = std::string("開始に失敗: ") + e.what();
            return false;
        }
        s.reason.clear();
        return true;
    }

    // フレームの先頭（GpuTimer::NewFrame の直後）。このスロットの前回（約 3 フレーム前）の計測を制御へ渡し、差し替えた RT を有効にする。
    static void FrameBegin(Application& a, ID3D12GraphicsCommandList* cmd, u32 slot)
    {
        reslevel::Flush(cmd);
        slot %= kSlots;
        if (s.lastSlot >= 0 && a.m_perfTotalFrames > 0)
        {
            // 直前のフレームの CPU の実働（フェンス待ちと Present = 垂直同期の待ちを除く）
            const Application::PerfFrame& f = a.m_perfHistory[static_cast<size_t>((a.m_perfTotalFrames - 1) % Application::kPerfHistory)];
            s.slotRec[s.lastSlot].cpuMs = (std::max)(0.0f, f.workMs - f.fenceWaitMs - f.presentMs);
        }
        s.lastSlot = static_cast<int>(slot);
        const auto now = Clock::now();
        const float interval = std::chrono::duration<float, std::milli>(now - s.lastFrame).count();
        s.lastFrame = now;

        const float ms = a.m_gpuTimer->GetMs(GpuTimer::Total);
        FrameRec& r = s.slotRec[slot];
        if (r.frame != 0 && ms > 0.0f)
        {
            r.gpuMs = ms;
            s.gpuMs = ms;
            s.hist[static_cast<size_t>(s.histCount++ % kHistory)] = r;
        }
        if (s.active)
        {
            // DLSS の機能を作っている間（TAA で描く）は GPU 時間が別物なので制御しない
            const bool hold = s.dlss && !a.m_dlssThisFrame;
            s.ctl.Update(ms, hold ? -1 : s.slotLevel[slot]);
        }
        s.slotLevel[slot] = s.active ? s.level : -1;
        r = FrameRec{};
        r.frame = a.m_framesSinceStart + 1;
        r.scale = s.active ? s.levels[static_cast<size_t>(s.level)] : 1.0f;
        r.intervalMs = interval;
        r.fenceMs = a.m_perfFenceWaitMs;
        r.applyMs = s.active ? s.applyMs : 0.0f;
        r.switched = s.active && s.switchedNow;
    }

    static nlohmann::json Json(const Application& a, int history)
    {
        const reslevel::Stats st = reslevel::GetStats();
        nlohmann::json j;
        j["enabled"]  = s.params.enabled;
        j["active"]   = s.active;
        j["reason"]   = s.active ? std::string() : s.reason;
        j["targetMs"] = s.params.targetMs;
        j["minScale"] = s.params.minScale;
        float maxScale = s.params.maxScale;
        if (maxScale <= 0.0f)
        {
            u32 w = s.offW, h = s.offH, out = s.outW;
            if (!s.active) { w = h = out = 0; if (a.m_scene) { out = (std::max)(16u, a.m_postW); OffSize(a, out, (std::max)(16u, a.m_postH), w, h); } }
            maxScale = out ? static_cast<float>(w) / static_cast<float>(out) : 1.0f;
        }
        j["maxScale"] = maxScale;                              // 実際の上限
        j["maxScaleAuto"] = s.params.maxScale <= 0.0f;         // true = 自動（OFF のときの内部解像度まで）
        j["scale"]    = s.active ? s.levels[static_cast<size_t>(s.level)] : 1.0f;
        j["level"]    = s.active ? s.level : -1;
        j["levels"]   = s.active ? s.levels : std::vector<float>{};
        j["forced"]   = s.forced > 0.0f;
        j["gpuMs"]    = a.m_gpuTimer ? a.m_gpuTimer->GetMs(GpuTimer::Total) : 0.0f;
        j["resolve"]  = !s.active ? "none" : (s.dlss ? "dlss" : "taau");
        j["lastChange"] = drs::ReasonName(s.ctl.LastReason());
        j["switches"] = s.switches;
        j["maxSwitchCpuMs"] = s.maxApplyMs;
        j["warmups"]  = s.warmups;
        j["warmupMs"] = s.warmupMs;
        j["rtHeapBytes"] = st.heapBytes;
        j["rtTextures"]  = st.textures;
        j["rtCreated"]    = reslevel::GetStats().created;   // 段階のテクスチャを作った回数（準備が済んだ後の切り替えでは増えない）
        j["dlssCreates"] = a.m_upscaler ? a.m_upscaler->Dlss().FeatureCreates() : 0u;
        if (history > 0)
        {
            nlohmann::json h = nlohmann::json::array();
            const u64 n = (std::min)(static_cast<u64>(history), (std::min)(s.histCount, static_cast<u64>(kHistory)));
            for (u64 i = s.histCount - n; i < s.histCount; ++i)
            {
                const FrameRec& r = s.hist[static_cast<size_t>(i % kHistory)];
                h.push_back({r.frame, r.gpuMs, r.scale, r.intervalMs, r.fenceMs, r.applyMs, r.switched ? 1 : 0, r.cpuMs});
            }
            j["history"] = std::move(h);
            j["historyColumns"] = {"frame", "gpuMs", "scale", "intervalMs", "fenceWaitMs", "switchCpuMs", "switched", "cpuMs"};
        }
        return j;
    }

    static void Set(Application& a, const nlohmann::json& p)
    {
        if (!s.loaded) Load(a);
        drs::Params n = s.params;
        auto num = [&](const char* k, float def) { return (p.contains(k) && p[k].is_number()) ? p[k].get<float>() : def; };
        if (p.contains("drs") && p["drs"].is_boolean()) n.enabled = p["drs"].get<bool>();
        n.targetMs = num("drsTargetMs", n.targetMs);
        n.minScale = num("drsMinScale", n.minScale);
        n.maxScale = num("drsMaxScale", n.maxScale);
        n = drs::Sanitize(n);
        const bool levels = n.minScale != s.params.minScale || n.maxScale != s.params.maxScale;
        const drs::Params old = s.params;
        s.params = n;
        if (s.active) s.ctl.SetTarget(n.targetMs);
        if (s.active && levels) s.restart = true;   // MCP はフレームの途中で来ることがある。作り直しは次の Update（フレーム外）で
        // 検証用（保存しない）: 0 以下で解除
        if (p.contains("drsForceScale") && p["drsForceScale"].is_number())
        {
            const float f = p["drsForceScale"].get<float>();
            s.forced = (std::isfinite(f) && f > 0.0f) ? f : 0.0f;   // 段階は適用のときに選ぶ（上限・下限が同じ呼び出しで変わってもずれない）
        }
        // 保存は同期のファイル書き込みなので、変わった欄だけ（倍率の固定だけの呼び出しでは書かない）
        if (n.enabled  != old.enabled)  a.PersistSet("drs_enabled", n.enabled ? 1.0 : 0.0);
        if (n.targetMs != old.targetMs) a.PersistSet("drs_target_ms", n.targetMs);
        if (n.minScale != old.minScale) a.PersistSet("drs_min_scale", n.minScale);
        if (n.maxScale != old.maxScale) a.PersistSet("drs_max_scale", n.maxScale);
    }

    static void Shutdown()
    {
        reslevel::Shutdown();
        s.depth.Reset();
        s.active = false;
        s.loaded = false;
        s.forced = 0.0f;
    }
};

void AppAccess::DrsLoad(Application& a) { DrsImpl::Load(a); }
bool AppAccess::DrsUpdateResolution(Application& a, u32 w, u32 h) { return DrsImpl::Update(a, w, h); }
void AppAccess::DrsFrameBegin(Application& a, ID3D12GraphicsCommandList* cmd, u32 slot) { DrsImpl::FrameBegin(a, cmd, slot); }
bool AppAccess::DrsActive() { return DrsImpl::s.active; }
bool AppAccess::DrsResolvesByTaau() { return DrsImpl::s.active && !DrsImpl::s.dlss; }
TaaSettings AppAccess::DrsTaaSettings(const TaaSettings& in)
{
    TaaSettings t = in;
    if (DrsResolvesByTaau()) t.upscaler = static_cast<int>(upscale::Kind::Taau);
    return t;
}
upscale::DlssQuality AppAccess::DrsDlssQuality(upscale::DlssQuality q) { return DrsImpl::s.active ? DrsImpl::Quality(q) : q; }
nlohmann::json AppAccess::DrsJson(const Application& a, int history) { return DrsImpl::Json(a, history); }
void AppAccess::DrsSet(Application& a, const nlohmann::json& params) { DrsImpl::Set(a, params); }
void AppAccess::DrsShutdown() { DrsImpl::Shutdown(); }

} // namespace dx12e
