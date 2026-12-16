# リファクタリングの移動対応表(REFACTOR_MAP)

ビルド高速化リファクタリング(計画: dx12-scorecard/program/REFACTOR_BUILD_SPEED_PLAN.md)で、巨大ヘッダの中身を別ファイルへ**逐語で**移した対応表。
元のコミットは `release/v3.3.0` の 139cc10c。並行レーンが元のファイルに追加した分は、この表の「移動先」へ寄せる(統合はメインが行う)。
どの移動も、元のヘッダは **傘ヘッダ**として残してあり、従来どおり `#include "ecs/Components.h"` などと書いても動く(中身は全部を include するだけ)。

## R2: src/ecs/Components.h(1,936 行)→ src/ecs/components/<名前>.h

- 前置き(1〜31 行: include と前方宣言)は `ecs/components/ComponentCommon.h` へ。各部品ヘッダがこれを include する。
  `entt` を使う部品(Transform / EntityRefs)は `<entt/entt.hpp>`、`ShadingExt` を使う部品(MeshRenderer)は `renderer/ShadingExt.h` を直接 include する。
- 傘ヘッダ `Components.h` は、元の include(<DirectXMath.h> / entt / core/Types.h / renderer/ShadingExt.h ほか)を保ったまま、下の全部品を include する。
- 部品ヘッダの内容は元の行を逐語で移したもの(分割時に、元の 33〜1935 行の非空行の連結と全部品の本体の非空行の連結が一致することを機械で確かめた)。
- 部品同士の依存は無かった(どの部品も他の部品の型を使っていない)ので、部品ヘッダ同士の include は無い。
- 新しい部品は `ecs/components/<名前>.h` に足し、傘ヘッダへ 1 行足す。使う側は傘でなくその部品だけを include する。

| 元の行範囲(Components.h) | 移動先 | 中身 |
|---|---|---|
| 1〜31 | ecs/components/ComponentCommon.h | include / 前方宣言 |
| 33〜36 | ecs/components/NameTag.h | NameTag |
| 38〜55 | ecs/components/EntityGuid.h | EntityGuid |
| 57〜62 | ecs/components/Tag.h | Tag |
| 64〜82 | ecs/components/EditorMarkers.h | EditorHidden / EditorLocked / PartitionRoot / EditorFolder / kFolder* / EntityDisabled |
| 84〜100 | ecs/components/DataComponent.h | DataValue / DataComponent |
| 102〜131 | ecs/components/Transform.h | Transform / QuaternionToEulerDegrees / ComputeWorldMatrix |
| 133〜176 | ecs/components/EntityRefs.h | RewriteEntityNameRefs / ParseEntityGuidHex / FormatEntityGuidHex / FindEntityByGuid / ResolveEntityRef / PromoteEntityRefsToGuid / ClearInternalEntityRefGuids |
| 178〜380 | ecs/components/MeshRenderer.h | MeshRenderer(+ static_assert) |
| 382〜393 | ecs/components/SkeletalAnimation.h | SkeletalAnimation |
| 395〜433 | ecs/components/AnimatorController.h | AnimatorController |
| 435〜477 | ecs/components/FootIK.h | FootIK |
| 479〜527 | ecs/components/Brain.h | Brain |
| 529〜539 | ecs/components/NodeAnimationComp.h | NodeAnimationComp |
| 541〜552 | ecs/components/GridPlane.h | GridPlane / kEditorGridSize |
| 554〜635 | ecs/components/Terrain.h | kTerrainMeshMarker / Terrain |
| 637〜670 | ecs/components/SculptMesh.h | kSculptMeshMarker / SculptMesh |
| 672〜721 | ecs/components/Lights.h | PointLight / DirectionalLight / SpotLight |
| 723〜752 | ecs/components/CameraComponent.h | CameraProjection / CameraComponent |
| 754〜774 | ecs/components/CameraRenderTarget.h | CameraRenderTarget |
| 776〜823 | ecs/components/Sprite2D.h | Sprite2D |
| 825〜840 | ecs/components/UICanvas.h | UICanvas |
| 842〜879 | ecs/components/UIRect.h | UIRect |
| 881〜938 | ecs/components/UIImage.h | UIImage |
| 940〜982 | ecs/components/UIText.h | UIText |
| 984〜1000 | ecs/components/UIButton.h | UIButton |
| 1002〜1020 | ecs/components/UISlider.h | UISlider |
| 1022〜1036 | ecs/components/UIToggle.h | UIToggle |
| 1038〜1070 | ecs/components/UIScrollView.h | UIScrollView |
| 1072〜1086 | ecs/components/UILayout.h | UILayout |
| 1088〜1128 | ecs/components/UIAnimator.h | UIAnimator |
| 1130〜1184 | ecs/components/UiTween.h | UiTween / UITweenState |
| 1186〜1213 | ecs/components/UIAnimPlayer.h | UIAnimPlayer |
| 1215〜1233 | ecs/components/SpriteAnimator.h | SpriteAnimator |
| 1235〜1244 | ecs/components/PrefabLink.h | PrefabLink |
| 1246〜1266 | ecs/components/AudioSource.h | AudioSource |
| 1268〜1284 | ecs/components/AudioReverbZone.h | AudioReverbZone |
| 1286〜1294 | ecs/components/VirtualGeometry.h | VirtualGeometry |
| 1296〜1356 | ecs/components/FoliageLayer.h | FoliageLayer |
| 1358〜1375 | ecs/components/InstanceGroupComp.h | InstanceGroup(ecs/InstanceGroup.h と区別するため Comp を付けた) |
| 1377〜1437 | ecs/components/WaterBody.h | WaterBody |
| 1439〜1459 | ecs/components/Gimmick.h | GimmickKind / Gimmick |
| 1461〜1505 | ecs/components/RigidBody.h | kInvalidBodyId / MotionType / RigidBody / NewRigidBody |
| 1507〜1541 | ecs/components/Colliders.h | BoxCollider / SphereCollider / CapsuleCollider / ConvexHullCollider / MeshCollider |
| 1543〜1572 | ecs/components/CharacterController.h | CharacterController |
| 1574〜1621 | ecs/components/LuaScript.h | ScriptPropType / ScriptProp / LuaScript |
| 1623〜1752 | ecs/components/ParticleEmitter.h | ParticleLayer / ParticleEmitter |
| 1754〜1766 | ecs/components/TrailRenderer.h | TrailRenderer |
| 1768〜1794 | ecs/components/DecalComponent.h | DecalComponent |
| 1796〜1809 | ecs/components/ReflectionProbe.h | ReflectionProbe |
| 1811〜1893 | ecs/components/Trigger.h | TriggerShape / TriggerWhen / TriggerActionType / TriggerAction / Trigger |
| 1895〜1912 | ecs/components/NetworkIdentity.h | NetworkIdentity |
| 1914〜1934 | ecs/components/NetworkTransform.h | NetworkTransform |

### R2: include の置き換え
- `#include "ecs/Components.h"` を直接書いていた 105 ファイル(.cpp 73 / .h 32)のうち 97 ファイルを、**そのファイルのコード(コメント・文字列を除く)が使う部品のヘッダだけ**へ置き換えた。
  使う部品が 25 種以上ある 8 ファイル(ApplicationInternal.h / ComponentMeta.cpp / HierarchyLogic.h / IconTable.h / InspectorPanel.h / SceneSerializer.cpp / scene_resave_tool.cpp / serialize_roundtrip_test.cpp)は傘ヘッダのまま。
