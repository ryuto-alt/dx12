# ビルド / テストを速くする仕組み(2026-12。feature/build-speed)

数値は末尾の表(2026-12-14 の実測)。

## 1. ccache(全 worktree 共有)
- `cmake/UnoCcache.cmake`。ccache が PATH にあれば configure 時に自動で有効。`-DUNO_CCACHE=OFF` で無効。
- 置き場 `%USERPROFILE%\.cache\uno-ccache`(`UNO_CCACHE_DIR` 環境変数 / `-DUNO_CCACHE_DIR=` で変更)。上限 25G。設定は同フォルダの `ccache.conf`(configure が書く)。
- 設定: `CCACHE_BASEDIR=%USERPROFILE%`、`hash_dir=false`、`sloppiness=pch_defines,time_macros`(PCH の /Yc /Yu つき TU もキャッシュ)、`msvc_utf8=false`。
- デバッグ情報は /Z7(ccache が扱えるのは /Z7 のみ)。命中した obj のデバッグ情報には、キャッシュを作った worktree の絶対パスが残る(実行結果には影響しない)。
- `msvc_dep_prefix` は CMake が検出した接頭辞(日本語: `メモ: インクルード ファイル:`)を ccache.conf へ書く。ずれると命中した obj の依存が ninja に渡らず `#deps 0` になる。
- 配布物 / 性能計測のビルドで使いたくなければ `-DUNO_CCACHE=OFF`。
- 実測で見つけた 3 つの落とし穴(どれも対処済み):
  1. assimp の `ASSIMP_BUILD_USE_CCACHE=ON`(既定)が全ターゲットの RULE_LAUNCH_COMPILE に素の ccache を二重に付け、外側が `cmake -E env ...` をコンパイラ扱いして **全 TU が uncacheable(2847 件)**。`src/resource/CMakeLists.txt` で OFF。
  2. assimp は `/MP` を足し、ccache は /MP つきを扱えない。ccache 使用時だけ assimp 配下のターゲットから外す(ninja が並列化するので不要)。
  3. ccache は MSVC のプリプロセスに `-utf-8` を足し、`/source-charset:utf-8` を持つ TU(assimp)で cl が D8016 で落ちて preprocessor_error。`msvc_utf8=false`。
- **同じパス**での clean 再ビルド: 1221 件中 100% 命中、66 秒(コンパイル全部。リンク込み)。ブランチ切替・revert・同じ build dir を消した再構築に効く。
- **別パス(別 worktree)**: 命中は 46%(560 / 1221)、ビルド 588 秒。命中するのは assimp(247)と PCH を使わない TU だけで、**PCH を使う TU(ライブラリ + 共有 PCH のテスト)は別パスでは命中しない**。
  原因(ccache の入力を diff して確認): ① 引数の `-I<絶対パス>` がそのままハッシュされる(base_dir は MSVC の引数では効かない)② PCH の /Yc は `cmake_pch.cxx` が絶対パスの `cmake_pch.hxx` を include し、プリプロセス結果の `#line` もバックスラッシュが二重で base_dir の置換が当たらない ③ /Yc が外れると作り直された .pch のバイト列が変わり、/Yu を使う全 TU の鍵が変わる。
  → 「別 worktree で最初の clean ビルドが速くなる」効果は PCH 構成では出ない(同じパスでの再構築には効く)。解決するなら PCH を捨てる(コールドが遅くなる)か、ビルドのパスを揃える必要があり、今回は見送り。
- 本体 `dx12\build\release` と `dx12-wt\<名前>\build\release` の間も同じ理由で合わない。
- `tools/build.ps1` は終了時に「ccache: N hits / M misses」を表示(ビルド前後の差。同時に走る他のビルドも混ざる)。

## 2. -j 方針(tools/build.ps1 / tools/ctest.ps1)
- build.ps1(枠 1): 操作中 = min(12, 論理コア/2)・BelowNormal(従来どおり)。離席中(最後の入力から `DX12_BUILD_IDLE_MIN` 分、既定 10)= 論理コア-4(i7-14700F で 24)。
  どちらも「空き物理メモリ / 1.5GB」(`DX12_BUILD_GB_PER_JOB` で変更)で頭打ち。選んだ値と理由は `[build] jobs=N (...)` に出る。枠 2 以降・E コア枠・明示 `-Jobs` は従来の値(メモリの頭打ちだけ適用)。
- ctest.ps1(CPU テスト): 離席中 = 論理コア-4・コア固定なし。操作中 = 10 本・E コア固定(従来どおり)。空きメモリ / 0.75GB で頭打ち。`[ctest] cpu jobs=N (...)` に出る。

## 3. テストの PCH
- `cmake/UnoDevBuild.cmake` の L13。`UnoTestPch`(OBJECT。src/pch.h を 1 回だけコンパイル)を、条件に合うテスト exe が `REUSE_FROM` で共有。configure ログに「テスト PCH: N 本が共有、M 本は対象外」。
- 条件: ソースが全部 .cpp / `DX12_COMPILE_OPTIONS`(/bigobj 含む)と `DX12_COMPILE_DEFS` が付いている / /fsanitize・/Zi を使わない / **Core へ(PUBLIC で)繋がり、imgui::imgui へは繋がらない** / プロパティ `UNO_NO_TEST_PCH` が無い。外したいテストは `set_target_properties(<t> PROPERTIES UNO_NO_TEST_PCH ON)`。
  - Core に繋がらないテストは spdlog / fmt の -D が揃わず C4651、PCH の windows.h / entt がテスト内の独自定義とぶつかる(実測: 全部入れると 35 本が落ちた)。
  - imgui へ繋がるテストは、vcpkg の imgui の `-DIMGUI_ENABLE_FREETYPE`(=1)と imconfig.h の値なし定義が PCH 読み込み時に C4005 になる(/wd では消せない)ので対象外。
  - 共有するテストには `/wd4651 /wd4652 /wd4005` を足す(/openmp など INTERFACE のオプション差は現在のオプションが優先され、PCH はそのまま使われる)。
