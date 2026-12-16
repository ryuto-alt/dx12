// verify_scene の静的な検査（core/mcp/McpVerifyScene.h）と dryRun の差分（core/mcp/McpSceneDiff.h）の単体テスト。GPU 不要。
#include "core/mcp/McpSceneDiff.h"
#include "core/mcp/McpVerifyScene.h"
#include "core/mcp/McpMeta.h"
#include "ecs/components/CameraComponent.h"
#include "ecs/components/Colliders.h"
#include "ecs/components/Lights.h"
#include "ecs/components/LuaScript.h"
#include "ecs/components/MeshRenderer.h"
#include "ecs/components/NameTag.h"
#include "ecs/components/RigidBody.h"
#include "ecs/components/Transform.h"

#include <cstdio>
#include <set>

using namespace dx12e;
using json = nlohmann::json;

namespace
{
int g_checks = 0, g_failures = 0;
#define CHECK(cond)                                                          \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(cond)) {                                                       \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            ++g_failures;                                                    \
        }                                                                    \
    } while (0)

entt::entity Make(entt::registry& reg, const char* name, float x = 0, float y = 0, float z = 0)
{
    const auto e = reg.create();
    reg.emplace<NameTag>(e).name = name;
    auto& t = reg.emplace<Transform>(e);
    t.position = {x, y, z};
    return e;
}

json Find(const json& result, const char* id)
{
    for (const auto& c : result["checks"]) if (c["id"] == id) return c;
    return json();
}

mcpverify::Options Opt(std::set<std::string> existing = {})
{
    mcpverify::Options o;
    o.assetExists = [existing](const std::string& p) { return existing.count(p) != 0; };
    return o;
}

void AddCamera(entt::registry& reg, bool active)
{
    const auto c = Make(reg, "Cam", 0, 2, -5);
    reg.emplace<CameraComponent>(c).isActive = active;
}
void AddGround(entt::registry& reg)
{
    const auto g = Make(reg, "Ground");
    reg.emplace<RigidBody>(g).motionType = MotionType::Static;
    reg.emplace<BoxCollider>(g).halfExtents = {20, 0.5f, 20};
}
entt::entity AddBox(entt::registry& reg, const char* name, float x, float y, float z)
{
    const auto b = Make(reg, name, x, y, z);
    reg.emplace<RigidBody>(b);
    reg.emplace<BoxCollider>(b);
    return b;
}
} // namespace

