# エラー処理の方針

失敗の種類ごとに、使う道具を 1 つに決める。迷ったらこの表で選ぶ。

| 失敗の種類 | 使うもの | 例 |
|---|---|---|
| 初期化の致命的なエラー（続けられない） | **例外**（`ThrowIfFailed` / `std::runtime_error`）。入口（`main.cpp` / `Application::Run`）で受けて、クラッシュレポートかダイアログへ | デバイスが作れない、シェーダ（.cso）が読めない、Agility SDK が無い |
| 利用者の操作の失敗（想定内。やり直せる） | **結果型**（`bool` + 理由の文字列 / `std::optional`）を返し、呼び出し側が**トースト**（`ctx.Notify` / `ui::Toast`）で知らせる。例外は投げない | 保存先に書けない、ファイルが壊れている、名前が重複 |
| 内部の不変条件（コードのバグでしか起きない） | **`UNO_CHECK(cond, "理由")`**（`core/Assert.h`）。Release でも効く。Logger に記録し、Debug ではその場で止まり、Release では `std::logic_error` を投げる | 配列の添字が範囲内のはず、ポインタが null でないはず |
| ログ | **Logger**（`core/Logger.h`。`Logger::Info / Warn / Error`） | 起動の経過、警告、診断 |

## 使い分けの決まり

- **利用者の操作で起きることに `UNO_CHECK` を使わない。** 入力が悪いのは想定内で、結果型とトーストで返す。
- **`UNO_CHECK` と `DX_ASSERT` の違い。** `DX_ASSERT` は Debug のときだけ効き、Release では何もしない。「Release でも守りたい前提」は `UNO_CHECK`、「開発中に気づければ十分な前提」は `DX_ASSERT`。
- **`catch (...)` は書かない。** 受けるなら型を絞り、握りつぶさず Logger に記録する。どうしても全部受ける場所（スレッドの入口、プラグインの境界）は、理由をコメントに書いて Logger へ出す。
- **`printf` / `std::cerr` / `OutputDebugString` / `spdlog::` を直接書かない。** 出力は Logger を通す（Logger がファイルと画面とデバッガへの出し分けを持つ）。
- 例外を投げる関数は、呼ぶ側が受ける場所まで例外で抜けてよい形にしておく（RAII。`new` / `delete` を直接書かない）。

## 現状の数（2026-12-16、v3.5.0 c1892780、`src/` 配下）

| 書き方 | 件数 | 扱い |
|---|---|---|
| `catch (...)` | 78 | ラチェット対象 |
| `printf` 系（`printf` / `snprintf` / `fprintf` ほか、`...printf(` で終わる呼び出し） | 452 | ラチェット対象（多くは `snprintf` の文字列組み立て。ログ出力そのものは `fprintf` / `printf` の一部） |
| 生の出力（`std::cerr` / `std::cout` / `OutputDebugString`） | 25 | ラチェット対象 |
| `spdlog::` の直書き（Logger の外） | 26 | ラチェット対象（Logger 自身の実装も数える） |
| `assert(` 系（`static_assert` を含む行の数） | 204 | 対象外（`static_assert` は型の検査でコンパイル時） |
| `DX_ASSERT(` | 38 | 対象外。**Release では無効**（`((void)0)`） |
| 生の `assert(` | 3 | 対象外 |

数え方は `tests/error_ratchet_test.cpp` と同じではなく、上は `rg` による概算（`assert(` 系と `DX_ASSERT`）。ラチェットの 4 種類は同テストの数え方で、基準値は `tests/data/error_ratchet_baseline.json`。

## ラチェット（増やさない仕組み）

`ErrorRatchetTests`（ctest）が、`src/` の `catch (...)` / `printf` 系 / 生の出力 / `spdlog::` の件数を数え、基準値より**増えたら落ちる**。

- 失敗したら、増えたカテゴリと件数の多いファイルを表示する。新しい書き方を Logger か結果型へ直す。
- 減らしたときは、`tests/data/error_ratchet_baseline.json` の値を下げる（テストが「下げてよい」と表示する）。
- 現在の基準値を作り直す必要があるときは `ErrorRatchetTests --print <src のフォルダ>` で JSON を出す。
- v3.8.0（UI v2）で printf 系の基準値を 452 → 468 に上げた。画面に出す短い文字列（%、件数、時刻、工程の番号）の組み立てで、ログ出力ではない。次に UI を触るときに `std::format` へ寄せて下げる。
- **既存分を減らすのは今回の範囲外。** 新しく足さないことだけを守る。

## UNO_CHECK

`core/Assert.h` に定義だけ足した（まだどこからも使っていない）。

```cpp
UNO_CHECK(index < items.size(), "items の添字が範囲外");
```

- Debug: Logger に `Error` を出して `__debugbreak()`。
- Release: Logger に `Error` を出して `std::logic_error` を投げる。入口の例外処理（クラッシュレポート）に流れる。

使い始めるのは別の作業で、1 か所ずつ「本当に不変条件か」を確かめてから置く。
