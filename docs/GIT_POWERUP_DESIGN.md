# Git / GitHub 機能の強化 — 設計書

ブランチ: `feature/git-powerup`（起点 `overhaul/wave0` = d217cb6c）
対象: エディタの「Git 変更」窓・`GitIntegration`・MCP の `git_*`。

段階 1（土台と安全）→ 段階 2（毎日の作業）→ 段階 3（GitHub 連携）→ 段階 4（チーム開発と AI）の順に入れる。
この文書は段階ごとに追記する。

---

## 現状の問題（2026-12-13 の分析）

| 重要度 | 問題 | 場所 |
|---|---|---|
| 高 | プル・切替・マージの後、開いているシーンを読み直さない。古い版を保存すると取り込んだ変更が消える（MCP の 2 秒自動保存も同じ） | `ApplicationProject.cpp` UpdateGitOp |
| 高 | Git LFS の設定が無く、GitHub が拒否する 100MB 超のファイルを事前に止めない | 全体 |
| 中 | 窓を開いた時と各操作の後に、git を 8 回前後メインスレッドで起動する（画面が止まる） | `RenderVersionControlWindow` |
| 中 | 子プロセスを時間制限なしで待つ。固まると Git 操作が二度とできない | `GitIntegration::Run` |
| 中 | コマンドを文字列連結で組む。`\` で終わるメッセージで引数が壊れる。URL が無引用・`-` 始まりがオプション扱いになる | `CommitAll` / `AddRemote` 他 |
| 中 | 監視が 0.8 秒ごとに git を 3 回起動（`status -uall` を 2 回） | `StartGitWatcher` |
| 低 | マージ中の判定が `.git/MERGE_HEAD` 直読みで worktree で効かない。リベース中を検出しない | `IsMergeInProgress` |
| 低 | 関西弁の文言が残る | `GitIntegration.cpp` / `ApplicationProject.cpp` |
| 低 | MCP `git_status` が毎回 GitHub API を叩く | `ApplicationMcpGit.cpp` |
| 低 | テストが URL 変換だけ | `tests/git_integration_test.cpp` |

---

## 段階 1: 土台と安全

### 1-A. プロセス層（`GitIntegration::Run` の作り直し）

```cpp
struct GitRunOptions
{
    int                         timeoutMs = 60000;   // 0 = 無制限（ネットワーク系はキャンセル可能な長め）
    const std::atomic<bool>*    cancel    = nullptr; // true でプロセスツリーごと止める
    std::function<void(std::string_view)> onOutput;  // 逐次の出力（進捗表示用。ワーカースレッドから呼ばれる）
    std::string                 stdinData;           // 例: commit -F - のメッセージ
    bool                        optionalLocks = true;// false で GIT_OPTIONAL_LOCKS=0（監視用の status）
};

struct GitResult
{
    int         exitCode = -1;   // -2 = 時間切れ, -3 = キャンセル, -1 = 起動失敗
    std::string output;          // stdout + stderr（従来どおり。UI の出力ログ用）
    std::string out;             // stdout だけ（porcelain の解析用）
    std::string err;             // stderr だけ
    bool ok() const { return exitCode == 0; }
};

static GitResult RunArgs(const std::string& exe, const std::vector<std::string>& args,
                         const std::string& workDir, const GitRunOptions& opt = {});
