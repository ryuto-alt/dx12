#pragma once
// events:emit のペイロードと entity:send の引数に渡せる値（docs/LUA_POWERUP_PLAN.md E-12 / D-11 (a)）。
//
//   数値 / 真偽 / 文字列 / Entity / Vec3 と、それらだけを持つ「浅い」テーブル（入れ子のテーブルは不可）。
//   送る側で C++ の値へ**コピー**し、受け取る側ごとに新しい Lua の値を作り直す。
//   → 送信後に元のテーブルを書き換えても届いた中身は変わらず、受け手どうしも互いの書き換えが見えない
//   （参照共有によるコンポーネント間の意図しない書き換えを避ける）。
//
// ★このヘッダは sol2 を使うので、呼び出し側が先に <sol/sol.hpp>（SOL_ALL_SAFETIES_ON つき）を include しておくこと。
//   （sol のヘッダを先に読んだ TU だけが読む。安全チェックの設定が TU 間でずれる ODR 違反を避けるため）

#ifndef SOL_VERSION
#error "scripting/ScriptPayload.h は <sol/sol.hpp> の後に include すること"
#endif

#include <entt/entt.hpp>
#include <DirectXMath.h>
#include <cstdint>
#include <string>
#include <vector>

namespace dx12e::payload
{

struct Entry;

struct Value
{
    enum class Kind { Number, Bool, String, Entity, Vec3, Table };
    Kind kind = Kind::Number;
    double       num = 0.0;
    bool         isInt = false;   // Lua の整数として渡された（受け手にも整数で返す。1 が 1.0 にならない）
    long long    inum  = 0;
    bool         b   = false;
    std::string  str;
    std::uint32_t ent = 0;                    // entt の整数 id（世代つき）
    DirectX::XMFLOAT3 vec{0, 0, 0};
    std::vector<Entry> table;                 // Kind::Table（浅い。要素は Table 以外）
};

struct Entry
{
    bool        isInt = false;                // 配列の添字（数値キー）
    double      n = 0.0;
    std::string s;                            // 文字列キー
    Value       val;
};

constexpr std::size_t kMaxTableEntries = 256;   // これを超える大きなテーブルは警告して先頭だけ運ぶ

// Lua の値 → Value。対応しない型（関数・入れ子のテーブルなど）は false で why に理由。
// allowTable=false なら Table も拒否（テーブルの中身を読むとき）。
bool Capture(const sol::object& o, Value& out, std::string& why, bool allowTable = true);

// Value → Lua の値。Entity は reg から作る（無効でも Entity は作る。受け手は :isValid() で確かめる）。
sol::object Push(sol::state_view L, const Value& v, entt::registry* reg);

} // namespace dx12e::payload
