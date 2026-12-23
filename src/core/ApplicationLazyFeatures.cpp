// ===========================================================================
// 使わない描画機能の遅延初期化（W2-GR2 / GR-3）
// ---------------------------------------------------------------------------
// 配布ゲームの初回起動が長い（初回はドライバのシェーダ翻訳が走り、RT 一式だけで 5 秒前後）。シーンが使わない機能は
// 作らずに始め、シーン / 設定 / MCP が初めて要求したときに作る。
//   対象: RT 一式（RaytracingScene / RtScreenPass / RtReflectionPass / DdgiVolume）・SkinningCompute（RT が生きていて、スキン付きが居るとき）・
//         UpscalerPass（DLSS。NGX の初期化が重い）・ScreenSpaceGiPass（SSR / SSGI）
//   対象外: ClusteredLightCulling / DecalSystem / VolumetricFogPass はディスクリプタのテーブルを前方描画が常に引く（作る場所が元から
//         断片化前のブロック取りに依存）ので、ここでは遅延しない。
// 方針:
//   ・既定（設定 = 1 自動）: 配布ゲーム（m_isGameMode）だけ遅延。エディタ / ヘッドレスは従来どおり起動時に作る（絵もテストも不変）。
//   ・シーンは配布ゲームでは Initialize の描画機能の初期化より前に読み込み済み。そのため「シーンが要るなら元の位置で作る」ので、
//     RT を使うシーンの起動は従来と同じ手順（差は無い）。使わないシーンだけが作らずに済む。
//   ・毎フレーム（Update の頭）の Tick が、設定の変化・シーン遷移・MCP / Lua からの切り替えで要求が出た機能を作る。作る間は GPU を待つ
//     （1 回だけの引っかかり。ログに「起動計測」を残す）。
//   ・設定が 0（使わない）の機能は作らない（RT は m_dxrEnabled=false になり、シーンの RT 設定は無視される = DXR 非対応 GPU と同じ扱い）。
//   ・遅延中は m_dxrEnabled を「使える GPU か」として true にしておく（品質プリセットなどの能力判定が RT を落とさない）。作るのに失敗したら false。
// 注意: ホットリロードのハンドラ（RegisterShaderReloadHandlers）は Initialize の末尾で 1 回だけ結ぶので、後から作った機能は結ばれない。
//       配布ゲームはホットリロードをしない（pollFiles=false）ので問題ない。エディタで DX12E_LAZY_INIT=1 を試すときだけ効かない。
//       配布ゲームには品質プリセットの UI / MCP が無い（QueryQualityCaps は DLSS の有無を m_upscaler で見る）ので、遅延した DLSS が
//       プリセットの選択を変えることはない。
// ===========================================================================
#include "core/ApplicationInternal.h"
#include "core/sub/LoadingState.h"
#include "renderer/DdgiVolume.h"
#include "ecs/components/SkeletalAnimation.h"
#include "core/AppAccess.h"
#include "renderer/TaauMath.h"

#include <chrono>
#include <string>

namespace dx12e
{
// AppAccess の入れ子クラス: Application の private に触れる（friend の AppAccess の member 宣言に入れ子クラスも含まれる）。
struct AppAccess::LazyImpl
{
    using Clock = std::chrono::steady_clock;

    struct State
    {
        bool rtDone       = false;   // RT 一式を作った / 作らないと決めた（成否を問わず。失敗で毎フレーム作り直さない）
        bool skinTried    = false;   // SkinningCompute を試した / 要らないと決めた
        bool upscalerDone = false;
        bool ssgiDone     = false;
    };
    static inline State g;

    enum class Mode { Off, Auto, On };

    static Mode ReadMode(Application& app, const char* key)
    {
        const double v = app.PersistGet(key, 1.0);
        if (v < 0.5) return Mode::Off;
        if (v > 1.5) return Mode::On;
        return Mode::Auto;
    }

    // 遅延するか: 既定は配布ゲームだけ。DX12E_LAZY_INIT=0 / 1 で上書き（検証用）
    static bool Deferring(const Application& app)
    {
        char buf[8] = {};
        const DWORD n = GetEnvironmentVariableA("DX12E_LAZY_INIT", buf, sizeof(buf));
        if (n > 0 && n < sizeof(buf))
        {
            if (buf[0] == '0') return false;
            if (buf[0] == '1') return true;
        }
        return app.m_isGameMode;
    }