```

- 引数は**配列**で受け、`QuoteWindowsArg`（CommandLineToArgvW と同じ規則: `\` の連続と `"` の扱い）で 1 本のコマンドラインにする。純関数で単体テストする。
- ユーザー入力（ブランチ名・URL・パス）を渡す箇所は、パスの前に `--` を置く。URL・ref が `-` で始まるものは弾く。
- コミットメッセージは `commit -F -`（stdin）で渡す。複数行・`"`・`\` がそのまま通る。
- stdout/stderr は別パイプで読み（デッドロックしないよう 2 本を並行で読む）、時間切れ・キャンセルは **Job Object** で子孫（git-remote-https 等）ごと終了する。
- 既存の `RunGit(workDir, "文字列")` は使う所を全部 `RunArgs` へ移してから削除する。
- 環境変数は従来の `GIT_TERMINAL_PROMPT=0` / `GCM_INTERACTIVE=Never` に加え、子プロセスにだけ `GIT_OPTIONAL_LOCKS=0`（監視時）を渡す。

### 1-B. 解析層（新規 `src/project/GitParse.{h,cpp}`、プロセスを起動しない純関数）

- `ParseStatusV2(std::string_view z)` … `git status --porcelain=v2 --branch -z --untracked-files=all` を解析して
  `GitStatusSnapshot { branch{oid, head, upstream, ahead, behind, detached, hasUpstream}, entries[{path, origPath, x, y, kind, uiStatus, staged}], conflicts[] }`。
  リネームの区切り・空白や記号を含むパス・未マージの全組み合わせ（UU/AA/DD/AU/UA/UD/DU）を正しく扱う。
- `QuoteWindowsArg` / `BuildCommandLine`
- `ClassifyPushError(output)` → `{None, NonFastForward, LargeFile, Auth, NoUpstream, Network, Other}`
- `MergeGitattributes(existing, wantedLines)` → 足りない行だけ追記した文字列
- `RepoNameFromUrl` / `ToWebUrl` / `IsValidBranchName` は既存のまま移してもよい
- テスト: `tests/git_parse_test.cpp`（既存の `git_integration_test.cpp` と同じ作法、ctest 登録）

### 1-C. リポジトリの状態

`GetRepoState(workDir)` → `{None, Merging, Rebasing, CherryPicking, Reverting}`。
`git rev-parse --git-dir` で実際の git ディレクトリを得て（worktree なら `.git` はファイル）、その下の
`MERGE_HEAD` / `rebase-merge` / `rebase-apply` / `CHERRY_PICK_HEAD` / `REVERT_HEAD` を見る。git ディレクトリは作業ツリーごとにキャッシュする。

### 1-D. 状態取得の非同期化（新規 `src/project/GitStatusService.{h,cpp}`）

- 専用ワーカーが `status --porcelain=v2 --branch -z` を **1 回**起動して、ブランチ・upstream・ahead/behind・変更・競合をまとめて取る。
  リモート URL・ブランチ一覧・リポジトリ状態は「全部取り直し」の時だけ。
- きっかけ: `ReadDirectoryChangesW` でプロジェクトのフォルダを監視（`.git/objects` 等の雑音は無視、`.git/HEAD`・`index`・`refs` の変化は拾う＝外の CLI で操作しても追従）、300ms のまとめ待ち。監視が失敗した環境だけ 5 秒ごとの確認に戻る。窓が見えていない間は何もしない（従来どおり）。
- メインスレッドは出来上がったスナップショットを読むだけ。**メインスレッドから git を起動しない**（`IsGitAvailable` / `CommitsToMerge` も裏へ）。
- 自動フェッチ: リモートがあり、窓が見えていて、ほかの操作が走っていない時に 5 分ごと（エンジン設定で変更・OFF 可）。新しいコミットが来たらトーストで知らせる。

### 1-E. 作業ツリーを変える操作の後にシーンを読み直す（データ消失の防止）

- 対象の操作: プル・ブランチ切替・マージ・マージ中止・競合の解消・（段階 2 で）スタッシュの復元・変更の破棄・コミットの取り消し。
- 操作の前（メインスレッド）に、現在のシーンが未保存なら保存する（コミットと同じ）。git が重なる変更を拒否したら「先にコミットか退避」と案内する。
- 操作の前後で「現在のシーンのファイル（分割保存ならセルファイルも）」の中身のハッシュを比べ、変わっていれば読み直す。
  - 未保存の変更が無い → そのまま読み直してトースト「取り込んだ変更でシーンを読み直しました」
  - 未保存の変更がある（操作中に人が編集した等）→ モーダル「シーンがディスク上で変わりました」:［読み直す（自分の版はバックアップへ退避）］［自分の版を残す］。決まるまで MCP の自動保存を止める。
  - シーンのファイルが消えた（そのシーンが無いブランチへ切り替えた）→ 既定シーンを開いてトーストで知らせる。
- git 以外の原因（外の CLI・別ツール）でシーンのファイルが変わった場合も、1-D の監視で同じ処理に乗せる（読み込み・保存の時に記録したハッシュと比べる）。

### 1-F. 大きいファイルと Git LFS

- `LfsInfo { installed, repoUsesLfs, hooksInstalled, trackedPatterns[] }`。
- 「大きいファイルを LFS で管理する」ボタン: `git lfs install --local` と `.gitattributes` への追記（1-B の `MergeGitattributes`）。
  既定の対象: `*.png *.jpg *.jpeg *.tga *.dds *.ktx2 *.hdr *.exr *.psd *.wav *.ogg *.mp3 *.flac *.glb *.fbx *.blend *.bin *.hf *.smsh *.splat *.pak *.mp4 *.ttf *.otf`
  （`.gltf` と `.obj` はテキストなので入れない）。
- 既にコミット済みのファイルは履歴を書き換えない（`lfs migrate` はしない）。今の作業ツリーだけ `add --renormalize .` で LFS に載せ直すかを選ばせる。
- GitHub にリポジトリを作る時と初期化する時、LFS が入っていれば既定で ON にする。入っていなければ `winget install GitHub.GitLFS` の導線（`InstallGit` と同じ流儀）。
- **コミット前のサイズ確認**: 追加・変更されるファイルのうち LFS の対象外で 100MB 以上 → コミットを止めて一覧と［LFS で管理］［.gitignore に追加］を出す。50MB 以上は警告だけ。MCP の `git_commit` も同じ検査で `E_LARGE_FILE` を返す（`fix` 付き）。

### 1-G. プッシュの失敗の案内・進捗・キャンセル

- `ClassifyPushError` の結果で案内を変える: 先行されている →［プルしてからプッシュ］/ 大きいファイル → LFS の案内 / 認証 →［GitHub にログイン］。
- クローン・プッシュ・プル・フェッチは `--progress` を付け、`onOutput` の最後の行をバナーに出す。［キャンセル］で止める。
- 時間制限: ローカル操作 60 秒、ネットワーク操作は無制限（キャンセル可能）。

### 1-H. 文言・MCP・テスト

- 関西弁の文言を標準語に直す（CLAUDE.md の規約）。
- MCP `git_status` は GitHub のユーザー名をキャッシュ（10 分）して毎回 API を叩かない。返り値に `ahead` / `behind` / `upstream` / `repoState` / `lfs` を足す。
- `tools/mcp-server/toolset/git.ts`: push / checkout / merge / pull / merge_abort に `destructiveHint:true`。返り値の説明を更新。
  （dx12-mcp への同期 `publish.ps1` は外部への公開なので、ユーザーの確認を取ってから行う。）
- テスト: 純関数の単体テスト（`git_parse_test`）と、一時フォルダに本物の git リポジトリを作って
  状態取得・コミット（日本語・複数行・`"` と `\` を含むメッセージ）・サイズ確認・LFS の属性書き込みを確かめる結合テスト（`git_service_test`。git が無い環境ではスキップ）。後始末は `saferm::RemoveAll`（base 付き）。

