#pragma once

// ===== Play 中の変更を残す（E1）の純ロジック =====
//
// Play 中に「人が」変えた値だけを (エンティティ GUID × 部品 × 項目) の単位で覚え、Stop の後で編集シーンへ戻す。
// Lua や物理が動かした値は対象にしない（人の編集コマンド = Undo を積む編集 UI の出口でだけ拾う）。
// 「Stop 後も残す」と明示された項目 / 部品だけは、Lua が動かした値でも残す（pinned）。
//
// ■ 流れ
//   Play 中   Recorder に NoteEdit（人の編集）/ Pin（明示指定）を足す。
//   Stop 直前 Collect(recorder, 生きているシーン)  → 候補（Stop 直前の値 = after。消えたものは skip に理由）
//   Stop 直後 FillBefore(候補, 復元後のシーン)       → 編集前の値 = before。変わっていないものは落とす
//   確定      Apply(候補, 編集シーン)                → 書いた分だけ返す（呼び出し側が 1 回の Undo にまとめる）
//
// ■ このヘッダはエンジンを知らない。シーンへの出入りは IWorld（実体は editor/PlayKeepWorld.h）。
//   tests/play_keep_test.cpp が偽の IWorld で全部を検証する。値は nlohmann::json（数値 / 真偽 / 文字列 / 配列）。

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace dx12e::playkeep
{

using json = nlohmann::json;

// 「Play 中の変更」エンジン設定（毎回聞く / 常に残す / 常に捨てる）。保存は prefs の整数 0 / 1 / 2。
enum class Policy : int { Ask = 0, Keep = 1, Discard = 2 };

inline Policy PolicyFromInt(int v) { return v == 1 ? Policy::Keep : v == 2 ? Policy::Discard : Policy::Ask; }
inline int    PolicyToInt(Policy p) { return static_cast<int>(p); }
inline const char* PolicyKey(Policy p) { return p == Policy::Keep ? "keep" : p == Policy::Discard ? "discard" : "ask"; }
inline const char* PolicyLabel(Policy p)
{
    return p == Policy::Keep ? "常に残す" : p == Policy::Discard ? "常に捨てる" : "毎回聞く";
}
inline bool ParsePolicy(const std::string& s, Policy& out)
{
    if (s == "ask")     { out = Policy::Ask;     return true; }
    if (s == "keep")    { out = Policy::Keep;    return true; }
    if (s == "discard") { out = Policy::Discard; return true; }
    return false;
}

// シーンへの出入り口。部品は meta の型名（"PointLight"）か、疑似部品（"MeshRenderer" / "LuaScript"）。
struct IWorld
{
    virtual ~IWorld() = default;
    virtual bool        EntityExists(uint64_t guid) = 0;
    virtual std::string EntityName(uint64_t guid) = 0;
    virtual bool        HasComp(uint64_t guid, const std::string& comp) = 0;
    // 部品の全項目（値を表せるものだけ。LuaScript はそのエンティティの公開プロパティ名）。
    virtual std::vector<std::string> Fields(uint64_t guid, const std::string& comp) = 0;
    virtual bool Read(uint64_t guid, const std::string& comp, const std::string& field, json& out) = 0;
    virtual bool Write(uint64_t guid, const std::string& comp, const std::string& field, const json& v) = 0;
};

// 値の表示（モーダル / MCP のメッセージ用）。数値は 6 桁、配列は (a, b, c)。
inline std::string Format(const json& v)
{
    if (v.is_null()) return "-";
    if (v.is_boolean()) return v.get<bool>() ? "ON" : "OFF";
    if (v.is_number_integer()) return std::to_string(v.get<long long>());
    if (v.is_number())
    {
        char buf[48];
        std::snprintf(buf, sizeof(buf), "%.6g", v.get<double>());
        return buf;
    }
    if (v.is_string()) return "\"" + v.get<std::string>() + "\"";
    if (v.is_array())
    {
        std::string s = "(";
        for (size_t i = 0; i < v.size(); ++i) { if (i) s += ", "; s += Format(v[i]); }
        return s + ")";
    }
    return v.dump();
}

struct Key
{
    uint64_t    guid = 0;
    std::string comp;
    std::string field;   // 空 = 部品全体（Pin のときだけ）
    bool operator==(const Key& o) const { return guid == o.guid && comp == o.comp && field == o.field; }
};

class Recorder
{
public:
    struct Entry
    {
        Key  key;            // field が空のものは「部品ごと残す」指定
        json before;         // 最初の編集の直前の値（人の編集のとき）
        json after;          // 直近の編集の直後の値
        bool human  = false; // 人の編集で入った
        bool pinned = false; // 明示指定で入った
    };

    void Clear() { m_entries.clear(); }
    bool Empty() const { return m_entries.empty(); }
    size_t Size() const { return m_entries.size(); }
    const std::vector<Entry>& Entries() const { return m_entries; }

    // 人の編集が (guid, comp, field) を before → after に動かした。同じ項目の再編集は after だけ更新（before は最初のまま）。
    void NoteEdit(uint64_t guid, const std::string& comp, const std::string& field, const json& before, const json& after)
    {
        Entry* e = Find({ guid, comp, field });
        if (!e)
        {
            m_entries.push_back({ { guid, comp, field }, before, after, true, false });
            return;
        }
        if (!e->human) { e->before = before; e->human = true; }
        e->after = after;
    }

    // 「Stop 後も残す」。field が空なら部品ごと。Lua が動かした値でも残す。
    void Pin(uint64_t guid, const std::string& comp, const std::string& field = {})
    {
        Entry* e = Find({ guid, comp, field });
        if (e) { e->pinned = true; return; }
        m_entries.push_back({ { guid, comp, field }, json(), json(), false, true });
    }

    bool IsPinned(uint64_t guid, const std::string& comp, const std::string& field = {}) const
    {
        for (const Entry& e : m_entries)
            if (e.pinned && e.key == Key{ guid, comp, field }) return true;
        return false;
    }

private:
    Entry* Find(const Key& k)
    {
        for (Entry& e : m_entries) if (e.key == k) return &e;
        return nullptr;
    }
    std::vector<Entry> m_entries;
};

// モーダル / MCP に出す 1 行。
struct Candidate
{
    uint64_t    guid = 0;
    std::string entity;     // 表示名（Stop 直前に引く）
    std::string comp;
    std::string field;
    json        before;     // 編集シーン側の値（FillBefore が入れる）
    json        after;      // Stop 直前の値
    bool        human  = false;
    bool        pinned = false;
    std::string skip;       // 空でなければ残せない理由
    bool        keep   = true;   // チェックボックス
    bool Applicable() const { return skip.empty(); }
};

// Stop 直前（生きているシーン）。人の編集と Pin を候補にする。部品ごとの Pin は全項目へ広げる。
inline std::vector<Candidate> Collect(const Recorder& rec, IWorld& live)
{
    std::vector<Candidate> out;
    auto addOrMerge = [&](Candidate c)
    {
        for (Candidate& o : out)
            if (o.guid == c.guid && o.comp == c.comp && o.field == c.field)
            {
                o.human = o.human || c.human;
                o.pinned = o.pinned || c.pinned;
                return;
            }
        out.push_back(std::move(c));
    };
    for (const Recorder::Entry& e : rec.Entries())
    {
        Candidate base;
        base.guid = e.key.guid;
        base.comp = e.key.comp;
        base.human = e.human;
        base.pinned = e.pinned;
        if (!live.EntityExists(e.key.guid))
        {
            base.field = e.key.field;
            base.skip = "Play 中に消えました";
            addOrMerge(std::move(base));
            continue;
        }
        base.entity = live.EntityName(e.key.guid);
        if (!live.HasComp(e.key.guid, e.key.comp))
        {
            base.field = e.key.field;
            base.skip = "Play 中に部品が外れました";
            addOrMerge(std::move(base));
            continue;
        }
        std::vector<std::string> fields;
        if (e.key.field.empty()) fields = live.Fields(e.key.guid, e.key.comp);
        else fields.push_back(e.key.field);
        for (const std::string& f : fields)
        {
            Candidate c = base;
            c.field = f;
            if (!live.Read(e.key.guid, e.key.comp, f, c.after))
            {
                c.skip = "この項目は読めません";
                c.after = json();
            }
            addOrMerge(std::move(c));
        }
    }
    return out;
}

// Stop 直後（復元後のシーン）。before を入れ、値が変わっていないものは落とす。
inline void FillBefore(std::vector<Candidate>& cands, IWorld& restored)
{
    std::vector<Candidate> kept;
    for (Candidate& c : cands)
    {
        if (c.skip.empty())
        {
            if (!restored.EntityExists(c.guid)) c.skip = "Play 中に作られたため元のシーンにありません";
            else
            {
                if (c.entity.empty()) c.entity = restored.EntityName(c.guid);
                if (!restored.HasComp(c.guid, c.comp)) c.skip = "元のシーンに部品がありません";
                else if (!restored.Read(c.guid, c.comp, c.field, c.before)) c.skip = "この項目は読めません";
                else if (c.before == c.after) continue;   // 結局、元の値のまま
            }
        }
        kept.push_back(std::move(c));
    }
    cands = std::move(kept);
}

struct Applied
{
    uint64_t    guid = 0;
    std::string comp;
    std::string field;
    json        oldValue;   // 書く前
    json        newValue;   // 書いた値
};

// 残す（keep かつ skip なし）ものを編集シーンへ書く。実際に書けたものを返す。
inline std::vector<Applied> Apply(const std::vector<Candidate>& cands, IWorld& edit)
{
    std::vector<Applied> out;
    for (const Candidate& c : cands)
    {
        if (!c.keep || !c.Applicable()) continue;
        json old;
        if (!edit.Read(c.guid, c.comp, c.field, old)) continue;
        if (!edit.Write(c.guid, c.comp, c.field, c.after)) continue;
        out.push_back({ c.guid, c.comp, c.field, std::move(old), c.after });
    }
    return out;
}

inline void Undo(const std::vector<Applied>& applied, IWorld& edit)
{
    for (auto it = applied.rbegin(); it != applied.rend(); ++it)
        edit.Write(it->guid, it->comp, it->field, it->oldValue);
}
inline void Redo(const std::vector<Applied>& applied, IWorld& edit)
{
    for (const Applied& a : applied)
        edit.Write(a.guid, a.comp, a.field, a.newValue);
}

inline size_t CountApplicable(const std::vector<Candidate>& cands)
{
    size_t n = 0;
    for (const Candidate& c : cands) if (c.Applicable()) ++n;
    return n;
}
inline size_t CountSelected(const std::vector<Candidate>& cands)
{
    size_t n = 0;
    for (const Candidate& c : cands) if (c.Applicable() && c.keep) ++n;
    return n;
}

inline json ToJson(const Candidate& c)
{
    char gbuf[24];
    std::snprintf(gbuf, sizeof(gbuf), "%016llx", static_cast<unsigned long long>(c.guid));   // 64bit は JSON の数値だと桁落ちするので 16 進の文字列
    json j = { { "guid", std::string(gbuf) }, { "entity", c.entity }, { "component", c.comp }, { "field", c.field },
               { "before", c.before }, { "after", c.after }, { "human", c.human }, { "pinned", c.pinned },
               { "keep", c.keep } };
    if (!c.skip.empty()) j["skip"] = c.skip;
    return j;
}

// ===== エディタ側が持つ 1 回の Play の状態 =====
// EditorContext が 1 つ持つ（Application の ctx 越しに、パネルとエンジンの両方が読み書きする）。
struct Session
{
    Recorder recorder;                 // Play 中に貯める（EnterPlayMode で空にする）
    std::vector<Candidate> pending;    // Stop 後に残してある候補（モーダル / MCP play_changes が読む）
    bool modalOpen = false;            // 「Play 中の変更を残しますか」を出す
    bool applyRequest = false;         // モーダルの「残す」（Application が次のフレームで消化する）
    bool discardRequest = false;       // モーダルの「捨てる」
    size_t lastStopCount = 0;          // 直近の Stop で候補になった件数（MCP stop の返り値）
    size_t lastKeptCount = 0;          // 直近に実際に残した件数
    std::string lastNote;              // 直近の結果の一言（トースト / MCP）
};

} // namespace dx12e::playkeep
