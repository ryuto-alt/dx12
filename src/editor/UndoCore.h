#pragma once

// Undo/Redo の土台（コマンド基底・複合コマンド・スタック）。
//
// ★このヘッダは entt も DirectXMath もコンポーネントも include しない。
//   具体的なコマンド（Transform / 削除 / 生成 …）は UndoSystem.h 側にあり、ここを include する。
//   分けてあるのは、スタックの規則（AI の印・横取り・トランザクション）を
//   tests/mcp_undo_test.cpp がエンジン抜きで検証できるようにするため。

#include <cassert>
#include <cstdio>
#include <initializer_list>
#include <memory>
#include <string>
#include <thread>
#include <vector>
#include "core/Types.h"

namespace dx12e
{

// ── Undo/Redo コマンド基底 ──
class IUndoCommand
{
public:
    virtual ~IUndoCommand() = default;
    virtual void Undo() = 0;
    virtual void Redo() = 0;
    virtual const char* GetName() const = 0;
    // AI（MCP）が積んだエントリか。既定は人の操作。
    // ★MCP の undo は既定でこれが true のエントリしか戻さない（McpUndoRouter）。
    //   人の編集を AI が黙って巻き戻す事故を止めるための印。
    virtual bool IsAi() const { return false; }
    // 束ねている中身の数（履歴の窓が「×N」を出すため。単独のコマンドは 0。W2-A1）
    virtual u32 ChildCount() const { return 0; }
    // エンティティを guid（EntityRef）で引くか。false は生の entt::entity を持つ（Stop で id がずれると別の物を指しうる）。
    // Stop で id を保てなかったとき、false のものがあれば履歴を捨てる（W2-A3。UndoSystem::ClearIfIdBound）。
    virtual bool ResolvesByGuid() const { return true; }
};

// ── 複合コマンド（複数コマンドを 1 回の Undo/Redo で実行） ──
class CompositeCommand : public IUndoCommand
{
public:
    explicit CompositeCommand(const char* name) : m_name(name) {}

    void Add(std::unique_ptr<IUndoCommand> cmd) { m_commands.push_back(std::move(cmd)); }
    bool Empty() const { return m_commands.empty(); }
    size_t Size() const { return m_commands.size(); }

    void Undo() override
    {
        for (auto it = m_commands.rbegin(); it != m_commands.rend(); ++it)
            (*it)->Undo();
    }

    void Redo() override
    {
        for (auto& cmd : m_commands)
            cmd->Redo();
    }

    const char* GetName() const override { return m_name; }
    u32 ChildCount() const override { return static_cast<u32>(m_commands.size()); }
    bool ResolvesByGuid() const override
    {
        for (const auto& c : m_commands) if (!c->ResolvesByGuid()) return false;
        return true;
    }

private:
    std::vector<std::unique_ptr<IUndoCommand>> m_commands;
    const char* m_name;
};

// ── AI（MCP）由来のエントリ ──
// 「AI: <メソッド名>」または「AI: <トランザクションのラベル>」の名前で 1 エントリになる。
// 中身は積まれた順に持ち、Undo は逆順・Redo は順に流す（CompositeCommand と同じ規則）。
// ★名前は std::string で持つ（CompositeCommand の const char* は文字列リテラル前提なので使えない）。
class AiUndoEntry : public IUndoCommand
{
public:
    explicit AiUndoEntry(std::string label) : m_label(std::move(label)) {}

    void Add(std::unique_ptr<IUndoCommand> cmd) { if (cmd) m_commands.push_back(std::move(cmd)); }
    bool   Empty() const { return m_commands.empty(); }
    size_t Size()  const { return m_commands.size(); }
    // 中身の名前（transaction_status が「何を積んだか」を返すため）
    const IUndoCommand* At(size_t i) const { return m_commands[i].get(); }

