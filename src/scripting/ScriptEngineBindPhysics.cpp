// ScriptEngine::RegisterPhysicsBindings — ScriptEngine.cpp から移した Lua バインドの一部(中身は元のまま)。共有物は ScriptEngineBindCommon.h。
#include "scripting/ScriptEngineBindCommon.h"
#include "ecs/components/CharacterController.h"
#include "ecs/components/Colliders.h"
#include "ecs/components/MeshRenderer.h"
#include "ecs/components/RigidBody.h"
#include "ecs/components/Transform.h"

namespace dx12e
{

void ScriptEngine::RegisterPhysicsBindings()
{
    using namespace DirectX;
    auto& lua = *m_lua;

    // --- RaycastHit ---
    // entity: 当たった相手（剛体・インスタンス群・キャラ）。無ければ nil。
    lua.new_usertype<RaycastHit>("RaycastHit",
        "hit",      &RaycastHit::hit,
        "distance", &RaycastHit::distance,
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
        "raycast", [](PhysicsSystem& ps, XMFLOAT3 origin, XMFLOAT3 dir,
                       float maxDist, sol::optional<Entity> ignore) -> RaycastHit {
            return ps.Raycast(origin, dir, maxDist, 0xFFFFFFFFu,
                              ignore ? ignore->GetHandle() : entt::entity{ entt::null });
        },

        // overlapBox(center, halfExtents, maxResults=32) -> { Entity, ... }
        // 判定は形状（回した壁・メッシュの凹みも見る。以前は AABB のみ）。キャラも含む。
        // 4 つ目の ignoreEntity で、そのエンティティを結果から除く（自分自身を除きたいとき）。
        "overlapBox", [this](PhysicsSystem& ps, XMFLOAT3 center, XMFLOAT3 half,
                             sol::optional<int> maxN, sol::optional<Entity> ignore) -> sol::table {
            // 負値/0 を size_t にキャストすると SIZE_MAX になり vector 確保でクラッシュするのでクランプ。
            const int rawCap = maxN.value_or(32);
            const size_t cap = rawCap > 0 ? static_cast<size_t>(rawCap) : 32;
            std::vector<entt::entity> buf(cap);
            size_t n = ps.OverlapBox(center, half, buf.data(), cap,
                                     ignore ? ignore->GetHandle() : entt::entity{ entt::null });
            sol::table t = m_lua->create_table();
            auto& reg = m_scene->GetRegistry();
            for (size_t i = 0; i < n; ++i)
                t[static_cast<int>(i) + 1] = Entity(buf[i], &reg);
            return t;
        },
        // overlapSphere(center, radius, maxResults=32) -> { Entity, ... }
        "overlapSphere", [this](PhysicsSystem& ps, XMFLOAT3 center, float radius,
                                sol::optional<int> maxN, sol::optional<Entity> ignore) -> sol::table {
            // 負値/0 を size_t にキャストすると SIZE_MAX になり vector 確保でクラッシュするのでクランプ。
            const int rawCap = maxN.value_or(32);
            const size_t cap = rawCap > 0 ? static_cast<size_t>(rawCap) : 32;
            std::vector<entt::entity> buf(cap);
            size_t n = ps.OverlapSphere(center, radius, buf.data(), cap,
                                        ignore ? ignore->GetHandle() : entt::entity{ entt::null });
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
}

} // namespace dx12e