---

## 段階 2: 毎日の作業

前提: シーンは v2 形式（`docs/SCENE_FORMAT_DESIGN.md`）で、**エンティティは 1 行 1 体・`guid`（64bit の 16 進）と `parentGuid` を持つ**。
既定値と一致するフィールドは省略される（`scenefmt::InflateDefaults` で補える）。分割保存は `<名前>.parts/cell_<x>_<z>.json`。
→ guid を鍵にすれば、シーンの差分とマージを「エンティティ・コンポーネント・フィールド」の単位で行える。

### 2-A. ファイル単位の操作（「Git 変更」窓の変更ツリー）
- 各行にチェックボックス（ステージ）。見出しで全選択／全解除。コミットボタンは「選んだ N 件をコミット」と「すべてをコミット」。
- 右クリック: 差分を開く（2-B）／変更を破棄／.gitignore に追加／エクスプローラーで開く／アセットブラウザで表示。
- **変更を破棄**は確認のモーダルを出し、破棄する前に現在の中身を `<project>/.dx12/discarded/<日時>/<相対パス>` へ退避する（未追跡ファイルの削除も同じ）。退避は直近 20 回分を残す。
- 行をダブルクリックで差分を開く。

### 2-B. 差分ビュー（新しい窓「差分」）
旧版の中身は `git show <rev>:<path>`（LFS 管理なら `git lfs smudge` を通した実体）で取る。取得は裏スレッド。
- **テキスト**（.lua .hlsl .json .md .txt .ini .cfg など）: 左右並び／1 列の切替、行内の変更を強調、変更箇所へのジャンプ。
  差分は純関数 `src/project/TextDiff.{h,cpp}`（Myers の O(ND)。行単位＋行内は文字単位）。巨大ファイル（1MB 超）は要約だけ。