- `-DUNO_TEST_PCH=OFF` で全部やめる。スタンドアロン(`cmake -S tests`)は影響を受けない。
- 現在 96 本が共有、181 本が対象外。windows.h のマクロ(`near` / `far`)で落ちたのは `text_diff_test.cpp` の 1 本(変数名を変えた)。

## 4. 開発リンク(UNO_DEV_LINK)
- `tools/worktree_setup.ps1` は全 worktree で `-DUNO_DEV_LINK=ON`(/INCREMENTAL /OPT:NOREF /OPT:NOICF)。以前はレーンだけだった。
- 本体の `build\release`(統合・installer・build_game の元)、`tools/gate_configure.ps1`(`-DUNO_DEV_LINK=OFF` を明示)、`tools/nightly.ps1`(同)は最適化リンクのまま。CMake の既定も OFF。
- 配布物・性能計測は UNO_DEV_LINK=OFF のビルドディレクトリで作る。

## 5. Defender 除外
```
pwsh -NoProfile -File tools\dev\Set-DefenderBuildExclusions.ps1            # 追加(UAC が出る)
pwsh -NoProfile -File tools\dev\Set-DefenderBuildExclusions.ps1 -Remove    # 外す
pwsh -NoProfile -File tools\dev\Set-DefenderBuildExclusions.ps1 -List      # 表示だけ(昇格しない)
```
対象は `dx12\build`、`dx12-wt\*\build`、`.cache\uno-ccache` の 3 つだけ(プロセス・ソース・Downloads は入れない)。

## 6. ScriptEngine.cpp の分割
`ScriptEngine.cpp`(5950 行・120 秒)の `RegisterBindings` / `RegisterPhysicsBindings` / `RegisterEventsBinding` / `RegisterNetworkBindings` の本体を、そのまま(逐語)テーマ別の TU へ移した:
`ScriptEngineBindCore.cpp`(Vec3 / Transform / Light / Entity)、`BindScene`、`BindGame`(Input〜ゲーム内 UI)、`BindFx`(fx / time / Sequence / post / shader)、`BindPhysics`、`BindEventsNet`。
共有の include と補助関数は `ScriptEngineBindCommon.h`。登録の順序は元のまま。ScriptEngine.h に private 関数 4 つの宣言を足しただけ。SceneSerializer.cpp / Application*.cpp は触っていない(統合との衝突回避)。

## 7. 反復用 ctest
- 遅い上位 7 本に `slow` ラベル(UpdateApplyTests / MatGraphG2cGpuTests / SplashAvPyTests / SplashMaterialTests / LazyFeatures / GameBootSplash / ForwardShadeTests)。
- `tools/ctest.ps1` の既定 = `-Changed`(変更に関係するテストだけ)+ gpu / ui / slow を除外。`-All`(全件 + slow)/ `-Slow` / `-R`(名前指定)/ `-Gpu` / `-Ui` / `-StrictRed` / `-N` / `-Plan` のどれかがあれば従来どおり。`DX12_CTEST_NO_CHANGED=1` で既定の -Changed をやめる。
- 統合・ゲートは `-StrictRed` か `-Gpu -Ui`(slow を含む)または `-All`。

## 8. worktree のプール(R1。2026-12-15)
新しい worktree の初回ビルドは ccache が当たらず 10〜17 分(§1)。レーン外の作業(リファクタ・調査・レビュー・単発の修正)は固定パスの `dx12-wt\pool-<N>` を借り、ブランチだけ切り替えて build/ を使い回す(ninja の増分 + 同じパスの ccache 100% 命中)。
`pwsh tools/worktree_pool.ps1 -Action Status|Acquire|Release|Init`。使用中の印・他セッションが使用中のスロットは取らない仕様は docs/PARALLEL_WORK.md §2.1。

## 9. 再コンパイルの重さの順位表(R0。tools/bench/header_cost.mjs)
`node tools/bench/header_cost.mjs --dir build/release --top 30 [--md] [--json out.json]`(vcvars 済みのシェルで。`ninja -t deps` と `.ninja_log` を読むだけで、ビルドは走らせない)。
重さ = そのヘッダを(推移的に)含む TU 数 × その TU のコンパイル時間(`.ninja_log` の end - start)の合計 = 「そのヘッダを 1 行変えたとき、-j1 換算で再コンパイルに掛かる秒数」。
他のビルドと並走した計測は時間が膨らむので、順位の比較用(絶対値ではない)。`#deps 0` の TU があれば警告する(その TU はヘッダ変更を拾わない)。

## 10. 増分ビルドの計測(R0。tools/bench/incremental_bench.ps1)
代表の 6 種(Components.h の 1 部品 / Application.h / EditorContext.h / Scene.h / GraphicsDevice.h / ScriptEngine.h)の末尾に `namespace dx12e_bench { inline constexpr int kTouch = <乱数>; }` を足し、`CCACHE_DISABLE=1` で `build.ps1 -Tests -Jobs 4` を測る(コメントだけの変更だと ccache が命中して測れない)。
測り終えたら `git checkout` で戻し、測らずに建て直す(ccache 有効。直前の基準ビルドで保存済みの TU は命中する)。再コンパイルした TU 数は ninja の `[N/M]` の N。
`pwsh tools/bench/incremental_bench.ps1 [-Case Components,Scene] [-Jobs 4] [-OutJson f.json]`。リファクタの前後は同じ時間帯・同じ -Jobs で比べる。

