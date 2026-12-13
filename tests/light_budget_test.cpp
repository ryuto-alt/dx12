// LightBudget（効かないライトの判定 / 上限超過警告の 1 回だけ制御）の単体テスト。GPU 不要。
#include "renderer/LightBudget.h"

#include <cmath>
#include <cstdio>
#include <limits>

using namespace dx12e::lightbudget;

static int g_failures = 0, g_checks = 0;
#define CHECK(c) do { ++g_checks; if (!(c)) { ++g_failures; std::printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

int main()
{
    // 効くライト。
    CHECK(IsLightEffective(1, 1, 1, 1, 10));
    CHECK(IsLightEffective(0, 0, 0.01f, 1, 5));      // 1 成分だけでも効く
    CHECK(IsLightEffective(1, 0, 0, 0.001f, 5));
    CHECK(IsLightEffective(-1, -1, -1, 1, 5));       // 負の明るさ（暗くするライト）は捨てない
    // 効かないライト。
    CHECK(!IsLightEffective(1, 1, 1, 0, 10));        // 強度 0
    CHECK(!IsLightEffective(0, 0, 0, 5, 10));        // 色が黒
    CHECK(!IsLightEffective(1, 1, 1, 1, 0));         // range 0
    CHECK(!IsLightEffective(1, 1, 1, 1, -3));        // range 負
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    CHECK(!IsLightEffective(nan, 1, 1, 1, 5));
    CHECK(!IsLightEffective(1, 1, 1, inf, 5));
    CHECK(!IsLightEffective(1, 1, 1, 1, nan));

    // OnceWarn: 超過した最初のフレームだけ true。
    {
        OnceWarn w;
        CHECK(!w.Update(0));
        CHECK(w.Update(3));
        for (int i = 0; i < 100; ++i) CHECK(!w.Update(3));
        // 超過が途切れても猶予の間は再警告しない。
        for (int i = 0; i < 10; ++i) CHECK(!w.Update(0));
        CHECK(!w.Update(2));
        // 猶予を超えて無くなれば、次の超過でまた 1 回出る。
        for (unsigned i = 0; i < OnceWarn::kRearmFrames; ++i) w.Update(0);
        CHECK(w.Update(1));
        CHECK(!w.Update(1));
    }

    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
