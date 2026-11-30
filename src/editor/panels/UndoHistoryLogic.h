#pragma once

// ===== Undo 履歴の窓の純ロジック（W2-A4 / EC-05）=====
// 窓（UndoHistoryPanel.cpp）が描く行の組み立て・時刻の表記・検索の一致・ジャンプの要求の受け渡し。
// 依存は UndoCore.h（UndoEntryInfo）と標準ライブラリだけ（ImGui にも EditorContext にも依存しない。tests/editor_ux_test.cpp が検証する）。
//
// ★窓は Undo のスタックを直接触らない。読むのは UndoSystem::Entries（と ChildCount）だけ。動かすのは「移動の要求」だけ。
//   削除の取り消しはモデルの再読み込みを伴い、フレーム境界（Application が cmdList を結び直した後）で動かす必要がある。
//   そこで窓・MCP の edit.undoTo は RequestJump で行き先を置き、窓の Pump（UndoHistoryPanel.cpp）が毎フレーム 1 歩ずつ
//   既存の pendingUndo / pendingRedo を立てて進める（Application 側の新しい呼び出しは要らない）。

#include "editor/UndoCore.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace dx12e::undohist
{

enum class Side : u8 { Undo, Redo };

// 連続する同名の項目を 1 行にまとめたもの。first / last は UndoSystem::Entries の通し番号（0..U-1 が undo 側、U.. が redo 側）。
struct Group
{
    Side        side  = Side::Undo;
    i32         first = 0;
    i32         last  = 0;
    std::string name;
    bool        isAi     = false;
    u32         children = 0;   // 束ねた中身の数（last の項目。まとめた行でも最後の 1 件の値）
    u64         tsMs     = 0;   // last の積んだ時刻
    u64         seq      = 0;   // first の PushSeq（窓の「開いている行」の印。スタックの先頭が捨てられても変わらない）
    u32 Count() const { return static_cast<u32>(last - first + 1); }
};

// 名前が同じで AI かどうかも同じ連続を 1 つにまとめる。undo 側と redo 側は別の行（現在位置はその境目）。
inline std::vector<Group> BuildGroups(const std::vector<UndoEntryInfo>& undo, const std::vector<UndoEntryInfo>& redo)
{
    std::vector<Group> out;
    auto run = [&](const std::vector<UndoEntryInfo>& v, Side side, i32 base)
    {
        for (size_t i = 0; i < v.size(); ++i)
        {
            const UndoEntryInfo& e = v[i];
            const i32 idx = base + static_cast<i32>(i);
            if (!out.empty() && out.back().side == side && out.back().name == e.name && out.back().isAi == e.isAi)
            {
                Group& g = out.back();
                g.last = idx; g.children = e.children; g.tsMs = e.tsMs;
                continue;
            }
            Group g;
            g.side = side; g.first = idx; g.last = idx; g.name = e.name; g.isAi = e.isAi; g.children = e.children; g.tsMs = e.tsMs; g.seq = e.seq;
            out.push_back(std::move(g));
        }
    };
    run(undo, Side::Undo, 0);
    run(redo, Side::Redo, static_cast<i32>(undo.size()));
    return out;
}

// 行の見出し。まとめた行は「Transform ×12」。
inline std::string GroupLabel(const Group& g)
{
    if (g.Count() <= 1) return g.name;
    return g.name + " ×" + std::to_string(g.Count());
}

// 現在位置の通し番号（undo 側の末尾。何も積まれていなければ -1 = 初期状態）。
inline i32 CurrentIndex(size_t undoCount) { return static_cast<i32>(undoCount) - 1; }

// その行（まとめた行を含む）が現在位置か。まとめた行は undo 側の末尾を含むときだけ。
inline bool IsCurrent(const Group& g, size_t undoCount) { return g.side == Side::Undo && g.last == CurrentIndex(undoCount); }

// 行をダブルクリックしたときの行き先（JumpTo の引数）。まとめた行は最後の 1 件の状態へ行く。
inline i32 JumpTarget(const Group& g) { return g.last; }

// 検索の一致（ASCII は大小を無視、それ以外のバイトはそのまま比べる。空の検索語は全部一致）。
inline bool MatchesQuery(std::string_view name, std::string_view query)
{
    if (query.empty()) return true;
    auto lower = [](char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; };
    if (query.size() > name.size()) return false;
    for (size_t i = 0; i + query.size() <= name.size(); ++i)
    {
        size_t k = 0;
        while (k < query.size() && lower(name[i + k]) == lower(query[k])) ++k;
        if (k == query.size()) return true;
    }
    return false;
}

// 積んだ時刻の表記。--ui-deterministic（時刻が「積んだ順の番号」になる）では実時間に依らない「#番号」、通常は「N 秒前」。
// tsMs: UndoEntryInfo::tsMs / nowSec: ui::clock::Now()。
inline std::string FormatTime(u64 tsMs, double nowSec, bool deterministic)
{
    if (deterministic) return "#" + std::to_string(tsMs);
    const double ageSec = nowSec - static_cast<double>(tsMs) / 1000.0;
    if (ageSec < 1.5)    return "今";
    if (ageSec < 60.0)   return std::to_string(static_cast<long long>(ageSec)) + " 秒前";
    if (ageSec < 3600.0) return std::to_string(static_cast<long long>(ageSec / 60.0)) + " 分前";
    return std::to_string(static_cast<long long>(ageSec / 3600.0)) + " 時間前";
}

// 束ねた中身の名前の並びを、連続する同名をまとめた行の並びにする（「Transform ×3」「Material」）。
inline std::vector<std::string> NameRuns(const std::vector<std::string>& names)
{
    std::vector<std::string> out;
    size_t i = 0;
    while (i < names.size())
    {
        size_t j = i;
        while (j < names.size() && names[j] == names[i]) ++j;
        std::string s = names[i].empty() ? std::string("?") : names[i];
        if (j - i > 1) s += " ×" + std::to_string(j - i);
        out.push_back(std::move(s));
        i = j;
    }
    return out;
}

// NameRuns を「, 」でつないだ 1 行（「Transform ×3, Material」）。
inline std::string SummarizeNames(const std::vector<std::string>& names)
{
    std::string out;
    for (const std::string& s : NameRuns(names))
    {
        if (!out.empty()) out += ", ";
        out += s;
    }
    return out;
}

// ---- ジャンプの要求（窓と MCP の edit.undoTo → 窓の Pump が 1 歩ずつ実行）----
// 同じフレームに複数来たら最後のものが勝つ（途中の行き先は意味が無い）。メインスレッドだけで使う。
struct JumpRequest
{
    bool pending = false;
    i32  index   = -1;
};
inline JumpRequest& PendingJump() { static JumpRequest r; return r; }
inline void RequestJump(i32 undoIndex) { PendingJump() = {true, undoIndex}; }
inline bool HasPendingJump() { return PendingJump().pending; }
// 要求を 1 件取り出す（無ければ false）。
inline bool TakeJump(i32& undoIndex)
{
    JumpRequest& r = PendingJump();
    if (!r.pending) return false;
    undoIndex = r.index;
    r = {};
    return true;
}

// 現在位置 cur から行き先 target へ 1 歩進める向き（-1 = Undo / +1 = Redo / 0 = 着いた）。
// 窓の Pump は 1 フレームに 1 歩ずつ、既存の pendingUndo / pendingRedo（フレーム境界で cmdList を結んで実行される経路）で動かす。
inline int JumpStepDir(i64 cur, i64 target) { return cur > target ? -1 : cur < target ? 1 : 0; }

// JumpTo が返す理由の識別子 → 人に見せる文面（トースト用）。
inline std::string JumpFailMessage(const std::string& why)
{
    if (why == "transaction_open") return "AI のトランザクションが開いているので、履歴を移動できません";
    if (why == "capturing")        return "AI の操作を処理している最中なので、履歴を移動できません";
    if (why == "index_out_of_range") return "履歴が変わったため、その位置へ移動できません";
    return "履歴の移動を途中で止めました: " + why;
}

} // namespace dx12e::undohist
