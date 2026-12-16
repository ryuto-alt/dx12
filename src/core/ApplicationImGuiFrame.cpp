// ===========================================================================
// Application: エディタ UI の描画（RenderImGuiFrame）
// ---------------------------------------------------------------------------
// ApplicationRender.cpp から関数単位で逐語に移した実装 TU（docs/REFACTOR_MAP.md の R5）。
// 共有の include / 入れ子型 / 補助関数は ApplicationRenderInternal.h。
// ===========================================================================
#include "core/ApplicationRenderInternal.h"
#include "gui/uiv2/UiV2LargeIcons.h"
#include "gui/uiv2/UiV2Theme.h"

namespace dx12e
{
using namespace appdetail;

// ---------------------------------------------------------------------------
// ImGui フレーム（ランチャー / エディタ UI / 各種設定窓 / ゲーム内 UI）とシーントランジション。
// ---------------------------------------------------------------------------
void Application::RenderImGuiFrame(RenderFrameContext& frame)
{
    using namespace DirectX;
    ID3D12GraphicsCommandList* const nativeCmdList = frame.cmd;
    const u32 vpLeft = frame.vpLeft, vpTop = frame.vpTop, vpW = frame.vpW, vpH = frame.vpH;
    const D3D12_CPU_DESCRIPTOR_HANDLE rtv = frame.rtv;

    // ---- ImGui フレーム ----
    m_imguiManager->BeginFrame();
    ImGuizmo::BeginFrame();

    // フローティングツール窓のホバー判定ラッチ。各窓は ImGui パス後半(EditorLayer::Render より後)で
    // ThisFrame を立てるため、読む側(HandleCameraNavigation 等)は前フレームの確定値を参照する。
    m_editorCtx->floatingToolWindowHovered = m_editorCtx->floatingToolWindowHoveredThisFrame;
    m_editorCtx->floatingToolWindowHoveredThisFrame = false;

    // ★エンジン組み込みの assets/。プロジェクトを開くと PathResolver::AssetsDir() はそのプロジェクトの assets/ へ
    //   切り替わるので、ランチャーへ「戻った」あとはそこにヒーロー画像などが無い。exe の位置から引き直して固定する
    //   （配布 = exe 隣の assets/、開発 = build/release の 2 つ上のリポジトリ直下 assets/）。
    static const std::string s_engineAssets = []() -> std::string
    {
        namespace fs = std::filesystem;
        wchar_t exe[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        const fs::path dir = fs::path(exe).parent_path();
        std::error_code ec;
        for (const fs::path& c : { dir / "assets", dir / ".." / ".." / "assets", dir / ".." / "assets" })
            if (fs::exists(c / "editor" / "icons" / "logo.png", ec))
                return launcher::PathToUtf8(fs::weakly_canonical(c, ec)) + "/";
        return PathResolver::AssetsDir();
    }();
    // 画像（PNG・絶対パス・UTF-8）を読んで GPU へ上げる。ランチャーのサムネイルと v2 の大アイコンが使う。
    //   同じファイルは更新日時 + サイズをキーにキャッシュ。呼ばれるのは ImGui フレーム中（nativeCmdList が開いている間）。
    auto loadImageFile = [this, nativeCmdList](const std::string& abs) -> LauncherImage
    {
        LauncherImage out;
        if (!m_resourceManager || !m_srvHeap) return out;
        namespace fs = std::filesystem;
        const fs::path p = launcher::PathFromUtf8(abs);
        std::error_code ec;
        const auto sz = fs::file_size(p, ec);
        if (ec || sz == 0 || sz > (64u << 20)) return out;
        const auto mt = fs::last_write_time(p, ec);
        std::ifstream f(p, std::ios::binary);
        if (!f) return out;
        std::vector<uint8_t> bytes(static_cast<size_t>(sz));
        f.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        if (!f) return out;
        const std::string key = "launcher:" + abs + "|" + std::to_string(sz) + "|"
                              + std::to_string(static_cast<long long>(mt.time_since_epoch().count()));
        Texture* t = m_resourceManager->GetOrLoadEmbeddedTexture(key, bytes.data(), bytes.size(), "png", nativeCmdList, /*srgb*/ true);
        if (!t) return out;
        out.id = m_srvHeap->GetGpuHandle(t->GetSrvIndex()).ptr;
        out.w  = static_cast<int>(t->GetWidth());
        out.h  = static_cast<int>(t->GetHeight());
        return out;
    };
    // UI v2（R2）: 大アイコン（色つき PNG）の読み込み口。ui.v2 が OFF のときは何もしない。
    if (ui::v2::Active())
        ui::v2::icons::SetLargeLoader(
            [loadImageFile](const std::string& abs) { const LauncherImage im = loadImageFile(abs); return ui::v2::icons::LargeTex{im.id, im.w, im.h}; },
            s_engineAssets + "editor/icons_v2/");

    // 版が変わった初回起動だけ「更新内容」モーダルを最前面に出す（ランチャー/エディタの上）。
    RenderWhatsNewPopup();

    if (!m_isGameMode && m_loading)
    {
        // ---- ローディングオーバーレイ（プロジェクト作成/読込中）----
        RenderLoadingOverlay();
    }
    else if (!m_isGameMode && m_showLauncher)
    {
        // ---- プロジェクトランチャー（起動直後 / 「ランチャーに戻る」選択時）----
        // カスタムタイトルバー有効時、ツールバー(タイトルバー役)が無いこの画面でも
        // ウィンドウの移動/最小化/閉じるができるよう、最小限の操作を上端に重ねる。
        if (m_window->IsCustomTitleBar())
        {
            const ImGuiIO& lio = ImGui::GetIO();
            const ImGuiViewport* mainVp = ImGui::GetMainViewport();
            const float kBarH = ui::Px(36.0f), kBtnW = ui::Px(44.0f);   // DPI
            ImGui::SetNextWindowPos(ImVec2(mainVp->Pos.x + mainVp->Size.x - kBtnW * 2.0f, mainVp->Pos.y),
                                    ImGuiCond_Always);
            ImGui::SetNextWindowSize(ImVec2(kBtnW * 2.0f, kBarH), ImGuiCond_Always);
            ImGui::SetNextWindowViewport(mainVp->ID);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
            ImGui::Begin("##LauncherCaption", nullptr,
                ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoSavedSettings |
                ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoDocking);
            ImDrawList* dl = ImGui::GetWindowDrawList();
            auto capBtn = [&](const char* id, bool isClose) -> bool
            {
                const ImVec2 p0 = ImGui::GetCursorScreenPos();
                bool clicked = ImGui::InvisibleButton(id, ImVec2(kBtnW, kBarH));
                const bool hovered = ImGui::IsItemHovered();
                const ImVec2 p1(p0.x + kBtnW, p0.y + kBarH);
                if (hovered)
                    dl->AddRectFilled(p0, p1, isClose ? IM_COL32(232, 17, 35, 255)
                                                      : IM_COL32(255, 255, 255, 16));
                const ImU32 fg = (isClose && hovered) ? IM_COL32(255, 255, 255, 255)
                                                      : IM_COL32(198, 200, 207, 255);
                const ImVec2 c((p0.x + p1.x) * 0.5f, (p0.y + p1.y) * 0.5f);
                const float r = ui::Px(5.0f);
                if (isClose)
                {
                    dl->AddLine(ImVec2(c.x - r, c.y - r), ImVec2(c.x + r, c.y + r), fg, ui::Px(1.0f));
                    dl->AddLine(ImVec2(c.x - r, c.y + r), ImVec2(c.x + r, c.y - r), fg, ui::Px(1.0f));
                }
                else
                    dl->AddLine(ImVec2(c.x - r, c.y), ImVec2(c.x + r, c.y), fg, ui::Px(1.0f));
                ImGui::SameLine(0.0f, 0.0f);
                return clicked;
            };
            if (capBtn("##ln_min", false)) m_window->Minimize();
            if (capBtn("##ln_close", true)) m_window->RequestClose();
            ImGui::End();
            ImGui::PopStyleVar();

            // 上端帯(ボタン部を除く)をドラッグ可能として報告(マウスはビューポート相対へ変換)
            const ImVec2 mp(lio.MousePos.x - mainVp->Pos.x, lio.MousePos.y - mainVp->Pos.y);
            const bool inBand = mp.y >= 0.0f && mp.y < kBarH
                             && mp.x >= 0.0f && mp.x < mainVp->Size.x - kBtnW * 2.0f;
            m_window->SetCaptionInfo(static_cast<u32>(kBarH), inBand);
        }

        // ランチャー画面（editor/LauncherScreen.cpp）。画像は Application がロードして返す。
        //   ・同じファイルは更新日時 + サイズをキーにキャッシュ（サムネイルが更新されたら別物として読み直す）
        //   ・呼ばれるのは ImGui フレーム中（nativeCmdList が開いている間）
        LauncherHost host;
        host.hwnd      = m_window->GetHwnd();
        host.logo      = m_icons.logo;
        host.assetsDir = s_engineAssets;
        host.loadImage = loadImageFile;

        ProjectInfo selected;
        LauncherAction action = LauncherScreen::Render(selected, host);
        if (action == LauncherAction::CreateNew)
            BeginProjectLoad(selected, /*isNew=*/true);
        else if (action == LauncherAction::OpenExisting)
            BeginProjectLoad(selected, /*isNew=*/false);
        else if (action == LauncherAction::Skip)
        {
            LoadProject(selected);
            m_showLauncher = false;
        }
    }
    else if (!m_isGameMode)
    {
        // 持ち越し中の要求（読み込み中に来た Play は Run() が読み終えるまで保留する）を初期値にする。
        // false 固定だと、ボタンを押していないフレームの下の上書きで保留中の Play が Stop に化ける。
        bool pendingPlayMode = m_modeChangeRequested && m_pendingMode == EngineMode::Playing;
        CpuScopeTimer _tUi(&m_cpuMs[CpuEditorUi]); DX12_PROFILE_ZONE_N("EditorUI");
        m_editorLayer->Render(
            m_engineMode == EngineMode::Playing,
            m_scene.get(), m_camera.get(), m_window.get(),
            m_scriptEngine.get(), m_audioSystem.get(),
            m_physicsDebugRenderer.get(), m_physicsDebugDraw,
            m_useVsync, m_shadowQualityIndex, m_shadowMapSize,
            m_shadowMapDirty, m_cascadeSplitLambda, m_cascadeBlendBand,
            m_showCascadeDebug, &m_gameClock,
            m_modeChangeRequested, pendingPlayMode,
            PathResolver::AssetsDir(), kLeftPanelWidth, kToolbarHeight,
            m_resourceManager.get(), m_srvHeap.get(), nativeCmdList);

        // ★エンジン設定の VSync チェックボックスは m_useVsync を参照で直接書くだけで、
        //   settings.json へは保存されていなかった（PersistSet("video_vsync") を呼ぶのは
        //   Lua の display:setVSync だけ。ApplicationScene.cpp:397）。
        //   結果「エディタで VSync を切っても次の起動で戻る」。Inspector 側に
        //   コールバックを引き回すより、変わった時にここで 1 回書く方が短い。
        //   ベンチ中(m_benchRestore)は VSync を一時的に外しているので書かない。
        //   書くと計測の途中でユーザーの設定が一瞬 OFF で保存され、そこで落ちると戻らない。
        if (m_useVsync != m_persistedVsync && !m_benchRestore)
        {
            m_persistedVsync = m_useVsync;
            PersistSet("video_vsync", m_useVsync ? 1.0 : 0.0);
        }

        // ★影の解像度と CSM の調整値も同じ流儀で保存する。
        //   これまでどこにも永続化されておらず（settings.json にもシーン JSON にも無い）、
        //   8192 に上げて分割 λ を詰めても**次の起動で既定へ戻り、配布ゲームにも届かない**。
        //   シーンではなくプロジェクトの描画品質設定なので settings.json 側が正しい。
        if (m_shadowQualityIndex != m_persistedShadowQuality)
        {
            m_persistedShadowQuality = m_shadowQualityIndex;
            PersistSet("shadow_quality", static_cast<double>(m_shadowQualityIndex));
        }
        if (m_cascadeSplitLambda != m_persistedSplitLambda)
        {
            m_persistedSplitLambda = m_cascadeSplitLambda;
            PersistSet("shadow_csm_lambda", static_cast<double>(m_cascadeSplitLambda));
        }
        if (m_cascadeBlendBand != m_persistedBlendBand)
        {
            m_persistedBlendBand = m_cascadeBlendBand;
            PersistSet("shadow_csm_band", static_cast<double>(m_cascadeBlendBand));
        }
        if (m_shadowDepthBias != m_persistedDepthBias)
        {
            m_persistedDepthBias = m_shadowDepthBias;
            PersistSet("shadow_depth_bias", static_cast<double>(m_shadowDepthBias));
        }

        if (m_modeChangeRequested)
            m_pendingMode = pendingPlayMode ? EngineMode::Playing : EngineMode::Editor;

        // ---- ポストプロセス / Skybox / SSAO / SSR / Fog の設定窓 ----
        // 中身は ApplicationPostWindows.cpp（フェーズ 1b: pg:: 2 カラム化のため移設。窓名・値・挙動は不変）
        RenderPostProcessWindows();
        RenderSceneSettingsWindows();

        // ---- Scene Flow 設定ウィンドウ（シーンの流れ・トグル表示）----
        if (m_sceneFlow && m_editorCtx->showSceneFlow)
        {
            namespace fs = std::filesystem;
            std::vector<std::string> scenes;
            std::string scenesDir = PathResolver::AssetsDir() + "scenes";
            if (fs::exists(scenesDir))
            {
                for (auto& e : fs::directory_iterator(scenesDir))
                    if (e.is_regular_file() && e.path().extension() == ".json")
                        scenes.push_back("scenes/" + e.path().filename().string());
            }

            ImGui::Begin("Scene Flow");
            ImGui::TextWrapped("ゲーム開始シーンと、各シーンの次シーンを設定する。");

            std::string start = m_sceneFlow->Start();
            if (ui::BeginCombo("Start Scene", start.empty() ? "(none)" : start.c_str()))
            {
                for (auto& s : scenes)
                    if (ImGui::Selectable(s.c_str(), s == start))
                        m_sceneFlow->SetStart(s);
                ImGui::EndCombo();
            }

            ImGui::SeparatorText("Next scene");
            for (auto& s : scenes)
            {
                std::string nx = m_sceneFlow->Next(s);
                ImGui::PushID(s.c_str());
                if (ui::BeginCombo(s.c_str(), nx.empty() ? "(none)" : nx.c_str()))
                {
                    if (ImGui::Selectable("(none)", nx.empty()))
                        m_sceneFlow->SetNext(s, "");
                    for (auto& t : scenes)
                        if (ImGui::Selectable(t.c_str(), t == nx))
                            m_sceneFlow->SetNext(s, t);
                    ImGui::EndCombo();
                }
                ImGui::PopID();
            }

            if (ImGui::Button("Save sceneflow.json"))
                m_sceneFlow->Save(PathResolver::AssetsDir() + "sceneflow.json");

            // ---- 既定トランジション（現在の選択の確認 + 専用窓への入口）----
            // ★以前はここに全プリセットのタイルを並べ、押すと**編集中のシーンの上で**
            //   実物が再生された。作りかけのシーンと暗幕が混ざって形が読めず、
            //   中間点で本当にシーンが切り替わるわけでもないので確認にならなかった。
            //   選択とプレビューは「トランジション」窓（専用の架空ゲーム画面で再生する）へ移し、
            //   ここには「いま何が選ばれているか」と入口だけを残す。
            ImGui::SeparatorText("トランジション（既定の演出）");
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextDisabled("Trigger の「FadeToScene」と Lua の sceneTransition(rel) が"
                                "これを使います。Lua で演出を指定したいときは "
                                "transitionToScene(rel, \"iris\") のように ID を渡してください。");
            ImGui::PopTextWrapPos();

            {
                const int cur = FindTransitionPresetIndexByType(
                    static_cast<TransitionType>(m_defaultTransitionType));

                // 選択中プリセットのサムネイル（アトラスの切り出し＝実物と同じシェーダーの絵）
                const ImVec2 p0 = ImGui::GetCursorScreenPos();
                const ImVec2 thumb = ui::Px(160.0f, 90.0f);
                ImGui::InvisibleButton("##transCurrent", thumb);
                const bool thumbClicked = ImGui::IsItemClicked();
                ImDrawList* dl = ImGui::GetWindowDrawList();
                if (m_transitionPreviewPanel)
                    m_transitionPreviewPanel->DrawPresetThumb(
                        dl, p0, ImVec2(p0.x + thumb.x, p0.y + thumb.y), cur);
                dl->AddRect(p0, ImVec2(p0.x + thumb.x, p0.y + thumb.y),
                            IM_COL32(64, 65, 74, 200), ui::Px(4.0f));

                ImGui::SameLine();
                ImGui::BeginGroup();
                ImGui::TextColored(ImVec4(0.47f, 0.75f, 1.0f, 1.0f), "%s（%.2f 秒）",
                                   cur >= 0 ? kTransitionPresets[cur].label : "(不明)",
                                   static_cast<double>(m_defaultTransitionDur));
                if (cur >= 0)
                    ImGui::TextDisabled("ID: \"%s\"", kTransitionPresets[cur].id);

                ImGui::SetNextItemWidth(ui::Px(200.0f));
                ui::SliderFloat("長さ（秒）", &m_defaultTransitionDur, 0.2f, 3.0f, "%.2f");
                // スライダーは掴んでいる間ずっと値が変わる。PersistSet は毎回ディスクへ
                // 書くので、離した時だけ保存する。
                if (ImGui::IsItemDeactivatedAfterEdit())
                    PersistSet("scene_transition_dur", static_cast<double>(m_defaultTransitionDur));

                const bool openClicked = ImGui::Button("演出を選ぶ / プレビュー…");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("専用の「トランジション」窓を開きます。\n"
                                      "編集中のシーンではなく架空のゲーム画面 2 枚で再生するので、\n"
                                      "幕の形と、隠れている間にシーンが入れ替わる様子まで分かります。");
                if (openClicked || thumbClicked)
                {
                    m_editorCtx->showTransitionPreview = true;
                    if (m_transitionPreviewPanel)
                        m_transitionPreviewPanel->Focus(m_defaultTransitionType,
                                                        m_defaultTransitionDur);
                    ImGui::SetWindowFocus("トランジション");
                }
                ImGui::EndGroup();
            }

            ImGui::End();
        }

        // ---- ビルド設定ウィンドウ（構成/開始シーン/出力先 → ビルド実行・トグル表示）----
        RenderBuildSettingsWindow();

        // Deferred: game build
        // ビルド設定パネルの「ビルド」で pendingBuildGame が立つ。配置先などは buildConfig から読む。
        // ビルド本体は裏ジョブ（ApplicationBuild.cpp。エディタは操作できるまま、進捗はビルド設定窓とステータスバー）。
        // 完了の通知（成功トースト / 失敗モーダル / 成果物フォルダを開く）は PollBuildGame が出す。
        if (m_editorCtx->pendingBuildGame)
        {
            m_editorCtx->pendingBuildGame = false;
            std::string buildErr;
            if (!StartBuildGame(/*fromUi=*/true, buildErr))
            {
                m_editorCtx->buildErrorFlash = 6.0f;
                m_editorCtx->errorMessage = buildErr.empty() ? std::string("ビルドを開始できません") : buildErr;
                m_editorCtx->buildErrorMsg.clear();
                m_editorCtx->errorFlash = 1.0f;
            }
        }
        PollBuildGame();

        // Deferred: entity deletion
        if (!m_editorCtx->pendingDeletions.empty())
        {
            // ★祖先も削除対象に入っている子を先に除外する（TopmostRoots）。
            //   残しておくと「子だけの削除コマンド」と「親の削除コマンド」が別々に積まれ、
            //   Undo は逆順なので**親が先に新しいハンドルで復元される**。その後に子の
            //   コマンドが走ると `reg.valid(externalParent)` が false（entt は destroy で
            //   version を進める）になり、子は**シーンのルートとして復元**される
            //   ＝親から外れてワールド位置ごと飛ぶ。
            //   しかも Ctrl+クリックの順番（子を先に選んだか親を先に選んだか）で
            //   出たり出なかったりするので、再現条件が分からない不具合になっていた。
            //   親のサブツリー削除で子も一緒に消えるので、除外しても消し漏れは起きない。
            auto deletions = SceneSerializer::TopmostRoots(
                *m_scene, std::move(m_editorCtx->pendingDeletions));
            m_editorCtx->pendingDeletions.clear();
            // ★ルートごとに PushCommand していたので、5 個選んで Del すると
            //   Undo エントリが 5 個できて Ctrl+Z 1 回では 1 個しか戻らなかった
            //   （残りは消えたまま。ユーザーから見れば「Undo が壊れている」）。
            //   1 回の操作は 1 エントリに束ねる（マルチ選択ギズモは既にそうしている）。
            auto deleteBatch = std::make_unique<CompositeCommand>("Delete");
            for (auto root : deletions)
            {
                auto& reg = m_scene->GetRegistry();
                if (!reg.valid(root)) continue;  // 先行削除のサブツリーに含まれていた場合

                // サブツリー収集（親→子の順。BFS）。壊れたデータで親子が相互参照して
                // いても止まるよう、訪問済み集合で重複追加を弾く（無いと無限膨張する）
                std::vector<entt::entity> subtree{root};
                std::unordered_set<entt::entity> visited{root};
                for (size_t i = 0; i < subtree.size(); ++i)
                {
                    for (auto [c, t] : reg.view<const Transform>().each())
                    {
                        if (t.parent == subtree[i] && visited.insert(c).second)
                            subtree.push_back(c);
                    }
                }

                // Undo 用スナップショット（全コンポーネント + ローカル親インデックス）
                std::vector<DeletedEntityRecord> records;
                records.reserve(subtree.size());
                entt::entity externalParent = reg.all_of<Transform>(root)
                    ? reg.get<Transform>(root).parent : entt::null;
                for (auto e : subtree)
                {
                    DeletedEntityRecord rec;
                    rec.snapshot = SceneSerializer::SnapshotEntity(
                        *m_scene, e, PathResolver::AssetsDir());
                    if (reg.all_of<Transform>(e))
                    {
                        auto parent = reg.get<Transform>(e).parent;
                        auto it = std::find(subtree.begin(), subtree.end(), parent);
                        if (it != subtree.end())
                            rec.parentLocalIndex = static_cast<int>(it - subtree.begin());
                    }
                    records.push_back(std::move(rec));
                }

                deleteBatch->Add(
                    std::make_unique<DeleteEntityCommand>(
                        m_scene.get(), PathResolver::AssetsDir(),
                        std::move(records), subtree, externalParent));

                // 子から順に削除
                for (auto it = subtree.rbegin(); it != subtree.rend(); ++it)
                {
                    if (reg.valid(*it))
                        m_scene->Remove(Entity(*it, &reg));
                }
            }
            if (!deleteBatch->Empty())
                m_editorCtx->undoSystem.PushCommand(std::move(deleteBatch));

            // 削除で無効になった選択をクリーンアップ
            {
                auto& reg = m_scene->GetRegistry();
                auto& sel = m_editorCtx->selectedEntities;
                sel.erase(std::remove_if(sel.begin(), sel.end(),
                          [&](entt::entity e) { return !reg.valid(e); }),
                          sel.end());
                if (m_editorCtx->selectedEntity != entt::null
                    && !reg.valid(m_editorCtx->selectedEntity))
                {
                    m_editorCtx->selectedEntity =
                        sel.empty() ? entt::null : sel.back();
                }
            }
        }

        // ---- プロジェクト / バージョン管理(Git) ウィンドウ（トグル表示）----
        if (m_editorCtx->showProject)        RenderProjectWindow();
        if (m_editorCtx->showVersionControl) RenderVersionControlWindow();
        RenderGitUiWindows();   // Git 差分 / 履歴 / シーンの競合（各窓は自分のフラグで描くか決める）
        RenderGitTeamWindow();  // 窓が閉じていても呼ぶ（自動の保存点・結果の通知のため。描画は開いているときだけ）
        RenderGitHubWindow();   // 窓が閉じていても呼ぶ（書き込みの結果の通知・プロジェクト切り替えの後始末のため。描画は開いているときだけ）
        RenderSceneDiskChangeModal();   // 1-E: Git の操作や外部ツールでシーンが書き換わったときの確認（窓が閉じていても出す）
        if (m_editorCtx->showMcpBridge && Sub<McpIoState>().bridge)
            McpBridgePanel::Render(*Sub<McpIoState>().bridge, *m_editorCtx);
        if (m_networkPanel && m_networkSystem)
        {
            if (m_editorCtx->showNetworkStatus)
                m_networkPanel->RenderStatus(*m_networkSystem, m_scene->GetRegistry(), *m_editorCtx);
            if (m_editorCtx->showNetworkSettings)
                m_networkPanel->RenderSettings(*m_networkSystem, *m_editorCtx, PathResolver::AssetsDir());
        }
        if (m_vfxEditorPanel)
            m_vfxEditorPanel->RenderWindow(m_scene->GetRegistry(), *m_editorCtx, PathResolver::AssetsDir(),
                                           m_scene.get());
        // トランジション窓。プリセットを選び直した / 長さを変えたら settings.json へ書く
        // （＝ BuildGame が同梱する ＝ 配布ゲームでもそのまま出る）。
        if (m_transitionPreviewPanel
            && m_transitionPreviewPanel->RenderWindow(*m_editorCtx, m_defaultTransitionType,
                                                      m_defaultTransitionDur))
        {
            PersistSet("scene_transition_type", static_cast<double>(m_defaultTransitionType));
            PersistSet("scene_transition_dur",  static_cast<double>(m_defaultTransitionDur));
        }
        if (m_uiEditorPanel)
            m_uiEditorPanel->RenderWindow(m_scene->GetRegistry(), *m_editorCtx, PathResolver::AssetsDir(),
                                          m_resourceManager.get(), m_srvHeap.get(), nativeCmdList);
        if (m_animEditorPanel)
            m_animEditorPanel->RenderWindow(m_scene->GetRegistry(), *m_editorCtx,
                                            PathResolver::AssetsDir(), m_uiAnimRuntime.get());
        if (m_spriteSheetEditorPanel)
            m_spriteSheetEditorPanel->RenderWindow(m_scene->GetRegistry(), *m_editorCtx,
                                                   PathResolver::AssetsDir(), m_resourceManager.get(),
                                                   m_srvHeap.get(), nativeCmdList,
                                                   m_uiAnimRuntime.get());
        if (m_materialEditorPanel)
            m_materialEditorPanel->RenderWindow(*m_editorCtx, PathResolver::AssetsDir());
        if (m_materialLibraryPanel)
            m_materialLibraryPanel->RenderWindow(*m_editorCtx, PathResolver::AssetsDir());
        // 地形ツール（ハイトフィールドのスカルプト）。窓が閉じていても呼ぶ＝Undo で戻した
        // 高さがメッシュへ反映される（中で _meshDirty を見て作り直している）。
        TerrainPanel::Render(*m_scene, *m_editorCtx, PathResolver::AssetsDir(), nativeCmdList);
        FoliagePanel::Render(*m_scene, *m_editorCtx, PathResolver::AssetsDir());   // 植生ツール窓 + ブラシ（窓が閉じていれば何もしない）
        // スカルプト窓（任意メッシュの頂点スカルプト）。地形ツールと同じ理由で
        // 窓が閉じていても呼ぶ＝Undo で戻した頂点がメッシュへ反映される。
        SculptPanel::Render(*m_scene, *m_editorCtx, PathResolver::AssetsDir(), nativeCmdList);
        // ナビメッシュ窓（追いかける AI 用の経路探索メッシュ）。中で showNavMesh を見て早期 return する。
        NavMeshPanel::Render(*m_scene, *m_editorCtx);
        // リファレンスレンダー窓（DXR パストレーサー。入力と進捗は m_editorCtx->ptUi 越し）。中で showPathTracer を見て早期 return する。
        PathTracerPanel::Render(*m_editorCtx);
        // ハードウェア窓（Arduino / ESP32 の接続状態と一発書き込み。入力と状態は m_editorCtx->hwUi 越し）。中で showHardware を見て早期 return する。
        HardwarePanel::Render(*m_editorCtx);
        // ノードグラフ サンドボックス窓（開発用。マテリアルグラフ G0 の汎用ノードグラフ UI）。中で showNodeGraphSandbox を見て早期 return する。
        NodeGraphSandboxPanel::Render(*m_editorCtx);
        // マテリアルグラフ窓の GPU 側（G2c）: プレビューの RT とノード内サムネイルのアトラスを描く（窓が閉じていれば何もしない。UI の直後 = 同フレームの ImGui 描画より前）。
        MaterialGraphPanel::RenderGpu(nativeCmdList, m_swapChain->GetCurrentBackBufferIndex());
        // ★RenderGpu はプレビュー RT / サムネイルのアトラスへ OMSetRenderTargets するので、そのままだと直後の ImGui 描画が
        //   バックバッファではなくそれらの RT へ出てしまい、画面に UI が一切出なくなる（マテリアルグラフ窓を開くと全 UI が消える不具合）。
        //   ImGui（EndFrame）の前にバックバッファへ戻す。
        nativeCmdList->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
        m_commandList->SetViewportAndScissor(0, 0, m_window->GetWidth(), m_window->GetHeight());
    }

    // ---- ゲーム内 UI: テキスト/ボタン（ImGui オーバーレイ・ゲーム/Play 中のみ）----
    if (m_isGameMode || m_engineMode == EngineMode::Playing)
    {
        // multi-viewport有効時、ImGui座標はスクリーン座標になるためメインビューポート原点基準で置く
        const ImGuiViewport* mainVp = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(mainVp->Pos);
        ImGui::SetNextWindowSize(mainVp->Size);
        ImGui::SetNextWindowViewport(mainVp->ID);
        ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize
            | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar
            | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground
            | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNav;
        // ボーダー無効化必須: ImGui はウィンドウ外周に 1px の枠を描くため、フルスクリーンの
        // ##GameUI では画面の最外周 1px に線が出る（ゲーム画面を縁取る「余白」に見える）
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::Begin("##GameUI", nullptr, flags);
        ImGui::PopStyleVar();

        auto* dl = ImGui::GetWindowDrawList();
        // ゲーム UI はビューポート原点へオフセットし、矩形でクリップ＝パネル下に潜らない
        // (vpLeft/vpTop はクライアント基準なので ImGui 座標へはメインビューポート原点を足す)
        const float ox = mainVp->Pos.x + static_cast<float>(vpLeft);
        const float oy = mainVp->Pos.y + static_cast<float>(vpTop);
        dl->PushClipRect(ImVec2(ox, oy),
                         ImVec2(ox + static_cast<float>(vpW), oy + static_cast<float>(vpH)), true);

        // retained-mode UI（UICanvas ツリー）を即時 UI コマンドより先に描く＝即時 ui:* が手前。
        // クリック確定はここでは配信せず、次フレーム Update 冒頭（Lua OnUpdate より前）で
        // EventBus へ Emit される（UISystem::DispatchPendingClicks）。
        if (m_uiSystem && m_scene)
        {
            // フォーカスナビ入力（キーボード矢印/Enter/Space + パッド0 の D-pad/左スティック/A）。
            // 押しっぱなし状態を渡すだけ（エッジ/リピートは UISystem 側）。
            UiNavInput nav;
            if (m_inputSystem)
            {
                auto& in = *m_inputSystem;
                constexpr float kStick = 0.5f;   // スティックの方向判定しきい値
                nav.left    = in.IsKeyDown(VK_LEFT)  || in.IsPadButtonDown(0, XINPUT_GAMEPAD_DPAD_LEFT)
                           || in.GetPadLeftStickX(0) < -kStick;
                nav.right   = in.IsKeyDown(VK_RIGHT) || in.IsPadButtonDown(0, XINPUT_GAMEPAD_DPAD_RIGHT)
                           || in.GetPadLeftStickX(0) >  kStick;
                nav.up      = in.IsKeyDown(VK_UP)    || in.IsPadButtonDown(0, XINPUT_GAMEPAD_DPAD_UP)
                           || in.GetPadLeftStickY(0) >  kStick;
                nav.down    = in.IsKeyDown(VK_DOWN)  || in.IsPadButtonDown(0, XINPUT_GAMEPAD_DPAD_DOWN)
                           || in.GetPadLeftStickY(0) < -kStick;
                nav.confirm = in.IsKeyDown(VK_RETURN) || in.IsKeyDown(VK_SPACE)
                           || in.IsPadButtonDown(0, XINPUT_GAMEPAD_A);
            }
            m_uiSystem->RenderAndUpdateInput(m_scene->GetRegistry(), dl, ox, oy,
                                             static_cast<float>(vpW), static_cast<float>(vpH),
                                             m_resourceManager.get(), m_srvHeap.get(),
                                             nativeCmdList, nav);
            // UIButton の hover/click 効果音（UISystem は AudioSystem 非依存なのでここで配信）
            if (m_audioSystem)
                for (const std::string& sfx : m_uiSystem->TakePendingSfx())
                    m_audioSystem->PlaySFX(sfx);
        }

        std::unordered_set<std::string> nowPressed;
        for (const auto& c : m_uiCommands)
        {
            if (c.type == UICommand::Type::Rect)
            {
                ImU32 col = ImGui::ColorConvertFloat4ToU32(ImVec4(c.r, c.g, c.b, c.a));
                dl->AddRectFilled(ImVec2(ox + c.x, oy + c.y),
                                  ImVec2(ox + c.x + c.w, oy + c.y + c.h), col, c.size);
            }
            else if (c.type == UICommand::Type::Text)
            {
                ImU32 col = ImGui::ColorConvertFloat4ToU32(ImVec4(c.r, c.g, c.b, c.a));
                dl->AddText(GameUiDefaultFont() ? GameUiDefaultFont() : ImGui::GetFont(), c.size,
                            ImVec2(ox + c.x, oy + c.y), col, c.text.c_str());
            }
            else if (c.type == UICommand::Type::Button)
            {
                // SetCursorPos はウィンドウローカル座標(窓原点=メインビューポート原点)なので
                // スクリーン座標の ox/oy ではなくクライアント基準の vpLeft/vpTop を使う
                ImGui::SetCursorPos(ImVec2(static_cast<float>(vpLeft) + c.x,
                                           static_cast<float>(vpTop)  + c.y));
                if (ImGui::Button(c.text.c_str(), ImVec2(c.w, c.h)))
                    nowPressed.insert(c.text);
            }
        }
        dl->PopClipRect();
        ImGui::End();
        m_pressedButtons = std::move(nowPressed);
    }
    else
    {
        m_pressedButtons.clear();
    }
    m_uiCommands.clear();

    // 段階ロード中のローディング UI。パネルより手前に出すため ImGui の最後に描く。
    RenderSceneLoadingOverlay();

    // エンジン診断パネル(ツール > エンジン診断)。ImGui の最後に描く
    if (m_uiTests) m_uiTests->DrawDiagnosticsPanel(&m_editorCtx->showEngineDiagnostics,
                                                   &m_editorCtx->floatingToolWindowHoveredThisFrame);

    { CpuScopeTimer _tImGui(&m_cpuMs[CpuImGui]); DX12_PROFILE_ZONE_N("Rec/ImGui");
      m_imguiManager->EndFrame(nativeCmdList); }

    // ---- シーントランジション オーバーレイ（ImGui の上に被せる）----
    // フェードは 3D ビューにだけ適用する:
    //   エディタ/Play 中 … 中央ビューポート矩形だけにスシザーを絞り、周りの
    //                      エディタUI（パネル/ツールバー）には掛からないようにする。
    //   ゲーム単体       … ウィンドウ全体。
    // 段階ロード中の扱いはモードで分かれる:
    //   エディタ … 描かない。このオーバーレイは ImGui より後＝ローディング UI を塗り潰して
    //              しまう。目隠しはローディング UI 自身の不透明な背景で足りている。
    //   ゲーム   … 描く。ゲーム側の目隠しは黒一枚だけ（進捗 UI を出さない）なので、
    //              トランジションの絵をそのまま出したままロードを終えられる。
    //              ★Seek のように中間点が真っ黒でない型（紺地＋シークバー）があるため、
    //                ここで止めると「遷移の絵 → 黒 → 遷移の絵」と一瞬戻って見える。
    //              ロード中は SetHold で中間点に固定されている＝画面は覆われたまま。
    if (m_sceneTransition && m_sceneTransition->IsActive() && (!SceneBuilding() || m_isGameMode))
    {
        u32 tLeft = 0, tTop = 0;
        u32 tW = m_window->GetWidth(), tH = m_window->GetHeight();
        if (!m_isGameMode && m_editorLayer)
        {
            auto vpos  = m_editorLayer->GetViewportPos();
            auto vsize = m_editorLayer->GetViewportSize();
            tLeft = static_cast<u32>(vpos.x);
            tTop  = static_cast<u32>(vpos.y);
            tW    = static_cast<u32>(vsize.x);
            tH    = static_cast<u32>(vsize.y);
            if (tW < 1) tW = 1;
            if (tH < 1) tH = 1;
        }

        nativeCmdList->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
        m_commandList->SetViewportAndScissor(tLeft, tTop, tW, tH);
        float aspect = (tH > 0) ? static_cast<f32>(tW) / static_cast<f32>(tH) : 1.0f;
        m_sceneTransition->Render(nativeCmdList, aspect);
    }
}

} // namespace dx12e