## 計測(2026-12-14。i7-14700F、-Tests 全ターゲット 1805 ステップ。どれも操作中に近い状態で実測)
| 項目 | 前(.ninja_log の実測) | 後 |
|---|---|---|
| clean ビルド(cold ccache) | 8〜10 分 (-j12) | 17 分 24 秒 ★1 |
| clean ビルド(別パス・warm ccache) | 同上 | 9 分 48 秒(命中 46%) |
| clean ビルド(同じパス・warm ccache) | 同上 | 約 1 分 5 秒(命中 100%) |
| 増分: src/core/AtomicFile.cpp を 1 行変更(-Tests) | | 18 秒(8 TU。リンクは 3 秒) |
| 増分: src/scripting/ScriptEngine.h を 1 行変更(-Tests) | | 224 秒(93 TU。ヘッダを足す側なので避けられない) |
| DX12Engine / GameRuntime のリンク | 9 秒 / 16 秒 | フル 14 / 13 秒、増分 3.0 / 2.7 秒(UNO_DEV_LINK) |
| ctest 反復(既定: slow / gpu / ui 除外、-j24) | 全件 908 秒 | 81 秒(268 件) |
| ctest 全件(-All、slow 込み、gpu / ui 除外、-j24) | 908 秒(gpu / ui 込みの旧計測) | 143 秒(272 件、全部緑) |

★1 cold の計測は、別のビルドが枠 1 を持っていたため **枠 2(E コア固定・Idle 優先度・-j10)** で走った。-j12 / 通常の CPU での比較ではない。
  「前」の 8〜10 分と比べるなら、ccache の cold(= 通常ビルドに ccache の書き込みが乗る)は PCH 込みでもこの差は枠の条件によるもので、同条件の旧構成での再計測はしていない。
- ScriptEngine.cpp の分割後も、全ビルドでコンパイルエラーは出なかった。
- ccache の命中数は `tools/build.ps1` の `[build] ccache:` 行で見る。
- 全件 ctest の NOT RUN は VfxBakePyTests / ParityHarnessPyTests(Python の依存が無い環境スキップ。従来どおり)。
- 遅い上位 7 本の待ち: UpdateApplyTests(93 秒)は更新の適用バッチの「プロセス終了待ち + 再試行」そのものが検査対象(`ms >= 2500` を確かめる)で、固定待ちを削ると意味が変わるので触っていない。他(SplashMaterial / ForwardShade / MatGraphG2c / SplashAvPy)は sleep ではなく計算・GPU・Python 側の時間。

## 11. ビルド高速化リファクタ R0〜R3 の結果(2026-12-15、refactor/build-speed)

計測はサブ PC で、他セッションのビルドと同居した状態(-Jobs 4、CCACHE_DISABLE=1)。**壁時計はぶれる**ので、決定的な値(ステップ数・-j1 換算の秒)も併記する。

### 11.1 再コンパイル順位表(上位。-j1 換算の秒。TU 1226 件)

| ヘッダ | 前: TU 数 | 前: 秒 | 後: TU 数 | 後: 秒 |
|---|---|---|---|---|
| core/Types.h | 553 | 3989 | 553 | 3118 |
| renderer/ShadingExt.h | 267 | 3387 | 237 | 2370 |
| ecs/Components.h | 234 | 3248 | 90(傘。部品は個別行) | 1373 |
| ecs/components/Transform.h(最多の部品) | - | - | 225 | 2278 |
| ecs/components/Terrain.h | - | - | 200 | 2205 |
| ecs/components/UIButton.h(少ない部品) | - | - | 106 | 1572 |
| terrain/SculptMesh.h | 152 | 2805 | 66 | 1084 |
| renderer/DdgiVolume.h | 149 | 2765 | 62 | 998 |
| renderer/foliage/SceneWind.h | 149 | 2771 | 60 | 1028 |
| renderer/HiZMath.h / FoliageMath.h | 157 / 153 | 2805 / 2780 | 87 / 83 | 1249 / 1224 |
| scene/Scene.h | 147 | 2763 | 147 | 1918 |
| editor/EditorContext.h | 135 | 2224 | 135 | 1510 |
| graphics/GraphicsDevice.h | 140 | 1710 | 140 | 1270 |
| core/Application.h | 70 | 1694 | 70 | 1133 |

全 TU の合計コンパイル時間(-j1 換算)は 6123 秒から 5251 秒(測定時の負荷差を含む)。

### 11.2 増分ビルド(ヘッダに 1 行足して -Tests をビルド)

| ケース | 前: 秒 / ステップ | 後: 秒 / ステップ |
|---|---|---|
| Components(前は Components.h、後は部品 Terrain.h) | 1590.7 / 382 | 613.7 / 346 |
| ComponentsHot(Transform.h。最多の部品) | - | 651.1 / 373 |
| ComponentsLeaf(UIButton.h。少ない部品) | - | 470.0 / 251 |
| Application.h | 402.6 / 211 | 355.7 / 211 |
| EditorContext.h | 797.6 / 274 | 453.8 / 274 |
| Scene.h | 673.4 / 289 | 549.8 / 289 |
| GraphicsDevice.h | 882.9 / 268 | 363.8 / 268 |
| ScriptEngine.h | 687.3 / 142 | 423.2 / 142 |

注意: 前後で他セッションの負荷が違うため、秒の差の一部は負荷差。**ステップ数が決定的な指標**で、効果が出たのは Components(382 から 251〜373)だけ。
Application / EditorContext / Scene / GraphicsDevice / ScriptEngine のステップ数が同じなのは R3 でそれらのヘッダ自体の被依存を減らしていないため(R3 は Scene.h が引いていた設定型を小ヘッダへ分離し、SculptMesh / DdgiVolume / SceneWind を引く TU を 150 前後から 60 前後へ減らした)。
Application TU 群は ApplicationInternal.h(約 200 include のハブ)経由で傘ヘッダを引くため、部品を触っても再コンパイルされる。ここは R4(docs/REFACTOR_R4_DESIGN.md)の担当。

