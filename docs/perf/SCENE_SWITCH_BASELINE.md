# シーン切替 ベースライン（段 0・最適化前）

計測日 2026-12-14 / ブランチ `feature/scene-load-unopak`（起点 69da9e96）/ Release ビルド / RTX 5060 / `--background`（窓なし・音なし）。
計測は `tools/bench/scene_switch_profile.mjs`（エディタ） と環境変数 `DX12E_SCENE_SWITCH_AUTO` / `DX12E_SCENE_SWITCH_OUT`（配布 Game.exe）で、
どちらも `src/core/ApplicationSceneSwitchProfile.cpp` の同じ計測を使う。ログには `SceneSwitch #n ...` の 1 行が出る。MCP は `scene_switch_profile`（op: start/status/result/cancel/arm/disarm/clear）。

## 用語と測り方

- 窓 = 切替の要求を受けたフレームから、構築を終えたフレームの**次の Present**まで（IBL ベイク・PSO を含む）。`total` はその時間（ms、中央値）。
- `要求→覆い`（BeginSceneLoadJob まで）、`staged`（要求→構築開始。非同期読込・事前ウォーム）、`build`（DoRuntimeSceneLoad 本体）、`entities`（SceneSerializer のエンティティ生成）。
- cold = プロセス起動後の最初の切替（OS ファイルキャッシュは消していない＝「プロセス内 cold」）。warm = 同じプロセスで訪問済みのシーンへ切替。
- n 回の中央値（プロセス 3 回起動 × 各 1〜3 回）。単位はすべて ms。`maxFrame` は窓内のメインスレッドのフレーム間隔の最大。`WaitIdle` は窓内の `CommandQueue::WaitIdle` の回数。
- 切替は [開始シーン → 対象 → 戻り先(開始シーン) → 対象 …] の往復。v7_proto が戻り先なので warm の v7_proto 行は「重いシーンへ戻る」切替。
- 計測は Play（runtime）モード。golden_core はカメラが無く Play できないためエディタ内切替（open_scene 相当）。
- 計測のオーバーヘッドは `loadprof::Tracking()` が立つ窓の間だけ。無効時は atomic bool 1 回の読みのみ（描画は変えていない）。

## 結果

### golden_core editor
| 切替 | n | total | 要求→覆い | staged | build | entities | luaRebuild/OnPlayStart/compile | physics | IBL | texDecode | maxFrame | p99Frame | WaitIdle | procCPU |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| cold: scenes/lookdev_grid.json (起動後 1 回目) | 1 | 62.8 | 0.6 | 0.5 | 35.5 | 25.4 | 0/0/0 | 0 | 23.3 | 0 | 38.2 | 38.2 | 2 | 23.6 |
| warm: scenes/lookdev_grid.json | 2 | 57.2 | 1.2 | 0.7 | 30.1 | 22.7 | 0/0/0 | 0 | 23.1 | 0 | 33.1 | 33.1 | 2 | 24.3 |
| warm: scenes/pbr_spheres.json | 3 | 40.8 | 0.4 | 0.3 | 11 | 4.3 | 0/0/0 | 0 | 22.6 | 0 | 17.1 | 17.1 | 2 | 11.6 |

### GroveLab runtime (editor Play)
| 切替 | n | total | 要求→覆い | staged | build | entities | luaRebuild/OnPlayStart/compile | physics | IBL | texDecode | maxFrame | p99Frame | WaitIdle | procCPU |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| cold: scenes/kart.json (起動後 1 回目) | 1 | 763.4 | 0.5 | 712.3 | 18.5 | 2.4 | 4.6/8.4/1.6 | 1.9 | 23.7 | 330.5 | 128.7 | 124.1 | 2 | 18416.5 |
| warm: scenes/kart.json | 2 | 57.7 | 0.6 | 16.7 | 12.4 | 1.8 | 2.9/4.9/1 | 1.7 | 22.8 | 0 | 16.9 | 16.9 | 2 | 19.4 |
| warm: scenes/grove.json | 3 | 55.1 | 0.6 | 0.4 | 20.7 | 5.6 | 2.7/10.5/1.2 | 1.3 | 27.4 | 0 | 26.1 | 26.1 | 2 | 25.8 |