    void Undo() override
    {
        for (auto it = m_commands.rbegin(); it != m_commands.rend(); ++it)
            (*it)->Undo();
    }
    void Redo() override
    {
        for (auto& cmd : m_commands) cmd->Redo();
    }
    const char* GetName() const override { return m_label.c_str(); }
    bool IsAi() const override { return true; }
    u32 ChildCount() const override { return static_cast<u32>(m_commands.size()); }
    void SetLabel(std::string label) { m_label = std::move(label); }
    bool ResolvesByGuid() const override
    {
        for (const auto& c : m_commands) if (!c->ResolvesByGuid()) return false;
        return true;
    }

private:
    std::string m_label;
    std::vector<std::unique_ptr<IUndoCommand>> m_commands;
};

// ── 1 回の Undo として束ねた区間（UndoSystem::BeginTransaction / EndTransaction が作る。W2-A1）──
// UI の 1 操作（ドラッグ 1 回・メニュー 1 回）が複数のコマンドを積むとき、履歴を 1 行にする。
// 名前は std::string で持つ（呼び出し側の文字列の寿命に依存しない）。
class TransactionEntry : public IUndoCommand
{
public:
    explicit TransactionEntry(std::string name) : m_name(std::move(name)) {}
    void Add(std::unique_ptr<IUndoCommand> cmd) { if (cmd) m_commands.push_back(std::move(cmd)); }
    bool   Empty() const { return m_commands.empty(); }
    size_t Size()  const { return m_commands.size(); }
    void Undo() override { for (auto it = m_commands.rbegin(); it != m_commands.rend(); ++it) (*it)->Undo(); }
    void Redo() override { for (auto& cmd : m_commands) cmd->Redo(); }
    const char* GetName() const override { return m_name.c_str(); }
    u32  ChildCount() const override { return static_cast<u32>(m_commands.size()); }
    bool ResolvesByGuid() const override
    {
        for (const auto& c : m_commands) if (!c->ResolvesByGuid()) return false;
        return true;
    }
private:
    std::string m_name;
    std::vector<std::unique_ptr<IUndoCommand>> m_commands;
};

// 履歴の 1 行（UndoSystem::Entries が返す。履歴の窓 A4 が読む）。
struct UndoEntryInfo
{
    std::string name;
    bool        isAi     = false;
    u64         tsMs     = 0;   // 積んだ時刻（UndoClockFn が返した値。--ui-deterministic では 0 から 1 ずつ増える番号）
    u32         children = 0;   // 束ねた中身の数（単独のコマンドは 0）
    u64         seq      = 0;   // 積んだときの PushSeq（スタックの中で単調増加）
};

// 積んだ時刻を返す関数（ミリ秒。--ui-deterministic では呼ぶたびに 0 から 1 ずつ増える番号）。
// UndoCore.h は UI の時計を include しない（依存ゼロの規則）。アプリが起動時に 1 度だけ SetUndoClock で差す
// （editor/UndoSystem.h の InstallUiUndoClock）。差さなければ 0。
using UndoClockFn = u64(*)();
inline UndoClockFn& UndoClockHook() { static UndoClockFn f = nullptr; return f; }
inline void SetUndoClock(UndoClockFn f) { UndoClockHook() = f; }

// ── 編集の起点（W05-02a）──
// 自動保存が「人の未保存の変更」を上書きしないために、変更が人由来か MCP 由来かを区別する。
// 仮想入力（imgui_* / input_*）は人の操作として Human に数える。
enum class EditOrigin : u8 { Human, Mcp };

namespace detail
{
    struct EditOriginTls
    {
        int        depth    = 0;                 // EditOriginScope の入れ子の深さ
        EditOrigin value    = EditOrigin::Human; // depth > 0 のときの値（一番内側）
        int        captures = 0;                 // UndoSystem の横取り（McpUndoRouter の呼び出し中）の数
    };
    inline EditOriginTls& EditOriginState()
    {
        static thread_local EditOriginTls s;
        return s;
    }
} // namespace detail

// この寿命の間、このスレッドの編集の起点を固定する（入れ子可。例外安全）。
struct EditOriginScope
{
    explicit EditOriginScope(EditOrigin o)
    {
        auto& s = detail::EditOriginState();
        m_prev = s.value;
        ++s.depth;
        s.value = o;
    }
    ~EditOriginScope()
    {
        auto& s = detail::EditOriginState();
        s.value = m_prev;
        --s.depth;
    }
    EditOriginScope(const EditOriginScope&) = delete;
    EditOriginScope& operator=(const EditOriginScope&) = delete;
private:
    EditOrigin m_prev = EditOrigin::Human;
};

// スコープがあればその値。無ければ横取り中（McpUndoRouter の呼び出しの間）は Mcp、それ以外は Human。
inline EditOrigin CurrentEditOrigin()
{
    const auto& s = detail::EditOriginState();
    if (s.depth > 0) return s.value;
    return s.captures > 0 ? EditOrigin::Mcp : EditOrigin::Human;
}

// ── Undo/Redo スタック ──
class UndoSystem
{
public:
    // 積む。横取り中（MCP の呼び出しを処理している間）は横取り先へ回す。
    // ★横取りは McpUndoRouter が張る。既存の積み口（グループ化 / 地形ストローク / 生成・削除の
    //   遅延処理 …）を 1 行も書き換えずに「AI の操作」として束ねるための仕組み。
    void PushCommand(std::unique_ptr<IUndoCommand> cmd)
    {
        if (!cmd) return;
        if (m_capture)
        {
            ++m_editSeq;      // 未保存判定は横取りでも進める（変更自体は起きている）
            NoteEditOrigin(false);   // 横取り中は Mcp（EditOriginScope が Human ならその値）
            m_capture->push_back(std::move(cmd));
            return;
        }
        if (m_txDepth > 0)
        {
            // BeginTransaction の区間: EndTransaction まで預かり、1 エントリとして積む。
            ++m_editSeq;
            NoteEditOrigin(false);
            m_txCmds.push_back(std::move(cmd));
            return;
        }
        PushUncaptured(std::move(cmd));
    }

