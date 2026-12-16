# 自動更新の整合性と安全性

`src/core/Updater.cpp`（ネットワークと画面）と、純ロジックの `src/core/UpdateIntegrity.h` / `UpdateApply.h/.cpp` が担当します。
テストは `UpdateIntegrityTests`（純ロジック）と `UpdateApplyTests`（一時フォルダで実際に更新バッチを動かす）です。

## SHA-256 の照合は「破損の検知」であり、「真正性の保証」ではない

- ダウンロードした zip を、同じリリースに添付された `<zip>.sha256`（なければ `SHA256SUMS`）と照合します。
  受信バイト数と `Content-Length`（64 ビット）の照合も展開の前に行います。
- これは通信の途中切断・ファイルの破損を見つけるためのものです。**作者が出した物であることの保証ではありません。**
  zip と sha256 は同じ GitHub のリリースに置くので、リリースを書き換えられる相手は両方を差し替えられます。
- 真正性には署名（minisign など）が要ります。**未実装です（積み残し）。** 入れるときは、公開鍵をエンジン（exe）に埋め込み、
  zip の署名を検証してから展開する形が素直です。`IntegrityPolicy` に署名の要否を足せば、既存の判定の流れに載せられます。

### 取得結果の扱い

`<zip>.sha256` と `SHA256SUMS` の取得結果を区別して判定します（`ResolveSha256` / `DecideIntegrityFull`）。

| 結果 | 扱い |
|---|---|
| 期待値を取れた | 照合する。不一致なら中止 |
| すべて 404（添付されていない） | **警告して続行**（既存のリリースには sha256 が無い）。環境変数 `DX12E_UPDATE_REQUIRE_SHA256=1` で必須化できる |
| 通信の失敗・404 以外の HTTP エラー | **中止**。検証情報が本当に無いのか分からないため |
| 応答が大きすぎる（64 KB 超） | **中止** |
| 読めない形式・対象のファイルの行が無い | **中止** |

中止のときの文言は「更新ファイルの検証情報を取得できませんでした。後でもう一度お試しください。」です。
通信エラーを「添付されていない」と取り違えて、照合を素通りさせないための区別です。

## 適用の流れ

1. 展開した新版に、更新が管理する場所（`.update_backup/` と `.update_manifest.txt`。末尾の `.` や空白を付けた別名も含む）が
   あれば拒否する。
2. 退避の前に、インストール先の空き容量（退避する旧ファイル + 増える分 + 余裕 64MB）を確かめる。
3. 置き換えるファイルを**すべて**（大きさ・更新日時が同じものも）`.update_backup\<旧版>.tmp` へ退避し、すべて成功してから
   前回の退避を消して名前を付け替える。途中で失敗したら前回の退避は残り、上書きは始めない。
4. 更新バッチ（`setlocal DisableDelayedExpansion`、UTF-8 + `chcp 65001`、PID 付き）が本体の終了を待ち、`robocopy`
   （`/XD .update_backup /XF .update_manifest.txt`）で上書きする。8 以上で失敗なら退避から戻し、追加されたファイルと、
   新しく作られたフォルダ（深い順に、空のものだけ）を消して `rolled_back` を記録する。
5. 次回起動時に結果を知らせる。**前回が `rollback_failed` で、まだ同じ版のままなら、新しい更新を始めずに知らせる**
   （壊れた上へ重ねない。別の版に入れ直されれば解除）。

## 更新確認スレッドと案内

- 更新確認は別スレッドで動く。終了時は `Updater::Shutdown()` が停止を知らせ（ログを出さない・通信を途中で止める）、
  `Logger::Shutdown()` の前に最大 2 秒待つ。
- 確認が初期化より後に終わったときは、エディタが 0.5 秒おきに「Play 中でない・未保存の変更が無い・開いているポップアップが無い」
  を見て、窓で案内する（トーストでも知らせる）。「後で」を選べば以後は出さない。

## 差分更新・分割ダウンロード（2026-12）

更新の取得を速くするため、zip 全体を 1 本の通信で取る代わりに次の順で試す。どれかが使えなければ次へ縮退する（壊れたファイルから起動しない点は変わらない）。

1. **差分更新**: リリースに `dx12-engine-vX.Y.Z.manifest.txt`（各ファイルの sha256・サイズ）があり、その sha256 が `SHA256SUMS`
   （または `<名前>.sha256`）と合うときだけ使う。zip の目次（central directory）を Range で読み、手元と違うファイルだけを Range で取って
   自前の Deflate 展開（`UpdateDelta.cpp`）で戻す。**ファイルごとに大きさ・CRC・sha256 を照合**してから展開先へ書く。同じファイルは触らない
   （置き換え・退避・robocopy の対象から外れ、`.update_manifest.txt` にだけ入る）。取る量が zip の 7 割を超えるなら使わない。
2. **分割ダウンロード**: zip 全体を 4MB ごとに分け、6 本の接続で Range 取得（`UpdateFetch.cpp`）。`%LOCALAPPDATA%\DX12Engine\update_cache\<tag>` に
   `.part` と `.part.state` を残し、中断しても済んだ区画から再開する。成功したら消す。Range 非対応のサーバーなら従来の 1 本の取得へ。
3. **従来の取得**（1 本・全体）。

どの経路でも、置き換えの前に zip（または差分の各ファイル）を sha256 で照合する。環境変数 `DX12E_UPDATE_NO_DELTA=1` で差分更新だけ止められる。

### リリース手順に足すもの
`installer/build.ps1` が `dx12-engine-vX.Y.Z.manifest.txt` を作り、`SHA256SUMS` にも入れる（`installer/New-UpdateManifest.ps1`。zip の中の名前との
食い違いは作る時点で止まる）。**`gh release create` に `.manifest.txt` と `.manifest.txt.sha256` も添付すること。** 無いリリースは次の更新が
差分にならず、zip 全体を取る（動作は壊れない）。

### 検証
- 単体: `UpdateDeltaTests`（sha256・一覧・差分判定・Deflate・zip 目次・Range 分割・結合・再開）。
- 端から端: `pwsh tools/update/update_fetch_e2e.ps1 -Exe <DX12Engine.exe> -Work <作業フォルダ>`（ローカルの Range 対応サーバー
  `tools/update/range_http_server.py` で配る。窓なし。`DX12Engine.exe --update-fetch-test <zipUrl> <installDir> <stageDir> [--connections N] [--no-delta]` を使う）。
