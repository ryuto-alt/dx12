// 物理のレイヤーの純ロジック（physics/PhysicsLayers.h。ヘッダオンリー・Jolt / entt 不要）。
//   ・ObjectLayer の符号化（レイヤー × 動くか）
//   ・衝突行列（対称・静的同士は常に false・既定は全部 true = 従来の挙動）
//   ・名前の引き方（大文字小文字・"Layer 7"）・mask の既定 / 組み立て
// 実行: ctest --output-on-failure -R PhysicsLayers

#include "physics/PhysicsLayers.h"

#include <cstdio>
#include <string>
#include <vector>

using namespace dx12e::physlayers;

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

static void TestEncoding()
{
    CHECK(EncodeObjectLayer(false, 0) == 0);
    CHECK(EncodeObjectLayer(true, 0) == 1);     // 従来の NON_MOVING = 0 / MOVING = 1 と同じ値
    CHECK(EncodeObjectLayer(false, 5) == 10);
    CHECK(EncodeObjectLayer(true, 31) == 63);
    CHECK(kObjectLayerCount == 64);
    for (int l = 0; l < kLayerCount; ++l)
        for (int mv = 0; mv < 2; ++mv)
        {
            const uint16_t ol = EncodeObjectLayer(mv != 0, l);
            CHECK(UserLayerOf(ol) == l);
            CHECK(IsMovingObjectLayer(ol) == (mv != 0));
            CHECK(ol < kObjectLayerCount);
        }
    // 範囲外は丸める（0..31）
    CHECK(UserLayerOf(EncodeObjectLayer(true, 99)) == 31);
    CHECK(UserLayerOf(EncodeObjectLayer(true, -4)) == 0);
}

static void TestDefaultsAreTheOldBehavior()
{
    const LayerTable t;
    CHECK(t.IsDefault());
    // 従来: 静的 vs 動く = true、動く vs 動く = true、静的 vs 静的 = false
    const uint16_t s0 = EncodeObjectLayer(false, 0), m0 = EncodeObjectLayer(true, 0);
    CHECK(t.ShouldCollide(s0, m0));
    CHECK(t.ShouldCollide(m0, s0));
    CHECK(t.ShouldCollide(m0, m0));
    CHECK(!t.ShouldCollide(s0, s0));
    // どのレイヤーの組でも同じ（静的同士だけ false）
    for (int a = 0; a < kLayerCount; ++a)
        for (int b = 0; b < kLayerCount; ++b)
            for (int sa = 0; sa < 2; ++sa)
                for (int sb = 0; sb < 2; ++sb)
                {
                    const bool want = sa == 1 || sb == 1;
                    CHECK(t.ShouldCollide(EncodeObjectLayer(sa == 1, a), EncodeObjectLayer(sb == 1, b)) == want);
                }
    CHECK(t.Name(0) == "Default");
    CHECK(t.Name(1) == "Player");
    CHECK(t.Name(2) == "Enemy");
    CHECK(t.Name(3) == "Projectile");
    CHECK(t.Name(4) == "Trigger");
    CHECK(t.Name(5) == "IgnoreRaycast");
    for (int i = 6; i < kLayerCount; ++i) CHECK(t.Name(i).empty());
}

static void TestMatrix()
{
    LayerTable t;
    t.SetCollides(1, 3, false);
    CHECK(!t.Collides(1, 3));
    CHECK(!t.Collides(3, 1));      // 対称
    CHECK(t.Collides(1, 2));
    CHECK(!t.IsDefault());
    CHECK(!t.ShouldCollide(EncodeObjectLayer(true, 1), EncodeObjectLayer(true, 3)));
    CHECK(!t.ShouldCollide(EncodeObjectLayer(false, 3), EncodeObjectLayer(true, 1)));
    CHECK(t.ShouldCollide(EncodeObjectLayer(true, 1), EncodeObjectLayer(true, 2)));
    // 自分同士を外せる
    t.SetCollides(3, 3, false);
    CHECK(!t.Collides(3, 3));
    // 戻す
    t.SetCollides(1, 3, true);
    t.SetCollides(3, 3, true);
    CHECK(t.IsDefault());
    // 範囲外は何もしない
    t.SetCollides(-1, 4, false);
    t.SetCollides(4, 32, false);
    CHECK(t.IsDefault());
    // CollisionMask
    t.SetCollides(2, 7, false);
    CHECK((t.CollisionMask(2) & (1u << 7)) == 0u);
    CHECK((t.CollisionMask(7) & (1u << 2)) == 0u);
    CHECK((t.CollisionMask(2) & (1u << 6)) != 0u);
}

static void TestNames()
{
    LayerTable t;
    CHECK(t.Find("Enemy") == 2);
    CHECK(t.Find("enemy") == 2);       // 大文字小文字を区別しない
    CHECK(t.Find("") == -1);
    CHECK(t.Find("Nope") == -1);
    CHECK(t.FindOrIndex("Layer 9") == 9);
    CHECK(t.FindOrIndex("Layer 32") == -1);
    CHECK(t.FindOrIndex("Layer x") == -1);
    CHECK(t.SetName(9, "Wall"));
    CHECK(t.Find("wall") == 9);
    CHECK(t.DisplayName(9) == "Wall");
    CHECK(t.DisplayName(10) == "Layer 10");
    CHECK(!t.SetName(32, "Over"));
    CHECK(!t.SetName(-1, "Under"));
}

static void TestMasks()
{
    // 既定の mask = 全部から IgnoreRaycast を除いたもの
    CHECK(kDefaultQueryMask == 0xFFFFFFDFu);
    CHECK((kDefaultQueryMask & LayerBit(kIgnoreRaycast)) == 0u);
    CHECK((kDefaultQueryMask & LayerBit(kDefault)) != 0u);
    CHECK(kAllMask == 0xFFFFFFFFu);

    LayerTable t;
    std::vector<std::string> unknown;
    const uint32_t m = t.MaskOf({"Enemy", "Default", "Nope", "Layer 20"}, &unknown);
    CHECK(m == (LayerBit(2) | LayerBit(0) | LayerBit(20)));
    CHECK(unknown.size() == 1 && unknown[0] == "Nope");
    CHECK(t.MaskOf({}) == 0u);
}

static void TestRevisionAndEquality()
{
    LayerTable a, b;
    CHECK(a == b);
    a.SetName(8, "X");
    CHECK(a != b);
    const uint32_t r = a.Revision();
    a.Touch();
    CHECK(a.Revision() == r + 1);
    b.SetName(8, "X");
    CHECK(a == b);   // 版は比較に含めない
    a.Reset();
    CHECK(a.IsDefault());
}

int main()
{
    TestEncoding();
    TestDefaultsAreTheOldBehavior();
    TestMatrix();
    TestNames();
    TestMasks();
    TestRevisionAndEquality();
    std::printf("PhysicsLayersTests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
