#pragma once
// Lua の実行時間の上限（無限ループでエディタ / ゲームが固まるのを止める）。
//
// 仕組み（監視スレッド方式。普段の負荷はゼロ）:
//   - 普段は Lua にフックを張らない。Guard に入るとき、期限（開始 + 上限）と「いま実行中の lua_State」を
//     記録するだけ（小さな mutex と atomic。Lua の実行速度には一切影響しない）。
//   - 監視スレッド（Install で起動・Uninstall で停止。ScriptEngine と同じ寿命）が 50ms ごとに起き、
//     期限を過ぎた Guard があれば、Guard を開いた state と「いま実行中の state」へ
//     lua_sethook(count=1, 全マスク) を設定する。lua.c の laction と同じく、別スレッドから呼べる唯一の API。
//     監視スレッドは lua_sethook 以外の Lua API には触らない。
//   - フックは Lua のスレッドで呼ばれたときに Lua エラーで中断する。中断が続く間は命令ごとに
//     エラーにする（pcall で握りつぶして続行されないため）。
//   - Guard を抜けるとき、中断していたら Guard の state のフックを外し、「中断の状態」を解除する。
//     コルーチンなど別のスレッドに残ったフックは、次に動いたときに自分で外れる（中断の状態でなければ即解除）。
//     古いフックが次の正常な呼び出しを止めることはない。
//
// 「いま実行中の state」の追跡:
//   フックはスレッドごと。コルーチンの中のループを止めるには、そのスレッドへフックを張る必要がある。
//   Install が coroutine.resume / coroutine.wrap を包み、resume の前後で現在の state を差し替える
//   （エンジンの task / time / Sequence の prelude も Lua の coroutine.resume を使うので同じ経路）。
//
// C の関数の中（巨大な文字列処理など）は止められない。入力の長さの上限（ScriptSandbox）で抑えている。
//
// 使い方:
//   scriptbudget::Install(L);                       // Lua state を作った直後（サンドボックス適用のあと、prelude より前）
//   { scriptbudget::Guard g(L, &scriptPath);        // Lua を呼ぶ入口で 1 つ置く
//     auto r = fn(...);
//     if (g.Tripped()) { /* 止めた。スクリプトを止める等の後始末 */ } }
//   scriptbudget::Uninstall();                      // state を捨てるとき（Install と対）
// Guard の入れ子は外側の期限を共有する（内側で期限を延ばせない）。
// Guard が 1 つも無い所から呼ばれた Lua は監視しない（呼び出し口の側に Guard を置くこと）。
//
// 中断時のメッセージ: 「スクリプトが長時間戻らないため止めました: <ファイル名>」

#include <cstdint>
#include <string>

struct lua_State;
struct lua_Debug;

namespace dx12e::scriptbudget
{

constexpr int kWatchIntervalMs = 50;     // 監視スレッドが期限を見る間隔
constexpr int kDefaultLimitMs  = 3000;   // 1 回の呼び出しの上限（ミリ秒）

// L に coroutine の追跡を仕込み、監視スレッドを（まだなら）起動する。Uninstall と対で呼ぶ（参照カウント）。
void Install(lua_State* L);
void Uninstall();
void SetLimitMs(int ms);   // 既定 kDefaultLimitMs。テスト用に短くできる
int  LimitMs();

// ---- フックの共有（Lua デバッガ。scripting/debugger/LuaDebugger.h）----
// lua_sethook は state ごとに 1 本しか張れないので、ScriptBudget が張るフック（Hook）を唯一の入口にして、
// 上限切れでなければ共有フックへ配る。デバッガを使っていないとき（SetSharedHook(nullptr, 0)）はフックを一切張らない。
//   fn   … 共有フック（lua_Hook と同じ形）。呼ばれるのは mask に含めたイベントだけ（LUA_MASKLINE など）
//   mask … LUA_MASK*。Install した state と、coroutine.resume / wrap を通った state（新しい coroutine は作った state から引き継ぐ）へ配る
// Lua を動かすスレッド（メイン）だけが呼ぶ。
using SharedHookFn = void (*)(lua_State*, lua_Debug*);
void SetSharedHook(SharedHookFn fn, int mask);
bool HasSharedHook();

// デバッガが止まっている間、上限（3 秒）の時計を止める。止まっていた時間は期限へ足し戻し、処理時間の集計（ScriptProfile）からも引く。
// 入れ子可（最後の Resume で再開）。
void SuspendClock();
void ResumeClock();
bool ClockSuspended();

// 実行中の Guard の残りを強制的に中断する（デバッガの停止中に「Stop・シーン切替・ウィンドウを閉じる」の要求が来たとき）。
// 以後、Lua の命令ごとに message のエラーを起こし、いちばん外側の Guard が閉じたら解除される。Tripped() は true にしない
// （上限切れではないので、game.lua の OnUpdate を止めたりしない）。
void RequestAbort(const char* message);
bool Aborting();

// いちばん外側の Guard を開くたびに増える通し番号。デバッガのステップが「呼び出しをまたいだか」を知る。
std::uint64_t OutermostSerial();

// デバッガの停止などで止まっていた累計時間（ns）。
std::int64_t PausedNs();

class Guard
{
public:
    // label は中断メッセージに出す名前（スクリプトのパスなど）。nullptr なら Lua のチャンク名。
    // label / profileScript は Guard を作る時点で中身を確定させる（scriptprofile::Intern）ので、その後に呼び出し側の文字列が
    // 解放されても（OnUpdate の中で自分を消すなど）Guard は読まない。呼び出し側は Guard のコンストラクタの間だけ生きていればよい。
    // callback = 処理時間の集計（ScriptProfile）に出すコールバック名（"OnUpdate" 等。静的な文字列リテラル）。
    // profileScript = 集計に出すスクリプト名。nullptr なら label を使う（イベントのように label がスクリプト名でないとき用）。
    // いちばん外側の Guard だけが、開始から終了までの時間を ScriptProfile へ足す（入れ子は外側に含まれる）。
    explicit Guard(lua_State* L, const std::string* label = nullptr, const char* callback = nullptr,
                   const std::string* profileScript = nullptr);
    ~Guard();
    Guard(const Guard&) = delete;
    Guard& operator=(const Guard&) = delete;

    // この Guard の間に上限へ達して中断したか（入れ子の内側で達した場合も外側から true になる）
    bool Tripped() const;

private:
    lua_State*         m_L;
    bool               m_outermost;
    const std::string* m_prevLabel;
    const std::string* m_profileScript;   // 集計に出すスクリプト名（label か profileScript）
    const char*        m_callback;
    std::int64_t       m_startNs;         // steady_clock の開始時刻（ns。いちばん外側のときだけ意味がある）
    std::int64_t       m_pausedAtStartNs = 0;   // 開始時点の PausedNs()（停止していた時間を集計から引く）
};

} // namespace dx12e::scriptbudget