    // 横取りを無視してスタックへ直接積む（McpUndoRouter が AI エントリを積むときの口）。
    void PushUncaptured(std::unique_ptr<IUndoCommand> cmd)
    {
        if (!cmd) return;
        ++m_editSeq;          // 未保存判定用（下記 EditSeq のコメント参照）
        ++m_pushSeq;
        NoteEditOrigin(cmd->IsAi());   // AI エントリ（McpUndoRouter が束ねたもの）は Mcp
        StackPush(std::move(cmd));
    }

    // 横取り先を張る / 外す（nullptr で解除）。入れ子にはしない（呼び出し側が 1 段で使う）。
    // 張ったスレッドと外すスレッドは同じでなければならない（thread_local の数を対にするため）。
    void SetCaptureSink(std::vector<std::unique_ptr<IUndoCommand>>* sink)
    {
        auto& tls = detail::EditOriginState();
        if (m_capture)
        {
            assert(m_captureThread == std::this_thread::get_id() && "SetCaptureSink: 張ったスレッドで外すこと");
            if (m_captureThread != std::this_thread::get_id())   // NDEBUG でも気付けるように（カウンタが漏れる）
                std::fprintf(stderr, "[UndoSystem] SetCaptureSink: 張ったスレッドと別のスレッドで外した（thread_local の数が漏れる）\n");
            if (tls.captures > 0) --tls.captures;
        }
        m_capture = sink;
        if (m_capture) { ++tls.captures; m_captureThread = std::this_thread::get_id(); }
    }
    // 横取り中のまま破棄されても thread_local の数が漏れないようにする。
    ~UndoSystem() { if (m_capture) SetCaptureSink(nullptr); }
    UndoSystem() = default;
    UndoSystem(const UndoSystem&) = delete;
    UndoSystem& operator=(const UndoSystem&) = delete;
    bool Capturing() const { return m_capture != nullptr; }

    // ── 「シーンが変更されたか」の指標 ──
    // スタックの深さは指標に使えない: kMaxHistory を超えると先頭から捨てるし、
    // Clear() は Play/Stop とシーンロードで呼ばれる。なので単調増加カウンタを別に持つ。
    // ★Clear() ではリセットしない。Undo スタックが消えることと、
    //   「保存していない変更があること」は別の話なので。
    u64  EditSeq() const { return m_editSeq; }
    // Undo を積まない変更経路（レンダ設定の窓・Lua プロパティ・MCP など）から呼ぶ。
    // Undo できないこと自体は別問題だが、少なくとも「保存し忘れ」からは守る。
    // 起点（人 / MCP）も記録する: Undo を積まない人の編集（Lua プロパティなど）も LastHumanEditSeq に入る。
    void MarkEdited() { ++m_editSeq; NoteEditOrigin(false); }
    // スタックへ実際に積まれた回数（横取り分は数えない）。トランザクション中に
    // 人の編集が何件挟まったかを数えるのに使う（MarkEdited では増えない）。
    u64  PushSeq() const { return m_pushSeq; }

    // 人（Human）が最後に積んだ変更の EditSeq。EditSeq() がこれより大きい分は MCP 由来だけ。
    // ★IsSceneHumanDirty() = LastHumanEditSeq() > sceneSavedSeq || humanSettingsDirty（EditorContext）。
    u64  LastHumanEditSeq() const { return m_lastHumanSeq; }

