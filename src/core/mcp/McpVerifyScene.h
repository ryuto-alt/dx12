#pragma once
// verify_scene（V1）の静的な検査。Application に依存しない純ロジック（tests/mcp_verify_test.cpp が直接叩く）。
//   参照切れ / Lua の読み込み / 物理（地面なし・初期の重なり・スケール 0）/ カメラ。
//   Lua の実行時エラー・到達性・見た目は TS 側（tools/mcp-server/toolset/verifyScene.ts）が足す。
// 各項目は {id, status: pass|warn|fail, message, fix, details?}。

#include <algorithm>
#include <cmath>
#include <functional>
#include <string>
#include <vector>

#include <entt/entt.hpp>
#include <nlohmann/json.hpp>

#include "ecs/components/AudioSource.h"
#include "ecs/components/CameraComponent.h"
#include "ecs/components/Colliders.h"
#include "ecs/components/LuaScript.h"
#include "ecs/components/MeshRenderer.h"
#include "ecs/components/NameTag.h"
#include "ecs/components/PrefabLink.h"
#include "ecs/components/RigidBody.h"
#include "ecs/components/Terrain.h"
#include "ecs/components/Transform.h"

namespace dx12e::mcpverify
{

using json = nlohmann::json;

struct Options
{
    // assets 相対パスが実在するか。無ければ参照切れ検査は「確認できない」で pass にする。
    std::function<bool(const std::string&)> assetExists;
    // エンティティのワールド AABB（無ければ Collider とローカル Transform から概算）。
    std::function<bool(const entt::registry&, entt::entity, float mn[3], float mx[3])> aabbOf;
    size_t maxListed = 20;   // 1 項目に並べる最大件数
};

inline std::string NameOf(const entt::registry& reg, entt::entity e)
{
    const auto* n = reg.try_get<NameTag>(e);
    return n && !n->name.empty() ? n->name : "entity#" + std::to_string(static_cast<unsigned>(entt::to_integral(e)));
}

inline json Item(const char* id, const char* status, const std::string& message, const std::string& fix = {}, json details = nullptr)
{
    json j = {{"id", id}, {"status", status}, {"message", message}};
    if (!fix.empty()) j["fix"] = fix;
    if (!details.is_null()) j["details"] = std::move(details);
    return j;
}

inline bool IsPrimitivePath(const std::string& p) { return p.rfind("__primitive_", 0) == 0; }

// ---- 参照切れ ----
inline json CheckReferences(entt::registry& reg, const Options& opt)
{
    if (!opt.assetExists) return Item("references", "pass", "参照の実在は確認していない（ファイルの照会なし）");
    json broken = json::array();
    size_t total = 0;
    auto test = [&](entt::entity e, const char* kind, const std::string& path)
    {
        if (path.empty() || IsPrimitivePath(path)) return;
        if (opt.assetExists(path)) return;
        ++total;
        if (broken.size() < opt.maxListed) broken.push_back({{"entity", NameOf(reg, e)}, {"kind", kind}, {"path", path}});
    };
    for (auto e : reg.view<MeshRenderer>())
    {
        const auto& mr = reg.get<MeshRenderer>(e);
        test(e, "mesh", mr.modelPath);
        test(e, "shader", mr.shaderPath);
    }
    for (auto e : reg.view<LuaScript>()) test(e, "script", reg.get<LuaScript>(e).scriptPath);
    for (auto e : reg.view<PrefabLink>()) test(e, "prefab", reg.get<PrefabLink>(e).sourcePath);
    for (auto e : reg.view<AudioSource>()) test(e, "audio", reg.get<AudioSource>(e).clipPath);
    if (total == 0) return Item("references", "pass", "メッシュ・スクリプト・プレハブ・音の参照はすべて実在する");
    return Item("references", "fail", std::to_string(total) + " 件の参照が見つからない",
                "details の path を assets に置くか、参照を直す（dx12_set_component / dx12_attach_lua_component）。マテリアル・テクスチャは dx12_validate_scene が見る",
                {{"count", total}, {"broken", std::move(broken)}});
}

// ---- Lua の読み込み（静的）: 読み込みに失敗した状態が残っている部品 ----
inline json CheckLua(entt::registry& reg)
{
    json bad = json::array();
    size_t total = 0, scripts = 0;
    for (auto e : reg.view<LuaScript>())
    {
        ++scripts;
        const auto& ls = reg.get<LuaScript>(e);
        if (!ls.loadError) continue;
        ++total;
        if (bad.size() < 20) bad.push_back({{"entity", NameOf(reg, e)}, {"script", ls.scriptPath}, {"message", ls.errorMessage}});
    }
    if (total == 0) return Item("lua_load", "pass", std::to_string(scripts) + " 個のスクリプト部品に読み込みエラーなし");
    return Item("lua_load", "fail", std::to_string(total) + " 個のスクリプト部品が読み込みエラー",
                "message の行を直して dx12_reload_scripts。構文は dx12_get_script_errors で file / line を見る",
                {{"count", total}, {"errors", std::move(bad)}});
}

namespace detail
{
inline bool ColliderAabb(const entt::registry& reg, entt::entity e, float mn[3], float mx[3])
{
    const auto* tr = reg.try_get<Transform>(e);
    if (!tr) return false;
    float h[3] = {0, 0, 0}, off[3] = {0, 0, 0};
    if (const auto* b = reg.try_get<BoxCollider>(e))
    {
        h[0] = b->halfExtents.x * std::fabs(tr->scale.x); h[1] = b->halfExtents.y * std::fabs(tr->scale.y); h[2] = b->halfExtents.z * std::fabs(tr->scale.z);
        off[0] = b->offset.x; off[1] = b->offset.y; off[2] = b->offset.z;
    }
    else if (const auto* s = reg.try_get<SphereCollider>(e))
    {
        const float m = (std::max)({std::fabs(tr->scale.x), std::fabs(tr->scale.y), std::fabs(tr->scale.z)});
        h[0] = h[1] = h[2] = s->radius * m;
        off[0] = s->offset.x; off[1] = s->offset.y; off[2] = s->offset.z;
    }
    else if (const auto* c = reg.try_get<CapsuleCollider>(e))
    {
        const float m = (std::max)(std::fabs(tr->scale.x), std::fabs(tr->scale.z));
        h[0] = h[2] = c->radius * m;
        h[1] = (c->halfHeight + c->radius) * std::fabs(tr->scale.y);
        off[0] = c->offset.x; off[1] = c->offset.y; off[2] = c->offset.z;
    }
    else return false;
    const float p[3] = {tr->position.x + off[0], tr->position.y + off[1], tr->position.z + off[2]};
    for (int i = 0; i < 3; ++i) { mn[i] = p[i] - h[i]; mx[i] = p[i] + h[i]; }
    return true;
}
} // namespace detail

// ---- 物理 ----
inline json CheckPhysics(entt::registry& reg, const Options& opt)
{
    json issues = json::array();
    size_t nIssues = 0;
    auto add = [&](const char* code, const std::string& entity, const std::string& msg)
    {
        ++nIssues;
        if (issues.size() < opt.maxListed) issues.push_back({{"code", code}, {"entity", entity}, {"message", msg}});
    };
    size_t dynamic = 0, ground = 0;
    std::vector<entt::entity> bodies;
    for (auto e : reg.view<RigidBody>())
    {
        const auto& rb = reg.get<RigidBody>(e);
        if (rb.motionType == MotionType::Static) ++ground; else bodies.push_back(e);
        if (rb.motionType == MotionType::Dynamic) ++dynamic;
        if (const auto* tr = reg.try_get<Transform>(e))
            if (std::fabs(tr->scale.x) < 1e-6f || std::fabs(tr->scale.y) < 1e-6f || std::fabs(tr->scale.z) < 1e-6f)
                add("E_ZERO_SCALE", NameOf(reg, e), "RigidBody のスケールが 0（形状が作れない）");
    }
    for (auto e : reg.view<Terrain>()) { (void)e; ++ground; }
    // 剛体を持たないコライダーも静的な地形として数える
    for (auto e : reg.view<BoxCollider>()) if (!reg.all_of<RigidBody>(e)) ++ground;
    for (auto e : reg.view<MeshCollider>()) if (!reg.all_of<RigidBody>(e)) ++ground;
    if (dynamic > 0 && ground == 0)
        add("E_NO_GROUND", "", "動く剛体が " + std::to_string(dynamic) + " 個あるが、地面（静的な剛体・コライダー・地形）が無い。落ち続ける");

    // 初期位置の重なり（動く剛体どうし / 動く剛体と静的な剛体）
    auto aabb = [&](entt::entity e, float mn[3], float mx[3])
    {
        if (opt.aabbOf && opt.aabbOf(reg, e, mn, mx)) return true;
        return detail::ColliderAabb(reg, e, mn, mx);
    };
    std::vector<entt::entity> all;
    for (auto e : reg.view<RigidBody>()) all.push_back(e);
    for (size_t i = 0; i < all.size(); ++i)
    {
        const auto& a = reg.get<RigidBody>(all[i]);
        float amn[3], amx[3];
        if (!aabb(all[i], amn, amx)) continue;
        for (size_t j = i + 1; j < all.size(); ++j)
        {
            const auto& b = reg.get<RigidBody>(all[j]);
            if (a.motionType != MotionType::Dynamic && b.motionType != MotionType::Dynamic) continue;
            float bmn[3], bmx[3];
            if (!aabb(all[j], bmn, bmx)) continue;
            // 親子は重なって当然（複合形状）
            if (reg.all_of<Transform>(all[i]) && reg.all_of<Transform>(all[j])
                && (reg.get<Transform>(all[i]).parent == all[j] || reg.get<Transform>(all[j]).parent == all[i])) continue;
            bool overlap = true;
            for (int k = 0; k < 3; ++k)
                if ((std::min)(amx[k], bmx[k]) - (std::max)(amn[k], bmn[k]) <= 0.05f) overlap = false;
            if (overlap)
                add("E_INITIAL_OVERLAP", NameOf(reg, all[i]), NameOf(reg, all[i]) + " と " + NameOf(reg, all[j]) + " が初期位置で重なっている（Play で弾き飛ぶ）");
        }
    }
    if (nIssues == 0) return Item("physics", "pass", "剛体 " + std::to_string(all.size()) + " 個: 地面・スケール・初期の重なりに問題なし");
    const bool anyFail = std::any_of(issues.begin(), issues.end(), [](const json& i)
        { const std::string c = i["code"].get<std::string>(); return c == "E_ZERO_SCALE" || c == "E_NO_GROUND"; });
    return Item("physics", anyFail ? "fail" : "warn", std::to_string(nIssues) + " 件の物理の問題",
                "地面は dx12_create_entity(type:\"plane\") に静的な RigidBody、重なりは dx12_set_transform で離す、スケール 0 は dx12_set_transform で直す",
                {{"count", nIssues}, {"issues", std::move(issues)}});
}

// ---- カメラ ----
inline json CheckCamera(entt::registry& reg)
{
    size_t n = 0, active = 0;
    for (auto e : reg.view<CameraComponent>()) { ++n; if (reg.get<CameraComponent>(e).isActive) ++active; }
    if (n == 0)
        return Item("camera", "fail", "ゲームカメラ（CameraComponent）が無い。Play しても何も映らない",
                    "dx12_create_entity(type:\"camera\") で作る");
    if (active == 0)
        return Item("camera", "warn", "カメラはあるが、有効（isActive）なものが無い", "dx12_set_component で CameraComponent.isActive を true にする");
    return Item("camera", "pass", "有効なカメラが " + std::to_string(active) + " 個ある");
}

// ---- まとめ: summary（fail 件数と、最初に直すべき 1 件）----
inline json Summarize(const json& items)
{
    int fail = 0, warn = 0, pass = 0;
    json first = nullptr;
    for (const auto& i : items)
    {
        const std::string s = i.value("status", std::string());
        if (s == "fail") { ++fail; if (first.is_null()) first = {{"id", i["id"]}, {"message", i["message"]}, {"fix", i.value("fix", std::string())}}; }
        else if (s == "warn") ++warn;
        else if (s == "pass") ++pass;
    }
    if (first.is_null())
        for (const auto& i : items)
            if (i.value("status", std::string()) == "warn") { first = {{"id", i["id"]}, {"message", i["message"]}, {"fix", i.value("fix", std::string())}}; break; }
    return {{"ok", fail == 0}, {"fail", fail}, {"warn", warn}, {"pass", pass}, {"fixFirst", first}};
}

inline json RunStatic(entt::registry& reg, const Options& opt)
{
    json items = json::array();
    items.push_back(CheckReferences(reg, opt));
    items.push_back(CheckLua(reg));
    items.push_back(CheckPhysics(reg, opt));
    items.push_back(CheckCamera(reg));
    return {{"summary", Summarize(items)}, {"checks", std::move(items)}};
}

} // namespace dx12e::mcpverify