    static const char* Key(LazyFeature f)
    {
        switch (f)
        {
        case LazyFeature::Upscaler:      return "feature_dlss";
        case LazyFeature::ScreenSpaceGi: return "feature_ssgi";
        case LazyFeature::Raytracing:    return "feature_raytracing";
        }
        return "";
    }
    static const char* Name(LazyFeature f)
    {
        switch (f)
        {
        case LazyFeature::Upscaler:      return "アップスケーラ（DLSS）";
        case LazyFeature::ScreenSpaceGi: return "SSR / SSGI";
        case LazyFeature::Raytracing:    return "レイトレーシング（RT 影 / RT 反射 / DDGI）";
        }
        return "";
    }

    // ---- シーンが要るか ----
    static bool WantRt(const Application& a)
    {
        const Scene* s = a.m_scene.get();
        if (!s) return false;
        const RtSettings& r = s->GetRtSettings();
        if (r.shadowEnabled || r.aoEnabled || r.forceBuildTlas || r.reflectionsEnabled) return true;
        if (s->GetDdgiSettings().enabled) return true;
        if (s->GetGiSettings().mode == GiMode::New) return true;
        const u32 dm = a.m_renderDebugMode;
        return dm == static_cast<u32>(RenderDebugMode::RtHit) || dm == static_cast<u32>(RenderDebugMode::RtDiff)
            || dm == static_cast<u32>(RenderDebugMode::RtAlbedo);
    }
    static bool WantSkinning(const Application& a)
    {
        const Scene* s = a.m_scene.get();
        if (!s) return false;
        const auto view = s->GetRegistry().view<SkeletalAnimation>();
        for (const auto e : view)
            if (view.get<SkeletalAnimation>(e).skinningBuffer) return true;
        return false;
    }
    static bool WantUpscaler(const Application& a)
    {
        const Scene* s = a.m_scene.get();
        if (!s) return false;
        const TaaSettings& t = s->GetTaaSettings();
        return t.enabled && t.upscaler == static_cast<int>(upscale::Kind::Dlss);
    }
    static bool WantSsgi(const Application& a)
    {
        const Scene* s = a.m_scene.get();
        if (!s) return false;
        return s->GetSsrSettings().enabled || s->GetSsgiSettings().enabled
            || (s->GetSsgiSettings().algorithm == 1 && s->GetSSAOSettings().enabled);   // SSILVB は ScreenSpaceGiPass が持つ
    }

    // ---- 作る本体（元の Initialize の中身をそのまま移した） ----
    static void RenderSize(const Application& a, u32& w, u32& h)
    {
        w = a.m_renderW > 0 ? a.m_renderW : a.m_window->GetWidth();
        h = a.m_renderH > 0 ? a.m_renderH : a.m_window->GetHeight();
    }

    static void CreateUpscaler(Application& a)
    {
        a.m_upscaler = std::make_unique<UpscalerPass>();
        try
        {
            a.m_upscaler->Initialize(*a.m_graphicsDevice, a.m_srvHeap.get(), PathResolver::ShaderDirW(),
                                     PathResolver::Utf8ToWide(ProjectManager::DataDir() + "/ngx"));
        }
        catch (const std::exception& e)
        {
            Logger::Warn("UpscalerPass の初期化に失敗（DLSS は使わない）: {}", e.what());
            a.m_upscaler.reset();
        }
    }

    static void CreateScreenSpaceGi(Application& a)
    {
        u32 w = 0, h = 0;
        RenderSize(a, w, h);
        a.m_screenSpaceGi = std::make_unique<ScreenSpaceGiPass>();
        a.m_screenSpaceGi->Initialize(*a.m_graphicsDevice, a.m_offscreenRtvHeap.get(), a.m_srvHeap.get(), w, h,
                                      PathResolver::ShaderDirW());
    }

    // compute スキニング（計画09 Step 4）。DXR が生きているときだけ意味がある。失敗しても DXR 自体は静的メッシュで動き続ける
    // （スキンドが TLAS に入らなくなるだけ＝Step 3 までと同じ挙動）。
    static void CreateSkinning(Application& a)
    {
        try
        {
            a.m_skinningCompute = std::make_unique<SkinningCompute>();
            a.m_skinningCompute->Initialize(*a.m_graphicsDevice, PathResolver::ShaderDirW());
            if (!a.m_skinningCompute->IsReady())
                a.m_skinningCompute.reset();
        }
        catch (const std::exception& e)
        {
            Logger::Warn("compute スキニングを初期化できませんでした: {}", e.what());
            a.m_skinningCompute.reset();
        }
    }