    // Play 中に積まれた分を捨てる（W05-11）。seq は Play 開始時に控えた PushSeq()。
    // それより後に積まれた Undo エントリ、および Redo 側にある seq より後のタグのエントリを Undo せずに捨てる
    // （Play のエンティティは Stop で消えるため）。Redo 側に seq より後のものがあれば Redo 全体を空にする。
    // EditSeq は変えない。
    // humanSeqBefore: Play 開始時の LastHumanEditSeq()。何か捨てたときだけ m_lastHumanSeq をそこまで戻す
    // （Play 中の人の Push が Stop の後も「人の未保存」として残るのを防ぐ）。省略時は戻さない。
    void TruncateTo(u64 seq, u64 humanSeqBefore = ~u64(0))
    {
        bool dropped = false;
        while (!m_undoStack.empty() && m_undoTags.back() > seq)
        {
            m_undoStack.pop_back();
            m_undoTags.pop_back();
            m_undoTs.pop_back();
            dropped = true;
        }
        for (u64 t : m_redoTags)
            if (t > seq) { dropped = true; m_redoStack.clear(); m_redoTags.clear(); m_redoTs.clear(); break; }
        if (dropped)
        {
            // Undo 側を捨てた場合も Redo は無効（積んだ直後の状態でしか Redo できない）
            m_redoStack.clear(); m_redoTags.clear(); m_redoTs.clear();
            if (humanSeqBefore != ~u64(0) && m_lastHumanSeq > humanSeqBefore) m_lastHumanSeq = humanSeqBefore;
        }
    }

    // 次の Undo / Redo が何に当たるか。押す前に呼び出し側へ見せるため。
    // AI のエントリは「AI: <メソッド名>」の名前で返る（人の操作と区別できる）。
    const char* PeekUndoName() const
    {
        return m_undoStack.empty() ? nullptr : m_undoStack.back()->GetName();
    }
    const char* PeekRedoName() const
    {
        return m_redoStack.empty() ? nullptr : m_redoStack.back()->GetName();
    }
    bool PeekUndoIsAi() const { return !m_undoStack.empty() && m_undoStack.back()->IsAi(); }
    bool PeekRedoIsAi() const { return !m_redoStack.empty() && m_redoStack.back()->IsAi(); }
    size_t UndoDepth() const { return m_undoStack.size(); }
    size_t RedoDepth() const { return m_redoStack.size(); }
    // 履歴の名前（新しい順・最大 maxN 件。dx12_editor_state の undo セクション用。読むだけ）。
    std::vector<std::string> RecentUndoNames(size_t maxN) const { return NamesNewestFirst(m_undoStack, maxN); }
    std::vector<std::string> RecentRedoNames(size_t maxN) const { return NamesNewestFirst(m_redoStack, maxN); }

    void Undo()
    {
        if (m_undoStack.empty()) return;
        UndoOne();
        FirePostApply();
    }

    void Redo()
    {
        if (m_redoStack.empty()) return;
        RedoOne();
        FirePostApply();
    }

    // Stop で entt の id を保てなかったとき（W2-A3）: 生の entt::entity を持つコマンドが履歴（Undo / Redo）にあれば履歴ごと捨てる。
    // 全部 guid で引くなら残す。捨てたら true。
    // extraNames: ResolvesByGuid を持てない（凍結のファイルにある）生 id のコマンドの GetName。
    bool ClearIfIdBound(std::initializer_list<const char*> extraNames = {})
    {
        auto bound = [&](const std::unique_ptr<IUndoCommand>& c)
        {
            if (!c->ResolvesByGuid()) return true;
            const char* n = c->GetName();
            for (const char* x : extraNames) if (n && x && std::string(n) == x) return true;
            return false;
        };
        for (const auto& c : m_undoStack) if (bound(c)) { Clear(); return true; }
        for (const auto& c : m_redoStack) if (bound(c)) { Clear(); return true; }
        return false;
    }

    bool CanUndo() const { return !m_undoStack.empty(); }
    bool CanRedo() const { return !m_redoStack.empty(); }
    void Clear()
    {
        m_undoStack.clear(); m_redoStack.clear(); m_undoTags.clear(); m_redoTags.clear();
        m_undoTs.clear(); m_redoTs.clear();
        m_txCmds.clear();   // 区間の途中で履歴ごと消す（シーンの入れ替え）と、預かった中身は宙に浮く。捨てる
    }