- **画像**（.png .jpg .tga .dds .hdr など）: 前後の左右並び／スワイプ（境目をドラッグ）／差の強調表示。寸法とサイズの変化も出す。
  表示は既存のテクスチャ読み込み（ThumbnailCache の非同期デコード）を使い、旧版は一時ファイルへ書き出して読む。
- **シーン**（`assets/scenes/**.json`・`.parts/*.json`・`.prefab`）: **意味の差分**。純関数 `src/project/SceneDiff.{h,cpp}` が
  2 つのシーン JSON（Inflate 後）を guid で突き合わせ、エンティティの追加／削除／名前変更／親の変更／コンポーネントの追加・削除／
  フィールドの変更（旧値 → 新値）を返す。窓ではヒエラルキーと同じ木で見せ、行をクリックするとそのエンティティを選択する。
  エンティティごとに「この変更を戻す」（HEAD の版をエディタの Undo できる操作で書き戻す）。
- **それ以外**（モデル・音など）: サイズと更新の有無だけ。

### 2-C. 履歴（新しい窓「履歴」）
- `git log --topo-order -z --format=%H%x00%P%x00%an%x00%ae%x00%at%x00%D%x00%s -n 500`（続きは「さらに読む」）を解析し、
  レーン（枝の線）を純関数で割り当ててグラフを描く。ブランチ名・タグをラベルで出す。
- コミットを選ぶと、変更ファイルの一覧と各ファイルの差分（2-B）。
- 操作: このコミットからブランチを作る／このコミットを取り消す（revert）／このファイルをこの版に戻す（作業ツリーへ書くだけ・コミットはしない）／
  ハッシュをコピー／GitHub で開く（`ToWebUrl` + `/commit/<sha>`）。
- ファイルの履歴: 変更ツリーやアセットブラウザの右クリック「履歴を見る」→ `git log --follow -- <path>`。

### 2-D. 一時退避（スタッシュ）
- 窓に「退避」ボタンと退避一覧（復元／削除）。`stash push -u -m "uno: <ブランチ> <日時>"`。
  復元は `stash apply <sha>` → 成功したらその項目だけ `stash drop`（pop は使わない。他のセッションの退避を巻き込まない）。
- 未コミットの変更があるままブランチを切り替えようとしたら、モーダル「変更を退避して切り替え／変更を持ったまま切り替え／やめる」。
- 復元でシーンのファイルが変わったら 1-E と同じ読み直し。

### 2-E. シーンのマージドライバ（コンフリクトを減らす）
- `DX12Engine.exe --git-merge-scene <base> <ours> <theirs> <path>`（GPU も窓も使わないヘッドレス入口。`--validate` と同じ作法）。
  純関数 `src/project/SceneMerge.{h,cpp}` で 3-way マージする:
  - エンティティは guid で突き合わせる。片側だけの追加・削除・変更はそのまま取り込む。
  - 両側で同じエンティティを変えた場合はフィールド単位で突き合わせ、**同じフィールドを両側で別の値にした時だけ**競合。
  - 片側で削除・もう片側で変更 → 競合。
  - 並び順は ours を基準に、theirs で追加されたエンティティを「theirs での直前のエンティティ」の後ろへ入れる。
  - ルート設定（エンティティ以外のキー）も同じ規則でキー単位にマージする。
  - 結果は `ConvertToV2` + `DumpSceneV2` で書く（保存と同じ形）。
