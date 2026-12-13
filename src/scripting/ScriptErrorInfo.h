#pragma once
// Lua のエラー文から「どのファイルの何行目か」と traceback を取り出す（docs/LUA_POWERUP_PLAN.md E-10）。
//
// 入力は sol2 / luaL_traceback が作る文字列:
//   components/Door.lua:12: attempt to index a nil value (field 'x')
//   stack traceback:
//   \t[C]: in function 'error'
//   \tcomponents/Door.lua:12: in function <components/Door.lua:10>
// チャンク名は E-01 で `@<assets 相対パス>`（game.lua はプロジェクト相対）なので、エラー文の位置がそのままファイル名になる。
// `.lua:<行>` を含むトークンを位置とみなす（Windows の絶対パスの `C:` も扱える）。
//
// 純関数（Lua にも ECS にも依存しない）。tests/script_error_info_test.cpp。

#include <string>
#include <vector>

namespace dx12e::scripterr
{

struct Frame
{
    std::string file;   // "components/Door.lua"
    int         line = 0;
    std::string text;   // traceback の 1 行（先頭の空白・タブを除いたもの）
};

struct Info
{
    std::string file;      // エラーの位置（無ければ空）
    int         line = 0;
    std::string message;   // 1 行目から先頭の "file:line: " を除いたもの
    std::vector<Frame> stack;   // traceback の各行（[C] の行も入れる。file が空のものは Lua 側の位置が無い行）
};

// text が空なら全部空の Info。
Info Parse(const std::string& text);

// "components/Door.lua:12" の形。file が空なら空文字。
std::string Location(const Info& info);

// text の中の最初の `<ファイル>.lua:<行>` を取り出す。見つからなければ false。
bool FindLocation(const std::string& text, std::string& file, int& line);

} // namespace dx12e::scripterr