### 11.3 テスト(R3 完了時、開始時点と比較)

- Release /W4 /WX の -Tests ビルド: 成功、`#deps 0` は 0
- ctest -All: 開始時 273 件中 271 通過(SplashGameSelftest と LookdevCheckUnit が赤)。R3 後は 272 通過(SplashGameSelftest のみ赤。LookdevCheckUnit は今回通った)。新規の赤なし
- golden_core(19 シーン): 開始時も R3 後も解像度差で全件 FAIL(サブ PC のネイティブ 878x494 と基準 960x540)。出力 PNG 38 枚の SHA-256 は開始時と R3 後で完全一致(絵は変わっていない)

## 12. R4(Application.h を薄くする)の計測(2026-12-15、サブ PC、-Jobs 4、CCACHE_DISABLE=1、`tools/bench/incremental_bench.ps1`)

ケース = 「ヘッダの末尾に `namespace dx12e_bench { inline constexpr int kTouch = <乱数>; }` を足して `build.ps1 -Tests` を測る」(メンバを 1 個足したのと同じ再コンパイル範囲)。ステップ数 = ninja の `[N/M]` の N(決定的な指標)。秒は他セッションのビルドと同居していて**ぶれる**。

| 段 | ケース | 秒 | ステップ(N) | メモ |
|---|---|---|---|---|
| R3 後(参考。§11.2) | Application.h に 1 行 | 355.7 | 211 | 負荷の違う別の時間帯 |
| **段 0**(SubsystemSet の土台のみ。メンバは 1 個も移していない) | Application.h に 1 行 | 636.3 | 217 | 基準。+6 ステップは `core/sub/SubsystemSet.cpp` の分とリンク。秒は同居したビルドの分だけ重い |

- 段 0 はメンバを 1 個も動かしていないので、Application.h を 1 行変えたときの再コンパイル範囲は R3 から変わらない(+6 ステップ)。効果が出るのは段 1 以降(State を `core/sub/XxxState.h` へ移す)。
- 段 0 の時点で `Application.h` を触ると、SubsystemSet.cpp(1 TU)が増えるだけ。

### 12.1 段 1(Play。PlayState へ 4 メンバを移した後)

| 段 | ケース | 秒 | ステップ(N) | メモ |
|---|---|---|---|---|
| 段 0(上の表) | Application.h に 1 行 | 636.3 | 217 | 基準 |
| **段 1** | Application.h に 1 行 | 361.6 | 218 | 同じ -Jobs 4 / CCACHE_DISABLE=1。ステップ数はほぼ同じ(Application.h を触ると全 Application TU が建て直る構造は段 1 では変わらない。PlaySession.h / ActionMap.h を Application.h が引かなくなっただけ) |
| **段 1** | `core/sub/PlayState.h` に 1 行 | 146.8 | 155 | 新規。段 0 には無いケース。PlayState.h を include する 16 TU + SubsystemSet.cpp と、PlaySession.h / ActionMap.h を使っていた他の TU(ScriptEngine 系のテスト等)ぶん |

- 比べるのはステップ数。秒は他セッションのビルドとの同居でぶれる(段 0 が重く出たのはそのため)。段 1 の Application.h は他の負荷が低い時間帯だった。
- PlayState.h の 155 ステップは compile + link の合計(内訳は未分解)。PlayState.h を include する TU は Application 系 16 + SubsystemSet.cpp だけで、残りは Core ライブラリが変わったことによる再リンク(テスト exe を含む)と推測している。**段 2 以降で State を足すほど、State を触って再コンパイルされる範囲はその State の利用 TU に絞られる。**
- bench の `Application` ケースが 2 回続けて「リンク(DX12Engine / GameRuntime の Bundling)の直後に ninja が止まる」失敗を出した(原因は未特定。同じ状態を手動で建てると成功。一過性)。この表の Application の値は手動で同じ手順(`CCACHE_DISABLE=1`、Application.h の末尾に kTouch、`build.ps1 -Tests -Jobs 4`)を走らせた結果。
- `tools/bench/incremental_bench.ps1` に `-Case PlayState` を足した(今後の段も同じ形で State のヘッダを測れる)。

### 12.2 段 2(Mcp 状態。McpIoState / McpJobState へ 29 メンバを移した後)

| 段 | ケース | 秒 | ステップ(N) | メモ |
|---|---|---|---|---|
| 段 1 | Application.h に 1 行 | 361.6 | 218 | 前節 |
| **段 2b 後** | Application.h に 1 行 | 415.5 | 217 | 同じ -Jobs 4 / CCACHE_DISABLE=1。Application TU 群が全部建て直る構造は変わらない(ステップ数は 1 差) |
| **段 2b 後** | `core/sub/McpIoState.h` に 1 行 | 169.3 | 159 | 新規。McpIoState.h を include する 20 TU + SubsystemSet.cpp と、ヘッダを引くテスト等の再リンク |
| **段 2b 後** | `core/sub/McpJobState.h` に 1 行 | 159.0 | 154 | 新規。McpJobState.h を include する 15 TU + SubsystemSet.cpp と、再リンク |

