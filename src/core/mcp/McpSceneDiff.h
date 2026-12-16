#pragma once
// MCP の dryRun 差分（V2）: シーンの部品の値を前後で撮って、{changes, created, deleted} の同じ形へまとめる。
//   ・撮るのは metafield（ecs/MetaFields.h）で読める部品の項目 + 疑似部品 "Entity"（name / parent）。
//   ・dispatcher（ApplicationMcp.cpp）が「トランザクションを開く → 実行 → 前後を撮る → ロールバック」の共通の入口で使う。
//   ・Application に依存しない（tests/mcp_verify_test.cpp が直接叩く）。

#include <cstdint>
#include <map>
#include <string>

#include <entt/entt.hpp>
#include <nlohmann/json.hpp>

#include "ecs/MetaFields.h"
#include "ecs/components/NameTag.h"
#include "ecs/components/Transform.h"

namespace dx12e::mcpdiff
{

struct EntitySnap
{
    std::string name;
    std::map<std::string, nlohmann::json> fields;   // "Comp.field" -> 値（疑似部品は "Entity.name" など）
};
using Snapshot = std::map<std::uint32_t, EntitySnap>;

inline Snapshot Capture(entt::registry& reg)
{
    Snapshot snap;
    const std::vector<std::string> comps = metafield::ComponentNames();
    for (auto e : reg.view<Transform>())
    {
        EntitySnap es;
        if (const auto* n = reg.try_get<NameTag>(e)) es.name = n->name;
        es.fields["Entity.name"] = es.name;
        const entt::entity parent = reg.get<Transform>(e).parent;
        if (parent != entt::null && reg.valid(parent))
        {
            const auto* pn = reg.try_get<NameTag>(parent);
            es.fields["Entity.parent"] = pn ? pn->name : std::string();
        }
        else es.fields["Entity.parent"] = nullptr;
        for (const std::string& comp : comps)
        {
            if (!metafield::Has(reg, e, comp)) continue;
            for (const std::string& f : metafield::Fields(reg, e, comp))
            {
                nlohmann::json v;
                if (metafield::Read(reg, e, comp, f, v)) es.fields[comp + "." + f] = std::move(v);
            }
        }
        snap.emplace(static_cast<std::uint32_t>(entt::to_integral(e)), std::move(es));
    }
    return snap;
}

// 前後の差。{changes:[{entity, id, component, field, before, after}], created:[{id, name}], deleted:[{id, name}]}
inline nlohmann::json Diff(const Snapshot& before, const Snapshot& after)
{
    using json = nlohmann::json;
    json changes = json::array(), created = json::array(), deleted = json::array();
    for (const auto& [id, b] : before)
    {
        const auto it = after.find(id);
        if (it == after.end()) { deleted.push_back({{"id", id}, {"name", b.name}}); continue; }
        const EntitySnap& a = it->second;
        for (const auto& [key, bv] : b.fields)
        {
            const auto av = a.fields.find(key);
            if (av != a.fields.end() && av->second == bv) continue;
            const size_t dot = key.find('.');
            changes.push_back({{"entity", a.name}, {"id", id}, {"component", key.substr(0, dot)}, {"field", key.substr(dot + 1)},
                               {"before", bv}, {"after", av == a.fields.end() ? json(nullptr) : av->second}});
        }
        for (const auto& [key, av] : a.fields)
        {
            if (b.fields.count(key)) continue;
            const size_t dot = key.find('.');
            changes.push_back({{"entity", a.name}, {"id", id}, {"component", key.substr(0, dot)}, {"field", key.substr(dot + 1)},
                               {"before", nullptr}, {"after", av}});
        }
    }
    for (const auto& [id, a] : after)
        if (!before.count(id)) created.push_back({{"id", id}, {"name", a.name}});
    return {{"changes", std::move(changes)}, {"created", std::move(created)}, {"deleted", std::move(deleted)}};
}

// preview 表（既存の dryRun プレビュー）の戻りから、同じ形の差分を組み立てる（ロールバックできない method 用）。
inline nlohmann::json DiffFromPreview(const std::string& method, const nlohmann::json& preview)
{
    using json = nlohmann::json;
    json changes = json::array(), created = json::array(), deleted = json::array();
    if (preview.is_object() && preview.contains("targets") && preview["targets"].is_array())
    {
        for (const auto& t : preview["targets"])
        {
            if (!t.is_object()) continue;
            const std::string name = t.value("name", std::string());
            if (t.value("wouldCreate", false)) { created.push_back({{"name", name}, {"type", t.value("type", std::string())}}); continue; }
            if (method == "delete_entity" && t.value("exists", false)) { deleted.push_back({{"id", t.value("id", 0)}, {"name", name}}); continue; }
            if (t.contains("changes") && t["changes"].is_array())
                for (const auto& c : t["changes"])
                    changes.push_back({{"entity", name}, {"id", t.value("id", 0)}, {"component", c.value("component", std::string("Transform"))},
                                       {"field", c.value("field", std::string())},
                                       {"before", c.contains("from") ? c["from"] : json(nullptr)},
                                       {"after", c.contains("to") ? c["to"] : json(nullptr)}});
        }
    }
    return {{"changes", std::move(changes)}, {"created", std::move(created)}, {"deleted", std::move(deleted)}};
}

} // namespace dx12e::mcpdiff
