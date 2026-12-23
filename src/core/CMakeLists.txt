find_package(imgui CONFIG REQUIRED)

# 配布アセット暗号鍵（ビルド毎にランダム生成、gitignore）。無ければ即エラー。
if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/generated/AssetKey.h")
    message(FATAL_ERROR
        "src/core/generated/AssetKey.h is missing. "
        "Run: powershell -ExecutionPolicy Bypass -File tools/gen_asset_key.ps1 "
        "(build_debug.bat / build_release.bat do this automatically).")
endif()

add_library(Core STATIC
    Version.cpp
    sub/SubsystemSet.cpp             # R4: サブシステムの入れ物（Subsystems.inc を展開。SubsystemSet.h を include するのはこの 1 本だけ）
    SceneBackup.cpp                 # シーンの世代つきバックアップ（.dx12/backups/）。tests/scene_backup_test.cpp
    AtomicFile.cpp                   # 原子的な書き込み（一時ファイル→flush→検証→置き換え）。ユーザーデータを書く全経路が使う。tests/atomic_file_test.cpp
    LuaDefsInstaller.cpp             # Lua の型定義（tools/lua-defs）を .dx12/lua-defs と .luarc.json へ配置。tests/lua_defs_install_test.cpp
    LuaDefsLocate.cpp                # エンジン側の tools/lua-defs の場所を探す（PathResolver 依存。テストには入れない）
    # Application の実装は 1 ファイル 18k 行のゴッドファイルだったので、クラス定義
    # (Application.h) を一切変えずにテーマ別 TU へ分割してある。担当を分けて同時に
    # 触れるようにするのが目的なので、新しい実装は該当テーマのファイルへ足すこと。
    # 分割の全体像と共有ヘルパは ApplicationInternal.h を参照。
    Application.cpp                 # ctor / Initialize / Run / Update / Shutdown
    ApplicationInternal.cpp         # 複数 TU 共有ヘルパのうち本文が大きいもの
    ApplicationPipeline.cpp         # PSO 再生成 / レンダー解像度 / PSO・SRV キャッシュ
    ApplicationRender.cpp           # Render() / RenderView() と、フレームの入口・出口（R5: 下の 9 本へ関数単位で逐語に分割した。ApplicationRenderInternal.h が共有）
    ApplicationFrameCommands.cpp    # R5: フレーム境界のコマンド実行（ProcessFrameBoundaryCommands）
    ApplicationPrepareFrame.cpp     # R5: フレームの準備（PrepareFrame）
    ApplicationDrawList.cpp         # R5: 描画リストの構築（BuildDrawList）と遮蔽カリングの状態 JSON
    ApplicationShadowPasses.cpp     # R5: 影と深度のパス（RenderDepthOnlyScene / ComputeCascades）
    ApplicationScenePass.cpp        # R5: シーンの本パス（RenderSceneMeshes / DrawWorldSprites）
    ApplicationPostChain.cpp        # R5: ポストチェーン（RenderPostChain）
    ApplicationFrameConstants.cpp   # R5: フレーム定数・ライト・デカールの収集
    ApplicationImGuiFrame.cpp       # R5: エディタ UI の描画（RenderImGuiFrame）
    ApplicationProbeCapture.cpp     # R5: 反射プローブの撮影・カメラ RT・分割ビュー
    ApplicationPostWindows.cpp      # ポストプロセス / Skybox / SSAO / SSR / Fog の設定窓（pg:: 2 カラム。フェーズ 1b）
    ApplicationScene.cpp            # シーンロード / Play⇔Editor 遷移 / 永続化
    ApplicationLoadingOverlay.cpp   # ロード演出（LoadingOverlay）の配線（Attach / viewport / loading.json / Lua の表）
    ApplicationSceneSwitchProfile.cpp   # 段 0: シーン切替の計測（要求の検出・自動切替・MCP scene_switch_profile・JSON 化）
    ApplicationProject.cpp          # プロジェクト / バージョン管理 / ゲームビルド
    ApplicationBuild.cpp            # ゲームビルド本体と裏ジョブ（進捗・キャンセル。ワーカーは BuildInput だけ読む）
    ApplicationVg.cpp               # 仮想ジオメトリ P2: インスタンス収集 + GPU カリング呼び出し + 統計（既定 OFF）
    ApplicationDynamicResolution.cpp   # 動的解像度（DRS）: 開始時の準備 / 段階の適用 / GPU 時間の受け渡し / 設定と状態（既定 OFF なら何もしない）
    ApplicationClouds.cpp           # ボリュメトリッククラウドの Application 側の糊（enabled=false なら何もしない）
    ApplicationAtmosphere.cpp       # 物理ベース大気 A1: 時刻系 / AtmosphereRenderer の遅延確保 / IBL 増分再ベイク / 空・AP の呼び出し（enabled=false なら何もしない）
    ApplicationCameraRt.cpp         # カメラのレンダーターゲット（rt:<name>）: スロットの同期 / 主ビューの後の描画
    ApplicationReflectionProbe.cpp  # 反射プローブ: 台帳の同期 / 6 面の撮影 / b1 への受け渡し（ReflectionProbe が無ければ何もしない）
    ApplicationWater.cpp            # 水面 W1: WaterRenderer の遅延確保 / フレーム開始 / 統計（WaterBody が無ければ何もしない）
    ApplicationFoliage.cpp          # 植生 F1: FoliageSystem の遅延確保 / GPU カリング呼び出し / 描画呼び出し / 統計（FoliageLayer が無ければ何もしない）
    ApplicationInstanceGpu.cpp      # GPU 駆動のインスタンス群（4-3）: 群の GPU 経路 / 描画パスの呼び出し / 統計（しきい値 0 なら何もしない）
    ApplicationOffscreenShot.cpp    # Q2(校正): ライティング単位の切替 / 任意解像度のオフスクリーン撮影 / 線形 HDR スクショの進行
    ApplicationSamples.cpp           # 同梱サンプルプロジェクト（ArduinoLab ほか）の初回コピー
    ApplicationPathTracer.cpp       # DXR パストレーサー(リファレンスレンダー): スナップショット + ジョブ + 出力（既定 OFF・遅延確保）
    ApplicationSequencer.cpp        # シーケンサー S1b: ホストの生成・フレーム更新・アクティブカメラ(カット)の選択
    SequencerBinding.cpp            # シーケンサー S1b: バインディング解決(guid → 階層パス → 名前)
    SequencerApply.cpp              # シーケンサー S1b: 適用層(Transform / プロパティ / ポスト・DoF / シェイク)+ PreAnimatedState
    SequencerHost.cpp               # シーケンサー S1b: 文書・エディタの非破壊スクラブ・Play の再生(Application 非依存)
    mcp/ApplicationMcp.cpp          # ディスパッチ表の土台 + スクショ / 読み戻し / 診断
    mcp/ApplicationMcpEntity.cpp
    mcp/ApplicationMcpEditor.cpp
    mcp/ApplicationMcpRender.cpp
    mcp/ApplicationMcpTooling.cpp
    mcp/ApplicationMcpAsset.cpp
    mcp/ApplicationMcpTerrain.cpp
    mcp/ApplicationMcpLighting.cpp
    mcp/ApplicationMcpNav.cpp
    mcp/ApplicationMcpGit.cpp
    mcp/ApplicationMcpGitOps.cpp
    mcp/ApplicationMcpValidate.cpp   # 配置検査（埋まり / ちらつき / 二重 / 当たり無し）
    mcp/ApplicationMcpPerceive.cpp   # 知覚層（dx12_perceive: プレイヤーの目から見た事実を数値で）
    mcp/ApplicationMcpUndo.cpp       # Undo / Redo / トランザクション（MCP の編集を Undo に積む）
    mcp/ApplicationMcpAi.cpp         # ゲーム AI の観測（brain_state）
    mcp/ApplicationMcpPathTracer.cpp # DXR パストレーサー（render_reference / render_reference_status / render_reference_cancel）
    mcp/ApplicationMcpReflectionProbe.cpp  # 反射プローブ（reflection_capture / reflection_probe_stats）
    mcp/ApplicationMcpWater.cpp      # 水面 W1（water_apply_preset）
    mcp/ApplicationMcpSceneBackup.cpp   # シーンの世代つきバックアップ（scene_backups）
    mcp/ApplicationMcpLaneA.cpp         # W05-01b: レーン別の MCP 登録口（中身は各レーン。D は予備）
    mcp/ApplicationMcpLaneB.cpp
    mcp/ApplicationMcpLaneC.cpp
    mcp/ApplicationMcpLaneD.cpp
    mcp/ApplicationMcpInstanceGroup.cpp   # インスタンス群（instance_group）
    mcp/ApplicationMcpPhysics.cpp         # 物理のレイヤーと空間クエリ（physics_query / physics_layers / set_entity_layer）
    mcp/ApplicationMcpInputActions.cpp    # 入力アクション（input_actions）
    mcp/ApplicationMcpFoliage.cpp    # 植生 F1（foliage_scatter / foliage_paint / foliage_stats / set_wind ほか）
    mcp/ApplicationMcpImGui.cpp      # 仮想入力モード（AI が OS の入力を奪わずエディタ UI を操作: dx12_imgui_*）
    mcp/ApplicationMcpEditorUi.cpp   # M7: エディタ操作の全面公開（editor_command_list / run / editor_state / editor_notify / editor_select）
    mcp/McpContext.cpp               # R4 段 7: McpContext の本体（McpRegistrar 経由で Application の private を読む）
    mcp/McpUndoTrack.cpp            # MCP の編集の値スナップショット（McpUndo().Track<T>）
    mcp/ApplicationMcpAudio.cpp      # 音の観測（audio_state）
    mcp/ApplicationMcpSequence.cpp   # シーケンサー(sequence_list / load / save / get / eval / scrub / play / stop / apply_op)
    mcp/ApplicationMcpMatGraph.cpp   # マテリアルグラフ G2b(material_graph_get / edit / validate / compile / status / graphize / set_param / apply / nodes)
    mcp/ApplicationMcpHardware.cpp   # 物理ハードウェア連携（hw_list_ports / hw_status / hw_connect / hw_read / hw_write / hw_simulate / hw_calibrate / hw_flash ほか。docs/HARDWARE.md）
    mcp/ApplicationMcpManifest.cpp   # マニフェスト（method ごとのメタ情報）と引数の中央検査（データ表は ApplicationMcpManifestData.inc）
    Window.cpp
    LoadMark.cpp                    # 配布ゲームの起動中の読み込み表示（黒地に小さな点。GDI のスレッド）
    SplashScreen.cpp                # 起動画面の窓 + スレッド + API（D2D 描画 / GDI+ 縮退）
    SplashRenderer.cpp              # Direct2D + DirectWrite の描画器（実窓とプレビューが共有）
    SplashAudio.cpp                 # 起動音（winmm waveOut の薄いラッパー。ミキサーは SplashMixer.h）
    SplashCommon.cpp                # 起動画面の共有部品（Tips / 最近のプロジェクト / ビルド日時 / DPI）
    SplashPreview.cpp               # --splash-preview（窓なしで PNG 連番を書く検証用の軽量経路）
    GameKeyArtSplash.cpp            # 配布ゲームのキーアート起動スプラッシュ（自己完結。WIC + Win32。純ロジックは KeyArtSplashLogic.h）
    GameSplashGate.cpp              # 配布ゲームの起動スプラッシュの入口（遅いときだけ出す。キーアート / 題名 + メーターの選択）
    Logger.cpp
    LogRing.cpp
    ErrorLog.cpp
    CrashReport.cpp
    CrashHandler.cpp
    GameClock.cpp
    PlaySession.cpp                 # Play 1 回ぶんの記録（人間の操作を後から読む）
    playlog/PlayRecorder.cpp        # プレイ記録（.uno/playlogs へ自動保存。docs/DEBUG_TOOLS_DESIGN.md。純ロジックは PlaylogLogic.h / PlaylogSig.h）
    ApplicationPlaylog.cpp          # プレイ記録の配線（Play 開始/終了・スナップショット・スクショの読み戻し）
    ApplicationPlayKeep.cpp         # E1: Play 中の変更を残す（記録 / Stop 前後の候補 / 設定に従う）。純ロジックは editor/PlayKeepCore.h
    mcp/ApplicationMcpPlayKeep.cpp  # E1: play_changes（list / apply / discard）
    mcp/ApplicationMcpGameState.cpp # G: game_state（game.state の get / set / list_slots）
    mcp/ApplicationMcpAssetUsage.cpp  # E2: find_asset_users / list_unused_assets（判定は editor/AssetUsageLogic.h）
    mcp/ApplicationMcpVerify.cpp    # V1: verify_scene（静的な検査。純ロジックは core/mcp/McpVerifyScene.h）
    mcp/ApplicationMcpPlaylog.cpp   # playlog_current / playlog_bookmark / playlog_list / playlog_set_status
    PathResolver.cpp
    Updater.cpp
    UpdateWindow.cpp                # 更新の案内・進捗窓（起動画面と同じ Direct2D。MessageBox を使わない）と --preview-update-ui
    UpdateApply.cpp                 # 更新の適用（置き換え計画・旧版の退避・上書き/巻き戻しバッチの生成）。tests/update_apply_test.cpp。純ロジックは UpdateIntegrity.h（tests/update_integrity_test.cpp）
    UpdateFetch.cpp                 # 更新ファイルの取得（WinHTTP の Range・並列接続・再開・差分の取得）。純ロジックは UpdateDelta
    UpdateDelta.cpp                 # 差分更新・分割ダウンロードの純ロジック（sha256 / ファイル一覧 / zip 中央ディレクトリ / Deflate / Range 分割 / 再開）。tests/update_delta_test.cpp
    UpdateLogic.cpp                 # 案内窓の純ロジック（GitHub 本文の整形 / この版を飛ばす / 速度と残り時間）
    ReleaseNotes.cpp                # 更新内容の唯一の正（データは ReleaseNotesData.inc。画面・ランチャー・GitHub 本文）
    Http.cpp
    vfs/Crypto.cpp
    vfs/GameSecret.cpp               # ゲームごとの秘密（PE セクション .unopak 用。.unogs）。tests/vfs_test.cpp
    vfs/Compression.cpp
    vfs/PakWriter.cpp
    vfs/PakArchive.cpp
    vfs/PakInspect.cpp
    vfs/Vfs.cpp
    mcp/McpBridge.cpp
    mcp/McpJournal.cpp               # MCP ファイル書き込みジャーナル（M5。標準ライブラリだけ。tests/mcp_safety_test.cpp が単体検査）
    save/UserData.cpp                # ユーザー領域（%LOCALAPPDATA%/<ゲーム名> / <プロジェクト>/.dx12）
    save/SaveCodec.cpp               # セーブの型付きバイナリ + HMAC（tests/player_files_test.cpp）
    save/PlayerFiles.cpp             # settings.bin / input.bin と旧 JSON からの移行（tests/player_files_test.cpp）
    save/SaveFile.cpp               # セーブファイル 1 本の読み書き（純粋な部分。tests/save_file_test.cpp）
    save/SaveService.cpp             # Lua の save.* の窓口（置き場・プレイ時間）
    loading/LoadingConfig.cpp        # ロード画面の設定（assets/loading.json）の解析・検証・上書き（tests/loading_overlay_test.cpp）
    loading/LoadingOverlay.cpp       # メインが止まっても止まらないロード演出（専用スレッド + DComp + D2D。設計書 §5）
)