- ステップ数は決定的。秒は他セッションの負荷でぶれる(段 1 の Application.h 361.6 秒より重く出たのは、このときサブ PC に W3 のビルドが同居していたため)。
- McpIoState.h / McpJobState.h を触っても Application.h を触るより約 60 ステップ少ない(Application TU 群ではなく利用 TU だけが建て直る)。ただし Application 系 TU はほぼ全部が MCP の State を使うので、Application.h の 217 に対して 154〜159 と、まだ「全部」に近い。**Application 系の TU を MCP を使わない側から分ける(ApplicationInternal.h の縮小)まで、これ以上は下がらない**。
- Application.h から McpMeta.h / McpUndoTrack.h の include を外したが、Application.h を include する TU が少ない側(エディタのパネルなど)には効いたが、Application 系 TU は ApplicationInternal.h 経由で同じ 2 本を引き直すので Application.h のステップ数は動かない。
- 段 1 のとき 2 回落ちた bench の `Application` ケースの「リンク直後の停止」は、今回は 3 ケースとも再現しなかった(調べていない)。

### 12.3 段 2 のテスト・ゴールデン

- Release /W4 /WX の -Tests ビルド: 2a・2b とも成功、`#deps 0` は 0
- ctest -All(サブ PC): 2a は 271 件中 3 件赤(SplashGameSelftest / UiTokenLintTests / LookdevCheckUnit。すべて既知)。2b は 4 件赤(上の 3 件 + LuaProfileTests。LuaProfileTests は単独で再実行すると 3 秒で通る＝負荷時の一過性)
- golden_core(19 シーン): 基準 7a3b31ba(v3.4.0)でビルドした出力と 2b の出力で、PNG 38 枚の SHA-256 が完全一致(絵は変わっていない)。基準画像との比較は R3 と同じく解像度差で全件 SKIP

### 12.4 段 3・4(VG / GpuInst / Project / Build / Git を State へ移した後。2026-12-15、サブ PC、-Jobs 4、CCACHE_DISABLE=1)

`tools/bench/incremental_bench.ps1` に「コンパイルされた .obj の数」(ninja の `Building CXX object` 行)の列 `Compiles` と、`VgState` / `GpuInstState` / `ProjectState` / `BuildState` / `GitState` のケースを足した。
Core を変えると約 140 本のリンクが必ず走る(ステップ数の大半はこれ)ので、R4 の効果はコンパイル数で見る。

| 段 | ケース | 秒 | ステップ(N) | コンパイル(.obj) | メモ |
|---|---|---|---|---|---|
| 段 0 / 1 / 2 | Application.h に 1 行 | 636.3 / 361.6 / 415.5 | 217 / 218 / 217 | (記録なし) | 前節までの値。当時は .obj の数を数えていなかった |
| **段 4b 後**(段 3・4a・4b をすべて移した後) | Application.h に 1 行 | 399.6 | 217 | **75** | Application.h を include する Application 系の TU 群と SubsystemSet.cpp、エディタ側の TU(内訳は未分解) |
| **段 4b 後** | `core/sub/GitState.h` に 1 行 | 80.2 | 143 | **5** | GitState.h を include する TU(ApplicationProject / GitUi / Application / mcp の Git と SubsystemSet.cpp) |
| **段 4b 後** | `core/sub/VgState.h` に 1 行 | 83.0 | 143 | **5** | ApplicationVg / Render / Pipeline / mcp の Editor と SubsystemSet.cpp |
| **段 4b 後** | `core/sub/GpuInstState.h` に 1 行 | 88.7 | 145 | **7** | ApplicationInstanceGpu / Render / Project / Application / mcp の LaneC・Validate と SubsystemSet.cpp |

- State のヘッダを 1 行変えたときの再コンパイルは 5〜7 本(残り約 138 ステップはリンク)。Application.h を 1 行変えたときの 75 本より 1 桁少ない。足し口を State に寄せる狙いどおりに効いている。
- ステップ数は決定的。秒は他セッション(W3 のビルド)との同居でぶれる。Application.h の秒は段 1 の 361.6 とほぼ同じで、**Application.h を触ると全 Application TU が建て直る構造は R4 では変わらない**(R4 の成果は「触らずに済む足し口を作ること」)。
- 段 3・4 で Application.h から外した include: `renderer/vg/VgGpuTypes.h` / `core/ApplicationGpuInstance.h` / `project/Project.h` / `project/GitStatusService.h`(GitIntegration.h・GitParse.h・`<thread>` などを連れていたもの)。Application.h を include するだけの TU(エディタのパネルなど)は、これらを直接 include する必要が出た所だけ足した(ビルドで赤くならなかった)。
- Core.lib の LNK1235(COFF シンボル テーブルが壊れている)が、段 3 と段 4a の初回ビルドで 1 回ずつ出た(GameRuntime / DX12Engine のリンク)。`Core.lib` を消して同じコマンドを再実行すると通った(段 4b は 1 回で通った)。原因は §12.8(増分リンクの .ilk。lib を消す必要はない。build.ps1 が自動で建て直す)。

### 12.5 段 3・4 のテスト

- Release /W4 /WX の -Tests ビルド: 3 コミットとも成功、`#deps 0` は 0
- ctest -All -StrictRed(サブ PC): 3 コミットとも 280 件中 278 件合格。赤は UiTokenLintTests / SplashGameSelftest の 2 件だけ(既知)。LookdevCheckUnit は今回通った(npm ci 済み)。

### 12.6 段 7(MCP 登録の自由関数化。全 36 グループ移行後。2026-12-15、サブ PC、-Jobs 4、CCACHE_DISABLE=1)

`incremental_bench.ps1` に `McpRegisterList`(登録表の末尾へコメント 1 行。.inc は X マクロの中で展開されるので namespace 行は足せない)と `McpNewGroup`(中身の無い `ApplicationMcpBench.cpp` + 表に `MCP_REGISTER(Bench)` + `core/CMakeLists.txt` に 1 行 = 再 configure を含む)のケースを足した。

