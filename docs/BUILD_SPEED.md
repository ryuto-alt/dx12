# ビルド / テストを速くする仕組み(2026-12。feature/build-speed)

数値は「計測済み」「未計測」を分けて書く。未計測の欄は計測後に埋める(末尾の表)。

## 1. ccache(全 worktree 共有)
- `cmake/UnoCcache.cmake`。ccache が PATH にあれば configure 時に自動で有効。`-DUNO_CCACHE=OFF` で無効。
- 置き場 `%USERPROFILE%\.cache\uno-ccache`(`UNO_CCACHE_DIR` 環境変数 / `-DUNO_CCACHE_DIR=` で変更)。上限 25G。設定は同フォルダの `ccache.conf`(configure が書く)。
- `CCACHE_BASEDIR=%USERPROFILE%` + `hash_dir=false` で、worktree のパスが違っても鍵が合う。`sloppiness=pch_defines,time_macros` で PCH(/Yc /Yu)つきの TU もキャッシュする(micro テストで /Yc・/Yu とも命中を確認)。
- デバッグ情報は /Z7(ccache が扱えるのは /Z7 のみ)。命中した obj のデバッグ情報には、キャッシュを作った worktree の絶対パスが残る(実行結果には影響しない)。
- `msvc_dep_prefix` は CMake が検出した接頭辞(日本語: `メモ: インクルード ファイル:`)を ccache.conf へ書く。ずれると命中した obj の依存が ninja に渡らず `#deps 0` になる。
- 本体 `dx12\build\release` と `dx12-wt\<名前>\build\release` はビルドディレクトリの深さが違い、`vcpkg_installed` への相対パスが変わるので鍵が合わない。同じ深さの worktree 同士(dx12-wt の下のレーン)は合う。
- 配布物 / 性能計測のビルドで使いたくなければ `-DUNO_CCACHE=OFF`。
- assimp(FetchContent。247 TU・394 秒)は ccache の命中で worktree ごとの再コンパイルがほぼ無くなる(ソースは従来どおり本体の `_deps\assimp-src` を共有)。
- `tools/build.ps1` は終了時に「ccache: N hits / M misses」を表示(ビルド前後の差。同時に走る他のビルドも混ざる)。

## 2. -j 方針(tools/build.ps1 / tools/ctest.ps1)
- build.ps1(枠 1): 操作中 = min(12, 論理コア/2)・BelowNormal(従来どおり)。離席中(最後の入力から `DX12_BUILD_IDLE_MIN` 分、既定 10)= 論理コア-4(i7-14700F で 24)。
  どちらも「空き物理メモリ / 1.5GB」(`DX12_BUILD_GB_PER_JOB` で変更)で頭打ち。選んだ値と理由は `[build] jobs=N (...)` に出る。枠 2 以降・E コア枠・明示 `-Jobs` は従来の値(メモリの頭打ちだけ適用)。
- ctest.ps1(CPU テスト): 離席中 = 論理コア-4・コア固定なし。操作中 = 10 本・E コア固定(従来どおり)。空きメモリ / 0.75GB で頭打ち。`[ctest] cpu jobs=N (...)` に出る。

## 3. テストの PCH
- `cmake/UnoDevBuild.cmake` の L13。`UnoTestPch`(OBJECT。src/pch.h を 1 回だけコンパイル)を、条件に合うテスト exe が `REUSE_FROM` で共有。configure ログに「テスト PCH: N 本が共有、M 本は対象外」。
- 条件: ソースが全部 .cpp / `DX12_COMPILE_OPTIONS`(/bigobj 含む)と `DX12_COMPILE_DEFS` が付いている / /fsanitize・/Zi を使わない / プロパティ `UNO_NO_TEST_PCH` が無い。外したいテストは `set_target_properties(<t> PROPERTIES UNO_NO_TEST_PCH ON)`。
- `-DUNO_TEST_PCH=OFF` で全部やめる。スタンドアロン(`cmake -S tests`)は影響を受けない。
- 現在 216 本が共有、61 本が対象外(configure で確認)。**PCH 注入でコンパイルが通らないテストが出るかは未確認(ビルド未実施)**。出たら `UNO_NO_TEST_PCH` を付ける。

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

## 計測(未実施: 統合のため、ビルド枠を取るのを止められている)
| 項目 | 前(.ninja_log の実測) | 後 |
|---|---|---|
| clean ビルド(cold ccache) | 8〜10 分 (-j12) | 未計測 |
| clean ビルド(別パス・warm ccache) | 同上 | 未計測 |
| 増分: src/core の .cpp を 1 つ touch | | 未計測 |
| 増分: src/scripting のヘッダを touch | | 未計測 |
| DX12Engine / GameRuntime のリンク | 9 秒 / 16 秒 | 未計測 |
| ctest 反復 / 全件 | 全件 908 秒 | 未計測 |