    // DXR レイトレーシング（計画09 Step 1〜3）。6 段ゲートを全部通ったときだけ生きる（落ちたら m_dxrEnabled=false のまま）。
    //   Gate 1/2: Tier >= 1.1 かつ SM >= 6.5（GraphicsDevice::SupportsInlineRaytracing）
    //   Gate 3/6: Device5 と加速構造バッファの確保（RaytracingScene::Initialize）
    //   Gate 5  : .cso の読み込み（RtScreenPass::Initialize → ShaderCompiler が throw）
    //   Gate 4  : ID3D12GraphicsCommandList4（初回 Build 時）
    static void CreateRaytracing(Application& a, bool withSkinning)
    {
        GraphicsDevice& dev = *a.m_graphicsDevice;
        u32 w = 0, h = 0;
        RenderSize(a, w, h);
        a.m_dxrEnabled = false;
        if (!dev.SupportsInlineRaytracing()) return;

        a.m_rtScene = std::make_unique<RaytracingScene>();
        if (a.m_rtScene->Initialize(dev))
        {
            try
            {
                a.m_rtScreenPass = std::make_unique<RtScreenPass>();
                a.m_rtScreenPass->Initialize(dev, a.m_offscreenRtvHeap.get(), a.m_srvHeap.get(), w, h, PathResolver::ShaderDirW());
                a.m_dxrEnabled = a.m_rtScreenPass->IsReady();
                // RT 反射（R2）。バインドレス（Dynamic Resources）が無い GPU では IsReady が false のまま＝走らない。
                try
                {
                    a.m_rtReflection = std::make_unique<RtReflectionPass>();
                    a.m_rtReflection->Initialize(dev, a.m_offscreenRtvHeap.get(), a.m_srvHeap.get(), w, h, PathResolver::ShaderDirW());
                }
                catch (const std::exception& e)
                {
                    Logger::Warn("RT 反射のシェーダを読めませんでした: {}", e.what());
                    a.m_rtReflection.reset();
                }
            }
            catch (const std::exception& e)
            {
                // .cso が無い / 壊れている（Gate 5）。エラーではなく機能の不在として扱う。
                Logger::Warn("レイトレーシングのシェーダを読めませんでした: {}", e.what());
                a.m_rtScreenPass.reset();
                a.m_rtReflection.reset();
                a.m_dxrEnabled = false;
            }
        }
        if (!a.m_dxrEnabled)
        {
            a.m_rtScene.reset();
            a.m_rtScreenPass.reset();
            a.m_rtReflection.reset();
            return;
        }
        if (withSkinning) CreateSkinning(a);

        // DDGI（計画09 Step 6）。バインドレスのヒット読み取りを使うので Dynamic Resources が要る。作れなくても DXR 自体は動き続ける。
        try
        {
            a.m_ddgi = std::make_unique<DdgiVolume>();
            if (!a.m_ddgi->Initialize(dev, a.m_srvHeap.get(), PathResolver::ShaderDirW()))
                a.m_ddgi.reset();
        }
        catch (const std::exception& e)
        {
            Logger::Warn("DDGI を初期化できませんでした: {}", e.what());
            a.m_ddgi.reset();
        }
    }

    struct Timer
    {
        const char* name;
        const char* when;
        Clock::time_point t0 = Clock::now();
        ~Timer()
        {
            const double ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
            Logger::Info("起動計測: {} {:.0f} ms（{}）", name, ms, when);
        }
    };