| ケース | 秒 | ステップ(N) | コンパイル(.obj) | メモ |
|---|---|---|---|---|
| Application.h に 1 行 | 301.4 | 218 | **76** | 段 4b 後(399.6 秒 / 217 / 75)とほぼ同じ。+1 本は段 7 で増えた `McpContext.cpp`(Core)。Application.h を触ると Application 系 TU が建て直る構造は変わらない |
| `core/sub/GitState.h` に 1 行 | 91.7 | 143 | **5** | 段 4b 後と同じ(80.2 秒 / 143 / 5) |
| `core/mcp/McpRegisterList.inc` に 1 行 | 172.5 | 172 | **34** | 表を展開する TU(`McpRegistrar.h` を include する MCP の TU 全部 + ApplicationMcp.cpp)。Application.h(76)の半分以下だが、State(5)よりは多い |
| 新しい MCP グループを 1 つ足す(+ CMake 再 configure) | 271.9 | 177 | **37** | 新しい .cpp 1 本 + 表の展開 TU。**Application.h は触らない**。ステップ数は §12.8 の LNK1235 の自動復旧(.ilk を消して建て直し)を含む。復旧なしの 1 回目は 82 ステップ・37 コンパイルで LNK1235 で止まった |

- 段 7 以前は、新しい MCP グループを足すと Application.h に宣言 1 行(`RegisterMcpXxxMethods()`)を足す必要があり、**76 本のコンパイル**だった。段 7 後は表(34 本)と新しい .cpp(1 本)だけで、Application.h の 76 本を避けられる。
- 秒はサブ PC の他セッションのビルドと同居してぶれる。比べるのはステップ数・コンパイル数。

### 12.7 R4 全体のまとめ(段 0〜7)

「Application.h に 1 行」「State.h に 1 行」をヘッダごとに測り、**同条件**(サブ PC、-Jobs 4、CCACHE_DISABLE=1、`incremental_bench.ps1`、`build.ps1 -Tests`)の項目と条件が違う項目に分ける。

**同条件(秒は他セッションの負荷でぶれるのでステップ数とコンパイル数で見る)**

| 段 | Application.h に 1 行(ステップ / コンパイル) | State.h に 1 行(ステップ / コンパイル) |
|---|---|---|
| R3 後(参考。別の時間帯・別の PC 負荷) | 211 / 記録なし | - |
| 段 0(土台のみ) | 217 / 記録なし | - |
| 段 1(Play) | 218 / 記録なし | PlayState 155 / 記録なし |
| 段 2b(Mcp 状態) | 217 / 記録なし | McpIoState 159 / 記録なし、McpJobState 154 / 記録なし |
| 段 4b(VG / GpuInst / Project / Build / Git) | 217 / 75 | GitState 143 / 5、VgState 143 / 5、GpuInstState 145 / 7 |
| 段 7 後 | 218 / 76 | GitState 143 / 5 |
| 段 5 後(Lighting。master v3.4.2 取り込み後。§12.10) | 218 / 76 | LightingState 146 / 8 |
| **段 6 後(Loading。§12.12)** | **218 / 76** | **LoadingState 151 / 13** |

**条件が違う項目**

- コンパイル数の列は段 4b(12.4)から測り始めた。段 0〜2b は「記録なし」(ステップ数だけ)。
- 段 1〜2b の State のステップ(155 / 159 / 154)は、当時 State を include する TU がまだ多かった時点の値。段 3・4 以降の State(143〜145)とは、State を include する TU の数が違う(State の中身が小さいほど、リンクの約 138 ステップを除いた**コンパイルは 5〜7 本**に絞れる)。
- 秒は段ごとに他のビルドの同居状況が違う(段 0 が 636 秒、段 7 が 301 秒など)。**秒どうしは比べない**。
- 段 7 の `McpRegisterList` / `McpNewGroup` は新しいケースで、段 6 以前には対応する値がない(段 7 前は新しい MCP グループを足すのに Application.h を触る必要があった=Application.h のケースがそのまま対応する)。

**まとめ**

- 「State に足す」変更は、Application.h を触る場合の **76 本のコンパイルに対して 5〜7 本**で済む(1 桁少ない)。
- 「MCP グループを足す」変更は、Application.h を触らずに **37 本**(新しい .cpp + 登録表の展開 TU)。
- Application.h そのものを触ったときの再コンパイルは R3 から変わらない(約 76 本・217 ステップ)。R4 の成果は、足し口を Application.h の外へ作ったこと。

### 12.8 LNK1235(COFF シンボル テーブルが壊れている)の原因

**原因: 開発リンク(UNO_DEV_LINK の `/INCREMENTAL`)の増分リンクと、CoreApp.lib / Core.lib の中身の構成の変化の組み合わせ。**ライブラリ自体は壊れていない。

- 再現手順(確実に再現する): `src/core/mcp/ApplicationMcpBench.cpp` を足し、`McpRegisterList.inc` に 1 行、`core/CMakeLists.txt` の CoreApp の一覧に 1 行(= `McpNewGroup` ケース)。その前に DX12Engine / GameRuntime が**フルリンク(.ilk を作り直した直後)**で建たれた状態から建てると、DX12Engine と GameRuntime の 2 本が `src\core\CoreApp.lib : fatal error LNK1235` で落ちる(`/DEBUG` で `/INCREMENTAL` の 2 本だけ。テスト exe は `/DEBUG:NONE` で出ない)。ccache の有無に関係なく出る(ccache あり・なし両方で再現)。
- 決め手:
  1. 落ちた直後に同じコマンドをもう一度流すと通る(ライブラリは作り直していない)。リンクが落ちると link.exe が .ilk を捨てるので、2 回目はフルリンクになる。
  2. 構成を変える前に `DX12Engine.ilk` / `GameRuntime.ilk` を消しておくと、1 回目から通る。
  3. 過去に「Core.lib / CoreApp.lib を消して再実行すると通った」のは、再実行したから通っただけ(ライブラリを消す必要はなかった)。
  4. メンバを**減らす**方向(元に戻す)では出ない。増分リンクで作った .ilk の状態から足したときも通った(1 回)。出るのは「フルリンクで作った直後の .ilk + ライブラリのメンバ追加」で、4 回中 4 回(.ilk を消した場合は 1 回中 0 回)。