### MidnightLive editor Play → midnight
| 切替 | n | total | 要求→覆い | staged | build | entities | luaRebuild/OnPlayStart/compile | physics | IBL | texDecode | maxFrame | p99Frame | WaitIdle | procCPU |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| cold: scenes/midnight.json (起動後 1 回目) | 3 | 111.7 | 1 | 56.8 | 20.6 | 1.6 | 4.4/6.5/1.8 | 1.2 | 22.8 | 27.5 | 34.8 | 34.2 | 7 | 72.5 |
| warm: scenes/midnight.json | 6 | 64.9 | 1.2 | 16.9 | 19.6 | 1.7 | 3.6/6.6/1.8 | 1.3 | 22.9 | 0 | 21.8 | 21.8 | 7 | 29.4 |
| warm: scenes/v7_proto.json | 9 | 158.5 | 0.6 | 33.9 | 76.5 | 17.4 | 2.6/40.4/12.5 | 1.3 | 23 | 0 | 80.4 | 79.2 | 3 | 111.5 |

### MidnightLive editor Play → main
| 切替 | n | total | 要求→覆い | staged | build | entities | luaRebuild/OnPlayStart/compile | physics | IBL | texDecode | maxFrame | p99Frame | WaitIdle | procCPU |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| cold: scenes/main.json (起動後 1 回目) | 3 | 93.1 | 1 | 0.2 | 10.8 | 0.8 | 4.3/0.2/0 | 1.3 | 22.8 | 0 | 63.8 | 63.8 | 7 | 50.9 |
| warm: scenes/main.json | 6 | 43 | 1.2 | 0.3 | 10.8 | 0.7 | 3.6/0.2/0 | 1.5 | 22.8 | 0 | 17.1 | 17.1 | 7 | 15.2 |
| warm: scenes/v7_proto.json | 9 | 158.1 | 0.5 | 33.8 | 76.2 | 16.9 | 2.5/40.7/12.5 | 1.2 | 22.9 | 0 | 80.3 | 79 | 3 | 110.3 |

### GameRuntime(配布ビルド) → midnight
| 切替 | n | total | 要求→覆い | staged | build | entities | luaRebuild/OnPlayStart/compile | physics | IBL | texDecode | maxFrame | p99Frame | WaitIdle | procCPU |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| cold: scenes/midnight.json (起動後 1 回目) | 3 | 140 | 1.2 | 69 | 21.1 | 1.7 | 4.5/7.6/2 | 1.4 | 22.7 | 30.8 | 45.7 | 44.7 | 7 | 88.8 |
| warm: scenes/midnight.json | 3 | 68.7 | 1.2 | 16.8 | 22.8 | 1.7 | 4.1/7/1.8 | 3.1 | 22.8 | 0 | 25.8 | 25.7 | 7 | 30.2 |
| warm: scenes/v7_proto.json | 6 | 471.1 | 0.6 | 253.6 | 170.2 | 25 | 3/44.1/12.4 | 1.5 | 24.2 | 91.1 | 172.2 | 163.5 | 3 | 743.7 |

### GameRuntime(配布ビルド) → main
| 切替 | n | total | 要求→覆い | staged | build | entities | luaRebuild/OnPlayStart/compile | physics | IBL | texDecode | maxFrame | p99Frame | WaitIdle | procCPU |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| cold: scenes/main.json (起動後 1 回目) | 3 | 105.8 | 1.5 | 0.3 | 12.2 | 0.9 | 4.8/0.2/0 | 1.6 | 23 | 0 | 71.1 | 71.1 | 8 | 57.7 |
| warm: scenes/main.json | 3 | 45.9 | 1.3 | 0.3 | 14.2 | 0.9 | 4.2/0.2/0 | 4 | 23.1 | 0 | 17.1 | 17.1 | 7 | 17.2 |
| warm: scenes/v7_proto.json | 6 | 442.8 | 0.5 | 247.8 | 172.9 | 26.6 | 2.7/43.4/12.3 | 1.6 | 24.1 | 90 | 174.9 | 169.9 | 3 | 717.6 |

stages の wall は窓内の合計。`luaRebuild/OnPlayStart/compile` は ms。compile は「追加の luaL_loadbufferx」で測った近似（safe_script は構文解析と実行が一体のため）。

## 内訳（代表値）

