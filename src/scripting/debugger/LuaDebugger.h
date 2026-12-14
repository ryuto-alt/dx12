#pragma once
// Lua デバッガのコア（UI・エンジン本体から分けてある。DAP（docs/LUA_POWERUP_PLAN.md の E-07）からも同じコアを使う）。
// 方式・理由・安全性の約束は docs/LUA_DEBUGGER.md。
//
// 要点:
//   ・止め方 = 「停止位置の中で、ホストが 1 フレームずつ UI と MCP だけを回し続ける」（入れ子ポンプ方式）。
//     止まっている間 Lua は 1 命令も進まない。Lua の状態は止まった位置のまま生きているので、
//     ローカル・アップバリュー・評価・ステップ・続行は、止まったスレッドへ直接問い合わせるだけで済む。
//   ・ホスト（IHost）は Pump() が false を返す（Stop・シーン切替・ウィンドウを閉じる等が来た）と、
//     実行中の Lua を安全に打ち切って（ScriptBudget の強制中断）呼び出し元へ戻る。落ちない。
//   ・フックは ScriptBudget の 1 本から配る（SetSharedHook）。ブレークポイントもステップも一時停止の要求も無いときはフックを張らない。
//   ・エラーで止まるのは Lua のメッセージハンドラ（ErrorHandler。sol2 の既定ハンドラの代わりに入れる）。エラーが起きたその場の
//     スタックが残っているので、ここで止めれば例外位置のコールスタック・ローカルがそのまま見える。pcall で握りつぶされるエラーでは止まらない。
// すべてメイン（Lua を動かす）スレッドだけが呼ぶ。

#include <cstdint>
#include <string>
#include <vector>

struct lua_State;
struct lua_Debug;

namespace dx12e::luadbg
{

enum class StopReason { Breakpoint, Step, Pause, Error };
const char* StopReasonName(StopReason r);

struct Breakpoint
{
    std::string file;            // チャンク名（"@" を除く）と同じ形。末尾一致で照合する（"components/Door.lua"）
    int         line      = 0;
    std::string condition;       // 空 = 無条件。Lua の式（止まる位置のローカルが見える）
    int         hitCount  = 0;   // 0 = 毎回。N = N 回目以降に止まる（条件を満たした回だけ数える）
    bool        enabled   = true;
    int         hits      = 0;   // 実行時の通過回数（保存しない。Play 開始で 0）
};

struct StopInfo
{
    StopReason  reason     = StopReason::Pause;
    std::string file;
    int         line       = 0;
    std::string message;          // Error のときのエラー文。条件式のエラーもここ
    int         breakpoint = -1;  // Breakpoint のとき、Breakpoints() の添字
    std::uint64_t serial   = 0;   // 止まるたびに増える通し番号（UI が止まり直しを検出する）
};

struct FrameInfo
{
    int         index  = 0;       // 0 = いちばん内側（止まった位置）
    std::string name;             // 関数名（取れなければ "?" / "main chunk"）
    std::string what;             // "Lua" / "C" / "main"
    std::string file;             // チャンク名（"@" を除く）。C 関数は空
    int         line   = 0;
    bool        isLua  = false;
};

struct Variable
{
    std::string name;
    std::string type;             // "number" "string" "table" ...
    std::string value;            // 表示用に整形した 1 行
    bool        expandable = false;
    int         childCount = 0;
    int         ord        = 0;   // Children の参照に使う位置（Locals/Upvalues では lua_getlocal の添字）
};

// 木のたどり方。root + path で 1 つの値を指す。
struct VarRef
{
    enum class Root { Local, Upvalue, Expr };
    int              frame = 0;
    Root             root  = Root::Local;
    int              index = 0;    // Local: lua_getlocal の添字 / Upvalue: lua_getupvalue の添字
    std::string      expr;         // Root::Expr（ウォッチ）
    std::vector<int> path;         // 子の ord（-1 = メタテーブル）
};

struct EvalResult
{
    bool        ok         = false;
    std::string value;
    std::string type;
    std::string error;
    bool        expandable = false;
    int         childCount = 0;
};

// エンジン側（Application）が実装する。
class IHost
{
public:
    virtual ~IHost() = default;
    // いま止まってよいか（シーン読み込み中・モード遷移中・ヘッドレスなどは false → 停止要求を無視して走り続ける）
    virtual bool CanStop() = 0;
    // 止まった直後に 1 回（一時停止の状態にする・マウスを解放する・パネルを開く等）
    virtual void OnStopped(const StopInfo& info) = 0;
    // 止まっている間、毎ループ呼ばれる。1 フレーム（窓のメッセージ・MCP の読み取り・エディタの描画）を回す。
    // false を返すと「続行できない要求が来た」として打ち切り（実行中の Lua を中断して戻る）。
    virtual bool Pump() = 0;
    // 再開した直後に 1 回（OnStopped の逆）。打ち切りのときも呼ばれる
    virtual void OnResumed(bool aborted) = 0;
};

class Debugger
{
public:
    static Debugger& Instance();