- 否定できたもの: ccache(あり・なし両方で出る)、`/Z7`(ライブラリのサイズは 1.46GB で正常。同じライブラリで .ilk を消すだけで通る)、同時に走る別のビルドとライブラリの取り合い(ライブラリを作り直さない再実行で通る)、lib.exe の増分更新と ninja の restat(どちらもライブラリの中身ではなく .ilk を消すだけで直るので無関係。ninja / lib.exe の設定は読んだだけで未検証)。
- **直した**: `tools/build.ps1` がビルドの出力に `LNK1235` を見つけたら、`.ilk` を消して 1 回だけ建て直す(ビルドの出力はそのまま流しながら溜める。`[build] LNK1235 を検出...` を出す)。`McpNewGroup` ケースで 1 回目 LNK1235 → 自動の建て直しで成功(再現手順で確認)。link.exe 側の不具合の根本原因(.ilk が持つ入力ライブラリのメンバ表と新しい構成の食い違いと推測)は未特定。

- **pdb の 4GB 上限（LNK1140）**: 増分リンクのたびに `DX12Engine.pdb` / `GameRuntime.pdb` が太り、4GB に達するとリンクが落ちる（2026-12-25、サブ PC の pool-4 で実際に起きた。消して作り直すと 0.92GB）。`tools/build.ps1` は、成果物の pdb が 3GB を超えていたら、リンクの前にその pdb だけを `.pdb.fat` へどけ、新しい pdb ができたら消して `[build] … 消して作り直した` と 1 行出す。リンクし直さなかったときは元に戻す（シンボルを失わない）。

### 12.9 段 7 のテスト・manifest・ゴールデン(サブ PC)

- Release /W4 /WX の -Tests ビルド: 成功、`#deps 0` は 0。
- ctest -All -StrictRed: 280 件中 278 件合格。赤は UiTokenLintTests / SplashGameSelftest の 2 件だけ(既知)。
- MCP manifest: 7a3b31ba(v3.4.0)と最新(段 7 後)で `describe_mcp_manifest` を `--background` のエンジンから取り、**ファイルがバイト一致**(331 methods、`manifestHash` 91f4f68eccae1efd、引数スキーマ・並びを含む)。
- golden_core(19 シーン、PNG 38 枚): 7a3b31ba と最新で SHA-256 が **37/38 一致**。不一致の 1 枚は `mb_wheel.native.png`(ネイティブ解像度の絵)。縮小後の `mb_wheel.png` は一致している。**7a3b31ba 同士(同じビルドを 3 回撮る)でも 2 種類のハッシュが出る**(run1・2 が 4FDDA5C6…、run3 が 5B682865…。最新のビルドの出力は 5B682865…、7a3b31ba の 1 回目は 4FDDA5C6…)ので、`mb_wheel` は元から画素が揺れる非決定論のシーン(R4 の回帰ではない)。段 2b の比較では揺れなかっただけ。

### 12.10 段 5(Lighting を LightingState へ移した後。master v3.4.2 取り込み後。2026-12-15、サブ PC、-Jobs 4、CCACHE_DISABLE=1)

`LightingState`(`core/sub/LightingState.h`)へ移したのは `m_clusteredLighting` `m_clusterLights` `m_decalSystem` `m_decalAtlas*` `m_decalSrvDirty` `m_decalEntries` `m_decalGpu` `m_lightCookies` `m_iblCache` `m_iblParkedEnv*` `m_iblTick`(対応表は REFACTOR_MAP.md の R4 段 5)。`incremental_bench.ps1` に `LightingState` のケースを足した。

| ケース | 秒 | ステップ(N) | コンパイル(.obj) | メモ |
|---|---|---|---|---|
| Application.h に 1 行 | 347.4 | 218 | **76** | 段 7 後(301.4 秒 / 218 / 76)と同じ。Application.h を include する TU の数は変わらない |
| `core/sub/LightingState.h` に 1 行 | 93.4 | 146 | **8** | LightingState.h を include する 7 TU(Application / Pipeline / ReflectionProbe / Render / Scene / Vg / mcp の LaneC)と SubsystemSet.cpp(内訳は未分解) |

- Application.h から外した include は 4 本(ClusteredLightCulling.h / DecalSystem.h / LightCookieSystem.h / IblSetCache.h)。Application.h は 7a3b31ba の 2629 行・include 67 本から **2285 行・58 本**(段 4b 後は 2310 行・62 本)。
- Application.h に 1 行足したときの再コンパイルは 76 本のままで、R4 の狙い(足し口を Application.h の外に作る)どおり。Lighting の足し口は LightingState.h の 8 本。
- 外した 4 本のヘッダを Application.h 経由で拾っていた TU は `ApplicationAtmosphere.cpp`(`IblSetCache::MakeKey`)だけで、直接 include を足した。`ApplicationInternal.h` は `DecalSystem.h` を自前で include している(これは残した)。
- Core.lib の LNK1235 が初回ビルドで 1 回出て、build.ps1 の自動復旧(§12.8)で通った。

### 12.11 段 5 のテスト・manifest・ゴールデン(サブ PC)