MidnightLive v7_proto への切替（warm でも 158 ms、配布ビルドは 443〜471 ms）:
- staged 34 / build 76（entities 17、Lua OnPlayStart 40 のうち compile 12.5、Lua 再構築 2.6）。窓の残りは IBL 23 ms と settle。
- 配布ビルドでは texDecode が毎回 90 ms 前後・staged が 250 ms に増える（下の「矛盾」参照）。
- 重いアセット（配布ビルド、1 回目の v7_proto）: `textures/v7_end/news_1989_1225.png` 76.5 ms、`v7_ui/memo.png` 55.6、`v7_ui/lore_notebook.png` 53.4、`v7_end/note_spread.png` 50.5。
- midnight cold の重い物: `textures/room/ui_crt_noise_0.png` 14 ms、`ui_tv_glass5.png` 13.6、`ui_edge_pulse.png` 8、`ui_glow.png` 6（計 22 枚 texDecode 27 ms）。
GroveLab kart cold（プロセス内 cold）: 763 ms。glb が支配（`course_props.glb` 125 ms、`course_ground.glb` 84、`course_trees_3.glb` 82、`course_road.glb` 59、`course_trees_0〜2` 各 42〜44、`kart_blue.glb` 35）。warm は 57 ms。
golden_core: シーンが小さく、IBL 23 ms と 76 個のメッシュ生成（lookdev_grid 25 ms）が主。

## WaitIdle 呼び出し元（窓内）

| 場所 | 回数/切替 | 時間 | 内容 |
|---|---|---|---|
| `ApplicationRender.cpp:2986`（BeginRenderFrame、スカイボックス/IBL ベイク） | 1 | 21.2〜21.4 ms | IBL の再ベイクの後ろ。全切替で毎回 |
| `ApplicationRender.cpp:2981`（同上、ベイク前） | 1 | 0.0〜0.5 ms | |
| `ApplicationCameraRt.cpp:19` | midnight で 5 回 / v7_proto で 1 回 / main で 5 回 | 0.01〜2.75 ms | カメラ RT（テレビ等）の作り直し |

WaitIdle 総数は 3（v7_proto）/ 7（midnight, main）/ 2（シーンに RT カメラが無いとき）。時間の 9 割以上は 2986 行の 21 ms。

## 設計書（r2）との照合

- P6「IBL ブロックの WaitIdle」: 確認。1 切替あたり必ず 1 回 21 ms（IBL ベイク 23 ms のほぼ全部が GPU 待ち）。`DoRuntimeSceneLoad` が `m_loadedSkyboxPath` と `m_skyboxDirty` を無条件で消すため、同じ環境マップでも毎回ベイクされる（P3）。
- 窓の最大フレームは midnight/main で 35〜64 ms、v7_proto で 80 ms（エディタ）〜 175 ms（配布）。フリーズ感は v7_proto への切替だけ。
- Lua: v7_proto の OnPlayStart 40 ms（うち compile 12.5 ms）。他は compile 2 ms 以下。Lua VM 再構築は 2.6〜5 ms。→ Lua の事前コンパイルは v7_proto だけ 12 ms の話で、§14 の Lua 項は優先度が低い。
- 物理 Shutdown/Initialize は 1.2〜4 ms（登録 0〜0.1 ms）。→ 物理の差分更新は不要（§14 の物理項は「やらない」側）。
- ★矛盾: 配布ビルド（Game.exe）で v7_proto へ戻る warm 切替が 443〜471 ms で、エディタの 158 ms の約 3 倍。texDecode が毎回約 90 ms 走り staged が 250 ms に増える（エディタでは textureHit 157・miss 0）。配布ビルドではテクスチャが warm で再デコードされている可能性が高い（キャッシュの効き方がエディタと違う）。原因は未特定（記録されたパスは build/game/assets/... だが game.pak も同梱されており、読込経路は未確認）。要追加調査。
- cold と warm の差は GroveLab のように glb が重いプロジェクトでは大きい（763 → 57 ms）が、MidnightLive は 112 → 65 ms（midnight）で小さい。MidnightLive の主コストは cold/warm によらず「IBL 21 ms + v7_proto のエンティティ生成/Lua 55 ms」。
- 「要求→覆い」は 0.5〜1.5 ms で無視できる。ただしフェード付き切替（fadeToScene）はフェード時間込みで測る仕様（計測は m_transitionTargetScene が立った時点から）。

## 制約・未計測

- OS ファイルキャッシュを落とした cold（ディスク初回）は未計測（管理者権限が要るため）。上の cold は「プロセス内 cold」。
- v7_spike は未計測。
- p50/p99 フレーム間隔は窓内のサンプルが 1〜数個しかなく、p99 は max とほぼ同じ。
- 生データ JSON は `%TEMP%\uno-measure\out` にあったが片づけで消した（再現は `node tools/bench/scene_switch_profile.mjs ...`）。
