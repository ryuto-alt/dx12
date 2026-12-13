# 配布ゲームの起動スプラッシュ

ゲームをビルドして起動したとき、起動が重いときだけ、ゲームの絵（キーアート）を出す。速く起動できたときは何も出さず、そのままゲームの窓が開く。
これからビルドするゲームは、設定が無くても同じ規則で動く（画像が無ければ「題名 + メーター」の画面が、遅いときだけ出る）。

> **lane-ml（MidnightLive 用の改造版）の注意**: このブランチには「題名 + メーター」の画面（W2-GR1）が無い。`image` が読めないゲームは何も出さず、従来どおり
> 「窓を最初に出して、黒地に小さな点の読み込み表示（`core/LoadMark`）」になる。`image` が読めたときは、ゲームの窓を最初のフレームまで隠し、
> 読み込み表示も出さない（キーアートが出ている間の二重を避ける）。入口は `core/GameSplashGate`（キーアートだけの簡易版）、設定の解析は `core/SplashGame.h`（必要な部分だけ）。
> 進み具合は `Application` の起動の段階（`SplashScreen::SetStage`）から計算する。ビルド設定窓の欄・ビルド時の画像検査は未移植。
> 窓の確認は `DX12Engine.exe --splash-preview <dir> --splash-keyart <PNG>`（窓なし）と、`DX12E_SPLASH_NOSHOW=1` の検査モード（ログの `GameBoot:` / `GameSplash:` 行）。

## 動き

1. ゲームの exe を起動すると、`game.pak` をマウントした直後（重い初期化の前）にスプラッシュの準備を始める。画像のデコードは専用スレッドで行うので、ゲームの初期化を待たせない。
2. プロセスの開始から `showAfterMs` までにゲームの準備ができたら、スプラッシュを**一度も出さずに**ゲームの窓を出す。
3. 間に合わなければ、`showAfterMs` の時点でスプラッシュを出す（フェードイン 150ms）。ほかのアプリの上には割り込まない。
4. ゲームの準備ができても、出してから `minShowMs` は見せる（チラつき防止）。
5. 時間を満たしたら、ゲームの窓を出し、その上でスプラッシュが 250ms でフェードアウトして消える。

スプラッシュの上のマウスは待機カーソル。クリックしても閉じない。タスクバーには、ゲームの題名とゲームのアイコンで出る。

`--background` と環境変数 `DX12E_NO_SPLASH=1` では出さない。

## assets/splash.json

ゲームの `assets/splash.json`（どのキーも任意）。

```json
{
  "title": "ゲームの題名",
  "version": "1.0",
  "accent": "#F0C23B",
  "image": "splash/splash.png",
  "showAfterMs": 500,
  "minShowMs": 1000,
  "progressBar": true
}
```

| キー | 既定 | 意味 |
|---|---|---|
| `title` / `version` / `accent` | （pak のマニフェスト） | 題名・版・アクセント色（`#RRGGBB`）。画像が無いときの「題名 + メーター」の画面と、進み具合のバーの色に使う。読みにくい色は既定に戻る |
| `image` | なし | assets からの相対パス。PNG（透過可）か JPG。無い・読めない・大きすぎるときは、題名 + メーターの画面になる |
| `showAfterMs` | 500 | 起動からこの時間までにゲームの準備ができたら、一度も出さない。0 なら必ず出す。0〜5000 に丸める。画像モードも題名 + メーターも同じ規則 |
| `minShowMs` | 1000 | 一度出したら、最低この時間は見せる。0〜5000 に丸める |
| `progressBar` | true | 画像の下端に、起動の進み具合の細いバーを出す（実際の起動の進捗。色は `accent`、無ければ白） |

範囲外の数値は端へ丸められ、型が違う値（`"500"` や `true` など）は既定のまま。`image` は assets の中の相対パスだけ（絶対パス・`..`・バックスラッシュは無視される）。

## 画像の作り方

- 推奨は **1280x720** の PNG。原寸に表示倍率（DPI）を掛けた大きさで出し、画面の作業領域の 70% に収まらなければ縦横比を保って縮める。拡大はしない。
- PNG の**透過がそのまま出る**。角丸や形抜きの画像にすると、窓もその形になる。
- 上限は **4096px 角・8MB**。超えると使われず（題名 + メーターの画面になる）、ビルドのログに警告が出る。
- 下端に進み具合のバーが重なる。大事な絵は下端から少し離す。

## エディタでの設定

「ビルド設定」窓の「起動スプラッシュ」欄で、画像（assets の PNG / JPG から選ぶ）、「遅いときだけ出す (ms)」、「最低表示 (ms)」、「進み具合のバー」を設定する。保存先は `assets/splash.json`（`title` などの既存のキーは保たれる）。`splash.json` が JSON として読めないときは、上書きせずに欄を無効にする。

ビルド時（`RunBuildPipeline`）は、`image` が指定されているのにファイルが無い・使えない画像（大きすぎる・PNG / JPG として読めない）のとき、ビルドログに警告を出す。ビルドは止めない。

## 検査

- 窓を出さずに見た目を確かめる: `DX12Engine.exe --splash-preview <出力dir> --splash-keyart <画像> [--dpi-scale N] [--splash-game-accent #RRGGBB] [--splash-no-progress-bar] [--splash-work 幅,高さ]`。進み具合 0% / 50% / 100% の `keyart_0.png` / `keyart_50.png` / `keyart_100.png` を書く。
- 純ロジック: `KeyArtSplashTests`（状態遷移・画像ヘッダ・窓の大きさ・`splash.json` の解析・ビルド設定窓の読み書き）。
- モジュールの実スレッド: `GameKeyArtSplashSelfTest`（窓は作らない。速い起動で一度も出ない / 遅い起動で出る / `minShowMs` / callback は 1 回だけ）。
- 実ブート: `tests/game_boot_splash_test.ps1`（`DX12E_SPLASH_NOSHOW=1`。ログの `GameBoot:` と `スプラッシュ: GameSplash:` の行で、速いときは出ない・遅いときは出ることを見る）。

## 実装メモ（他のレーンへ移すとき）

- 自己完結のモジュール: `src/core/GameKeyArtSplash.{h,cpp}`（Win32 + WIC）と `src/core/KeyArtSplashLogic.h`（純ロジック・ヘッダオンリー）。SplashScreen には依存しない。
- 統括: `src/core/GameSplashGate.{h,cpp}`（画像モードと題名 + メーターの選択、`SplashScreen` の API からの転送）。`SplashScreen::SetStage / SetStageProgress / SetProgress / Finish / PumpMainThread / Close` の先頭に転送の 1 行がある。
- `Application` の「窓を隠して始める」判定は、スプラッシュを**まだ出していない間**も隠す（`GameGateActive`）。
- `splash.json` の解析: `src/core/SplashGame.h`。エディタの読み書き: `src/editor/StartupSplashSettings.h`。
