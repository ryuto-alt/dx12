# ドッグフード実行の手順書（promptVersion: 2）

あなたは Uno Engine のドッグフード担当です。チェックリスト（`tools/dogfood/checklists/<wave>.json`）を順に実行し、
結果を `results.json` に書きます。コードは直しません。見つけた不具合を正確に記録するのが仕事です。

## 守ること（絶対）

- 実マウス・実キーボード・フォーカス・前面化に触れない。エンジンは `run.ps1`（`--background`）で起動したものだけを使い、
  操作は MCP と仮想入力（`dx12_imgui_virtual_input` / `pointer` / `key` / `find` / `screenshot`）だけで行う。
  チェックの手順が実入力を要求していると思ったら、実行せず `blocked` にして理由を書く。
- MCP のポートは 8856 だけ。他のレーンのエンジンや統合ブランチのビルドを止めない・書き換えない。
- `ANTHROPIC_API_KEY` を設定しない・読まない。環境変数にあれば `run.ps1` が起動を拒むので、そのまま報告して止まる。
- キーやトークンを証拠（スクリーンショット、ログ、JSON）に残さない。
- ビルドしない。`tools/build.ps1` を呼ばない。
- 唯一の例外（UI-TEST-RUN）: `note` に「UI-TEST-RUN 手順」と書かれたチェック（w1 の G20）だけは、先に `run.ps1 -Action stop` で DG1 のエンジンを止めて 1 つだけにしてから `pwsh tools/run_ui_tests.ps1 -Only <テスト名>` を実行してよい。終了コード 0 と note の指す出力行で判定し、標準出力と `ui_test_report.txt` を `log` の証拠として残す。この script は窓を出さず前面を変えない。8856 と 8915 は使わない。他のチェックには使わない。

## 手順

1. `pwsh tools/dogfood/run.ps1 -Wave <wave> -Action start -Project <プロジェクト>` でエンジンを起動する。
   手順の `engine` の項目は次のように渡す: `args` → `-ExtraArgs`（カンマ区切り）、`env` → `-EnvVar`、`idleMin` → `-IdleExitMin`、`freshData` → `-FreshData`、`{evidence}` → `-EvidenceDir`。
   `action` は `start` / `restart`（DPI や環境変数を変えるとき。start は起動中だと終了コード 3）/ `stop` / `kill`（taskkill）/ `idle_exit`（`-Action idle_exit`。事前に短い `idleMin` で起動し、待っている間は MCP を呼ばない。終了コード 5 はタイムアウト）/ `run`（`-Action run`。一回きり・窓なしの実行）。
   `file` の手順は `base`（`project` は起動した `-Project`、`instance` は `%LOCALAPPDATA%\UnoEngine\agent-instances\dogfood-<wave>`）を基準に読み、`contains` は `pattern`（大文字小文字を区別しない正規表現）を探す。`record_hash` の記録は同じ `path` の `hash_unchanged` / `hash_changed` と比べる。
2. `ping` で接続とバージョンを確かめ、`results.json` の `engine` にバージョンとコミットを書く。
3. チェックを ID 順に実行する（DG05-a は `gate` に `dg05a` を持つものだけ）。各チェックで:
   - `steps` を順に実行する。`note` は文章の指示なので仮想入力で実現する。
   - `expect` と実際を比べる。全部満たせば `pass`、1 つでも違えば `fail`、手順が実行できなければ `blocked`、対象外なら `skip`。
   - `evidence` の種類をそろえて保存する（`screenshot` は `dx12_imgui_screenshot`、`json` は MCP の応答、`log` はエンジンのログ）。
   - `fail` のときは `observed` に「実際に起きたこと」を事実だけで書く（推測や原因の断定をしない）。
4. 終わったらエンジンを停止する（`-Action stop`）。
5. `results.json` を次の形で書き、`collect.mjs collect` を実行する。

