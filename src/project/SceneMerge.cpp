#include "project/SceneMerge.h"

#include "project/SceneDiff.h"
#include "scene/SceneFormatV2.h"

#include <algorithm>
#include <array>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace dx12e::scenemerge
{

namespace
{

constexpr const char* kParentKeyField = "__parentKey";   // マージ中だけ使う、旧形式の親の識別子

bool IsSkippedRootKey(const std::string& k)
{
    return k == "entities" || k == "version" || k == "parts" || k == "seq";
}

const json& EntitiesOf(const json& root)
{
    static const json kEmpty = json::array();
    if (!root.is_object()) return kEmpty;
    const auto it = root.find("entities");
    return (it != root.end() && it->is_array()) ? *it : kEmpty;
}

struct Side
{
    json                     root;
    std::vector<std::string> keys;
    std::unordered_map<std::string, size_t> index;
    bool                     legacy = false;

    const json* Find(const std::string& key) const
    {
        const auto it = index.find(key);
        if (it == index.end()) return nullptr;
        return &EntitiesOf(root)[it->second];
    }
};

// 比べる前の準備。補完 + 正規化 + 旧形式の "parent" 番号を識別子へ置き換え。
void PrepareSide(Side& s, const json& in)
{
    s.root = in.is_object() ? in : json::object();
    scenefmt::InflateScene(s.root);
    scenefmt::NormalizeFloats(s.root);
    if (!s.root.contains("entities") || !s.root["entities"].is_array()) s.root["entities"] = json::array();
    s.keys = scenediff::EntityKeys(s.root["entities"], &s.legacy);
    json& ents = s.root["entities"];
    for (size_t i = 0; i < ents.size(); ++i)
    {
        json& ej = ents[i];
        if (!ej.is_object()) continue;
        const auto pg = ej.find("parentGuid");
        if (pg != ej.end() && pg->is_string() && !pg->get<std::string>().empty())
        {
            ej.erase("parent");
        }
        else if (const auto pi = ej.find("parent"); pi != ej.end())
        {
            if (pi->is_number_integer())
            {
                const long long idx = pi->get<long long>();
                if (idx >= 0 && static_cast<size_t>(idx) < s.keys.size()) ej[kParentKeyField] = s.keys[static_cast<size_t>(idx)];
            }
            ej.erase("parent");
        }
        s.index.emplace(s.keys[i], i);
    }
}

struct Ctx
{
    std::vector<SceneConflict>* out = nullptr;
    std::string key, guid, name;
};

bool PEq(const json* a, const json* b)
{
    if (!a || !b) return a == b;
    return *a == *b;
}

// 項目 1 つの 3-way。戻り値は結果の値（nullptr = 無い）。競合なら conflict = true で ours を返す。
const json* Merge3(const json* b, const json* o, const json* t, bool& conflict)
{
    conflict = false;
    if (PEq(o, t)) return o;
    if (PEq(o, b)) return t;
    if (PEq(t, b)) return o;
    conflict = true;
    return o;
}

void FillConflictValues(SceneConflict& c, const json* b, const json* o, const json* t)
{
    c.hasBase = b != nullptr; c.hasOurs = o != nullptr; c.hasTheirs = t != nullptr;
    if (b) c.base = *b;
    if (o) c.ours = *o;
    if (t) c.theirs = *t;
}

void AddConflict(const Ctx& cx, const char* type, const std::string& component, const std::string& field,
                 const json* b, const json* o, const json* t)
{
    SceneConflict c;
    c.type = type;
    c.key = cx.key;
    c.guid = cx.guid;
    c.entityName = cx.name;
    c.component = component;
    c.field = field;
    FillConflictValues(c, b, o, t);
    cx.out->push_back(std::move(c));
}

// 競合の一覧へ出すエンティティは、内部の "__parentKey" を "parentKey" に改名する（内部名を外へ漏らさない）。
json Externalize(const json& e)
{
    json c = e;
    if (c.is_object())
    {
        const auto it = c.find(kParentKeyField);
        if (it != c.end())
        {
            c["parentKey"] = *it;
            c.erase(kParentKeyField);
        }
    }
    return c;
}

// Externalize の逆。"parentKey"（親の識別子）を keys の中の番号 "parent" へ直す（無ければ消す）。
void Internalize(json& e, const std::vector<std::string>& keys)
{
    if (!e.is_object()) return;
    const auto it = e.find("parentKey");
    if (it == e.end()) return;
    if (it->is_string() && !e.contains("parentGuid"))
        for (size_t i = 0; i < keys.size(); ++i)
            if (keys[i] == it->get<std::string>()) { e["parent"] = static_cast<long long>(i); break; }
    e.erase("parentKey");
}

void AddEntityConflict(const Ctx& cx, const json* b, const json* o, const json* t)
{
    json xb, xo, xt;
    if (b) xb = Externalize(*b);
    if (o) xo = Externalize(*o);
    if (t) xt = Externalize(*t);
    AddConflict(cx, "entity", "", "", b ? &xb : nullptr, o ? &xo : nullptr, t ? &xt : nullptr);
}

// 親の識別子（"parentGuid"、無ければ旧形式の "__parentKey"）。無ければ空。field は値を持つキー名。
std::string ParentRefOf(const json& e, std::string* field = nullptr)
{
    if (!e.is_object()) return {};
    for (const char* k : {"parentGuid", kParentKeyField})
    {
        const auto it = e.find(k);
        if (it != e.end() && it->is_string() && !it->get<std::string>().empty())
        {
            if (field) *field = k;
            return it->get<std::string>();
        }
    }
    return {};
}

std::string LegacyNameOfKey(const std::string& key)   // "~名前#出現順" → 名前
{
    const size_t h = key.rfind('#');
    return key.substr(1, h == std::string::npos ? std::string::npos : h - 1);
}

std::string NameOf(const json* e)
{
    if (!e || !e->is_object()) return {};
    const auto it = e->find("name");
    return (it != e->end() && it->is_string()) ? it->get<std::string>() : std::string();
}

// オブジェクト同士のフィールド単位マージ。type は競合に付ける種別、component は競合の component 欄。
json MergeObjectFields(const json* bObj, const json& oObj, const json& tObj, const Ctx& cx,
                       const char* type, const std::string& component)
{
    static const json kEmptyObj = json::object();
    const json& bo = (bObj && bObj->is_object()) ? *bObj : kEmptyObj;
    std::set<std::string> fs;
    for (auto it = bo.begin(); it != bo.end(); ++it) fs.insert(it.key());
    for (auto it = oObj.begin(); it != oObj.end(); ++it) fs.insert(it.key());
    for (auto it = tObj.begin(); it != tObj.end(); ++it) fs.insert(it.key());
    json out = json::object();
    for (const std::string& f : fs)
    {
        const auto fb = bo.find(f), fo = oObj.find(f), ft = tObj.find(f);
        const json* pb = fb != bo.end() ? &*fb : nullptr;
        const json* po = fo != oObj.end() ? &*fo : nullptr;
        const json* pt = ft != tObj.end() ? &*ft : nullptr;
        bool conflict = false;
        const json* r = Merge3(pb, po, pt, conflict);
        if (conflict) AddConflict(cx, type, component, f, pb, po, pt);
        if (r) out[f] = *r;
    }
    return out;
}

// 同じエンティティの 3-way（base が無ければ nullptr = 両側が追加した場合）。
json MergeEntity(const json* b, const json& o, const json& t, const Ctx& cx)
{
    static const json kEmptyObj = json::object();
    const json& bo = (b && b->is_object()) ? *b : kEmptyObj;
    if (!o.is_object() || !t.is_object()) return o;
    std::set<std::string> ks;
    for (auto it = bo.begin(); it != bo.end(); ++it) ks.insert(it.key());
    for (auto it = o.begin(); it != o.end(); ++it) ks.insert(it.key());
    for (auto it = t.begin(); it != t.end(); ++it) ks.insert(it.key());
    json out = json::object();
    for (const std::string& k : ks)
    {
        const auto kb = bo.find(k), ko = o.find(k), kt = t.find(k);
        const json* pb = kb != bo.end() ? &*kb : nullptr;
        const json* po = ko != o.end() ? &*ko : nullptr;
        const json* pt = kt != t.end() ? &*kt : nullptr;
        if (k == "guid")
        {
            if (po) out[k] = *po; else if (pt) out[k] = *pt; else if (pb) out[k] = *pb;
            continue;
        }
        if (po && pt && po->is_object() && pt->is_object())
        {
            out[k] = MergeObjectFields(pb, *po, *pt, cx, "field", k);
            continue;
        }
        bool conflict = false;
        const json* r = Merge3(pb, po, pt, conflict);
        if (conflict)
        {
            const bool comp = (po && po->is_object()) || (pt && pt->is_object()) || (pb && pb->is_object());
            if (comp) AddConflict(cx, "component", k, "", pb, po, pt);
            else      AddConflict(cx, "field", "", k == kParentKeyField ? "parentKey" : k, pb, po, pt);
        }
        if (r) out[k] = *r;
    }
    return out;
}

} // namespace

MergeResult Merge(const json& base, const json& ours, const json& theirs)
{
    MergeResult res;
    Side sb, so, st;
    PrepareSide(sb, base);
    PrepareSide(so, ours);
    PrepareSide(st, theirs);
    res.legacyMatching = sb.legacy || so.legacy || st.legacy;

    // 入力のどれにも entities 配列が無い JSON には、entities を書き足さない
    auto hasEntitiesArray = [](const json& r) {
        return r.is_object() && r.contains("entities") && r["entities"].is_array();
    };
    const bool hasEntities = hasEntitiesArray(base) || hasEntitiesArray(ours) || hasEntitiesArray(theirs);

    // 旧形式（guid なし）の安全側の止め方: 同名のエンティティが片側で増減していると、出現順での突き合わせが
    // 食い違う（別人どうしを混ぜる）ので、自動マージしない。その名前は ours のまま、競合（entity）として報告する。
    std::set<std::string> ambiguousNames;
    if (res.legacyMatching)
    {
        std::map<std::string, std::array<int, 3>> counts;   // 名前 → {base, ours, theirs}
        auto countSide = [&](const Side& s, size_t slot) {
            for (const auto& k : s.keys)
                if (!k.empty() && k[0] == '~') ++counts[LegacyNameOfKey(k)][slot];
        };
        countSide(sb, 0); countSide(so, 1); countSide(st, 2);
        for (const auto& [name, c] : counts)
            if (std::max({c[0], c[1], c[2]}) >= 2 && !(c[0] == c[1] && c[1] == c[2]))
                ambiguousNames.insert(name);
        for (const std::string& name : ambiguousNames)
        {
            auto collect = [&](const Side& s, json& arr) {
                arr = json::array();
                for (size_t i = 0; i < s.keys.size(); ++i)
                    if (s.keys[i][0] == '~' && LegacyNameOfKey(s.keys[i]) == name) arr.push_back(Externalize(EntitiesOf(s.root)[i]));
            };
            json ab, ao, at;
            collect(sb, ab); collect(so, ao); collect(st, at);
            SceneConflict c;
            c.type = "entity";
            c.key = "~" + name;
            c.entityName = name;
            FillConflictValues(c, ab.empty() ? nullptr : &ab, ao.empty() ? nullptr : &ao, at.empty() ? nullptr : &at);
            res.conflicts.push_back(std::move(c));
        }
    }

    // ---- エンティティ ----
    std::unordered_map<std::string, json> survivors;
    {
        std::set<std::string> uni;
        for (const auto& k : sb.keys) uni.insert(k);
        for (const auto& k : so.keys) uni.insert(k);
        for (const auto& k : st.keys) uni.insert(k);
        for (const std::string& key : uni)
        {
            const json* eb = sb.Find(key);
            const json* eo = so.Find(key);
            const json* et = st.Find(key);
            Ctx cx;
            cx.out = &res.conflicts;
            cx.key = key;
            cx.guid = key[0] == '~' ? std::string() : key;
            cx.name = !NameOf(eo).empty() ? NameOf(eo) : (!NameOf(et).empty() ? NameOf(et) : NameOf(eb));
            if (key[0] == '~' && ambiguousNames.count(LegacyNameOfKey(key)))
            {
                if (eo) survivors[key] = *eo;   // 競合として報告済み。結果は ours のまま
                continue;
            }
            if (!eb)
            {
                if (eo && et)
                {
                    if (*eo == *et) survivors[key] = *eo;
                    else            { survivors[key] = MergeEntity(nullptr, *eo, *et, cx); ++res.mergedBothSides; }
                }
                else if (eo) { survivors[key] = *eo; ++res.takenFromOurs; }
                else if (et) { survivors[key] = *et; ++res.takenFromTheirs; }
                continue;
            }
            if (eo && et)
            {
                if (*eo == *et) { survivors[key] = *eo; continue; }
                if (*eo == *eb) { survivors[key] = *et; ++res.takenFromTheirs; continue; }
                if (*et == *eb) { survivors[key] = *eo; ++res.takenFromOurs; continue; }
                survivors[key] = MergeEntity(eb, *eo, *et, cx);
                ++res.mergedBothSides;
            }
            else if (!eo && !et)
            {
                continue;   // 両側で削除
            }
            else if (!eo)
            {
                // ours が削除・theirs が残っている
                if (*et == *eb) { ++res.takenFromOurs; continue; }   // theirs は無変更 → 削除を採用
                AddEntityConflict(cx, eb, nullptr, et);
            }
            else
            {
                // theirs が削除・ours が残っている
                if (*eo == *eb) { ++res.takenFromTheirs; continue; }
                survivors[key] = *eo;
                AddEntityConflict(cx, eb, eo, nullptr);
            }
        }
    }

    // ---- 並び順: ours を基準に、theirs で増えたものを theirs での直前の後ろへ ----
    //   theirs で追加されたもの（結果に残り、ours には無いもの）を、theirs での直前のキー
    //   （結果にいる最も近いもの。無ければ先頭）ごとのリストにまとめ、ours の並びを 1 回なぞりながら差し込む（O(N)）。
    std::vector<std::string> order;
    {
        std::unordered_set<std::string> inOurs;
        for (const auto& k : so.keys)
            if (survivors.count(k)) inOurs.insert(k);
        std::unordered_map<std::string, std::vector<std::string>> addedAfter;   // 直前のキー（"" = 先頭）→ 追加のキー（theirs の順）
        std::string lastPresent;
        for (const auto& k : st.keys)
        {
            if (!survivors.count(k)) continue;
            if (inOurs.count(k)) { lastPresent = k; continue; }
            addedAfter[lastPresent].push_back(k);
            lastPresent = k;
        }
        // 追加の連なりが長くても再帰しない（明示的なスタック）
        auto emitAfter = [&](const std::string& anchor) {
            std::vector<const std::string*> stack;
            auto push = [&](const std::string& a) {
                const auto it = addedAfter.find(a);
                if (it == addedAfter.end()) return;
                for (size_t i = it->second.size(); i-- > 0;) stack.push_back(&it->second[i]);
            };
            push(anchor);
            while (!stack.empty())
            {
                const std::string* k = stack.back();
                stack.pop_back();
                order.push_back(*k);
                push(*k);
            }
        };
        emitAfter("");
        for (const auto& k : so.keys)
            if (inOurs.count(k)) { order.push_back(k); emitAfter(k); }
    }

    // ---- マージ後の整合性: 親が消えた子・親子の循環 ----
    {
        auto hasEntityConflict = [&](const std::string& key) {
            for (const auto& c : res.conflicts) if (c.type == "entity" && c.key == key) return true;
            return false;
        };
        bool unfixableCycle = false;
        for (int round = 0; round < 16; ++round)
        {
            bool changed = false;

            // (1) 親が消えた子: 親を残す（子のローカル座標が飛ばない）。ours にあれば ours の、無ければ theirs / base の親を戻し、
            //     競合（entity）として報告する。親が 3 つのどこにも無かった（元から壊れている）ものは対象外。
            std::vector<std::pair<size_t, std::string>> missing;   // (最初の子の位置, 親のキー)
            {
                std::set<std::string> seen;
                for (size_t i = 0; i < order.size(); ++i)
                {
                    const std::string p = ParentRefOf(survivors[order[i]]);
                    if (p.empty() || survivors.count(p) || !seen.insert(p).second) continue;
                    if (sb.index.count(p) || so.index.count(p) || st.index.count(p)) missing.emplace_back(i, p);
                }
            }
            std::sort(missing.begin(), missing.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
            for (const auto& [pos, p] : missing)
            {
                const json* eb = sb.Find(p);
                const json* eo = so.Find(p);
                const json* et = st.Find(p);
                const json* src = eo ? eo : (et ? et : eb);
                if (!src) continue;
                survivors[p] = *src;
                order.insert(order.begin() + static_cast<std::ptrdiff_t>(pos), p);
                changed = true;
                if (!hasEntityConflict(p))
                {
                    Ctx cx;
                    cx.out = &res.conflicts;
                    cx.key = p;
                    cx.guid = p[0] == '~' ? std::string() : p;
                    cx.name = NameOf(src);
                    AddEntityConflict(cx, eb, eo, et);
                }
            }

            // (2) 親子の循環: 循環の中で theirs 由来の（ours と違う）親を持つエンティティを ours の親へ戻し、競合（field）として報告する。
            std::vector<std::vector<std::string>> cycles;
            {
                std::unordered_map<std::string, int> state;   // 1 = 今たどっている / 2 = 済み
                for (const auto& start : order)
                {
                    if (state.count(start)) continue;
                    std::vector<std::string> path;
                    std::string cur = start;
                    while (true)
                    {
                        const auto sit = state.find(cur);
                        if (sit != state.end())
                        {
                            if (sit->second == 1)
                                cycles.emplace_back(std::find(path.begin(), path.end(), cur), path.end());
                            break;
                        }
                        state[cur] = 1;
                        path.push_back(cur);
                        const std::string p = ParentRefOf(survivors[cur]);
                        if (p.empty() || !survivors.count(p)) break;
                        cur = p;
                    }
                    for (const auto& n : path) state[n] = 2;
                }
            }
            for (const auto& cyc : cycles)
            {
                const std::string* victim = nullptr;
                for (const auto& n : cyc)
                {
                    const json* eo = so.Find(n);
                    const std::string oursParent = eo ? ParentRefOf(*eo) : std::string();
                    if (ParentRefOf(survivors[n]) != oursParent) { victim = &n; break; }
                }
                if (!victim) { unfixableCycle = true; continue; }   // ours の時点で既に循環している（このマージのせいではない）
                json& ej = survivors[*victim];
                std::string mergedField;
                ParentRefOf(ej, &mergedField);
                const json* eb = sb.Find(*victim);
                const json* eo = so.Find(*victim);
                const json* et = st.Find(*victim);
                std::string oursField;
                const std::string oursParent = eo ? ParentRefOf(*eo, &oursField) : std::string();
                auto refValue = [](const json* e, json& holder) -> const json* {
                    std::string f;
                    const std::string v = e ? ParentRefOf(*e, &f) : std::string();
                    if (v.empty()) return nullptr;
                    holder = v;
                    return &holder;
                };
                json hb, ho, ht;
                Ctx cx;
                cx.out = &res.conflicts;
                cx.key = *victim;
                cx.guid = (*victim)[0] == '~' ? std::string() : *victim;
                cx.name = NameOf(&ej);
                AddConflict(cx, "field", "", mergedField == kParentKeyField ? "parentKey" : "parentGuid",
                            refValue(eb, hb), refValue(eo, ho), refValue(et, ht));
                ej.erase("parentGuid");
                ej.erase(kParentKeyField);
                if (!oursParent.empty()) ej[oursField] = oursParent;
                changed = true;
            }
            if (!changed) break;
        }
        (void)unfixableCycle;
    }

    // ---- ルート設定 ----
    json merged = json::object();
    {
        std::set<std::string> ks;
        for (const Side* s : {&sb, &so, &st})
            for (auto it = s->root.begin(); it != s->root.end(); ++it)
                if (!IsSkippedRootKey(it.key())) ks.insert(it.key());
        Ctx cx;
        cx.out = &res.conflicts;
        for (const std::string& k : ks)
        {
            const auto fb = sb.root.find(k), fo = so.root.find(k), ft = st.root.find(k);
            const json* pb = fb != sb.root.end() ? &*fb : nullptr;
            const json* po = fo != so.root.end() ? &*fo : nullptr;
            const json* pt = ft != st.root.end() ? &*ft : nullptr;
            if (po && pt && po->is_object() && pt->is_object())
            {
                merged[k] = MergeObjectFields(pb, *po, *pt, cx, "setting", k);
                continue;
            }
            bool conflict = false;
            const json* r = Merge3(pb, po, pt, conflict);
            if (conflict) AddConflict(cx, "setting", k, "", pb, po, pt);
            if (r) merged[k] = *r;
        }
        // version は ours を優先
        for (const Side* s : {&so, &st, &sb})
            if (const auto it = s->root.find("version"); it != s->root.end()) { merged["version"] = *it; break; }
        // seq（セルファイルの全体での並び位置）は捨てる。マージで増減したエンティティと合わなくなるため。
        // 次に保存するとエンジンが正しい seq を作り直す（それまでの並びは「つなぎ順」へ縮退する）。
        // parts（目次）の count はここでは分からない。マージドライバがディスクのセルから数え直す（SceneMergeDriver.h）。
        // parts: file 名で和集合
        auto partFiles = [](const Side& s) {
            std::vector<std::string> v;
            const auto it = s.root.find("parts");
            if (it != s.root.end() && it->is_array())
                for (const auto& p : *it)
                    if (p.is_object() && p.contains("file") && p["file"].is_string()) v.push_back(p["file"].get<std::string>());
            return v;
        };
        const auto bf = partFiles(sb), of = partFiles(so), tf = partFiles(st);
        const bool anyParts = so.root.contains("parts") || st.root.contains("parts");
        if (anyParts)
        {
            json parts = json::array();
            auto has = [](const std::vector<std::string>& v, const std::string& f) { return std::find(v.begin(), v.end(), f) != v.end(); };
            auto entryOf = [](const Side& s, const std::string& f) -> const json* {
                const auto it = s.root.find("parts");
                if (it == s.root.end() || !it->is_array()) return nullptr;
                for (const auto& p : *it)
                    if (p.is_object() && p.contains("file") && p["file"] == f) return &p;
                return nullptr;
            };
            for (const auto& f : of)
            {
                if (has(bf, f) && !has(tf, f)) continue;   // theirs が消した
                if (const json* e = entryOf(so, f)) parts.push_back(*e);
            }
            for (const auto& f : tf)
            {
                if (has(of, f) || has(bf, f)) continue;     // ours に有る / ours が消した
                if (const json* e = entryOf(st, f)) parts.push_back(*e);
            }
            merged["parts"] = std::move(parts);
        }
    }

    // ---- entities を組み立てる。旧形式の親の識別子を番号へ戻す ----
    {
        std::unordered_map<std::string, size_t> pos;
        for (size_t i = 0; i < order.size(); ++i) pos.emplace(order[i], i);
        json ents = json::array();
        for (const std::string& k : order)
        {
            json ej = std::move(survivors[k]);
            if (ej.is_object())
            {
                if (const auto it = ej.find(kParentKeyField); it != ej.end())
                {
                    if (it->is_string())
                    {
                        const auto p = pos.find(it->get<std::string>());
                        if (p != pos.end()) ej["parent"] = static_cast<long long>(p->second);
                    }
                    ej.erase(kParentKeyField);
                }
            }
            ents.push_back(std::move(ej));
        }
        if (hasEntities) merged["entities"] = std::move(ents);
    }
    res.merged = std::move(merged);
    return res;
}

bool ApplyConflictChoice(json& merged, const SceneConflict& c, bool takeTheirs)
{
    if (!merged.is_object()) return false;

    if (c.type == "setting")
    {
        if (!takeTheirs) return true;   // ours のまま
        if (c.field.empty())
        {
            if (c.hasTheirs) merged[c.component] = c.theirs; else merged.erase(c.component);
        }
        else
        {
            if (!merged.contains(c.component) || !merged[c.component].is_object()) merged[c.component] = json::object();
            if (c.hasTheirs) merged[c.component][c.field] = c.theirs; else merged[c.component].erase(c.field);
        }
        return true;
    }

    if (!merged.contains("entities") || !merged["entities"].is_array()) merged["entities"] = json::array();
    json& ents = merged["entities"];
    const std::vector<std::string> keys = scenediff::EntityKeys(ents);
    size_t idx = keys.size();
    for (size_t i = 0; i < keys.size(); ++i) if (keys[i] == c.key) { idx = i; break; }

    if (c.type == "entity")
    {
        // 選んだ側の状態にそろえる（ours を選んでも、結果に残してあるエンティティを消す必要がある場合がある）
        const bool has = takeTheirs ? c.hasTheirs : c.hasOurs;
        const json& val = takeTheirs ? c.theirs : c.ours;
        // 旧形式の "parent"（配列番号）は増減でずれるので、いったん親の識別子へ直してから戻す
        for (size_t i = 0; i < ents.size(); ++i)
        {
            if (!ents[i].is_object() || ents[i].contains("parentGuid")) continue;
            const auto pit = ents[i].find("parent");
            if (pit == ents[i].end()) continue;
            if (pit->is_number_integer() && pit->get<long long>() >= 0 && static_cast<size_t>(pit->get<long long>()) < keys.size())
                ents[i]["parentKey"] = keys[static_cast<size_t>(pit->get<long long>())];
            ents[i].erase("parent");
        }
        const bool legacyGroup = !c.key.empty() && c.key[0] == '~' && c.key.find('#') == std::string::npos;
        if (legacyGroup)
        {
            // 同名の旧形式エンティティの群ごと、選んだ側の群へ入れ替える
            const std::string name = c.key.substr(1);
            for (size_t i = ents.size(); i-- > 0;)
                if (ents[i].is_object() && !ents[i].contains("guid") && ents[i].value("name", "") == name)
                    ents.erase(ents.begin() + static_cast<std::ptrdiff_t>(i));
            if (has && val.is_array())
                for (const auto& e : val) ents.push_back(e);
        }
        else if (has)
        {
            if (idx < ents.size()) ents[idx] = val; else ents.push_back(val);
        }
        else if (idx < ents.size())
        {
            ents.erase(ents.begin() + static_cast<std::ptrdiff_t>(idx));
        }
        const std::vector<std::string> after = scenediff::EntityKeys(ents);
        for (auto& e : ents) Internalize(e, after);
        return true;
    }

    if (!takeTheirs) return true;   // ours のまま
    if (idx >= ents.size() || !ents[idx].is_object()) return false;
    json& ej = ents[idx];
    if (c.type == "component")
    {
        if (c.hasTheirs) ej[c.component] = c.theirs; else ej.erase(c.component);
        return true;
    }
    if (c.type == "field")
    {
        if (c.component.empty())
        {
            if (c.field == "parentKey")
            {
                // 旧形式の親（theirs の値は親の識別子の文字列）
                if (c.hasTheirs && c.theirs.is_string())
                {
                    for (size_t i = 0; i < keys.size(); ++i)
                        if (keys[i] == c.theirs.get<std::string>()) { ej["parent"] = static_cast<long long>(i); return true; }
                }
                ej.erase("parent");
                return true;
            }
            if (c.hasTheirs) ej[c.field] = c.theirs; else ej.erase(c.field);
            if (c.field == "parentGuid") ej.erase("parent");
        }
        else
        {
            if (!ej.contains(c.component) || !ej[c.component].is_object()) ej[c.component] = json::object();
            if (c.hasTheirs) ej[c.component][c.field] = c.theirs; else ej[c.component].erase(c.field);
        }
        return true;
    }
    return false;
}

std::string SerializeMerged(json merged, bool asV2)
{
    // entities の無い JSON には version も entities も書き足さない（ConvertToV2 は version を足すので通さない）
    const bool hasEnts = merged.is_object() && merged.contains("entities") && merged["entities"].is_array();
    if (!asV2 || !hasEnts) return merged.dump(2) + "\n";
    scenefmt::ConvertToV2(merged);
    return scenefmt::DumpSceneV2(merged);
}

json ConflictsToJson(const std::vector<SceneConflict>& conflicts)
{
    json arr = json::array();
    for (const SceneConflict& c : conflicts)
    {
        json j = json::object();
        j["type"] = c.type;
        j["key"] = c.key;
        j["guid"] = c.guid;
        j["entityName"] = c.entityName;
        j["component"] = c.component;
        j["field"] = c.field;
        if (c.hasBase) j["base"] = c.base;
        if (c.hasOurs) j["ours"] = c.ours;
        if (c.hasTheirs) j["theirs"] = c.theirs;
        arr.push_back(std::move(j));
    }
    return arr;
}

bool ConflictsFromJson(const json& arr, std::vector<SceneConflict>& out)
{
    out.clear();
    if (!arr.is_array()) return false;
    for (const auto& j : arr)
    {
        if (!j.is_object()) return false;
        SceneConflict c;
        auto str = [&](const char* k) { const auto it = j.find(k); return (it != j.end() && it->is_string()) ? it->get<std::string>() : std::string(); };
        c.type = str("type");
        c.key = str("key");
        c.guid = str("guid");
        c.entityName = str("entityName");
        c.component = str("component");
        c.field = str("field");
        if (const auto it = j.find("base"); it != j.end()) { c.base = *it; c.hasBase = true; }
        if (const auto it = j.find("ours"); it != j.end()) { c.ours = *it; c.hasOurs = true; }
        if (const auto it = j.find("theirs"); it != j.end()) { c.theirs = *it; c.hasTheirs = true; }
        if (c.type.empty()) return false;
        out.push_back(std::move(c));
    }
    return true;
}

} // namespace dx12e::scenemerge
