#pragma once
// モジュールの関数を `mod.f(...)` でも `mod:f(...)` でも呼べるようにする（docs/LUA_POWERUP_PLAN.md E-17 付記 / ユーザー決定）。
//
// 以前は束縛ごとに流儀がばらばらだった（nav は '.' 専用 + 先頭の自分を読み飛ばす、display / ui / fx / events / net は
// ':' 専用で先頭の self を捨てる、time / Sequence / save は '.' 専用）。間違った方で呼ぶと、先頭引数がずれて
// 型エラーになるか、黙って別の意味になった。
// 束縛の登録が終わったあと（prelude の読み込み後）に 1 度だけ呼ぶと、対象のテーブルの全関数を薄い包みに替える:
//   '.' が本来の流儀のテーブル : 先頭引数がそのテーブル自身なら読み飛ばす
//   ':' が本来の流儀のテーブル : 先頭引数がそのテーブル自身でなければ、テーブルを先頭に足す
// どちらの呼び方でも同じ結果になり、既存の書き方は変わらない。サブテーブル（time.video / taa.v2）は '.' 本来のモジュールだけ再帰的に包む
// （':' 本来の display / ui / fx / events / net のサブテーブルは、'.' で呼ぶものが混ざりうるので包まない）。
// 包みのチャンク名は "=callstyle"。失敗は Logger::Error に出す。
//
// ★対象はテーブル（nav / ai / save / hw / shader / post / ssao / taa / Sequence / fx / net / display / ui / events / time / fs /
//   actions / task / Lighting / FX / vfx / uifx / Anim / Flick / Tween）。scene / input / camera / physics / audio は
//   userdata（型のインスタンス）なので ':' 専用のまま（`scene.f()` の形は作らない）。
//   charge / Actor のようなオブジェクト（インスタンスを作って ':' で使うもの）も対象外。

namespace sol { class state; }

namespace dx12e
{

void ApplyDualCallStyle(sol::state& lua);

} // namespace dx12e