    static void AtInit(Application& a, LazyFeature f)
    {
        if (f == LazyFeature::Upscaler) g = State{};   // 先頭の機能（Upscaler）で状態を初期化する（再 Initialize に備える）
        const Mode mode = ReadMode(a, Key(f));
        const bool deferred = Deferring(a);
        const char* name = Name(f);

        if (mode == Mode::Off)
        {
            Logger::Info("起動: {} はプロジェクトの設定（{}=0）で使いません", name, Key(f));
            switch (f)
            {
            case LazyFeature::Upscaler:      g.upscalerDone = true; break;
            case LazyFeature::ScreenSpaceGi: g.ssgiDone = true; break;
            case LazyFeature::Raytracing:    g.rtDone = true; g.skinTried = true; a.m_dxrEnabled = false; break;
            }
            return;
        }

        bool wanted = true;
        if (mode == Mode::Auto && deferred)
        {
            switch (f)
            {
            case LazyFeature::Upscaler:      wanted = WantUpscaler(a); break;
            case LazyFeature::ScreenSpaceGi: wanted = WantSsgi(a); break;
            case LazyFeature::Raytracing:    wanted = WantRt(a); break;
            }
        }
        if (!wanted)
        {
            Logger::Info("起動: {} は使うときに作ります（シーンは使っていません）", name);
            if (f == LazyFeature::Raytracing)
                a.m_dxrEnabled = a.m_graphicsDevice->SupportsInlineRaytracing();   // 能力あり（品質プリセットの判定用）。作る前は m_rtScene などは null
            return;
        }

        Timer tm{name, "起動時"};
        switch (f)
        {
        case LazyFeature::Upscaler:      CreateUpscaler(a); g.upscalerDone = true; break;
        case LazyFeature::ScreenSpaceGi: CreateScreenSpaceGi(a); g.ssgiDone = true; break;
        case LazyFeature::Raytracing:
            // スキニングは RT が生きているときだけ意味がある。遅延中はスキン付きが居るときだけ作る（居なければ要るときに Tick が作る）
            CreateRaytracing(a, !deferred || mode == Mode::On || WantSkinning(a));
            g.rtDone = true;
            g.skinTried = a.m_skinningCompute != nullptr || !a.m_dxrEnabled;
            break;
        }
    }

    static void Tick(Application& a)
    {
        if (g.rtDone && g.skinTried && g.upscalerDone && g.ssgiDone) return;   // 全部決着（毎フレームの費用はこの 1 行）
        if (!a.m_graphicsDevice || !a.m_scene || !a.m_commandQueue) return;
        if (a.m_showLauncher || a.m_loading || a.Sub<LoadingState>().sceneLoadJob) return;   // シーンの読み込み中は設定が定まらない

        // ---- 要るものを集める（どれも要らなければ GPU 待ちをしない） ----
        const bool needUpscaler = !g.upscalerDone && WantUpscaler(a);
        const bool needSsgi     = !g.ssgiDone && WantSsgi(a);
        const bool needRt       = !g.rtDone && WantRt(a);
        const bool needSkin     = g.rtDone && !g.skinTried && a.m_dxrEnabled && a.m_rtScene && WantSkinning(a);
        if (!needUpscaler && !needSsgi && !needRt && !needSkin) return;

        // 作るのは Update の頭（コマンドリストを記録していない）。使用中の GPU リソースと衝突しないよう、先に GPU を待つ。
        a.m_commandQueue->WaitIdle();
        if (needUpscaler)
        {
            Timer tm{Name(LazyFeature::Upscaler), "初回使用時"};
            CreateUpscaler(a);
            g.upscalerDone = true;
            if (a.m_upscaler && a.m_renderW > 0) a.m_upscaler->Resize(a.m_renderW, a.m_renderH, a.m_postW, a.m_postH);
        }
        if (needSsgi)
        {
            Timer tm{Name(LazyFeature::ScreenSpaceGi), "初回使用時"};
            CreateScreenSpaceGi(a);
            g.ssgiDone = true;
        }
        if (needRt)
        {
            Timer tm{Name(LazyFeature::Raytracing), "初回使用時"};
            CreateRaytracing(a, WantSkinning(a));
            g.rtDone = true;
            g.skinTried = a.m_skinningCompute != nullptr || !a.m_dxrEnabled;
            if (!a.m_dxrEnabled) Logger::Warn("レイトレーシングを初期化できませんでした（以後 RT は使いません）");
            a.InvalidateTemporalHistory(/*includeDdgi*/ true);   // 新しく作った機能の履歴は空。前フレームまでの履歴を持ち越さない
        }
        else if (needSkin)
        {
            Timer tm{"compute スキニング", "初回使用時"};
            CreateSkinning(a);
            g.skinTried = true;
            a.m_rtBuiltHash = 0;   // スキン付きが TLAS に入る構成へ変わるので、再利用していた TLAS は使わない
        }
    }
};

void AppAccess::LazyFeatureAtInit(Application& a, LazyFeature f) { LazyImpl::AtInit(a, f); }
void AppAccess::LazyFeaturesTick(Application& a) { LazyImpl::Tick(a); }

} // namespace dx12e
