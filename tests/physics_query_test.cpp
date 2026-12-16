// 物理のレイヤーと形状キャスト（PhysicsSystem / Jolt）のヘッドレス回帰テスト。GPU 不要。
//   ・レイヤーごとの衝突の分離（行列で「当たらない組」を作ると素通りする）
//   ・raycast / raycastAll（距離順）/ sphere・capsule・box キャスト の hit / miss / ignore / 距離 / 法線の向き
//   ・mask / ignore / 既定 mask（IgnoreRaycast は除外）
//   ・キャラ（CharacterController）の layer と mask
//   ・オーバーラップの mask / SetEntityLayer / 設定ファイルの往復
// 実行: ctest --output-on-failure -R PhysicsQuery

#include "physics/PhysicsSystem.h"
#include "physics/PhysicsLayers.h"
#include "physics/PhysicsLayersIo.h"
#include "ecs/components/CharacterController.h"
#include "ecs/components/Colliders.h"
#include "ecs/components/RigidBody.h"
#include "ecs/components/Transform.h"
#include <entt/entt.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

using namespace dx12e;
using DirectX::XMFLOAT3;
namespace pl = dx12e::physlayers;

namespace
{
int g_failures = 0;
int g_checks   = 0;
}

#define CHECK(cond)                                                          \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(cond)) {                                                       \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            ++g_failures;                                                    \
        }                                                                    \
    } while (0)

