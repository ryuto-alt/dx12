// ===========================================================================
// Application: フレーム境界のコマンド実行（ProcessFrameBoundaryCommands）
// ---------------------------------------------------------------------------
// ApplicationRender.cpp から関数単位で逐語に移した実装 TU（docs/REFACTOR_MAP.md の R5）。
// 共有の include / 入れ子型 / 補助関数は ApplicationRenderInternal.h。
// ===========================================================================
#include "core/ApplicationRenderInternal.h"
#include "scene/DefaultPrimitiveLook.h"

namespace
{
// 新規シーン（new_scene / Ctrl+N）の太陽の既定: 方位 220°・高度 38°（影が斜めに落ちる）、色温度 5500K。
// tests/new_scene_defaults_test.cpp が同じ式を検証する（値を変えるときは両方）。
struct NewSceneSun
{
    DirectX::XMFLOAT3 direction{};   // 光が進む向き（正規化済み）
    DirectX::XMFLOAT3 rotation{};    // Transform の回転（度）。direction と同じ向き
    DirectX::XMFLOAT3 color{};
};

NewSceneSun MakeNewSceneSun()
{
    namespace lm = dx12e::lightmath;
    NewSceneSun d;
    const lm::SunAngles a{220.0f, 38.0f};
    d.direction = lm::SunAnglesToDirection(a);
    d.color     = lm::KelvinToRGB(5500.0f);
    d.rotation  = {a.elevationDeg, lm::WrapDeg180(a.azimuthDeg + 180.0f), 0.0f};
    return d;
}
}  // namespace