    void SetHost(IHost* host) { m_host = host; }
    IHost* Host() const { return m_host; }

    // ---- state の出入り（ScriptEngine::Initialize / Shutdown から）----
    // 新しい lua_State を使い始める。実行時の状態（ステップ・停止・通過回数）を捨て、ブレークポイントは残す。
    void AttachState(lua_State* L);
    void DetachState(lua_State* L);

    // ---- ブレークポイント ----
    void SetBreakpoints(const std::string& file, const std::vector<Breakpoint>& bps);   // その file の分を置き換える
    bool ToggleBreakpoint(const std::string& file, int line);                            // 戻り値 = 設定後に有効か
    bool RemoveBreakpoint(const std::string& file, int line);
    void ClearBreakpoints();
    const std::vector<Breakpoint>& Breakpoints() const { return m_bps; }
    int  BreakpointVersion() const { return m_bpVersion; }   // 変わったら UI が再描画・保存する

    void SetBreakOnError(bool on) { m_breakOnError = on; ++m_bpVersion; }
    bool BreakOnError() const { return m_breakOnError; }
    // 同じエラー（ファイル:行:文言）は 1 回だけ止める（毎フレーム出るエラーで止まり続けない）。Attach で忘れる
    void SetBreakOnceEachError(bool on) { m_errorOnce = on; ++m_bpVersion; }
    bool BreakOnceEachError() const { return m_errorOnce; }

    // 保存した設定の読み込み（.uno/debugger.json。LuaDebuggerStore.h）。bpVersion は進めない（読み込み直後に保存し直さない）
    void ReplaceSettings(std::vector<Breakpoint> bps, std::vector<std::string> watches, bool breakOnError, bool breakOnce);

    // ---- ウォッチ式（保存対象。評価は止まっている間だけ）----
    void AddWatch(const std::string& expr);
    void RemoveWatch(int index);
    const std::vector<std::string>& Watches() const { return m_watches; }

    // ---- 実行制御 ----
    // 止まっている間に呼ぶ（Continue / Step*）。止まっていなければ false。
    bool Continue();
    bool StepOver();
    bool StepIn();
    bool StepOut();
    // 走っている間に呼ぶ。次に実行する Lua の 1 行で止まる。
    void Pause();
    void CancelPause();

    bool IsStopped() const { return m_stopped; }
    bool IsPauseRequested() const { return m_pauseRequested; }
    const StopInfo& Stop() const { return m_stop; }
    // 止まっているスレッド（テスト・DAP 用）
    lua_State* StoppedState() const { return m_stopL; }

