#pragma once
// デバッガの設定（ブレークポイント・ウォッチ・エラーで止まる）の保存と読み込み。プロジェクトの `.uno/debugger.json`。
// 形式: {"version":1,"breakOnError":true,"breakOnce":true,
//        "breakpoints":[{"file":"components/Door.lua","line":12,"condition":"hp<3","hitCount":0,"enabled":true}],
//        "watches":["self.hp"]}
// 壊れたファイル・存在しないファイルは「設定なし」として扱う（落ちない）。書き込みは一時ファイル → 置き換え。

#include <string>

namespace dx12e::luadbg
{
class Debugger;

// 戻り値: 読めたら true。読めなければ既存の設定は変えない
bool LoadSettings(Debugger& dbg, const std::string& path);
bool SaveSettings(const Debugger& dbg, const std::string& path);

// プロジェクトを切り替えたとき（初回・別プロジェクト）だけ設定を読み込む。同じプロジェクトなら何もしない。
void SyncProject(Debugger& dbg, const std::string& projectDir);
// 前回の保存から BreakpointVersion が進んでいれば保存する（毎フレーム呼んでよい）。保存したら true
bool SaveIfChanged(Debugger& dbg);
void ResetSyncForTest();

// プロジェクトのルート（末尾 / 付き可）から `.uno/debugger.json` のパスを作る
std::string SettingsPathFor(const std::string& projectDir);

} // namespace dx12e::luadbg