int main()
{
    // ---- 正常なシーン: 全部 pass ----
    {
        entt::registry reg;
        AddCamera(reg, true); AddGround(reg);
        AddBox(reg, "BoxA", 0, 3, 0);
        const auto m = Make(reg, "Mesh");
        reg.emplace<MeshRenderer>(m).modelPath = "models/a.glb";
        reg.emplace<LuaScript>(m).scriptPath = "scripts/a.lua";
        const json r = mcpverify::RunStatic(reg, Opt({"models/a.glb", "scripts/a.lua"}));
        CHECK(r["summary"]["ok"] == true);
        CHECK(r["summary"]["fail"] == 0);
        CHECK(r["checks"].size() == 4);
        for (const char* id : {"references", "lua_load", "physics", "camera"}) CHECK(Find(r, id)["status"] == "pass");
        CHECK(r["summary"]["fixFirst"].is_null());
    }
    // ---- 参照切れ（プリミティブは対象外）----
    {
        entt::registry reg;
        AddCamera(reg, true);
        const auto a = Make(reg, "Prim"); reg.emplace<MeshRenderer>(a).modelPath = "__primitive_box__";
        const auto b = Make(reg, "Gone"); reg.emplace<MeshRenderer>(b).modelPath = "models/missing.glb";
        const auto c = Make(reg, "Scr"); reg.emplace<LuaScript>(c).scriptPath = "scripts/none.lua";
        const json r = mcpverify::RunStatic(reg, Opt());
        const json ref = Find(r, "references");
        CHECK(ref["status"] == "fail");
        CHECK(ref["details"]["count"] == 2);
        CHECK(ref["details"]["broken"][0]["entity"] == "Gone");
        CHECK(!ref["fix"].get<std::string>().empty());
        CHECK(r["summary"]["fail"] == 1);
        CHECK(r["summary"]["fixFirst"]["id"] == "references");
    }
    // ---- assetExists が無ければ確認しない ----
    {
        entt::registry reg;
        const auto b = Make(reg, "Gone"); reg.emplace<MeshRenderer>(b).modelPath = "models/missing.glb";
        mcpverify::Options o;
        CHECK(mcpverify::CheckReferences(reg, o)["status"] == "pass");
    }
    // ---- Lua の読み込みエラー ----
    {
        entt::registry reg;
        const auto c = Make(reg, "Scr");
        auto& ls = reg.emplace<LuaScript>(c);
        ls.scriptPath = "scripts/bad.lua"; ls.loadError = true; ls.errorMessage = "unexpected symbol";
        const json r = mcpverify::CheckLua(reg);
        CHECK(r["status"] == "fail");
        CHECK(r["details"]["errors"][0]["message"] == "unexpected symbol");
    }
    // ---- 物理: 地面なし / スケール 0 / 重なり ----
    {
        entt::registry reg;
        AddBox(reg, "Falling", 0, 5, 0);
        const json p = mcpverify::CheckPhysics(reg, Opt());
        CHECK(p["status"] == "fail");
        CHECK(p["details"]["issues"][0]["code"] == "E_NO_GROUND");
    }
    {
        entt::registry reg;
        AddGround(reg);
        const auto b = AddBox(reg, "Flat", 0, 3, 0);
        reg.get<Transform>(b).scale = {1, 0, 1};
        const json p = mcpverify::CheckPhysics(reg, Opt());
        CHECK(p["status"] == "fail");
        CHECK(p["details"]["issues"][0]["code"] == "E_ZERO_SCALE");
    }
    {
        entt::registry reg;
        AddGround(reg);
        AddBox(reg, "A", 0, 3, 0);
        AddBox(reg, "B", 0.2f, 3.1f, 0);   // 重なる
        AddBox(reg, "C", 10, 3, 0);        // 離れている
        const json p = mcpverify::CheckPhysics(reg, Opt());
        CHECK(p["status"] == "warn");
        CHECK(p["details"]["count"] == 1);
        CHECK(p["details"]["issues"][0]["code"] == "E_INITIAL_OVERLAP");
    }
    {
        // 静的どうしは重なっても問題にしない / 親子も除外
        entt::registry reg;
        AddGround(reg);
        const auto a = AddBox(reg, "Parent", 0, 3, 0);
        const auto b = AddBox(reg, "Child", 0, 3, 0);
        reg.get<Transform>(b).parent = a;
        CHECK(mcpverify::CheckPhysics(reg, Opt())["status"] == "pass");
    }
    // ---- カメラ ----
    {
        entt::registry none; Make(none, "X");
        CHECK(mcpverify::CheckCamera(none)["status"] == "fail");
        entt::registry off; AddCamera(off, false);
        CHECK(mcpverify::CheckCamera(off)["status"] == "warn");
        entt::registry on; AddCamera(on, true);
        CHECK(mcpverify::CheckCamera(on)["status"] == "pass");
        // warn だけなら summary.ok は true で、fixFirst に warn が出る
        const json r = mcpverify::RunStatic(off, Opt());
        CHECK(r["summary"]["ok"] == true && r["summary"]["warn"] == 1 && r["summary"]["fixFirst"]["id"] == "camera");
    }
    // ---- dryRun の差分: 同じシーンなら空、値の変更・生成・削除を拾う ----
    {
        entt::registry reg;
        const auto a = Make(reg, "A", 1, 2, 3);
        const auto b = Make(reg, "B");
        const auto s0 = mcpdiff::Capture(reg);
        const json same = mcpdiff::Diff(s0, mcpdiff::Capture(reg));
        CHECK(same["changes"].empty() && same["created"].empty() && same["deleted"].empty());

        reg.get<Transform>(a).position.x = 9.0f;
        reg.get<NameTag>(b).name = "B2";
        const auto c = Make(reg, "C");
        const json d = mcpdiff::Diff(s0, mcpdiff::Capture(reg));
        bool sawPos = false, sawName = false;
        for (const auto& ch : d["changes"])
        {
            if (ch["entity"] == "A" && ch["component"] == "Transform") sawPos = true;
            if (ch["component"] == "Entity" && ch["field"] == "name" && ch["before"] == "B" && ch["after"] == "B2") sawName = true;
        }
        CHECK(sawPos);
        CHECK(sawName);
        CHECK(d["created"].size() == 1 && d["created"][0]["name"] == "C");
        (void)c;

        const auto s1 = mcpdiff::Capture(reg);
        reg.destroy(a);
        const json d2 = mcpdiff::Diff(s1, mcpdiff::Capture(reg));
        CHECK(d2["deleted"].size() == 1 && d2["deleted"][0]["name"] == "A");
    }
    // ---- 部品ごとに Capture が落ちないこと（metafield で読めない型の項目は飛ばす）----
    {
        auto one = [&](const char* label, auto emplaceFn)
        {
            entt::registry reg;
            const auto e = Make(reg, label);
            emplaceFn(reg, e);
            std::printf("capture %s\n", label);
            std::fflush(stdout);
            const auto s = mcpdiff::Capture(reg);
            CHECK(s.size() == 1);
        };
        one("RigidBody", [](entt::registry& r, entt::entity e) { r.emplace<RigidBody>(e); });
        one("BoxCollider", [](entt::registry& r, entt::entity e) { r.emplace<BoxCollider>(e); });
        one("SphereCollider", [](entt::registry& r, entt::entity e) { r.emplace<SphereCollider>(e); });
        one("CapsuleCollider", [](entt::registry& r, entt::entity e) { r.emplace<CapsuleCollider>(e); });
        one("CameraComponent", [](entt::registry& r, entt::entity e) { r.emplace<CameraComponent>(e); });
        one("DirectionalLight", [](entt::registry& r, entt::entity e) { r.emplace<DirectionalLight>(e); });
        one("PointLight", [](entt::registry& r, entt::entity e) { r.emplace<PointLight>(e); });
        one("SpotLight", [](entt::registry& r, entt::entity e) { r.emplace<SpotLight>(e); });
        one("MeshRenderer", [](entt::registry& r, entt::entity e) { r.emplace<MeshRenderer>(e); });
        one("LuaScript", [](entt::registry& r, entt::entity e) { r.emplace<LuaScript>(e); });
    }
    // ---- preview 表からの差分の形 ----
    {
        const json pv = {{"targets", json::array({
            {{"kind", "entity"}, {"exists", false}, {"wouldCreate", true}, {"type", "box"}, {"name", "N"}},
        })}};
        const json d = mcpdiff::DiffFromPreview("create_entity", pv);
        CHECK(d["created"].size() == 1 && d["changes"].empty() && d["deleted"].empty());
        const json pv2 = {{"targets", json::array({{{"kind", "entity"}, {"exists", true}, {"id", 4}, {"name", "T"},
                          {"changes", json::array({{{"field", "position"}, {"from", json::array({0, 0, 0})}, {"to", json::array({1, 0, 0})}}})}}})}};
        const json d2 = mcpdiff::DiffFromPreview("set_transform", pv2);
        CHECK(d2["changes"].size() == 1 && d2["changes"][0]["component"] == "Transform" && d2["changes"][0]["after"][0] == 1);
        const json d3 = mcpdiff::DiffFromPreview("delete_entity", pv2);
        CHECK(d3["deleted"].size() == 1);
    }
    // ---- メタの語彙 ----
    {
        CHECK(McpDryRunValid("rollback"));
        McpMeta m;
        McpApplySafetyFlags("set_color", m);
        CHECK(m.dryRun == "rollback");
        McpMeta m2;
        McpApplySafetyFlags("set_transform", m2);
        CHECK(m2.dryRun == "preview");   // preview 表にもある method は preview のまま（ディスパッチャは rollback を優先）
        CHECK(McpNameIn(McpRollbackMethods(), "set_transform"));
    }

    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
