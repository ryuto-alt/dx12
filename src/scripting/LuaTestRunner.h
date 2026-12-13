#pragma once
// Lua のユニットテストの実行器（docs/LUA_POWERUP_PLAN.md E-15 層 2/3）。
//
//   DX12Engine.exe --lua-test <project> [pattern | --pattern <p>] [--out <file.json>] [--test-timeout <sec>] [--total-timeout <sec>]
//
// 窓も GPU も作らない（ScriptEngine + Scene(registry) + EventBus だけ）。<project>/tests/**/*.test.lua を集め、
// テスト 1 件ごとに「Play 開始と同じ順序」で Lua を作り直して（= 件どうしで状態が漏れない）実行し、
// 結果を JSON で標準出力へ出す。終了コード: 0 = 全部通った / 1 = 失敗あり / 2 = 実行できなかった（テスト 0 件を含む）。
//
// テストの書式・使える関数は docs/SCRIPTING.md「Lua のテスト」。
// 実装メモ: テスト本体は Lua のコルーチンで走り、step(n) / spawn(...) は yield で C++ に依頼する
// （ScriptEngine に生の lua_State を出さずに済む。C++ 側は EvalLua 経由で再開するだけ）。

#include <string>
#include <vector>

namespace dx12e::luatest
{

struct CaseResult
{
    std::string file;      // <project>/tests からの相対（例 "door.test.lua"）
    std::string name;      // describe の入れ子を " > " でつないだ名前
    bool        passed = false;
    std::string message;   // 失敗の理由（file:line: を含む）。通ったら空
    double      ms = 0.0;
};

struct Report
{
    std::string              project;
    std::string              pattern;
    std::vector<std::string> files;    // 見つけた *.test.lua
    std::vector<CaseResult>  cases;
    std::vector<std::string> errors;   // ファイル単位のエラー（読み込み失敗・テスト 0 件など）
    int                      passed = 0;
    int                      failed = 0;
    double                   totalMs = 0.0;
    bool Ok() const { return errors.empty() && failed == 0 && !cases.empty(); }
};

// pattern は「<file> :: <name>」に対する大文字小文字を無視した部分一致。空なら全部。'*' は任意の文字列。
bool MatchPattern(const std::string& pattern, const std::string& text);

// 実時間の締め切り。超えたテストは失敗として記録して次へ進み、全体を超えたら残りを走らせずそこまでの結果を出す。
struct Options
{
    double perTestSec = 60.0;    // テスト 1 件（既定 60 秒）
    double totalSec   = 600.0;   // 全体（既定 600 秒）
};

// <project>: プロジェクトのフォルダ（.dx12proj を渡したらその親）。★フォルダに .dx12proj が無ければ実行しない
// （任意のフォルダのスクリプトを走らせないため）。実行中の saves/ への書き込みは一時フォルダへ向け、終わったら消す。
Report RunProject(const std::string& project, const std::string& pattern, const Options& opts = {});

std::string ToJson(const Report& r);

// main から呼ぶ入口。JSON を標準出力（と outFile があればそこ）へ書いて終了コードを返す。
int RunCli(const std::string& project, const std::string& pattern, const std::string& outFile, const Options& opts = {});

} // namespace dx12e::luatest