#define CHECK_NEAR(a, b, tol)                                                          \
    do {                                                                               \
        ++g_checks;                                                                    \
        const double va = static_cast<double>(a), vb = static_cast<double>(b);         \
        if (!(std::fabs(va - vb) <= (tol))) {                                          \
            std::printf("FAIL %s:%d: %s = %.6f, want %.6f (tol %g)\n", __FILE__, __LINE__, #a, va, vb, double(tol)); \
            ++g_failures;                                                              \
        }                                                                              \
    } while (0)

namespace
{
constexpr float kDt = 1.0f / 60.0f;

struct Env
{
    PhysicsSystem  ps;
    entt::registry reg;

    Env()
    {
        pl::Project().Reset();
        ps.Initialize();
    }
    ~Env() { pl::Project().Reset(); }

    void Run(int steps) { for (int i = 0; i < steps; ++i) ps.Update(kDt, reg); }

    // 動かない箱（ワールドの中心 pos、大きさ size）
    entt::entity Box(XMFLOAT3 pos, XMFLOAT3 size, int layer = 0, MotionType m = MotionType::Static)
    {
        const entt::entity e = reg.create();
        Transform t; t.position = pos; t.scale = size;
        reg.emplace<Transform>(e, t);
        RigidBody rb; rb.motionType = m; rb.layer = static_cast<uint8_t>(layer);
        rb.useGravity = (m == MotionType::Dynamic);
        reg.emplace<RigidBody>(e, rb);
        reg.emplace<BoxCollider>(e);
        return e;
    }
};

PhysicsQuery Q(uint32_t mask = pl::kDefaultQueryMask) { PhysicsQuery q; q.mask = mask; return q; }

void TestRaycastMaskIgnore()
{
    Env w;
    // x = 5 に Default の壁、x = 10 に Enemy の壁（どちらも厚さ 1）
    const auto wall  = w.Box({5, 0, 0}, {1, 4, 4}, pl::kDefault);
    const auto enemy = w.Box({10, 0, 0}, {1, 4, 4}, pl::kEnemy);
    w.Run(2);

    RaycastHit h = w.ps.Raycast({0, 0, 0}, {1, 0, 0}, 100.0f, Q());
    CHECK(h.hit && h.entity == wall);
    CHECK_NEAR(h.distance, 4.5, 0.02);
    CHECK_NEAR(h.fraction, 4.5 / 100.0, 0.001);
    CHECK(h.layer == pl::kDefault);

    // Enemy だけ → 手前の壁を飛ばす
    h = w.ps.Raycast({0, 0, 0}, {1, 0, 0}, 100.0f, Q(pl::LayerBit(pl::kEnemy)));
    CHECK(h.hit && h.entity == enemy);
    CHECK_NEAR(h.distance, 9.5, 0.02);
    CHECK(h.layer == pl::kEnemy);

    // mask 0 → 何にも当たらない
    CHECK(!w.ps.Raycast({0, 0, 0}, {1, 0, 0}, 100.0f, Q(0)).hit);

    // ignore
    PhysicsQuery q = Q();
    q.ignore = {wall};
    h = w.ps.Raycast({0, 0, 0}, {1, 0, 0}, 100.0f, q);
    CHECK(h.hit && h.entity == enemy);
    q.ignore = {wall, enemy};
    CHECK(!w.ps.Raycast({0, 0, 0}, {1, 0, 0}, 100.0f, q).hit);

    // maxDistance 外
    CHECK(!w.ps.Raycast({0, 0, 0}, {1, 0, 0}, 3.0f, Q()).hit);
}

void TestDefaultMaskSkipsIgnoreRaycast()
{
    Env w;
    const auto ghost = w.Box({5, 0, 0}, {1, 4, 4}, pl::kIgnoreRaycast);
    const auto wall  = w.Box({10, 0, 0}, {1, 4, 4}, pl::kDefault);
    w.Run(2);
    RaycastHit h = w.ps.Raycast({0, 0, 0}, {1, 0, 0}, 100.0f, Q());
    CHECK(h.hit && h.entity == wall);
    // 明示的に mask へ入れれば当たる
    h = w.ps.Raycast({0, 0, 0}, {1, 0, 0}, 100.0f, Q(pl::kAllMask));
    CHECK(h.hit && h.entity == ghost);
    // 従来の Raycast（引数 4 つ）も IgnoreRaycast を外さない側ではなく、既定 mask で動く
    h = w.ps.Raycast({0, 0, 0}, {1, 0, 0}, 100.0f);
    CHECK(h.hit && h.entity == wall);
}

void TestRaycastAllOrder()
{
    Env w;
    const auto a = w.Box({12, 0, 0}, {1, 4, 4}, pl::kDefault);   // わざと遠い順に作る
    const auto b = w.Box({8, 0, 0},  {1, 4, 4}, pl::kEnemy);
    const auto c = w.Box({4, 0, 0},  {1, 4, 4}, pl::kDefault);
    w.Run(2);
    auto hits = w.ps.RaycastAll({0, 0, 0}, {1, 0, 0}, 100.0f, Q());
    CHECK(hits.size() == 3);
    if (hits.size() == 3)
    {
        CHECK(hits[0].entity == c && hits[1].entity == b && hits[2].entity == a);
        CHECK(hits[0].distance < hits[1].distance && hits[1].distance < hits[2].distance);
        CHECK_NEAR(hits[0].distance, 3.5, 0.02);
        CHECK_NEAR(hits[2].distance, 11.5, 0.02);
    }
    hits = w.ps.RaycastAll({0, 0, 0}, {1, 0, 0}, 100.0f, Q(pl::LayerBit(pl::kDefault)));
    CHECK(hits.size() == 2);
    PhysicsQuery q = Q(); q.ignore = {c};
    hits = w.ps.RaycastAll({0, 0, 0}, {1, 0, 0}, 100.0f, q);
    CHECK(hits.size() == 2);
    CHECK(w.ps.RaycastAll({0, 0, 0}, {-1, 0, 0}, 100.0f, Q()).empty());   // 後ろ向きは miss
}

void TestSphereCast()
{
    Env w;
    const auto floor = w.Box({0, -0.5f, 0}, {40, 1, 40}, pl::kDefault);
    const auto wall  = w.Box({6, 1, 0}, {1, 4, 4}, pl::kDefault);
    const auto enemy = w.Box({12, 1, 0}, {1, 4, 4}, pl::kEnemy);
    (void)floor;
    w.Run(2);

    CastShape s; s.kind = CastShape::Kind::Sphere; s.a = {0, 1, 0}; s.radius = 0.5f;
    RaycastHit h = w.ps.ShapeCast(s, {1, 0, 0}, 50.0f, Q());
    CHECK(h.hit && h.entity == wall);
    CHECK_NEAR(h.distance, 5.0, 0.05);        // 壁の面 x=5.5 に球の面が触れる = 中心 5.0 動く
    CHECK_NEAR(h.fraction, 5.0 / 50.0, 0.002);
    CHECK_NEAR(h.normal.x, -1.0, 0.05);       // 壁は進行方向の手前向きの面を返す

    // mask: Enemy だけ
    h = w.ps.ShapeCast(s, {1, 0, 0}, 50.0f, Q(pl::LayerBit(pl::kEnemy)));
    CHECK(h.hit && h.entity == enemy);
    CHECK_NEAR(h.distance, 11.0, 0.05);

    // ignore
    PhysicsQuery q = Q(); q.ignore = {wall, enemy};
    h = w.ps.ShapeCast(s, {1, 0, 0}, 50.0f, q);
    CHECK(!h.hit);

    // 下へ: 床の上面 y=0 に球の底が触れる = 中心 y=1 → 0.5 まで 0.5 動く、法線は +Y
    s.a = {0, 1, 5};
    h = w.ps.ShapeCast(s, {0, -1, 0}, 10.0f, Q());
    CHECK(h.hit);
    CHECK_NEAR(h.distance, 0.5, 0.05);
    CHECK_NEAR(h.normal.y, 1.0, 0.05);

    // 届かない
    s.a = {0, 1, 0};
    CHECK(!w.ps.ShapeCast(s, {1, 0, 0}, 3.0f, Q()).hit);

    // 全部 / 距離順
    auto all = w.ps.ShapeCastAll(s, {1, 0, 0}, 50.0f, Q());
    CHECK(all.size() == 2);
    if (all.size() == 2) CHECK(all[0].entity == wall && all[1].entity == enemy && all[0].distance < all[1].distance);
}

void TestCapsuleAndBoxCast()
{
    Env w;
    const auto wall = w.Box({6, 1, 0}, {1, 6, 6}, pl::kDefault);
    w.Run(2);

    CastShape c; c.kind = CastShape::Kind::Capsule; c.a = {0, 0.5f, 0}; c.b = {0, 1.5f, 0}; c.radius = 0.4f;
    RaycastHit h = w.ps.ShapeCast(c, {1, 0, 0}, 50.0f, Q());
    CHECK(h.hit && h.entity == wall);
    CHECK_NEAR(h.distance, 5.1, 0.06);        // 面 x=5.5 - 半径 0.4

    // 傾いたカプセル（水平）でも同じ側から当たる
    c.a = {0, 1, -1}; c.b = {0, 1, 1};
    h = w.ps.ShapeCast(c, {1, 0, 0}, 50.0f, Q());
    CHECK(h.hit); CHECK_NEAR(h.distance, 5.1, 0.06);

    CastShape b; b.kind = CastShape::Kind::Box; b.a = {0, 1, 0}; b.b = {0.5f, 0.5f, 0.5f};
    h = w.ps.ShapeCast(b, {1, 0, 0}, 50.0f, Q());
    CHECK(h.hit && h.entity == wall);
    CHECK_NEAR(h.distance, 5.0, 0.06);

    // 45 度回した箱は角で当たるので手前で止まる
    const float s = std::sin(DirectX::XMConvertToRadians(45.0f) * 0.5f), co = std::cos(DirectX::XMConvertToRadians(45.0f) * 0.5f);
    b.rotation = {0, s, 0, co};
    h = w.ps.ShapeCast(b, {1, 0, 0}, 50.0f, Q());
    CHECK(h.hit); CHECK_NEAR(h.distance, 5.5 - 0.7071, 0.08);

    // mask で除外
    CHECK(!w.ps.ShapeCast(b, {1, 0, 0}, 50.0f, Q(pl::LayerBit(pl::kEnemy))).hit);
}

void TestCollisionMatrixSeparatesLayers()
{
    Env w;
    w.Box({0, -0.5f, 0}, {40, 1, 40}, pl::kDefault);
    // Projectile(3) は Default(0) と衝突しない行列にする
    pl::Project().SetCollides(pl::kProjectile, pl::kDefault, false);
    const auto ball = w.Box({0, 2, 0}, {1, 1, 1}, pl::kProjectile, MotionType::Dynamic);
    const auto ball2 = w.Box({5, 2, 0}, {1, 1, 1}, pl::kDefault, MotionType::Dynamic);
    w.Run(120);
    CHECK(w.reg.get<Transform>(ball).position.y < -1.0f);      // 床を素通りして落ちた
    CHECK(w.reg.get<Transform>(ball2).position.y > 0.3f);      // Default は床に乗る
    CHECK(w.reg.get<Transform>(ball2).position.y < 0.7f);
}

void TestSetEntityLayer()
{
    Env w;
    const auto wall = w.Box({5, 0, 0}, {1, 4, 4}, pl::kDefault);
    w.Run(2);
    CHECK(w.ps.Raycast({0, 0, 0}, {1, 0, 0}, 50.0f, Q(pl::LayerBit(pl::kEnemy))).hit == false);
    CHECK(w.ps.SetEntityLayer(w.reg, wall, pl::kEnemy));
    CHECK(w.reg.get<RigidBody>(wall).layer == pl::kEnemy);
    w.Run(1);
    RaycastHit h = w.ps.Raycast({0, 0, 0}, {1, 0, 0}, 50.0f, Q(pl::LayerBit(pl::kEnemy)));
    CHECK(h.hit && h.entity == wall);
    CHECK(!w.ps.Raycast({0, 0, 0}, {1, 0, 0}, 50.0f, Q(pl::LayerBit(pl::kDefault))).hit);
    CHECK(w.ps.SetEntityLayer(w.reg, wall, 99));               // 範囲外は 31 へ
    CHECK(w.reg.get<RigidBody>(wall).layer == 31);
    const auto bare = w.reg.create();
    CHECK(!w.ps.SetEntityLayer(w.reg, bare, 1));               // 物理体なし
}

void TestOverlapMask()
{
    Env w;
    const auto a = w.Box({0, 0, 0}, {1, 1, 1}, pl::kDefault);
    const auto b = w.Box({0.5f, 0, 0}, {1, 1, 1}, pl::kEnemy);
    w.Run(2);
    entt::entity buf[8];
    size_t n = w.ps.OverlapSphere({0.2f, 0, 0}, 0.3f, buf, 8, Q());
    CHECK(n == 2);
    n = w.ps.OverlapSphere({0.2f, 0, 0}, 0.3f, buf, 8, Q(pl::LayerBit(pl::kEnemy)));
    CHECK(n == 1 && buf[0] == b);
    n = w.ps.OverlapBox({0, 0, 0}, {0.2f, 0.2f, 0.2f}, buf, 8, Q(pl::LayerBit(pl::kDefault)));
    CHECK(n == 1 && buf[0] == a);
    PhysicsQuery q = Q(); q.ignore = {a};
    n = w.ps.OverlapBox({0, 0, 0}, {0.2f, 0.2f, 0.2f}, buf, 8, q);
    CHECK(n == 1 && buf[0] == b);
}

void TestCharacterLayer()
{
    Env w;
    w.Box({0, -0.5f, 0}, {40, 1, 40}, pl::kDefault);
    const auto c = w.reg.create();
    Transform t; t.position = {0, 1.0f, 0};
    w.reg.emplace<Transform>(c, t);
    CharacterController cc; cc.layer = pl::kPlayer;
    w.reg.emplace<CharacterController>(c, cc);
    w.Run(30);
    RaycastHit h = w.ps.Raycast({-5, 1.0f, 0}, {1, 0, 0}, 50.0f, Q());
    CHECK(h.hit && h.entity == c);
    CHECK(h.layer == pl::kPlayer);
    h = w.ps.Raycast({-5, 1.0f, 0}, {1, 0, 0}, 50.0f, Q(pl::LayerBit(pl::kEnemy)));
    CHECK(!h.hit);
    h = w.ps.Raycast({-5, 1.0f, 0}, {1, 0, 0}, 50.0f, Q(pl::LayerBit(pl::kPlayer)));
    CHECK(h.hit && h.entity == c);
    CastShape s; s.a = {-5, 1.0f, 0}; s.radius = 0.3f;
    h = w.ps.ShapeCast(s, {1, 0, 0}, 50.0f, Q());
    CHECK(h.hit && h.entity == c);
    CHECK_NEAR(h.distance, 4.3, 0.1);
    s.a = {-5, 1.0f, 0};
    PhysicsQuery q = Q(); q.ignore = {c};
    CHECK(!w.ps.ShapeCast(s, {1, 0, 0}, 50.0f, q).hit);
    CHECK(w.ps.SetEntityLayer(w.reg, c, pl::kEnemy));
    CHECK(w.ps.Raycast({-5, 1.0f, 0}, {1, 0, 0}, 50.0f, Q(pl::LayerBit(pl::kEnemy))).hit);
}

void TestLayersFileRoundTrip()
{
    pl::LayerTable t;
    t.SetName(8, "Wall");
    t.SetCollides(1, 3, false);
    t.SetCollides(8, 8, false);
    const std::string text = pl::SerializeLayersJson(t);
    pl::LayerTable u;
    std::vector<std::string> warn;
    CHECK(pl::ParseLayersJson(text, u, &warn));
    CHECK(u == t);
    CHECK(!u.Collides(3, 1));
    CHECK(u.Find("wall") == 8);
    // 壊れた JSON は false で、出力は不変
    pl::LayerTable v;
    CHECK(!pl::ParseLayersJson("{ not json", v, nullptr));
    CHECK(v.IsDefault());
    // 空のオブジェクトは既定
    pl::LayerTable d;
    d.SetName(9, "X");
    CHECK(pl::ParseLayersJson("{}", d, nullptr));
}
} // namespace

int main()
{
    TestRaycastMaskIgnore();
    TestDefaultMaskSkipsIgnoreRaycast();
    TestRaycastAllOrder();
    TestSphereCast();
    TestCapsuleAndBoxCast();
    TestCollisionMatrixSeparatesLayers();
    TestSetEntityLayer();
    TestOverlapMask();
    TestCharacterLayer();
    TestLayersFileRoundTrip();
    std::printf("%s: %d checks, %d failures\n", g_failures == 0 ? "PASS" : "FAIL", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