    // ── 履歴の窓の口（W2-A1。EC-05 / MOD-ED-04）──
    // 古い順。undo 側の末尾が「今」。redo 側は次に Redo されるものが先頭。
    void Entries(std::vector<UndoEntryInfo>& undo, std::vector<UndoEntryInfo>& redo) const
    {
        undo.clear(); redo.clear();
        undo.reserve(m_undoStack.size()); redo.reserve(m_redoStack.size());
        for (size_t i = 0; i < m_undoStack.size(); ++i) undo.push_back(InfoOf(*m_undoStack[i], m_undoTs[i], m_undoTags[i]));
        for (size_t i = m_redoStack.size(); i > 0; --i) redo.push_back(InfoOf(*m_redoStack[i - 1], m_redoTs[i - 1], m_redoTags[i - 1]));
    }

    // undo 側の index（0 = 最古）が「今」（undo 側の末尾）になるまでまとめて戻す / 進める。
    // index は Entries の undo, redo をつないだ通し番号: 0..U-1 が undo 側、U.. が redo 側（redo の先頭が U）。
    // -1 は「最初まで全部戻す」。途中で失敗したらそこで止め、false と理由を返す（それまでの分は適用済みのまま）。
    // ★DeleteEntity などモデルの再読み込みを伴うコマンドがあるので、呼び出し側はフレーム境界で呼ぶこと（pendingUndo と同じ）。
    bool JumpTo(i32 undoIndex, std::string* why = nullptr)
    {
        auto fail = [&](const char* msg) { if (why) *why = msg; return false; };
        if (m_txDepth > 0) return fail("transaction_open");
        if (m_capture)     return fail("capturing");
        const i64 u = static_cast<i64>(m_undoStack.size());
        const i64 r = static_cast<i64>(m_redoStack.size());
        const i64 target = undoIndex;
        if (target < -1 || target >= u + r) return fail("index_out_of_range");
        const i64 cur = u - 1;
        bool applied = false;
        bool ok = true;
        std::string err;
        try
        {
            for (i64 i = cur; i > target; --i) { UndoOne(); applied = true; }
            for (i64 i = cur; i < target; ++i) { RedoOne(); applied = true; }
        }
        catch (const std::exception& e) { ok = false; err = std::string("exception: ") + e.what(); }
        catch (...)                     { ok = false; err = "exception"; }
        if (applied) FirePostApply();
        if (!ok) return fail(err.c_str());
        return true;
    }

    // 1 回の Undo として束ねる区間（UI の 1 操作、MCP の 1 要求）。入れ子は外側だけが有効（内側は数えるだけ）。
    // 区間の間に PushCommand された物は EndTransaction まで預かり、閉じたとき 1 エントリ（TransactionEntry）で積む。
    // 空なら何も積まない。横取り（SetCaptureSink）中のものは横取りが先（区間には入らない）。
    // ★区間の中で Undo / Redo / JumpTo をしないこと（預かった分はまだスタックに無い）。
    void BeginTransaction(const char* name) { BeginTransaction(name, false); }
    // ai=true なら「AI: <name>」の AI のエントリ（AiUndoEntry）で積む（McpUndoRouter.h の AiTransactionScope の下地）。
    void BeginTransaction(const char* name, bool ai)
    {
        if (m_txDepth++ > 0) return;
        m_txName = name ? name : "";
        m_txAi   = ai;
        m_txCmds.clear();
    }
    void EndTransaction()
    {
        if (m_txDepth == 0) return;
        if (--m_txDepth > 0) return;
        std::vector<std::unique_ptr<IUndoCommand>> cmds;
        cmds.swap(m_txCmds);
        if (cmds.empty()) return;
        std::unique_ptr<IUndoCommand> entry;
        if (m_txAi)
        {
            auto e = std::make_unique<AiUndoEntry>("AI: " + m_txName);
            for (auto& c : cmds) e->Add(std::move(c));
            entry = std::move(e);
        }
        else
        {
            auto e = std::make_unique<TransactionEntry>(m_txName);
            for (auto& c : cmds) e->Add(std::move(c));
            entry = std::move(e);
        }
        ++m_pushSeq;   // EditSeq は中身を預かったときに進めてある
        StackPush(std::move(entry));
    }
    bool InTransaction() const { return m_txDepth > 0; }

