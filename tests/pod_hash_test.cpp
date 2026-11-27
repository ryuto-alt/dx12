// パディングを除いた構造体の指紋（scene/PodHash.h。SceneSettingsHash.h が使う）の単体テスト。
//   ・パディングに別のゴミが入っていても指紋が同じ（Play → Stop でシーンを読み直しただけで「未保存」にならない）
//   ・メンバーの値を 1 つ変えれば指紋が変わる（偽陰性を作らない）
//   ・穴の数が想定どおり（最適化が既定構築を定数イメージで置き換えて、穴を見つけ損ねる事故を検出する）
#include "scene/PodHash.h"

#include "renderer/SSAOSettings.h"
#include "renderer/ContactShadowSettings.h"
#include "renderer/NormalFilterSettings.h"
#include "renderer/ShadingSettings.h"
#include "renderer/ShadowPcssSettings.h"
#include "renderer/SsrSettings.h"
#include "renderer/SsgiSettings.h"
#include "renderer/RtSettings.h"
#include "renderer/TaaSettings.h"
#include "renderer/atmosphere/AtmosphereSettings.h"

#include <cstdio>
#include <cstring>
#include <new>

using namespace dx12e;
using namespace dx12e::settingshash;

namespace
{
int g_checks = 0, g_failures = 0;
#define CHECK(cond, ...)                                                       \
    do {                                                                       \
        ++g_checks;                                                            \
        if (!(cond)) {                                                         \
            ++g_failures;                                                      \
            std::printf("FAIL %s:%d  %s  ", __FILE__, __LINE__, #cond);        \
            std::printf(__VA_ARGS__);                                          \
            std::printf("\n");                                                 \
        }                                                                      \
    } while (0)

template <class T>
std::uint64_t HashOf(const T& s)
{
    std::uint64_t v = 1469598103934665603ull;
    MixPod(v, s);
    return v;
}

// 既定値のメンバーで、パディングだけ fill で埋めた T のバイト列を作る（メンバーは既定メンバー初期化子が書く）。
template <class T>
void MakeWithPadding(unsigned char* buf, unsigned char fill)
{
    std::memset(buf, fill, sizeof(T));
    ::new (static_cast<void*>(buf)) T;
}

template <class T>
void TestType(const char* name)
{
    alignas(T) unsigned char a[sizeof(T)];
    alignas(T) unsigned char b[sizeof(T)];
    MakeWithPadding<T>(a, 0xA5);
    MakeWithPadding<T>(b, 0x5A);
    const T& ta = *reinterpret_cast<const T*>(a);
    const T& tb = *reinterpret_cast<const T*>(b);
    CHECK(HashOf(ta) == HashOf(tb), "%s: パディングのゴミが違っても指紋は同じ", name);
    const size_t pad = PaddingBytes<T>();
    CHECK(pad < sizeof(T), "%s: 全バイトが穴扱いになっていない（%zu / %zu）", name, pad, sizeof(T));
    // メンバーのバイトを 1 つずつ反転: 穴でないバイトは必ず指紋が変わる。穴のバイトは変わらない。
    const std::vector<unsigned char>& keep = KeepMask<T>();
    int wrong = 0;
    for (size_t i = 0; i < sizeof(T); ++i)
    {
        alignas(T) unsigned char c[sizeof(T)];
        std::memcpy(c, a, sizeof(T));
        c[i] ^= 0xFF;
        const bool changed = HashOf(*reinterpret_cast<const T*>(c)) != HashOf(ta);
        if (changed != (keep[i] != 0)) ++wrong;
    }
    CHECK(wrong == 0, "%s: バイト反転と指紋の変化が一致しない（%d 件）", name, wrong);
    std::printf("  %-22s size=%3zu padding=%2zu\n", name, sizeof(T), pad);
}

struct AllFloats { float a = 1, b = 2, c = 3; };
struct BoolThenFloat { bool on = true; float v = 0.5f; };
} // namespace

int main()
{
    // 想定どおりの穴の数（SSAOSettings: bool + 穴 3 / ... / bool, bool + 穴 2 = 5）
    CHECK(PaddingBytes<AllFloats>() == 0, "穴の無い構造体は全バイトを混ぜる");
    CHECK(PaddingBytes<BoolThenFloat>() == 3, "bool + float の穴は 3 バイト");
    CHECK(PaddingBytes<SSAOSettings>() == 5, "SSAOSettings の穴は 5 バイト: %zu", PaddingBytes<SSAOSettings>());

    TestType<AllFloats>("AllFloats");
    TestType<BoolThenFloat>("BoolThenFloat");
    TestType<SSAOSettings>("SSAOSettings");
    TestType<ContactShadowSettings>("ContactShadowSettings");
    TestType<NormalFilterSettings>("NormalFilterSettings");
    TestType<ShadingSettings>("ShadingSettings");
    TestType<ShadowPcssSettings>("ShadowPcssSettings");
    TestType<SsrSettings>("SsrSettings");
    TestType<SsgiSettings>("SsgiSettings");
    TestType<RtSettings>("RtSettings");
    TestType<TaaSettings>("TaaSettings");
    TestType<AtmosphereSettings>("AtmosphereSettings");

    // 値の変更は指紋に出る
    SSAOSettings s0, s1;
    s1.radius += 0.25f;
    CHECK(HashOf(s0) != HashOf(s1), "メンバーを変えたら指紋が変わる");
    s1 = s0;
    s1.multiBounce = !s1.multiBounce;
    CHECK(HashOf(s0) != HashOf(s1), "bool メンバーを変えたら指紋が変わる");

    std::printf("pod_hash_test: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