- ヘッダ側(Application.h / Scene.h など)が部品を include しなくなったので、それを経由して部品を使っていた 98 ファイルには、使う部品の include を直接足した。
- `entt::` を使うファイルには `<entt/entt.hpp>` を、`tests/` の置き換えには `ComponentCommon.h`(標準ヘッダ + DirectXMath + Types.h。従来 Components.h が運んでいたもの)を足した。
- 並行レーンへ: 新しいコードは部品ヘッダを直接 include する。従来の `ecs/Components.h` も動く。部品の中身を足す先は、上の表の移動先。

## R3: Scene.h が重いヘッダから取っていた小さな型の分離(逐語)

`scene/Scene.h`(147 TU)は、シーンの設定を値で持つために重いヘッダを丸ごと include していた。設定の型だけを小さなヘッダへ移し、Scene.h はそれだけを include する。
元のヘッダは移した先を include するので、従来の include はそのまま動く。

| 元(139cc10c) | 移動先 | 中身 |
|---|---|---|
| renderer/DdgiVolume.h 38〜80 行 | renderer/DdgiSettings.h | `DdgiSettings` / `GiMode` / `GiSettings`(シーン JSON に保存する設定。GPU クラス `DdgiVolume` は残る) |
| terrain/SculptMesh.h 32〜52 行 | terrain/SculptTypes.h | `SculptBrushType` / `SculptPrimitive`(列挙のみ。`SculptMeshData` / `SculptBrushParams` は残る) |
| renderer/foliage/SceneWind.h 17〜34 行 | renderer/foliage/SceneWindSettings.h | `foliage::SceneWind`(設定の struct のみ。`MakeWindFrame` は SceneWind.h に残る = FoliageMath.h / FoliageTypes.h / HiZMath.h を引くのはこちらだけ) |

- Scene.h の include を `DdgiVolume.h` → `DdgiSettings.h`、`SceneWind.h` → `SceneWindSettings.h`、`SculptMesh.h` → `SculptTypes.h` に変えた。
  これらの重い型(`DdgiVolume` / `SculptMeshData` / `WindFrame` / `foliage::` の型 / HiZMath)を Scene.h 経由で使っていた 11 ファイルには、直接 include を足した。
- 並行レーンへ: `DdgiSettings` / `SculptPrimitive` / `SceneWind` に足す項目は、移動先のファイルへ。
- 見送り: `EditorContext.h` の先頭の型(38〜171 行)・`GraphicsDevice.h`・`ApplicationInternal.h` は、分けても include する側を絞れる材料が無く(`ctx` を丸ごと使う TU がほとんど)、効果が測れないので触っていない。
  `ApplicationInternal.h` は全 Application TU が使う 200 本の include のハブで、R4(docs/REFACTOR_R4_DESIGN.md)で状態をサブシステムへ移さないと縮まない。

## R4: Application の状態をサブシステムへ移す(段 0 = 土台)

設計は `docs/REFACTOR_R4_DESIGN.md`。形は次の 3 つだけ(Application.h に足したのもこれだけ)。

| 何 | どこ |
|---|---|
| 登録表(X マクロ。レーンは自分のブロックへ 4 行足す) | `src/core/sub/Subsystems.inc` |
| 入れ物 `struct SubsystemSet`(各 State を**値メンバ**で持つ。include するのは SubsystemSet.cpp だけ) | `src/core/sub/SubsystemSet.h` |
| deleter / 確保 `MakeSubsystemSet()` / `Application::Sub<State>()` の特殊化の定義 | `src/core/sub/SubsystemSet.cpp` |

- Application.h: `struct SubsystemSet` + `SubsystemSetDeleter` + `MakeSubsystemSet()` の宣言、`m_sub`(unique_ptr)、private の `template <class T> T& Sub() const noexcept`(段 1 で const にした: const メンバ関数からも呼ぶため。unique_ptr と同じ浅い const)、クラスの後ろで Subsystems.inc を展開した特殊化の宣言。State は前方宣言のみ。
- 使う側: `#include "core/sub/PlayState.h"` だけ書いて `Sub<PlayState>().session` のように呼ぶ。可視性は他のメンバと同じ(private。Application のメンバ関数 / `friend AppAccess` / `friend PtHost` から)。public に広げていない。
- `#include` はマクロから出せないので、Subsystems.inc の 1 エントリは 4 行(`#ifdef UNO_SUBSYSTEM_INCLUDES` で include、続けて `SUBSYSTEM(...)`)。SubsystemSet.h が 1 回目に UNO_SUBSYSTEM_INCLUDES を立てて表を読んで State のヘッダを集め、2 回目にメンバを展開する。
- 確保は ctor の初期化子(`m_sub(MakeSubsystemSet())`)。

### 破棄順の表(段 0 時点。R4 でメンバを動かすときはこの表の「元の位置」で `Sub<X>().foo.reset()` する)

`Application::~Application` は `m_isRunning` のとき `Shutdown()` を呼び、その後にメンバが**宣言の逆順**で破棄される。`Shutdown()` の明示 reset の順序(上から実行)は次の通り:

| # | Shutdown() の中の処理 | 備考 |
|---|---|---|
| 1 | PlaylogEnd / LuaDebugShutdown | |
| 2 | `m_mcpBridge.reset()` | worker を join。最優先 |
| 3 | ShutdownHardware / m_networkSystem Disconnect+reset / JoinBuildJob / CancelSceneLoad / ShutdownLoadingOverlay / m_assetPrewarmer.reset / m_loadThread.join / git スレッド join・m_gitSvc.Stop・GitHubPanel/GitTeamPanel::Shutdown | スレッド回収。GPU 前。**段 4 以降**: JoinBuildJob は `Sub<BuildState>().buildJob`、git スレッド / gitSvc / gitAbort は `Sub<GitState>()` 経由(位置と順序は同じ。m_loadThread は Application のまま) |
| 4 | `m_commandQueue->WaitIdle()` → ShutdownGitUi | GPU 完了待ち |
| 5 | `DeferredRelease::Disable()` + `FlushAll()` | 以後の reset は即時解放 |
| 6 | m_uiTests → m_imguiManager | |
| 7 | m_editorLayer → m_materialEditorPanel / m_materialLibraryPanel → MaterialGraphPanel::ShutdownGpu → m_graphMaterials → m_materialAssetManager → m_terrainSrvCache.clear / m_terrainLayerSets → SetSplitAdviceHook(nullptr) → m_editorCtx → m_physicsDebugRenderer | |
| 8 | m_editorIconRenderer → m_sceneTransition → m_uiSystem → m_uiAnimRuntime → m_spriteRenderer → m_postProcess → m_bloomPass → m_autoExposure → m_godRaysPass → m_lensFlarePass → m_dofPass → m_motionBlurPass → m_localExposurePass → m_distortRT → m_screenShaderRT → m_screenShaderPass → m_gpuParticles → m_ssaoPass → m_hiZPass(Shutdown) → m_occlusionCull(Shutdown) | |
| 9 | PathTracerShutdown → ShutdownVirtualGeometry → ShutdownFoliage → ShutdownGpuInst → ShutdownReflectionProbes → ShutdownWater | ディスクリプタ / 専用ヒープをヒープより前に返す。**段 3 以降**: ShutdownVirtualGeometry は `Sub<VgState>()`(vg / hiZ / prevWorld)、ShutdownGpuInst は `Sub<GpuInstState>()`(frame / pick / groups / cmdSig / culler)を同じ位置・同じ順で解放 |
| 10 | m_perceptionPass → m_contactShadowPass → m_upscaler(Shutdown) → m_taaPass → m_gbufferRT → m_screenSpaceGi → m_rtScreenPass → m_rtReflection → m_rtScene(Shutdown) → m_ssaoWhiteTex / m_ssBlackTex → 深度プリパス / velocity の PSO 5 本 | |
| 11 | m_skyboxRenderer → AtmosphereShutdown → m_iblBaker(ReleaseSrvBlocks / FreeRebakeDescriptors / Reset) → m_envCubeSrvIndex の Free → m_envCubeTex → ReleaseIblEnvResources → `JobSystem::ShutdownGlobal()` → m_cameraPreviewLdrRT / m_cameraPreviewRT / m_sceneRT / m_offscreenRtvHeap | |
| 12 | m_clusteredLighting(Shutdown) → m_volumetricFogPass(Shutdown) → m_decalSystem(Shutdown) → m_sceneFlow → m_physicsSystem(Shutdown) | |
| 13 | `m_window->SetInputSystem(nullptr)` → m_inputSystem → UITweenState 削除 → **m_scriptEngine** → ui::sfx::Shutdown → m_audioSystem | scriptEngine は生ポインタ `&m_actionMap` / `m_particleSystem` を持つ |
| 14 | m_lightCookies → m_particleSystem → m_linearCapture → m_offscreenOutRT → m_renderDebugPass → m_thumbRenderer → m_ddgi → m_skinningCompute → m_gpuTimer → 影の PSO / m_shadowMap / m_shadowDsvHeap → grid / terrain / skinned の PSO → **m_scene** → m_commandList → m_perFrameCB / m_previewFrameCB → m_split → m_camRt | |
| 15 | m_resourceManager → m_shaderManager → m_srvHeap → m_camera → PSO / m_rootSignature / m_depthBuffer / m_dsvHeap / m_frameResources / m_swapChain / m_descriptorHeap / m_commandQueue / **m_graphicsDevice** / m_window | デバイス解放 |
| 16 | `m_isRunning = false`、Updater::Shutdown、Logger::Shutdown | |