- 競合が無ければ結果を `<ours>` に書いて終了コード 0。競合があれば、競合したフィールドは ours の値で書き、
  競合の一覧を `<project>/.dx12/merge-conflicts/<シーンの相対パスを _ でつないだ名前>.json` に書いて終了コード 1（git が競合として扱う）。
  エディタの Git 窓はこの一覧を読み、**フィールドごとに「自分／相手」を選べる「シーンの競合」パネル**を出す。全部決めたら書き込んで add する。
- 登録: エンジンがプロジェクトを開いた時と LFS を設定する時に、リポジトリのローカル設定へ
  `merge.unoscene.name` / `merge.unoscene.driver = "<exe の絶対パス>" --git-merge-scene %O %A %B %P` を書く（exe の場所が変わったら書き直す）。
  `.gitattributes` に `assets/scenes/**/*.json merge=unoscene` と `*.prefab merge=unoscene` を足す。
  ドライバが設定されていない環境（CI 等）では git は通常のテキストマージに戻るので壊れない。
- 制限: 分割保存のセルファイルはファイルごとにマージされるので、片側でエンティティが別のセルへ移った場合は重複しうる。
  読み込み時に guid の重複を検出したら、後から来た方を捨てて警告を出す（ログとトースト）。

### 2-F. いつでも見える状態表示
- ステータスバーに「ブランチ名・変更数・↑未送信・↓未取得」を常に出す（クリックで Git 窓を開く）。
- アセットブラウザのファイルに変更の印（M / A / U）を付ける。
- ヒエラルキーで、開いているシーンの HEAD からの変更（追加・変更）を印で出す（2-B の SceneDiff を保存時と状態更新時に裏で計算）。

### 2-G. MCP
- 追加: `git_log` / `git_diff`（`path`・`rev`、シーンなら意味の差分を JSON で）/ `git_stage` / `git_unstage` / `git_stash`（`op`: list|push|apply|drop）/
  `git_discard`・`git_restore_file`・`git_revert`（いずれも guarded＝人の承認が要る）/ `git_scene_conflicts`（2-E の一覧と解決）。
- `git.ts` に同じ定義を足し、`npm test`（schemaDrift）を通す。

### 2-H. テスト
- 純関数: `text_diff_test` / `scene_diff_test` / `scene_merge_test` / 履歴のレーン割り当て。
  シーンのマージは「片側だけの変更」「両側の別フィールド」「同じフィールドの競合」「削除と変更」「追加の並び順」「ルート設定」「v2 の省略値（片側だけ既定値に戻した）」を必ず含める。
- 結合: 本物の git リポジトリでドライバを登録し、2 ブランチで同じシーンの別エンティティ／同じエンティティの別フィールドを変えてマージ → 競合なしで両方入ること。

---

## 段階 3: GitHub 連携（gh CLI 経由）

共通: gh の呼び出しはすべて裏スレッド（1-A の `RunArgs`）。出力は `--json` を指定して純関数で解析する（`src/project/GhParse.{h,cpp}`、固定の JSON を入れた単体テスト）。
結果はキャッシュし、窓が見えている間だけ 2 分ごとに取り直す。gh が無い・未ログイン・リモートが GitHub でない場合は、各タブに理由と導線（インストール／ログイン）を出す。
新しい窓「GitHub」にタブ: プルリクエスト／Issue／Actions／リリース。

### 3-A. プルリクエスト
- 作成: 今のブランチ → 既定ブランチ（変更可）。タイトル・本文・下書き・レビュアー。未プッシュならプッシュしてから `gh pr create --body-file -`。
  本文の下書きを自動で作る（コミットの一覧＋変更したシーンの意味の差分の要約＋変更ファイル数）。
- 一覧: `gh pr list --json number,title,author,headRefName,baseRefName,isDraft,reviewDecision,statusCheckRollup,updatedAt,url`。状態（下書き・レビュー・チェック）を色で。
- 詳細: 変更ファイル（シーンは 2-B の意味の差分で見られる）・コメント・レビュー・チェック。
- 操作: このプルリクエストを手元で試す（`gh pr checkout`。1-E のシーン読み直しに乗せる）／ブラウザで開く／コメント／
  マージ（方式を選ぶ・ブランチ削除の有無。確認のモーダル必須）。