    // ---- 問い合わせ（止まっている間だけ有効。止まっていなければ空 / 失敗）----
    std::vector<FrameInfo> Stack(int maxFrames = 64);
    std::vector<Variable>  Locals(int frame);
    std::vector<Variable>  Upvalues(int frame);
    std::vector<Variable>  Children(const VarRef& ref);   // ref が指す値の子（テーブルの中身・メタテーブル）
    EvalResult             Evaluate(const std::string& expr, int frame = 0);   // 代入式・文も可。ローカルへの代入は書き戻す
    EvalResult             ValueOf(const VarRef& ref);

    // ---- 計測・内部 ----
    // フックが（ブレークポイントなどのために）張られているか
    bool HookInstalled() const;
    std::uint64_t HookEvents() const { return m_hookEvents; }

    // lua_pcall のメッセージハンドラ（sol2 の既定ハンドラの代わり）。エラー位置の traceback を付けて返す。
    // break-on-error が有効ならここで止まる。
    static int ErrorHandler(lua_State* L);

    // テスト用: 全部初期状態へ
    void ResetForTest();

private:
    Debugger() = default;
    friend struct DebuggerAccess;

    static void HookFn(lua_State* L, lua_Debug* ar);
    void OnLine(lua_State* L, lua_Debug* ar);
    void UpdateHook();
    bool NeedHook() const;
    void RebuildLineIndex();

    bool EnterStop(lua_State* L, StopReason reason, const std::string& message, int bpIndex, int levelBase);
    void ApplyResume();

    int  CheckBreakpoint(lua_State* L, lua_Debug* ar, std::string& condError);
    // 成功したら結果 1 つを L の天辺に積む（失敗は何も残さない）
    bool EvalToStack(lua_State* L, int level, const std::string& expr, bool allowStatement, std::string& err);
    int  FrameLevel(int frame) const { return m_levelBase + frame; }
    bool PushValue(lua_State* L, const VarRef& ref);   // 成功なら値 1 つを L の天辺に積む

    enum class Pending { None, Continue, Over, In, Out };
    enum class StepMode { None, Over, In, Out };

    IHost* m_host = nullptr;
    std::vector<Breakpoint> m_bps;
    int  m_bpVersion = 0;
    bool m_breakOnError = true;
    bool m_errorOnce    = true;
    std::vector<std::string> m_watches;
    std::vector<std::string> m_seenErrors;

    // 行の早見表（フックの行が候補かを数 ns で捨てるため）。有効なブレークポイントの行だけ 1
    std::vector<unsigned char> m_lineHas;

    // 直前に照合したチャンクの結果（CheckBreakpoint の使い回し）
    std::string   m_cacheSrc;
    std::vector<char> m_cacheMatch;
    int           m_cacheVersion = -1;

    // 実行状態
    bool          m_stopped = false;
    bool          m_inStop  = false;       // EnterStop の中（再入禁止）
    bool          m_evalActive = false;    // 評価中（フック・エラーハンドラでは止まらない）
    bool          m_pauseRequested = false;
    lua_State*    m_stopL = nullptr;
    int           m_levelBase = 0;         // Stack() の 0 番目に当たる lua_getstack のレベル
    StopInfo      m_stop;
    std::uint64_t m_stopCounter = 0;
    Pending       m_pending = Pending::None;

    StepMode      m_step = StepMode::None;
    lua_State*    m_stepL = nullptr;
    int           m_stepThreadRef = -1;    // m_stepL を GC させないための registry 参照（-2 = main）
    lua_State*    m_stepMain = nullptr;    // registry の持ち主
    int           m_stepDepth = 0;
    std::uint64_t m_stepSerial = 0;

    lua_State*    m_mainL = nullptr;
    std::uint64_t m_hookEvents = 0;
};

// 「ファイル:行」の照合（正規化 + 末尾一致）。テスト・UI からも使う。
std::string NormalizeChunkPath(const std::string& p);
bool        FileMatches(const std::string& bpFile, const std::string& srcFile);

} // namespace dx12e::luadbg
