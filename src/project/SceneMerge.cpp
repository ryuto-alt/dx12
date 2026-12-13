#include "project/SceneMerge.h"

#include "project/SceneDiff.h"
#include "scene/SceneFormatV2.h"

#include <algorithm>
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
            else      AddConflict(cx, "field", "", k == kParentKeyField ? "parent" : k, pb, po, pt);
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
                AddConflict(cx, "entity", "", "", eb, nullptr, et);
            }
            else
            {
                // theirs が削除・ours が残っている
                if (*eo == *eb) { ++res.takenFromTheirs; continue; }
                survivors[key] = *eo;
                AddConflict(cx, "entity", "", "", eb, eo, nullptr);
            }
        }
    }

    // ---- 並び順: ours を基準に、theirs で増えたものを theirs での直前の後ろへ ----
    std::vector<std::string> order;
    std::unordered_set<std::string> inOrder;
    for (const auto& k : so.keys)
        if (survivors.count(k)) { order.push_back(k); inOrder.insert(k); }
    for (size_t i = 0; i < st.keys.size(); ++i)
    {
        const std::string& k = st.keys[i];
        if (!survivors.count(k) || inOrder.count(k)) continue;
        // theirs 側で追加（ours にも base にも無い）ものだけがここへ来る
        size_t insertAt = 0;
        for (size_t j = i; j-- > 0;)
        {
            if (!inOrder.count(st.keys[j])) continue;
            insertAt = static_cast<size_t>(std::find(order.begin(), order.end(), st.keys[j]) - order.begin()) + 1;
            break;
        }
        order.insert(order.begin() + static_cast<std::ptrdiff_t>(insertAt), k);
        inOrder.insert(k);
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
        // seq は ours
        if (const auto it = so.root.find("seq"); it != so.root.end()) merged["seq"] = *it;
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
        merged["entities"] = std::move(ents);
    }
    res.merged = std::move(merged);
    return res;
}

bool ApplyConflictChoice(json& merged, const SceneConflict& c, bool takeTheirs)
{
    if (!takeTheirs) return true;
    if (!merged.is_object()) return false;

    if (c.type == "setting")
    {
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
        if (c.hasTheirs)
        {
            if (idx < ents.size()) ents[idx] = c.theirs; else ents.push_back(c.theirs);
        }
        else if (idx < ents.size())
        {
            ents.erase(ents.begin() + static_cast<std::ptrdiff_t>(idx));
        }
        return true;
    }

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
            if (c.field == "parent")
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
    if (!asV2) return merged.dump(2) + "\n";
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
