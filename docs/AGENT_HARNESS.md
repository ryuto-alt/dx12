# エージェントのレーン用ハーネス（サブPCでビルド・テスト・実機確認）

レーンのエージェントが、サブPC（`ssh subpc`、RTX 3060）でビルド・テスト・ゴールデン・e2e を回すための 1 ページ。
入口は `tools/subpc/sp.ps1` の 1 本。`schtasks`・`ssh` の手探り・`sleep` でのポーリングは要らない。

## 流れ（これだけ）

```
pwsh tools/subpc/sp.ps1 pool-status                         # 空いている pool を見る(ブランチ・コミット・build の有無・ビルド中か)
pwsh tools/subpc/sp.ps1 sync  -Pool pool-3                  # 今の worktree のブランチを bundle→scp→pool へ(未コミットがあれば止まる)
pwsh tools/subpc/sp.ps1 build -Pool pool-3 -Target DX12Engine,FooTests   # ジョブを出して job id を返す(すぐ戻る)
pwsh tools/subpc/sp.ps1 wait                                # 最大 170 秒待つ。「まだ」(終了コード 3)なら、そのまま wait を呼び直す
pwsh tools/subpc/sp.ps1 test  -Pool pool-3 -Changed         # 関連テストだけ(または -Target 名前 / -Gpu)
pwsh tools/subpc/sp.ps1 wait
pwsh tools/subpc/sp.ps1 e2e   -Pool pool-3 tools\bench\xxx_e2e.mjs     # 実機の確認(--background のエンジンを自分で起動するスクリプト)
pwsh tools/subpc/sp.ps1 wait
pwsh tools/subpc/sp.ps1 golden -Pool pool-3                 # 描画コードを変えたレーンだけ。3D の基準と比べる
pwsh tools/subpc/sp.ps1 wait
```

- **`sleep` しない。** 待つのは `wait` だけ（サブPC側で最大 170 秒ブロックして、進捗 `ninja 876/1891` / `ctest 12/57` と最後の数行を返す）。
  終了コード: 0 = 成功 / 1 = 失敗（失敗したテスト名・コンパイルエラーの先頭を出す）/ 3 = まだ（呼び直す）。
  Bash ツールの前景は既定 2 分で切れるので、`wait` を呼ぶときは `timeout: 200000` を付ける。
- job id は省略できる（このPCで最後に出したジョブ）。別のジョブは `wait <job id>`。`log [<job>] [-Lines 200|all]` で全文、`cancel` で止める、`jobs` で一覧。
- ジョブは**サブPCの常駐ランナー**（ログオン時のタスク UnoRunner、対話セッション）が流す。ssh が切れても続く。GPU を使うもの（test / run / golden / e2e）は 1 本ずつ、
  build は `build.ps1` のスロット（`DX12_BUILD_SLOTS=3`）に任せて同時に流れる。ランナーが落ちていれば `sp.ps1` が自動で起動し直す。
  対話セッションなので、swapchain が要る実機の確認（golden / e2e / 窓が要る ctest）が `schtasks /it` や pwsh シムの手探り無しで通る。
- ccache（`CCACHE_DIR=C:\Users\ryuto\.cache\uno-ccache`、上限 80G）はジョブの環境に入る。**新しい worktree を作らず、pool を使う**
  （パスが違うと PCH のため ccache が当たらず、フルビルドで 15〜28 分かかる。pool は増分で済む）。
- 任意のコマンド: `run -Pool pool-3 -Line 'node tools\bench\foo.mjs --bar'`（`--` 始まりの引数は pwsh が食うので、`-Line` に 1 本の文字列で渡す）。
  `golden` / `e2e` の追加引数も `-Line`。
- 全件の `ctest`・全体のゴールデンは統合だけが回す。レーンは `-Changed` / `-Target` と、描画コードを変えたときの `golden` 1 回まで（`POWERUP_W4_LANE_BRIEFS.md` の検証の予算）。

## 守ること（ユーザー指示）

- **レーンは pool を使い回す。pool の `build/`、`dx12\build`、ccache（`C:\Users\ryuto\.cache\uno-ccache`）は絶対に消さない。** ビルドを速くするキャッシュはこれで、消すと次が 15〜28 分のフルビルドになる。
  `rm -rf build`・`cmake --fresh`・`ccache -C` はしない。ビルドが壊れたときも消さずに `build -Target` を呼び直す。