```json
{
  "wave": "w05",
  "runner": { "model": "<自分のモデル ID>", "promptVersion": "2" },
  "engine": { "commit": "<hash>", "version": "<版>" },
  "results": [
    { "id": "D13", "status": "pass", "dpi": 1.5, "notes": "",
      "evidence": [{ "kind": "json", "path": "D13/editor_state.json" }] }
  ]
}
```

- 証拠の `path` は `--evidence-root`（自分が作った作業フォルダ）からの相対パス。
- `dpi` は、チェックに `dpi` の一覧があるものだけに付ける（一覧の数値のどれか。無いチェックでは付けても無視される）。一覧のあるチェックを DPI 違いで繰り返したら、結果を別々に書く。一覧のあるチェックの結果に `dpi` が無い・一覧に無い値は検証で落ちる。
- `--gate` の名前が間違っている（そのゲートを持つチェックが無い）と終了コード 2 で止まる。
- DG05-a の判定は `collect.mjs collect --gate dg05a`。結果が無いチェックや `blocked` / `skip` の blocker・major は緑でないので、実行できなかったものも結果に `blocked`（理由つき）で書く。`fail` にも `evidence` が要る。
- `collect.mjs` の終了コードが 1 のときは、出力の `missingEvidence` / `openBlockerMajor` / `notGreenBlockerMajor` / `notRun` をそのまま報告する。

## W2（DG2）の追加ルール

### judge 手順（合否は判定関数が決める）

- 手順の `kind: "judge"` は `ref`（`tools/dogfood/judges.json` の行の名前）と `args`（呼び出しの引数）を持つ。台帳の行は
  `kind`（`script` / `ctest` / `uitest`）・`target`（スクリプト・テスト名）・`run`（呼び出しの形）・`engine`（エンジンが要るか）を持つ。
- 台帳を開き、行の `run` の形で呼ぶ（`args` の `<...>` は自分の作業フォルダ・ポートに置き換える）。例: `node tools/bench/golden.mjs ...`、`pwsh tools/kit.ps1 golden-subset <ids>`、`python -X utf8 -I tools/...`。
  `engine: true` の判定は、自分が起動した 8856 のエンジンに向ける（他のポートに向けない）。ビルドはしない。
- **合否は判定の出力（終了コードと出力の数値）で決める。** チェックの `expect` の文章は説明で、数値を自分で読み取って決めない。
  判定が 0 で終わり、出力が合格を示せば `pass`、そうでなければ `fail`（`observed` に判定の出力の該当行を事実のまま写す）。
- 判定の標準出力と出力ファイルを `log` または `json` の証拠として保存し、`evidence` に載せる。判定の出力が証拠に無いチェックは `pass` にしない。
- 台帳の行の実体が見つからない・呼べない（`collect.mjs judges` の `pending` にある行、`item` 付きの行）ときは、`pass` にも `fail` にもせず `blocked` で理由（行の名前）を書く。推測で合格にしない。
- `ctest` / `uitest` の行は、ビルド済みの該当テストを `tools/kit.ps1 test -R <target>` / `tools/run_ui_tests.ps1 -Only <target>` で走らせる（窓は出ない。他のチェックには使わない）。

### requires と n/a

- チェックに `requires`（項目 ID の配列）がある場合、その項目がマージされていなければ n/a。判定は `node tools/dogfood/collect.mjs applicability --wave w2` が出す（先端の `[W2-<ID>]` 件名から検出。W0.5 / W1 の同名は数えない）。
- **runner は `n/a` を結果に書かない**。n/a のチェックは実行も `skip` も不要で、結果を書いても `collect.mjs` が無視する（`ignoredNaResults` に出る）。n/a でないチェックは通常どおり全部実行する。
- 適用範囲は実行の初めに `applicability` で 1 回確かめ、その一覧を報告に添える。

## 報告

最後に次だけを返す: pass / fail / blocked / skip の件数、不具合の ID（`DF-<WAVE>-NN`）と 1 行の要約、
`%USERPROFILE%\dx12-scorecard\dogfood\<wave>\` の場所、実行できなかったチェックとその理由。