### 3-B. Issue
- 一覧（開いている／自分の担当／ラベル）・詳細・作成・コメント・閉じる。
- 不具合の報告: 「スクショ付きで報告」→ エンジンのスクショをクリップボードへ入れ、タイトル・本文（エンジンの版・GPU・シーン名・再現手順の雛形）を埋めた新規 Issue の画面をブラウザで開く（gh は画像を添付できないため、人が貼る）。
- コミットメッセージ欄で `#` を打つと開いている Issue の番号を補完する。

### 3-C. Actions（CI）
- 今のブランチ・今のコミットの最新の実行結果（`gh run list --branch --json`）。ステータスバーにも印を出す。
- 失敗したジョブのログ（`gh run view --log-failed`）を窓の中で読める。再実行（`gh run rerun`）。

### 3-D. リリース（ビルドしたゲームの公開）
- 「ビルド設定」窓のビルド完了後に「GitHub のリリースとして公開」。出力フォルダを zip にし、タグ（プロジェクトの版から提案）・題名・
  本文（前のタグからの変更を `--generate-notes`）・下書き／プレリリースを選んで `gh release create`。アップロードの進捗とキャンセル。
- 1 ファイル 2GB の上限を事前に確認。外部への公開なので確認のモーダル必須。

### 3-E. アカウントとリポジトリ
- 複数アカウントの切替（`gh auth switch`）・ログアウト・権限（scope）の確認。
- リポジトリの公開範囲の変更（確認必須）・説明文・共同作業者の招待（`gh api .../collaborators/<user> -X PUT`）。
- ランチャーのクローンに「自分のリポジトリから選ぶ」（`gh repo list --json`）。

### 3-F. MCP
- 読み取り: `gh_pr_list` / `gh_pr_view` / `gh_issue_list` / `gh_checks`。
- 書き込みはすべて guarded（人の承認）: `gh_pr_create` / `gh_pr_merge` / `gh_issue_create` / `gh_release_create`。

---

## 段階 4: チーム開発と AI

### 4-A. LFS のファイルロック
- `.gitattributes` の対象のうち `.blend .psd .hf .smsh .splat` などマージできないバイナリに `lockable` を付ける。
- Git 窓に「ロック一覧」（`git lfs locks --json`）。アセットブラウザにロックの印（自分／他人）。
- 他人がロック中のファイルを編集しようとしたら（地形・スカルプトのストローク開始、アセットの上書き）トーストで警告し、「ロックを取る」を出す。

### 4-B. 保存点（自動のスナップショット）
- ブランチの履歴を汚さずに、作業ツリーの丸ごと（未追跡を含む）を記録する: 一時インデックス（`GIT_INDEX_FILE`）で `add -A` → `write-tree` →
  `commit-tree`（親なし）→ `update-ref refs/uno/checkpoints/<worktree>/<ブランチ>/<epoch_ms>-<乱数> <commit> <全ゼロ>`（1 保存点 = 1 本の ref）。
  通常の push では送られない（`--mirror`・`refs/*` の refspec・`remote.*.mirror` があると送られるので、検出して自動の保存点を止める）。
- 作るとき: AI（MCP）の書き込みが始まる直前（しばらく止まっていた後の最初の書き込み）／プル・マージ・切替・破棄・取り消しの直前／手動。
- 一覧（日時・理由）・今との差分（2-B）・丸ごと戻す／ファイルだけ戻す（戻す前に今の状態も保存点にする。保存点に入らない 100MB 超のファイルは戻さない）。200 個・14 日を超えたら古いものから消す（自動保存のときだけ）。

### 4-C. コミットメッセージの提案（有料 API は使わない）
- 変更一覧と 2-B の意味の差分から規則で作る（例: 「main シーン: Enemy_01 ほか 3 体を追加、Player の位置を変更／player.lua を変更」）。
  コミット欄の「提案」ボタンで入れる。

### 4-D. 競合の予報
- 自分の未コミット・未プッシュの変更と同じファイルを、リモートの他のブランチ（`origin/*`）が分岐点から変えていたら、
  変更ツリーのそのファイルに「origin/xxx でも変更中」の印を出す（自動フェッチの後に裏で計算）。サーバは不要。