target_include_directories(Core
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/..
        ${CMAKE_SOURCE_DIR}/include   # 封印ランタイムの中立公開ヘッダ（engine/...）EventBus 等
)

find_package(spdlog CONFIG REQUIRED)

target_link_libraries(Core
    # Dx12Profiler は Tracy 無効時は空の INTERFACE ターゲット。ここ 1 箇所で
    # 全ライブラリへ伝播する（全部が直接/間接に Core を PUBLIC リンクしているため）。
    PUBLIC spdlog::spdlog Dx12Profiler
           SequencerCore   # シーケンサー(.dxseq)の純ロジック(src/sequencer/)。S1b の SequencerHost / Apply / MCP が使う
    PRIVATE imgui::imgui bcrypt.lib Cabinet.lib ws2_32.lib gdiplus.lib  # gdiplus はスプラッシュの縮退描画用
            # 起動画面: Direct2D + DirectWrite（D3D11 上）/ WIC（PNG ロゴ・プレビュー出力）/ winmm（起動音）
            d2d1.lib d3d11.lib dwrite.lib windowscodecs.lib dxguid.lib winmm.lib ole32.lib shell32.lib
)

target_compile_options(Core PRIVATE ${DX12_COMPILE_OPTIONS})
target_compile_definitions(Core PRIVATE ${DX12_COMPILE_DEFS})