namespace dx12e
{
using namespace appdetail;

// ---------------------------------------------------------------------------
// フレーム境界で消化する遅延コマンド（新規シーン / シーンロード / ネットスポーン / 生成 /
// 地形・スカルプト / グループ化 / プレハブ / 複製 / MCP の削除・複製 / ペースト /
// スクリプトアタッチ / モデル差し替え / マテリアル D&D / MCP の Undo）とサムネイル類。
// モデル・テクスチャのアップロードに記録中の cmdList が要るので Render の中で回す。
// ★呼び出しは Render のトップレベルから無条件に（Render() のコメント参照）。
// ---------------------------------------------------------------------------
void Application::ProcessFrameBoundaryCommands(ID3D12GraphicsCommandList* nativeCmdList)
{
    using namespace DirectX;

    // Deferred: new scene（描画前に処理しないと GPU リソース解放でクラッシュする）
    // 未保存なら先に確認する（保存 / 破棄 / 取り消し）。取り消されたら要求ごと捨てる。
    // モーダル表示中は pending を残して次フレームへ持ち越す。
    bool newSceneAllowed = false;
    // Sub<McpIoState>().loadReply は open_scene と共用。この新規シーンが MCP の new_scene のときだけ応答を扱う
    // （MCP は必ず SkipConfirm を立てるので、確認モーダルのキャンセル経路に MCP の応答は来ない。人の Ctrl+N では触らない）。
    const bool mcpNewScene = m_editorCtx->pendingNewScene && m_editorCtx->pendingNewSceneSkipConfirm;
    if (m_editorCtx->pendingNewScene && m_engineMode == EngineMode::Editor)
    {
        bool cancelled = false;
        newSceneAllowed = m_editorCtx->pendingNewSceneSkipConfirm || ConfirmDiscardScene(cancelled);
        if (cancelled)
        {
            m_editorCtx->pendingNewScene = false;
            SetNextNewSceneProfile("epic");   // 要求ごと捨てたら予約も戻す（後の Ctrl+N に classic が残らない）
        }
    }
    if (newSceneAllowed)
    {
        m_editorCtx->pendingNewScene        = false;
        m_editorCtx->pendingNewSceneSkipConfirm = false;
        // プロジェクト新規作成の初期シーンなら保存先が指定されている
        std::string starterPath = std::move(m_editorCtx->pendingNewScenePath);
        m_editorCtx->pendingNewScenePath.clear();
        m_editorCtx->ClearSelection();
        McpUndoAutoClose("scene_changed");   // 履歴ごと消えるので、開いているトランザクションは確定扱いで閉じる
        m_editorCtx->undoSystem.Clear();
        // 新規シーンは「作った直後」を基準にする（保存先が指定されていればこの後 Save される）
        MarkSceneClean();
        m_editorCtx->currentScenePath = starterPath;  // 空なら未保存の新規シーン
        m_scene->Clear();
        // Scene::Clear は大気設定を戻さないので、前のシーンの物理大気が太陽の向きを上書きしないよう既定へ戻す
        m_scene->GetAtmosphereSettings() = AtmosphereSettings{};
        m_scene->Initialize(m_resourceManager.get(), m_graphicsDevice.get(),
                            m_srvHeap.get(), nativeCmdList);
        // ---- 再生に必要な最低限のデフォルト配置 ----
        m_scene->SpawnPlane("Grid", {0, 0, 0}, kEditorGridSize, true);   // エディタ用グリッド
        const bool epicLook = NextNewSceneIsEpic();   // classic は従来の床と箱のまま
        Entity ground = m_scene->SpawnPlane("Ground", {0, 0, 0}, epicLook ? kNewSceneGroundSize : 20.0f, false); // 実体のある床
        Entity cube = m_scene->SpawnBox("Cube", {0, 0.5f, 0}, {0, 0, 0}, {1, 1, 1}); // サンプルオブジェクト
        if (epicLook)
        {
            ApplyPrimitiveLook(ground.GetComponent<MeshRenderer>(), kNewSceneGroundLook);
            ApplyPrimitiveLook(cube.GetComponent<MeshRenderer>());
        }
        {
            auto& reg = m_scene->GetRegistry();
            // 平行光源
            auto lightE = reg.create();
            reg.emplace<NameTag>(lightE, NameTag{"DirectionalLight"});
            // 太陽の向き: 方位 220° / 高度 38°（影が斜めに落ちる）、色温度 5500K。
            // Transform の回転と direction を同じ向きで作り、prevRot を初期化して初回フレームの動きを 0 にする。
            const NewSceneSun sun = MakeNewSceneSun();
            reg.emplace<Transform>(lightE, Transform{{0, 10, 0}, sun.rotation, {1,1,1}});
            DirectionalLight sunLight;
            sunLight.direction    = sun.direction;
            sunLight.color        = sun.color;
            sunLight._prevRot     = sun.rotation;
            sunLight._prevRotInit = true;
            reg.emplace<DirectionalLight>(lightE, sunLight);

            // メインカメラ（CameraComponent が無いと Play で映らないため必須）
            auto camE = reg.create();
            reg.emplace<NameTag>(camE, NameTag{"MainCamera"});
            reg.emplace<Transform>(camE, Transform{{0.0f, 6.0f, -12.0f}, {22.0f, 0.0f, 0.0f}, {1,1,1}});
            CameraComponent cam;
            cam.isActive = true;
            reg.emplace<CameraComponent>(camE, cam);
        }
        // 新規シーンの既定は GI モード「新」（S5）: DDGI 自動配置 + 環境光 0 + SSGI + RT 影。
        // 使えない環境（DXR 非対応 / DDGI 初期化失敗）は従来のまま作る（理由は起動時のログにも出している）。
        bool giNewApplied = false;
        {
            gi::Options go;
            go.dxrSupported = m_dxrEnabled && m_ddgi && m_ddgi->SupportsGiNew();
            if (!m_dxrEnabled)
                go.whyNot = "この GPU はレイトレーシング（DXR 1.1）に対応していないため、従来の GI で作りました";
            else
                go.whyNot = "DDGI（新モード）を初期化できなかったため、従来の GI で作りました";
            go.refitGrid = true;
            const gi::Result gr = gi::ApplyNew(*m_scene, go);
            giNewApplied = gr.applied;
            if (gr.applied)
                Logger::Info("新規シーン: GI モード「新」（DDGI {}x{}x{} 間隔 {:.2f}m）",
                             gr.ddgi.probeCountX, gr.ddgi.probeCountY, gr.ddgi.probeCountZ, gr.ddgi.spacing);
            else
                Logger::Info("新規シーン: GI モードは旧のまま（{}）", gr.reason);
        }
        // W1-C8 RM-C2: 新規シーンのルック（既定 Epic。MCP new_scene {profile:"classic"} なら従来のまま）。
        //   Epic = 品質プリセット Epic の構成 + 物理大気 + UE Filmic + 自動露出。DDGI が有効なら SSGI は OFF（BUG-04）。
        //   保存の前に当てる（starterPath があればこの後 Save する）。既存シーンを開くときは当てない。
        const std::string newSceneProfile = ApplyNewSceneProfile(*this, giNewApplied);
        Logger::Info("新規シーンのプロファイル: {}", newSceneProfile);
        if (!starterPath.empty())
            m_currentSceneRel = ToAssetRel(starterPath);
        // 作成と同時にシーンファイルを保存
        bool starterSaved = !starterPath.empty() ? true : false;   // 保存先が無ければ何も書いていない（false）
        if (!m_editorCtx->currentScenePath.empty())
        {
            if (SceneSerializer::Save(*m_scene, m_editorCtx->currentScenePath, PathResolver::AssetsDir()))
            {
                MarkSceneClean();
                ProjectManager::SaveLastOpenedScene(m_editorCtx->currentScenePath);
                m_editorCtx->Notify(ui::ToastKind::Success, "シーンを作成しました: " +
                    std::filesystem::path(m_editorCtx->currentScenePath).filename().string());
            }
            else
            {
                // 新規シーンのファイルを作れなかった。成功の通知を出すと
                // 「作られている」と誤解したまま作業が進む。
                Logger::Error("新規シーンを保存できませんでした: {}", m_editorCtx->currentScenePath);
                starterSaved = false;
                m_editorCtx->Notify(ui::ToastKind::Error, "シーンのファイルを作れませんでした（詳細は dx12_engine.log）");
            }
        }
        m_editorLayer->RefreshAssetBrowser();
        // 新シーンの SkyboxSettings で IBL/skybox を次フレーム冒頭に再ベイク。
        // ★パスは消さない（同じ環境なら焼き直さない。別の環境は ResolveSkybox が焼き済みのセット / 焼き直しを選ぶ）。
        RequestSkyboxSync();
        ++m_sceneGeneration;   // 古い entity id を無効化(MCP の STALE_SCENE 検出用)
        Sub<McpJobState>().idempotency.clear();   // 別シーンの entity を idempotentReplay で誤返却しないようクリア
        m_editorCtx->sceneLoadFailedPath.clear();   // 新しく作った＝開けなかったシーンの保存停止は解除
        Logger::Info("New scene created");
        // MCP new_scene の遅延応答（切り替え完了後の実際の結果）。人が始めた新規シーンでは、共用の Sub<McpIoState>().loadReply
        // （open_scene のもの）に触らない。
        if (mcpNewScene && Sub<McpIoState>().loadReply.client != 0)
        {
            int entityCount = 0;
            for (auto e : m_scene->GetRegistry().view<NameTag>()) { (void)e; ++entityCount; }
            const auto paths = mcpscene::Resolve(m_editorCtx->currentScenePath, PathResolver::AssetsDir(), PathResolver::BaseDir());
            nlohmann::json result{{"sceneName", paths.path ? std::filesystem::path(*paths.path).stem().string()
                                                           : (paths.projectPath ? std::filesystem::path(*paths.projectPath).stem().string()
                                                                                : std::string("Untitled"))},
                                  {"entityCount", entityCount},
                                  {"sceneGeneration", m_sceneGeneration},
                                  {"profile", newSceneProfile},
                                  {"saved", starterSaved}};   // savePath を渡してファイルを作れたときだけ true
            mcpscene::AddTo(result, paths);
            CompleteMcp(Sub<McpIoState>().bridge.get(), Sub<McpIoState>().loadReply, std::move(result));
            Sub<McpIoState>().loadReply = {};
        }
    }

    // Deferred: scene load（描画前に処理）
    // 参照アセットが多いシーンはここで一気に読まず、段階ロードのジョブへ積む。
    // （同期のまま読むとメッセージポンプが止まり「エンジンが固まった」ように見える）
    // オートセーブ復旧の選択を消化する（モーダルは ToolbarPanel が描く）。
    if (m_editorCtx->autosaveChoice != EditorContext::AutosaveChoice::None)
    {
        const auto choice = m_editorCtx->autosaveChoice;
        m_editorCtx->autosaveChoice       = EditorContext::AutosaveChoice::None;
        m_editorCtx->showAutosaveRecovery = false;

        // 復旧を聞いた退避（本体か世代フォルダ）。聞いた場所が分からなければ本体。
        const std::string topDir = AutosaveDir();
        const std::string dir    = m_autosaveRecoverDir.empty() ? topDir : m_autosaveRecoverDir;
        m_autosaveRecoverDir.clear();
        if (choice == EditorContext::AutosaveChoice::Restore)
        {
            // 本体ではなくオートセーブを読み込む。読み終わったら FinishSceneLoad が
            // currentScenePath を本来のシーンへ戻す（m_autosaveRestoreTarget）。
            m_autosaveRestoreTarget             = m_editorCtx->currentScenePath;
            m_editorCtx->pendingLoadPath        = autosave::ScenePath(dir);
            m_editorCtx->pendingLoadSkipConfirm = true;   // 本人が選んだ操作。二重に聞かない
        }
        else
        {
            // 破棄。消しておかないと次回起動でも同じことを聞き続ける。
            autosave::DiscardSlotDir(dir, topDir);   // 世代フォルダならフォルダごと（topDir の外は触らない）
            Logger::Info("自動保存を破棄しました: {}", dir);
        }
    }

    // 「以前の版に戻す」窓で選ばれた世代の復元（窓は ToolbarPanel が描く）。
    if (!m_editorCtx->sceneBackupRestoreId.empty())
    {
        const std::string id = std::move(m_editorCtx->sceneBackupRestoreId);
        m_editorCtx->sceneBackupRestoreId.clear();
        std::string err;
        if (!RestoreSceneBackup(id, m_editorCtx->sceneBackupTarget, err))
        {
            Logger::Error("以前の版へ戻せませんでした: {}", err);
            m_editorCtx->Notify(ui::ToastKind::Error, "以前の版へ戻せませんでした: " + err);
        }
        else m_editorCtx->showSceneBackups = false;
    }

    // 未保存なら先に確認する（別シーンを開くと今の変更は完全に消える）。
    bool loadAllowed = false;
    if (!m_editorCtx->pendingLoadPath.empty() && m_engineMode == EngineMode::Editor
        && !Sub<LoadingState>().sceneLoadJob)
    {
        bool cancelled = false;
        loadAllowed = m_editorCtx->pendingLoadSkipConfirm || ConfirmDiscardScene(cancelled);
        if (cancelled)
        {
            m_editorCtx->pendingLoadPath.clear();
            m_editorCtx->pendingLoadSkipConfirm = false;
            // 保険: 誰かが MCP の遅延応答を積んだままここへ来たら、必ず失敗を返して解放する。
            // 応答を宙に浮かせると Sub<McpIoState>().loadReply が残り、以後 open_scene が
            // 「already in progress」で永久に失敗する（設計を間違えて一度踏んだ）。
            if (Sub<McpIoState>().loadReply.client != 0)
            {
                FailMcp(Sub<McpIoState>().bridge.get(), Sub<McpIoState>().loadReply, McpErr::ModeConflict,
                        "scene load cancelled by the unsaved-changes prompt");
                Sub<McpIoState>().loadReply = {};
            }
        }
    }
    if (loadAllowed)
    {
        std::string loadPath = std::move(m_editorCtx->pendingLoadPath);
        m_editorCtx->pendingLoadPath.clear();
        m_editorCtx->pendingLoadSkipConfirm = false;

        // エディタでシーンを開く = 状態機械への要求（実際の段は下の PumpSceneLoad が進める。軽いシーンは同じフレームで S5 まで通る）
        loading::LoadRequest openReq;
        openReq.scene    = ToAssetRel(loadPath);
        openReq.runtime  = false;
        openReq.fullPath = loadPath;
        StartSceneLoad(openReq);
    }

    // Lua preloadScene: 次シーンが参照するテクスチャ/モデルをキャッシュへ先読み
    // (シーン切替はしない。トランジション中間点の同期ロードを軽くしてカクつきを消す)
    if (!Sub<LoadingState>().pendingScenePreloads.empty() && nativeCmdList)
    {
        for (const auto& rel : Sub<LoadingState>().pendingScenePreloads)
            DoScenePreload(rel, nativeCmdList);
        Sub<LoadingState>().pendingScenePreloads.clear();
    }

    // Lua preloadSceneAsync: 上と同じ先読みを【1フレーム数msずつ】進める非同期版。
    // ★段階シーンロード中は回さない。同じフレームで両方が予算を使うと 1 フレームが
    //   倍の長さになり、ロード画面のコマ落ちとして出る（どちらも「固まらせない」ための
    //   仕組みなのに、重なると目的を潰し合う）。
    if (!Sub<LoadingState>().sceneLoadJob) UpdateScenePreloadJob(nativeCmdList);

    // Play 中のシーン切替（Lua loadScene/nextScene、またはトランジション中間点）
    {
        // トランジションが中間点に達したら、保留中のターゲットをロード対象にする
        if (m_sceneTransition && m_sceneTransition->ConsumeHalfway() && !m_transitionTargetScene.empty())
        {
            m_editorCtx->pendingGameLoadPath = m_transitionTargetScene;
            m_transitionTargetScene.clear();
        }

        // 受け箱（pendingGameLoadPath。Lua / Trigger / シーケンサー / ネット / トランジションの中間点）→ 状態機械へ。
        // 読み込み中に来た要求は最後の 1 件だけ保留され、終わったあとに続けて行う（§4.7）。Play 中でなければ無視（誤発火防止）。
        // 重いシーンは段階ロード（ローディング UI を出しながら数フレームに分ける）。状態機械を 1 フレームぶん進める。
        PumpSceneLoad(nativeCmdList);
    }

    // ジョブ外で Prepare だけ投げて使われなかった物（軽いシーンの先行 Prepare の余り）を予算つきで片づける。
    if (!Sub<LoadingState>().sceneLoadJob && m_resourceManager && m_resourceManager->PendingTexturePrepares() > 0 && nativeCmdList)
        m_resourceManager->PumpTextureCommits(nativeCmdList, kSceneCommitBudgetMs, kSceneCommitBytesPerFrame);

    // ネットワーク複製: サーバーが RequestSpawn した(またはクライアントが Spawn パケットを
    // 受信した)エンティティをフレーム境界で実体化する。InstantiatePrefab はモデルロードに
    // 現在フレームの cmdList が要るため net:spawn 呼び出しの場では即時実行できない。
    if (m_networkSystem && m_engineMode == EngineMode::Playing)
    {
        auto netSpawns = m_networkSystem->ConsumePendingSpawns();
        if (!netSpawns.empty())
        {
            m_scene->Initialize(m_resourceManager.get(), m_graphicsDevice.get(),
                                m_srvHeap.get(), nativeCmdList);
            auto& netReg = m_scene->GetRegistry();
            for (auto& sp : netSpawns)
            {
                // 二重の防御: ネットワークから来たパス（Lua の net:spawn 経由も含む）を assets 相対に検査してから使う
                std::string prefabRel;
                const AssetRelPathError pe = ValidateAssetRelPath(sp.prefabPath, &prefabRel, /*strict*/ false);
                if (pe != AssetRelPathError::None)
                {
                    Logger::Warn("ネットワークスポーンのプレハブパスが不正なので無視しました: {}（{}）",
                                 sp.prefabPath, AssetRelPathErrorText(pe));
                    continue;
                }
                sp.prefabPath = prefabRel;
                entt::entity root = SceneSerializer::InstantiatePrefab(
                    *m_scene, PathResolver::AssetsDir() + sp.prefabPath, PathResolver::AssetsDir());
                if (root == entt::null)
                {
                    Logger::Warn("ネットワークスポーン失敗(プレハブ読込エラー): {}", sp.prefabPath);
                    continue;
                }
                if (netReg.all_of<Transform>(root))
                    netReg.get<Transform>(root).position = { sp.x, sp.y, sp.z };
                m_networkSystem->OnEntityInstantiated(sp.netId, sp.owner, root, netReg);
            }
        }
    }

    // Lua の scene:instantiate(prefab, ...): net:spawn と同じ理由（モデルロードに cmdList が要る）で、
    // Lua からはキューに積むだけにしてフレーム境界で実体化する。生成後にコールバック cb(entity) を呼ぶ。
    if (m_scriptEngine && m_scene && m_engineMode == EngineMode::Playing && m_scriptEngine->HasPendingInstantiates())
    {
        m_scene->Initialize(m_resourceManager.get(), m_graphicsDevice.get(), m_srvHeap.get(), nativeCmdList);
        m_scriptEngine->ProcessPendingInstantiates();
    }

    // W1-C13: 読み込み / 複製 / Undo された球の分割数を反映（描画リストを作る前＝フレームの頭）
    if (m_scene) m_scene->ApplyPendingSphereSubdiv();

    // エンティティ生成（前フレームのドラッグ&ドロップ等から遅延実行）
    if (!m_editorCtx->pendingSpawns.empty())
    {
        char dbgBuf[128];
        snprintf(dbgBuf, sizeof(dbgBuf), "[PendingSpawns] count=%zu mode=%s\n",
            m_editorCtx->pendingSpawns.size(),
            m_engineMode == EngineMode::Editor ? "Editor" : "Playing");
        DebugOutA(dbgBuf);
    }
    if (!m_editorCtx->pendingSpawns.empty() && m_engineMode == EngineMode::Editor)
    {
        auto spawns = std::move(m_editorCtx->pendingSpawns);
        m_editorCtx->pendingSpawns.clear();

        // Scene の内部 cmdList を今フレームのものに更新
        m_scene->Initialize(m_resourceManager.get(), m_graphicsDevice.get(),
                            m_srvHeap.get(), nativeCmdList);

        // 同名エンティティがいると Trigger / Lua の名前参照が区別できず、コピペ時の
        // 参照リマップも誤った相手に付く。生成時点で連番ユニーク化する。
        // ★プレハブ経路は「展開した後」に呼ぶ必要があるのでラムダに切り出してある。
        auto uniquify = [&](std::string n) -> std::string
        {
            auto& reg = m_scene->GetRegistry();
            auto exists = [&](const std::string& q)
            {
                for (auto [e, tag] : reg.view<const NameTag>().each())
                    if (tag.name == q) return true;
                return false;
            };
            if (!exists(n)) return n;
            std::string stem = n;
            auto p = stem.rfind(" (");
            if (p != std::string::npos && stem.back() == ')')
                stem = stem.substr(0, p);
            for (int i = 1; i < 1000; ++i)
            {
                std::string cand = stem + " (" + std::to_string(i) + ")";
                if (!exists(cand)) return cand;
            }
            return n;
        };

        for (auto& req : spawns)
        {
            // MCP 由来なら、ここで積まれる生成の Undo を「AI: <method>」1 エントリへまとめる
            // （トランザクション中ならそちらへ）。人の D&D / メニュー生成（client==0）は素通し。
            McpUndoRouter::CallScope undoScope(m_editorCtx->mcpUndo, req.mcp.client != 0,
                                               req.mcp.method, McpNowSec());
            // 後のフレームで実行される生成の起点を正しく記録する（W05-02 の依頼）
            EditOriginScope originScope(req.mcp.client ? EditOrigin::Mcp : EditOrigin::Human);
            std::string name = std::filesystem::path(req.modelPath).stem().string();
            if (!req.name.empty()) name = req.name;   // MCP 等からの任意名で上書き

            // マーカー生成物は stem だと "__primitive_box__" がそのまま名前になるので人間向けへ
            if (req.name.empty())
            {
                if      (req.modelPath == "__primitive_box__")    name = "Box";
                else if (req.modelPath == "__primitive_sphere__") name = "Sphere";
                else if (req.modelPath == "__primitive_plane__")  name = "Plane";
                else if (req.modelPath == "__empty__")            name = "Empty";
                else if (req.modelPath == "__camera__")           name = "Camera";
                else if (req.modelPath == "__directional_light__") name = "DirectionalLight";
                else if (req.modelPath == "__point_light__")      name = "PointLight";
                else if (req.modelPath == "__spot_light__")       name = "SpotLight";
                else if (req.modelPath == "__area_light_rect__")  name = "AreaLight";
                else if (req.modelPath == "__area_light_disk__")  name = "AreaLightDisk";
                else if (req.modelPath == "__area_light_tube__")  name = "AreaLightTube";
                else if (req.modelPath == "__particle_emitter__") name = "ParticleEmitter";
                else if (req.modelPath == "__trigger__")          name = "Trigger";
                else if (req.modelPath == "__decal__")            name = "Decal";
                else if (req.modelPath == "__water__")            name = "Water";
            }
            name = uniquify(name);
            entt::entity spawnedEntity = entt::null;
            entt::entity mcpPrefabRoot = entt::null;          // prefab 経路の MCP 応答用ルート
            std::vector<entt::entity> mcpPrefabAll;           // prefab 経路の全 entity
            entt::entity mcpUiPrimary = entt::null;           // __ui_*__ 経路の MCP 応答用本体
            std::vector<entt::entity> mcpUiCreated;           // 同・生成された全 entity(ラベル子等)

            if (req.modelPath == "__primitive_box__")
            {
                auto e = m_scene->SpawnBox(name, req.position);
                spawnedEntity = e.GetHandle();
            }
            else if (req.modelPath == "__primitive_sphere__")
            {
                // 新しく作る球だけ分割数を上げる（BUG-45）。読み込み経路は既定の 16x16 のまま。
                auto e = m_scene->SpawnSphere(name, req.position, 0.5f,
                                              Scene::kSphereSlicesNew, Scene::kSphereStacksNew);
                // 分割数を保存 / 複製 / Undo で引き継ぐ（applied=true＝メッシュは今の値で作成済み）。
                m_scene->GetRegistry().emplace_or_replace<SphereSubdiv>(
                    e.GetHandle(), SphereSubdiv{ Scene::kSphereSlicesNew, Scene::kSphereStacksNew, true });
                spawnedEntity = e.GetHandle();
            }
            else if (req.modelPath == "__primitive_plane__")
            {
                auto e = m_scene->SpawnPlane(name, req.position,
                                             req.planeSize > 0.0f ? req.planeSize : 50.0f,
                                             /*gridShader=*/false, req.planeSubdivisions);
                spawnedEntity = e.GetHandle();
            }
            else if (req.modelPath == "__empty__")
            {
                auto& reg = m_scene->GetRegistry();
                auto e = reg.create();
                reg.emplace<NameTag>(e, NameTag{name});
                // MCP の position 指定を反映（デフォルト Transform だと (0,0,0) 固定になってた）
                reg.emplace<Transform>(e, Transform{req.position, {0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}});
                spawnedEntity = e;
            }
            else if (req.modelPath == "__camera__")
            {
                auto& reg = m_scene->GetRegistry();
                auto e = reg.create();
                reg.emplace<NameTag>(e, NameTag{name});
                reg.emplace<Transform>(e, Transform{req.position, {0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}});
                // 他にアクティブカメラがなければ自動で isActive=true
                bool hasActive = false;
                for (auto [oe, oc] : reg.view<const CameraComponent>().each())
                    if (oc.isActive) { hasActive = true; break; }
                reg.emplace<CameraComponent>(e, CameraComponent{60.0f, 0.1f, 1000.0f, !hasActive});
                spawnedEntity = e;
            }
            else if (req.modelPath == "__directional_light__")
            {
                auto& reg = m_scene->GetRegistry();
                auto e = reg.create();
                reg.emplace<NameTag>(e, NameTag{name});
                reg.emplace<Transform>(e, Transform{req.position, {-30.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}});
                reg.emplace<DirectionalLight>(e, DirectionalLight{{0.0f, -1.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, 1.0f});
                spawnedEntity = e;
            }
            else if (req.modelPath == "__point_light__")
            {
                auto& reg = m_scene->GetRegistry();
                auto e = reg.create();
                reg.emplace<NameTag>(e, NameTag{name});
                reg.emplace<Transform>(e, Transform{req.position, {0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}});
                reg.emplace<PointLight>(e, PointLight{{1.0f, 1.0f, 1.0f}, 1.0f, 10.0f});
                spawnedEntity = e;
            }
            else if (req.modelPath == "__spot_light__")
            {
                auto& reg = m_scene->GetRegistry();
                auto e = reg.create();
                reg.emplace<NameTag>(e, NameTag{name});
                reg.emplace<Transform>(e, Transform{req.position, {-60.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}});
                reg.emplace<SpotLight>(e, SpotLight{});
                spawnedEntity = e;
            }
            else if (req.modelPath == "__area_light_rect__" || req.modelPath == "__area_light_disk__" || req.modelPath == "__area_light_tube__")
            {
                // W3-C4: 面光源。向きは放射の法線 = +Z。X 軸まわり +90°で真下（天井灯）を向く。
                auto& reg = m_scene->GetRegistry();
                auto e = reg.create();
                reg.emplace<NameTag>(e, NameTag{name});
                reg.emplace<Transform>(e, Transform{req.position, {90.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}});
                dx12e::AreaLight al;
                if (req.modelPath == "__area_light_disk__") { al.shape = dx12e::AreaLightShape::Disk; al.width = 1.0f; }
                else if (req.modelPath == "__area_light_tube__") { al.shape = dx12e::AreaLightShape::Tube; al.width = 2.0f; al.height = 0.1f; }
                else { al.width = 2.0f; al.height = 1.0f; }
                reg.emplace<dx12e::AreaLight>(e, al);
                spawnedEntity = e;
            }
            else if (req.modelPath == "__gimmick_spike__" || req.modelPath == "__gimmick_slide__" ||
                     req.modelPath == "__gimmick_wall__")
            {
                // ステージギミックのプリセット: 着色ボックス + Gimmick コンポーネント
                auto& reg = m_scene->GetRegistry();
                Gimmick g;
                const char* nm = "Gimmick";
                float sx = 2.0f, sy = 1.4f, sz = 1.2f, cr = 0.86f, cg = 0.16f, cb = 0.12f;
                if (req.modelPath == "__gimmick_spike__")
                {
                    nm = "Spike"; g.kind = 1; g.period = 3.6f; g.amplitude = 1.6f;
                    g.threshold = 0.5f; g.deadly = true;
                    sx = 2.0f; sy = 1.4f; sz = 1.2f; cr = 0.86f; cg = 0.16f; cb = 0.12f;
                }
                else if (req.modelPath == "__gimmick_slide__")
                {
                    nm = "SlideWall"; g.kind = 2; g.period = 5.0f; g.amplitude = 3.8f;
                    sx = 5.2f; sy = 1.5f; sz = 1.1f; cr = 0.72f; cg = 0.40f; cb = 0.14f;
                }
                else
                {
                    nm = "Wall"; g.kind = 0;
                    sx = 4.0f; sy = 1.6f; sz = 1.0f; cr = 0.30f; cg = 0.32f; cb = 0.40f;
                }
                auto e = m_scene->SpawnBox(nm, req.position);
                auto h = e.GetHandle();
                reg.get<Transform>(h).scale = {sx, sy, sz};
                // 共有 Mesh は塗らずエンティティ毎のティントとして持つ（setColor と同じ理由）
                if (auto* mr = reg.try_get<MeshRenderer>(h))
                { mr->colorTint = {cr, cg, cb, 1.0f}; mr->hasColorTint = true;
                  mr->instanceColor = mr->colorTint; }
                reg.emplace<Gimmick>(h, g);
                spawnedEntity = h;
            }
            else if (req.modelPath == "__particle_emitter__")
            {
                // 配置エフェクト: 空エンティティ + ParticleEmitter（エディタで即プレビュー表示）
                auto& reg = m_scene->GetRegistry();
                auto e = reg.create();
                reg.emplace<NameTag>(e, NameTag{name});
                reg.emplace<Transform>(e, Transform{req.position, {0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}});
                // layers が空の放出器は「何も出さない」ので既定のレイヤーを 1 枚入れる（Components.h の取り決め）。
                ParticleEmitter pe;
                pe.layers.emplace_back();
                pe.layers.back().name = "Layer 1";
                reg.emplace<ParticleEmitter>(e, std::move(pe));
                spawnedEntity = e;
            }
            else if (req.modelPath == "__trigger__")
            {
                // イベント範囲: 空エンティティ + Trigger（Inspector でアクションを組む）
                auto& reg = m_scene->GetRegistry();
                auto e = reg.create();
                reg.emplace<NameTag>(e, NameTag{name});
                reg.emplace<Transform>(e, Transform{req.position, {0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}});
                reg.emplace<Trigger>(e, Trigger{});
                spawnedEntity = e;
            }
            else if (req.modelPath == "__water__")
            {
                // 水面（W1）: 空エンティティ + WaterBody（湖のプリセット）。Transform の y が水面の高さ。
                auto& reg = m_scene->GetRegistry();
                auto e = reg.create();
                reg.emplace<NameTag>(e, NameTag{name});
                reg.emplace<Transform>(e, Transform{req.position, {0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}});
                WaterBody wb;
                water::ApplyPreset(wb, "lake");
                wb.size = {80.0f, 80.0f};
                reg.emplace<WaterBody>(e, wb);
                spawnedEntity = e;
            }
            else if (req.modelPath == "__decal__")
            {
                // 投影デカール: 空エンティティ + DecalComponent。
                // scale が投影ボックスなので、床向けに「広く薄く」を既定にする。
                auto& reg = m_scene->GetRegistry();
                auto e = reg.create();
                reg.emplace<NameTag>(e, NameTag{name});
                reg.emplace<Transform>(e, Transform{req.position, {0.0f, 0.0f, 0.0f}, {1.0f, 2.0f, 1.0f}});
                reg.emplace<DecalComponent>(e, DecalComponent{});
                spawnedEntity = e;
            }
            else if (req.modelPath == "__ui_canvas__" || req.modelPath == "__ui_image__" ||
                     req.modelPath == "__ui_text__"   || req.modelPath == "__ui_button__" ||
                     req.modelPath == "__ui_slider__" || req.modelPath == "__ui_toggle__" ||
                     req.modelPath == "__ui_scrollview__")
            {
                // ゲーム内UI: Canvas はルートに単体生成。Image/Text/Button は
                // 「選択中エンティティが UI ツリー内（自身か祖先に UICanvas）ならその子 →
                //  無ければシーン最初の UICanvas の子 → UICanvas 不在なら自動生成して子」に配置。
                auto& reg = m_scene->GetRegistry();
                std::vector<entt::entity> created;      // 生成順（root 先頭）。複数生成時の Undo 用
                entt::entity uiPrimary = entt::null;    // ユーザーが要求した本体（選択用）

                auto makeUiEntity = [&](const std::string& entName, entt::entity parent)
                {
                    auto e = reg.create();
                    reg.emplace<NameTag>(e, NameTag{entName});
                    Transform t{};
                    t.parent = parent;
                    reg.emplace<Transform>(e, t);
                    created.push_back(e);
                    return e;
                };

                if (req.modelPath == "__ui_canvas__")
                {
                    auto e = makeUiEntity(req.name.empty() ? std::string("UICanvas") : req.name,
                                          entt::null);
                    reg.emplace<UICanvas>(e, UICanvas{});
                    uiPrimary = e;
                }
                else
                {
                    // 配置先の親を解決（MCP の明示指定 > 選択中の UI ツリー > 最初の Canvas > 自動生成）
                    entt::entity uiParent = entt::null;
                    if (req.parent != entt::null && reg.valid(req.parent))
                    {
                        uiParent = req.parent;
                    }
                    else
                    {
                        const entt::entity sel = m_editorCtx->selectedEntity;
                        entt::entity it = sel;
                        for (int guard = 0; guard < 64 && it != entt::null && reg.valid(it); ++guard)
                        {
                            if (reg.all_of<UICanvas>(it))
                            {
                                // 入れ物（Canvas / ScrollView）が選択されていれば、その子にする。
                                // それ以外の UI 要素（直前に作った Image 等）が選択されているときは、
                                // 入れ子の鎖にならないよう、その要素の親に兄弟として付ける。
                                if (reg.all_of<UICanvas>(sel) || reg.all_of<UIScrollView>(sel))
                                {
                                    uiParent = sel;
                                }
                                else
                                {
                                    const auto* st = reg.try_get<Transform>(sel);
                                    uiParent = (st && st->parent != entt::null && reg.valid(st->parent))
                                                   ? st->parent : it;
                                }
                                break;
                            }
                            const auto* t = reg.try_get<Transform>(it);
                            it = t ? t->parent : entt::null;
                        }
                    }
                    if (uiParent == entt::null)
                    {
                        auto canvasView = reg.view<const UICanvas>();
                        if (canvasView.begin() != canvasView.end())
                            uiParent = *canvasView.begin();
                    }
                    if (uiParent == entt::null)
                    {
                        auto c = makeUiEntity("UICanvas", entt::null);
                        reg.emplace<UICanvas>(c, UICanvas{});
                        uiParent = c;
                    }

                    if (req.modelPath == "__ui_image__")
                    {
                        auto e = makeUiEntity(req.name.empty() ? std::string("UIImage") : req.name,
                                              uiParent);
                        reg.emplace<UIRect>(e, UIRect{});
                        reg.emplace<UIImage>(e, UIImage{});
                        uiPrimary = e;
                    }
                    else if (req.modelPath == "__ui_text__")
                    {
                        auto e = makeUiEntity(req.name.empty() ? std::string("UIText") : req.name,
                                              uiParent);
                        UIRect r{};
                        r.offsetMin = {-120.0f, -25.0f};
                        r.offsetMax = { 120.0f,  25.0f};
                        reg.emplace<UIRect>(e, r);
                        reg.emplace<UIText>(e, UIText{});
                        uiPrimary = e;
                    }
                    else if (req.modelPath == "__ui_scrollview__")
                    {
                        // スクロールビュー: UIRect(枠) + UIScrollView + 薄い背景 UIImage。
                        // 子はこの下にぶら下げる(UIエディタの階層ツリーで D&D)。
                        auto e = makeUiEntity(req.name.empty() ? std::string("UIScrollView")
                                                               : req.name, uiParent);
                        UIRect r{};
                        r.offsetMin = {-160.0f, -120.0f};
                        r.offsetMax = { 160.0f,  120.0f};
                        reg.emplace<UIRect>(e, r);
                        UIImage bg{};
                        bg.color = {0.0f, 0.0f, 0.0f, 0.25f};   // 枠が分かる薄い背景
                        bg.cornerRadius  = 6.0f;
                        bg.raycastBlock  = false;               // 背面のボタンを邪魔しない
                        reg.emplace<UIImage>(e, bg);
                        reg.emplace<UIScrollView>(e, UIScrollView{});
                        uiPrimary = e;
                    }
                    else if (req.modelPath == "__ui_slider__")
                    {
                        // スライダー: UIRect(横長) + UISlider（見た目は自前描画なので UIImage 不要）
                        auto e = makeUiEntity(req.name.empty() ? std::string("UISlider") : req.name,
                                              uiParent);
                        UIRect r{};
                        r.offsetMin = {-140.0f, -14.0f};
                        r.offsetMax = { 140.0f,  14.0f};
                        reg.emplace<UIRect>(e, r);
                        reg.emplace<UISlider>(e, UISlider{});
                        uiPrimary = e;
                    }
                    else if (req.modelPath == "__ui_toggle__")
                    {
                        // トグル: UIRect(正方形の箱) + UIToggle + 右隣に子ラベル UIText
                        auto e = makeUiEntity(req.name.empty() ? std::string("UIToggle") : req.name,
                                              uiParent);
                        UIRect r{};
                        r.offsetMin = {-18.0f, -18.0f};
                        r.offsetMax = { 18.0f,  18.0f};
                        reg.emplace<UIRect>(e, r);
                        reg.emplace<UIToggle>(e, UIToggle{});
                        uiPrimary = e;

                        auto label = makeUiEntity("Label", e);
                        UIRect lr{};
                        lr.anchorMin = {1.0f, 0.5f};   // 箱の右端に添える
                        lr.anchorMax = {1.0f, 0.5f};
                        lr.offsetMin = {10.0f, -14.0f};
                        lr.offsetMax = {210.0f, 14.0f};
                        reg.emplace<UIRect>(label, lr);
                        UIText lt{};
                        lt.text  = "トグル";
                        lt.alignH = 0;   // 左寄せ
                        reg.emplace<UIText>(label, lt);
                    }
                    else   // __ui_button__
                    {
                        // ボタン一式: UIRect + UIImage + UIButton + 子に UIText（ラベル）
                        auto e = makeUiEntity(req.name.empty() ? std::string("UIButton") : req.name,
                                              uiParent);
                        UIRect r{};
                        r.offsetMin = {-110.0f, -32.0f};
                        r.offsetMax = { 110.0f,  32.0f};
                        reg.emplace<UIRect>(e, r);
                        UIImage img{};
                        img.color = {0.22f, 0.35f, 0.62f, 1.0f};   // ラベルが読める濃さの青系
                        img.cornerRadius = 8.0f;
                        reg.emplace<UIImage>(e, img);
                        reg.emplace<UIButton>(e, UIButton{});
                        uiPrimary = e;

                        auto label = makeUiEntity("Label", e);
                        UIRect lr{};
                        lr.anchorMin = {0.0f, 0.0f};   // 親ボタン全面にストレッチ
                        lr.anchorMax = {1.0f, 1.0f};
                        lr.offsetMin = {0.0f, 0.0f};
                        lr.offsetMax = {0.0f, 0.0f};
                        reg.emplace<UIRect>(label, lr);
                        UIText lt{};
                        lt.text = "ボタン";
                        reg.emplace<UIText>(label, lt);
                    }
                }

                // Undo: 単体は下の共通 SpawnEntityCommand、複数生成（Canvas 自動生成 / Button の
                // ラベル子）はサブツリー対応の SpawnPrefabCommand でまとめて積む
                if (created.size() == 1)
                {
                    spawnedEntity = created[0];
                }
                else if (!created.empty())
                {
                    // 選択は生成の後処理（人の操作のときだけ mcpUiPrimary を選ぶ）。MCP の生成では変えない
                    m_editorCtx->undoSystem.PushCommand(
                        std::make_unique<SpawnPrefabCommand>(
                            m_scene.get(), PathResolver::AssetsDir(), created));
                }
                // MCP 応答用（単体でも複数でも「本体 + 生成された全 id」を返す）
                mcpUiPrimary = (uiPrimary != entt::null) ? uiPrimary
                             : (created.empty() ? entt::null : created[0]);
                mcpUiCreated = created;
            }
            else if (std::filesystem::path(req.modelPath).extension().string() == ".prefab")
            {
                // プレハブ（再利用テンプレート）を展開。子も含めてサブツリーごと生成する。
                // MCP spawn_prefab は assets 相対で来る(エディタUI経由は絶対)。相対のままだと
                // InstantiatePrefab のディスクフォールバックが CWD 基準になり開けないので絶対化する。
                std::string prefabPath = req.modelPath;
                if (std::filesystem::path(prefabPath).is_relative())
                    prefabPath = PathResolver::AssetsDir() + prefabPath;
                std::vector<entt::entity> all;
                entt::entity root = SceneSerializer::InstantiatePrefab(
                    *m_scene, prefabPath, PathResolver::AssetsDir(), &all);
                if (root != entt::null)
                {
                    auto& reg = m_scene->GetRegistry();
                    if (reg.all_of<Transform>(root))
                        reg.get<Transform>(root).position = req.position;

                    // ★要求された名前をルートへ付ける。ここが抜けていたので
                    //   dx12_spawn_prefab {name:"Enemy_A"} は {"ok":true,"name":"Enemy_A"} を
                    //   返しつつ実体は "enemy (3)" のままで、以後 name 指定の find_entity /
                    //   set_component が全部外れた（dx12_scatter の報告も丸ごと嘘になる）。
                    //   ユニーク化はプレハブ展開**後**に判定する（展開で名前が増えるため）。
                    if (!req.name.empty())
                    {
                        name = uniquify(req.name);
                        reg.get_or_emplace<NameTag>(root).name = name;
                    }
                    else if (reg.all_of<NameTag>(root))
                    {
                        name = reg.get<NameTag>(root).name;   // 応答は実体に合わせる
                    }

                    // UI エディタのキャンバスへドロップされた UI プレハブ:
                    // 親を指定の UI ノードにして、ドロップ位置（キャンバス px）へ移す。
                    // 矩形サイズはプレハブが持っているものを維持し、中心だけを合わせる。
                    if (req.placeInUiCanvas && req.parent != entt::null && reg.valid(req.parent))
                    {
                        if (reg.all_of<Transform>(root))
                            reg.get<Transform>(root).parent = req.parent;
                        if (auto* rect = reg.try_get<UIRect>(root))
                        {
                            // 親矩形の解決を通さずに済むよう、アンカーを左上に寄せて
                            // offset をキャンバス絶対座標として扱う（ドロップ直後の見た目を確定させる）
                            const f32 w = rect->offsetMax.x - rect->offsetMin.x;
                            const f32 h = rect->offsetMax.y - rect->offsetMin.y;
                            rect->anchorMin = {0.0f, 0.0f};
                            rect->anchorMax = {0.0f, 0.0f};
                            rect->offsetMin = {req.uiCanvasPos.x - w * 0.5f,
                                               req.uiCanvasPos.y - h * 0.5f};
                            rect->offsetMax = {rect->offsetMin.x + w, rect->offsetMin.y + h};
                        }
                    }
                    // 選択は生成の後処理（人の操作のときだけ mcpPrefabRoot を選ぶ）。MCP の spawn_prefab では変えない
                    m_editorCtx->undoSystem.PushCommand(
                        std::make_unique<SpawnPrefabCommand>(
                            m_scene.get(), PathResolver::AssetsDir(), all));
                    Logger::Info("Prefab instantiated ({} entities): {}", all.size(), req.modelPath);
                    mcpPrefabRoot = root;          // MCP 応答にルート + 全 id を返す
                    mcpPrefabAll  = std::move(all);
                }
                // spawnedEntity は null のまま（独自に Undo を積んだので下の汎用 SpawnEntityCommand はスキップ）
            }
            else
            {
                // 拡張子で振り分ける。画像を Assimp（モデルローダ）に食わせると
                // インポータ総当たりでフリーズ→クラッシュするため、モデル拡張子のみ Spawn へ。
                std::string ext = std::filesystem::path(req.modelPath).extension().string();
                for (auto& ch : ext) if (ch >= 'A' && ch <= 'Z') ch += 32;   // 小文字化
                auto extIs = [&ext](std::initializer_list<const char*> list) {
                    for (const char* s : list) if (ext == s) return true;
                    return false;
                };

                if (extIs({".png", ".jpg", ".jpeg", ".bmp", ".tga", ".dds", ".gif"}))
                {
                    // 画像 → ワールド空間の 2D スプライトとして配置（texturePath は assets 相対の規約）。
                    // D&D は絶対パス・MCP spawn_model は assets 相対で来るので両対応。
                    std::string relStr;
                    const std::filesystem::path inPath(req.modelPath);
                    if (inPath.is_absolute())
                    {
                        std::error_code rec;
                        auto rel = std::filesystem::relative(inPath, PathResolver::AssetsDir(), rec);
                        relStr = rec ? std::string() : rel.generic_string();
                    }
                    else
                    {
                        relStr = inPath.generic_string();
                    }
                    if (relStr.empty() || relStr.rfind("..", 0) == 0)
                    {
                        Logger::Warn("ドロップされた画像が assets/ の外にあるため、スプライトとして配置できません: {}",
                                     req.modelPath);
                    }
                    else
                    {
                        auto& reg = m_scene->GetRegistry();
                        auto e = reg.create();
                        reg.emplace<NameTag>(e, NameTag{name});
                        // 床(Y=0)ドロップだと Z ファイトするので、既定サイズ(1)の半分だけ持ち上げる
                        DirectX::XMFLOAT3 pos = req.position;
                        pos.y += 0.5f;
                        reg.emplace<Transform>(e, Transform{pos, {0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}});
                        Sprite2D sp{};
                        sp.texturePath = relStr;
                        sp.worldSpace  = true;
                        sp.billboard   = false;   // 既定はTransformの回転に従う（ビルボードはInspectorでON可）
                        reg.emplace<Sprite2D>(e, sp);
                        spawnedEntity = e;
                        Logger::Info("Placed world sprite: {}", relStr);
                    }
                }
                else if (extIs({".gltf", ".glb", ".obj", ".fbx", ".dae", ".stl", ".ply", ".3ds", ".vgeo"}))
                {
                    // MCP spawn_model は assets 相対で来る(D&D は絶対)。相対のままだと
                    // VfsIOSystem のディスクフォールバックが CWD 基準になり開けないので絶対化する。
                    std::string modelPath = req.modelPath;
                    if (std::filesystem::path(modelPath).is_relative())
                        modelPath = PathResolver::AssetsDir() + modelPath;
                    auto entity = m_scene->Spawn(name, modelPath, req.position);

                    // ★スケールは 1 のまま = ファイルが持っている実寸で置く（D&D も MCP も）。
                    //   昔ここに「AABB から自動スケーリング」と称して *無条件に* scale=0.01 を
                    //   入れる処理があった(maxExtent は計算するだけで捨てていた)。実体は
                    //   Fox.glb(約 155 単位)に合わせた決め打ちで、DamagedHelmet.glb(約 1.9m)は
                    //   2cm、1m の立方体は 1cm になっていた = 「モデルが極端に小さく読まれる」バグ。
                    //   単位の正規化は ModelLoader 側(FBX の cm→m)で済ませてあるので、
                    //   ここで見た目合わせをしてはいけない（オーサリングされた寸法が壊れる）。
                    //
                    //   ★ここに昔あった「glTF/glb は Z-up なので X 軸 90 度回転」も削除済み(B13)。
                    //     glTF 2.0 は仕様上 Y-up 固定で、assimp も軸変換を一切足さない。
                    //     Z-up でオーサリングされたファイル(CesiumMan.glb 等)は自分の中に
                    //     変換ノード("Z_UP")を持っており、それは ModelLoader が
                    //     BoneNode::preTransform として畳み込む。
                    spawnedEntity = entity.GetHandle();
                }
                else
                {
                    Logger::Warn("未対応のファイルがシーンにドロップされたためスキップしました: {} "
                                 "（モデル: gltf/glb/obj/fbx/dae/stl/ply/3ds, 画像: png/jpg/bmp/tga/dds）",
                                 req.modelPath);
                }
            }

            // 箱・球・板は既定の材質（中間の灰色）にする。下の SpawnEntityCommand が写し取るので Undo / Redo は作成と一体。
            if (spawnedEntity != entt::null
                && (req.modelPath == "__primitive_box__" || req.modelPath == "__primitive_sphere__" || req.modelPath == "__primitive_plane__"))
                ApplyPrimitiveLook(m_scene->GetRegistry().get<MeshRenderer>(spawnedEntity));

            // MCP create_entity の parent / parentName（3D の種別）。UI 要素は上の分岐で親を解決済み。
            // set_parent と同じく、position は親からの相対（ローカル）として扱う。
            if (spawnedEntity != entt::null && req.mcp.client != 0 && req.parent != entt::null
                && req.modelPath.rfind("__", 0) == 0 && req.modelPath.rfind("__ui_", 0) != 0)
            {
                auto& preg = m_scene->GetRegistry();
                if (preg.valid(req.parent) && preg.valid(spawnedEntity) && req.parent != spawnedEntity)
                    preg.get_or_emplace<Transform>(spawnedEntity).parent = req.parent;
            }

            // Undo に Spawn コマンドを積む
            if (spawnedEntity != entt::null)
            {
                m_editorCtx->undoSystem.PushCommand(
                    std::make_unique<SpawnEntityCommand>(
                        m_scene.get(), PathResolver::AssetsDir(), spawnedEntity));
            }
            Logger::Info("Spawned: {}", name);

            // 人の操作（ヒエラルキーの「＋」/ Ctrl+K / .glb のダブルクリック等）で作ったものは、
            // 新しいエンティティ（階層なら親）を選択してヒエラルキーで見せる。MCP は選択を変えない。
            if (req.mcp.client == 0)
            {
                auto& selReg = m_scene->GetRegistry();
                entt::entity sel = entt::null;
                if (mcpPrefabRoot != entt::null)                                   sel = mcpPrefabRoot;
                else if (mcpUiPrimary != entt::null && selReg.valid(mcpUiPrimary)) sel = mcpUiPrimary;
                else if (spawnedEntity != entt::null && selReg.valid(spawnedEntity)) sel = spawnedEntity;
                if (sel != entt::null)
                {
                    m_editorCtx->Select(sel);
                    m_editorCtx->revealInHierarchy = true;
                }
            }

            // MCP create_entity / spawn_model / spawn_prefab の遅延応答(本物の entityId を返す)。
            if (req.mcp.client != 0)
            {
                auto& reg = m_scene->GetRegistry();
                if (mcpPrefabRoot != entt::null)
                {
                    nlohmann::json ids = nlohmann::json::array();
                    for (auto a : mcpPrefabAll) ids.push_back(static_cast<u32>(a));
                    CompleteMcp(Sub<McpIoState>().bridge.get(), req.mcp,
                        nlohmann::json{{"entityId", static_cast<u32>(mcpPrefabRoot)},
                                       {"rootEntityId", static_cast<u32>(mcpPrefabRoot)},
                                       {"entityIds", ids}, {"name", name},
                                       {"sceneGeneration", m_sceneGeneration}});
                    if (!req.mcp.idempotencyKey.empty())
                        Sub<McpJobState>().idempotency[req.mcp.idempotencyKey] = static_cast<u32>(mcpPrefabRoot);
                }
                else if (mcpUiPrimary != entt::null && reg.valid(mcpUiPrimary))
                {
                    // UI 要素: 本体 id + 一緒に生成された全 id(自動 Canvas / ラベル子)を返す
                    nlohmann::json ids = nlohmann::json::array();
                    for (auto a : mcpUiCreated) ids.push_back(static_cast<u32>(a));
                    CompleteMcp(Sub<McpIoState>().bridge.get(), req.mcp,
                        nlohmann::json{{"entityId", static_cast<u32>(mcpUiPrimary)},
                                       {"entityIds", ids}, {"name", name},
                                       {"sceneGeneration", m_sceneGeneration}});
                    if (!req.mcp.idempotencyKey.empty())
                        Sub<McpJobState>().idempotency[req.mcp.idempotencyKey] = static_cast<u32>(mcpUiPrimary);
                }
                else if (spawnedEntity != entt::null && reg.valid(spawnedEntity))
                {
                    CompleteMcp(Sub<McpIoState>().bridge.get(), req.mcp,
                        nlohmann::json{{"entityId", static_cast<u32>(spawnedEntity)},
                                       {"name", name}, {"sceneGeneration", m_sceneGeneration}});
                    if (!req.mcp.idempotencyKey.empty())
                        Sub<McpJobState>().idempotency[req.mcp.idempotencyKey] = static_cast<u32>(spawnedEntity);
                }
                else
                {
                    FailMcp(Sub<McpIoState>().bridge.get(), req.mcp, McpErr::Internal,
                            "spawn failed (model load error? check dx12_get_log): " + req.modelPath);
                }
            }
        }
    }

    // ---- MCP 由来のアセット再読込（dx12_reload_assets）----
    // テクスチャ/モデルのロードは GPU アップロードを伴うので、記録中の cmdList があるここで走らせる。
    ProcessMcpAssetReloads(nativeCmdList);
    // ---- 仮想ジオメトリの自動 cook が終わったモデルを差し替える（仮の箱 → .vgeo のプロキシ + VG / 対象外なら通常メッシュ）----
    ProcessVgAutoSwaps(nativeCmdList);

    // ---- MCP 由来の地形 / スカルプト生成（GPU メッシュ構築に cmdList が要るのでフレーム境界）----
    // pendingSpawns と同じ流儀。生成後に本物の entityId を遅延応答で返す。
    if (!m_editorCtx->mcpProcCreates.empty() && m_engineMode == EngineMode::Editor)
    {
        auto procReqs = std::move(m_editorCtx->mcpProcCreates);
        m_editorCtx->mcpProcCreates.clear();

        // Scene の内部 cmdList を今フレームのものに更新（pendingSpawns と同じ理由）
        m_scene->Initialize(m_resourceManager.get(), m_graphicsDevice.get(),
                            m_srvHeap.get(), nativeCmdList);
        auto& reg = m_scene->GetRegistry();

        for (const auto& req : procReqs)
        {
            McpUndoRouter::CallScope undoScope(m_editorCtx->mcpUndo, req.mcp.client != 0,
                                               req.mcp.method, McpNowSec());
            Entity      created{};
            std::string err;

            if (req.kind == McpPendingProcCreate::Kind::Terrain)
            {
                Terrain tp;
                tp.resolution = req.resolution;
                tp.worldSize  = req.worldSize;
                tp.maxHeight  = req.maxHeight;
                created = m_scene->SpawnTerrain(req.name, req.position, tp, nativeCmdList);
            }
            else if (req.kind == McpPendingProcCreate::Kind::Sculpt)
            {
                SculptMesh sp;   // meshPath 空 = 素体から作る
                created = m_scene->SpawnSculpt(req.name, req.position, sp,
                                               static_cast<SculptPrimitive>(req.primitive),
                                               req.subdivisions, req.size, nativeCmdList);
            }
            else   // SculptFromEntity: 既存モデルを「彫れるコピー」にする（元アセットは読むだけ）
            {
                if (!reg.valid(req.source))
                {
                    err = "source entity is gone (シーンを開き直した？ dx12_list_entities で取り直してくれ)";
                }
                else
                {
                    auto data = std::make_shared<SculptMeshData>();
                    if (!SculptPanel::MakeEditable(reg, req.source, *data))
                    {
                        err = "this model has no CPU vertex cache, so it cannot be made editable "
                              "(dx12_sculpt_create で素体から彫るか、別のモデルを使ってくれ)";
                    }
                    else
                    {
                        Transform         srcTf{};
                        DirectX::XMFLOAT3 pos{0.0f, 0.0f, 0.0f};
                        if (reg.all_of<Transform>(req.source))
                        {
                            srcTf = reg.get<Transform>(req.source);
                            pos   = srcTf.position;
                        }
                        SculptMesh sp;   // 素体は最小で作って直後に差し替える（SculptPanel と同じ手順）
                        created = m_scene->SpawnSculpt(req.name, pos, sp,
                                                       SculptPrimitive::Plane, 1u, 1.0f, nativeCmdList);
                        if (created.IsValid())
                        {
                            auto& sc = created.GetComponent<SculptMesh>();
                            sc._data = data;
                            sc.MarkDirty();
                            if (created.HasComponent<Transform>())
                            {
                                Transform&         tf          = created.GetComponent<Transform>();
                                const entt::entity keepParent = tf.parent;
                                tf        = srcTf;   // 元モデルと同じ姿勢へ（頂点はローカルのまま焼いてある）
                                tf.parent = keepParent;
                            }
                            m_scene->RebuildSculptMesh(created.GetHandle(), nativeCmdList);
                        }
                    }
                }
            }

            if (created.IsValid())
            {
                m_editorCtx->undoSystem.PushCommand(
                    std::make_unique<SpawnEntityCommand>(
                        m_scene.get(), PathResolver::AssetsDir(), created.GetHandle()));
                m_editorCtx->Select(created.GetHandle());
            }

            if (req.mcp.client != 0)
            {
                if (created.IsValid())
                {
                    const entt::entity ce = created.GetHandle();
                    nlohmann::json r{
                        {"entityId", static_cast<u32>(ce)},
                        {"name", reg.all_of<NameTag>(ce) ? reg.get<NameTag>(ce).name : req.name},
                        {"created", true},
                        {"sceneGeneration", m_sceneGeneration}};
                    if (req.kind == McpPendingProcCreate::Kind::Terrain)
                    {
                        const Terrain& t = reg.get<Terrain>(ce);
                        r["resolution"] = t.resolution;
                        r["worldSize"]  = t.worldSize;
                        r["maxHeight"]  = t.maxHeight;
                        r["note"] = "平坦な地形を作った(静的コライダー付き)。"
                                    "次は dx12_terrain_generate で山を作るか dx12_terrain_sculpt で彫る。";
                    }
                    else
                    {
                        const auto* sc = reg.try_get<SculptMesh>(ce);
                        r["vertexCount"]   = (sc && sc->_data) ? sc->_data->VertexCount()   : size_t{0};
                        r["triangleCount"] = (sc && sc->_data) ? sc->_data->TriangleCount() : size_t{0};
                        if (req.kind == McpPendingProcCreate::Kind::SculptFromEntity)
                            r["sourceEntityId"] = static_cast<u32>(req.source);
                        r["note"] = "dx12_sculpt_brush で彫る。当てる場所は dx12_pick / "
                                    "dx12_raycast_precise が返す worldPos をそのまま position に渡すのが確実。";
                    }
                    CompleteMcp(Sub<McpIoState>().bridge.get(), req.mcp, std::move(r));
                }
                else
                {
                    FailMcp(Sub<McpIoState>().bridge.get(), req.mcp, McpErr::Internal,
                            err.empty() ? "failed to create the procedural mesh (dx12_get_log を確認してくれ)"
                                        : err);
                }
            }
        }
    }

    // グループ化（Ctrl+G / 右クリック）: 選択をまとめる空の親を作ってぶら下げる。
    // 親は原点・無回転・スケール1なので子のワールド行列は変わらない＝見た目は一切動かない。
    if (m_editorCtx->pendingGroupSelection && m_engineMode == EngineMode::Editor)
    {
        m_editorCtx->pendingGroupSelection = false;
        auto& reg = m_scene->GetRegistry();

        // 「選択をフォルダにまとめる」: 整理用のフォルダ（Transform は単位）を作って選択を入れる。ワールド位置は保つ・1 回の Undo。
        if (!hier::TopLevelMembers(reg, m_editorCtx->selectedEntities).empty())
        {
            const size_t n = hier::TopLevelMembers(reg, m_editorCtx->selectedEntities).size();
            const entt::entity folder = hier::CreateFolder(reg, *m_editorCtx, m_editorCtx->selectedEntities);
            m_editorCtx->Select(folder);
            m_editorCtx->requestRenameEntity = folder;   // その場で名前を入力させる
            Logger::Info("フォルダにまとめる: {} 件をまとめました", n);
        }
    }

    // インスタンス群: 選択（2 つ以上）を 1 つの群へまとめる。条件を満たさないものは変換せず、理由をトーストで返す。
    if (m_editorCtx->pendingMakeInstanceGroup && m_engineMode == EngineMode::Editor)
    {
        m_editorCtx->pendingMakeInstanceGroup = false;
        instgroup::ConvertOptions opt;
        for (entt::entity e : m_editorCtx->selectedEntities)
            if (m_scene->GetRegistry().valid(e)) opt.targets.push_back(e);
        if (opt.targets.size() < 2)
        {
            ui::ToastWarn("インスタンス群にまとめるには 2 つ以上のエンティティを選んでください");
        }
        else
        {
            instgroup::ConvertResult r = instgroup::ConvertToGroups(*m_scene, PathResolver::AssetsDir(), opt);
            if (!r.undo.empty())
            {
                m_editorCtx->undoSystem.PushCommand(std::make_unique<InstanceGroupCommand>(
                    m_scene.get(), PathResolver::AssetsDir(), std::move(r.undo), /*exploded=*/false));
                m_editorCtx->selectedEntities.clear();
                if (r.groups.front().entity != entt::null) m_editorCtx->Select(r.groups.front().entity);
                ui::ToastSuccess("インスタンス群にまとめました: " + std::to_string(r.converted) + " 個 → " + std::to_string(r.groupsCreated) + " 群");
            }
            else
            {
                std::string why;
                for (const auto& [reason, n] : r.skipped) { if (!why.empty()) why += " / "; why += reason + " ×" + std::to_string(n); }
                ui::ToastWarn("まとめられませんでした" + (why.empty() ? std::string() : "（" + why + "）"));
            }
            if (!r.skipped.empty())
                for (const auto& [reason, n] : r.skipped) Logger::Info("インスタンス群: 変換しなかった理由: {} ×{}", reason, n);
        }
    }
    // インスタンス群: 選択中の群を個別エンティティへ展開する。
    if (m_editorCtx->pendingExplodeInstanceGroup && m_engineMode == EngineMode::Editor)
    {
        m_editorCtx->pendingExplodeInstanceGroup = false;
        auto& reg = m_scene->GetRegistry();
        std::vector<entt::entity> groups;
        for (entt::entity e : m_editorCtx->selectedEntities)
            if (reg.valid(e) && reg.all_of<InstanceGroup>(e)) groups.push_back(e);
        std::vector<instgroup::GroupUndoRecord> recs;
        u32 created = 0;
        for (entt::entity ge : groups)
        {
            instgroup::ExplodeResult r = instgroup::ExplodeGroup(*m_scene, ge, PathResolver::AssetsDir());
            if (!r.ok) { ui::ToastError("展開できませんでした: " + r.error); continue; }
            created += r.created;
            recs.push_back(std::move(r.undo));
        }
        if (!recs.empty())
        {
            m_editorCtx->undoSystem.PushCommand(std::make_unique<InstanceGroupCommand>(
                m_scene.get(), PathResolver::AssetsDir(), std::move(recs), /*exploded=*/true));
            m_editorCtx->selectedEntities.clear();
            ui::ToastSuccess("個別エンティティへ展開しました: " + std::to_string(created) + " 個");
        }
    }

    // プレハブ書き出し（選択エンティティ + 子孫を assets/prefabs/<name>.prefab へ保存）
    if (m_editorCtx->pendingCreatePrefab != entt::null && m_engineMode == EngineMode::Editor)
    {
        entt::entity root = m_editorCtx->pendingCreatePrefab;
        m_editorCtx->pendingCreatePrefab = entt::null;

        auto& reg = m_scene->GetRegistry();
        if (reg.valid(root) && reg.all_of<NameTag>(root))
        {
            namespace fs = std::filesystem;
            std::string base = reg.get<NameTag>(root).name;
            if (base.empty()) base = "Prefab";
            // UI 要素は assets/prefabs/ui/ へ分ける。UIエディタのパレットがこの階層を直接読むので、
            // 3D プレハブと混ざらないようにしておく。
            const bool isUi = reg.any_of<UIRect, UICanvas>(root);
            fs::path dir = fs::path(PathResolver::AssetsDir()) / "prefabs";
            if (isUi) dir /= "ui";
            std::error_code ec; fs::create_directories(dir, ec);
            fs::path file = dir / (base + ".prefab");
            for (int n = 1; fs::exists(file); ++n)
                file = dir / (base + " (" + std::to_string(n) + ").prefab");

            if (SceneSerializer::SavePrefab(*m_scene, root, file.string(), PathResolver::AssetsDir()))
            {
                // 作った元のエンティティを、そのプレハブの「インスタンス」に格上げする
                // （Unity と同じ挙動。以後この場で編集して「適用」で元へ戻せる）。
                std::string rel = fs::relative(file, fs::path(PathResolver::AssetsDir()), ec)
                                      .generic_string();
                if (ec) rel = file.filename().string();
                reg.emplace_or_replace<PrefabLink>(root, PrefabLink{rel});

                m_editorCtx->Notify(ui::ToastKind::Success, "プレハブを作成しました: " + file.filename().string());
                Logger::Info("Prefab created: {}", file.string());
            }
        }
    }

    // プレハブのリンク操作（適用 / 元に戻す / 他インスタンスへ伝播）。
    // Revert はエンティティを作り直すので、他の pending* と同じくフレーム境界で実行する。
    if (m_engineMode == EngineMode::Editor && m_scene)
    {
        auto& reg = m_scene->GetRegistry();
        const std::string assets = PathResolver::AssetsDir();

        for (entt::entity e : m_editorCtx->pendingPrefabApply)
        {
            if (!reg.valid(e)) continue;
            // 適用は他インスタンスへの伝播まで含む（各インスタンスの手直しは 3-way マージで残る）。
            // 伝播は元に戻せないので Undo 履歴は汚さず、件数をログへ残して何が起きたか追えるようにする。
            int propagated = 0;
            if (SceneSerializer::ApplyPrefabInstance(*m_scene, e, assets, &propagated))
            {
                m_editorCtx->Notify(ui::ToastKind::Success,
                    "プレハブへ適用しました（他 " + std::to_string(propagated) + " インスタンスへ反映）");
                Logger::Info("Prefab applied: {} (他 {} インスタンスへ反映)",
                             reg.get<PrefabLink>(e).sourcePath, propagated);
            }
        }
        m_editorCtx->pendingPrefabApply.clear();

        for (entt::entity e : m_editorCtx->pendingPrefabRevert)
        {
            if (!reg.valid(e) || !reg.all_of<PrefabLink>(e)) continue;

            // Undo 用に「戻す前の姿」と外部親を捕まえてから作り直す
            const std::string before = SceneSerializer::SnapshotSubtree(*m_scene, e, assets);
            const entt::entity extParent =
                reg.all_of<Transform>(e) ? reg.get<Transform>(e).parent : entt::null;

            const entt::entity newRoot = SceneSerializer::RevertPrefabInstance(*m_scene, e, assets);
            if (newRoot == entt::null) continue;

            // 新サブツリーの全エンティティを集める（コマンドが Undo 時に消す対象）
            std::vector<entt::entity> after{newRoot};
            for (size_t head = 0; head < after.size(); ++head)
                for (auto [child, tf] : reg.view<const Transform>().each())
                    if (tf.parent == after[head]
                        && std::find(after.begin(), after.end(), child) == after.end())
                        after.push_back(child);

            m_editorCtx->undoSystem.PushCommand(std::make_unique<PrefabRevertCommand>(
                m_scene.get(), assets, before, after, extParent));
            m_editorCtx->Select(newRoot);   // 元の ID は消えたので選択を張り替える
        }
        m_editorCtx->pendingPrefabRevert.clear();

        for (entt::entity e : m_editorCtx->pendingPrefabPropagate)
        {
            if (!reg.valid(e) || !reg.all_of<PrefabLink>(e)) continue;
            const std::string src = reg.get<PrefabLink>(e).sourcePath;
            // 伝播は元に戻せない（多数のサブツリーを作り直すため）。Undo 履歴は汚さず、
            // 代わりに件数をログへ残して何が起きたか追えるようにする。
            const int n = SceneSerializer::RefreshPrefabInstances(*m_scene, src, assets, e);
            Logger::Info("Prefab propagated to {} instance(s): {}", n, src);
            m_editorCtx->Notify(ui::ToastKind::Success, "プレハブの変更を " + std::to_string(n) + " インスタンスへ反映しました");
        }
        m_editorCtx->pendingPrefabPropagate.clear();
    }

    // ファイルメニュー「プロジェクトを閉じる」→ ランチャーに戻す。
    // 「ランチャーに戻る」ボタン（RenderProjectWindow）と同じ遷移＝ファイル削除等は一切不要。
    if (m_editorCtx->pendingCloseProject)
    {
        // ランチャーへ戻ると EditorLayer も TerrainPanel も呼ばれなくなる＝確認モーダルを
        // 出す場所が無くなる。だから m_showLauncher を立てる「前」に必ず聞く。
        bool cancelled = false;
        // ツール窓の未保存の編集も確認に含める（ランチャーへ戻ると窓は開き直せない / 次のプロジェクトでパスが食い違う）。
        if (ConfirmDiscardScene(cancelled, /*includeTools=*/true))
        {
            m_editorCtx->pendingCloseProject = false;
            ResetToolDocsForProjectChange(/*discardContent=*/true);   // 答えが出た（保存 / 破棄 / 未保存なし）。前のプロジェクトのパスを残さない
            RequestProjectThumbnail(/*force*/ true);   // 閉じる直前の絵をカードに残す（撮るのは次の Update）
            m_showLauncher = true;
        }
        else if (cancelled)
        {
            m_editorCtx->pendingCloseProject = false;
        }
    }

    // Project 窓から選んだ別プロジェクトへの切り替え。未保存のシーンは捨てる前に必ず確認する
    // （BeginProjectLoad は今のシーンを破棄して読み込み画面へ移る）。モーダル表示中は次フレームへ持ち越す。
    if (Sub<ProjectState>().pendingProjectSwitch.active)
    {
        // 確認を待つ間に状況が変わることがある（MCP が読み込みを始めた・Play が始まった・ビルドが始まった）。
        // BeginProjectLoad は今のシーンを破棄して読み込み画面へ移るので、確認に答えさせる前にも、実行の直前にも
        // 見直す。満たさなければ、保存も破棄もさせずに切り替えごと取りやめる（二重の読み込みで読み込みが取りこぼされない）。
        launcher::SwitchState swState;
        swState.editorMode      = m_engineMode == EngineMode::Editor;
        swState.loading         = m_loading;
        swState.sceneLoadJob    = static_cast<bool>(Sub<LoadingState>().sceneLoadJob);
        swState.mcpLoadReply    = Sub<McpIoState>().loadReply.client != 0;
        swState.pendingLoadPath = !m_editorCtx->pendingLoadPath.empty();
        swState.buildRunning    = IsBuildRunning();
        const char* abortWhy = launcher::SwitchAbortReason(swState);
        if (abortWhy)
        {
            Sub<ProjectState>().pendingProjectSwitch = {};
            // この切り替えのために開いていた確認モーダルがあれば閉じる（ほかの要求が使っているときは触らない）。
            if (m_editorCtx->showUnsavedConfirm && !m_editorCtx->pendingCloseProject && m_editorCtx->pendingLoadPath.empty())
            {
                m_editorCtx->showUnsavedConfirm = false;
                m_editorCtx->unsavedChoice      = EditorContext::UnsavedChoice::None;
                m_editorCtx->pendingDiscard     = {};
            }
            Logger::Warn("プロジェクトの切り替えを取りやめました（{}）", abortWhy);
            m_editorCtx->Notify(ui::ToastKind::Warn, std::string("プロジェクトの切り替えを取りやめました（") + abortWhy + "）", 8.0f);
        }
        else
        {
            bool cancelled = false;
            // ツール窓の未保存の編集も確認に含める。
            if (ConfirmDiscardScene(cancelled, /*includeTools=*/true))
            {
                const PendingProjectSwitch sw = std::move(Sub<ProjectState>().pendingProjectSwitch);
                Sub<ProjectState>().pendingProjectSwitch = {};
                ResetToolDocsForProjectChange(/*discardContent=*/true);   // 答えが出た。前のプロジェクトのパスを残さない
                BeginProjectLoad(sw.info, sw.isNew);
            }
            else if (cancelled)
            {
                Sub<ProjectState>().pendingProjectSwitch = {};
            }
        }
    }

    // Undo/Redo（エンティティ復元がモデル再ロードを伴うため cmdList 有効時に実行）
    if ((m_editorCtx->pendingUndo || m_editorCtx->pendingRedo)
        && m_engineMode == EngineMode::Editor)
    {
        m_scene->Initialize(m_resourceManager.get(), m_graphicsDevice.get(),
                            m_srvHeap.get(), nativeCmdList);
        // 人の Ctrl+Z / Ctrl+Y。AI のトランザクションが開いていたら確定扱いで閉じてから戻す
        // （閉じないと、人の Ctrl+Z が画面に見えている AI の変更を飛ばしてその下を戻してしまう）。
        McpUndoAutoClose("human_undo");
        if (m_editorCtx->pendingUndo) m_editorCtx->undoSystem.Undo();
        if (m_editorCtx->pendingRedo) m_editorCtx->undoSystem.Redo();
        m_editorCtx->pendingUndo = false;
        m_editorCtx->pendingRedo = false;
    }

    // エンティティ複製（Ctrl+D / 右クリック複製。全コンポーネントのディープコピー）
    if (!m_editorCtx->pendingDuplications.empty() && m_engineMode == EngineMode::Editor)
    {
        auto sources = std::move(m_editorCtx->pendingDuplications);
        m_editorCtx->pendingDuplications.clear();

        m_scene->Initialize(m_resourceManager.get(), m_graphicsDevice.get(),
                            m_srvHeap.get(), nativeCmdList);

        m_editorCtx->ClearSelection();
        // 削除と同じ理由で 1 エントリに束ねる（5 個複製したら Ctrl+Z 1 回で 5 個消える）。
        auto dupBatch = std::make_unique<CompositeCommand>("Duplicate");
        for (auto src : SceneSerializer::TopmostRoots(*m_scene, sources))
        {
            std::vector<entt::entity> all;
            entt::entity copy = SceneSerializer::DuplicateSubtree(
                *m_scene, src, PathResolver::AssetsDir(), &all);
            if (copy == entt::null) continue;

            m_editorCtx->AddToSelection(copy);
            dupBatch->Add(
                std::make_unique<SpawnPrefabCommand>(
                    m_scene.get(), PathResolver::AssetsDir(), std::move(all)));
            Logger::Info("Duplicated entity: {}",
                         m_scene->GetRegistry().get<NameTag>(copy).name);
        }
        if (!dupBatch->Empty())
            m_editorCtx->undoSystem.PushCommand(std::move(dupBatch));
    }

    // Deferred: MCP entity deletion（サブツリー削除後に deletedCount を遅延応答で返す）。
    // ★エディタUIブランチの中ではなく Render トップレベルに置く(mcpDuplications と同格)。
    //   ランチャー表示中でも drain され、MCP の delete_entity が未応答ハングしない。
    if (!m_editorCtx->mcpDeletions.empty() && m_engineMode == EngineMode::Editor)
    {
        auto dels = std::move(m_editorCtx->mcpDeletions);
        m_editorCtx->mcpDeletions.clear();
        auto& reg = m_scene->GetRegistry();
        for (auto& d : dels)
        {
            McpUndoRouter::CallScope undoScope(m_editorCtx->mcpUndo, d.mcp.client != 0,
                                               d.mcp.method, McpNowSec());
            const entt::entity root = d.entity;
            if (!reg.valid(root))
            {
                // 既に(先行サブツリー等で)削除済み。冪等に成功扱い(deletedCount=0)。
                CompleteMcp(Sub<McpIoState>().bridge.get(), d.mcp,
                    nlohmann::json{{"deletedEntityId", static_cast<u32>(root)},
                                   {"deletedCount", 0}, {"sceneGeneration", m_sceneGeneration}});
                continue;
            }
            // サブツリー収集（親→子の順。BFS）— 既存削除ブロックと同手順。
            std::vector<entt::entity> subtree{root};
            for (size_t i = 0; i < subtree.size(); ++i)
                for (auto [c, t] : reg.view<const Transform>().each())
                    if (t.parent == subtree[i]) subtree.push_back(c);

            std::vector<DeletedEntityRecord> records;
            records.reserve(subtree.size());
            entt::entity externalParent = reg.all_of<Transform>(root)
                ? reg.get<Transform>(root).parent : entt::null;
            for (auto e : subtree)
            {
                DeletedEntityRecord rec;
                rec.snapshot = SceneSerializer::SnapshotEntity(*m_scene, e, PathResolver::AssetsDir());
                if (reg.all_of<Transform>(e))
                {
                    auto parent = reg.get<Transform>(e).parent;
                    auto it = std::find(subtree.begin(), subtree.end(), parent);
                    if (it != subtree.end())
                        rec.parentLocalIndex = static_cast<int>(it - subtree.begin());
                }
                records.push_back(std::move(rec));
            }
            const int deletedCount = static_cast<int>(subtree.size());
            m_editorCtx->undoSystem.PushCommand(
                std::make_unique<DeleteEntityCommand>(
                    m_scene.get(), PathResolver::AssetsDir(),
                    std::move(records), subtree, externalParent));
            for (auto it = subtree.rbegin(); it != subtree.rend(); ++it)
                if (reg.valid(*it)) m_scene->Remove(Entity(*it, &reg));

            CompleteMcp(Sub<McpIoState>().bridge.get(), d.mcp,
                nlohmann::json{{"deletedEntityId", static_cast<u32>(root)},
                               {"deletedCount", deletedCount},
                               {"sceneGeneration", m_sceneGeneration}});
        }
        // 削除で無効になった選択をクリーンアップ
        auto& sel = m_editorCtx->selectedEntities;
        sel.erase(std::remove_if(sel.begin(), sel.end(),
                  [&](entt::entity e) { return !reg.valid(e); }), sel.end());
        if (m_editorCtx->selectedEntity != entt::null && !reg.valid(m_editorCtx->selectedEntity))
            m_editorCtx->selectedEntity = sel.empty() ? entt::null : sel.back();
    }

    // Deferred: MCP entity duplication（複製先 entityId を遅延応答で返す）
    if (!m_editorCtx->mcpDuplications.empty() && m_engineMode == EngineMode::Editor)
    {
        auto dups = std::move(m_editorCtx->mcpDuplications);
        m_editorCtx->mcpDuplications.clear();

        m_scene->Initialize(m_resourceManager.get(), m_graphicsDevice.get(),
                            m_srvHeap.get(), nativeCmdList);
        auto& reg = m_scene->GetRegistry();
        for (auto& d : dups)
        {
            McpUndoRouter::CallScope undoScope(m_editorCtx->mcpUndo, d.mcp.client != 0,
                                               d.mcp.method, McpNowSec());
            if (!reg.valid(d.entity))
            {
                FailMcp(Sub<McpIoState>().bridge.get(), d.mcp, McpErr::NotFound, "source entity no longer valid");
                continue;
            }
            std::vector<entt::entity> all;
            entt::entity copy = SceneSerializer::DuplicateSubtree(*m_scene, d.entity, PathResolver::AssetsDir(), &all);
            if (copy == entt::null)
            {
                FailMcp(Sub<McpIoState>().bridge.get(), d.mcp, McpErr::Internal, "duplicate failed");
                continue;
            }
            m_editorCtx->undoSystem.PushCommand(
                std::make_unique<SpawnPrefabCommand>(m_scene.get(), PathResolver::AssetsDir(), std::move(all)));
            std::string nm = reg.all_of<NameTag>(copy) ? reg.get<NameTag>(copy).name : std::string();
            Logger::Info("Duplicated entity (MCP): {}", nm);
            CompleteMcp(Sub<McpIoState>().bridge.get(), d.mcp,
                nlohmann::json{{"entityId", static_cast<u32>(copy)}, {"name", nm},
                               {"sceneGeneration", m_sceneGeneration}});
        }
    }

    // エンティティペースト（Ctrl+V。コピー時の JSON スナップショットから生成）
    if (!m_editorCtx->pendingPastes.empty() && m_engineMode == EngineMode::Editor)
    {
        auto pastes = std::move(m_editorCtx->pendingPastes);
        m_editorCtx->pendingPastes.clear();

        m_scene->Initialize(m_resourceManager.get(), m_graphicsDevice.get(),
                            m_srvHeap.get(), nativeCmdList);

        m_editorCtx->ClearSelection();
        // ★ルートごとに PushCommand していたので、5 個コピーして Ctrl+V すると Undo が
        //   5 エントリになり、Ctrl+Z 1 回では 1 個しか消えなかった。
        //   削除と複製は既に CompositeCommand で束ねてある（同じ指摘で直した箇所）。
        auto pasteBatch = std::make_unique<CompositeCommand>("Paste");
        for (const auto& snap : pastes)
        {
            std::vector<entt::entity> all;
            entt::entity e = SceneSerializer::InstantiateSubtree(
                *m_scene, snap, PathResolver::AssetsDir(), &all);
            if (e == entt::null) continue;

            auto& reg = m_scene->GetRegistry();
            // 元と重ならないよう root だけ少しずらして配置（子孫は相対のまま追従）
            if (reg.all_of<Transform>(e))
                reg.get<Transform>(e).position.x += 1.0f;

            m_editorCtx->AddToSelection(e);
            pasteBatch->Add(std::make_unique<SpawnPrefabCommand>(
                m_scene.get(), PathResolver::AssetsDir(), std::move(all)));
            Logger::Info("Pasted entity: {}", reg.get<NameTag>(e).name);
        }
        if (!pasteBatch->Empty())
            m_editorCtx->undoSystem.PushCommand(std::move(pasteBatch));
    }

    // スクリプトアタッチ遅延処理
    if (!m_editorCtx->pendingScriptAttachments.empty())
    {
        auto attachments = std::move(m_editorCtx->pendingScriptAttachments);
        m_editorCtx->pendingScriptAttachments.clear();

        char dbgBuf[128];
        snprintf(dbgBuf, sizeof(dbgBuf),
            "[PendingScriptAttachments] processing %zu\n", attachments.size());
        DebugOutA(dbgBuf);

        auto& reg = m_scene->GetRegistry();
        for (const auto& req : attachments)
        {
            if (!m_scriptEngine) break;
            if (!reg.valid(req.entity))
            {
                DebugOutA("[PendingScriptAttachments] SKIP invalid entity\n");
                continue;
            }

            // Undo 用に現状を保存
            bool        hadBefore  = reg.all_of<LuaScript>(req.entity);
            std::string oldPath;
            bool        oldEnabled = true;
            // ★props も退避する。無いと「別スクリプトへ差し替え → Undo」でパスは戻るのに
            //   エンティティ個別に詰めた公開プロパティが全部消える（シーン JSON に載る値）。
            std::vector<ScriptProp> oldProps;
            if (hadBefore)
            {
                const auto& cur = reg.get<LuaScript>(req.entity);
                oldPath    = cur.scriptPath;
                oldEnabled = cur.enabled;
                oldProps   = cur.props;
            }

            m_scriptEngine->AttachScriptToEntity(req.entity, req.scriptPath);

            auto attachCmd = std::make_unique<AttachScriptCommand>(
                &reg, req.entity,
                hadBefore, oldPath, oldEnabled,
                req.scriptPath);
            attachCmd->SetOldProps(std::move(oldProps));
            m_editorCtx->undoSystem.PushCommand(std::move(attachCmd));
        }
    }

    // モデル差し替え 遅延処理（Inspector の MeshRenderer へのD&D/コンボ選択）。
    // モデルロードを伴うため cmdList 有効なフレーム境界で SwapEntityModel を実行する。
    // ★以前は `&& m_engineMode == EngineMode::Editor` を条件に含めていたので、
    //   Play 中に積まれた要求が**キューに溜まったまま**になっていた。Inspector は Play 中も
    //   描かれるのでコンボや D&D は普通に push できる。そして Stop はシーンを丸ごと作り直して
    //   entity id を全部振り直すため、溜まっていた要求は Stop 後に
    //   **まったく別のエンティティ**へ着弾する（reg.valid() は再生成後の別 entity でも真）。
    //   Play 中の分は溜めずにここで捨て、理由を画面に出す。
    if (!m_editorCtx->pendingModelSwaps.empty() && m_engineMode != EngineMode::Editor)
    {
        Logger::Warn("Play 中のモデル差し替えは適用しません（{} 件を破棄）。"
                     "Stop してからやり直してください",
                     m_editorCtx->pendingModelSwaps.size());
        m_editorCtx->pendingModelSwaps.clear();
        m_editorCtx->errorMessage = "Play 中はモデルを差し替えられません（Stop してください）";
        m_editorCtx->errorFlash   = 3.0f;
    }
    if (!m_editorCtx->pendingModelSwaps.empty() && m_engineMode == EngineMode::Editor)
    {
        auto swaps = std::move(m_editorCtx->pendingModelSwaps);
        m_editorCtx->pendingModelSwaps.clear();

        m_scene->Initialize(m_resourceManager.get(), m_graphicsDevice.get(),
                            m_srvHeap.get(), nativeCmdList);
        auto& reg = m_scene->GetRegistry();
        for (const auto& req : swaps)
        {
            if (!reg.valid(req.entity) || !reg.all_of<MeshRenderer>(req.entity))
                continue;

            const std::string oldPath = reg.get<MeshRenderer>(req.entity).modelPath;
            const bool wasSelected = m_editorCtx->IsSelected(req.entity);

            entt::entity ne = SceneSerializer::SwapEntityModel(
                *m_scene, req.entity, req.newModelPath, PathResolver::AssetsDir());
            if (ne == entt::null)
            {
                m_editorCtx->errorMessage = "モデル差し替え失敗: " + req.newModelPath;
                m_editorCtx->errorFlash = 3.0f;
                continue;
            }

            if (wasSelected)
                m_editorCtx->Select(ne);
            m_editorCtx->undoSystem.PushCommand(std::make_unique<ModelSwapCommand>(
                m_scene.get(), PathResolver::AssetsDir(), ne,
                oldPath, req.newModelPath));
            Logger::Info("モデル差し替え: {} -> {}", oldPath, req.newModelPath);
        }
        // 差し替えで無効になった選択をクリーンアップ
        auto& sel = m_editorCtx->selectedEntities;
        sel.erase(std::remove_if(sel.begin(), sel.end(),
                  [&](entt::entity e) { return !reg.valid(e); }), sel.end());
        if (m_editorCtx->selectedEntity != entt::null && !reg.valid(m_editorCtx->selectedEntity))
            m_editorCtx->selectedEntity = sel.empty() ? entt::null : sel.back();
    }

    // マテリアルテクスチャD&D割当 遅延処理（アセットブラウザ→SceneView/Inspector）
    if (!m_editorCtx->pendingMaterialTextureDrops.empty())
    {
        auto drops = std::move(m_editorCtx->pendingMaterialTextureDrops);
        m_editorCtx->pendingMaterialTextureDrops.clear();

        auto& reg = m_scene->GetRegistry();
        std::string base = std::filesystem::path(PathResolver::AssetsDir()).lexically_normal().string();
        std::replace(base.begin(), base.end(), '\\', '/');

        for (const auto& req : drops)
        {
            if (!reg.valid(req.entity) || !reg.all_of<MeshRenderer>(req.entity))
                continue;

            // 絶対パス → assets 相対パスへ正規化(HierarchyPanel のスクリプトD&Dと同じ手順)
            std::string abs = std::filesystem::path(req.texturePath).lexically_normal().string();
            std::replace(abs.begin(), abs.end(), '\\', '/');
            std::string rel = (abs.rfind(base, 0) == 0) ? abs.substr(base.size()) : abs;

            auto& mr = reg.get<MeshRenderer>(req.entity);
            MeshRenderer before = mr;   // Undo 用スナップショット(値コピー、生ポインタは共有でOK)
            switch (req.slot)
            {
                case MaterialTextureSlot::Albedo:
                    MeshRenderer::SetOverride(mr.overrideAlbedoTexture, req.submeshIndex, rel);
                    break;
                case MaterialTextureSlot::Normal:
                    MeshRenderer::SetOverride(mr.overrideNormalTexture, req.submeshIndex, rel);
                    break;
                case MaterialTextureSlot::MetalRoughness:
                    MeshRenderer::SetOverride(mr.overrideMetalRoughnessTexture, req.submeshIndex, rel);
                    break;
                case MaterialTextureSlot::Emissive:
                    MeshRenderer::SetOverride(mr.overrideEmissiveTexture, req.submeshIndex, rel);
                    break;
            }
            ReleaseDefaultPrimitiveTint(mr);
            m_editorCtx->undoSystem.PushCommand(std::make_unique<ComponentEditCommand<MeshRenderer>>(
                &reg, req.entity, before, mr, "Material Texture"));

            // キャッシュは消さない（EnsureMaterialOverrideSrv がパス不一致を検知して同じ
            // blockStart 上へ CreateSRV し直す。erase すると AllocateBlock が再度走り
            // 前のブロックを解放しないまま SRV ヒープを浪費するので避ける）。

            Logger::Info("マテリアルテクスチャ割当: entity={} submesh={} slot={} -> {}",
                static_cast<u32>(req.entity), req.submeshIndex, static_cast<int>(req.slot), rel);
        }
    }

    // MCP の undo / redo / transaction_commit / transaction_rollback。生成・削除・複製の
    // 遅延処理より後に置く（同じバッチで先に受けた生成が積む Undo まで含めて判定・確定するため）。
    ProcessMcpUndoRequests(nativeCmdList);

    // サムネイルテクスチャのロード（描画コマンドの前に実行）
    m_editorLayer->LoadPendingThumbnails(nativeCmdList);
    PumpGitUiImages(nativeCmdList);   // Git 差分窓の画像
    if (m_materialLibraryPanel)
        m_materialLibraryPanel->LoadPendingThumbnails(nativeCmdList);

    // モデルサムネイルのオフスクリーンレンダリング
    m_thumbRenderer->RenderPending(nativeCmdList, m_swapChain->GetCurrentBackBufferIndex());

    // マテリアル球体サムネイルのオフスクリーンレンダリング(アセットブラウザの .dxmat 表示用)。
    // ModelThumbnailRenderer と同様、後段のパスが自分でRT/ビューポートを設定するのでここで戻す必要はない。
    if (m_materialEditorPanel)
        m_materialEditorPanel->GetPreviewRenderer().RenderPendingThumbnails(*m_commandList);
}

} // namespace dx12e