### 4-E. MCP と AI 向けの手引き（詳細は下の「MCP の強化」）
- `git_checkpoint`（op: create|list|diff|restore。restore は guarded）。
- `tools/mcp-server/AGENTS.md` に「大きな作業の前に保存点」「push / PR / リリースは人の承認」を書く。

---

## MCP の強化（エンジン側の Git 強化に合わせる）

エンジンの method（`src/core/mcp/ApplicationMcpGit.cpp`）・メタ表（`ApplicationMcpManifestData.inc` の git 行）・MCP サーバ（`tools/mcp-server/toolset/git.ts`・
`search.ts` の語彙・`catalog.ts`）を常にそろえる。足したら `npm test`（schemaDrift / discovery / manifest のテスト）を通し、最後に `publish.ps1` で dx12-mcp へ同期する
（2026-12-13 ユーザー許可済み）。

### M-1. 効果の分類（McpEffect）を実態に合わせる
| 分類 | method |
|---|---|
| Read | git_status / git_branches / git_log / git_diff / git_lfs_status / git_scene_conflicts（読み取り）/ git_checkpoint list・diff / gh_pr_list / gh_pr_view / gh_issue_list / gh_checks |
| WriteFile（承認なしで撃てる・作業ツリーの中身は失われない） | git_fetch（ref を更新するだけ）/ git_stage / git_unstage / git_stash push / git_checkpoint create / git_lfs_track |
| Guarded（人の承認） | git_commit / git_checkout / git_merge / git_merge_abort / git_pull / git_push / git_discard / git_restore_file / git_revert / git_stash apply・drop / git_checkpoint restore / git_scene_conflicts resolve / gh_pr_create / gh_pr_merge / gh_issue_create / gh_release_create |

TS 側の annotations も同じ（Read は readOnlyHint、Guarded は destructiveHint + openWorldHint）。

### M-2. 失敗を「次の一手」付きで返す
git の失敗を分類して、`error_code` と `fix`（そのまま撃てる tool + args）を返す:
`E_DIRTY_TREE`（→ git_stash push / git_commit）・`E_NON_FAST_FORWARD`（→ git_pull）・`E_LARGE_FILE`（→ git_lfs_track）・`E_AUTH`（→ 人に GitHub ログインを頼む文言）・
`E_SCENE_CONFLICT`（→ git_scene_conflicts）・`E_NO_REMOTE`・`E_NOT_REPO`（→ 人に初期化を頼む）・`E_GIT_TIMEOUT`（→ git_status で状態を確かめてから）。
`docs/MCP.md` §0-2 のコード表と `errors.ts` に足す。

### M-3. 作業ツリーを変える操作の返り値
checkout / merge / pull / stash apply / discard / restore / revert / checkpoint restore は、返り値に
`sceneReloaded`（開いているシーンを読み直したか）・`sceneGeneration`（変わっていれば entityId は無効）・`changedFiles`（変わったファイル）を必ず入れる。
`dryRun:true` で、実行せずに「どのファイルが変わるか・シーンが読み直されるか」を返す（Guarded の操作はすべて対応）。

### M-4. 長い操作はジョブで
push / pull / fetch / clone / gh_release_create は数分かかり得るので、`dx12_job_start {kind:"git", args:{op, ...}}` でも走らせられるようにし、
進捗（`--progress` の最後の行）を `dx12_job_status` で読めるようにする。method を直接撃った場合はエンジン側の時間制限（M-2 の `E_GIT_TIMEOUT`）で返る。

### M-5. 手引き
- `tools/mcp-server/guides/git.md`（`dx12_guide {topic:"git"}`）: 典型の流れ（status → 保存点 → ブランチ → 編集 → コミット →〔人の承認〕push / PR）、
  シーンの競合の解き方、LFS、やってはいけないこと（force push・履歴の書き換え・人の未コミットの変更の破棄）。
- `AGENTS.md` と `instructions.ts` に 1 段落。`search.ts` の語彙に「差分・履歴・退避・スタッシュ・保存点・プルリク・PR・Issue・リリース・LFS・ロック」を足す。
- 評価セット（`tools/mcp-server/eval/*_tasks.json`）に git の依頼文を足す（「さっきの変更を見せて」→ git_diff、「この変更を PR にして」→ gh_pr_create など）。
