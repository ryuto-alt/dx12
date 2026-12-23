// ===========================================================================
// Application: プロジェクト / バージョン管理 / ゲームビルド
// ---------------------------------------------------------------------------
// Application.cpp から機械分割した実装 TU。分割の全体像は ApplicationInternal.h。
// ===========================================================================
#include "editor/UiWidgets.h"
#include "editor/PropertyGrid.h"   // フェーズ 1b: ビルド設定窓を pg:: 2 カラムへ
#include "core/ApplicationInternal.h"
#include "core/AppAccess.h"
#include "physics/PhysicsLayersIo.h"
#include "core/sub/LoadingState.h"
#include "core/sub/GitState.h"
#include "core/sub/BuildState.h"
#include "core/sub/ProjectState.h"
#include "core/sub/GpuInstState.h"
#include "core/sub/McpJobState.h"
#include "core/SplashScreen.h"   // 直接 include（ApplicationInternal.h 経由に頼らない。W05-01）
#include "core/SplashHandoffTarget.h"   // 起動画面 → エディタの引き継ぎの目標（W2 BD-B5）
#include "core/VirtualGuard.h"   // 仮想入力モード中は ShellExecute / ダイアログを実行しない
#include "resource/AssetPrewarmer.h"   // BeginAssetPrewarm / Stop
#include "resource/VgAutoCook.h"       // 仮想ジオメトリの自動 cook の設定（vg_auto / vg_auto_min_triangles）
#include "core/LoadProfile.h"          // 読み込みの内訳
#include "core/CrashHandler.h"
#include "core/BuildJob.h"   // ビルド設定窓の進捗表示（BuildProgress）
#include "editor/panels/GitHubPanel.h"   // GitHub 窓（段階 3）
#include "editor/panels/GitTeamPanel.h"  // Git チーム窓（段階 4: ロック・保存点・競合の予報）
#include "project/GitCheckpoint.h"       // 危険な操作の直前の保存点
#include "core/Version.h"   // kEngineVersion
#include "core/vfs/PakWriter.h"   // BakeTexturesIntoPak: 既存 pak への追記
#include "core/AtomicFileJson.h"   // 原子的な保存
#include "core/KeyArtSplashLogic.h"        // 起動スプラッシュの画像の検査
#include "editor/StartupSplashSettings.h"  // ビルド設定窓の「起動スプラッシュ」欄（assets/splash.json）
#include <fstream>
#include <chrono>
#include <ctime>
#include <algorithm>
#include <limits>
#include <thread>
#include "scene/ScenePartition.h"   // PartsDirFor（分割シーンのセルファイルの場所）
#include "project/LauncherLogic.h"
#include "core/LuaDefsInstaller.h"   // RefreshLuaDefsIfPresent / FindEngineLuaDefsDir
#include "project/GitOps.h"   // 新しいリポジトリの作成（InitRepositoryWithSceneMerge）
#include "editor/WhatsNewScreen.h"   // 更新内容モーダルの描画

