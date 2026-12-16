// ScriptEngine::RegisterPhysicsBindings — ScriptEngine.cpp から移した Lua バインドの一部(中身は元のまま)。共有物は ScriptEngineBindCommon.h。
#include "scripting/ScriptEngineBindCommon.h"
#include "ecs/components/CharacterController.h"
#include "ecs/components/Colliders.h"
#include "ecs/components/MeshRenderer.h"
#include "ecs/components/RigidBody.h"
#include "ecs/components/Transform.h"

namespace dx12e
{

namespace
{
// Lua の mask 値（整数のビット列 / レイヤー名 / 名前か番号の配列）→ ビット列。未知の名前は警告して無視する。
bool MaskFromLua(const sol::object& o, uint32_t& mask)
{
    const physlayers::LayerTable& lt = physlayers::Project();
    auto one = [&](const sol::object& v, uint32_t& m) -> bool {
        if (v.get_type() == sol::type::number)
        {
            const double d = v.as<double>();
            // 整数ならビット列ではなくレイヤー番号としては扱わない（mask は常にビット列）。呼び出し側が配列の中身だけ番号で渡せる。
            m |= static_cast<uint32_t>(static_cast<int64_t>(d) & 0xFFFFFFFFll);
            return true;
        }
        if (v.get_type() == sol::type::string)
        {
            const std::string s = v.as<std::string>();
            const int i = lt.FindOrIndex(s);
            if (i < 0) { Logger::Warn("物理のレイヤー名 '{}' が見つかりません（mask では無視します）", s); return true; }
            m |= physlayers::LayerBit(i);
            return true;
        }
        return false;
    };
    if (o.get_type() == sol::type::table)
    {
        // 配列の中の数は「レイヤー番号」（{1, 2} = レイヤー 1 と 2）。名前も混ぜられる。
        uint32_t m = 0;
        const sol::table t = o.as<sol::table>();
        for (size_t i = 1; i <= t.size(); ++i)
        {
            const sol::object v = t[i];
            if (v.get_type() == sol::type::number)
            {
                const int layer = static_cast<int>(v.as<double>());
                if (physlayers::ValidLayer(layer)) m |= physlayers::LayerBit(layer);
            }
            else if (!one(v, m)) return false;
        }
        mask = m;
        return true;
    }
    uint32_t m = 0;
    if (!one(o, m)) return false;
    mask = m;
    return true;
}

// opts テーブル / 除外するエンティティ → PhysicsQuery。nil は既定。
// opts = { mask = <ビット列 | 名前 | 配列>, ignore = <Entity | {Entity,...}>, triggers = bool, all = bool }
PhysicsQuery QueryFromLua(const sol::optional<sol::object>& arg, bool* wantAll = nullptr)
{
    PhysicsQuery q;
    if (!arg) return q;
    const sol::object& o = *arg;
    if (o.is<Entity>()) { q.ignore.push_back(o.as<Entity>().GetHandle()); return q; }   // 旧い呼び方: 4 つ目 = 除外するエンティティ
    if (o.get_type() != sol::type::table) return q;
    const sol::table t = o.as<sol::table>();
    if (const sol::object m = t["mask"]; m.valid() && m.get_type() != sol::type::lua_nil)
    {
        uint32_t mask = q.mask;
        if (MaskFromLua(m, mask)) q.mask = mask;
        else Logger::Warn("physics の opts.mask は数・名前・配列のどれかで指定してください");
    }
    if (const sol::object ig = t["ignore"]; ig.valid())
    {
        if (ig.is<Entity>()) q.ignore.push_back(ig.as<Entity>().GetHandle());
        else if (ig.get_type() == sol::type::table)
        {
            const sol::table it = ig.as<sol::table>();
            for (size_t i = 1; i <= it.size(); ++i)
            {
                const sol::object e = it[i];
                if (e.is<Entity>()) q.ignore.push_back(e.as<Entity>().GetHandle());
            }
        }
    }
    if (const sol::object tr = t["triggers"]; tr.valid() && tr.get_type() == sol::type::boolean) q.triggers = tr.as<bool>();
    if (wantAll)
        if (const sol::object al = t["all"]; al.valid() && al.get_type() == sol::type::boolean) *wantAll = al.as<bool>();
    return q;
}

DirectX::XMFLOAT4 QuatFromEulerDeg(const sol::optional<DirectX::XMFLOAT3>& e)
{
    DirectX::XMFLOAT4 q = { 0, 0, 0, 1 };
    if (!e) return q;
    DirectX::XMStoreFloat4(&q, DirectX::XMQuaternionRotationRollPitchYaw(
        DirectX::XMConvertToRadians(e->x), DirectX::XMConvertToRadians(e->y), DirectX::XMConvertToRadians(e->z)));
    return q;
}

// レイヤー指定（番号 / 名前）→ 番号。見つからなければ -1。
int LayerFromLua(const sol::object& o)
{
    if (o.get_type() == sol::type::number) { const int i = static_cast<int>(o.as<double>()); return physlayers::ValidLayer(i) ? i : -1; }
    if (o.get_type() == sol::type::string) return physlayers::Project().FindOrIndex(o.as<std::string>());
    return -1;
}
} // anonymous namespace

void ScriptEngine::RegisterPhysicsBindings()
{
    using namespace DirectX;
    auto& lua = *m_lua;

    // 当たり結果の配列（RaycastHit の並び）
    auto hitsToTable = [this](const std::vector<RaycastHit>& v) -> sol::table {
        sol::table t = m_lua->create_table();
        for (size_t i = 0; i < v.size(); ++i) t[static_cast<int>(i) + 1] = v[i];
        return t;
    };

    // --- RaycastHit ---
    // entity: 当たった相手（剛体・インスタンス群・キャラ）。無ければ nil。
    // fraction: 0..1（distance / maxDist）。layer: 当たった相手のレイヤー番号（不明は -1）。
    lua.new_usertype<RaycastHit>("RaycastHit",
        "hit",      &RaycastHit::hit,
        "distance", &RaycastHit::distance,
        "fraction", &RaycastHit::fraction,
        "layer",    &RaycastHit::layer,
        "point",    &RaycastHit::point,
        "normal",   &RaycastHit::normal,
        "entity",   sol::property([this](const RaycastHit& h) -> sol::object {
            sol::state_view sv(*m_lua);
            if (!h.hit || h.entity == entt::null || !m_scene) return sol::make_object(sv, sol::lua_nil);
            auto& reg = m_scene->GetRegistry();
            if (!reg.valid(h.entity)) return sol::make_object(sv, sol::lua_nil);
            return sol::make_object(sv, Entity(h.entity, &reg));
        })
    );

    // --- MotionType constants ---
    lua["MOTION_STATIC"]    = static_cast<int>(MotionType::Static);
    lua["MOTION_KINEMATIC"] = static_cast<int>(MotionType::Kinematic);
    lua["MOTION_DYNAMIC"]   = static_cast<int>(MotionType::Dynamic);

    // --- PhysicsSystem ---
    lua.new_usertype<PhysicsSystem>("PhysicsSystem",
        // メッシュ頂点から Convex Hull コライダーを自動生成（既にコライダーがあればスキップ）
        "autoCollider", [this](PhysicsSystem& /*ps*/, Entity& e) {
            auto& reg = m_scene->GetRegistry();
            // 既にいずれかのコライダーがあればスキップ（保存データを優先）
            if (reg.any_of<ConvexHullCollider, BoxCollider, SphereCollider, CapsuleCollider>(e.GetHandle()))
                return;
            auto* mr = reg.try_get<MeshRenderer>(e.GetHandle());
            auto* tf = reg.try_get<Transform>(e.GetHandle());
            if (!mr || !tf || mr->meshes.empty()) return;

            // 全メッシュの頂点を収集（スケール適用済み）
            std::vector<XMFLOAT3> allPoints;
            for (const auto* mesh : mr->meshes)
            {
                if (!mesh) continue;
                const auto& positions = mesh->GetPositions();
                for (const auto& p : positions)
                {
                    allPoints.push_back({
                        p.x * tf->scale.x,
                        p.y * tf->scale.y,
                        p.z * tf->scale.z
                    });
                }
            }

            // 頂点数を最大256に間引き。方向ごとの極値の頂点を残す（外形を保つ。以前は step おきで 1〜2cm 小さくなった）
            allPoints = collider::ReduceHullPoints(allPoints, 256);

            if (allPoints.empty()) return;

            // 頂点はモデル原点からの相対座標のまま（オフセットなし）
            // → ボディ位置 = Transform.position そのまま
            ConvexHullCollider col;
            col.points = std::move(allPoints);
            col.offset = { 0.0f, 0.0f, 0.0f };
            reg.emplace_or_replace<ConvexHullCollider>(e.GetHandle(), col);

            // BoxCollider があれば消す（ConvexHull が優先）
            reg.remove<BoxCollider>(e.GetHandle());
            reg.remove<SphereCollider>(e.GetHandle());
            reg.remove<CapsuleCollider>(e.GetHandle());
        },

        "addBoxCollider", [this](PhysicsSystem& /*ps*/, Entity& e,
                                 float hx, float hy, float hz) {
            auto& reg = m_scene->GetRegistry();
            if (reg.any_of<BoxCollider, ConvexHullCollider>(e.GetHandle())) return;
            BoxCollider col;
            col.halfExtents = { hx, hy, hz };
            reg.emplace_or_replace<BoxCollider>(e.GetHandle(), col);
        },
        "addSphereCollider", [this](PhysicsSystem& /*ps*/, Entity& e, float radius) {
            auto& reg = m_scene->GetRegistry();
            if (reg.any_of<SphereCollider, ConvexHullCollider>(e.GetHandle())) return;
            SphereCollider col;
            col.radius = radius;
            reg.emplace_or_replace<SphereCollider>(e.GetHandle(), col);
        },
        "addCapsuleCollider", [this](PhysicsSystem& /*ps*/, Entity& e,
                                     float radius, float halfHeight) {
            auto& reg = m_scene->GetRegistry();
            if (reg.any_of<CapsuleCollider, ConvexHullCollider>(e.GetHandle())) return;
            CapsuleCollider col;
            col.radius = radius;
            col.halfHeight = halfHeight;
            reg.emplace_or_replace<CapsuleCollider>(e.GetHandle(), col);
        },
        "addRigidBody", [this](PhysicsSystem& /*ps*/, Entity& e,
                               int motionTypeInt, float mass) {
            auto& reg = m_scene->GetRegistry();
            // 既に RigidBody があればスキップ（保存データ/エディタの設定を優先）
            if (reg.all_of<RigidBody>(e.GetHandle())) return;
            // 新規作成の既定（摩擦 0.6 / 反発 0.1 / CCD ON）。RigidBody{} の既定は既存シーンのために変えない。
            RigidBody rb = NewRigidBody();
            rb.motionType = static_cast<MotionType>(motionTypeInt);
            // 質量 0 以下（静的用の 0 を動的へ流用する書き方）は既定質量へ。Jolt は質量 0 の動的剛体で落ちる。
            rb.mass = mass > 0.0f ? mass : collider::kDefaultBodyMass;
            reg.emplace_or_replace<RigidBody>(e.GetHandle(), rb);
        },
        "removeRigidBody", [this](PhysicsSystem& ps, Entity& e) {
            auto& reg = m_scene->GetRegistry();
            ps.UnregisterBody(reg, e.GetHandle());
            reg.remove<RigidBody>(e.GetHandle());
        },
        "applyForce", [](PhysicsSystem& ps, Entity& e, XMFLOAT3 force) {
            if (!e.HasComponent<RigidBody>()) return;
            ps.ApplyForce(e.GetComponent<RigidBody>().bodyId, force);
        },
        "applyImpulse", [](PhysicsSystem& ps, Entity& e, XMFLOAT3 impulse) {
            if (!e.HasComponent<RigidBody>()) return;
            ps.ApplyImpulse(e.GetComponent<RigidBody>().bodyId, impulse);
        },
        "setVelocity", [](PhysicsSystem& ps, Entity& e, XMFLOAT3 vel) {
            if (!e.HasComponent<RigidBody>()) return;
            ps.SetLinearVelocity(e.GetComponent<RigidBody>().bodyId, vel);
        },
        "getVelocity", [](PhysicsSystem& ps, Entity& e) -> XMFLOAT3 {
            if (!e.HasComponent<RigidBody>()) return {};
            return ps.GetLinearVelocity(e.GetComponent<RigidBody>().bodyId);
        },
        // setPosition(entity, pos) — RigidBody は body を、CharacterController は
        // CharacterVirtual をテレポートする。CC は Transform を書いても
        // SyncCharactersToTransforms に上書きされて戻るため、こちらを通す必要がある
        // （リスポーン/チェックポイント復帰で必須）。
        "setPosition", [](PhysicsSystem& ps, Entity& e, XMFLOAT3 pos) {
            if (e.HasComponent<RigidBody>())
            {
                ps.SetPosition(e.GetComponent<RigidBody>().bodyId, pos);
                return;
            }
            if (e.HasComponent<CharacterController>())
            {
                // テレポートなので落下速度と移動入力も捨てる（復帰直後に落下継続しない）
                auto& cc = e.GetComponent<CharacterController>();
                cc._verticalVel = 0.0f;
                cc._desiredVel  = {0.0f, 0.0f, 0.0f};
                ps.SetCharacterPosition(e.GetHandle(), pos);
            }
        },
        // raycast(origin, dir, maxDist, ignoreEntity=nil) -> RaycastHit（hit / distance / point / normal / entity）。
        // normal は本物の面法線。entity は当たった相手（キャラも含む。始点が自分のカプセルの中なら自分は無視される）。
        // ignoreEntity を渡すとそのエンティティの剛体 / キャラを無視する（自分の剛体の中心から撃つとき）。
        // 4 つ目は ignoreEntity（従来）か opts = {mask=, ignore=entity|{...}, triggers=bool}。
        // mask の既定は全レイヤーから IgnoreRaycast を除いたもの。hit.fraction / hit.layer も読める。
        "raycast", [](PhysicsSystem& ps, XMFLOAT3 origin, XMFLOAT3 dir,
                       float maxDist, sol::optional<sol::object> opts) -> RaycastHit {
            return ps.Raycast(origin, dir, maxDist, QueryFromLua(opts));
        },
        // raycastAll(origin, dir, maxDist, opts) -> { RaycastHit, ... }（貫く全部を距離順。opts は raycast と同じ）
        "raycastAll", [hitsToTable](PhysicsSystem& ps, XMFLOAT3 origin, XMFLOAT3 dir,
                       float maxDist, sol::optional<sol::object> opts) -> sol::table {
            return hitsToTable(ps.RaycastAll(origin, dir, maxDist, QueryFromLua(opts)));
        },
        // sphereCast(origin, radius, dir, maxDist, opts) -> RaycastHit（最初に当たる 1 件。opts.all=true なら距離順の配列）
        // 球を dir へ maxDist だけ動かして当たる相手を調べる（太い弾・近接攻撃の判定・カメラの壁よけ）。
        "sphereCast", [this, hitsToTable](PhysicsSystem& ps, XMFLOAT3 origin, float radius, XMFLOAT3 dir,
                       float maxDist, sol::optional<sol::object> opts) -> sol::object {
            bool all = false;
            const PhysicsQuery q = QueryFromLua(opts, &all);
            CastShape cs; cs.kind = CastShape::Kind::Sphere; cs.radius = radius; cs.a = origin;
            sol::state_view sv(*m_lua);
            if (all) return sol::make_object(sv, hitsToTable(ps.ShapeCastAll(cs, dir, maxDist, q)));
            return sol::make_object(sv, ps.ShapeCast(cs, dir, maxDist, q));
        },
        // capsuleCast(p0, p1, radius, dir, maxDist, opts) -> RaycastHit | 配列（p0 / p1 = カプセルの両端の球の中心）
        "capsuleCast", [this, hitsToTable](PhysicsSystem& ps, XMFLOAT3 p0, XMFLOAT3 p1, float radius, XMFLOAT3 dir,
                       float maxDist, sol::optional<sol::object> opts) -> sol::object {
            bool all = false;
            const PhysicsQuery q = QueryFromLua(opts, &all);
            CastShape cs; cs.kind = CastShape::Kind::Capsule; cs.radius = radius; cs.a = p0; cs.b = p1;
            sol::state_view sv(*m_lua);
            if (all) return sol::make_object(sv, hitsToTable(ps.ShapeCastAll(cs, dir, maxDist, q)));
            return sol::make_object(sv, ps.ShapeCast(cs, dir, maxDist, q));
        },
        // boxCast(center, halfExtents, rotation, dir, maxDist, opts) -> RaycastHit | 配列（rotation = Transform.rotation と同じ度のオイラー。nil で無回転）
        "boxCast", [this, hitsToTable](PhysicsSystem& ps, XMFLOAT3 center, XMFLOAT3 half, sol::optional<XMFLOAT3> rot,
                       XMFLOAT3 dir, float maxDist, sol::optional<sol::object> opts) -> sol::object {
            bool all = false;
            const PhysicsQuery q = QueryFromLua(opts, &all);
            CastShape cs; cs.kind = CastShape::Kind::Box; cs.a = center; cs.b = half; cs.rotation = QuatFromEulerDeg(rot);
            sol::state_view sv(*m_lua);
            if (all) return sol::make_object(sv, hitsToTable(ps.ShapeCastAll(cs, dir, maxDist, q)));
            return sol::make_object(sv, ps.ShapeCast(cs, dir, maxDist, q));
        },
        // setLayer(entity, 層の番号 or 名前) / getLayer(entity) — 物理のレイヤー（RigidBody / CharacterController）
        "setLayer", [this](PhysicsSystem& ps, Entity& e, sol::object layer) -> bool {
            const int i = LayerFromLua(layer);
            if (i < 0) { Logger::Warn("physics:setLayer: レイヤーが見つかりません"); return false; }
            return ps.SetEntityLayer(m_scene->GetRegistry(), e.GetHandle(), i);
        },
        "getLayer", [](PhysicsSystem& /*ps*/, Entity& e) -> int {
            if (e.HasComponent<RigidBody>()) return e.GetComponent<RigidBody>().layer;
            if (e.HasComponent<CharacterController>()) return e.GetComponent<CharacterController>().layer;
            return 0;
        },

        // overlapBox(center, halfExtents, maxResults=32, opts) -> { Entity, ... }
        // 判定は形状（回した壁・メッシュの凹みも見る。以前は AABB のみ）。キャラも含む。
        // 4 つ目は ignoreEntity（自分自身を除きたいとき）か opts = {mask=, ignore=}。
        "overlapBox", [this](PhysicsSystem& ps, XMFLOAT3 center, XMFLOAT3 half,
                             sol::optional<int> maxN, sol::optional<sol::object> opts) -> sol::table {
            // 負値/0 を size_t にキャストすると SIZE_MAX になり vector 確保でクラッシュするのでクランプ。
            const int rawCap = maxN.value_or(32);
            const size_t cap = rawCap > 0 ? static_cast<size_t>(rawCap) : 32;
            std::vector<entt::entity> buf(cap);
            size_t n = ps.OverlapBox(center, half, buf.data(), cap, QueryFromLua(opts));
            sol::table t = m_lua->create_table();
            auto& reg = m_scene->GetRegistry();
            for (size_t i = 0; i < n; ++i)
                t[static_cast<int>(i) + 1] = Entity(buf[i], &reg);
            return t;
        },
        // overlapSphere(center, radius, maxResults=32) -> { Entity, ... }
        "overlapSphere", [this](PhysicsSystem& ps, XMFLOAT3 center, float radius,
                                sol::optional<int> maxN, sol::optional<sol::object> opts) -> sol::table {
            // 負値/0 を size_t にキャストすると SIZE_MAX になり vector 確保でクラッシュするのでクランプ。
            const int rawCap = maxN.value_or(32);
            const size_t cap = rawCap > 0 ? static_cast<size_t>(rawCap) : 32;
            std::vector<entt::entity> buf(cap);
            size_t n = ps.OverlapSphere(center, radius, buf.data(), cap, QueryFromLua(opts));
            sol::table t = m_lua->create_table();
            auto& reg = m_scene->GetRegistry();
            for (size_t i = 0; i < n; ++i)
                t[static_cast<int>(i) + 1] = Entity(buf[i], &reg);
            return t;
        },
        // setPaused(bool) — 物理タイムステップを止める/再開する
        "setPaused", [](PhysicsSystem& ps, bool p) { ps.SetPaused(p); },
        // step(dt) — 手動で 1 ステップ進める（pause 中の駒送り用）。Transform へも書き戻す（キネマティック・キャラも 1 ステップ進む）。
        "step", [this](PhysicsSystem& ps, float dt) { ps.Step(dt, m_scene->GetRegistry()); },
        // setGravity(vec3)
        "setGravity", [](PhysicsSystem& ps, XMFLOAT3 g) { ps.SetGravity(g); },

        // --- CharacterController（Jolt CharacterVirtual）---
        // CharacterController を付与（既にあればスキップ）。data 駆動と同じく既存優先。
        "addCharacterController", [this](PhysicsSystem& /*ps*/, Entity& e,
                                         float radius, float halfHeight) {
            auto& reg = m_scene->GetRegistry();
            if (reg.all_of<CharacterController>(e.GetHandle())) return;
            if (reg.all_of<RigidBody>(e.GetHandle())) return; // RigidBody と排他
            CharacterController cc;
            cc.radius = radius; cc.halfHeight = halfHeight;
            reg.emplace_or_replace<CharacterController>(e.GetHandle(), cc);
        },
        // 水平移動入力（world XZ の目標速度）。毎フレーム呼ぶ。呼ばないフレームは停止。
        "move", [](PhysicsSystem& /*ps*/, Entity& e, float vx, float vz) {
            if (!e.HasComponent<CharacterController>()) return;
            auto& cc = e.GetComponent<CharacterController>();
            cc._desiredVel.x = vx; cc._desiredVel.z = vz;
        },
        // ジャンプ要求（接地中のみ有効。amount<=0 なら既定 jumpSpeed）
        "jump", [](PhysicsSystem& /*ps*/, Entity& e, sol::optional<float> amount) {
            if (!e.HasComponent<CharacterController>()) return;
            auto& cc = e.GetComponent<CharacterController>();
            // ★以前は cc.jumpSpeed を直接書き換えていたので、チャージジャンプ等で
            //   一度 physics:jump(e, 3) を通すと、以降の引数なし physics:jump(e) が
            //   既定値ではなく 3 になった（コンポーネントの設定値が勝手に変わる）。
            //   今回ぶんだけの上書きにする。
            cc._jumpOverride = (amount && *amount > 0.0f) ? *amount : -1.0f;
            cc._jumpQueued = true;
        },
        "isGrounded", [](PhysicsSystem& /*ps*/, Entity& e) -> bool {
            if (!e.HasComponent<CharacterController>()) return false;
            return e.GetComponent<CharacterController>()._grounded;
        },
        // warp(e, x, y, z) — 任意座標へ即座にテレポートする。setPosition(e, vec3) と
        // 中身はほぼ同じだが、Lua 側で Vec3.new を書かずに済むよう x,y,z を個別引数にした
        // （「穴に落ちたら開始地点へ戻す」のような復帰処理を1行で書きたいスクリプト向け）。
        // CharacterVirtual は move/jump のような入力ベースではなく毎フレーム
        // SyncCharactersToTransforms が Transform を上書きするので、Transform に直接
        // 書いても効かない → 必ず SetCharacterPosition を経由する。
        "warp", [](PhysicsSystem& ps, Entity& e, float x, float y, float z) {
            XMFLOAT3 pos{ x, y, z };
            if (e.HasComponent<CharacterController>())
            {
                // 落下速度が残ったままだと着地した瞬間にまた沈み始めるので、
                // RegisterCharacter / setPosition と同じ流儀で縦速度と移動入力を捨てる。
                auto& cc = e.GetComponent<CharacterController>();
                cc._verticalVel = 0.0f;
                cc._desiredVel  = { 0.0f, 0.0f, 0.0f };
                ps.SetCharacterPosition(e.GetHandle(), pos);
                return;
            }
            if (e.HasComponent<RigidBody>())
            {
                ps.SetPosition(e.GetComponent<RigidBody>().bodyId, pos);
                return;
            }
            // 物理コンポーネントが無い（純粋な演出用エンティティ等）は Transform を直接書く
            if (e.HasComponent<Transform>())
                e.GetComponent<Transform>().position = pos;
        }
    );

    lua["physics"] = m_physics;

    // --- layers（物理のレイヤー名とビット列の補助。assets/physics_layers.json が正）---
    // layers.name(i) / layers.index(name) / layers.mask("Enemy","Default") / layers.except("Player") / layers.all() / layers.collides(a, b)
    sol::table layersT = lua.create_table();
    layersT["count"]          = physlayers::kLayerCount;
    layersT["DEFAULT"]        = physlayers::kDefault;
    layersT["PLAYER"]         = physlayers::kPlayer;
    layersT["ENEMY"]          = physlayers::kEnemy;
    layersT["PROJECTILE"]     = physlayers::kProjectile;
    layersT["TRIGGER"]        = physlayers::kTrigger;
    layersT["IGNORE_RAYCAST"] = physlayers::kIgnoreRaycast;
    layersT.set_function("name", [](int i) -> std::string {
        return physlayers::ValidLayer(i) ? physlayers::Project().Name(i) : std::string();
    });
    layersT.set_function("index", [](const std::string& name) -> sol::optional<int> {
        const int i = physlayers::Project().FindOrIndex(name);
        if (i < 0) return sol::nullopt;
        return i;
    });
    // 名前（または番号）の並び → ビット列。未知の名前は警告して無視する（Unity の LayerMask.GetMask と同じ）。
    auto maskOf = [](sol::variadic_args va) -> uint32_t {
        uint32_t m = 0;
        const physlayers::LayerTable& lt = physlayers::Project();
        for (auto v : va)
        {
            const sol::object o = v;
            if (o.get_type() == sol::type::number)
            {
                const int i = static_cast<int>(o.as<double>());
                if (physlayers::ValidLayer(i)) m |= physlayers::LayerBit(i);
            }
            else if (o.get_type() == sol::type::string)
            {
                const std::string s = o.as<std::string>();
                const int i = lt.FindOrIndex(s);
                if (i < 0) Logger::Warn("layers.mask: レイヤー名 '{}' が見つかりません（無視します）", s);
                else m |= physlayers::LayerBit(i);
            }
        }
        return m;
    };
    layersT.set_function("mask", maskOf);
    layersT.set_function("except", [maskOf](sol::variadic_args va) -> uint32_t { return physlayers::kAllMask & ~maskOf(va); });
    layersT.set_function("all", []() -> uint32_t { return physlayers::kAllMask; });
    layersT.set_function("collides", [](int a, int b) -> bool {
        return physlayers::ValidLayer(a) && physlayers::ValidLayer(b) && physlayers::Project().Collides(a, b);
    });
    lua["layers"] = layersT;
}

} // namespace dx12e
