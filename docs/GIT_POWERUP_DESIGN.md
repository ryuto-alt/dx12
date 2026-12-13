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
