#pragma once
// Lua の実行時間の上限（無限ループでエディタ / ゲームが固まるのを止める）。
//
// 仕組み: lua_sethook の命令数カウント（kCheckEvery 命令ごと）で時計を見て、
// いちばん外側の呼び出し（Guard）が始まってから上限を超えていたら Lua エラーで中断する。
// 命令数カウントなので普段の負荷は「1 万命令ごとに時計を 1 回読む」だけ。
//
// 使い方:
//   scriptbudget::Install(L);                       // Lua state を作った直後（prelude より前）
//   { scriptbudget::Guard g(L, &scriptPath);        // Lua を呼ぶ入口で 1 つ置く
//     auto r = fn(...);
//     if (g.Tripped()) { /* 止めた。スクリプトを止める等の後始末 */ } }
// Guard の入れ子は外側の期限を共有する（内側で期限を延ばせない）。
// Guard が 1 つも無い所から呼ばれた Lua は監視しない（呼び出し口の側に Guard を置くこと）。
//
// 中断時のメッセージ: 「スクリプトが長時間戻らないため止めました: <ファイル名>」
// 中断後は期限切れが続く間、命令ごとにエラーにする（pcall で握りつぶして続行されないため）。

#include <string>

struct lua_State;

namespace dx12e::scriptbudget
{

constexpr int kCheckEvery    = 10000;   // 何命令ごとに時計を見るか
constexpr int kDefaultLimitMs = 3000;   // 1 回の呼び出しの上限（ミリ秒）

void Install(lua_State* L);
void SetLimitMs(int ms);   // 既定 kDefaultLimitMs。テスト用に短くできる
int  LimitMs();

class Guard
{
public:
    // label は中断メッセージに出す名前（スクリプトのパスなど）。nullptr なら Lua のチャンク名。
    // label が指す文字列は Guard の寿命の間、生きていること。
    explicit Guard(lua_State* L, const std::string* label = nullptr);
    ~Guard();
    Guard(const Guard&) = delete;
    Guard& operator=(const Guard&) = delete;

    // この Guard の間に上限へ達して中断したか（入れ子の内側で達した場合も外側から true になる）
    bool Tripped() const;

private:
    lua_State*         m_L;
    bool               m_outermost;
    const std::string* m_prevLabel;
};

} // namespace dx12e::scriptbudget
