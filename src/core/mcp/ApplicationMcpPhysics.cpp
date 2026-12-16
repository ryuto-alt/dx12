// ===========================================================================
// MCP: 物理のレイヤーと空間クエリ（レーン P）
//   physics_query     … ray / ray_all / sphere / capsule / box / overlap_box / overlap_sphere を 1 本にまとめた読み取り。
//                       mask（当たる相手のレイヤー）と ignore を受ける。★Play 中だけ意味のある結果（Editor 中はボディが無い）
//   physics_layers    … プロジェクトのレイヤー名と衝突行列の get / set（assets/physics_layers.json）。dryRun 対応
//   set_entity_layer  … エンティティの物理レイヤーを設定（RigidBody / CharacterController）。Undo 可・dryRun 対応
// 型・Lua・ドキュメントの正は docs/SCRIPTING.md「物理のレイヤーとキャスト」。
// ===========================================================================
#include <charconv>
#include <system_error>

#include "core/ApplicationInternal.h"
#include "core/mcp/McpRegistrar.h"
#include "core/mcp/McpManifestBuild.h"
#include "ecs/components/CharacterController.h"
#include "ecs/components/NameTag.h"
#include "ecs/components/RigidBody.h"
#include "physics/PhysicsLayersIo.h"

namespace dx12e
{
using namespace appdetail;
using namespace mcpdata;   // P(...)

namespace
{
using nlohmann::json;

json LayersJson(const physlayers::LayerTable& t)
{
    json names = json::array();
    for (int i = 0; i < physlayers::kLayerCount; ++i) names.push_back(t.Name(i));
    json off = json::array();   // 衝突しない組（a <= b）
    for (int a = 0; a < physlayers::kLayerCount; ++a)
        for (int b = a; b < physlayers::kLayerCount; ++b)
            if (!t.Collides(a, b)) off.push_back(json::array({a, b}));
    return json{{"count", physlayers::kLayerCount}, {"names", names}, {"noCollide", off},
                {"isDefault", t.IsDefault()}, {"file", "assets/physics_layers.json"}};
}

// 層の指定（番号 / 名前 / "Layer 7"）→ 番号。見つからなければ throw。
int LayerFromJson(const json& v, const char* what)
{
    const physlayers::LayerTable& t = physlayers::Project();
    int i = -1;
    if (v.is_number_integer()) { i = v.get<int>(); if (!physlayers::ValidLayer(i)) i = -1; }
    else if (v.is_string()) i = t.FindOrIndex(v.get<std::string>());
    if (i >= 0) return i;
    std::vector<std::string> names;
    for (int k = 0; k < physlayers::kLayerCount; ++k) if (!t.Name(k).empty()) names.push_back(t.Name(k));
    throw McpError(McpErr::InvalidParam, std::string(what) + ": レイヤーが見つかりません",
                   "0〜31 の番号か、physics_layers で見られる名前を渡す", names);
}

// mask（数 = ビット列 / 名前 / 番号か名前の配列）→ ビット列
uint32_t MaskFromJson(const json& v)
{
    const physlayers::LayerTable& t = physlayers::Project();
    if (v.is_number_integer()) return static_cast<uint32_t>(v.get<int64_t>() & 0xFFFFFFFFll);
    if (v.is_string()) return physlayers::LayerBit(LayerFromJson(v, "mask"));
    if (v.is_array())
    {
        uint32_t m = 0;
        for (const auto& e : v) m |= physlayers::LayerBit(LayerFromJson(e, "mask"));
        return m;
    }
    (void)t;
    throw McpError(McpErr::InvalidParam, "mask は数（ビット列）・名前・配列", "例: mask:[\"Enemy\",\"Default\"] / mask:4294967263");
}

bool Vec3FromJson(const json& j, const char* key, DirectX::XMFLOAT3& out, bool required)
{
    if (!j.contains(key))
    {
        if (required) throw McpError(McpErr::InvalidParam, std::string(key) + " が要ります", std::string("例: ") + key + ":[0, 1, 0]");
        return false;
    }
    const json& a = j[key];
    if (!a.is_array() || a.size() != 3 || !a[0].is_number() || !a[1].is_number() || !a[2].is_number())
        throw McpError(McpErr::InvalidParam, std::string(key) + " は [x,y,z]", std::string("例: ") + key + ":[0, 1, 0]");
    out = { a[0].get<float>(), a[1].get<float>(), a[2].get<float>() };
    return true;
}

json HitJson(entt::registry& reg, const PhysicsSystem& ps, const RaycastHit& h)
{
    json r{{"hit", h.hit}};
    if (!h.hit) return r;
    r["distance"] = h.distance;
    r["fraction"] = h.fraction;
    r["point"]    = {h.point.x, h.point.y, h.point.z};
    r["normal"]   = {h.normal.x, h.normal.y, h.normal.z};
    if (h.layer >= 0)
    {
        r["layer"] = h.layer;
        const std::string& n = physlayers::Project().Name(h.layer);
        if (!n.empty()) r["layerName"] = n;
    }
    if (h.instanceIndex != 0xFFFFFFFFu) r["instanceIndex"] = h.instanceIndex;
    const entt::entity ent = h.entity != entt::null ? h.entity : ps.EntityForBody(h.bodyId);
    if (h.entity != entt::null && h.bodyId == 0xFFFFFFFFu) r["character"] = true;
    if (ent != entt::null && reg.valid(ent))
    {
        r["entityId"] = static_cast<u32>(ent);
        if (reg.all_of<NameTag>(ent)) r["name"] = reg.get<NameTag>(ent).name;
    }
    return r;
}
} // namespace

void McpRegistrar::RegisterPhysics(Application& app, McpContext& ctx)
{
    // ---------------------------------------------------------------- physics_query
    {
        McpMeta m;
        m.summary  = "物理の空間クエリ 1 本。op=ray（最初の 1 件）/ ray_all（貫く全部を距離順）/ sphere / capsule / box（形状を dir へ動かして最初に当たる相手。all:true で全部）/ "
                     "overlap_box / overlap_sphere。mask（当たる相手のレイヤー。名前の配列 / ビット列。既定は IgnoreRaycast 以外の全部）と ignore（除外するエンティティ）を受ける。"
                     "★Play 中だけ意味のある結果。返り値 {hit, entityId, name, point, normal, distance, fraction, layer, layerName}";
        m.keywords = "physics query raycast spherecast capsulecast boxcast overlap layer mask レイキャスト 形状キャスト スイープ レイヤー 当たり判定 視線 弾";
        m.category = "physics"; m.group = "physics"; m.target = "physics_query";
        m.effect = McpEffect::Read; m.mode = "any"; m.timeoutMs = 10000; m.idempotent = true;
        m.params = {
            P("op", "enum", true, "ray|ray_all|sphere|capsule|box|overlap_box|overlap_sphere", nullptr, nullptr, nullptr, "クエリの種類"),
            P("origin", "vec3", false, nullptr, nullptr, nullptr, nullptr, "ray / ray_all / sphere: 始点 [x,y,z]"),
            P("direction", "vec3", false, nullptr, nullptr, nullptr, nullptr, "ray / ray_all / キャスト: 方向（正規化は不要）"),
            P("maxDistance", "number", false, nullptr, "0", nullptr, "1000", "ray / キャスト: 最大距離"),
            P("radius", "number", false, nullptr, "0", nullptr, "0.5", "sphere / capsule / overlap_sphere: 半径"),
            P("p0", "vec3", false, nullptr, nullptr, nullptr, nullptr, "capsule: 一方の端（球の中心）"),
            P("p1", "vec3", false, nullptr, nullptr, nullptr, nullptr, "capsule: もう一方の端（球の中心）"),
            P("center", "vec3", false, nullptr, nullptr, nullptr, nullptr, "box / overlap_box / overlap_sphere: 中心"),
            P("halfExtents", "vec3", false, nullptr, nullptr, nullptr, nullptr, "box / overlap_box: 半分の大きさ"),
            P("rotation", "vec3", false, nullptr, nullptr, nullptr, nullptr, "box: 回転（Transform.rotation と同じ度のオイラー。省略 = 無回転）"),
            P("mask", "any", false, nullptr, nullptr, nullptr, nullptr, "当たる相手のレイヤー。名前 / 番号の配列（例 [\"Enemy\",\"Default\"]）か、ビット列の数。省略 = IgnoreRaycast 以外の全部"),
            P("ignore", "array", false, nullptr, nullptr, nullptr, nullptr, "除外するエンティティ（entity id か名前の配列）"),
            P("all", "bool", false, nullptr, nullptr, nullptr, "false", "sphere / capsule / box: 当たった全部を距離順で返す"),
            P("maxResults", "int", false, nullptr, "1", "256", "32", "ray_all / all:true / overlap: 最大件数"),
            P("triggers", "bool", false, nullptr, nullptr, nullptr, "false", "予約（Trigger 部品は物理体を持たないので効果なし）"),
        };
        m.next = {{"physics_layers", "mask に使うレイヤー名を確かめる"}, {"get_physics_state", "エンティティの速度・接地・レイヤー"}};
        m.examples = {{"{\"op\":\"ray\",\"origin\":[0,2,0],\"direction\":[0,-1,0],\"mask\":[\"Default\"]}", "Default だけに当たるレイ"},
                      {"{\"op\":\"sphere\",\"origin\":[0,1,0],\"radius\":0.3,\"direction\":[0,0,1],\"maxDistance\":5}", "半径 0.3 の球を前へ 5m 動かして最初に当たる相手"}};
        app.McpDefine("physics_query", McpMeta(m), MCP_REG_HANDLER
            {
                const std::string op = params.value("op", std::string());
                auto& reg = app.m_scene->GetRegistry();
                PhysicsQuery q;
                if (params.contains("mask") && !params["mask"].is_null()) q.mask = MaskFromJson(params["mask"]);
                if (params.contains("ignore") && !params["ignore"].is_null())
                {
                    if (!params["ignore"].is_array())
                        throw McpError(McpErr::InvalidParam, "ignore は配列（entity id か名前）", "例: ignore:[\"Player\"]");
                    for (const auto& t : params["ignore"])
                    {
                        entt::entity found = entt::null;
                        if (t.is_number_integer())
                        {
                            const entt::entity e = static_cast<entt::entity>(t.get<u32>());
                            if (reg.valid(e)) found = e;
                        }
                        else if (t.is_string())
                        {
                            const std::string nm = t.get<std::string>();
                            for (auto ne : reg.view<NameTag>())
                                if (reg.get<NameTag>(ne).name == nm) { found = ne; break; }
                        }
                        else throw McpError(McpErr::InvalidParam, "ignore の要素は entity id か名前", "数値か文字列だけを入れる");
                        if (found == entt::null)
                            throw McpError(McpErr::InvalidParam, "ignore のエンティティが見つかりません: " + t.dump(), "dx12_list_entities で id か名前を確かめる");
                        q.ignore.push_back(found);
                    }
                }
                q.triggers = params.value("triggers", false);
                const float maxDist = params.value("maxDistance", 1000.0f);
                const size_t cap = static_cast<size_t>(McpIntParam(params, "maxResults", 32, 1, 256));
                const bool all = params.value("all", false);
                DirectX::XMFLOAT3 dir{}, origin{};

                auto many = [&](const std::vector<RaycastHit>& v) {
                    json arr = json::array();
                    for (const auto& h : v) arr.push_back(HitJson(reg, *app.m_physicsSystem, h));
                    return json{{"hits", arr}, {"count", arr.size()}};
                };

                json result;
                if (op == "ray" || op == "ray_all")
                {
                    Vec3FromJson(params, "origin", origin, true);
                    Vec3FromJson(params, "direction", dir, true);
                    if (op == "ray") result = HitJson(reg, *app.m_physicsSystem, app.m_physicsSystem->Raycast(origin, dir, maxDist, q));
                    else             result = many(app.m_physicsSystem->RaycastAll(origin, dir, maxDist, q, cap));
                }
                else if (op == "sphere" || op == "capsule" || op == "box")
                {
                    Vec3FromJson(params, "direction", dir, true);
                    CastShape cs;
                    if (op == "sphere")
                    {
                        cs.kind = CastShape::Kind::Sphere;
                        Vec3FromJson(params, "origin", cs.a, true);
                        cs.radius = params.value("radius", 0.5f);
                    }
                    else if (op == "capsule")
                    {
                        cs.kind = CastShape::Kind::Capsule;
                        Vec3FromJson(params, "p0", cs.a, true);
                        Vec3FromJson(params, "p1", cs.b, true);
                        cs.radius = params.value("radius", 0.5f);
                    }
                    else
                    {
                        cs.kind = CastShape::Kind::Box;
                        Vec3FromJson(params, "center", cs.a, true);
                        Vec3FromJson(params, "halfExtents", cs.b, true);
                        DirectX::XMFLOAT3 rot{};
                        if (Vec3FromJson(params, "rotation", rot, false))
                            DirectX::XMStoreFloat4(&cs.rotation, DirectX::XMQuaternionRotationRollPitchYaw(
                                DirectX::XMConvertToRadians(rot.x), DirectX::XMConvertToRadians(rot.y), DirectX::XMConvertToRadians(rot.z)));
                    }
                    if (all) result = many(app.m_physicsSystem->ShapeCastAll(cs, dir, maxDist, q, cap));
                    else     result = HitJson(reg, *app.m_physicsSystem, app.m_physicsSystem->ShapeCast(cs, dir, maxDist, q));
                }
                else if (op == "overlap_box" || op == "overlap_sphere")
                {
                    DirectX::XMFLOAT3 center{};
                    Vec3FromJson(params, "center", center, true);
                    std::vector<entt::entity> buf(cap);
                    size_t n = 0;
                    if (op == "overlap_box")
                    {
                        DirectX::XMFLOAT3 half{};
                        Vec3FromJson(params, "halfExtents", half, true);
                        n = app.m_physicsSystem->OverlapBox(center, half, buf.data(), cap, q);
                    }
                    else n = app.m_physicsSystem->OverlapSphere(center, params.value("radius", 1.0f), buf.data(), cap, q);
                    json arr = json::array();
                    for (size_t i = 0; i < n; ++i)
                    {
                        json item{{"entityId", static_cast<u32>(buf[i])}};
                        if (reg.valid(buf[i]) && reg.all_of<NameTag>(buf[i])) item["name"] = reg.get<NameTag>(buf[i]).name;
                        arr.push_back(std::move(item));
                    }
                    result = json{{"entities", arr}, {"count", arr.size()}};
                }
                else
                {
                    throw McpError(McpErr::InvalidParam, "op が不明: " + op,
                                   "ray / ray_all / sphere / capsule / box / overlap_box / overlap_sphere のどれか");
                }
                result["op"] = op;
                result["mask"] = q.mask;
                resp["ok"] = true;
                resp["result"] = std::move(result);
            });
    }

    // ---------------------------------------------------------------- physics_layers
    {
        McpMeta m;
        m.summary  = "プロジェクトの物理レイヤー（名前 32 個 + 衝突行列。assets/physics_layers.json）の取得・変更。"
                     "op=get: 名前と「衝突しない組」を返す。op=set: names（{\"6\":\"Wall\"}）/ collide（[[a,b,true|false],...]）/ reset:true で変更して保存する。"
                     "初期の名前は Default / Player / Enemy / Projectile / Trigger / IgnoreRaycast、衝突はすべて有効（従来と同じ）。dryRun:true で保存せず結果だけ返す";
        m.keywords = "physics layers collision matrix layer name 物理 レイヤー 衝突 行列 マトリクス 名前";
        m.category = "physics"; m.group = "physics"; m.target = "physics_layers";
        m.effect = McpEffect::WriteFile; m.mode = "any"; m.timeoutMs = 10000; m.dryRun = "native";
        m.params = {
            P("op", "enum", false, "get|set", nullptr, nullptr, "\"get\"", "get=読む / set=変更して保存"),
            P("names", "object", false, nullptr, nullptr, nullptr, nullptr, "set: 名前の変更。{\"<番号>\":\"名前\"}（空文字で未命名に戻す）"),
            P("collide", "array", false, nullptr, nullptr, nullptr, nullptr, "set: 衝突の変更。[[a, b, true|false], ...]（a / b は番号か名前。対称に効く）"),
            P("reset", "bool", false, nullptr, nullptr, nullptr, "false", "set: 先に既定へ戻してから names / collide を当てる"),
            P("dryRun", "bool", false, nullptr, nullptr, nullptr, "false", "set: 保存せず、変更後の内容だけ返す"),
        };
        m.next = {{"set_entity_layer", "エンティティへレイヤーを割り当てる"}, {"physics_query", "mask を付けてクエリする"}};
        m.examples = {{"{\"op\":\"get\"}", "いまのレイヤーと衝突行列"},
                      {"{\"op\":\"set\",\"names\":{\"6\":\"Wall\"},\"collide\":[[\"Projectile\",\"Player\",false]]}", "Wall を足し、弾とプレイヤーを素通りにする"}};
        app.McpDefine("physics_layers", McpMeta(m), MCP_REG_HANDLER
            {
                const std::string op = params.value("op", std::string("get"));
                physlayers::LayerTable& cur = physlayers::Project();
                if (op == "get")
                {
                    resp["ok"] = true;
                    resp["result"] = LayersJson(cur);
                    return;
                }
                if (op != "set") throw McpError(McpErr::InvalidParam, "op が不明: " + op, "get か set");

                physlayers::LayerTable next = cur;
                if (params.value("reset", false)) next.Reset();
                if (params.contains("names"))
                {
                    if (!params["names"].is_object())
                        throw McpError(McpErr::InvalidParam, "names は {\"番号\":\"名前\"} のオブジェクト", "例: names:{\"6\":\"Wall\"}");
                    for (auto it = params["names"].begin(); it != params["names"].end(); ++it)
                    {
                        int idx = -1;
                        {
                            const std::string& k = it.key();
                            int parsed = -1;
                            const auto r = std::from_chars(k.data(), k.data() + k.size(), parsed);
                            if (r.ec == std::errc() && r.ptr == k.data() + k.size()) idx = parsed;
                        }
                        if (!physlayers::ValidLayer(idx) || !it.value().is_string())
                            throw McpError(McpErr::InvalidParam, "names のキーは 0〜31 の番号、値は文字列: " + it.key(), "例: names:{\"6\":\"Wall\"}");
                        const std::string nm = it.value().get<std::string>();
                        const int dup = next.Find(nm);
                        if (!nm.empty() && dup >= 0 && dup != idx)
                            throw McpError(McpErr::InvalidParam, "名前 '" + nm + "' はレイヤー " + std::to_string(dup) + " が使っています",
                                           "名前は大文字小文字を区別せず重複できません");
                        next.SetName(idx, nm);
                    }
                }
                if (params.contains("collide"))
                {
                    if (!params["collide"].is_array())
                        throw McpError(McpErr::InvalidParam, "collide は [[a,b,true|false],...]", "例: collide:[[\"Projectile\",\"Player\",false]]");
                    // 名前の変更を反映した表で名前を引く
                    const physlayers::LayerTable& lt = next;
                    for (const auto& row : params["collide"])
                    {
                        if (!row.is_array() || row.size() != 3 || !row[2].is_boolean())
                            throw McpError(McpErr::InvalidParam, "collide の要素は [a, b, true|false]", "a / b は番号か名前");
                        int ia = -1, ib = -1;
                        auto resolve = [&](const json& v) -> int {
                            if (v.is_number_integer()) { const int i = v.get<int>(); return physlayers::ValidLayer(i) ? i : -1; }
                            if (v.is_string()) return lt.FindOrIndex(v.get<std::string>());
                            return -1;
                        };
                        ia = resolve(row[0]); ib = resolve(row[1]);
                        if (ia < 0 || ib < 0)
                            throw McpError(McpErr::InvalidParam, "collide のレイヤーが見つかりません", "0〜31 の番号か、既にある名前を渡す");
                        next.SetCollides(ia, ib, row[2].get<bool>());
                    }
                }
                const bool dry = params.value("dryRun", false);
                json result = LayersJson(next);
                result["changed"] = next != cur;
                result["dryRun"] = dry;
                if (!dry && next != cur)
                {
                    const uint32_t rev = cur.Revision();
                    cur = next;
                    while (cur.Revision() <= rev) cur.Touch();
                    std::string err;
                    if (!physlayers::SaveLayersFile(PathResolver::AssetsDir(), cur, &err))
                        throw McpError(McpErr::FileIo, "physics_layers.json を保存できませんでした: " + err, "assets フォルダの書き込み権限を確かめる");
                }
                resp["ok"] = true;
                resp["result"] = std::move(result);
            });
    }

    // ---------------------------------------------------------------- set_entity_layer
    {
        McpMeta m;
        m.summary  = "エンティティの物理レイヤーを設定する（RigidBody / CharacterController の layer。Play 中は登録済みの物理体にも反映）。"
                     "layer は 0〜31 か physics_layers の名前。Undo は 1 回で戻る。dryRun:true で変更前後だけ返す";
        m.keywords = "set entity layer physics layer rigidbody character レイヤー 設定 物理 割り当て";
        m.category = "physics"; m.group = "physics"; m.target = "set_entity_layer";
        m.effect = McpEffect::WriteScene; m.mode = "any"; m.timeoutMs = 10000; m.idempotent = true; m.dryRun = "native";
        m.params = {
            P("entity", "entityRef", false, nullptr, nullptr, nullptr, nullptr, "エンティティ id(int)。name と排他。"),
            P("name", "string", false, nullptr, nullptr, nullptr, nullptr, "エンティティ名(完全一致)。"),
            P("layer", "any", true, nullptr, nullptr, nullptr, nullptr, "0〜31 の番号か、レイヤーの名前"),
            P("dryRun", "bool", false, nullptr, nullptr, nullptr, "false", "変更せず、変更前後だけ返す"),
        };
        m.next = {{"physics_layers", "レイヤー名と衝突行列を見る"}, {"get_physics_state", "反映されたか確かめる"}};
        m.examples = {{"{\"name\":\"Bullet\",\"layer\":\"Projectile\"}", "Bullet を Projectile レイヤーへ"}};
        app.McpDefine("set_entity_layer", McpMeta(m), MCP_REG_HANDLER
            {
                const entt::entity e = ResolveMcpEntity(*app.m_scene, params);
                auto& reg = app.m_scene->GetRegistry();
                if (!params.contains("layer")) throw McpError(McpErr::InvalidParam, "layer が要ります", "例: layer:\"Enemy\" / layer:2");
                const int layer = LayerFromJson(params["layer"], "layer");
                const bool hasRb = reg.all_of<RigidBody>(e), hasCc = reg.all_of<CharacterController>(e);
                if (!hasRb && !hasCc)
                    throw McpError(McpErr::InvalidParam, "このエンティティは物理体を持っていません（RigidBody か CharacterController が要ります）",
                                   "先に dx12_set_component component:\"rigidBody\" で付ける");
                const int before = hasRb ? reg.get<RigidBody>(e).layer : reg.get<CharacterController>(e).layer;
                const bool dry = params.value("dryRun", false);
                if (!dry)
                {
                    if (hasRb) app.McpUndo().TrackByJsonKey(e, "rigidBody");
                    if (hasCc) app.McpUndo().TrackByJsonKey(e, "characterController");
                    app.m_physicsSystem->SetEntityLayer(reg, e, layer);
                }
                const std::string& nm = physlayers::Project().Name(layer);
                resp["ok"] = true;
                resp["result"] = {{"entityId", static_cast<u32>(e)}, {"before", before}, {"layer", layer}, {"layerName", nm},
                                  {"dryRun", dry}, {"changed", before != layer}};
            });
    }
}

} // namespace dx12e
