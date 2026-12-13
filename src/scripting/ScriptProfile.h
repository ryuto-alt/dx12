#pragma once
// Lua のスクリプト単位・コールバック単位の処理時間の集計（常時 ON の軽量版。docs/LUA_POWERUP_PLAN.md E-08 A）。
//
// 仕組み:
//   - ScriptBudget の Guard が、いちばん外側の呼び出しの開始・終了で steady_clock を 1 回ずつ読んでいる。
//     その差（ms）を (スクリプト名, コールバック名) ごとに足し込む。Lua のフックは増やさない。
//   - 入れ子の Guard（OnUpdate の中で呼ばれたイベントハンドラなど）は外側の時間に含まれるので別計上しない。
//   - 1 フレームに 1 回 NextFrame() を呼ぶと、そのフレームの合計が EMA（指数移動平均）に畳まれる。
//   - 集計は Lua を動かすスレッド（メイン）だけが触る。読む側（MCP の perf_stats・エディタ）も同じスレッド。
//
// 出力: Top(n) = フレームあたりのコスト（frameMs の EMA）が大きい順の上位 n 件。
//   avgMs   … 1 回の呼び出しの平均（EMA）
//   maxMs   … 直近およそ 2 窓（kWindowFrames×2 フレーム）の 1 回の最大
//   calls   … Play 開始（Reset）からの呼び出し回数
//   frameMs … 1 フレームあたりの合計（EMA）。並べ替えの基準
//
// スクリプト名はコンポーネントの scriptPath（"components/Door.lua"）、game.lua は "scripts/game.lua" 等。
// コールバック名は "OnUpdate" / "OnStart" / "event" / "timer" / "OnDestroy" / "eval" / "OnMessage"（entity:send の受け手）/
// "OnReload"（preserve リロード）/ "instantiate"（scene:instantiate のコールバック）/ "load"（トップレベル。require したモジュールの分も含む）など。
// timer は time.after / every / task のコルーチンを回す tick 1 本ぶん（タスクとタイマーは同じ tick の中で回るため分けない）。

#include <cstdint>
#include <string>
#include <vector>

namespace dx12e::scriptprofile
{

constexpr int kWindowFrames   = 120;   // maxMs の窓
constexpr int kStaleFrames    = 900;   // これだけ呼ばれなかった項目は捨てる（削除されたエンティティなど）
constexpr int kMaxEntries     = 4096;  // 項目数の上限（これ以上は新規項目を数えない）

struct Entry
{
    std::string script;
    std::string callback;
    double avgMs   = 0.0;
    double maxMs   = 0.0;
    double frameMs = 0.0;
    std::uint64_t calls = 0;
};

// 名前を「安定した文字列」にして返す（同じ中身なら同じポインタ。プログラムの終わりまで解放されない）。
// Guard はコンストラクタの時点でスクリプト名 / ラベルをここで確定させ、以後は返ったポインタだけを持つ。
//   → OnUpdate の中で自分を消す（LuaScript ごと scriptPath が解放される）ような使い方でも、デストラクタが解放済みの領域を読まない。
// 既に登録済みの名前の引き当てはコピーをしない（毎フレーム呼んでよい）。種類が kMaxInterned を超えたら "(多すぎる)" を返す。
// スレッドセーフ（短いロック）。
constexpr int kMaxInterned = 8192;
const std::string* Intern(const std::string& s);

// 既定は ON。OFF にすると Record / NextFrame は何もしない（ベンチの比較用）。
void SetEnabled(bool on);
bool Enabled();

// Record / NextFrame / Reset / Top / TotalFrameMs は Lua を動かすスレッド（メイン）だけが呼ぶ。
// デバッグビルドでは、最初に呼んだスレッド（Reset で解除）以外から呼ぶと assert で落ちる。
//
// 項目が kMaxEntries で満杯のときは、frameMs が最小の項目を追い出して新しい項目を入れる（新規を捨てない）。
//
// Guard のデストラクタが呼ぶ。script は空でもよい（"(不明)" として数える）。callback は静的な文字列リテラル。
// script は Intern の戻り値（Guard が渡す）か、呼び出しの間だけ生きていればよい（中身はコピーして持つ）。
void Record(const std::string* script, const char* callback, double ms);

// 1 フレームに 1 回（ScriptEngine::CallOnUpdate の頭）。
void NextFrame();

// Play 開始など。全項目を捨てる。
void Reset();

// 上位 n 件（frameMs の降順）。
std::vector<Entry> Top(int n);

// 全項目の frameMs の合計（Lua が 1 フレームに使った時間 ms の EMA）。
double TotalFrameMs();

} // namespace dx12e::scriptprofile