namespace dx12e
{
using namespace appdetail;


// ===== プロジェクト固有ビルド設定の永続化(<プロジェクトルート>/build_settings.json) =====
// .dx12proj は Project::Save が既知フィールドだけで全体を書き直すため、そこへ相乗りすると
// 他の保存経路(lastOpenedScene 更新等)で消える。独立ファイルでプロジェクト単位に保存/復元する。
static void LoadProjectBuildConfig(EditorContext& ctx, const std::string& projectRoot)
{
    ctx.buildConfig = {};   // まず既定へ(前プロジェクトの設定を引き継がない)
    std::ifstream ifs(std::filesystem::path(projectRoot) / "build_settings.json");
    if (!ifs.is_open()) return;
    try
    {
        nlohmann::json j;
        ifs >> j;
        strncpy_s(ctx.buildConfig.title, j.value("title", std::string("Game")).c_str(), _TRUNCATE);
        ctx.buildConfig.width      = std::clamp(j.value("width", 1280), 320, 7680);
        ctx.buildConfig.height     = std::clamp(j.value("height", 720), 240, 4320);
        ctx.buildConfig.startScene = j.value("startScene", std::string());
        ctx.buildConfig.outputDir  = j.value("outputDir", std::string());
        ctx.buildConfig.openFolderAfterBuild = j.value("openFolderAfterBuild", true);
    }
    catch (const std::exception& ex)
    {
        Logger::Warn("build_settings.json の読み込みに失敗しました(既定値を使用): {}", ex.what());
        ctx.buildConfig = {};
    }
}

static void SaveProjectBuildConfig(const EditorContext& ctx, const std::string& projectRoot)
{
    if (projectRoot.empty()) return;
    nlohmann::json j = {
        {"title",      ctx.buildConfig.title},
        {"width",      ctx.buildConfig.width},
        {"height",     ctx.buildConfig.height},
        {"startScene", ctx.buildConfig.startScene},
        {"outputDir",  ctx.buildConfig.outputDir},
        {"openFolderAfterBuild", ctx.buildConfig.openFolderAfterBuild},
    };
    // 原子的に書く（途中で落ちても元の build_settings.json は無傷）
    const auto wr = atomicfile::WriteFile(std::filesystem::path(projectRoot) / "build_settings.json",
                                          j.dump(2) + "\n", atomicfile::JsonVerifier());
    if (!wr) Logger::Warn("build_settings.json の保存に失敗しました: {}", wr.error);
}

void Application::BeginProjectLoad(const ProjectInfo& info, bool isNew)
{
    namespace fs = std::filesystem;
    // ゲームのビルド（裏ジョブ）はプロジェクトの assets / scripts を読んでいる最中なので、開き直しは拒否する（安全側）。
    if (IsBuildRunning())
    {
        Logger::Warn("ゲームのビルド中はプロジェクトを開き直せません。ビルドの完了かキャンセルを待ってください");
        if (m_editorCtx)
            m_editorCtx->Notify(ui::ToastKind::Warn, "ゲームのビルド中はプロジェクトを開けません。完了かキャンセルを待ってください");
        return;
    }
    // 直前のスレッドが残っていれば回収
    if (m_loadThread.joinable())
        m_loadThread.join();

    // 前のプロジェクトの先読みは止める。assets ディレクトリが差し替わるので、
    // 走らせたままだと存在しないパスを掴んだまま無駄に回り続ける。
    if (m_assetPrewarmer) m_assetPrewarmer->Stop();

    // ツール窓（VFX / UI アニメ / スプライトシート）は前のプロジェクトのファイルのパスを持っている。
    // 持ったまま保存すると前のプロジェクトのフォルダへ書いてしまうので、初期状態へ戻す。
    // 未保存の編集は、人が確認で答えた経路（Project 窓の切り替え）は呼び出し側が先に捨てている。
    // ここへ来るその他（MCP の open_project・ランチャー）では編集を消さず、パスだけ外す。
    ResetToolDocsForProjectChange(/*discardContent=*/false);

    Sub<ProjectState>().loadInfo            = info;
    m_loadIsNew           = isNew;
    m_loading             = true;
    m_showLauncher        = false;
    m_loadProjectStarted  = false;
    m_loadSceneWaitFrames = 0;
    m_loadSpinTime        = 0.0f;
    m_loadThreadDone      = false;
    m_loadStatus          = isNew ? "プロジェクトを作成中..." : "プロジェクトを読み込み中...";

    // プロジェクト固有のビルド設定(ゲーム名/解像度/出力先)を復元。無ければ既定へリセット。
    if (m_editorCtx)
        LoadProjectBuildConfig(*m_editorCtx, info.rootDir);

    // ローディングのくるくるは専用スレッドのスプラッシュ窓に任せる(起動時と同じ仕組み)。
    // メインスレッドがシーンロードやマテリアルサムネイル生成(同期テクスチャデコード)で
    // ブロックしてもアニメが止まらない(ImGui側の演出はフレームが止まると固まるため)。
    SplashScreen::ShowProjectLoad(kEngineName,
                                  std::string("v") + kEngineVersion,
                                  PathResolver::AssetsDir() + "editor/icons/logo.png",
                                  info.name, isNew);
    SplashScreen::SetProjectInfo(info.name, info.defaultScene);
    if (isNew) SplashScreen::SetStage(splash::Stage::ProjectCreate);
    else SplashScreen::SetStatus(m_loadStatus);

    // ロードが終わるまでメインウィンドウを隠す。ロード中に古いシーンやテンプレートが
    // 一瞬見えるのを防ぐ(表示はスプラッシュのみ。完了時に UpdateProjectLoad が再表示する)。
    // ★--background は隠さない/再表示しない（隠して Show し直すと、表示のたびに Z オーダーや
    //   最小化状態が変わりうる。スプラッシュも出さない設定なので隠す理由が無い）。
    if (m_window && m_window->GetHwnd() && !m_window->IsBackground()
        && IsWindowVisible(m_window->GetHwnd()))
        ShowWindow(m_window->GetHwnd(), SW_HIDE);

    if (isNew)
    {
        // ディスク作成（フォルダ生成・テンプレ書き出し）はワーカースレッドで
        m_loadThreadRunning = true;
        ProjectInfo copy = info;
        m_loadThread = std::thread([this, copy]()
        {
            CrashHandler::PrepareThread();
            Project::CreateDefaultStructure(copy);
            std::string projPath =
                (std::filesystem::path(copy.rootDir) / (copy.name + ".dx12proj")).string();
            std::error_code projEc;
            if (!std::filesystem::exists(projPath, projEc))   // 既存の .dx12proj は上書きしない
                Project::Save(copy, projPath);
            ProjectManager::AddToRecents(copy);
            m_loadThreadDone = true;
        });
    }
    else
    {
        // 既存プロジェクト: 重い CPU 処理は無い（シーンの GPU ロードは本スレッドで）
        m_loadThreadRunning = false;
        m_loadThreadDone    = true;
    }
}

void Application::UpdateProjectLoad(f32 dt)
{
    if (!m_loading) return;
    m_loadSpinTime += dt;

    // フェーズ1: 作成スレッドの完了待ち
    if (m_loadThreadRunning)
    {
        if (!m_loadThreadDone.load()) return;  // まだ作成中（スピナー回し続ける）
        if (m_loadThread.joinable()) m_loadThread.join();
        m_loadThreadRunning = false;
    }

    // フェーズ2: LoadProject を一度だけ発火（次フレームの Render で実シーンロード）
    if (!m_loadProjectStarted)
    {
        // ★Play 中のままプロジェクトを切り替えない。Play 開始時のスナップショット（m_playSceneJson）と
        //   保存先（m_playScenePathSnapshot）が前のプロジェクトのまま残り、次の Stop で
        //   **前のシーンが新しいプロジェクトの assets 基準で復元**される（モデルのパスが解決できず
        //   モデル付きエンティティが落ちる）うえ、保存先も前のシーンに戻るので、直後の自動保存で
        //   前のプロジェクトのシーンが欠けた状態で上書きされていた（2026-10-02 に実際に 8→6 体）。
        //   assets がまだ前のプロジェクトを指しているここで Stop する。保留中の Stop 要求は
        //   Run() 側が「既に Editor なら何もしない」で消化し、保留中の Play は読み込み完了まで持ち越される
        //   （どちらも MCP の遅延応答はそこで返る）。
        if (m_engineMode == EngineMode::Playing && !m_playSceneJson.empty())
        {
            Logger::Info("プロジェクトを切り替える前に Play を停止します");
            EnterEditorMode();
        }

        m_loadStatus = "シーンを読み込み中...";
        SplashScreen::SetStage(splash::Stage::ProjectScene);
        LoadProject(Sub<ProjectState>().loadInfo);
        m_loadProjectStarted  = true;
        m_loadSceneWaitFrames = 2;  // pending* が Render で消化されるまで猶予
        return;
    }

    // フェーズ3: シーンロード（pending* と段階ロードのジョブ）が消化されたら次へ
    // ローディング画面とスプラッシュに「今どのアセットを読んでいるか」を出す。
    // 総数と件数だけだと、1 件に数秒かかる初回の BC 圧縮で固まったように見える。
    if (Sub<LoadingState>().sceneLoadJob)
    {
        const SceneLoadJob& job = *Sub<LoadingState>().sceneLoadJob;
        char buf[320];
        if (!job.assets.empty())
        {
            const size_t slash = job.current.find_last_of('/');
            const char* base = (slash == std::string::npos)
                             ? job.current.c_str() : job.current.c_str() + slash + 1;
            // %を先頭に出す。スプラッシュは横に長いので、割合 → 件数 → ファイル名の順。
            // 件数 = Commit 済みのテクスチャ + 読み終えたモデル（テクスチャはワーカーで準備して予算つきで Commit する）
            const size_t total = job.texTotal + job.modelsTotal;
            const size_t texDone = job.texTotal > job.texPending ? job.texTotal - job.texPending : 0;
            const size_t done = job.prepStarted ? (texDone + job.modelsDone) : job.next;
            const size_t denom = job.prepStarted && total > 0 ? total : job.assets.size();
            const int pct = static_cast<int>(
                static_cast<f64>(done) / static_cast<f64>(denom) * 100.0 + 0.5);
            snprintf(buf, sizeof(buf), "アセットを読み込み中... %d%%  (%zu / %zu)  %s",
                     pct, done, denom, base);
        }
        else if (job.needsScan)
        {
            snprintf(buf, sizeof(buf), "シーンを解析中...");
        }
        else
        {
            snprintf(buf, sizeof(buf), "シーンを構築中...");
        }
        m_loadStatus = buf;
        if (!job.assets.empty())
        {
            SplashScreen::SetStage(splash::Stage::ProjectAssets, m_loadStatus);
            SplashScreen::SetStageProgress(static_cast<float>(job.next) / static_cast<float>(job.assets.size()));
        }
        else
        {
            SplashScreen::SetStatus(m_loadStatus);
        }
    }

    bool pendingScene = !m_editorCtx->pendingLoadPath.empty() || m_editorCtx->pendingNewScene
                     || Sub<LoadingState>().sceneLoadJob != nullptr;
    if (m_loadSceneWaitFrames > 0) --m_loadSceneWaitFrames;
    if (m_loadSceneWaitFrames == 0 && !pendingScene)
    {
        // フェーズ4: マテリアル球体サムネイルの事前生成が終わるまでローディング画面を維持する
        // (実際の生成は Render() 内の RenderPendingThumbnails が毎フレーム数件ずつ進める。
        //  エディタが開いてからアセットブラウザで初表示した瞬間に重くなるのを防ぐ)。
        if (m_materialEditorPanel)
        {
            const size_t remaining =
                m_materialEditorPanel->GetPreviewRenderer().GetPendingThumbnailCount();
            if (remaining > 0)
            {
                char buf[128];
                snprintf(buf, sizeof(buf),
                         "マテリアルを読み込み中... (%zu / %zu)",
                         m_matThumbPreloadTotal - remaining, m_matThumbPreloadTotal);
                m_loadStatus = buf;
                SplashScreen::SetStage(splash::Stage::ProjectMaterials, m_loadStatus);
                if (m_matThumbPreloadTotal > 0)
                    SplashScreen::SetStageProgress(static_cast<float>(m_matThumbPreloadTotal - remaining) / static_cast<float>(m_matThumbPreloadTotal));
                return;
            }
        }

        m_loading            = false;
        m_loadProjectStarted = false;
        m_editorCtx->buildCompleteFlash = 1.5f;

        // ★ここから先はエディタが操作できる状態。プロジェクト内の全シーンのテクスチャを
        //   バックグラウンドで圧縮しておく（優先度は BELOW_NORMAL なので操作の邪魔をしない）。
        //   ロード画面を閉じた【後】に始めるのが要点で、ここより前に始めると
        //   「起動が遅くなった」に見えてしまう。
        BeginAssetPrewarm();

        // キー割り当てはプロジェクト単位（保存先が PathResolver::BaseDir() 基準なので、
        // プロジェクトルートが確定したここで読む）。無ければ既定のまま。
        LoadActionBindings();
        ApplyUserActionBindings();   // %APPDATA% 側のユーザー上書きを重ねる
        // 物理ハードウェア（assets/hardware.json。無ければ空設定）。プロジェクトを切り替えたら Shutdown→Initialize になる。
        // ★ゲームモードは BeginProjectLoad を通らないので Application::Initialize 側にも同じ呼び出しがある。
        InitHardware();

        // ロード完了: 隠していたメインウィンドウを出してからスプラッシュを閉じる
        // (順序を逆にすると一瞬何も表示されない空白ができる)。
        // 起動直後の遅延表示(--project直開き等でまだ未表示)もここで役目を引き継ぐ。
        // ★ヘッドレスでは窓を出さない。ここを素通しにすると --headless でも窓が出て、
        //   人が作業している画面を奪う（そもそもそれを避けるための機能）。
        m_deferredFirstShow = false;
        SplashScreen::SetStage(splash::Stage::ProjectFinalize);
        if (const std::string prof = loadprof::TakeSummary(); !prof.empty())
            Logger::Info("読み込みの内訳（裏のスレッドも含む延べ）: {}", prof);
        // メイン窓は ready の演出のあとにスプラッシュが呼ぶ（PumpMainThread）。スプラッシュが無ければ即出す。
        // ★ヘッドレスでは窓を出さない（人の作業している画面を奪わない）。
        // 引き継ぎ（W2 BD-B5）: 目標はエディタのタイトルバーのロゴ。読み込み中は窓を隠していたので、前回の位置（無ければ既定位置）で飛び、窓が出たあと Application.cpp が補正する
        if (m_window && !m_headless) splash::PublishHandoffTarget(m_window->GetHwnd(), false);
        SplashScreen::Finish([this]
        {
            if (!m_window || m_headless) return;
            splash::PublishHandoffTarget(m_window->GetHwnd(), false);
            m_window->Show();
        });

        // --scene: プロジェクトを開き終えた直後に指定シーンを開く。
        // ★ここで直接ロードせず pending にする。この関数はロード完了処理の途中なので、
        //   入れ子でロードを始めると currentScenePath とジョブの状態が食い違う。
        if (!m_startupScene.empty() && !m_startupScenePending)
        {
            m_startupScenePending = true;
            m_editorCtx->pendingLoadPath = PathResolver::AssetsDir() + m_startupScene;
            m_editorCtx->pendingLoadSkipConfirm = true;   // 未保存モーダルを出さない（AI は押せない）
            Logger::Info("起動シーンを開きます: {}", m_startupScene);
        }
    }
}

// ===== ランチャーのサムネイル =====
void Application::RequestProjectThumbnail(bool force)
{
    if (m_isGameMode || Sub<ProjectState>().projectInfo.rootDir.empty()) return;
    m_thumbRequested = true;
    m_thumbForce = m_thumbForce || force;
}

void Application::UpdateProjectThumbnail(f32 dt)
{
    ServiceGhScreenshot();   // GitHub 窓の「不具合を報告」（フレーム境界で撮る）
    if (m_isGameMode || m_loading || !m_sceneRT) { m_thumbRequested = false; return; }
    const std::string root = Sub<ProjectState>().projectInfo.rootDir;
    if (root.empty()) { m_thumbRequested = false; return; }
    const std::string thumbPath = launcher::ThumbnailPath(root);

    // 自動: プロジェクトを開いて数秒後（絵が安定してから）、サムネイルがまだ無ければ 1 度だけ撮る。
    if (!m_showLauncher && m_engineMode == EngineMode::Editor)
    {
        if (m_thumbAutoRoot != root) { m_thumbAutoRoot = root; m_thumbAutoTimer = 0.0f; m_thumbAutoDone = false; }
        if (!m_thumbAutoDone)
        {
            m_thumbAutoTimer += dt;
            if (m_thumbAutoTimer > 6.0f)
            {
                m_thumbAutoDone = true;
                std::error_code ec;
                if (!std::filesystem::exists(launcher::PathFromUtf8(thumbPath), ec)) { m_thumbRequested = true; }
            }
        }
    }
    if (!m_thumbRequested) return;

    const bool force = m_thumbForce;
    // Play 中は撮らない（ゲーム画面は別物で、読み戻しの GPU 待ちがゲームを止める）。
    if (m_engineMode != EngineMode::Editor && !force) { m_thumbRequested = false; return; }
    // 保存のたびに撮るとディスクと GPU の無駄なので、通常要求は前回から 45 秒以上あけて 1 回だけ。
    const u64 now = GetTickCount64();
    if (!force && m_thumbLastTick != 0 && now - m_thumbLastTick < 45000ull) { m_thumbRequested = false; return; }
    m_thumbRequested = false;
    m_thumbForce = false;

    std::vector<u8> bgra;
    u32 w = 0, h = 0;
    std::string err;
    if (!ReadbackSceneBgra(bgra, w, h, err))
    {
        Logger::Warn("サムネイルの撮影に失敗しました（{}）", err);
        return;
    }
    const launcher::ThumbCrop crop = launcher::CenterCrop16x9(static_cast<int>(w), static_cast<int>(h));
    if (crop.w <= 0 || crop.h <= 0) return;
    // 小さいビューポートは拡大しない（元の大きさまで）。
    const int dw = (std::min)(launcher::kThumbW, crop.w);
    const int dh = (std::max)(1, dw * 9 / 16);
    const std::vector<u8> thumb = launcher::DownscaleBgra(bgra.data(), static_cast<int>(w), static_cast<int>(h),
                                                          static_cast<int>(w) * 4, crop, dw, dh);
    // 暗転中・ロード直後の真っ黒 / 単色は、前の良いサムネイルを上書きしない。
    if (launcher::ThumbnailLooksBlank(thumb, dw, dh))
    {
        Logger::Info("サムネイル: 暗転または単色のため更新しません");
        return;
    }
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path out = launcher::PathFromUtf8(thumbPath);
    fs::create_directories(out.parent_path(), ec);
    const fs::path tmp = out.wstring() + L".tmp";
    if (!WriteBgraPng(tmp.wstring(), thumb.data(), static_cast<u32>(dw), static_cast<u32>(dh), err))
    {
        Logger::Warn("サムネイルの書き出しに失敗しました（{}）", err);
        fs::remove(tmp, ec);
        return;
    }
    fs::rename(tmp, out, ec);
    if (ec) { fs::remove(out, ec); ec.clear(); fs::rename(tmp, out, ec); }
    if (!ec) { m_thumbLastTick = now; Logger::Info("サムネイルを更新しました: {}", thumbPath); }
}

bool Application::SaveSceneForGit()
{
    if (!m_editorCtx || !m_scene) return true;
    if (m_engineMode != EngineMode::Editor)
    {
        // Play 中のシーンは物理や Lua で変化している。それをファイルへ保存してコミットしないよう、操作ごと止める。
        m_editorCtx->Notify(ui::ToastKind::Warn, "Play を止めてから実行してください");
        return false;
    }
    if (m_editorCtx->IsSceneDirty() && !m_editorCtx->currentScenePath.empty())
    {
        if (!SceneSerializer::Save(*m_scene, m_editorCtx->currentScenePath, PathResolver::AssetsDir()))
        {
            m_editorCtx->Notify(ui::ToastKind::Error, "シーンを保存できなかったため、操作を中止しました");
            return false;
        }
        MarkSceneClean();
    }
    return true;
}

bool Application::RunGitAsync(const std::string& label, std::function<GitResult()> task, bool isLogin, bool treeChange)
{
    if (Sub<GitState>().gitOpRunning) return false;                   // 同時実行は1本だけ（ボタンも無効化済み）
    // GitHub 窓の書き込み（PR・リリースなど）が走っている間は、ブランチ切り替え・push・pull・コミットなどを走らせない
    if (GitHubPanel::WriteBusy())
    {
        if (m_editorCtx) m_editorCtx->Notify(ui::ToastKind::Warn, "GitHub への書き込みが実行中のため、「" + label + "」は今は実行できません。終わってからやり直してください");
        return false;
    }

    // 1-E: 作業ツリーを書き換える操作の前に、未保存のシーンをディスクへ出す。
    //   こうしておけば「自分の編集」と「取り込んだ変更」がぶつからず、取り込んだ後は黙って読み直せる。
    if (treeChange && !SaveSceneForGit()) return false;

    if (Sub<GitState>().gitThread.joinable()) Sub<GitState>().gitThread.join();     // 前回スレッドを回収してから再利用

    Sub<GitState>().gitOpRunning = true;
    Sub<GitState>().gitOpIsLogin = isLogin;
    Sub<GitState>().gitOpLabel   = label;
    Sub<GitState>().gitOpStatus  = GitOpStatus::Running;
    Sub<GitState>().gitSpin      = 0.0f;
    Sub<GitState>().gitOpTreeChangeRunning = treeChange;
    Sub<GitState>().gitCancel.store(false);
    { std::lock_guard<std::mutex> lk(Sub<GitState>().gitProgMutex); Sub<GitState>().gitProgress.clear(); }
    Sub<GitState>().gitLargeBlocked.clear();
    Sub<GitState>().gitLargeWarned.clear();
    Sub<GitState>().gitLastPushError = gitparse::PushErrorKind::None;
    Sub<GitState>().gitSvc.SetBusy(true);
    Sub<GitState>().gitOpDone.store(false);

    // task はワーカー上で git/gh の子プロセスのみ叩く（ImGui/シーン/GPU には触れない）。
    // 結果を m_gitPending* に書いてから done を立てる＝メインは done 観測後にだけ読む。
    // 段階 4-B: 作業ツリーを書き換える操作（プル・チェックアウト・マージ・破棄・リセット・stash・PR のチェックアウトなど）の
    // 直前に、今の状態を保存点にする（ユーザーのブランチ・インデックス・作業ツリーには触れない。変更が無ければ何もしない）。
    const std::string ckptRoot = treeChange ? Sub<ProjectState>().projectInfo.rootDir : std::string();
    Sub<GitState>().gitThread = std::thread([this, task = std::move(task), ckptRoot, label]() {
        CrashHandler::PrepareThread();
        if (!ckptRoot.empty())
        {
            // 時間の上限は 20 秒。キャンセルも効く。作れなかったら保存点なしで操作を続け、終わったときにトーストで知らせる。
            const auto r = gitcheckpoint::CreateBeforeOperation(ckptRoot, label, &Sub<GitState>().gitCancel, 20000);
            if (r == gitcheckpoint::BeforeOpResult::TimedOut) Sub<GitState>().gitCkptTimedOut.store(true);
        }
        GitResult r = task();
        Sub<GitState>().gitPendingOutput = std::move(r.output);
        Sub<GitState>().gitPendingOk     = r.ok();
        Sub<GitState>().gitPendingExit   = r.exitCode;
        Sub<GitState>().gitPendingLarge  = std::move(r.largeBlocked);
        Sub<GitState>().gitPendingWarned = std::move(r.largeWarned);
        Sub<GitState>().gitOpDone.store(true);                         // RELEASE: 結果を最後に公開
    });
    return true;
}

// ネットワーク操作（プッシュ・プル・フェッチ・クローン）の設定。時間制限なし・キャンセル可・進捗行をバナーへ流す。
GitRunOptions Application::GitNetOptions()
{
    Sub<GitState>().gitOpCancellable = true;
    return GitIntegration::NetworkOptions(&Sub<GitState>().gitCancel, [this](std::string_view chunk)
    {
        // git の進捗は "\r" で同じ行を上書きしてくる。最後の空でない行だけ残す。
        std::string last;
        size_t pos = 0;
        while (pos <= chunk.size())
        {
            size_t e = chunk.find_first_of("\r\n", pos);
            if (e == std::string_view::npos) e = chunk.size();
            if (e > pos) last.assign(chunk.substr(pos, e - pos));
            pos = e + 1;
        }
        if (last.empty()) return;
        std::lock_guard<std::mutex> lk(Sub<GitState>().gitProgMutex);
        Sub<GitState>().gitProgress = std::move(last);
    });
}

// ===== シーンのディスク上の変化の検知（1-E）=====
//
// 「自分が知っているディスク上の版」（シーンファイル + 分割シーンのセルファイル）を baseline として持ち、
// git の操作（プル・ブランチ切替・マージ・競合解消）の後や、外のツールでファイルが変わったときに突き合わせる。
// 比較は サイズ+更新時刻 → 違うときだけ中身のハッシュ（FNV-1a 64）。一致していれば何もしない。

namespace
{
std::uint64_t HashFileFnv1a(const std::filesystem::path& p)
{
    std::ifstream f(p, std::ios::binary);
    if (!f) return 0;
    std::uint64_t h = 1469598103934665603ull;
    std::vector<char> buf(1 << 20);
    while (f)
    {
        f.read(buf.data(), static_cast<std::streamsize>(buf.size()));
        const std::streamsize n = f.gcount();
        for (std::streamsize i = 0; i < n; ++i)
        {
            h ^= static_cast<unsigned char>(buf[static_cast<size_t>(i)]);
            h *= 1099511628211ull;
        }
    }
    return h == 0 ? 1 : h;   // 0 は「ハッシュ未計算」の印に使うので避ける
}
constexpr std::uint64_t kSceneHashLimitBytes = 64ull * 1024 * 1024;   // これを超える合計はハッシュせず、サイズ+更新時刻だけで比べる
constexpr int kMergeCountPending = (std::numeric_limits<int>::min)();  // マージの取り込み件数を数えている最中の印
} // namespace

bool Application::GitTreeOpBusy() const
{
    return Sub<GitState>().gitOpRunning && Sub<GitState>().gitOpTreeChangeRunning;
}

std::vector<SceneDiskFile> Application::SnapshotSceneDisk(const std::string& scenePath,
                                                                       const std::vector<SceneDiskFile>* reuse,
                                                                       bool computeHash) const
{
    namespace fs = std::filesystem;
    std::vector<SceneDiskFile> out;
    std::error_code ec;
    std::vector<fs::path> paths;
    paths.emplace_back(fs::path(scenePath));
    const fs::path parts = fs::path(scenepart::PartsDirFor(scenePath));
    if (!parts.empty() && fs::is_directory(parts, ec))
    {
        std::vector<fs::path> cells;
        for (fs::directory_iterator it(parts, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec))
            if (it->is_regular_file(ec)) cells.push_back(it->path());
        std::sort(cells.begin(), cells.end());
        paths.insert(paths.end(), cells.begin(), cells.end());
    }

    std::uint64_t total = 0;
    for (const fs::path& p : paths)
    {
        SceneDiskFile f;
        f.path = p.generic_string();
        ec.clear();
        f.exists = fs::is_regular_file(p, ec);
        if (f.exists)
        {
            f.size  = static_cast<std::uint64_t>(fs::file_size(p, ec));
            f.mtime = static_cast<std::int64_t>(fs::last_write_time(p, ec).time_since_epoch().count());
            total  += f.size;
        }
        out.push_back(std::move(f));
    }
    if (!computeHash || total > kSceneHashLimitBytes) return out;   // stat だけ / 大きいシーンはハッシュしない（hash=0 のまま）

    for (size_t i = 0; i < out.size(); ++i)
    {
        SceneDiskFile& f = out[i];
        if (!f.exists) continue;
        if (reuse)
            for (const SceneDiskFile& o : *reuse)
                if (o.path == f.path && o.exists && o.size == f.size && o.mtime == f.mtime && o.hash != 0) { f.hash = o.hash; break; }
        if (f.hash == 0) f.hash = HashFileFnv1a(fs::path(paths[i]));
    }
    return out;
}

void Application::RecordSceneDiskBaseline()
{
    if (!m_editorCtx || m_editorCtx->currentScenePath.empty()) { Sub<GitState>().sceneDiskValid = false; return; }
    Sub<GitState>().sceneDiskPath  = m_editorCtx->currentScenePath;
    Sub<GitState>().sceneDisk      = SnapshotSceneDisk(Sub<GitState>().sceneDiskPath, nullptr);
    Sub<GitState>().sceneDiskValid = true;
    Sub<GitState>().sceneGonePending = false;
    Sub<GitState>().sceneGoneRecheck = -1.0f;
}

void Application::ReloadSceneFromDisk(bool backupOwn)
{
    namespace fs = std::filesystem;
    if (!m_editorCtx || !m_scene) return;
    const std::string path = m_editorCtx->currentScenePath;
    std::string note = "取り込んだ変更でシーンを読み直しました";
    if (backupOwn)
    {
        // 自分の版は .dx12/backups/ へ退避してから読み直す（退避に失敗したら読み直さない＝自分の編集を失わない）
        std::error_code ec;
        const std::string dir = McpBackupDir();
        fs::create_directories(dir, ec);
        const std::time_t t = std::time(nullptr);
        std::tm tmv{};
        localtime_s(&tmv, &t);
        char stamp[32];
        std::strftime(stamp, sizeof(stamp), "%Y%m%d_%H%M%S", &tmv);
        const std::string stem = fs::path(path).stem().string();
        const std::string backup = dir + "conflict_" + stem + "_" + stamp + ".json";
        if (!SceneSerializer::Save(*m_scene, backup, PathResolver::AssetsDir()))
        {
            m_editorCtx->Notify(ui::ToastKind::Error, "自分の版を退避できなかったため、読み直しを中止しました");
            Sub<GitState>().sceneChangeModal = false;
            return;
        }
        note = "シーンを読み直しました。自分の版は " + backup + " に退避しました";
        Logger::Info("シーンを読み直しました（自分の版の退避先: {}）", backup);
    }
    m_editorCtx->pendingLoadPath        = path;
    m_editorCtx->pendingLoadSkipConfirm = true;
    Sub<GitState>().sceneChangeModal = false;
    m_editorCtx->Notify(ui::ToastKind::Info, note);
}

void Application::RenderSceneDiskChangeModal()
{
    if (!Sub<GitState>().sceneChangeModal) return;
    const char* kName = "シーンがディスク上で変わりました###sceneDiskChanged";
    if (!ImGui::IsPopupOpen("###sceneDiskChanged")) ImGui::OpenPopup(kName);
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal(kName, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        ImGui::PushTextWrapPos(ui::Px(460.0f));
        ImGui::TextUnformatted("開いているシーンのファイルが、エディタの外（Git の操作など）で書き換わりました。");
        if (m_editorCtx && m_editorCtx->IsSceneDirty())
            ImGui::TextUnformatted("このエディタには、まだ保存していない自分の編集があります。");
        else
            ImGui::TextUnformatted("このまま保存すると、外で変わった内容を上書きします。");
        ImGui::Spacing();
        ImGui::TextDisabled("どちらかを選ぶまで、保存と AI 連携の自動保存は止めています。「自分の版を残す」を選ぶと、次の保存でディスクを上書きします。");
        ImGui::PopTextWrapPos();
        ImGui::Spacing();
        if (ImGui::Button("読み直す（自分の版はバックアップへ退避）"))
        {
            ReloadSceneFromDisk(/*backupOwn=*/true);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("自分の版を残す"))
        {
            // 以後は今のディスクの版を「知っている版」にする（次に保存すると、自分の版でディスクを上書きする）
            RecordSceneDiskBaseline();
            Sub<GitState>().sceneChangeModal = false;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

bool Application::SceneChangedOnDisk(std::vector<SceneDiskFile>* outNow)
{
    if (!m_editorCtx || m_editorCtx->currentScenePath.empty()) return false;
    const std::string cur = m_editorCtx->currentScenePath;
    if (!Sub<GitState>().sceneDiskValid || Sub<GitState>().sceneDiskPath != cur) return false;   // 比べる相手が無い

    // 1) stat（サイズ・更新時刻）だけで比べる。ファイルは読まない。
    const auto sameStat = [](const std::vector<SceneDiskFile>& a, const std::vector<SceneDiskFile>& b)
    {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i)
        {
            if (a[i].path != b[i].path || a[i].exists != b[i].exists) return false;
            if (a[i].exists && (a[i].size != b[i].size || a[i].mtime != b[i].mtime)) return false;
        }
        return true;
    };
    if (sameStat(Sub<GitState>().sceneDisk, SnapshotSceneDisk(cur, nullptr, /*computeHash=*/false))) return false;

    // 2) stat が違うときだけ中身のハッシュで確かめる。ハッシュがある側同士ならハッシュで、無ければサイズ+更新時刻で比べる。
    std::vector<SceneDiskFile> now = SnapshotSceneDisk(cur, &Sub<GitState>().sceneDisk);
    const auto sameContent = [](const std::vector<SceneDiskFile>& a, const std::vector<SceneDiskFile>& b)
    {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i)
        {
            if (a[i].path != b[i].path || a[i].exists != b[i].exists) return false;
            if (!a[i].exists) continue;
            if (a[i].size != b[i].size) return false;
            if (a[i].hash != 0 && b[i].hash != 0) { if (a[i].hash != b[i].hash) return false; }
            else if (a[i].mtime != b[i].mtime) return false;
        }
        return true;
    };
    if (sameContent(Sub<GitState>().sceneDisk, now))
    {
        Sub<GitState>().sceneDisk = std::move(now);   // 中身は同じで更新時刻だけ違う（touch など）。基準を直して、次から stat だけで済ませる
        return false;
    }
    if (outNow) *outNow = std::move(now);
    return true;
}

bool Application::McpSceneSaveBlocked(std::string& message, std::string& errorName)
{
    if (GitTreeOpBusy())
    {
        message = "Git の操作が終わるまでお待ちください（Git 窓の操作が実行中です）";
        errorName = "E_GIT_BUSY";
        return true;
    }
    if (Sub<GitState>().sceneChangeModal)
    {
        message = "シーンがディスク上で変わった確認が出ています。人の選択が終わるまで保存・Git 操作はできません";
        errorName = "E_SCENE_CONFLICT";
        return true;
    }
    std::vector<SceneDiskFile> now;
    if (SceneChangedOnDisk(&now) && !(now.size() >= 1 && !now[0].exists))
    {
        message = "シーンのファイルがエディタの外で変わっているため、保存すると上書きしてしまいます。open_scene で読み直してから編集してください";
        errorName = "E_SCENE_CONFLICT";
        return true;
    }
    return false;
}

// 人の保存の直前の確認。ディスク上のシーンが外部（Git の操作・別のツール）で変わっていたら、確認を出して保存を止める。
bool Application::ConfirmSceneNotChangedOnDisk()
{
    if (!m_editorCtx) return false;
    std::vector<SceneDiskFile> now;
    if (!SceneChangedOnDisk(&now)) return false;
    // ファイルが消えているだけなら、保存すればファイルが戻る。止めない。
    if (!now.empty() && !now[0].exists) return false;
    Sub<GitState>().sceneChangeModal = true;
    m_editorCtx->Notify(ui::ToastKind::Warn, "シーンのファイルがエディタの外で変わっています。確認してから保存してください");
    return true;
}

void Application::UpdateGitSceneSync(f32 dt)
{
    if (!m_editorCtx || !m_scene || m_isGameMode || m_showLauncher || m_loading || Sub<LoadingState>().sceneLoadJob) return;
    if (m_engineMode != EngineMode::Editor || Sub<ProjectState>().projectInfo.rootDir.empty()) return;
    if (Sub<GitState>().sceneChangeModal) return;
    if (!m_editorCtx->pendingLoadPath.empty() || m_editorCtx->pendingNewScene) return;
    // Git の操作が走っている間は何も確かめない（途中経過のファイルを見て誤判定しない）。
    // 終わったら（UpdateGitOp が Sub<GitState>().sceneCheckPending を立てる）1 回だけ確かめる。
    if (Sub<GitState>().gitOpRunning) return;

    // Git 窓が開いていなくても動く。シーン本体と .parts を stat（サイズ・更新時刻）で見るだけの軽い確認を約 1 秒ごとに回す。
    // 中身のハッシュは、stat が変わったときだけ計算する（SceneChangedOnDisk）。
    bool check = false;
    if (Sub<GitState>().sceneCheckPending)
    {
        check = true;                                           // 取り込む操作が終わった直後は、すぐ確かめる
    }
    else if (Sub<GitState>().sceneGoneRecheck >= 0.0f)
    {
        Sub<GitState>().sceneGoneRecheck -= dt;                               // 「ファイルが無い」を見た後の再確認待ち
        if (Sub<GitState>().sceneGoneRecheck < 0.0f) check = true;
    }
    else
    {
        Sub<GitState>().sceneStatTimer -= dt;
        if (Sub<GitState>().sceneStatTimer <= 0.0f) { Sub<GitState>().sceneStatTimer = 1.0f; check = true; }
    }
    if (!check) return;
    Sub<GitState>().sceneCheckPending = false;

    const std::string cur = m_editorCtx->currentScenePath;
    if (cur.empty()) return;
    if (!Sub<GitState>().sceneDiskValid || Sub<GitState>().sceneDiskPath != cur) { RecordSceneDiskBaseline(); return; }   // 比べる相手が無い（別のシーンへ移った等）

    std::vector<SceneDiskFile> now;
    if (!SceneChangedOnDisk(&now))
    {
        Sub<GitState>().sceneGonePending = false;   // 変わっていない（消えていたファイルが戻った場合を含む）
        return;
    }

    const bool dirty = m_editorCtx->IsSceneDirty();
    const bool gone  = !now.empty() && !now[0].exists;
    if (gone)
    {
        // checkout の途中などで一瞬だけ消えて見えることがある。すぐ既定シーンへ切り替えず、500ms 後にもう一度確かめる。
        if (!Sub<GitState>().sceneGonePending)
        {
            Sub<GitState>().sceneGonePending = true;
            Sub<GitState>().sceneGoneRecheck = 0.5f;
            return;
        }
        Sub<GitState>().sceneGonePending = false;
        Sub<GitState>().sceneDisk = now;
        if (dirty) return;   // 未保存の編集があるなら黙って消さない（保存し直せばファイルが戻る）
        // シーンのファイルが無くなった（別のブランチに無いなど）→ プロジェクトの既定シーン。無ければ新しいシーン。
        namespace fs = std::filesystem;
        const std::string rel  = Sub<ProjectState>().projectInfo.defaultScene.empty() ? "scenes/default.json" : Sub<ProjectState>().projectInfo.defaultScene;
        const std::string full = PathResolver::AssetsDir() + rel;
        std::error_code ec;
        if (fs::exists(full, ec) && full != cur)
        {
            m_editorCtx->pendingLoadPath        = full;
            m_editorCtx->pendingLoadSkipConfirm = true;
        }
        else
        {
            fs::create_directories(fs::path(full).parent_path(), ec);
            m_editorCtx->pendingNewScenePath        = full;
            m_editorCtx->pendingNewScene            = true;
            m_editorCtx->pendingNewSceneSkipConfirm = true;
        }
        m_currentSceneRel = rel;
        m_editorCtx->Notify(ui::ToastKind::Warn, "開いていたシーンのファイルが無くなったため、既定のシーンを開きました");
        return;
    }

    Sub<GitState>().sceneGonePending = false;
    if (dirty)
    {
        // AI が繋がっているセッションではモーダルを出さない（AI は押せずに固まる）。自分の版を退避して読み直す（OnSceneLoadFailed と同じ流儀）。
        if (m_editorCtx->aiSessionEver) { ReloadSceneFromDisk(/*backupOwn=*/true); return; }
        Sub<GitState>().sceneChangeModal = true;   // 自分の編集と取り込んだ変更がぶつかる → 本人に選んでもらう
        return;
    }
    Sub<GitState>().sceneDisk = now;
    m_editorCtx->pendingLoadPath        = cur;
    m_editorCtx->pendingLoadSkipConfirm = true;
    m_editorCtx->Notify(ui::ToastKind::Info, "取り込んだ変更でシーンを読み直しました");
}

// ワーカーが作った Git の状態を、UI が読むメンバへ写す（メインスレッド。git は起動しない）
void Application::AdoptGitSnapshot(const GitSnapshot& s)
{
    Sub<GitState>().gitHasSnap      = true;
    Sub<GitState>().gitChecked      = s.envChecked;
    Sub<GitState>().gitAvailable    = s.gitAvailable;
    Sub<GitState>().ghAvailable     = s.ghAvailable;
    Sub<GitState>().gitLfsInstalled = s.lfsInstalled;
    Sub<GitState>().gitRepoCache    = s.isRepo;
    Sub<GitState>().gitStatusError  = s.statusError;
    if (!s.isRepo)
    {
        if (m_editorCtx) m_editorCtx->gitBranch.clear();
        Sub<GitState>().gitBranchCache.clear(); Sub<GitState>().gitRemoteCache.clear(); Sub<GitState>().gitBranches.clear(); Sub<GitState>().gitBranchRefs.clear(); Sub<GitState>().gitChanges.clear();
        Sub<GitState>().gitConflicts.clear(); Sub<GitState>().gitMergeInProgress = false; Sub<GitState>().gitAhead = Sub<GitState>().gitBehind = -1;
        Sub<GitState>().gitRepoState = GitRepoState::None; Sub<GitState>().gitLfs = LfsInfo{}; Sub<GitState>().gitDetached = false; Sub<GitState>().gitUpstream.clear();
        return;
    }
    Sub<GitState>().gitChanges         = s.changes;
    Sub<GitState>().gitConflicts       = s.conflicts;
    Sub<GitState>().gitBranchCache     = s.branch;
    if (m_editorCtx) m_editorCtx->gitBranch = s.branch;
    Sub<GitState>().gitDetached        = s.detached;
    Sub<GitState>().gitUpstream        = s.upstream;
    Sub<GitState>().gitAhead           = s.ahead;
    Sub<GitState>().gitBehind          = s.behind;
    Sub<GitState>().gitRepoState       = s.repoState;
    Sub<GitState>().gitMergeInProgress = s.repoState == GitRepoState::Merging;
    Sub<GitState>().gitRemoteCache     = s.remoteUrl;
    Sub<GitState>().gitBranches        = s.branches;
    Sub<GitState>().gitBranchRefs      = s.branchRefs;
    Sub<GitState>().gitLfs             = s.lfs;
}

void Application::UpdateGitOp()
{
    // Git 窓が見えているフレームだけワーカーを動かす（RenderVersionControlWindow が Sub<GitState>().gitWinSeen を立てる）
    if (!Sub<GitState>().gitAutoFetchLoaded)
    {
        Sub<GitState>().gitAutoFetchLoaded = true;
        Sub<GitState>().gitAutoFetch = PersistGet("git_auto_fetch", 1.0) != 0.0;
        Sub<GitState>().gitSvc.SetAutoFetch(Sub<GitState>().gitAutoFetch, 300);
    }
    if (Sub<GitState>().gitSvcRoot != Sub<ProjectState>().projectInfo.rootDir)
    {
        Sub<GitState>().gitSvcRoot = Sub<ProjectState>().projectInfo.rootDir;
        Sub<GitState>().gitSvc.SetRoot(Sub<GitState>().gitSvcRoot);
        Sub<GitState>().gitHasSnap = false;                  // 前のプロジェクトの状態は見せない（次のスナップショットが来るまで「確認中」）
        Sub<GitState>().gitRepoCache = false;
        Sub<GitState>().gitOutput.clear();
        Sub<GitState>().gitOpStatus = Sub<GitState>().gitOpRunning ? Sub<GitState>().gitOpStatus : GitOpStatus::None;
    }
    // 段階 2: ステータスバーとアセットの印が常に最新であるよう、プロジェクトを開いている間は常に動かす
    //（ReadDirectoryChangesW + 300ms まとめ待ち。窓が閉じていても git を毎フレーム起動はしない）
    Sub<GitState>().gitSvc.SetActive(!Sub<ProjectState>().projectInfo.rootDir.empty());
    // 自動フェッチ（ネットワークに出る）は、Git 変更 / GitHub / Git チームのどれかの窓が見えている間だけ。
    // バッテリー駆動・最小化・Play 中は止める。LFS ロックの取得（GitTeamPanel::NoteVisible）も同じ 3 窓で動かす。
    {
        const bool anyGitWin = Sub<GitState>().gitWinSeen
            || (m_editorCtx && (m_editorCtx->showGitHub || m_editorCtx->showGitTeam));
        bool allowed = anyGitWin && m_engineMode == EngineMode::Editor;
        if (allowed && m_window && IsIconic(m_window->GetHwnd())) allowed = false;
        if (allowed)
        {
            SYSTEM_POWER_STATUS sps{};
            if (GetSystemPowerStatus(&sps) && sps.ACLineStatus == 0) allowed = false;
        }
        Sub<GitState>().gitSvc.SetFetchAllowed(allowed);
    }
    Sub<GitState>().gitWinSeen = false;

    GitSnapshot snap;
    if (Sub<GitState>().gitSvc.TakeSnapshot(snap)) { AdoptGitSnapshot(snap); GitUiAdopt(snap); }
    UpdateGitUi();

    // ステータスバーの追加表示: 今のブランチの PR の CI（段階 3）と競合の予報（段階 4）。窓が調べ済みの分だけ（ここで git / gh は起動しない）
    if (m_editorCtx)
    {
        auto& bar = m_editorCtx->gitBar;
        bar.extra.clear();
        bar.extraLevel = 0;
        if (!bar.text.empty())
        {
            std::string t; int lv = 0;
            if (GitHubPanel::CiForBranch(Sub<GitState>().gitBranchCache, t, lv))
            {
                bar.extra = t; bar.extraLevel = lv;
            }
            if (GitTeamPanel::ForecastForBar(t, lv))
            {
                if (!bar.extra.empty()) bar.extra += "  ";
                bar.extra += t;
                if (lv > bar.extraLevel) bar.extraLevel = lv;
            }
        }
    }

    int fetched = 0;
    if (Sub<GitState>().gitSvc.TakeFetchNotice(fetched) && m_editorCtx)
        m_editorCtx->Notify(ui::ToastKind::Info, "リモートに新しいコミットが " + std::to_string(fetched) + " 件あります（プルで取り込めます）");

    if (Sub<GitState>().gitOpRunning)
    {
        Sub<GitState>().gitSpin += m_gameClock.GetDeltaTime();
        if (Sub<GitState>().gitOpDone.load())                              // ACQUIRE: ワーカーが終わった
        {
            if (Sub<GitState>().gitThread.joinable()) Sub<GitState>().gitThread.join();
            Sub<GitState>().gitSvc.SetBusy(false);
            Sub<GitState>().gitOpCancellable = false;

            if (Sub<GitState>().gitOpIsLogin)
            {
                // ログイン/ユーザー確認: バナーは出さず GitHub 行(●/○)で表す。出力ログも汚さない。
                Sub<GitState>().ghUser        = Sub<GitState>().gitPendingOutput;        // 空=未ログイン
                Sub<GitState>().ghUserChecked = true;
                Sub<GitState>().gitOpIsLogin  = false;
                Sub<GitState>().gitOpStatus   = GitOpStatus::None;
                GitIntegration::InvalidateGitHubUserCache();
            }
            else
            {
                Sub<GitState>().gitOpStatus = Sub<GitState>().gitPendingOk ? GitOpStatus::Success : GitOpStatus::Failure;
                Sub<GitState>().gitOutput   = Sub<GitState>().gitPendingOutput.empty()
                              ? (Sub<GitState>().gitPendingOk ? "完了" : "失敗（出力なし）")
                              : Sub<GitState>().gitPendingOutput;
                if (Sub<GitState>().gitPendingExit == kGitExitLargeFile) Sub<GitState>().gitLargeBlocked = std::move(Sub<GitState>().gitPendingLarge);
                Sub<GitState>().gitLargeWarned = std::move(Sub<GitState>().gitPendingWarned);   // 50MB 台の警告は、コミットが通ったときも見せる
                if (!Sub<GitState>().gitPendingOk && (Sub<GitState>().gitOpLabel.find("プッシュ") != std::string::npos
                                     || Sub<GitState>().gitOpLabel.find("リポジトリ作成") != std::string::npos))
                    Sub<GitState>().gitLastPushError = gitparse::ClassifyPushError(Sub<GitState>().gitPendingOutput);
            }
            Sub<GitState>().gitPendingLarge.clear();
            Sub<GitState>().gitPendingWarned.clear();

            if (Sub<GitState>().gitCkptTimedOut.exchange(false) && m_editorCtx)
                m_editorCtx->Notify(ui::ToastKind::Warn, "保存点を作れませんでした（時間切れ）。保存点なしで「" + Sub<GitState>().gitOpLabel + "」を続けました");
            // 時間切れ・キャンセル・失敗の後に index.lock が残っていれば案内を出す（成功したら消す）
            if (!Sub<GitState>().gitPendingOk && Sub<GitState>().gitOpTreeChangeRunning)
                Sub<GitState>().gitIndexLock = GitIntegration::IndexLockPath(Sub<ProjectState>().projectInfo.rootDir);
            else if (Sub<GitState>().gitPendingOk)
                Sub<GitState>().gitIndexLock.clear();
            if (Sub<GitState>().gitOpTreeChangeRunning) { Sub<GitState>().sceneCheckPending = true; ++Sub<GitState>().ghTreeGen; }   // 取り込んだ変更でシーンが変わったかを確かめる／GitHub 窓へ「作業ツリーが変わった」を知らせる
            Sub<GitState>().gitOpTreeChangeRunning = false;
            if (Sub<GitState>().gitInstallPending) { Sub<GitState>().gitInstallPending = false; Sub<GitState>().gitSvc.InvalidateEnv(); }
            Sub<GitState>().gitSvc.RequestRefresh(true);                       // ブランチ/リモート/ahead-behind/LFS を取り直す
            Sub<GitState>().gitOpRunning = false;
        }
    }

    UpdateGitSceneSync(m_gameClock.GetDeltaTime());
}

void Application::RenderLoadingOverlay()
{
    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->Pos);
    ImGui::SetNextWindowSize(vp->Size);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.05f, 0.06f, 0.09f, 1.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::Begin("##LoadingOverlay", nullptr,
        ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoTitleBar
        | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollbar
        | ImGuiWindowFlags_NoBringToFrontOnFocus);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 c(vp->Pos.x + vp->Size.x * 0.5f, vp->Pos.y + vp->Size.y * 0.5f);

    // 回転スピナー（円弧をぐるぐる）
    const float r = ui::Px(34.0f);
    const int   segs = 28;
    float t = m_loadSpinTime * 3.2f;
    for (int i = 0; i < segs; ++i)
    {
        float a0 = t + (float)i / segs * 6.2831853f;
        float a1 = t + (float)(i + 1) / segs * 6.2831853f;
        float alpha = (float)i / segs;  // フェードする尾
        ImU32 col = ImGui::ColorConvertFloat4ToU32(ImVec4(0.39f, 0.58f, 0.93f, alpha));
        dl->AddLine(ImVec2(c.x + cosf(a0) * r, c.y + sinf(a0) * r),
                    ImVec2(c.x + cosf(a1) * r, c.y + sinf(a1) * r), col, ui::Px(5.0f));
    }

    // ステータステキスト（中央寄せ）
    const char* msg = m_loadStatus.c_str();
    ImVec2 ts = ImGui::CalcTextSize(msg);
    dl->AddText(ImVec2(c.x - ts.x * 0.5f, c.y + r + ui::Px(24.0f)),
                IM_COL32(235, 235, 235, 255), msg);

    if (!Sub<ProjectState>().loadInfo.name.empty())
    {
        ImVec2 ns = ImGui::CalcTextSize(Sub<ProjectState>().loadInfo.name.c_str());
        dl->AddText(ImVec2(c.x - ns.x * 0.5f, c.y + r + ui::Px(48.0f)),
                    ImGui::GetColorU32(ImGuiCol_TextDisabled), Sub<ProjectState>().loadInfo.name.c_str());
    }

    ImGui::End();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
}

void Application::SetWhatsNewForce(const std::string& from)
{
    Sub<ProjectState>().whatsNewForceReq = true;
    Sub<ProjectState>().whatsNewForceFrom = from;
}

void Application::RenderWhatsNewPopup()
{
    // コマンド「更新内容を表示」（help.whatsNew）: 全履歴を開く。表示済みの記録は書かない。
    if (m_editorCtx && m_editorCtx->whatsNewRequest)
    {
        m_editorCtx->whatsNewRequest = false;
        if (!Sub<ProjectState>().showWhatsNew)
        {
            Sub<ProjectState>().showWhatsNew = true;
            Sub<ProjectState>().whatsNewOpened = false;
            Sub<ProjectState>().whatsNewManual = true;
            Sub<ProjectState>().whatsNewFrom.clear();
        }
    }
    if (!Sub<ProjectState>().showWhatsNew) return;

    static whatsnew::State s_state;
    const char* kId = "更新内容###whatsnew";
    if (!Sub<ProjectState>().whatsNewOpened)
    {
        whatsnew::Setup(s_state, Sub<ProjectState>().whatsNewFrom, kEngineVersion, Sub<ProjectState>().whatsNewManual);
        ImGui::OpenPopup(kId);
        Sub<ProjectState>().whatsNewOpened = true;
    }

    // マルチビューポート有効なので、明示しないとこのモーダルが独立OSウィンドウ化し、
    // 「画面に出ていないのに入力だけ塞ぐ」状態になる（ギズモ消失バグと同じ罠）。
    // 併せて AlwaysAutoResize は使わない: 本文が画面より縦に長いと「閉じる」が画面外に出て詰む
    // （本文は画面側でスクロール領域に入れ、フッタは固定。高さは作業領域の 88% まで）。
    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowViewport(vp->ID);
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    const bool wnV2 = whatsnew::UseV2Layout();   // UI v2: 左に版の一覧・右に内容の 2 ペイン（広め）
    const float wnW = (std::min)(ui::Px(wnV2 ? 1280.0f : 980.0f), vp->WorkSize.x * 0.94f);
    const float wnH = (std::min)(ui::Px(wnV2 ? 860.0f : 900.0f), vp->WorkSize.y * (wnV2 ? 0.90f : 0.88f));
    ImGui::SetNextWindowSize(ImVec2(wnW, wnH), ImGuiCond_Appearing);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, ui::Px(8.0f));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, theme::Bg1);
    const bool begun = ImGui::BeginPopupModal(kId, nullptr,
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoCollapse);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
    if (begun)
    {
        const whatsnew::Action act = whatsnew::Draw(s_state);
        if (act == whatsnew::Action::OpenGithub)
        {
            // ユーザーが押したときだけ既定のブラウザで開く（仮想入力モード中は guard が止める）。
            const std::string url = std::string("https://github.com/") + kUpdateRepoOwner + "/" + kUpdateRepoName
                                    + "/releases/tag/v" + kEngineVersion;
            dx12e::guard::ShellExecuteGuarded(nullptr, "open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }
        if (act == whatsnew::Action::Close)
        {
            // この版は表示済みとして記録 → 次回以降は版が変わるまで出さない。
            // 手動表示・--show-whats-new（検証）では書かない（自動化の fleet が共有ファイルを書き換えないため）。
            if (!Sub<ProjectState>().whatsNewManual && !Sub<ProjectState>().whatsNewForced) WriteShownVersion(kEngineVersion);
            Sub<ProjectState>().showWhatsNew = false;
            Sub<ProjectState>().whatsNewManual = false;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

void Application::LoadProject(const ProjectInfo& info)
{
    namespace fs = std::filesystem;
    Sub<ProjectState>().projectInfo = info;

    // settings.json はプロジェクトごとなので読み直す
    m_persistLoaded = false;

    // git 状態をプロジェクトごとに再評価
    Sub<GitState>().gitChecked   = false;
    Sub<GitState>().gitOutput.clear();

    // 「スキップ（デフォルト）」= 組み込みパスのまま。すでに既定シーンが読み込まれている。
    if (info.rootDir.empty())
    {
        Logger::Info("Using built-in default project (no project root)");
        if (m_window) m_window->SetTitle(kEngineNameW);
        return;
    }

    // 1) パスをプロジェクト配下へ再ポイント（shaders はエンジン側を維持）
    PathResolver::SetProjectRoot(info.rootDir);

    // Lua の型定義の自動更新: <project>/.dx12/lua-defs/ が既にあるときだけ、エンジン側の版へ揃える
    // （無ければ作らない・.luarc.json / .vscode は触らない）。ランチャー経由 / 起動引数 / 切替のどれもここを通る。
    // 失敗してもプロジェクトを開くのは止めない（ログ 1 行のみ）。
    {
        const auto lr = luadefs::RefreshLuaDefsIfPresent(launcher::PathFromUtf8(info.rootDir), luadefs::FindEngineLuaDefsDir());
        if (!lr.ok) Logger::Warn("Lua の型定義を更新できませんでした: {}", lr.error);
    }

    // プロジェクトの settings.json で描画オプションを上書き（A/B 計測用。既定 ON）。
    // ※ SetProjectRoot の後でないと PersistPath がエンジン側を指してしまう。
    // ★VSync もここで読み直す。書き込み側（ApplicationRender.cpp）は PersistPath()＝
    //   <project>/settings.json へ保存しているのに、読み込みは Initialize の 1 回だけで、
    //   その時点の PersistPath() はまだエンジン組み込みの assets を指している。
    //   つまり**保存はプロジェクトへ、読み出しはエンジンから**という食い違いがあり、
    //   エンジン設定で VSync を切っても再起動すると必ず元に戻っていた。
    m_useVsync       = PersistGet("video_vsync", m_useVsync ? 1.0 : 0.0) != 0.0;
    m_persistedVsync = m_useVsync;

    // 既定トランジション（「トランジション」窓のプリセット）。プロジェクトごとの設定なので
    // ここで読み直さないと、前のプロジェクトで選んだ演出を引きずる。
    LoadTransitionPrefs();
    ReloadLoadingConfig();   // ロード画面（assets/loading.json）もプロジェクトごと。前のプロジェクトの設定を引きずらない

    // ★影の解像度と CSM の調整値。書き込み側（ApplicationRender.cpp）とセットで、
    //   これが無いと保存はされるのに読み出されない＝毎回既定に戻る。
    {
        const int qi = static_cast<int>(PersistGet("shadow_quality",
                                                   static_cast<double>(m_shadowQualityIndex)));
        static const u32 kSizes[4] = {1024, 2048, 4096, 8192};
        m_shadowQualityIndex = std::clamp(qi, 0, 3);
        const u32 want = kSizes[m_shadowQualityIndex];
        if (want != m_shadowMapSize) { m_shadowMapSize = want; m_shadowMapDirty = true; }
        m_persistedShadowQuality = m_shadowQualityIndex;

        m_cascadeSplitLambda = std::clamp(
            static_cast<f32>(PersistGet("shadow_csm_lambda", m_cascadeSplitLambda)), 0.0f, 1.0f);
        m_cascadeBlendBand   = std::clamp(
            static_cast<f32>(PersistGet("shadow_csm_band", m_cascadeBlendBand)), 0.0f, 5.0f);
        m_shadowDepthBias    = std::clamp(
            static_cast<f32>(PersistGet("shadow_depth_bias", m_shadowDepthBias)), 0.0f, 0.05f);
        m_persistedSplitLambda = m_cascadeSplitLambda;
        m_persistedBlendBand   = m_cascadeBlendBand;
        m_persistedDepthBias   = m_shadowDepthBias;
    }

    m_instancingEnabled = PersistGet("render_instancing", 1.0) != 0.0;
    Logger::Info("自動インスタンシング: {}", m_instancingEnabled ? "ON" : "OFF");
    // GPU 駆動のインスタンス群（4-3）: このしきい値以上の不透明な群を GPU カリング + ExecuteIndirect で描く。0 = 無効（従来の DrawItem 展開）。
    Sub<GpuInstState>().threshold = static_cast<u32>(std::max(0.0, PersistGet("instance_gpu_threshold", 1024.0)));
    Logger::Info("GPU 駆動のインスタンス群: しきい値 {}（0 = 無効。settings.json instance_gpu_threshold）", Sub<GpuInstState>().threshold);

    // クラスタードライティング（Forward+）。0 で「先頭 64 灯を総当たり」フォールバックへ倒す。
    m_clusteredEnabled = PersistGet("render_clustered", 1.0) != 0.0;
    Logger::Info("クラスタードライティング: {}", m_clusteredEnabled ? "ON" : "OFF");

    // 深度プリパスの単独強制（計画10 A2）。既定 OFF。
    m_forceDepthPrepass = PersistGet("render_depth_prepass", 0.0) != 0.0;
    if (m_forceDepthPrepass) Logger::Info("深度プリパス: 強制 ON（render_depth_prepass=1）");

    // Hi-Z オクルージョンカリング。既定 OFF。
    m_occlusionCulling = PersistGet("render_occlusion_culling", 0.0) != 0.0;
    if (m_occlusionCulling) Logger::Info("オクルージョンカリング: ON（render_occlusion_culling=1）");

    // 仮想ジオメトリの自動 cook（resource/VgAutoCook）。既定 ON・しきい値 20 万三角形。
    //   vg_auto = 0 で無効（ハイポリの glb も通常メッシュで読む = 従来どおり）。モデル単位は <モデル>.import.json の virtualGeometry。
    {
        vgauto::Config c = vgauto::Cooker::Get().GetConfig();
        c.enabled      = PersistGet("vg_auto", 1.0) != 0.0;
        c.minTriangles = static_cast<u64>(std::max(0.0, PersistGet("vg_auto_min_triangles", 200000.0)));
        c.maxMaterials = static_cast<u32>(std::clamp(PersistGet("vg_auto_max_materials", 64.0), 1.0, 65536.0));
        vgauto::Cooker::Get().SetConfig(c);
        Logger::Info("仮想ジオメトリの自動 cook: {}（しきい値 {} 三角形・材質 {} 個まで）", c.enabled ? "ON" : "OFF", c.minTriangles, c.maxMaterials);
    }

    // 内部解像度スケール（#16）。1.0 で従来と完全に同じ絵。0.5 なら 3D だけ半解像度で
    // 描いて表示解像度へ引き伸ばす（UI / ImGui は表示解像度のまま鮮明）。
    {
        const f32 s = std::clamp(static_cast<f32>(PersistGet("render_scale", 1.0)), 0.25f, 1.0f);
        if (s != m_renderScale) { m_renderScale = s; m_renderResFlush = true; }
        Logger::Info("レンダー解像度スケール: {:.2f}", m_renderScale);
        AppAccess::DrsLoad(*this);   // 動的解像度（drs_enabled ほか。既定 OFF）
    }

    // BC7/BC5 テクスチャ圧縮（settings.json "texture_compression"、既定 1）。
    //   0 = 無圧縮（ハードウェア/ツール差で絵が壊れた時に従来の R8G8B8A8 へ戻す逃げ道）
    //   1 = 高速（BC7 は mode6 のみ。実測 1024² で 1.1 秒）
    //   2 = 高品質（BC7 全モード探索。実測 1024² で 37 秒。初回だけ待てるなら）
    TextureLoader::SetCompressionMode(static_cast<int>(PersistGet("texture_compression", 1.0)));
    {
        const int q = static_cast<int>(TextureLoader::GetCompressionMode());
        Logger::Info("テクスチャ BC 圧縮: {}", q == 0 ? "OFF" : (q == 1 ? "ON(高速)" : "ON(高品質)"));
    }

    // 1.5) プロジェクト独自シェーダー(上書き/自作)を再走査。切替前の PSO が残っている可能性があるので
    //      WaitIdle 後に全リロードキーを差分無視で作り直す(Poll() の逐次差分検知とは別経路)。
    if (m_shaderManager)
    {
        m_shaderManager->OnProjectRootChanged();
        if (m_commandQueue)
            m_commandQueue->WaitIdle();
        m_shaderManager->DispatchReloadHandlers(m_shaderManager->AllKnownReloadKeys());
    }

    // 2) パス依存サブシステムを更新
    m_audioSystem->SetAssetsDir(PathResolver::AssetsDir());
    m_scriptEngine->SetAssetsDir(PathResolver::AssetsDir());
    {
        std::string layersErr;   // プロジェクトの物理レイヤー（無ければ既定）
        if (!physlayers::LoadLayersFile(PathResolver::AssetsDir(), physlayers::Project(), &layersErr))
            Logger::Warn("physics_layers.json を読めませんでした（既定のレイヤーで続けます）: {}", layersErr);
    }
    if (m_networkSystem)
    {
        // 起動時はエンジン側 assets の network.json を読んでいるので、
        // プロジェクトの assets/network.json で読み直す(無ければ既定値)。
        NetworkConfig cfg;
        cfg.Load(PathResolver::AssetsDir() + "network.json");
        m_networkSystem->SetConfig(cfg);
    }
    if (m_editorLayer)
        m_editorLayer->SetAssetRoots(PathResolver::AssetsDir(), PathResolver::ScriptsDir());

    // 3) プロジェクトの game.lua を読み込み直す
    LoadGameScript();
    {
        std::string scriptPath = PathResolver::GameLuaPath();
        if (fs::exists(scriptPath))
            m_scriptLastWriteTime = fs::last_write_time(scriptPath);  // ホットリロード用（エディタ）
    }

    // 4) 開始シーンを決定してロード（フレーム境界で実行）
    std::string sceneRel = info.defaultScene.empty() ? "scenes/default.json" : info.defaultScene;
    std::string sceneFull = PathResolver::AssetsDir() + sceneRel;
    m_currentSceneRel = sceneRel;

    if (fs::exists(sceneFull))
    {
        // 既存シーンを次フレームで安全にロード
        m_editorCtx->pendingLoadPath       = sceneFull;
        m_editorCtx->pendingLoadSkipConfirm = true;   // ロード中はモーダルを描けない（上の解説参照）
    }
    else
    {
        // 新規プロジェクト: グリッド + 平行光源のスターターシーンを生成して保存
        fs::create_directories(fs::path(sceneFull).parent_path());
        m_editorCtx->pendingNewScenePath = sceneFull;
        m_editorCtx->pendingNewScene = true;
    }

    // 5) ウィンドウタイトルにプロジェクト名
    //    info.name は UTF-8。byte 単位の widen（std::wstring(begin,end)）だと
    //    日本語等のマルチバイトが文字化けするので CP_UTF8 で正しく変換する。
    if (m_window)
    {
        std::wstring title = std::wstring(kEngineNameW) + L" - ";
        if (!info.name.empty())
        {
            int wlen = MultiByteToWideChar(CP_UTF8, 0, info.name.c_str(),
                                           static_cast<int>(info.name.size()), nullptr, 0);
            if (wlen > 0)
            {
                std::wstring wname(static_cast<size_t>(wlen), L'\0');
                MultiByteToWideChar(CP_UTF8, 0, info.name.c_str(),
                                    static_cast<int>(info.name.size()), wname.data(), wlen);
                title += wname;
            }
        }
        m_window->SetTitle(title);
    }

    // 6) マテリアル球体サムネイルの事前生成キューを積む。
    //    エディタ使用中にアセットブラウザで初めて表示した瞬間にテクスチャロードで
    //    ヒッチが出ないよう、プロジェクトロード中(UpdateProjectLoad フェーズ4)に全部済ませる。
    if (m_materialEditorPanel)
    {
        const size_t queued =
            m_materialEditorPanel->GetPreviewRenderer().ScanAllMaterials(PathResolver::AssetsDir());
        m_matThumbPreloadTotal = m_materialEditorPanel->GetPreviewRenderer().GetPendingThumbnailCount();
        if (queued > 0)
            Logger::Info("マテリアルサムネイル事前生成: {} 件をキューに追加", queued);
    }

    Logger::Info("Project loaded: {} ({})", info.name, info.rootDir);
}

void Application::SaveCurrentProject()
{
    namespace fs = std::filesystem;

    // Play 中のシーンは実行の状態（Stop で巻き戻る）。そのまま書くと Play で変わった状態がシーンに残る。
    if (m_engineMode != EngineMode::Editor)
    {
        m_editorCtx->Notify(ui::ToastKind::Warn, "Play を止めてから保存してください");
        return;
    }

    // 現在シーンを保存
    if (!m_editorCtx->currentScenePath.empty())
    {
        if (SceneSerializer::Save(*m_scene, m_editorCtx->currentScenePath, PathResolver::AssetsDir()))
        {
            MarkSceneClean();
            ProjectManager::SaveLastOpenedScene(m_editorCtx->currentScenePath);
        }
        else
        {
            // 書けていないシーンを「最後に開いていたシーン」として記録しない。
            Logger::Error("シーンを保存できませんでした: {}", m_editorCtx->currentScenePath);
            m_editorCtx->Notify(ui::ToastKind::Error, "シーンを保存できませんでした（詳細は dx12_engine.log）");
        }
    }

    // .dx12proj を保存（プロジェクトを開いている場合のみ）
    if (!Sub<ProjectState>().projectInfo.rootDir.empty())
    {
        // 起動シーン（defaultScene）は書き換えない。変えるのは Project 窓の「このシーンを起動シーンにする」だけ。
        Sub<ProjectState>().projectInfo.lastOpenedScene = m_currentSceneRel;
        std::string projPath = (fs::path(Sub<ProjectState>().projectInfo.rootDir) / (Sub<ProjectState>().projectInfo.name + ".dx12proj")).string();
        Project::Save(Sub<ProjectState>().projectInfo, projPath);
    }
    m_editorCtx->buildCompleteFlash = 2.0f;
    m_editorCtx->Notify(ui::ToastKind::Success, "プロジェクトを保存しました");
    Logger::Info("Project saved");
}

void Application::RenderProjectWindow()
{
    ImGui::Begin("Project");

    if (Sub<ProjectState>().projectInfo.rootDir.empty())
    {
        ImGui::TextDisabled("(組み込みデフォルトプロジェクト)");
    }
    else
    {
        ImGui::Text("名前: %s", Sub<ProjectState>().projectInfo.name.c_str());
        ImGui::TextWrapped("場所: %s", Sub<ProjectState>().projectInfo.rootDir.c_str());
        ImGui::TextWrapped("シーン: %s", m_currentSceneRel.c_str());
    }
    ImGui::Separator();

    // ボタンの左に置く Lucide グリフ（旧: 色付きチップ PNG）。ラベルと同じ行の高さに揃える。
    auto icon = [](const char* glyph, float /*s*/) { ImGui::AlignTextToFramePadding(); ui::Icon(glyph, dx12e::theme::TextDim); ImGui::SameLine(); };

    icon(ICON_SAVE, 22);
    if (ImGui::Button("プロジェクトを保存", ImVec2(-1, ui::Px(30.0f))))
        SaveCurrentProject();

    if (!Sub<ProjectState>().projectInfo.rootDir.empty())
    {
        const bool isStart = !m_currentSceneRel.empty() && m_currentSceneRel == Sub<ProjectState>().projectInfo.defaultScene;
        const bool canSet  = m_engineMode == EngineMode::Editor && !m_currentSceneRel.empty() && !isStart
                          && !m_editorCtx->currentScenePath.empty();
        ImGui::TextDisabled("起動シーン: %s", Sub<ProjectState>().projectInfo.defaultScene.c_str());
        ImGui::BeginDisabled(!canSet);
        if (ImGui::Button("このシーンを起動シーンにする", ImVec2(-1, 0)))
        {
            Sub<ProjectState>().projectInfo.defaultScene = m_currentSceneRel;
            const std::string projPath =
                (std::filesystem::path(Sub<ProjectState>().projectInfo.rootDir) / (Sub<ProjectState>().projectInfo.name + ".dx12proj")).string();
            if (Project::Save(Sub<ProjectState>().projectInfo, projPath))
                m_editorCtx->Notify(ui::ToastKind::Success, "起動シーンを変更しました");
            else
                m_editorCtx->Notify(ui::ToastKind::Error, "起動シーンを保存できませんでした");
        }
        ImGui::EndDisabled();
    }

    // 切り替えを始めてよいか。Play 中はシーンが実行の状態なので、保存・破棄の前に Play を止めてもらう（拒否する）。
    // ほかの確認（未保存のモーダルなど）に答えている最中も始めない（確認モーダルは 1 つしか出せない）。
    auto canStartSwitch = [this]() -> bool
    {
        if (m_engineMode != EngineMode::Editor)
        {
            m_editorCtx->Notify(ui::ToastKind::Warn, "Play を止めてから切り替えてください");
            return false;
        }
        if (HumanDiscardRequestPending())
        {
            m_editorCtx->Notify(ui::ToastKind::Info, "ほかの確認に答えてから選んでください");
            return false;
        }
        return true;
    };

    icon(ICON_FILE_PLUS, 22);
    if (ImGui::Button("新規プロジェクト...", ImVec2(-1, 0)))
    {
        ProjectInfo created;
        if (canStartSwitch() && ProjectManager::NewProjectDialog(created, m_window->GetHwnd()))
        {
            // ランチャーの作成フォームと同じ検証（空でないフォルダ・既存のプロジェクトは断る）。
            // 通すと CreateDefaultStructure が main.json / game.lua などを上書きしてしまう。
            const auto v = launcher::ValidatePickedNewProjectFolder(created.rootDir, launcher::RealFs());
            if (v.HasError())
            {
                for (const auto& is : v.Sorted())
                    if (is.sev == launcher::Severity::Error)
                    {
                        m_editorCtx->Notify(ui::ToastKind::Error, is.message, 8.0f);
                        break;
                    }
            }
            else
            {
                created.templateId    = "empty";
                created.engineVersion = kEngineVersion;
                Sub<ProjectState>().pendingProjectSwitch = {true, true, created};
                m_editorCtx->pendingDiscard = {EditorContext::DiscardReason::Launcher, EditOrigin::Human, vinput::Enabled()};
            }
        }
    }
    icon(ICON_FOLDER_OPEN, 22);
    if (ImGui::Button("プロジェクトを開く...", ImVec2(-1, 0)))
    {
        ProjectInfo opened;
        if (canStartSwitch() && ProjectManager::OpenProjectDialog(opened, m_window->GetHwnd()))
        {
            // 未保存のシーンがあれば、切り替える前に確認する（フレーム境界で ConfirmDiscardScene を通す）。
            Sub<ProjectState>().pendingProjectSwitch = {true, false, opened};
            m_editorCtx->pendingDiscard = {EditorContext::DiscardReason::Launcher, EditOrigin::Human, vinput::Enabled()};
        }
    }
    icon(ICON_CHEVRON_LEFT, 22);
    if (ImGui::Button("ランチャーに戻る", ImVec2(-1, 0)))
        m_editorCtx->pendingCloseProject = true;   // 未保存の確認を挟むため直接は遷移しない

    ImGui::End();
}

bool Application::HandleWindowCloseRequest()
{
    if (m_isGameMode) return true;              // GameRuntime.exe: 従来通りそのまま終了

    if (m_showLauncher || m_loading) return true; // ランチャー表示中/ロード中はそのまま終了して良い

    if (m_engineMode == EngineMode::Playing)
    {
        // Play 中にいきなり閉じようとした→まず停止するだけに留める（誤操作で未保存の作業が消えるのを防ぐ）。
        // もう一度 X を押せばプロジェクトを閉じてランチャーへ戻る（上の分岐に入る）。
        m_pendingMode = EngineMode::Editor;
        m_modeChangeRequested = true;
        return false;
    }

    // プロジェクトを開いた状態で X → ファイルメニュー「プロジェクトを閉じる」と同じ扱い。
    // ★ここで直接 m_showLauncher を立てない。立てた瞬間に EditorLayer が呼ばれなくなり、
    //   未保存の確認モーダルを出す場所が無くなる（＝黙って作業が消える）。
    //   pendingCloseProject へ回して、フレーム内の消化側で確認してから遷移させる。
    // W05-02: 閉じる要求は人の操作。仮想入力で閉じた場合は確認を出さない（AI が押せない）ので virtualInput を記録する。
    m_editorCtx->pendingDiscard = {EditorContext::DiscardReason::Quit, EditOrigin::Human, vinput::Enabled()};
    m_editorCtx->pendingCloseProject = true;
    return false;
}

// ===== GitHub 窓（段階 3）との橋渡し =====
// 窓は Application を知らない。必要な値だけ GitHubHost に詰めて渡し、作業ツリーを変える操作（PR のチェックアウト）は
// RunGitAsync(treeChange=true)＝Git 窓と同じ Play ガード・シーン保存・読み直しの経路に乗せる。
void Application::RenderGitHubWindow()
{
    if (!m_editorCtx) return;
    GitHubHost host;
    host.root          = Sub<ProjectState>().projectInfo.rootDir;
    host.engineVersion = kEngineVersion;
    host.projectName   = Sub<ProjectState>().projectInfo.name;
    host.gitBusy       = Sub<GitState>().gitOpRunning;
    host.treeGeneration = Sub<GitState>().ghTreeGen;
    {
        const std::string& sp = m_editorCtx->currentScenePath;
        const size_t cut = sp.find_last_of("/\\");
        host.sceneName = cut == std::string::npos ? sp : sp.substr(cut + 1);
    }
    // GPU 名は 1 回だけ DXGI から引く（窓が開いた最初のフレーム）
    static std::string s_gpuName;
    static bool        s_gpuTried = false;
    if (!s_gpuTried && m_graphicsDevice && m_graphicsDevice->GetDevice())
    {
        s_gpuTried = true;
        Microsoft::WRL::ComPtr<IDXGIFactory4> f;
        Microsoft::WRL::ComPtr<IDXGIAdapter1> a;
        if (SUCCEEDED(::CreateDXGIFactory1(IID_PPV_ARGS(&f))) &&
            SUCCEEDED(f->EnumAdapterByLuid(m_graphicsDevice->GetDevice()->GetAdapterLuid(), IID_PPV_ARGS(&a))))
        {
            DXGI_ADAPTER_DESC1 d{};
            if (SUCCEEDED(a->GetDesc1(&d)))
            {
                const int n = WideCharToMultiByte(CP_UTF8, 0, d.Description, -1, nullptr, 0, nullptr, nullptr);
                if (n > 1) { s_gpuName.assign(static_cast<size_t>(n - 1), '\0'); WideCharToMultiByte(CP_UTF8, 0, d.Description, -1, s_gpuName.data(), n, nullptr, nullptr); }
            }
        }
    }
    host.gpuName = s_gpuName;
    // 直近のビルドの出力フォルダ（BuildGame と同じ規則: <出力先>/<製品名>_build）
    if (!m_editorCtx->buildConfig.outputDir.empty())
    {
        std::string product;
        for (char c : std::string(m_editorCtx->buildConfig.title))
            if (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-' || c == ' ') product += c;
        while (!product.empty() && product.back() == ' ') product.pop_back();
        while (!product.empty() && product.front() == ' ') product.erase(product.begin());
        if (product.empty()) product = "Game";
        host.buildOutputDir = m_editorCtx->buildConfig.outputDir + "/" + product + "_build";
    }
    host.runTreeChange = [this](const std::string& label, std::function<GitResult(const GitRunOptions&)> task)
    {
        const GitRunOptions opt = GitNetOptions();   // 時間制限なし・キャンセル可
        RunGitAsync(label, [task = std::move(task), opt]{ return task(opt); }, false, /*treeChange=*/true);
    };
    host.captureScreenshotToClipboard = [this]{ Sub<GitState>().ghShotRequested = true; };
    if (m_editorCtx->showGitHub) GitTeamPanel::NoteVisible();   // GitHub 窓が見えている間はロック一覧も取る
    GitHubPanel::Render(*m_editorCtx, host);
}

// ===== Git チーム窓（段階 4: ロック・保存点・競合の予報）との橋渡し =====
void Application::RenderGitTeamWindow()
{
    if (!m_editorCtx) return;
    GitTeamHost host;
    host.root             = m_showLauncher ? std::string() : Sub<ProjectState>().projectInfo.rootDir;
    host.currentScenePath = m_editorCtx->currentScenePath;
    host.gitBusy          = Sub<GitState>().gitOpRunning;
    host.playing          = m_engineMode != EngineMode::Editor;
    host.canAutoCheckpoint = !m_showLauncher && !m_loading && m_engineMode == EngineMode::Editor && !Sub<GitState>().gitOpRunning;
    host.treeGeneration   = Sub<GitState>().ghTreeGen;
    host.autoEnabled      = PersistGet("git_checkpoint_auto", 1.0) != 0.0;
    host.autoMinutes      = static_cast<int>(PersistGet("git_checkpoint_minutes", 10.0));
    host.setAuto = [this](bool enabled, int minutes)
    {
        PersistSet("git_checkpoint_auto", enabled ? 1.0 : 0.0);
        PersistSet("git_checkpoint_minutes", static_cast<double>(minutes));
    };
    host.runTreeChange = [this](const std::string& label, std::function<GitResult(const GitRunOptions&)> task)
    {
        const GitRunOptions opt = GitNetOptions();   // 時間制限なし・キャンセル可
        RunGitAsync(label, [task = std::move(task), opt]{ return task(opt); }, false, /*treeChange=*/true);
    };
    GitTeamPanel::Render(*m_editorCtx, host);
}

void Application::ServiceGhScreenshot()
{
    if (!Sub<GitState>().ghShotRequested) return;
    Sub<GitState>().ghShotRequested = false;
    if (!m_editorCtx || !m_sceneRT) return;
    std::vector<u8> bgra;
    u32 w = 0, h = 0;
    std::string err;
    if (!ReadbackSceneBgra(bgra, w, h, err))
    {
        m_editorCtx->Notify(ui::ToastKind::Warn, "画面を撮れませんでした");
        return;
    }
    if (GitHubPanel::CopyBgraToClipboard(bgra.data(), w, h))
        m_editorCtx->Notify(ui::ToastKind::Success, "スクリーンショットをクリップボードへコピーしました");
    else
        m_editorCtx->Notify(ui::ToastKind::Warn, "クリップボードへコピーできませんでした");
}

void Application::RenderVersionControlWindow()
{
    // 非表示タブ/折りたたみ時は中身を一切実行しない。
    // 表示名は "Git 変更" だが ImGui ID は従来通り（### 以降）にしてドッキング配置を維持する。
    // ★メインスレッドでは git を一切起動しない。状態は専用ワーカー（Sub<GitState>().gitSvc）が作り、UpdateGitOp が m_git* へ写す。
    //   窓が見えているフレームだけ Sub<GitState>().gitWinSeen を立てる＝閉じた/畳んだ瞬間にワーカーは監視も取得も止める。
    if (!ImGui::Begin("Git 変更###Version Control (Git)"))
    {
        ImGui::End();
        return;
    }
    Sub<GitState>().gitWinSeen = true;
    GitTeamPanel::NoteVisible();   // ロック一覧・競合の予報を裏で取る合図（見えている間だけ）

    namespace th = dx12e::theme;

    // 実行中スピナー / 成功・失敗バナー。結果が出るまで残るので「押したのに反映されたか分からない」を無くす。
    auto statusBanner = [&]()
    {
        if (Sub<GitState>().gitOpStatus == GitOpStatus::Running)
        {
            const char frames[] = { '|', '/', '-', '\\' };
            char sp = frames[(int)(Sub<GitState>().gitSpin * 10.0f) & 3];
            ImGui::PushStyleColor(ImGuiCol_Text, th::Accent);
            ImGui::Text("%c %s 実行中...", sp, Sub<GitState>().gitOpLabel.c_str());
            ImGui::PopStyleColor();
            // 進捗の最後の 1 行（"Receiving objects: 42% ..." など）とキャンセル（ネットワーク操作だけ）
            std::string prog;
            { std::lock_guard<std::mutex> lk(Sub<GitState>().gitProgMutex); prog = Sub<GitState>().gitProgress; }
            if (!prog.empty()) ImGui::TextDisabled("%s", prog.c_str());
            if (Sub<GitState>().gitOpCancellable)
            {
                if (ImGui::SmallButton("キャンセル"))
                {
                    Sub<GitState>().gitCancel.store(true);
                    if (Sub<McpJobState>().gitJob.active && !Sub<McpJobState>().gitJob.waitingReload) Sub<McpJobState>().gitCancel.store(true);   // MCP のジョブが走っているなら、それも止める
                }
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("実行中の操作を中止します（途中までの転送は破棄されます）");
            }
        }
        else if (Sub<GitState>().gitOpStatus == GitOpStatus::Success)
            ImGui::TextColored(th::Good, "✓ %s 成功", Sub<GitState>().gitOpLabel.c_str());
        else if (Sub<GitState>().gitOpStatus == GitOpStatus::Failure)
        {
            // pull 等がコンフリクトで止まっただけなら「失敗」ではなく専用の案内に倒す
            // （下のコンフリクト一覧セクションで解消操作ができる）。
            if (Sub<GitState>().gitMergeInProgress && !Sub<GitState>().gitConflicts.empty())
                ImGui::TextColored(th::Warn, "⚠ %s でコンフリクトが発生しました。下の一覧から解消してください", Sub<GitState>().gitOpLabel.c_str());
            else if (Sub<GitState>().gitCancel.load() && Sub<GitState>().gitOutput.find("キャンセル") != std::string::npos)
                ImGui::TextColored(th::Warn, "● %s をキャンセルしました", Sub<GitState>().gitOpLabel.c_str());
            else if (!Sub<GitState>().gitLargeBlocked.empty())
                ImGui::TextColored(th::Warn, "● %s を中止しました（大きいファイル）。下の案内から対処してください", Sub<GitState>().gitOpLabel.c_str());
            else
            {
                ImGui::TextColored(th::Bad, "✗ %s 失敗 (下の出力ログを確認してください)", Sub<GitState>().gitOpLabel.c_str());
                // プッシュの失敗は原因別に次の一手を出す
                using gitparse::PushErrorKind;
                const std::string rootCopy = Sub<ProjectState>().projectInfo.rootDir;
                switch (Sub<GitState>().gitLastPushError)
                {
                case PushErrorKind::NonFastForward:
                    ImGui::TextWrapped("リモートに、手元にないコミットがあるためプッシュできません。先にプルして取り込んでください。");
                    if (ImGui::Button("プルしてからプッシュ"))
                    {
                        const GitRunOptions net = GitNetOptions();
                        RunGitAsync("プル→プッシュ", [rootCopy, net]{
                            auto p = GitIntegration::Pull(rootCopy, net);
                            if (!p.ok()) return p;
                            auto q = GitIntegration::Push(rootCopy, true, net);
                            q.output = p.output + "\n----\n" + q.output;
                            return q;
                        }, false, /*treeChange=*/true);
                    }
                    break;
                case PushErrorKind::LargeFile:
                    ImGui::TextWrapped("GitHub は 100MB を超えるファイルを直接は受け付けません。大きいファイルは Git LFS で管理してください。");
                    if (Sub<GitState>().gitLfsInstalled)
                        ImGui::TextDisabled("下の「大きいファイル（Git LFS）」から LFS を有効にできます。すでにコミット済みのファイルは、LFS に移し替えるか履歴から外す必要があります。");
                    else
                        ImGui::TextDisabled("先に Git LFS をインストールしてください（下の「大きいファイル（Git LFS）」）。");
                    break;
                case PushErrorKind::Auth:
                    ImGui::TextWrapped("GitHub への認証に失敗しました。ログインし直してください。");
                    if (Sub<GitState>().ghAvailable && ImGui::Button("GitHub にログイン"))
                    {
                        Sub<GitState>().gitOutput = "別ウィンドウでブラウザ認証してください。完了したら自動で反映されます。";
                        RunGitAsync("GitHubログイン待ち",
                            [this]{ return GitIntegration::LoginAndWait(Sub<GitState>().gitAbort); }, /*isLogin*/ true);
                    }
                    break;
                case PushErrorKind::NoUpstream:
                    ImGui::TextWrapped("このブランチの送信先がまだ決まっていません。ツールバーのプッシュで送信先を設定できます。");
                    break;
                case PushErrorKind::Network:
                    ImGui::TextWrapped("リモートに接続できませんでした。ネットワークとリモートの URL を確認してください。");
                    break;
                default: break;
                }
            }
        }

        // 時間切れ・キャンセル・失敗の後に .git/index.lock が残っているときの案内（次の git 操作が必ず失敗するため）
        if (!Sub<GitState>().gitIndexLock.empty() && !Sub<GitState>().gitOpRunning)
        {
            ImGui::Spacing();
            ImGui::TextColored(th::Warn, "⚠ .git/index.lock が残っています。他の Git が動いていなければ、削除すると次の操作ができます。");
            ImGui::TextDisabled("%s", Sub<GitState>().gitIndexLock.c_str());
            if (ImGui::SmallButton("index.lock を削除..."))
                Sub<GitState>().gitIndexLockAsk = true;
        }
    };

    // index.lock の削除の確認（他の Git（コマンドラインや別のアプリ）が動いている最中に消すと、リポジトリが壊れうる）
    if (Sub<GitState>().gitIndexLockAsk)
    {
        ImGui::OpenPopup("index.lock を削除しますか###gitIndexLock");
        Sub<GitState>().gitIndexLockAsk = false;
    }
    if (ImGui::BeginPopupModal("index.lock を削除しますか###gitIndexLock", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        ImGui::PushTextWrapPos(ui::Px(440.0f));
        ImGui::TextUnformatted("前の Git の操作が途中で止まったときに、このファイルが残ることがあります。");
        ImGui::TextUnformatted("コマンドラインや別のアプリで Git を使っている最中なら、削除しないでください。");
        ImGui::PopTextWrapPos();
        ImGui::TextDisabled("%s", Sub<GitState>().gitIndexLock.c_str());
        ImGui::Spacing();
        if (ImGui::Button("削除する"))
        {
            if (GitIntegration::RemoveIndexLock(Sub<ProjectState>().projectInfo.rootDir))
            {
                Sub<GitState>().gitIndexLock.clear();
                Sub<GitState>().gitSvc.RequestRefresh(true);
                if (m_editorCtx) m_editorCtx->Notify(ui::ToastKind::Success, "index.lock を削除しました");
            }
            else if (m_editorCtx)
                m_editorCtx->Notify(ui::ToastKind::Error, "index.lock を削除できませんでした");
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("やめる")) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    // 出力ログ（既定は畳む。エラー時だけ開いて確認）
    auto outputLog = [&]()
    {
        if (Sub<GitState>().gitOutput.empty()) return;
        if (ui::CollapsingHeader("出力ログ"))
        {
            ImGui::BeginChild("##gitout", ImVec2(0, ui::Px(120.0f)), true,
                              ImGuiWindowFlags_HorizontalScrollbar);
            ImGui::TextUnformatted(Sub<GitState>().gitOutput.c_str());
            ImGui::EndChild();
        }
    };

    if (Sub<ProjectState>().projectInfo.rootDir.empty())
    {
        ImGui::TextWrapped("プロジェクトを開く/作成すると Git を使えます。");
        ImGui::End();
        return;
    }
    Sub<GitState>().gitSvc.SetRoot(Sub<ProjectState>().projectInfo.rootDir);
    if (!Sub<GitState>().gitHasSnap)
    {
        // ワーカーの最初の取得を待っている（git の有無の確認も含めて、メインスレッドでは調べない）
        ImGui::TextDisabled("Git の状態を確認しています...");
        ImGui::End();
        return;
    }
    if (!Sub<GitState>().gitAvailable)
    {
        ImGui::TextColored(th::Bad, "✗ git が見つかりません。");
        ImGui::BeginDisabled(Sub<GitState>().gitOpRunning);
        if (ImGui::Button("Git をインストール"))
        {
            Sub<GitState>().gitOutput = "Git をインストール中...（winget があれば自動、無ければブラウザでダウンロード"
                          "ページを開きます。別ウィンドウが出たら指示に従ってください）";
            Sub<GitState>().gitInstallPending = true;
            RunGitAsync("Git インストール", [this]{ return GitIntegration::InstallGit(Sub<GitState>().gitAbort); });
        }
        ImGui::EndDisabled();
        statusBanner();
        outputLog();
        ImGui::End();
        return;
    }

    const std::string& root = Sub<ProjectState>().projectInfo.rootDir;
    const bool busy = Sub<GitState>().gitOpRunning;

    // 新規リポジトリ名の初期値（未入力なら一度だけプロジェクト名で埋める。以降は編集を尊重）
    if (Sub<GitState>().gitNewRepoNameBuf[0] == '\0' && !Sub<ProjectState>().projectInfo.name.empty())
        strncpy_s(Sub<GitState>().gitNewRepoNameBuf.data(), Sub<GitState>().gitNewRepoNameBuf.size(),
                  Sub<ProjectState>().projectInfo.name.c_str(), _TRUNCATE);

    // ---- 変更一覧の自動追従 ----
    // 取得（プロセス起動）は専用ワーカー（Sub<GitState>().gitSvc）が担当し、結果は UpdateGitOp が m_git* へ写している。
    // ここでは何も起動しない。「更新」ボタンと窓を開いた瞬間は、ワーカーへ取り直しを頼むだけ。
    if (ImGui::IsWindowAppearing() || Sub<GitState>().gitForceRefresh)
    {
        Sub<GitState>().gitForceRefresh = false;
        Sub<GitState>().gitSvc.RequestRefresh(true);
    }

    // ボタンの左に置く Lucide グリフ（旧: 色付きチップ PNG）。ラベルと同じ行の高さに揃える。
    auto icon = [](const char* glyph, float /*s*/) { ImGui::AlignTextToFramePadding(); ui::Icon(glyph, dx12e::theme::TextDim); ImGui::SameLine(); };

    // GitHub アカウント行（ログイン状態 + ログインボタン）。リポジトリの有無に関わらず使うので
    // 共通化（未初期化の空状態でも、初回からログイン導線を出すため）。
    auto renderGitHubAccountRow = [&]()
    {
        if (!Sub<GitState>().ghUserChecked && !busy)
        {
            Sub<GitState>().ghUserChecked = true;
            RunGitAsync("GitHub確認", []{
                GitResult r; r.output = GitIntegration::GitHubUser(); r.exitCode = 0; return r;
            }, /*isLogin*/ true);
        }
        ImGui::AlignTextToFramePadding();
        if (!Sub<GitState>().ghUser.empty())
            ImGui::TextColored(th::Good, "● @%s", Sub<GitState>().ghUser.c_str());
        else
        {
            ImGui::TextColored(th::Warn, "○ 未ログイン");
            ImGui::SameLine();
            ImGui::BeginDisabled(busy);
            if (ImGui::SmallButton("GitHub にログイン"))
            {
                Sub<GitState>().gitOutput = "別ウィンドウでブラウザ認証してください。完了したら自動で反映されます。";
                // gh auth login --web の子プロセス終了をそのまま待つ＝ブラウザ承認した瞬間に
                // 検知できる（ポーリングより速い。詳細は GitIntegration::LoginAndWait 参照）。
                RunGitAsync("GitHubログイン待ち",
                    [this]{ return GitIntegration::LoginAndWait(Sub<GitState>().gitAbort); }, /*isLogin*/ true);
            }
            ImGui::EndDisabled();
        }
    };

    // GitHub に新規リポジトリ作成 → push。needInit=true ならローカル未初期化の状態から面倒見る
    // （「初期化」という別操作を挟まず、「リポジトリ作成」一発で完結させるため）。
    // repoName が空ならプロジェクト名にフォールバック。
    auto createGitHubRepo = [&](bool isPrivate, bool needInit, const std::string& commitMsg,
                                 const std::string& repoName)
    {
        if (!SaveSceneForGit()) return;   // Play 中は止める。シーンだけ保存し、起動シーンの設定は書き換えない
        std::string n = repoName.empty() ? Sub<ProjectState>().projectInfo.name : repoName, m = commitMsg;
        const bool useLfs = Sub<GitState>().gitUseLfsNew && Sub<GitState>().gitLfsInstalled;
        const GitRunOptions net = GitNetOptions();
        RunGitAsync(isPrivate ? "リポジトリ作成(private)" : "リポジトリ作成(public)",
            [root, n, m, isPrivate, needInit, useLfs, net]{
                if (needInit)
                {
                    auto i = gitops::InitRepositoryWithSceneMerge(root, useLfs);
                    if (!i.ok()) return i;
                }
                auto c = GitIntegration::CommitAll(root, m);
                if (c.exitCode == kGitExitLargeFile) return c;   // 100MB 以上のファイルがあるので作成せず止める
                const bool nothingStaged = GitIntegration::NothingStaged(root);
                if (!c.ok() && !nothingStaged) return c;   // 本当のコミット失敗 → 作成せず失敗
                auto r = GitIntegration::CreateGitHubRepo(root, n, isPrivate, net);
                r.output = c.output + "\n----\n" + r.output;
                return r;
            });
    };

    // LFS を使うかの選択（git-lfs があるときだけ。無ければ winget での導入案内）
    auto lfsInitChoice = [&]()
    {
        if (Sub<GitState>().gitLfsInstalled)
        {
            ui::Checkbox("大きいファイルを Git LFS で管理する（推奨）", &Sub<GitState>().gitUseLfsNew);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("画像・音声・モデルなどを LFS に載せます。GitHub は 100MB を超えるファイルを直接は受け付けません");
        }
        else
        {
            ImGui::TextDisabled("Git LFS が入っていません（大きいファイルを扱うときに必要です）");
            ImGui::BeginDisabled(Sub<GitState>().gitOpRunning);
            if (ImGui::SmallButton("Git LFS をインストール"))
            {
                Sub<GitState>().gitOutput = "Git LFS をインストール中...（winget の GitHub.GitLFS を使います）";
                Sub<GitState>().gitInstallPending = true;
                RunGitAsync("Git LFS インストール", [this]{ return GitIntegration::InstallGitLfs(Sub<GitState>().gitAbort); });
            }
            ImGui::EndDisabled();
        }
    };

    // ================= リポジトリ未初期化 =================
    if (!Sub<GitState>().gitRepoCache)
    {
        ImGui::TextWrapped("このプロジェクトはまだ Git リポジトリではありません。");
        ImGui::Spacing();
        statusBanner();
        ImGui::Spacing();

        if (Sub<GitState>().ghAvailable)
        {
            renderGitHubAccountRow();
            ImGui::Spacing();

            ImGui::TextDisabled("リポジトリ名");
            ImGui::SetNextItemWidth(-FLT_MIN);
            ui::InputText("##reponame", Sub<GitState>().gitNewRepoNameBuf.data(), Sub<GitState>().gitNewRepoNameBuf.size());
            lfsInitChoice();

            ImGui::BeginDisabled(busy || Sub<GitState>().ghUser.empty() || Sub<GitState>().gitNewRepoNameBuf[0] == '\0');
            icon(ICON_GIT_BRANCH, 22);
            if (ImGui::Button("GitHub にリポジトリを作成 (Public)", ImVec2(-1, ui::Px(32.0f))))
                createGitHubRepo(/*isPrivate=*/false, /*needInit=*/true, "Initial commit",
                                  Sub<GitState>().gitNewRepoNameBuf.data());
            icon(ICON_GIT_BRANCH, 22);
            if (ImGui::Button("GitHub にリポジトリを作成 (Private)", ImVec2(-1, ui::Px(32.0f))))
                createGitHubRepo(/*isPrivate=*/true, /*needInit=*/true, "Initial commit",
                                  Sub<GitState>().gitNewRepoNameBuf.data());
            ImGui::EndDisabled();
            if (Sub<GitState>().ghUser.empty())
                ImGui::TextDisabled("↑ 先に GitHub にログインしてください");

            ImGui::Spacing();
            ImGui::BeginDisabled(busy);
            if (ImGui::SmallButton("ローカルだけで管理する（GitHub には後で公開）"))
            {
                const bool useLfs = Sub<GitState>().gitUseLfsNew && Sub<GitState>().gitLfsInstalled;
                RunGitAsync("初期化", [root, useLfs]{ return gitops::InitRepositoryWithSceneMerge(root, useLfs); });
            }
            ImGui::EndDisabled();
        }
        else
        {
            lfsInitChoice();
            ImGui::BeginDisabled(busy);
            icon(ICON_GIT_BRANCH, 22);
            if (ImGui::Button("Git リポジトリを初期化", ImVec2(-1, ui::Px(32.0f))))
            {
                const bool useLfs = Sub<GitState>().gitUseLfsNew && Sub<GitState>().gitLfsInstalled;
                RunGitAsync("初期化", [root, useLfs]{ return gitops::InitRepositoryWithSceneMerge(root, useLfs); });
            }
            ImGui::EndDisabled();
        }

        ImGui::SeparatorText("クローン");
        ImGui::SetNextItemWidth(-FLT_MIN);
        ui::InputTextWithHint("##cloneurl", "https://github.com/owner/repo.git",
                                 Sub<GitState>().gitCloneBuf.data(), Sub<GitState>().gitCloneBuf.size());
        ImGui::BeginDisabled(busy || Sub<GitState>().gitCloneBuf[0] == '\0');
        if (ImGui::Button("このプロジェクトの隣にクローン", ImVec2(-1, 0)))
        {
            std::string url    = Sub<GitState>().gitCloneBuf.data();
            std::string parent = std::filesystem::path(root).parent_path().string();
            const GitRunOptions net = GitNetOptions();
            RunGitAsync("クローン", [url, parent, net]{
                std::string outDir;
                return GitIntegration::Clone(url, parent, outDir, net);
            });
        }
        ImGui::EndDisabled();

        ImGui::Spacing();
        outputLog();
        ImGui::End();
        return;
    }

    // ================= リポジトリあり（VS「Git 変更」風レイアウト）=================
    const std::string& branch = Sub<GitState>().gitBranchCache;
    const std::string& remote = Sub<GitState>().gitRemoteCache;
    const float fh = ImGui::GetFrameHeight();
    const float sp = ImGui::GetStyle().ItemSpacing.x;

    // 取り込まれるコミット数の数え直し（git を起動するので別スレッド。結果はマージのダイアログが毎フレーム拾う）
    auto startMergeCount = [&](const std::string& target)
    {
        Sub<GitState>().gitMergeCount = -1;
        // 待たずに差し替えられるよう、結果の置き場を共有して別スレッドへ渡す（古い数え直しの結果は古い置き場へ書かれ、混ざらない）
        auto slot = std::make_shared<std::atomic<int>>(kMergeCountPending);
        Sub<GitState>().gitMergeCountSlot = slot;
        std::thread([root, target, slot]{ slot->store(GitIntegration::CommitsToMerge(root, target)); }).detach();
    };

    // ---- 行1: ブランチ コンボ（全幅）。ドロップダウン内で新規ブランチも作れる ----
    {
        ImGui::BeginDisabled(busy);
        const char* curBr = branch.empty() ? (Sub<GitState>().gitDetached ? "(HEAD が特定のコミット)" : "(未コミット)") : branch.c_str();
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ui::BeginCombo("##branch", curBr))
        {
            for (const auto& ref : Sub<GitState>().gitBranchRefs)
            {
                const std::string& b = ref.name;
                const bool remoteOnly = !ref.local && ref.remote;   // ローカルには無く、リモート（origin）にしか無い
                ImGui::PushID(b.c_str());
                const std::string itemLabel = remoteOnly ? b + "  （リモートのみ）" : b;
                if (ImGui::Selectable(itemLabel.c_str(), b == branch) && b != branch)
                {
                    std::string target = b;
                    const GitRunOptions opt = GitNetOptions();   // 時間制限なし・キャンセル可
                    RunGitAsync("ブランチ切替", [root, target, opt]{ return GitIntegration::CheckoutBranch(root, target, opt); },
                                false, /*treeChange=*/true);
                }
                // ★各行を右クリックで「名前を変更 / 削除」。
                //   ポップアップはコンボを閉じてからでないと出せないので、
                //   ここでは要求だけ立てて 1 フレーム持ち越す（下の modal が拾う）。
                if (ImGui::BeginPopupContextItem("##brmenu"))
                {
                    ImGui::TextDisabled("%s", b.c_str());
                    ImGui::Separator();
                    ImGui::BeginDisabled(remoteOnly);   // リモートにしか無いブランチは、ローカルでは名前変更・削除できない
                    if (ImGui::MenuItem("名前を変更..."))
                    {
                        Sub<GitState>().gitBranchOpTarget  = b;
                        Sub<GitState>().gitBranchOpRequest = 1;
                        strncpy_s(Sub<GitState>().gitRenameBranchBuf.data(), Sub<GitState>().gitRenameBranchBuf.size(),
                                  b.c_str(), _TRUNCATE);
                        ImGui::CloseCurrentPopup();
                    }
                    ImGui::EndDisabled();
                    // 自分自身は取り込めない（git がエラーにする）ので出さない。
                    ImGui::BeginDisabled(b == branch);
                    if (ImGui::MenuItem("このブランチを取り込む（マージ）..."))
                    {
                        Sub<GitState>().gitBranchOpTarget  = b;
                        Sub<GitState>().gitBranchOpRequest = 3;
                        ImGui::CloseCurrentPopup();
                    }
                    ImGui::EndDisabled();
                    // 今いるブランチは git が削除を拒否する。押させてエラーを見せるより出さない。
                    ImGui::BeginDisabled(b == branch || remoteOnly);
                    if (ImGui::MenuItem("削除..."))
                    {
                        Sub<GitState>().gitBranchOpTarget  = b;
                        Sub<GitState>().gitBranchOpRequest = 2;
                        ImGui::CloseCurrentPopup();
                    }
                    ImGui::EndDisabled();
                    if (b == branch)
                        ImGui::TextDisabled("(今いるブランチはマージ/削除できません)");
                    ImGui::EndPopup();
                }
                ImGui::PopID();
            }
            ImGui::Separator();
            ImGui::TextDisabled("右クリックで名前変更 / 削除");
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ui::InputTextWithHint("##nb", "+ 新規ブランチ名 → Enter",
                    Sub<GitState>().gitNewBranchBuf.data(), Sub<GitState>().gitNewBranchBuf.size(),
                    ImGuiInputTextFlags_EnterReturnsTrue) && Sub<GitState>().gitNewBranchBuf[0] != '\0')
            {
                std::string nb = Sub<GitState>().gitNewBranchBuf.data();
                const GitRunOptions opt = GitNetOptions();
                RunGitAsync("ブランチ作成", [root, nb, opt]{ return GitIntegration::CreateBranch(root, nb, opt); },
                            false, /*treeChange=*/true);
                Sub<GitState>().gitNewBranchBuf.fill('\0');
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndCombo();
        }
        ImGui::EndDisabled();
    }

    // ---- ブランチの名前変更 / 削除（コンボの右クリックメニューから要求される）----
    // コンボが閉じたあとのこの位置で OpenPopup する（コンボの中からは開けない）。
    if (Sub<GitState>().gitBranchOpRequest == 1) { ImGui::OpenPopup("##branchRename"); Sub<GitState>().gitBranchOpRequest = 0; }
    if (Sub<GitState>().gitBranchOpRequest == 2) { ImGui::OpenPopup("##branchDelete"); Sub<GitState>().gitBranchOpRequest = 0; }
    if (Sub<GitState>().gitBranchOpRequest == 3)
    {
        // ★取り込むコミット数はここで 1 回だけ数える。git のプロセス起動なのでメインスレッドでは数えず、別スレッドへ任せる。
        //   ツールバーから開いた場合は取り込み元が未選択なので、選ばれた時に数える。
        Sub<GitState>().gitMergeCount = -1;
        if (!Sub<GitState>().gitBranchOpTarget.empty()) startMergeCount(Sub<GitState>().gitBranchOpTarget);
        ImGui::OpenPopup("##branchMerge");
        Sub<GitState>().gitBranchOpRequest = 0;
    }

    if (ImGui::BeginPopupModal("##branchMerge", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        // 取り込み元。ブランチを右クリックして開いたときは選択済み、
        // ツールバーのマージ ボタンから開いたときは空なのでここで選ばせる。
        ImGui::Text("今いるブランチ「%s」へ取り込みます", branch.c_str());
        ImGui::Spacing();
        ImGui::TextUnformatted("取り込み元");
        ImGui::SetNextItemWidth(ui::Px(320.0f));
        if (ui::BeginCombo("##mergesrc",
                Sub<GitState>().gitBranchOpTarget.empty() ? "(ブランチを選ぶ)" : Sub<GitState>().gitBranchOpTarget.c_str()))
        {
            for (const auto& ref : Sub<GitState>().gitBranchRefs)
            {
                const std::string& b = ref.name;
                if (b == branch) continue;   // 自分自身は取り込めない
                // リモートにしか無いブランチは origin/名前 を取り込む（GitIntegration::Merge / CommitsToMerge が解決する）
                const std::string itemLabel = (!ref.local && ref.remote) ? b + "  （リモートのみ）" : b;
                if (ImGui::Selectable(itemLabel.c_str(), b == Sub<GitState>().gitBranchOpTarget))
                {
                    Sub<GitState>().gitBranchOpTarget = b;
                    // ★選び直した時だけ数え直す（git のプロセス起動なので別スレッドで）。
                    startMergeCount(b);
                }
            }
            if (Sub<GitState>().gitBranches.size() <= 1)
                ImGui::TextDisabled("(取り込めるブランチがありません)");
            ImGui::EndCombo();
        }
        ImGui::Spacing();

        // 数え終わっていれば結果を取り込む
        const int slotValue = Sub<GitState>().gitMergeCountSlot ? Sub<GitState>().gitMergeCountSlot->load() : -1;
        const bool counting = Sub<GitState>().gitMergeCountSlot && slotValue == kMergeCountPending;
        if (Sub<GitState>().gitMergeCountSlot && !counting) Sub<GitState>().gitMergeCount = slotValue;

        if (Sub<GitState>().gitBranchOpTarget.empty())
            ImGui::TextDisabled("取り込み元を選ぶと、入るコミット数が出ます");
        else if (counting)
            ImGui::TextDisabled("取り込まれるコミット数を数えています...");
        else if (Sub<GitState>().gitMergeCount == 0)
            ImGui::TextColored(th::Good, "取り込むコミットはありません（すでに最新です）");
        else if (Sub<GitState>().gitMergeCount > 0)
            ImGui::Text("取り込まれるコミット: %d 件", Sub<GitState>().gitMergeCount);
        else
            ImGui::TextDisabled("取り込まれるコミット数を取得できませんでした");

        // ★未コミットの変更が残っていると git は merge を拒否することがある。
        //   エラーを見せてから気づかせるより、押す前に言う。
        if (!Sub<GitState>().gitChanges.empty())
            ImGui::TextColored(th::Warn,
                "⚠ 未コミットの変更が %zu 件あります。先にコミットするか退避してください",
                Sub<GitState>().gitChanges.size());

        ImGui::Spacing();
        ui::Checkbox("マージコミットを必ず作る (--no-ff)", &Sub<GitState>().gitMergeNoFF);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("ON: どのブランチから取り込んだかが履歴に残ります（機能ブランチ向け）\n"
                              "OFF: 早送りできるときは履歴を一直線のままにします");
        ImGui::TextDisabled("コンフリクトしたら下に一覧が出るので、そこで解消してコミットしてください");

        ImGui::Spacing();
        ImGui::BeginDisabled(busy || Sub<GitState>().gitBranchOpTarget.empty());
        if (ImGui::Button("マージ", ui::Px(120.0f, 0.0f)))
        {
            const std::string target = Sub<GitState>().gitBranchOpTarget;
            const bool        noff   = Sub<GitState>().gitMergeNoFF;
            const GitRunOptions opt = GitNetOptions();
            RunGitAsync("マージ",
                [root, target, noff, opt]{ return GitIntegration::Merge(root, target, noff, opt); }, false, /*treeChange=*/true);
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("キャンセル", ui::Px(120.0f, 0.0f))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    if (ImGui::BeginPopupModal("##branchRename", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        ImGui::Text("ブランチ名を変更: %s", Sub<GitState>().gitBranchOpTarget.c_str());
        ImGui::SetNextItemWidth(ui::Px(320.0f));
        const bool enter = ui::InputText("##newbrname", Sub<GitState>().gitRenameBranchBuf.data(),
                                            Sub<GitState>().gitRenameBranchBuf.size(),
                                            ImGuiInputTextFlags_EnterReturnsTrue);
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere(-1);

        const std::string newName = Sub<GitState>().gitRenameBranchBuf.data();
        const bool nameOk = GitIntegration::IsValidBranchName(newName) && newName != Sub<GitState>().gitBranchOpTarget;
        if (!newName.empty() && !GitIntegration::IsValidBranchName(newName))
            ImGui::TextColored(th::Bad, "ブランチ名に使えない文字が入っています");
        else
            ImGui::TextDisabled("空白や ~ ^ : ? * [ \\ .. は使えません");

        ImGui::BeginDisabled(busy || !nameOk);
        if (ImGui::Button("変更", ui::Px(120.0f, 0.0f)) || (enter && nameOk))
        {
            const std::string oldName = Sub<GitState>().gitBranchOpTarget;
            const std::string nn      = newName;
            RunGitAsync("ブランチ名の変更",
                [root, oldName, nn]{ return GitIntegration::RenameBranch(root, oldName, nn); });
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("キャンセル", ui::Px(120.0f, 0.0f))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    if (ImGui::BeginPopupModal("##branchDelete", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        ImGui::Text("ブランチを削除: %s", Sub<GitState>().gitBranchOpTarget.c_str());
        ImGui::TextWrapped("未マージのコミットがある場合、通常の削除は git が拒否します。"
                           "「強制削除」はそのコミットを捨てます（元に戻せません）。");
        ImGui::Spacing();
        ImGui::BeginDisabled(busy);
        if (ImGui::Button("削除", ui::Px(120.0f, 0.0f)))
        {
            const std::string target = Sub<GitState>().gitBranchOpTarget;
            RunGitAsync("ブランチ削除",
                [root, target]{ return GitIntegration::DeleteBranch(root, target, /*force=*/false); });
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.55f, 0.15f, 0.15f, 1.0f));
        if (ImGui::Button("強制削除", ui::Px(120.0f, 0.0f)))
        {
            const std::string target = Sub<GitState>().gitBranchOpTarget;
            RunGitAsync("ブランチ強制削除",
                [root, target]{ return GitIntegration::DeleteBranch(root, target, /*force=*/true); });
            ImGui::CloseCurrentPopup();
        }
        ImGui::PopStyleColor();
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("キャンセル", ui::Px(120.0f, 0.0f))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    // ---- 行2: GitHub アカウント ----
    if (Sub<GitState>().ghAvailable)
        renderGitHubAccountRow();

    // ---- リポジトリ URL（リモートがある間は常時表示。クリックでブラウザを開く）----
    if (!remote.empty())
    {
        std::string webUrl = GitIntegration::ToWebUrl(remote);
        if (!webUrl.empty() && ImGui::SmallButton((ICON_LINK " " + webUrl).c_str()))
            dx12e::guard::ShellExecuteGuarded(nullptr, "open", webUrl.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }

    // ---- 行3: 同期ツールバー（アイコンで並べる。ホバーで名前と意味が出る）----
    // ★以前は「更新」「フェッチ」の文字ボタンと ▲▼ の矢印ボタンが混在していて、
    //   どれが送信でどれが受信なのか押すまで分からなかった。色と形が違うアイコンなら
    //   狭いドックでも並びが崩れず、意味も一目で分かる。
    {
        ImGui::BeginDisabled(busy);

        // Lucide のアイコンボタン（フラット。ホバーで名前と意味が出る）。
        auto iconBtn = [&](const char* glyph, const char* id, const char* /*label*/, const char* tip) -> bool
        {
            return ui::IconButton(id, glyph, tip, false, nullptr, ui::Px(28.0f), ui::Px(17.0f));
        };

        if (iconBtn(ICON_REFRESH, "##girefresh", "更新",
                    "更新 — 変更とブランチ状態を取り直す"))
            Sub<GitState>().gitForceRefresh = true;

        // マージはリモートが無くても使える（ローカルブランチ同士の取り込み）。
        ImGui::SameLine();
        if (iconBtn(ICON_GIT_MERGE, "##gimerge", "マージ",
                    "マージ — 他のブランチを今いるブランチへ取り込む"))
        {
            Sub<GitState>().gitBranchOpTarget.clear();   // 取り込み元はダイアログで選ばせる
            Sub<GitState>().gitMergeCount      = -1;
            Sub<GitState>().gitBranchOpRequest = 3;
        }

        if (!remote.empty())
        {
            ImGui::SameLine(0, sp * 2);
            if (iconBtn(ICON_DOWNLOAD, "##gifetch", "フェッチ",
                        "フェッチ — リモートの最新を取ってくるだけ（作業ツリーは変えない）"))
            {
                const GitRunOptions net = GitNetOptions();
                RunGitAsync("フェッチ", [root, net]{ return GitIntegration::Fetch(root, net); });
            }
            ImGui::SameLine();
            if (iconBtn(ICON_ARROW_DOWN, "##gipull", "プル",
                        "プル — リモートの変更を取り込む（受信）"))
            {
                const GitRunOptions net = GitNetOptions();
                RunGitAsync("プル", [root, net]{ return GitIntegration::Pull(root, net); }, false, /*treeChange=*/true);
            }
            ImGui::SameLine();
            if (iconBtn(ICON_ARROW_UP, "##gipush", "プッシュ",
                        "プッシュ — 手元のコミットをリモートへ送る（送信）"))
            {
                const GitRunOptions net = GitNetOptions();
                RunGitAsync("プッシュ", [root, net]{ return GitIntegration::Push(root, true, net); });
            }

            // 未送信/未取得の件数。0 のときは出さない＝「何かある」ときだけ目に入る。
            const int ahead = Sub<GitState>().gitAhead < 0 ? 0 : Sub<GitState>().gitAhead;
            const int behind = Sub<GitState>().gitBehind < 0 ? 0 : Sub<GitState>().gitBehind;
            if (ahead > 0 || behind > 0)
            {
                ImGui::SameLine(0, sp * 2);
                ImGui::AlignTextToFramePadding();
                if (ahead > 0)
                {
                    ImGui::TextColored(th::Warn, "↑%d", ahead);
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip("未プッシュのコミットが %d 件", ahead);
                    if (behind > 0) ImGui::SameLine();
                }
                if (behind > 0)
                {
                    ImGui::TextColored(th::Warn, "↓%d", behind);
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip("未取得のコミットが %d 件", behind);
                }
            }
        }
        ImGui::EndDisabled();
    }

    ImGui::Spacing();
    statusBanner();
    GitTeamPanel::DrawGitWindowSummary(*m_editorCtx);   // 競合の予報・ロック数（あるときだけ）
    ImGui::Separator();

    // ---- コンフリクト一覧（pull/merge が競合で止まっている間だけ表示）----
    if (!Sub<GitState>().gitConflicts.empty())
    {
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.35f, 0.12f, 0.12f, 0.35f));
        ImGui::BeginChild("##conflicts", ImVec2(0, 0), true, ImGuiWindowFlags_AlwaysAutoResize);
        ImGui::TextColored(th::Bad, "⚠ コンフリクト %zu 件（解消してからコミットしてください）", Sub<GitState>().gitConflicts.size());
        for (const auto& path : Sub<GitState>().gitConflicts)
        {
            ImGui::PushID(path.c_str());
            ImGui::TextUnformatted(path.c_str());
            ImGui::BeginDisabled(busy);
            ImGui::SameLine();
            if (ImGui::SmallButton("自分優先"))
            {
                const GitRunOptions opt = GitNetOptions();
                RunGitAsync("コンフリクト解消", [root, path, opt]{ return GitIntegration::ResolveOurs(root, path, opt); }, false, /*treeChange=*/true);
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("HEAD（自分側）の内容で解消する");
            ImGui::SameLine();
            if (ImGui::SmallButton("相手優先"))
            {
                const GitRunOptions opt = GitNetOptions();
                RunGitAsync("コンフリクト解消", [root, path, opt]{ return GitIntegration::ResolveTheirs(root, path, opt); }, false, /*treeChange=*/true);
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("取り込んだ側（pull元/マージ元）の内容で解消する");
            ImGui::SameLine();
            if (ImGui::SmallButton("開く"))
                GitIntegration::OpenConflictFile(root, path);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("VSCode（無ければ既定アプリ）で開いて手動編集する");
            ImGui::EndDisabled();
            ImGui::PopID();
        }
        // ★どうしても解消できないときの逃げ道。これが無いと、コンフリクトで止まった作業ツリーから
        //   エディタだけでは抜けられず、コマンドラインを開く羽目になる。
        ImGui::Separator();
        ImGui::BeginDisabled(busy);
        if (ImGui::SmallButton("マージを中止"))
        {
            const GitRunOptions opt = GitNetOptions();
            RunGitAsync("マージ中止", [root, opt]{ return GitIntegration::AbortMerge(root, opt); }, false, /*treeChange=*/true);
        }
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("マージを取り消して、始める前の状態へ戻します（git merge --abort）");
        ImGui::EndChild();
        ImGui::PopStyleColor();
        ImGui::Spacing();
    }
    else if (Sub<GitState>().gitMergeInProgress)
    {
        ImGui::TextColored(th::Good, "✓ コンフリクトはすべて解消しました。下でコミットしてマージを完了してください。");
        ImGui::SameLine();
        ImGui::BeginDisabled(busy);
        if (ImGui::SmallButton("マージを中止"))
        {
            const GitRunOptions opt = GitNetOptions();
            RunGitAsync("マージ中止", [root, opt]{ return GitIntegration::AbortMerge(root, opt); }, false, /*treeChange=*/true);
        }
        ImGui::EndDisabled();
        ImGui::Spacing();
    }

    // ---- コミットメッセージ（複数行・空ならプレースホルダを重ね描き）----
    ImVec2 msgPos = ImGui::GetCursorScreenPos();
    ImGui::InputTextMultiline("##commitmsg", Sub<GitState>().gitCommitMsgBuf.data(), Sub<GitState>().gitCommitMsgBuf.size(),
                              ImVec2(-FLT_MIN, fh * 2.2f));
    if (Sub<GitState>().gitCommitMsgBuf[0] == '\0')
        ImGui::GetWindowDrawList()->AddText(
            ImVec2(msgPos.x + ui::Px(6.0f), msgPos.y + ImGui::GetStyle().FramePadding.y),
            ImGui::GetColorU32(ImGuiCol_TextDisabled), "メッセージを入力してください <必須>");
    GitTeamPanel::DrawSuggestButton(*m_editorCtx, Sub<ProjectState>().projectInfo.rootDir, Sub<GitState>().gitCommitMsgBuf.data(), Sub<GitState>().gitCommitMsgBuf.size(),
                                    !Sub<GitState>().gitOpRunning && !Sub<GitState>().gitChanges.empty());   // 4-C: 変更から規則でメッセージの案を作る（空のときだけ）

    // ---- コミット スプリットボタン（既定=コミット、▼=コミット&プッシュ）----
    auto doCommit = [&](bool alsoPush)
    {
        if (!SaveSceneForGit()) return;                  // シーン保存はメインスレッドで（Play 中は止める。起動シーンは書き換えない）
        std::string msg = Sub<GitState>().gitCommitMsgBuf.data();
        if (alsoPush)
        {
            const GitRunOptions net = GitNetOptions();
            RunGitAsync("コミット&プッシュ", [root, msg, net]{
                auto c = GitIntegration::CommitAll(root, msg, /*skipLargeCheck=*/false, net);
                if (c.exitCode == kGitExitLargeFile) return c;   // 100MB 以上のファイルがあるのでプッシュまで進まない
                // コミット失敗が「変更なし」(良性)か本当の失敗(hook却下/identity未設定)かを判定。
                const bool nothingStaged = GitIntegration::NothingStaged(root);
                auto p = GitIntegration::Push(root, true, net);
                p.output = c.output + "\n----\n" + p.output;
                if (!c.ok() && !nothingStaged)
                    p.exitCode = c.exitCode ? c.exitCode : 1;  // 本当のコミット失敗は全体失敗
                return p;
            }, false, /*treeChange=*/true);
        }
        else
        {
            const GitRunOptions opt = GitNetOptions();
            RunGitAsync("コミット", [root, msg, opt]{ return GitIntegration::CommitAll(root, msg, /*skipLargeCheck=*/false, opt); },
                        false, /*treeChange=*/true);
        }
    };
    // マージ解消後、選んだ側が HEAD と同一内容だと通常の変更差分は0件になる（それでもマージコミットとして
    // 成立する = git commit は成功する）ので、mid-merge のときは変更0件でもコミットボタンを塞がない。
    const bool canCommit = (!Sub<GitState>().gitChanges.empty() || Sub<GitState>().gitMergeInProgress) && Sub<GitState>().gitCommitMsgBuf[0] != '\0';
    ImGui::BeginDisabled(busy || !canCommit);
    icon(ICON_GIT_COMMIT, 18);
    if (ImGui::Button("すべてをコミット", ImVec2(ImGui::GetContentRegionAvail().x - fh - ui::Px(1.0f), 0)))
        doCommit(false);
    ImGui::SameLine(0, ui::Px(1.0f));
    if (ImGui::ArrowButton("##commitdrop", ImGuiDir_Down))
        ImGui::OpenPopup("##commitopts");
    ImGui::EndDisabled();
    if (ImGui::BeginPopup("##commitopts"))
    {
        if (ImGui::Selectable("コミット"))                 doCommit(false);
        if (!remote.empty() && ImGui::Selectable("コミット & プッシュ")) doCommit(true);
        {
            const std::string lbl = "選んだ変更だけをコミット（" + std::to_string(GitStagedCount()) + " 件）";
            ImGui::BeginDisabled(GitStagedCount() == 0);
            if (ImGui::Selectable(lbl.c_str())) CommitStagedOnly(root);
            ImGui::EndDisabled();
        }
        ImGui::EndPopup();
    }

    // ---- リベース・チェリーピック・リバートの途中（このウィンドウからは完了できないので案内だけ）----
    if (Sub<GitState>().gitRepoState == GitRepoState::Rebasing || Sub<GitState>().gitRepoState == GitRepoState::CherryPicking
        || Sub<GitState>().gitRepoState == GitRepoState::Reverting)
    {
        const char* what = Sub<GitState>().gitRepoState == GitRepoState::Rebasing ? "リベース"
                         : Sub<GitState>().gitRepoState == GitRepoState::CherryPicking ? "チェリーピック" : "リバート";
        ImGui::TextColored(th::Warn, "⚠ %s の途中です。コマンドラインで完了または中止してください", what);
    }

    // ---- 100MB 以上のファイルでコミットを止めたときの案内 ----
    if (!Sub<GitState>().gitLargeBlocked.empty())
    {
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.35f, 0.25f, 0.08f, 0.35f));
        ImGui::BeginChild("##largefiles", ImVec2(0, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
        ImGui::TextColored(th::Warn, "⚠ 100MB 以上のファイルがあるため、コミットを中止しました");
        ImGui::TextDisabled("GitHub は 100MB を超えるファイルを受け付けません。Git LFS で管理するか、Git の対象から外してください。");
        if (Sub<GitState>().gitLfsInstalled && Sub<GitState>().gitLfs.repoUsesLfs && !Sub<GitState>().gitLfs.hooksInstalled)
            ImGui::TextColored(th::Warn, "このリポジトリは LFS で管理する設定ですが、git の LFS が有効になっていません（git lfs install が必要です）。「LFS で管理」を押すと有効にします");
        for (const auto& f : Sub<GitState>().gitLargeBlocked)
            ImGui::BulletText("%s  (%.1f MB)", f.path.c_str(), static_cast<double>(f.size) / (1024.0 * 1024.0));
        ImGui::Spacing();
        ImGui::BeginDisabled(busy || !Sub<GitState>().gitLfsInstalled);
        if (ImGui::Button("LFS で管理"))
        {
            // 画像・モデルなどは拡張子ごとの "*.ext"。.json / .prefab / .lua など文字のファイルと、拡張子が無いファイルは
            // 同じ拡張子の小さい設定ファイルを巻き込まないよう、そのパスだけ（空白などは .gitattributes の書式でエスケープ）
            std::vector<std::string> pats;
            for (const auto& f : Sub<GitState>().gitLargeBlocked)
            {
                const std::string pat = gitparse::LfsPatternForFile(f.path);
                if (std::find(pats.begin(), pats.end(), pat) == pats.end()) pats.push_back(pat);
            }
            RunGitAsync("LFS で管理", [root, pats]{ return GitIntegration::EnableLfs(root, pats, false); });
        }
        ImGui::EndDisabled();
        if (!Sub<GitState>().gitLfsInstalled && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("Git LFS が入っていません。下の「大きいファイル（Git LFS）」からインストールできます");
        ImGui::SameLine();
        ImGui::BeginDisabled(busy);
        if (ImGui::Button(".gitignore に追加"))
        {
            std::vector<std::string> lines;
            for (const auto& f : Sub<GitState>().gitLargeBlocked) lines.push_back("/" + f.path);
            RunGitAsync(".gitignore に追加", [root, lines]{
                GitResult r;
                r.exitCode = GitIntegration::AppendGitignoreLines(root, lines) ? 0 : 1;
                r.output = r.exitCode == 0 ? ".gitignore に追加しました" : ".gitignore に書けませんでした";
                return r;
            });
        }
        ImGui::EndDisabled();
        ImGui::EndChild();
        ImGui::PopStyleColor();
        ImGui::Spacing();
    }
    else if (!Sub<GitState>().gitLargeWarned.empty())
    {
        ImGui::TextColored(th::Warn, "⚠ 50MB 以上のファイルがあります（%zu 件）。LFS での管理をおすすめします", Sub<GitState>().gitLargeWarned.size());
    }

    ImGui::Spacing();

    // ---- 変更 (N) ツリー ----
    std::string changesHdr = "変更 (" + std::to_string(Sub<GitState>().gitChanges.size()) + ")###changes";
    if (ui::CollapsingHeader(changesHdr.c_str(), ImGuiTreeNodeFlags_DefaultOpen))
    {
        if (Sub<GitState>().gitChanges.empty())
            ImGui::TextDisabled("変更なし（クリーン）");
        else
            RenderGitChangeTree(root, busy);   // 段階 2: ステージ・破棄・差分つきのツリー（ApplicationGitUi.cpp）
    }

    RenderGitStashSection(root, busy);
    RenderGitSceneMergeSection(root, busy);

    // ---- リモート未設定: URL 手動設定 + GitHub 新規作成 ----
    if (remote.empty())
    {
        ImGui::SeparatorText("リモート未設定");
        ImGui::TextDisabled("プッシュ先がまだありません。URL を設定するか、GitHub に新規作成してください。");
        ImGui::SetNextItemWidth(-ui::Px(70.0f));
        ui::InputTextWithHint("##remote", "https://github.com/owner/repo.git",
                                 Sub<GitState>().gitRemoteBuf.data(), Sub<GitState>().gitRemoteBuf.size());
        ImGui::SameLine();
        ImGui::BeginDisabled(busy || Sub<GitState>().gitRemoteBuf[0] == '\0');
        if (ImGui::Button("設定", ImVec2(-FLT_MIN, 0)))
        {
            std::string url = Sub<GitState>().gitRemoteBuf.data();
            RunGitAsync("リモート設定", [root, url]{ return GitIntegration::AddRemote(root, url); });
        }
        ImGui::EndDisabled();

        if (Sub<GitState>().ghAvailable)
        {
            ImGui::TextDisabled("リポジトリ名");
            ImGui::SetNextItemWidth(-FLT_MIN);
            ui::InputText("##reponame2", Sub<GitState>().gitNewRepoNameBuf.data(), Sub<GitState>().gitNewRepoNameBuf.size());

            ImGui::BeginDisabled(busy || Sub<GitState>().gitNewRepoNameBuf[0] == '\0');
            std::string msg2 = Sub<GitState>().gitCommitMsgBuf.data();
            if (ImGui::Button("GitHub に作成 (private) & push", ImVec2(-FLT_MIN, 0)))
                createGitHubRepo(/*isPrivate=*/true, /*needInit=*/false, msg2, Sub<GitState>().gitNewRepoNameBuf.data());
            if (ImGui::Button("GitHub に作成 (public) & push",  ImVec2(-FLT_MIN, 0)))
                createGitHubRepo(/*isPrivate=*/false, /*needInit=*/false, msg2, Sub<GitState>().gitNewRepoNameBuf.data());
            ImGui::EndDisabled();
        }
    }

    // ---- 大きいファイル（Git LFS）----
    if (ui::CollapsingHeader("大きいファイル（Git LFS）"))
    {
        if (!Sub<GitState>().gitLfsInstalled)
        {
            ImGui::TextWrapped("Git LFS が入っていません。画像・音声・モデルなどの大きいファイルを GitHub に置くには LFS が必要です。");
            ImGui::BeginDisabled(busy);
            if (ImGui::Button("Git LFS をインストール"))
            {
                Sub<GitState>().gitOutput = "Git LFS をインストール中...（winget の GitHub.GitLFS を使います。無ければダウンロードページを開きます）";
                Sub<GitState>().gitInstallPending = true;
                RunGitAsync("Git LFS インストール", [this]{ return GitIntegration::InstallGitLfs(Sub<GitState>().gitAbort); });
            }
            ImGui::EndDisabled();
        }
        else
        {
            if (Sub<GitState>().gitLfs.repoUsesLfs && Sub<GitState>().gitLfs.hooksInstalled)
                ImGui::TextColored(th::Good, "✓ このリポジトリは LFS を使っています（%zu 種類）", Sub<GitState>().gitLfs.trackedPatterns.size());
            else if (Sub<GitState>().gitLfs.repoUsesLfs)
                ImGui::TextColored(th::Warn, "⚠ .gitattributes に LFS の設定がありますが、このコピーでは有効になっていません");
            else
                ImGui::TextDisabled("まだ LFS を使っていません。");
            if (!Sub<GitState>().gitLfs.trackedPatterns.empty())
            {
                std::string joined;
                for (const auto& p : Sub<GitState>().gitLfs.trackedPatterns) { if (!joined.empty()) joined += "  "; joined += p; }
                ImGui::TextWrapped("%s", joined.c_str());
            }
            ui::Checkbox("今あるファイルも LFS の形に直す（add --renormalize）", &Sub<GitState>().gitLfsRenormalize);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("すでにコミット済みの画像などを、次のコミットで LFS のポインタへ置き換えます。\n履歴は書き換えません（過去のコミットに残る分は小さくなりません）");
            ImGui::BeginDisabled(busy);
            if (ImGui::Button("大きいファイルを LFS で管理する", ImVec2(-FLT_MIN, 0)))
            {
                const bool renorm = Sub<GitState>().gitLfsRenormalize;
                RunGitAsync("LFS を有効化", [root, renorm]{
                    return GitIntegration::EnableLfs(root, std::vector<std::string>{}, renorm);   // 空 = 既定の対象（画像・音声・モデルなど）
                });
            }
            ImGui::EndDisabled();
        }
    }

    // ---- 自動フェッチ ----
    if (!remote.empty())
    {
        if (ui::Checkbox("5 分ごとにリモートの更新を確認する", &Sub<GitState>().gitAutoFetch))
        {
            PersistSet("git_auto_fetch", Sub<GitState>().gitAutoFetch ? 1.0 : 0.0);
            Sub<GitState>().gitSvc.SetAutoFetch(Sub<GitState>().gitAutoFetch, 300);
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("リモートがあるとき、この窓を開いている間だけ、5 分ごとにフェッチ（取得のみ）します。\n新しいコミットがあればお知らせします");
    }

    ImGui::Spacing();
    outputLog();

    ImGui::End();
}


bool Application::BuildGameStandalone(const std::string& projectRoot)
{
    namespace fs = std::filesystem;
    // ★CLI(--build)はプロジェクトを【開かない】ので BeginProjectLoad を通らず、
    //   buildConfig が空のまま来る。ここで build_settings.json を読まないと開始シーンが
    //   既定の "scenes/default.json" になり、【存在しないシーンを指す配布物】ができる。
    //   (Junction を --build したら startScene = scenes/default.json で焼かれていた)
    if (m_editorCtx && !projectRoot.empty() && m_editorCtx->buildConfig.startScene.empty())
    {
        LoadProjectBuildConfig(*m_editorCtx, projectRoot);
        if (m_editorCtx->buildConfig.startScene.empty())
        {
            // build_settings.json が無いプロジェクトは .dx12proj の defaultScene を使う
            std::error_code ec;
            for (const auto& de : fs::directory_iterator(projectRoot, ec))
            {
                if (de.path().extension() != ".dx12proj") continue;
                ProjectInfo info;
                if (Project::Load(de.path().string(), info) && !info.defaultScene.empty())
                    m_editorCtx->buildConfig.startScene = info.defaultScene;
                break;
            }
        }
        // ★出力先だけは build_settings.json に従わない。CLI の --build は昔から
        //   <projectDir>/build/game に出す約束で、CI もそこを見る。GUI の Build ボタンだけが
        //   outputDir(ユーザーが選んだ配布先)を使う。
        m_editorCtx->buildConfig.outputDir.clear();
        if (!m_editorCtx->buildConfig.startScene.empty())
            Logger::Info("ヘッドレスビルド: 開始シーン = {}", m_editorCtx->buildConfig.startScene);
    }
    // 開始シーンを title.json に（あれば）。無ければ現在の currentScenePath を使う。
    // ★buildConfig.startScene が決まっていれば BuildGame がそちらを優先する。
    std::string title = PathResolver::AssetsDir() + "scenes/title.json";
    if (std::filesystem::exists(title))
        m_editorCtx->currentScenePath = title;
    return BuildGame();
}

// BuildGame / BakeTexturesIntoPak（ゲームのビルド本体と裏ジョブ化）は ApplicationBuild.cpp へ移した。

// 「ビルド設定」ウィンドウ（Unity の Build Settings / Unreal の Packaging 相当）。
// 構成・開始シーン・出力先を決めてから「ビルド」で BuildGame を実行する。
void Application::RenderBuildSettingsWindow()
{
    if (!m_editorCtx || !m_editorCtx->showBuildSettings)
        return;

    namespace fs = std::filesystem;
    auto& cfg = m_editorCtx->buildConfig;
    const auto before = cfg;   // フレーム末尾の変更検知→プロジェクトへ自動保存用

    ImGui::SetNextWindowSize(ui::Px(380.0f, 0.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("ビルド設定", &m_editorCtx->showBuildSettings))
    {
        ImGui::End();
        return;
    }

    ImGui::TextDisabled("ゲームを単体 exe + 暗号化アセット(game.unopak) に書き出す");
    ImGui::Spacing();

    // ===== シーン =====
    if (ui::CollapsingHeader("シーン", ImGuiTreeNodeFlags_DefaultOpen))
    {
        std::vector<std::string> scenes;
        std::string scenesDir = PathResolver::AssetsDir() + "scenes";
        if (fs::exists(scenesDir))
            for (auto& e : fs::directory_iterator(scenesDir))
                if (e.is_regular_file() && e.path().extension() == ".json")
                    scenes.push_back("scenes/" + e.path().filename().string());

        const char* curLabel = cfg.startScene.empty()
            ? "(\xe7\x8f\xbe\xe5\x9c\xa8\xe9\x96\x8b\xe3\x81\x84\xe3\x81\xa6\xe3\x81\x84\xe3\x82\x8b\xe3\x82\xb7\xe3\x83\xbc\xe3\x83\xb3)"  // (現在開いているシーン)
            : cfg.startScene.c_str();
        if (pg::Begin("##bsScene"))
        {
        pg::Label("開始シーン", "全シーンが game.unopak に含まれます。起動シーンを選びます。");
        if (ui::BeginCombo("##startScene", curLabel))
        {
            if (ImGui::Selectable("(\xe7\x8f\xbe\xe5\x9c\xa8\xe9\x96\x8b\xe3\x81\x84\xe3\x81\xa6\xe3\x81\x84\xe3\x82\x8b\xe3\x82\xb7\xe3\x83\xbc\xe3\x83\xb3)",
                                  cfg.startScene.empty()))
                cfg.startScene.clear();
            for (auto& s : scenes)
                if (ImGui::Selectable(s.c_str(), s == cfg.startScene))
                    cfg.startScene = s;
            ImGui::EndCombo();
        }
        pg::End();
        }
    }

    // ===== 製品 =====
    if (ui::CollapsingHeader("製品", ImGuiTreeNodeFlags_DefaultOpen))
    {
        struct Res { const char* name; int w, h; };
        static const Res presets[] = {
            {"1280 x 720 (HD)",   1280, 720},
            {"1600 x 900",        1600, 900},
            {"1920 x 1080 (FHD)", 1920, 1080},
            {"2560 x 1440 (QHD)", 2560, 1440},
        };
        std::string cur = std::to_string(cfg.width) + " x " + std::to_string(cfg.height);
        if (pg::Begin("##bsProduct"))
        {
            pg::InputText("ゲーム名", cfg.title, sizeof(cfg.title), 0, nullptr,
                          "ウィンドウタイトル / exe名。exe名・フォルダ名には英数・空白・_- のみが使われます");
            pg::Label("解像度");
            if (ui::BeginCombo("##respreset", cur.c_str()))
            {
                for (auto& p : presets)
                    if (ImGui::Selectable(p.name, p.w == cfg.width && p.h == cfg.height))
                    {
                        cfg.width  = p.w;
                        cfg.height = p.h;
                    }
                ImGui::EndCombo();
            }
            pg::Int("幅", &cfg.width, 1.0f, 320, 7680);
            pg::Int("高さ", &cfg.height, 1.0f, 240, 4320);
            pg::End();
        }
        cfg.width  = std::clamp(cfg.width,  320, 7680);
        cfg.height = std::clamp(cfg.height, 240, 4320);
    }

    // ===== 起動スプラッシュ =====
    // ゲームの起動が重いときだけ、ゲームの絵（PNG / JPG）を出す。保存先は assets/splash.json（title / version / accent など既存のキーは保つ）。
    if (ui::CollapsingHeader("起動スプラッシュ", 0))
    {
        struct SplashUi
        {
            std::string dir;                              // 読み込んだ assets
            splash::StartupSplashSettings s;
            std::vector<std::string> images;              // 選択肢（コンボを開いたときに数え直す）
            bool listed = false;
            std::string infoImage;                        // info を作った画像
            std::string info;
            bool infoBad = false;
        };
        static SplashUi su;
        const std::string assetsDirUtf8 = PathResolver::AssetsDir();
        const fs::path assetsDir = fs::path(PathResolver::Utf8ToWide(assetsDirUtf8));
        if (su.dir != assetsDirUtf8)
        {
            su = SplashUi();
            su.dir = assetsDirUtf8;
            su.s = splash::LoadStartupSplashSettings(assetsDir);
        }
        const splash::StartupSplashSettings splashBefore = su.s;
        if (su.infoImage != su.s.image || (su.info.empty() && !su.s.image.empty()))
        {
            su.infoImage = su.s.image;
            su.info.clear();
            su.infoBad = false;
            if (!su.s.image.empty())
            {
                std::error_code iec;
                const fs::path ip = assetsDir / fs::path(PathResolver::Utf8ToWide(su.s.image));
                if (!fs::is_regular_file(ip, iec))
                {
                    su.info = "ファイルが見つかりません。起動画面は題名とメーターになります";
                    su.infoBad = true;
                }
                else
                {
                    std::ifstream imf(ip, std::ios::binary);
                    const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(imf)), std::istreambuf_iterator<char>());
                    int iw = 0, ih = 0;
                    const char* why = "";
                    if (keyart::ImageWithinLimits(bytes.data(), bytes.size(), iw, ih, &why))
                        su.info = std::to_string(iw) + " x " + std::to_string(ih) + " px  /  " + std::to_string(bytes.size() / 1024) + " KB";
                    else
                    {
                        su.info = std::string(why) == "too-large-bytes"  ? "8MB を超えています。題名とメーターになります"
                                : std::string(why) == "too-large-pixels" ? "4096px を超えています（" + std::to_string(iw) + " x " + std::to_string(ih) + "）。題名とメーターになります"
                                                                         : "PNG / JPG として読めません。題名とメーターになります";
                        su.infoBad = true;
                    }
                }
            }
        }

        ImGui::TextDisabled("起動が重いときだけ、ゲームの窓より先に出します。");
        if (su.s.readOnly)
        {
            ImGui::PushStyleColor(ImGuiCol_Text, theme::Bad);
            ImGui::TextUnformatted("assets/splash.json を読めないため、ここからは変更できません");
            ImGui::PopStyleColor();
        }
        else if (pg::Begin("##bsSplash"))
        {
            pg::Label("画像", "assets 内の PNG（透過可）か JPG。推奨 1280x720。空なら題名とメーターの画面になります。");
            const char* imgLabel = su.s.image.empty() ? "(なし)" : su.s.image.c_str();
            if (ui::BeginCombo("##splashImage", imgLabel))
            {
                if (!su.listed)
                {
                    su.listed = true;
                    su.images.clear();
                    std::error_code lec;
                    for (fs::recursive_directory_iterator it(assetsDir, fs::directory_options::skip_permission_denied, lec), end; !lec && it != end && su.images.size() < 400; it.increment(lec))
                    {
                        if (!it->is_regular_file(lec)) continue;
                        std::string ext = it->path().extension().string();
                        for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                        if (ext != ".png" && ext != ".jpg" && ext != ".jpeg") continue;
                        su.images.push_back(PathResolver::WideToUtf8(fs::relative(it->path(), assetsDir, lec).generic_wstring()));
                    }
                    std::sort(su.images.begin(), su.images.end());
                }
                if (ImGui::Selectable("(なし)", su.s.image.empty())) su.s.image.clear();
                for (const std::string& im : su.images)
                    if (ImGui::Selectable(im.c_str(), im == su.s.image)) su.s.image = im;
                ImGui::EndCombo();
            }
            else
            {
                su.listed = false;
            }
            pg::Int("遅いときだけ出す (ms)", &su.s.showAfterMs, 10.0f, 0, splash::kSplashTimingMaxMs, nullptr,
                    "起動からこの時間までにゲームの準備ができれば、スプラッシュを一度も出さずにゲームの窓を出します。0 で必ず出します。");
            pg::Int("最低表示 (ms)", &su.s.minShowMs, 10.0f, 0, splash::kSplashTimingMaxMs, nullptr,
                    "一度出したら、最低この時間は見せてから消します（チラつき防止）。");
            pg::Checkbox("進み具合のバー", &su.s.progressBar, "画像の下端に、起動の進み具合を細いバーで出します。");
            pg::End();
        }
        if (!su.info.empty())
        {
            if (su.infoBad) ImGui::PushStyleColor(ImGuiCol_Text, theme::Bad);
            else ImGui::PushStyleColor(ImGuiCol_Text, theme::TextMid);
            ImGui::TextWrapped("%s", su.info.c_str());
            ImGui::PopStyleColor();
        }
        if (!su.s.readOnly && su.s != splashBefore)
        {
            su.s.showAfterMs = splash::ClampSplashTimingMs(su.s.showAfterMs);
            su.s.minShowMs = splash::ClampSplashTimingMs(su.s.minShowMs);
            const auto wr = splash::SaveStartupSplashSettings(assetsDir, su.s);
            if (!wr)
            {
                Logger::Warn("起動スプラッシュの設定を保存できません: {}", wr.error);
                m_editorCtx->Notify(ui::ToastKind::Warn, "起動スプラッシュの設定を保存できません: " + wr.error);
            }
        }
    }

    // ===== 出力先 =====
    if (ui::CollapsingHeader("出力先", ImGuiTreeNodeFlags_DefaultOpen))
    {
        char pathBuf[1024];
        strncpy_s(pathBuf,
                  cfg.outputDir.empty()
                    ? "(\xe6\x9c\xaa\xe9\x81\xb8\xe6\x8a\x9e \xe2\x80\x94 \xe3\x83\x93\xe3\x83\xab\xe3\x83\x89\xe6\x99\x82\xe3\x81\xab\xe9\x81\xb8\xe6\x8a\x9e)"  // (未選択 — ビルド時に選択)
                    : cfg.outputDir.c_str(),
                  _TRUNCATE);
        if (pg::Begin("##bsOutput"))
        {
            pg::Label("配置先フォルダ", "選んだフォルダ直下に \"<製品名>_build\" を作って出力します。");
            ImGui::SetNextItemWidth(-ui::Px(92.0f));
            ui::InputText("##outdir", pathBuf, sizeof(pathBuf), ImGuiInputTextFlags_ReadOnly);
            ImGui::SameLine();
            if (ImGui::Button("\xe5\x8f\x82\xe7\x85\xa7...", ImVec2(-1.0f, 0.0f)))  // 参照...
            {
                std::string dir;
                if (ProjectManager::PickFolder(m_window->GetHwnd(), dir, L"ビルドの配置先フォルダを選択"))
                    cfg.outputDir = dir;
            }
            pg::Checkbox("ビルド後にフォルダを開く", &cfg.openFolderAfterBuild);
            pg::End();
        }
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    // ===== ビルド実行 =====
    // ビルドは裏ジョブ（エディタは操作できるまま）。走っている間は進捗とキャンセルを出す。
    if (m_editorCtx->buildRunning && Sub<BuildState>().buildJob)
    {
        const BuildProgress& bp = Sub<BuildState>().buildJob->progress;
        const int stage = bp.stage.load();
        ImGui::TextUnformatted("ビルド中...");
        ImGui::SameLine();
        ImGui::TextDisabled("%d/%d %s", stage, BuildProgress::kStageCount, BuildProgress::StageName(stage));
        const bool indeterminate = (stage >= 4 && bp.total.load() == 0);
        char overlay[64];
        snprintf(overlay, sizeof(overlay), "%.0f%%  (%.0f 秒)", m_editorCtx->buildFraction * 100.0f, bp.ElapsedSec());
        std::string detail;
        { std::lock_guard<std::mutex> lk(bp.mu); detail = bp.detail; }
        // 進みが読めない段（テクスチャの事前生成）は生存ティック（時間では回さない。ジョブの報告 1 件で 1 目盛り）。それ以外は割合。
        if (indeterminate)
        {
            // 段 4 は件数を持たないので、ジョブが detail を更新した回数を出来事として数える（段が変わったら数え直す）。
            static int s_tickStage = 0;
            static std::string s_tickDetail;
            static uint32_t s_tickEvents = 0;
            if (s_tickStage != stage) { s_tickStage = stage; s_tickDetail.clear(); s_tickEvents = 0; }
            if (detail != s_tickDetail) { s_tickDetail = detail; ++s_tickEvents; }
            ui::GaugeTicker("##buildTick", s_tickEvents, 20.0f, bp.ElapsedSec());
        }
        else
        {
            ui::ProgressBar("##buildProg", m_editorCtx->buildFraction);
            ImGui::TextDisabled("%s", overlay);
        }
        if (!detail.empty()) ImGui::TextDisabled("%s", detail.c_str());
        ImGui::TextDisabled("ビルド中も編集できますが、配布物には保存済みの内容が入ります。");
        if (ImGui::Button("キャンセル", ImVec2(-1.0f, ui::Px(30.0f))))
            CancelBuildGame();
    }
    else
    {
    const bool doBuild = ui::PrimaryButton("ビルド", ImVec2(-1.0f, ui::Px(38.0f)));
    if (doBuild)
    {
        bool proceed = true;
        if (cfg.outputDir.empty())   // 未選択なら今すぐフォルダを選ばせる
        {
            std::string dir;
            if (ProjectManager::PickFolder(m_window->GetHwnd(), dir, L"ビルドの配置先フォルダを選択"))
                cfg.outputDir = dir;
            else
                proceed = false;
        }
        if (proceed)
            m_editorCtx->pendingBuildGame = true;   // フレーム境界で裏ジョブとして開始
    }
    }

    if (m_editorCtx->buildCompleteFlash > 0.0f)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, theme::Good);
        ImGui::TextUnformatted("\xe2\x9c\x93 \xe3\x83\x93\xe3\x83\xab\xe3\x83\x89\xe5\xae\x8c\xe4\xba\x86");  // ✓ ビルド完了
        ImGui::PopStyleColor();
        m_editorCtx->buildCompleteFlash -= m_gameClock.GetDeltaTime();
    }
    else if (m_editorCtx->buildErrorFlash > 0.0f)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, theme::Bad);
        ImGui::TextUnformatted("\xe2\x9c\x97 \xe3\x83\x93\xe3\x83\xab\xe3\x83\x89\xe5\xa4\xb1\xe6\x95\x97 (dx12_engine.log)");  // ✗ ビルド失敗
        ImGui::PopStyleColor();
        m_editorCtx->buildErrorFlash -= m_gameClock.GetDeltaTime();
    }

    // 変更があればプロジェクトへ即保存（<ルート>/build_settings.json。開き直しでも保持）
    if (strcmp(before.title, cfg.title) != 0 || before.width != cfg.width ||
        before.height != cfg.height || before.startScene != cfg.startScene ||
        before.outputDir != cfg.outputDir ||
        before.openFolderAfterBuild != cfg.openFolderAfterBuild)
        SaveProjectBuildConfig(*m_editorCtx, Sub<ProjectState>().loadInfo.rootDir);

    ImGui::End();
}



} // namespace dx12e