Shutdown が触らず、`~Application` のメンバ破棄で壊れるもの(今回の対象に関係するもの): `m_gameClock` の次に宣言された `m_sub`(= 旧 `m_actionMap` / `m_playSession` の位置)、`m_actionMap`、`m_playSession`、`m_deterministicCapture` ほかの POD。メンバ破棄は宣言の逆順なので、末尾の `m_features` / `m_backendExt` が最初に壊れ、`m_sub` は `m_gameClock` の直後の宣言位置で(それより後ろに宣言されたメンバがすべて壊れた後に)壊れる。Shutdown で reset 済みの unique_ptr はこの時点で既に null。

**`m_sub` の扱い(決定)**: Shutdown では reset しない。宣言位置を旧 `m_actionMap` の位置(`m_gameClock` の直後)に置き、メンバ破棄の順序を元と同じに保つ。
GPU リソース / ディスクリプタを持つ State を段 2 以降で移すときは、**その State が持つ個々のメンバを上の表の「元の位置」で `Sub<X>().foo.reset()`(または Shutdown 呼び出し)する**。State ごと reset するのは、全メンバが GPU 非依存と確かめたものだけ。
(`m_scriptEngine`(#13)は `&m_actionMap` を持つが、保持するだけで破棄時に触らない。m_sub が先に消えても落ちない — 元も #13 の後、メンバ破棄まで m_actionMap は生きていた。今回も `m_sub` は Shutdown 後のメンバ破棄まで生きるので変わらない。)

## R4 段 1: Play(PlayState)

`src/core/sub/PlayState.h`(`Subsystems.inc` の `SUBSYSTEM(Play, PlayState, ...)`)。使う TU は `#include "core/sub/PlayState.h"` を書いて `Sub<PlayState>()` を呼ぶ。

| 旧(Application のメンバ) | 新 | 置換件数(コード) |
|---|---|---|
| `m_playSession`(PlaySession) | `Sub<PlayState>().session` | 4 |
| `m_actionMap`(ActionMap) | `Sub<PlayState>().actionMap` | 6 |
| `m_deterministicCapture`(bool) | `Sub<PlayState>().deterministicCapture` | 42 |
| `m_deterministicFramesLeft`(int) | `Sub<PlayState>().deterministicFramesLeft` | 16 |

- 置換したのは `src/core` の 16 TU(Application / Scene / Foliage / Clouds / Vg / Atmosphere / Pipeline / OffscreenShot / Render / mcp の Mcp・Editor・ImGui・Hardware・Perceive・LaneB・LaneC)。`a->m_x` / `app.m_x` の形(AppAccess / ラムダ)もそのまま `a->Sub<PlayState>().x` / `app.Sub<PlayState>().x`(AppAccess は friend)。
- 移さなかったもの(迷うもの): `m_pausedMouseCapture` / `m_prevPlayTimeScale` / `m_debugDraw`(DebugDrawQueue。別の節)/ `m_mcpStep*` / `m_mcpFinalShot.*`(MCP 状態の節)/ `kDeterministicTime`(static constexpr。値メンバではない)。
- Application.h から外した include: `core/PlaySession.h` / `engine/input/ActionMap.h`。`GetPlaySession()` と `McpHidingGizmos()` の本体はインラインでなくなり Application.cpp へ(`PlayState` の完全型が要るため)。`class PlaySession;` を前方宣言。
- テスト: `tests/frame_throttle_test.cpp` はソースの文字列を検査していて、3 か所の期待値を新しい書き方へ直した(`Sub<PlayState>().deterministicFramesLeft > 0` など)。
- 破棄順: `m_sub` は旧 `m_actionMap` / `m_playSession` の宣言位置のまま。PlayState は GPU リソースもディスクリプタも持たず、Shutdown の明示 reset は不要(上の表の #13 で `m_scriptEngine` が先に消え、`&actionMap` はその後のメンバ破棄まで有効)。PlayState の中の破棄は actionMap → session の順(旧は session → actionMap。どちらも他を参照しない純データ)。
- 後続レーンへ: `m_actionMap` / `m_playSession` / `m_deterministicCapture` / `m_deterministicFramesLeft` を使う新しいコードは `Sub<PlayState>()` を使う。Play 関連の状態を足すなら `PlayState.h` へ(Application.h は変わらない)。

## R4 段 2a: Mcp の入出口(McpIoState)

`src/core/sub/McpIoState.h`(`Subsystems.inc` の `SUBSYSTEM(McpIo, McpIoState, ...)`)。使う TU は `#include "core/sub/McpIoState.h"` だけを書いて `Sub<McpIoState>()` を呼ぶ。2b(McpJobState)は次のコミット。
**段 7 の `McpContext`(scene / editorCtx / camera / engineMode / sceneGeneration / mcpBridge)を邪魔しない形**にしてある: `m_sceneGeneration` は動かしていない。`bridge` の所有は McpIoState のまま(McpContext は生ポインタで借りる)。

### McpIoState(入出口: ブリッジ / 遅延応答 / スクショ / 仮想入力の待ち)

| 旧(Application のメンバ) | 新 | 置換件数(コメント・テスト文字列を含む。22 ファイル・計 364 件) |
|---|---|---|
| `m_mcpBridge`(unique_ptr<McpBridge>) | `Sub<McpIoState>().bridge` | 86 |
| `m_mcpPortRequest` | `.portRequest` | 5 |
| `m_mcpModeReply` / `m_mcpLoadReply` / `m_mcpStepReply` / `m_mcpGameViewReply` | `.modeReply` / `.loadReply` / `.stepReply` / `.gameViewReply` | 9 / 30 / 13 / 11 |
| `m_mcpRenderDebugReply` / `FramesLeft` / `Path` | `.renderDebugReply` / `.renderDebugFramesLeft` / `.renderDebugPath` | 7 / 7 / 2 |
| `m_mcpStepFramesLeft` / `StepExtra` / `StepFixedDt` / `StepHold` / `StepFramesRequested` | `.stepFramesLeft` ほか同名 | 13 / 6 / 6 / 5 / 4 |
| `m_mcpGameViewPath` / `m_mcpPlayLayout` | `.gameViewPath` / `.playLayout` | 2 / 7 |
| `m_mcpFinalShot`(`Application::McpFinalShot`) | `.finalShot`(`McpFinalShot` は `McpIoState.h` の名前空間直下へ) | 132 |
| `m_mcpVInputWaits`(`Application::McpVInputWait`) | `.vinputWaits`(`McpVInputWait` も同ヘッダ) | 10 |
| `m_mcpCameraOverride` | `.cameraOverride` | 9 |

- 破棄: `Shutdown()` の表 #2 の位置(最優先)で `Sub<McpIoState>().bridge.reset()`(スレッドを join。元の `m_mcpBridge.reset()` と同じ行)。`m_sub` 自体は Shutdown で reset しない。bridge 以外は GPU 非依存の値(`finalShot.readback` だけ ComPtr だが、元も Application のメンバ破棄まで生きていた)。
- 破棄順の変化: bridge は元は `m_scriptEngine` の直後の宣言位置だったが、Shutdown が必ず先に reset するので順序は変わらない。それ以外の値メンバは `m_sub`(`m_gameClock` の直後)の破棄まで長生きする(参照する先は無い)。
- 移さなかったもの(迷うもの): `m_detStepPrimed`(`m_mcp` 接頭辞なし。決定論ステップの粒子の状態)/ `m_benchReply`(bench の遅延応答。別系統)/ `m_lightingUnitsApplied` `m_offscreenWasActive` `m_linearCapture` `m_offscreenOutRT`(Q2 の描画側の状態・GPU リソース)/ `m_perceptionPass`(GPU。表 #10)/ `m_viewLock*`(エディタのカメラ追従)/ `m_virtualInput*`(仮想入力のモード。MCP の外でも使う)/ `m_sceneGeneration`(段 7 の McpContext が参照する)/ `m_mcpPerceive` ほか Git・Undo・冪等・ディスパッチ表(2b)。
- インライン関数を .cpp へ: `OffscreenCaptureFrame()`(ApplicationOffscreenShot.cpp)/ `SetMcpPort()`(Application.cpp)。
- Application.h から外した include: なし(2a の State が持つ型は McpDeferred / McpBridge だけで、McpDeferred.h は `m_benchReply` などがまだ値で持つ。McpBridge.h は元から前方宣言)。McpMeta.h / McpUndoTrack.h は 2b。

## R4 段 2b: Mcp の仕事(McpJobState)

`src/core/sub/McpJobState.h`(`SUBSYSTEM(McpJob, McpJobState, ...)`)。使う TU は `#include "core/sub/McpJobState.h"` だけを書いて `Sub<McpJobState>()` を呼ぶ。置換は計 125 件・17 ファイル(コメント・テスト文字列を含む)。

- Application.h から外した include: `core/mcp/McpMeta.h` / `core/mcp/McpUndoTrack.h`(どちらも ApplicationInternal.h へ移した。Application.h を include するだけの TU は影響なし)。`McpHandler` は `core/mcp/McpHandler.h`(軽い)を Application.h が引く。
- 外せなかった include: `core/mcp/McpDeferred.h`(`m_benchReply` / 各種 pending リクエストが値で持つ。依存ゼロの軽いヘッダ)。McpIoState.h が引く `core/mcp/McpBridge.h` は元から Application.h に無かった。

## R4 段 2b: Mcp の仕事(McpJobState)

`src/core/sub/McpJobState.h`(`SUBSYSTEM(McpJob, McpJobState, ...)`)。使う TU は `#include "core/sub/McpJobState.h"` だけを書いて `Sub<McpJobState>()` を呼ぶ。置換は計 125 件・17 ファイル(コメント・テスト文字列を含む)。

| 旧(Application のメンバ) | 新 | 置換件数 |
|---|---|---|
| `m_mcpGitJob`(`Application::McpGitJob`)/ `m_mcpGitLast` / `m_mcpGitSeq` / `m_mcpGitCancel`(atomic) | `.gitJob` / `.gitLast` / `.gitSeq` / `.gitCancel` | 17 / 5 / 1 / 7 |
| `m_mcpPerceive`(unique_ptr<McpPerceiveJob>) | `.perceive` | 32 |
| `m_mcpUndoTrack` / `m_mcpUndoRequests`(`Application::McpUndoRequest`) | `.undoTrack` / `.undoRequests` | 2 / 13 |
| `m_mcpIdempotency` | `.idempotency` | 13 |
| `m_mcpMethods`(`Application::McpMethodEntry`)/ `m_mcpManifestHash` | `.methods` / `.manifestHash` | 31 / 4 |

- 型の置き場所: `McpGitTask` / `McpGitFinish` / `McpGitJobSpec` / `McpGitJob` / `McpMethodEntry` / `McpUndoRequest` は `McpJobState.h` の名前空間直下へ。`McpHandler`(std::function)は `core/mcp/McpHandler.h` に切り出し、Application.h の `McpDefine` と McpMethodEntry が共有する。
- Application.h に前方宣言: `struct McpMeta;` `class McpUndoTracker;` `struct McpGitJobSpec;`。`McpUndo()` の本体は Application.cpp へ。
- ★gitCancel は std::atomic(コピー・ムーブ不可)。SubsystemSet は `new` で 1 回確保して動かさないので問題ない。
- 破棄: Shutdown で明示 reset するものは無い(スレッドも GPU も持たない。perceive は CPU の状態だけ)。`m_sub` の位置(`m_gameClock` の直後)で壊れる。元は宣言位置が Application の後ろ寄りだったので `m_sub` の破棄まで長生きするが、破棄時に他を参照しない(McpMethodEntry の std::function は呼ばない)。
- 迷って 2b に入れたもの: `m_mcpMethods` / `m_mcpManifestHash`(ディスパッチ表。Git ジョブ・Undo と同じく「method の仕事側」と判断)。
- 移さなかったもの: `m_perceptionPass`(GPU)/ `kMcpTxIdleTimeoutSec` と `McpNowSec()`(定数と関数。値メンバではない)/ GUI 側の `m_gitCancel` ほか(GUI の Git 用。MCP とは別)。
- Application.h から外した include: `core/mcp/McpMeta.h` / `core/mcp/McpUndoTrack.h`(ApplicationInternal.h へ移した)。`McpHandler` は `core/mcp/McpHandler.h`(軽い)を Application.h が引く。
- 外せなかった include: `core/mcp/McpDeferred.h`(`m_benchReply` / 各種 pending リクエストが値で持つ。依存ゼロの軽いヘッダ)。

## R4 段 3: VG / GpuInstance(VgState / GpuInstState)

2 つの State に分けた(`SUBSYSTEM(Vg, VgState, ...)` / `SUBSYSTEM(GpuInst, GpuInstState, ...)`)。理由: 使う TU がほぼ別(VG = ApplicationVg / Render / Pipeline、GpuInst = ApplicationInstanceGpu / Render / mcp)で、1 つにまとめると片方の State.h を変えただけで他方の利用 TU も建て直る。
使う TU は `#include "core/sub/VgState.h"` / `"core/sub/GpuInstState.h"` を書いて `Sub<VgState>()` / `Sub<GpuInstState>()` を呼ぶ。置換は計 234 件・9 ファイル(コメント・コードを含む。ALLOW_SCRIPT_EDIT の node スクリプト、置換 0 件の TU があれば何も書かずに止まる形)。

| 旧(Application のメンバ) | 新 | 置換件数 |
|---|---|---|
| `m_vg`(unique_ptr<VirtualGeometrySystem>)/ `m_vgHiZ` / `m_vgHiZHistory` | `Sub<VgState>().vg` / `.hiZ` / `.hiZHistory` | 78 / 28 / 8 |
| `m_vgUnavailable` / `m_vgPrevViewProj` / `m_vgPrevWorld` | `.unavailable` / `.prevViewProj` / `.prevWorld` | 3 / 2 / 4 |
| `m_vgHiddenEntities` / `m_vgSkipProxies` / `m_vgShadowSkipProxies` / `m_vgAutoPresent` | `.hiddenEntities` / `.skipProxies` / `.shadowSkipProxies` / `.autoPresent` | 10 / 7 / 4 / 3 |
| `m_vgShadowActiveThisFrame` / `m_vgShadowCasterCap` / `m_vgShadowCasters` / `m_vgShadowInst` | `.shadowActiveThisFrame` / `.shadowCasterCap` / `.shadowCasters` / `.shadowInst` | 3 / 3 / 8 / 14 |
| `m_vgShadowSkip` / `m_vgShadowSlice` / `m_vgShadowVgViews` / `m_vgLodHeight` | `.shadowSkip` / `.shadowSlice` / `.shadowVgViews` / `.lodHeight` | 4 / 3 / 4 / 2 |
| `m_gpuInst`(GpuInstState) | `Sub<GpuInstState>()`(`.frame` / `.threshold` ほか中身は同じ) | 46 |

- `core/ApplicationGpuInstance.h` は `core/sub/GpuInstState.h` へ移動(git mv。中身は同じ + 説明)。
- Application.h から外した include: `renderer/vg/VgGpuTypes.h` / `core/ApplicationGpuInstance.h`。前方宣言を足した: `struct GpuInstGroupRt;` `struct GpuInstFrameGroup;`(GpuInst* メンバ関数の宣言が使う)。
- 移さなかったもの(迷うもの): `VgRasterIn` / `VgResolveIn`(メンバ関数の引数用の入れ子型。データメンバではない)/ `m_texMipBias` など同じ節に隣り合うが VG でないもの / Scene の `m_vg`(VirtualGeometrySettings。別クラス)/ ResourceManager の `m_vgRetiredModels`(別クラス)。
- 破棄: 表 #9 の `ShutdownVirtualGeometry()`(vg->Shutdown + reset / hiZ Shutdown + reset / prevWorld clear)と `ShutdownGpuInst()`(frame / pick / groups / cmdSig / culler の解放)は**元の位置のまま**(中身は `Sub<>()` 経由に読み替えただけ)。
  残りの CPU だけのメンバ(shadowInst ほか)と `GpuInstState::overlayItems` は `m_sub` の破棄(`m_gameClock` の直後)まで生きる。overlayItems は DrawItem の値(共有の GPU リソースを所有しない)で、元も Shutdown では空にしていなかった。
- 後続レーンへ: VG に状態を足すなら `VgState.h`、GPU 駆動インスタンスなら `GpuInstState.h` へ(Application.h は変わらない)。

## R4 段 4a: Project / Build(ProjectState / BuildState)

`src/core/sub/ProjectState.h` / `src/core/sub/BuildState.h`(`SUBSYSTEM(Project, ProjectState, ...)` / `SUBSYSTEM(Build, BuildState, ...)`)。段 4 の名前の付け方は**旧メンバから `m_` だけを外す**(段 1〜3 は接頭辞も外したが、`m_git*` は `gitChecked` / `gitOutput` のように接頭辞を残さないと `output` / `cancel` / `thread` で意味が分からなくなるため、段 4 は全部そろえた)。
使う TU は `#include "core/sub/ProjectState.h"` / `"core/sub/BuildState.h"` を書いて `Sub<ProjectState>()` / `Sub<BuildState>()` を呼ぶ。置換は計 172 件・10 ファイル(ApplicationBuild / GitUi / Playlog / Project / Render / Scene / Application、mcp の Git / GitOps / LaneB)。

| 旧(Application のメンバ) | 新 | 置換件数 |
|---|---|---|
| `m_projectInfo`(ProjectInfo) | `Sub<ProjectState>().projectInfo` | 115 |
| `m_showWhatsNew` / `m_whatsNewOpened` / `m_whatsNewFrom` / `m_whatsNewManual` / `m_whatsNewForced` / `m_whatsNewForceReq` / `m_whatsNewForceFrom` | `.showWhatsNew` / `.whatsNewOpened` ほか同名 | 6 / 3 / 4 / 4 / 3 / 1 / 1 |
| `m_loadInfo`(ProjectInfo) / `m_pendingProjectSwitch`(`Application::PendingProjectSwitch`) | `.loadInfo` / `.pendingProjectSwitch`(`PendingProjectSwitch` は ProjectState.h の名前空間直下へ) | 6 / 8 |
| `m_buildJob`(shared_ptr<BuildJob>) | `Sub<BuildState>().buildJob` | 21 |

- Application.h から外した include: `project/Project.h`(`struct ProjectInfo;` を前方宣言。`LoadProject` / `BeginProjectLoad` / `Initialize` は参照・ポインタで受けるだけ)。`SetWhatsNewForce()` の本体はインラインでなくなり ApplicationProject.cpp へ(戻り値・引数の型は同じ)。
- 移さなかったもの(迷うもの): 非同期プロジェクトロードの `m_loadThread` / `m_loadThreadDone` / `m_loading` / `m_loadStatus` ほか(Loading の節。ワーカーは `copy` した ProjectInfo を使い、`m_loadInfo` は読み込み前に積むだけ)/ `m_showLauncher` / `m_thumb*`(ランチャーのサムネイル。Project の外観寄りだが GPU 読み戻しと絡む)/ `m_recentAssets` / `m_recentCommands`(エディタの検索履歴で、最近のプロジェクトではない。最近のプロジェクト一覧は `ProjectManager` が持つので Application に無い)。
- 破棄: BuildJob のワーカーは `JoinBuildJob()`(Shutdown の表 #3。cancelRequested を立てて join)が元の位置で止める。`ProjectState` / `BuildState` は GPU もスレッドも持たない(BuildJob は shared_ptr の中)ので Shutdown の追加処理は無い。`m_sub` は `m_gameClock` の直後で壊れ、元の `m_buildJob`(宣言が後ろ)より先に壊れるが、Shutdown が必ず先に join して `buildJob` は壊れた時点で既に停止済み(実行中ジョブが無いまま残るだけ)。

## R4 段 4b: Git(GitState)

`src/core/sub/GitState.h`(`SUBSYSTEM(Git, GitState, ...)`)。使う TU は `#include "core/sub/GitState.h"` を書いて `Sub<GitState>()` を呼ぶ。名前は旧メンバから `m_` だけを外した(`m_gitOpRunning` → `Sub<GitState>().gitOpRunning`、`m_ghUser` → `.ghUser`、`m_sceneDisk` → `.sceneDisk`)。
置換は計 456 件・4 ファイル(ApplicationProject 395 / ApplicationGitUi 36 / mcp/ApplicationMcpGit 19 / Application 6)。Application の TU だけに絞った(`nav/` の `m_ghost*` など別クラスの同名接頭辞は触っていない)。

| 旧(Application のメンバ) | 新 | 件数 |
|---|---|---|
| `m_gitOpRunning` / `m_gitOpTreeChangeRunning` / `m_gitOpTreeChange` / `m_gitOpLabel` / `m_gitOpStatus` / `m_gitOpDone` / `m_gitOpIsLogin` / `m_gitOpCancellable` | `.gitOpRunning` ほか同名 | 26 / 4 / 0 / 11 / 8 / 3 / 3 / 4 |
| `m_gitThread` / `m_gitAbort` / `m_gitCancel`(atomic)/ `m_gitCkptTimedOut` / `m_gitProgMutex` / `m_gitProgress` / `m_gitPending*`(Ok / Output / Large / Warned / Exit) | `.gitThread` / `.gitAbort` / `.gitCancel` ほか同名 | 7 / 6 / 7 / 2 / 4 / 4 / 6・5・3・3・2 |
| `m_gitSvc`(GitStatusService)/ `m_gitSvcRoot` / `m_gitHasSnap` / `m_gitWinSeen` / `m_gitMergeCountSlot` | `.gitSvc` ほか同名 | 18 / 3 / 3 / 6 / 5 |
| `m_gitUi`(shared_ptr<GitUiState>。`Application::GitUiState` は名前空間直下へ) | `.gitUi` | 24 |
| `m_gitBranch*` / `m_gitNewBranchBuf` / `m_gitRenameBranchBuf` / `m_gitMerge*` / `m_gitBranches` / `m_gitBranchRefs` ほか Git 窓の入力・キャッシュ(約 40 個) | 同名(`m_` を外す) | 残り |
| `m_ghUser` / `m_ghUserChecked` / `m_ghAvailable` / `m_ghShotRequested` / `m_ghTreeGen` | `.ghUser` ほか同名 | 5 / 3 / 5 / 3 / 3 |
| `m_sceneDisk` / `m_sceneDiskValid` / `m_sceneDiskPath` / `m_sceneStatTimer` / `m_sceneGone*` / `m_sceneCheckPending` / `m_sceneChangeModal`(1-E のシーン外部変更の検知) | `.sceneDisk` ほか同名 | 7 / 4 / 4 / 3 / 6・5 / 6 / 11 |

全メンバの件数はコミットメッセージ。対応は機械的で、旧名の `m_` を外して `Sub<GitState>().` を付けるだけ。

- 型の置き場所: `GitOpStatus`(旧 `Application::GitOpStatus`)/ `SceneDiskFile`(旧 `Application::SceneDiskFile`)/ `GitUiState`(旧 `Application::GitUiState`。定義は ApplicationGitUi.cpp のまま、宣言は GitState.h)は名前空間直下へ。
- Application.h から外した include: `project/GitStatusService.h`(`GitResult` / `GitRunOptions` / `GitSnapshot` / `SceneDiskFile` を前方宣言。`RunGitAsync` / `GitNetOptions` / `AdoptGitSnapshot` / `GitUiAdopt` / `SnapshotSceneDisk` / `SceneChangedOnDisk` は参照・ポインタ・戻り値で宣言するだけ)。
  `GitTreeOpBusy()` の本体はインラインでなくなり ApplicationProject.cpp へ(戻り値・引数は同じ。エディタ側の呼び出しは変わらない)。
- 移さなかったもの(迷うもの): `m_loadThread` ほか非同期プロジェクトロード(Loading の節)/ `McpJobState::gitCancel`(MCP の Git ジョブ専用。GUI の `gitCancel` とは別。2b で移した)/ `ensureGit` 系のローカル変数 / `RenderGitChangeTree` などのメンバ関数(状態ではない)。
- スレッドと破棄順(確認した):
  - 止める順は Shutdown の表 #3 のまま。`gitAbort.store(true)` → `gitThread.join()` → `gitSvc.Stop()`(変更一覧の自動追従ワーカー)→ …→ #4 の WaitIdle のあと `ShutdownGitUi()`(`gitUi->auxThread` を join)。いずれも `Sub<GitState>()` 経由に読み替えただけで位置は動かしていない。
  - `m_sub`(= GitState)が壊れるのは `~Application` のメンバ破棄の段(`m_gameClock` の直後の宣言位置)で、Shutdown(ctor 後に `m_isRunning` が立っていれば dtor が呼ぶ)の**後**。ワーカー(gitThread / gitSvc / gitUi の補助 / gitMergeCountSlot に書く使い捨てスレッド)は Shutdown までにすべて join 済みか、`gitMergeCountSlot` のように `shared_ptr` を値でキャプチャして Application を参照しない。よって「スレッドが生きたまま State が壊れる」ことは起きない。
  - GitState の中の破棄順は旧 Application の宣言順どおり(宣言順の逆に壊れ、`gitThread` は書き込み先の `gitPending*` ・ `gitOpDone` より後ろに宣言してあるので先に壊れる)。`gitThread` が joinable のまま壊れると `std::terminate` になるのは旧と同じ(Shutdown が必ず join する)。

## R4 段 5: Lighting(LightingState)

`src/core/sub/LightingState.h`(`SUBSYSTEM(Lighting, LightingState, ...)`)。使う TU は `#include "core/sub/LightingState.h"` を書いて `Sub<LightingState>()`(MCP の AppAccess 側は `app.Sub<LightingState>()`)を呼ぶ。名前は旧メンバから `m_` だけを外した。

| 旧(Application のメンバ) | 新 |
|---|---|
| `m_clusteredLighting` / `m_clusterLights` | `.clusteredLighting` / `.clusterLights` |
| `m_decalSystem` / `m_decalAtlasLoaded` / `m_decalAtlasSrvIndex` / `m_decalAtlasTex` / `m_decalSrvDirty` / `m_decalEntries` / `m_decalGpu`(`Application::DecalEntry` は `LightingState::DecalEntry`) | 同名(`m_` を外す) |
| `m_lightCookies` | `.lightCookies` |
| `m_iblCache` / `m_iblParkedEnvTex` / `m_iblParkedEnvSrv` / `m_iblTick` | 同名(`m_` を外す) |

- Application.h から外した include: ClusteredLightCulling.h / DecalSystem.h / LightCookieSystem.h / IblSetCache.h。
- Application のまま残したもの: `m_clusteredEnabled` `m_clusterDebugMode` `m_lightsDropped*` `m_warnSceneLights`(設定・診断のフラグ。型が軽い)、`m_contactLocal*`、`m_envCubeTex` / `m_envCubeSrvIndex`(アクティブなセットの環境キューブ)。
- 破棄順は変えていない。`Shutdown()` の clusteredLighting → decalSystem → … → lightCookies の明示 reset と、`ReleaseIblEnvResources()` の位置は元のまま(参照先が `Sub<LightingState>()` に変わっただけ)。

## R4 段 6: Loading(LoadingState)

`src/core/sub/LoadingState.h`(`SUBSYSTEM(Loading, LoadingState, ...)`)。使う TU は `#include "core/sub/LoadingState.h"` を書いて `Sub<LoadingState>()`(MCP の AppAccess / 自由関数側は `app.Sub<LoadingState>()`)を呼ぶ。名前は旧メンバから `m_` だけを外した。

| 旧(Application のメンバ) | 新 |
|---|---|
| `m_loadPipe`(SceneLoadPipeline の状態機械 S0〜S6) | `.loadPipe` |
| `m_loadingOverlay` / `m_loadingConfig` / `m_loadingOverlayRect` / `m_loadOptStash`(ロード演出) | `.loadingOverlay` / `.loadingConfig` / `.loadingOverlayRect` / `.loadOptStash` |
| `Application::SceneLoadJob` / `m_sceneLoadJob` / `m_loadingSceneRel` | `dx12e::SceneLoadJob`(名前空間直下の struct。LoadingState.h で定義) / `.sceneLoadJob` / `.loadingSceneRel` |
| `Application::ScenePreloadJob` / `m_scenePreloadJob` / `m_pendingScenePreloadAsync` / `m_preloadedScenes` / `m_scenePreloadProgress` / `m_pendingScenePreloads` | `dx12e::ScenePreloadJob` / `.scenePreloadJob` / `.pendingScenePreloadAsync` / `.preloadedScenes` / `.scenePreloadProgress` / `.pendingScenePreloads` |
| `SceneAssetRef`(Application.h の先頭に定義) | `core/SceneAssetRef.h`(独立ヘッダ。Application.h と LoadingState.h が include) |

- Application.h から外した include: `core/loading/SceneLoadPipeline.h` / `core/loading/LoadingOverlay.h`(`loading::SceneLoadPipeline` / `LoadRequest` / `OverlayRect` は前方宣言。`loading::OptionMap` のため標準ライブラリだけの `core/loading/LoadingConfig.h` は残した)。
- Application のままにしたもの: `m_sceneGeneration`(MCP の STALE_SCENE 検出。共通の面)、`m_psoPrewarmGeneration`、`kScene*` の定数(型が軽い)、`m_loading` / `m_loadThread*`(プロジェクトの非同期ロード。シーン読み込みではない)、`m_transitionTargetScene`(トランジション)。
- 旧インラインだった `SceneBuilding()` / `SceneLoadBlocksResize()` / `IsSceneLoadJobActive()` / `SceneLoadPipelineRef()` / `GetScenePreloadProgress()` / `GetScenePreloadCurrent()` は、State の完全型が要るので `ApplicationScene.cpp` へ移した(中身は同じ)。
- 初期化・破棄の順は変えていない。`ShutdownLoadingOverlay()`(`Detach` = リスナーを外してオーバーレイのスレッドを join)の呼び出し位置は元のまま。LoadingState の中の宣言順は旧 Application と同じ(`loadPipe` → `loadingOverlay` …)で、破棄は宣言の逆(オーバーレイが先)。`m_sub` が壊れるのは `~Application` のメンバ破棄の段で、Shutdown の**後**。オーバーレイのスレッドは Shutdown までに join 済みで、GPU リソース(D3D12)は持たない(専用の D2D / DComp。Application の GraphicsDevice とは無関係)ので、GPU リソースの解放順は変わらない。
- `tests/frame_throttle_test.cpp` の「Application.cpp の中身の文字列」チェックを `Sub<LoadingState>().scenePreloadJob` の形に合わせた。

## R4 段 7: McpContext と MCP 登録の自由関数化

新しい MCP method のグループを足すときに **Application.h を触らない**ための形。
**新しいグループの足し方**: ① `core/mcp/McpRegisterList.inc` へ `MCP_REGISTER(Name)` を 1 行 ② `core/mcp/ApplicationMcpName.cpp` に `void McpRegistrar::RegisterName(Application& app, McpContext& ctx)` を書く(`core/CMakeLists.txt` へ 1 行)。Application.h は触らない。

- `core/mcp/McpRegisterList.inc` … X-macro の登録表。**並び順 = 登録順**(入れ替えない)。
- `core/mcp/McpRegistrar.h` … `struct McpRegistrar`(Application の friend。Application.h にあるのは `friend struct McpRegistrar;` の 1 行だけ)。表から `static void RegisterName(Application&, McpContext&)` を宣言する。include するのは MCP の TU だけ。ハンドラ用に `MCP_REG_HANDLER`(`[&app, ctx]` キャプチャ。旧 `DX12E_MCP_HANDLER` の `[this]` 版)も定義する。
- `core/mcp/McpContext.h/.cpp` … 共通の面への入口。**Application 参照 1 本だけの軽い値型**で、アクセサ(`scene()` / `editorCtx()` / `camera()` / `engineMode()` / `sceneGeneration()` / `mcpBridge()`)は呼ばれた時点の値を返す(`m_scene` などはシーンを開き直すと差し替わるのでスナップショットを持たない)。ハンドラのラムダは `ctx` を**値でキャプチャ**する(寿命は Application と同じ。`[&ctx]` は登録関数のスタックが消えるので禁止)。本体は McpContext.cpp が McpRegistrar 経由で private を読む。
- `Application::EnsureMcpMethodTable()` は表を展開して順に呼ぶだけ(ApplicationMcp.cpp)。

移行のしかた(1 ファイル): `void Application::RegisterMcpXxxMethods()` → `void McpRegistrar::RegisterXxx(Application& app, McpContext& ctx)`、`McpDefine(` → `app.McpDefine(`、`DX12E_MCP_HANDLER` → `MCP_REG_HANDLER`、ハンドラの `m_foo` → `app.m_foo`、`Foo()` → `app.Foo()`、`EngineMode::` → `Application::EngineMode::`(`ctx.engineMode()` でもよい)、`*this` → `app`、`[this]` → `[&app, ctx]`。`#include "core/mcp/McpRegistrar.h"` を足す。Application.h の `RegisterMcpXxxMethods()` 宣言を消す。

### 段 7a
- 移行済み: Audio / Ai / SceneBackup / Sequence / Playlog。
- 未移行: (なし。段 7c で全部移した)

### 段 7b
- 移行済み(追加): Terrain / Foliage / Water / ReflectionProbe / InstanceGroup / Nav / Lighting / Validate / Hardware / PathTracer / MatGraph / Manifest(`ApplicationMcpSafety.inc` も同じ書き換え)。
- 未移行: (なし)
- ハマりどころ(コンパイルエラー → 直し方):
  - `'McpUndo': 識別子が見つかりませんでした` / `FoliageStatsJson` / `EnsurePathTracerHost` など → `app.McpUndo()` のようにメンバ関数へ `app.` を付ける。
  - `LayoutIssue` / `HwReadPending` / `HwFlashRequest` / `EngineMode::` など Application の入れ子の型 → `Application::` を付ける。
  - Hardware / Validate / Manifest は同じ .cpp に Application のメンバ関数(`Application::InitHardware` など)も定義している。書き換えるのは `McpRegistrar::RegisterXxx` の本体だけ(それより前のメンバ関数の `m_` や `HwToolchainRef()` に `app.` を付けない)。
  - `[this]` のキャプチャ → `[&app, ctx]`。`[=, this]` → `[=, &app]`。局所ヘルパのラムダ(`[this, resolveLayer]` など)も同様。`DX12E_MCP_HANDLER` のようなローカルマクロ(`FOLIAGE_HANDLER` / `SEQ_HANDLER`)の `[this, ...]` も書き換える。
  - `LNK1235: CoreApp.lib` は増分リンク(.ilk)の問題で、`tools/build.ps1` が自動で .ilk を消して建て直す(docs/BUILD_SPEED.md §12.8)。lib を消す必要はない。

### 段 7c
- 移行済み(追加): Entity / Editor / Render / Tooling / Asset / Git / GitOps / Perceive / Undo / ImGui / EditorUi / LaneA / LaneB / LaneC / LaneD。
- 全グループ移行済み(移行用の `MCP_REGISTER_MEMBER` は削除した)。LaneA〜D は `ApplicationMcpLane{A,B,C,D}.cpp` の `McpRegistrar::RegisterLaneX`(同じ .cpp に AppAccess の定義が同居する)。
- 追加のハマりどころ:
  - Register 関数が .cpp の途中にあり、その前後に Application のメンバ関数(`McpGitStart` / `ServiceMcpGitJob` / `ApplyPerceptionCamera` など)がある。置換するのは `McpRegistrar::RegisterXxx` の本体(次の行頭 `}` まで)だけ。
  - ハンドラの中の `McpGitStart(` / `McpNowSec()` / `UpscalerJson()` など → `app.` を付ける。Application の入れ子の static / 型(`kPerfHistory` / `kMcpTxIdleTimeoutSec` / `PerfFrame`)は `Application::` を付ける。
  - ハンドラの中に `ctx` という名前のローカル変数があると C4458(ハンドラが `ctx` をキャプチャするので隠蔽警告 → /WX でエラー)。EditorUi はそれで `[&app]` だけにして、登録関数の引数名を `/*ctx*/` にした(ctx を使わないグループはそうしてよい)。

## R5: ApplicationRender.cpp(10,133 行)→ ApplicationRender*.cpp 系 10 本 + 共有ヘッダ

`src/core/ApplicationRender.cpp`(v3.5.0 c1892780、10,133 行・関数 28 本)を、**関数単位で逐語に**別の .cpp へ移した。Application.h は 1 文字も変えていない(メンバ関数の宣言はそのまま、定義の置き場所だけが変わる)。
挙動・画質は変わらない(関数の中身は 1 行も触っていない)。

- 逐語であることは `python tools/refactor/verify_render_split.py` で機械的に確かめる(元は `git show c1892780:src/core/ApplicationRender.cpp`)。
  確かめるのは 3 つ: ① 元の非空行が、移動先のどこかに 1 回だけ入っている ② 各移動先ファイルの非空行の連結が「足した行 + 元の行範囲」と一致する ③ 全体の非空行の多重集合が一致する。
  元に無い行は、スクリプトの SPEC に書いた「ファイル先頭のコメントと include」「namespace の開き閉じ」だけ。元の行を変えたのは `ComputeMeshUvScaleOffset` に `inline` を付けた 1 行(共有ヘッダへ移したため)。
- 複数の TU が使うものは `core/ApplicationRenderInternal.h` に置いた: 旧ファイル先頭の include の一式 / Application の入れ子型 `FrameConstants` `RenderFrameContext` `PostChainInputs` / `RtHashMix` `RtHashMixBytes` `ComputeMeshUvScaleOffset`(`dx12e::appdetail`)。
  分割後の各 .cpp は、先頭でこのヘッダだけを include する(include の一式を変えると全部が再コンパイルされる。部品ごとの絞り込みは今後)。
- 1 本の TU だけが使う補助関数は、使う側へ一緒に移した: `HashBonesFnv1a` → ApplicationPrepareFrame.cpp / `MakeNewSceneSun` と `NewSceneSun` → ApplicationFrameCommands.cpp / `AcquireStageReadOnlyDsv` と `s_editorIconsFeature` → ApplicationRender.cpp(RenderViewportOverlays が `s_editorIconsFeature` を読むので、Render() と同じ TU に残した) / `kReflProbeMaxCapturesPerFrame` → ApplicationProbeCapture.cpp。
- CMake は `src/core/CMakeLists.txt` の `Core` に 9 本を足しただけ。
- 元のファイルの中身を文字列で探すテスト(`camera_render_target_test` / `frame_throttle_test` / `shadow_bias_math_test`)は、分割した全部を連結して探すようにした。

| 元の行範囲(ApplicationRender.cpp) | 移動先 | 中身 |
|---|---|---|
| 1〜5, 132〜137, 191〜222 | ApplicationRender.cpp | 先頭コメント / `namespace dx12e` / `AcquireStageReadOnlyDsv` |
| 6〜105 | ApplicationRenderInternal.h | include の一式 |
| 108〜129 | ApplicationFrameCommands.cpp | `NewSceneSun` / `MakeNewSceneSun` |
| 138〜158 | ApplicationPrepareFrame.cpp | `HashBonesFnv1a` |
| 160〜190 | ApplicationRenderInternal.h | `RtHashMix` / `RtHashMixBytes` / `ComputeMeshUvScaleOffset`(inline) |
| 224〜924 | ApplicationDrawList.cpp | `BuildDrawList` / `OcclusionReportJson` / `OcclusionStateJson` |
| 925〜1061 | ApplicationRender.cpp | `RecordPerfFrame` |
| 1062〜2065 | ApplicationScenePass.cpp | `RenderSceneMeshes` / `DrawWorldSprites` |
| 2066〜2584 | ApplicationShadowPasses.cpp | `RenderDepthOnlyScene` |
| 2585〜2760 | ApplicationRender.cpp | `RecordPerceptionIds`(知覚層の ID パス) |
| 2761〜2872 | ApplicationShadowPasses.cpp | `ComputeCascades` |
| 2873〜2880 | ApplicationRender.cpp | 「Render() の分割」の説明 |
| 2881〜2958 | ApplicationRenderInternal.h | `Application::FrameConstants` / `RenderFrameContext` / `PostChainInputs` |
| 2960〜3112 | ApplicationRender.cpp | `s_editorIconsFeature` / `Render` / `RenderCoverFrame` / `BeginRenderFrame` |
| 3113〜4818 | ApplicationFrameCommands.cpp | `ProcessFrameBoundaryCommands` |
| 4819〜5562 | ApplicationPrepareFrame.cpp | `PrepareFrame` |
| 5563〜7664 | ApplicationRender.cpp | `MakeMainViewDesc` / `RenderView` |
| 7665〜8248 | ApplicationPostChain.cpp | `RenderPostChain` |
| 8249〜8818 | ApplicationFrameConstants.cpp | `FillSceneFrameConstants` / `CollectLightsAndDecals` / `SyncLightCookies` / `BuildContactLocalLights` |
| 8819〜8883 | ApplicationProbeCapture.cpp | `RenderSplitViews`(分割ビュー) |
| 8884〜9226 | ApplicationRender.cpp | `RenderViewportOverlays` |
| 9227〜9856 | ApplicationImGuiFrame.cpp | `RenderImGuiFrame` |
| 9857〜9938 | ApplicationRender.cpp | `SubmitFrame` |
| 9939〜10131 | ApplicationProbeCapture.cpp | `RenderReflectionProbeCaptures` / `CaptureReflectionProbe` / `RenderCameraRenderTargets` |
| 10133 | ApplicationRender.cpp | `} // namespace dx12e`(ほかの TU は同じ行を自分で閉じる) |

分割後の行数(コメントと include を含む): ApplicationRender.cpp 3,051 / FrameCommands 1,742 / ScenePass 1,017 / PrepareFrame 784 / DrawList 714 / ShadowPasses 644 / ImGuiFrame 643 / PostChain 597 / FrameConstants 583 / ProbeCapture 272 / Internal.h 231。
`RenderView`(2,067 行)の細分は今回はしていない。

新しい描画コードは、関係するテーマのファイルへ足す(`Render` の入口や `RenderView` に積み増さない)。共有する型・補助関数が要るときは ApplicationRenderInternal.h に置く(Application.h は触らない)。