- Release /W4 /WX の -Tests ビルド: 成功、`#deps 0` は 0。
- ctest -All -StrictRed: 280 件中 279 件合格。赤は SplashGameSelftest の 1 件だけ(既知)。UiTokenLintTests / LuaProfileTests は今回通った。DlssWiringCheck も通った(サブ PC は pwsh が PATH にあるため)。
- MCP manifest: `describe_mcp_manifest` を `--background` のエンジンから取り直して 331 methods、`manifestHash` 91f4f68eccae1efd。リポジトリの `manifest.snapshot.json`(master の v3.4.2)と**一致**(改行以外の差なし)。
- golden_core(19 シーン、PNG 38 枚): master v3.4.2(66eb1dbe)のビルドと段 5 のビルドの出力を SHA-256 で比べて **38/38 一致**(`mb_wheel.native.png` も今回は一致)。リポジトリ内の基準 PNG(960x540)とは、この環境の解像度(878x494)が違うため golden.mjs 自体は 19 件とも「ネイティブ解像度が基準と違う」で FAIL する。環境の差で、段 7 までと同じ。

### 12.12 段 6(Loading を LoadingState へ移した後。2026-12-15、サブ PC、-Jobs 4、CCACHE_DISABLE=1)

`LoadingState`(`core/sub/LoadingState.h`)へ移したのは `m_loadPipe`(シーン読み込みの状態機械 S0〜S6)、ロード演出(`m_loadingOverlay` `m_loadingConfig` `m_loadingOverlayRect` `m_loadOptStash`)、段階ロードのジョブ(`Application::SceneLoadJob` / `m_sceneLoadJob` / `m_loadingSceneRel`)、非同期先読み(`ScenePreloadJob` / `m_scenePreloadJob` / `m_pendingScenePreloadAsync` / `m_preloadedScenes` / `m_scenePreloadProgress` / `m_pendingScenePreloads`)。対応表は REFACTOR_MAP.md の R4 段 6。`incremental_bench.ps1` に `LoadingState` のケースを足した。

| ケース | 秒 | ステップ(N) | コンパイル(.obj) | メモ |
|---|---|---|---|---|
| Application.h に 1 行 | 381.9 | 218 | **76** | 段 5 後(347.4 秒 / 218 / 76)と同じ。Application.h を include する TU の数は変わらない |
| `core/sub/LoadingState.h` に 1 行 | 120.7 | 151 | **13** | LoadingState.h を include する 12 TU(Application / LazyFeatures / LoadingOverlay / LuaDebug / Playlog / Project / Render / Scene / SceneSwitchProfile / mcp の Mcp・McpEntity・McpLaneA)と SubsystemSet.cpp |

- Application.h: 7a3b31ba(v3.4.0)の **2629 行・include 67 本** → 段 5 後 2285 行・58 本 → **段 6 後 2195 行・58 本**。段 6 で外した include は `core/loading/SceneLoadPipeline.h` と `core/loading/LoadingOverlay.h`(重い方の 2 本)。代わりに `core/SceneAssetRef.h`(`SceneAssetRef` を独立ヘッダへ出したもの。`PreparedScene` が値で持つ)と `core/loading/LoadingConfig.h`(標準ライブラリだけ。`loading::OptionMap` のため)を足したので、本数は 58 のまま。前方宣言 `loading::SceneLoadPipeline` / `LoadRequest` / `OverlayRect` を追加。
- State のコンパイル数(13)が段 5 の 8 より多いのは、シーン読み込みの状態を見る箇所(`m_sceneLoadJob` の判定)が MCP・Render・Project・SceneSwitchProfile など 12 TU にあるため。Application.h の 76 本に対しては 1/6。
- 旧インラインの `SceneBuilding()` ほか 6 関数は State の完全型が要るので `ApplicationScene.cpp` へ移した(中身は同じ)。
- 段 6 の初回ビルド(-Tests)はコンパイルエラーなしで通った(LNK1235 も出ず)。

### 12.13 段 6 のテスト・manifest・ゴールデン(サブ PC)

- Release /W4 /WX の -Tests ビルド: 成功、`#deps 0` は 0。
- ctest -All -StrictRed: 280 件中 278 件合格。赤は SplashGameSelftest(既知)と LuaProfileTests の 2 件。**LuaProfileTests は性能の比(「重い Lua は集計 ON でも +15% 以内」)が並走時に +27.8% へぶれたもので、単独で再実行すると合格**(コードの回帰ではない)。実質 279/280。
- MCP manifest: `describe_mcp_manifest` を `--background` のエンジンから取り直して 331 methods、`manifestHash` 91f4f68eccae1efd。リポジトリの `manifest.snapshot.json` と**差なし**(`git diff` 空)。
- golden_core(19 シーン、PNG 38 枚): 段 5 までの master(378031ef 相当のビルド)と段 6 のビルドの出力を SHA-256 で比べて **38/38 一致**。基準 PNG との比較は、この環境の解像度(878x494)が基準(960x540)と違うため golden.mjs 自体は 19 件とも FAIL(環境差。段 5 までと同じ)。

## 13. R5(ApplicationRender.cpp を 10 本に分割)の計測(2026-12-16、サブ PC、-Jobs 4、CCACHE_DISABLE=1、`-Target DX12Engine`)

`docs/REFACTOR_MAP.md` の R5 を参照。関数を逐語で動かしただけ(`tools/refactor/verify_render_split.py` で確認)。

| 触るファイル | 分割前 | 分割後 |
|---|---|---|
| ApplicationRender.cpp(10,133 行の 1 本)→ ApplicationScenePass.cpp(1,017 行) | 53.0 s | 30.1 s |

- 分割前は ApplicationRender.cpp を touch した増分(リンクまで含む)。分割後は ApplicationScenePass.cpp を touch した増分。
- 分割後の ApplicationRender.cpp 自体も 3,051 行に減った。描画の下請けのどれかを直すと、その 1 本(600〜1,700 行)だけが再コンパイルされる。
- `#deps 0` は 0 件。ApplicationRenderInternal.h を変えると 10 本全部が再コンパイルされる(共有の include と入れ子型を持つため)。
