#include "project/SceneDiff.h"

#include "scene/SceneFormatV2.h"

#include <algorithm>
#include <map>
#include <set>
#include <unordered_map>

namespace dx12e::scenediff
{

namespace
{

bool IsSkippedEntityKey(const std::string& k)
{
    return k == "guid" || k == "name" || k == "parentGuid" || k == "parent" || k == "_eid";
}

bool IsSkippedRootKey(const std::string& k)
{
    return k == "entities" || k == "version" || k == "parts" || k == "seq";
}

// 比べる前の準備: v2 は補完、数値は正規化
json Prepare(const json& in)
{
    json j = in;
    if (!j.is_object()) return j;
    scenefmt::InflateScene(j);
    scenefmt::NormalizeFloats(j);
    return j;
}

const json& EntitiesOf(const json& root)
{
    static const json kEmpty = json::array();
    if (!root.is_object()) return kEmpty;
    const auto it = root.find("entities");
    return (it != root.end() && it->is_array()) ? *it : kEmpty;
}

std::string NameOf(const json& ej)
{
    if (!ej.is_object()) return {};
    const auto it = ej.find("name");
    return (it != ej.end() && it->is_string()) ? it->get<std::string>() : std::string();
}

std::string ParentKeyOf(const json& ej, const std::vector<std::string>& keys)
{
    if (!ej.is_object()) return {};
    if (const auto it = ej.find("parentGuid"); it != ej.end() && it->is_string() && !it->get<std::string>().empty())
        return it->get<std::string>();
    if (const auto it = ej.find("parent"); it != ej.end() && it->is_number_integer())
    {
        const long long idx = it->get<long long>();
        if (idx >= 0 && static_cast<size_t>(idx) < keys.size()) return keys[static_cast<size_t>(idx)];
    }
    return {};
}

struct Side
{
    json                     root;
    std::vector<std::string> keys;
    std::unordered_map<std::string, size_t> index;
};

void BuildSide(Side& s, bool& legacy)
{
    bool anyLegacy = false;
    s.keys = EntityKeys(EntitiesOf(s.root), &anyLegacy);
    legacy = legacy || anyLegacy;
    for (size_t i = 0; i < s.keys.size(); ++i) s.index.emplace(s.keys[i], i);
}

} // namespace

std::vector<std::string> EntityKeys(const json& entities, bool* anyLegacy)
{
    std::vector<std::string> keys;
    if (!entities.is_array()) return keys;
    keys.reserve(entities.size());
    std::unordered_map<std::string, int> nameCount;
    std::set<std::string> seen;
    for (const auto& ej : entities)
    {
        std::string key;
        if (ej.is_object())
        {
            const auto it = ej.find("guid");
            if (it != ej.end() && it->is_string() && !it->get<std::string>().empty()) key = it->get<std::string>();
        }
        if (key.empty())
        {
            if (anyLegacy) *anyLegacy = true;
            const std::string nm = NameOf(ej);
            key = "~" + nm + "#" + std::to_string(nameCount[nm]++);
        }
        // 同じ guid が 2 回出たら（壊れたデータ）区別がつくよう添字を付ける
        if (!seen.insert(key).second)
        {
            int n = 1;
            while (!seen.insert(key + "!dup" + std::to_string(n)).second) ++n;
            key += "!dup" + std::to_string(n);
        }
        keys.push_back(std::move(key));
    }
    return keys;
}

DiffResult Diff(const json& before, const json& after)
{
    DiffResult res;
    Side b, a;
    b.root = Prepare(before);
    a.root = Prepare(after);
    BuildSide(b, res.legacyMatching);
    BuildSide(a, res.legacyMatching);
    const json& be = EntitiesOf(b.root);
    const json& ae = EntitiesOf(a.root);

    // 並びの変化（共通のエンティティだけで比べる）
    {
        std::vector<std::string> sb, sa;
        for (const auto& k : b.keys) if (a.index.count(k)) sb.push_back(k);
        for (const auto& k : a.keys) if (b.index.count(k)) sa.push_back(k);
        res.orderChanged = sb != sa;
    }

    // 新版の順: 追加・変更
    for (size_t i = 0; i < ae.size(); ++i)
    {
        const json& ej = ae[i];
        const std::string& key = a.keys[i];
        const auto bit = b.index.find(key);
        EntityChange ec;
        ec.newIndex = static_cast<int>(i);
        ec.name = NameOf(ej);
        if (!key.empty() && key[0] != '~') ec.guid = key;
        if (bit == b.index.end())
        {
            ec.kind = EntityChangeKind::Added;
            ec.newParent = ParentKeyOf(ej, a.keys);
            if (ej.is_object())
                for (auto it = ej.begin(); it != ej.end(); ++it)
                    if (!IsSkippedEntityKey(it.key())) ec.addedComponents.push_back(it.key());
            res.entities.push_back(std::move(ec));
            ++res.added;
            continue;
        }
        const json& oj = be[bit->second];
        ec.oldIndex = static_cast<int>(bit->second);
        ec.oldName = NameOf(oj);
        ec.renamed = ec.oldName != ec.name;
        ec.oldParent = ParentKeyOf(oj, b.keys);
        ec.newParent = ParentKeyOf(ej, a.keys);
        ec.parentChanged = ec.oldParent != ec.newParent;

        if (oj.is_object() && ej.is_object())
        {
            std::set<std::string> comps;
            for (auto it = oj.begin(); it != oj.end(); ++it) if (!IsSkippedEntityKey(it.key())) comps.insert(it.key());
            for (auto it = ej.begin(); it != ej.end(); ++it) if (!IsSkippedEntityKey(it.key())) comps.insert(it.key());
            for (const std::string& c : comps)
            {
                const auto ob = oj.find(c);
                const auto na = ej.find(c);
                const bool hasB = ob != oj.end(), hasA = na != ej.end();
                if (!hasB) { ec.addedComponents.push_back(c); continue; }
                if (!hasA) { ec.removedComponents.push_back(c); continue; }
                if (*ob == *na) continue;
                if (ob->is_object() && na->is_object())
                {
                    std::set<std::string> fs;
                    for (auto it = ob->begin(); it != ob->end(); ++it) fs.insert(it.key());
                    for (auto it = na->begin(); it != na->end(); ++it) fs.insert(it.key());
                    for (const std::string& f : fs)
                    {
                        const auto fb = ob->find(f);
                        const auto fa = na->find(f);
                        FieldChange fc;
                        fc.component = c;
                        fc.field = f;
                        fc.hasBefore = fb != ob->end();
                        fc.hasAfter = fa != na->end();
                        if (fc.hasBefore) fc.before = *fb;
                        if (fc.hasAfter) fc.after = *fa;
                        if (fc.hasBefore && fc.hasAfter && fc.before == fc.after) continue;
                        ec.fields.push_back(std::move(fc));
                    }
                }
                else
                {
                    FieldChange fc;
                    fc.component = c;
                    fc.before = *ob; fc.after = *na;
                    fc.hasBefore = fc.hasAfter = true;
                    ec.fields.push_back(std::move(fc));
                }
            }
        }
        if (!ec.renamed && !ec.parentChanged && ec.addedComponents.empty() && ec.removedComponents.empty() && ec.fields.empty())
            continue;
        ec.kind = EntityChangeKind::Modified;
        res.fieldChanges += ec.fields.size();
        res.entities.push_back(std::move(ec));
        ++res.modified;
    }

    // 旧版の順: 削除
    for (size_t i = 0; i < be.size(); ++i)
    {
        const std::string& key = b.keys[i];
        if (a.index.count(key)) continue;
        EntityChange ec;
        ec.kind = EntityChangeKind::Removed;
        ec.oldIndex = static_cast<int>(i);
        ec.name = NameOf(be[i]);
        ec.oldName = ec.name;
        if (!key.empty() && key[0] != '~') ec.guid = key;
        ec.oldParent = ParentKeyOf(be[i], b.keys);
        if (be[i].is_object())
            for (auto it = be[i].begin(); it != be[i].end(); ++it)
                if (!IsSkippedEntityKey(it.key())) ec.removedComponents.push_back(it.key());
        res.entities.push_back(std::move(ec));
        ++res.removed;
    }

    // ルート設定
    if (b.root.is_object() || a.root.is_object())
    {
        std::set<std::string> ks;
        if (b.root.is_object()) for (auto it = b.root.begin(); it != b.root.end(); ++it) if (!IsSkippedRootKey(it.key())) ks.insert(it.key());
        if (a.root.is_object()) for (auto it = a.root.begin(); it != a.root.end(); ++it) if (!IsSkippedRootKey(it.key())) ks.insert(it.key());
        for (const std::string& k : ks)
        {
            const json* vb = (b.root.is_object() && b.root.contains(k)) ? &b.root[k] : nullptr;
            const json* va = (a.root.is_object() && a.root.contains(k)) ? &a.root[k] : nullptr;
            if (vb && va && *vb == *va) continue;
            if (vb && va && vb->is_object() && va->is_object())
            {
                std::set<std::string> fs;
                for (auto it = vb->begin(); it != vb->end(); ++it) fs.insert(it.key());
                for (auto it = va->begin(); it != va->end(); ++it) fs.insert(it.key());
                for (const std::string& f : fs)
                {
                    const auto fb = vb->find(f);
                    const auto fa = va->find(f);
                    SettingChange sc;
                    sc.key = k; sc.field = f;
                    sc.hasBefore = fb != vb->end();
                    sc.hasAfter = fa != va->end();
                    if (sc.hasBefore) sc.before = *fb;
                    if (sc.hasAfter) sc.after = *fa;
                    if (sc.hasBefore && sc.hasAfter && sc.before == sc.after) continue;
                    res.settings.push_back(std::move(sc));
                }
            }
            else
            {
                SettingChange sc;
                sc.key = k;
                sc.hasBefore = vb != nullptr;
                sc.hasAfter = va != nullptr;
                if (vb) sc.before = *vb;
                if (va) sc.after = *va;
                res.settings.push_back(std::move(sc));
            }
        }
    }
    return res;
}

std::string DescribeValue(const json& v, size_t maxLen)
{
    std::string s = v.dump();
    // 文字数ではなくバイトで切るが、UTF-8 の途中では切らない
    if (s.size() > maxLen)
    {
        size_t cut = maxLen;
        while (cut > 0 && (static_cast<unsigned char>(s[cut]) & 0xC0) == 0x80) --cut;
        s = s.substr(0, cut) + "…";
    }
    return s;
}

json ToJson(const DiffResult& r)
{
    json out = json::object();
    json ents = json::array();
    for (const EntityChange& e : r.entities)
    {
        json ej = json::object();
        ej["kind"] = e.kind == EntityChangeKind::Added ? "added" : e.kind == EntityChangeKind::Removed ? "removed" : "modified";
        ej["guid"] = e.guid;
        ej["name"] = e.name;
        if (e.renamed) { ej["renamed"] = true; ej["oldName"] = e.oldName; }
        if (e.parentChanged) { ej["parentChanged"] = true; ej["oldParent"] = e.oldParent; ej["newParent"] = e.newParent; }
        if (!e.addedComponents.empty()) ej["addedComponents"] = e.addedComponents;
        if (!e.removedComponents.empty()) ej["removedComponents"] = e.removedComponents;
        if (!e.fields.empty())
        {
            json fs = json::array();
            for (const FieldChange& f : e.fields)
            {
                json fj = {{"component", f.component}, {"field", f.field}};
                if (f.hasBefore) fj["before"] = f.before;
                if (f.hasAfter) fj["after"] = f.after;
                fs.push_back(std::move(fj));
            }
            ej["fields"] = std::move(fs);
        }
        ents.push_back(std::move(ej));
    }
    out["entities"] = std::move(ents);
    json ss = json::array();
    for (const SettingChange& s : r.settings)
    {
        json sj = {{"key", s.key}, {"field", s.field}};
        if (s.hasBefore) sj["before"] = s.before;
        if (s.hasAfter) sj["after"] = s.after;
        ss.push_back(std::move(sj));
    }
    out["settings"] = std::move(ss);
    out["orderChanged"] = r.orderChanged;
    out["legacyMatching"] = r.legacyMatching;
    out["summary"] = {{"added", r.added}, {"removed", r.removed}, {"modified", r.modified}, {"fieldChanges", r.fieldChanges}};
    return out;
}

} // namespace dx12e::scenediff