    // 適用（Undo / Redo / JumpTo）の後に 1 回だけ呼ぶ結び直しのフック（A3。メッシュやボディなど実行時のリソースを解決し直す）。
    // JumpTo は何段進めても 1 回。nullptr で外す。
    using RebindFn = void(*)(void* user);
    void SetPostApplyHook(RebindFn fn, void* user) { m_postApply = fn; m_postApplyUser = user; }

private:
    static UndoEntryInfo InfoOf(const IUndoCommand& c, u64 ts, u64 seq)
    {
        UndoEntryInfo i;
        const char* n = c.GetName();
        i.name = n ? n : "";
        i.isAi = c.IsAi();
        i.tsMs = ts;
        i.children = c.ChildCount();
        i.seq = seq;
        return i;
    }
    static u64 Stamp() { const UndoClockFn f = UndoClockHook(); return f ? f() : 0; }
    void FirePostApply() { if (m_postApply) m_postApply(m_postApplyUser); }
    // 積む（m_pushSeq / m_editSeq / 起点は呼び出し側が進めた後）。redo は破棄し、上限を超えたら古い物から捨てる。
    void StackPush(std::unique_ptr<IUndoCommand> cmd)
    {
        m_undoStack.push_back(std::move(cmd));
        m_undoTags.push_back(m_pushSeq);
        m_undoTs.push_back(Stamp());
        m_redoStack.clear();  // 新しい操作が入ったら redo は破棄
        m_redoTags.clear();
        m_redoTs.clear();
        // スタック上限
        if (m_undoStack.size() > kMaxHistory)
        {
            m_undoStack.erase(m_undoStack.begin());
            m_undoTags.erase(m_undoTags.begin());
            m_undoTs.erase(m_undoTs.begin());
        }
    }
    // 1 段だけ戻す / 進める（フックは呼ばない。空なら呼ばないこと）。
    void UndoOne()
    {
        auto cmd = std::move(m_undoStack.back());
        m_undoStack.pop_back();
        const u64 tag = m_undoTags.back();
        m_undoTags.pop_back();
        const u64 ts = m_undoTs.back();
        m_undoTs.pop_back();
        cmd->Undo();
        m_redoStack.push_back(std::move(cmd));
        m_redoTags.push_back(tag);
        m_redoTs.push_back(ts);
        ++m_editSeq;               // 状態が変わった。保存済みの状態から外れる
        NoteEditOrigin(false);     // 人の Ctrl+Z は人の編集（MCP の undo は Mcp のスコープで Mcp になる）
    }
    void RedoOne()
    {
        auto cmd = std::move(m_redoStack.back());
        m_redoStack.pop_back();
        const u64 tag = m_redoTags.back();
        m_redoTags.pop_back();
        const u64 ts = m_redoTs.back();
        m_redoTs.pop_back();
        cmd->Redo();
        m_undoStack.push_back(std::move(cmd));
        m_undoTags.push_back(tag);
        m_undoTs.push_back(ts);
        ++m_editSeq;
        NoteEditOrigin(false);
    }
    // 積んだ直後（m_editSeq は進めた後）に呼ぶ。Human なら m_lastHumanSeq を追従させる。
    void NoteEditOrigin(bool isAi)
    {
        if (!isAi && CurrentEditOrigin() == EditOrigin::Human) m_lastHumanSeq = m_editSeq;
    }
    static std::vector<std::string> NamesNewestFirst(const std::vector<std::unique_ptr<IUndoCommand>>& stack, size_t maxN)
    {
        std::vector<std::string> out;
        for (size_t i = stack.size(); i > 0 && out.size() < maxN; --i)
        {
            const char* n = stack[i - 1]->GetName();
            out.emplace_back(n ? n : "");
        }
        return out;
    }
    static constexpr size_t kMaxHistory = 100;
    u64 m_editSeq = 0;
    u64 m_pushSeq = 0;
    u64 m_lastHumanSeq = 0;
    std::vector<std::unique_ptr<IUndoCommand>> m_undoStack;
    std::vector<std::unique_ptr<IUndoCommand>> m_redoStack;
    std::vector<u64> m_undoTags;   // m_undoStack と同じ並び: 積んだときの PushSeq（TruncateTo 用）
    std::vector<u64> m_redoTags;
    std::vector<u64> m_undoTs;     // 同じ並び: 積んだ時刻（UndoClockFn。Entries 用）
    std::vector<u64> m_redoTs;
    // BeginTransaction の区間
    int         m_txDepth = 0;
    bool        m_txAi    = false;
    std::string m_txName;
    std::vector<std::unique_ptr<IUndoCommand>> m_txCmds;
    RebindFn    m_postApply     = nullptr;
    void*       m_postApplyUser = nullptr;
    std::vector<std::unique_ptr<IUndoCommand>>* m_capture = nullptr;
    std::thread::id m_captureThread;
};

} // namespace dx12e