# Application*.cpp は MCP ハンドラ + nlohmann::json のテンプレート実体化が多く、Debug(未最適化)では
# COFF セクション上限(C1128)を超える。/bigobj で回避（Release は最適化で収まるが両構成へ付けて統一）。
target_compile_options(Core PRIVATE /bigobj)

# レーン別の追加ソース（中身は各レーンが書く。OPTIONAL は付けない＝読み忘れを検出するため）
include(${CMAKE_SOURCE_DIR}/cmake/lanes/core_lane_a.cmake)
include(${CMAKE_SOURCE_DIR}/cmake/lanes/core_lane_b.cmake)
include(${CMAKE_SOURCE_DIR}/cmake/lanes/core_lane_c.cmake)
include(${CMAKE_SOURCE_DIR}/cmake/lanes/core_lane_d.cmake)

# --- Core を CoreBase(= Core。テストが使う本体)と CoreApp(Application の実装)に分ける(L3) ---
# static lib の mtime が変わると、それをリンクする exe が全部リンクし直しになる。Application*.cpp は変更が最も多く、
# テスト約 73 本はそれを使わないので、別の lib に分けてテストへ波及させない。
#   Core    … 従来の名前のまま(= CoreBase。CoreBase は別名)。テストと各ライブラリが今までどおりリンクする
#   CoreApp … Application*.cpp と mcp/ApplicationMcp*.cpp(と McpUndoTrack.cpp)。リンクするのは DX12Engine / GameRuntime(と、Application を呼ぶライブラリ)
# ★ソースの並びは動かさない。上の add_library(Core ...) / core_lane_*.cmake の target_sources は従来どおりで、
#   ここで「ファイル名が Application*.cpp / mcp/ApplicationMcp*.cpp」のものを機械的に CoreApp へ移す
#   (レーンが Application 系を Core の一覧へ足しても自動で CoreApp に入る)。
get_target_property(_core_all_sources Core SOURCES)
set(_core_base_sources "")
set(_core_app_sources "")
foreach(_s IN LISTS _core_all_sources)
    # McpUndoTrack.cpp は Application.h を読む(sizeof(Application) の整合検査を引く)ので CoreApp 側
    if(_s MATCHES "(^|/)Application[A-Za-z0-9_]*\.cpp$" OR _s MATCHES "(^|/)McpUndoTrack\.cpp$")
        list(APPEND _core_app_sources "${_s}")
    else()
        list(APPEND _core_base_sources "${_s}")
    endif()
endforeach()
set_target_properties(Core PROPERTIES SOURCES "${_core_base_sources}")
add_library(CoreApp STATIC ${_core_app_sources})
add_library(CoreBase ALIAS Core)
target_link_libraries(CoreApp
    PUBLIC Core
    PRIVATE imgui::imgui bcrypt.lib Cabinet.lib ws2_32.lib gdiplus.lib
            d2d1.lib d3d11.lib dwrite.lib windowscodecs.lib dxguid.lib winmm.lib ole32.lib shell32.lib)
target_compile_options(CoreApp PRIVATE ${DX12_COMPILE_OPTIONS} /bigobj)
target_compile_definitions(CoreApp PRIVATE ${DX12_COMPILE_DEFS})
if(MSVC)
    target_precompile_headers(CoreApp PRIVATE "${CMAKE_SOURCE_DIR}/src/pch.h")
endif()