- 検証で撮ったスクリーンショット・ログ・証跡（ゴールデンの出力 `build/golden-out/`、e2e のログと画像、計測ログ）は、最終報告に数字を書いたら両PCとも消す
  （リポジトリに入れる基準画像や docs は別）。ランナーのジョブフォルダ（`C:\Users\ryuto\.uno-runner\jobs\`）は、終わってから 3 日より古いものを自動で消す。

## pool

- サブPCの `C:\Users\ryuto\dx12-wt\pool-1` / `pool-2` / `pool-3`。master（v3.6.0）で温めてあり、`build/release` は増分で済む。
- `sync` は pool のブランチ `<今のブランチ>` を作って checkout する。pool に未コミットの変更があれば消さずに止める（別の人の作業）。ビルド中の pool には sync しない。
- 返すときの作法は特に無い（ブランチを切り替えるだけ）。使い終わった pool を master に戻して温め直すのは統合の役目:
  `pwsh tools/subpc/sp.ps1 pool-reset -Pool pool-3`（`-Ref origin/master` を fetch して checkout し、`-Tests` でビルドして温める。ジョブ）。
- 増やすときは `pwsh tools/subpc/sp.ps1 pool-add -Pool pool-4`（`worktree_pool.ps1 -Action Init`。configure だけ。最初のビルドは `pool-reset`）。
- 他のレーンが使っている pool は取らない（`pool-status` のブランチと jobs を見る）。

## ゴールデン（GPU が違っても比べられる）

- `golden.mjs` は撮影解像度を固定する（`--view-size 960x540 --size 960x540`）。以前は表示矩形がウィンドウの大きさで決まり、
  メイン機は 960x540、サブPCは 878x494 になって基準と比べられなかった。旧版を建て直して A/B する必要は無い。
- GPU の差で許容差に収まらないシーンがあれば、GPU ごとの基準を `tests/golden/gpu/<GPU キー>/` に置く
  （キーは GPU 名の小文字・ハイフン。`nvidia-geforce-rtx-3060-laptop-gpu`）。自動で選ばれ、フォルダが無ければ既定の基準を使う。詳細は `GOLDEN_TESTING.md`。

## 既知の赤・環境

- ランナー経由は対話セッションなので、ssh 経由でだけ起きる赤（`SplashGameSelftest` の segfault など）は本来は通る。`tools/known_red.json` に理由と期限つきで載せてある。
  ランナーで通るなら `known_red` は要らない（直ったテストは実行結果に `remove from known_red` と出る）。
- ストア版 pwsh は WindowsApps の実体を直接起動できず、タスクや子プロセスで EPERM になる。ランナーは `C:\Users\ryuto\.uno-runner\pwsh7\pwsh.exe`（実体のコピー）を使い、
  ジョブの PATH の先頭にも置くので、node の `spawnSync("pwsh")` も通る。
- Defender の除外（`dx12-wt\*\build` と ccache の置き場）は `tools/dev/Set-DefenderBuildExclusions.ps1` で設定済み（サブPC）。

## 終了コード 75 = サブPCが使えない（貸し出し中・人が使用中）

**`sp.ps1` が終了コード 75 を返したら、サブPCは使えない。このPCでビルド・テストをしない（build/ を作らない・ssh を直接叩かない・LENT やタスクに触らない）。作業を止めて、その旨を報告する。**
コミット済みのところまでを push し、「サブPCが貸し出し中 / 使用中のため、ビルド・テスト未実施」と書く。

- 貸し出し中: サブPCの `C:\Users\ryuto\.uno-runner\LENT` がある間、`sync / build / test / golden / e2e / run / pool-reset / pool-add / wait / log ...` は全部すぐ断る（「サブPCは貸し出し中です」）。
  人は `sp.ps1 lend-on`（LENT を置き、UnoRunner を停止・無効化）/ `lend-off`（LENT を消し、有効化・起動）/ `lend-status` で切り替える。エージェントは触らない。
- 使用中の自動判定（貸し出しでなくても常に効く）: ランナーが 5 秒ごとに、①対話セッションの最後の入力が 10 分以内 ②前面が全画面のアプリ（ゲーム・動画）③別のユーザーが Windows にログオン中（explorer.exe の所有者）を見る。
  どれかなら、待ちのジョブを取らず待ち行列に残す（`sp.ps1 build` は「サブPC使用中のため待機中」を表示して job id を返す）。`wait` は待ちの上限（既定 30 分。`wait -MaxWait 分`）を超えると
  ジョブを取り下げて「使用中のためビルドできません」・終了コード 75 で終わる。
- ジョブが走っている途中で人が使い始めたら、ランナーがビルドのプロセス（ninja / cl / link / ctest / DX12Engine / ccache / dxc / node）を一時停止し（NtSuspendProcess）、無入力が 10 分続いたら再開する。
  ビルドのプロセスは常に BelowNormal で動く。`wait` は「ビルドを一時停止中」と出す。
- しきい値は `C:\Users\ryuto\.uno-runner\busy.json`（`idleMinutes` 既定 10 / `fullscreen` / `otherUsers` / `maxWaitMinutes`）。判定の実体は `tools/subpc/busy.ps1`、テストは `pwsh tests/subpc_guard_test.ps1`（ssh はモック）。
- サブPCへスクリプトだけ配る（ジョブも起動もしない）: `sp.ps1 deploy-scripts`。

## 困ったとき

| 症状 | 対処 |
|---|---|
| 終了コード 75 / 「サブPCは貸し出し中です」「使用中のためビルドできません」 | 上の節。作業を止めて報告する。このPCでビルドしない |
| `ランナー: DOWN` / ジョブが `queued` のまま | `pool-status` を呼ぶと自動で起動し直す。サブPCに対話ログオンが無いと起動できない（持ち出し・ログオフ） |
| ssh が 3 回続けて繋がらない | サブPCが持ち出されている。ここまでをコミット・push して報告して終了する |
| `DIRTY: pool-N に未コミットの変更` | 他の人の作業。消さずに別の pool を使う |
| `sp.ps1` を更新した | 次の呼び出しで自動的にサブPCへ配り直し、ランナーを再起動する |
| ジョブのログが欲しい | `log <job> -Lines all`。サブPC上の置き場は `C:\Users\ryuto\.uno-runner\jobs\<job id>\log.txt` |

## 仕組み（直すとき）

- `tools/subpc/sp.ps1`（このPC）→ ssh → `sub.ps1`（サブPC。submit / wait / log / sync / pool-status）→ ジョブフォルダ `C:\Users\ryuto\.uno-runner\jobs\<id>\`（job.json / state.json / log.txt / job.cmd）← `runner.ps1`（常駐、Windows PowerShell 5.1）。
- `sub.ps1` / `runner.ps1` / `busy.ps1` は UTF-8 の BOM 付きで保存する（Windows PowerShell 5.1 が日本語を ANSI と読むため。BOM を外すと構文エラーになる）。
- バージョンはファイルのハッシュで照合する。違えば `sp.ps1` が scp で配り直す。
