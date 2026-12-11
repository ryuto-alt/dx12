// FallbackLightSelect（クラスタードを使わないビューのライト選択）の単体テスト。GPU 不要。
#include "renderer/FallbackLightSelect.h"

#include <cmath>
#include <cstdio>
#include <vector>

using namespace dx12e;
using namespace dx12e::fallbacklight;

static int g_failures = 0, g_checks = 0;
#define CHECK(c) do { ++g_checks; if (!(c)) { ++g_failures; std::printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

// 行ベクトル規約の LH 透視（原点・+Z 向き）。M = proj（view は単位）。
static void Persp(float out[16], float fovY, float aspect, float zn, float zf)
{
    const float h = 1.0f / std::tan(fovY * 0.5f);
    for (int i = 0; i < 16; ++i) out[i] = 0.0f;
    out[0]  = h / aspect;
    out[5]  = h;
    out[10] = zf / (zf - zn);
    out[11] = 1.0f;
    out[14] = -zn * zf / (zf - zn);
}

// 正射（LH、幅 w 高さ h、0..1 深度）。
static void Ortho(float out[16], float w, float h, float zn, float zf)
{
    for (int i = 0; i < 16; ++i) out[i] = 0.0f;
    out[0]  = 2.0f / w;
    out[5]  = 2.0f / h;
    out[10] = 1.0f / (zf - zn);
    out[14] = -zn / (zf - zn);
    out[15] = 1.0f;
}

int main()
{
    const float cam[3] = {0, 0, 0};
    float vp[16];
    Persp(vp, 1.2f, 16.0f / 9.0f, 0.1f, 100.0f);
    const Frustum fr = ExtractFrustum(vp);
    u32 out[64];

    // 1) 65 灯。配列の後ろ（添字 64）にカメラ直前の近いライト。残りは遠い（z=50..）。
    {
        std::vector<LightSphere> L;
        for (int i = 0; i < 64; ++i) L.push_back({0.0f, 0.0f, 20.0f + static_cast<float>(i), 5.0f, 1.0f});
        L.push_back({0.0f, 0.0f, 3.0f, 2.0f, 1.0f});   // 添字 64: 近い
        const u32 n = SelectFallbackLights(L.data(), static_cast<u32>(L.size()), fr, cam, 64, out);
        CHECK(n == 64);
        bool has64 = false, hasFarthest = false;
        for (u32 i = 0; i < n; ++i) { if (out[i] == 64) has64 = true; if (out[i] == 63) hasFarthest = true; }
        CHECK(has64);            // 後ろにあっても近いので選ばれる
        CHECK(!hasFarthest);     // 一番遠い 1 灯が落ちる
        for (u32 i = 1; i < n; ++i) CHECK(out[i - 1] < out[i]);   // 昇順
    }

    // 2) 視錐台の外（背後・横の遠く）は除かれる。
    {
        std::vector<LightSphere> L = {
            {0, 0, 10, 2, 1},       // 中
            {0, 0, -10, 2, 1},      // 背後
            {500, 0, 10, 2, 1},     // 横の遠く
            {0, 0, 200, 2, 1},      // far の外
        };
        const u32 n = SelectFallbackLights(L.data(), 4, fr, cam, 64, out);
        CHECK(n == 1 && out[0] == 0);
    }

    // 3) 64 以下なら全部入る（元の配列順）。
    {
        std::vector<LightSphere> L;
        for (int i = 0; i < 40; ++i) L.push_back({static_cast<float>(i % 5), 0.0f, 5.0f + static_cast<float>(i), 3.0f, 1.0f});
        const u32 n = SelectFallbackLights(L.data(), 40, fr, cam, 64, out);
        CHECK(n == 40);
        for (u32 i = 0; i < n; ++i) CHECK(out[i] == i);
    }

    // 4) 同じ距離なら明るい方が残る。
    {
        std::vector<LightSphere> L;
        for (int i = 0; i < 65; ++i) L.push_back({0, 0, 10, 2, 1.0f});
        L[30].brightness = 9.0f;
        L[64].brightness = 0.1f;   // 一番暗い 1 灯が落ちる
        const u32 n = SelectFallbackLights(L.data(), 65, fr, cam, 64, out);
        CHECK(n == 64);
        bool has30 = false, has64 = false;
        for (u32 i = 0; i < n; ++i) { if (out[i] == 30) has30 = true; if (out[i] == 64) has64 = true; }
        CHECK(has30 && !has64);
    }

    // 5) カメラが球の内側なら距離 0（近い順の先頭扱い）。
    {
        std::vector<LightSphere> L;
        for (int i = 0; i < 64; ++i) L.push_back({0, 0, 5.0f + static_cast<float>(i) * 0.5f, 0.5f, 1.0f});
        L.push_back({0, 0, 1.0f, 3.0f, 1.0f});   // カメラを包む球
        const u32 n = SelectFallbackLights(L.data(), 65, fr, cam, 64, out);
        bool has64 = false;
        for (u32 i = 0; i < n; ++i) if (out[i] == 64) has64 = true;
        CHECK(n == 64 && has64);
    }

    // 6) 正射ビューでも動く。
    {
        float ov[16];
        Ortho(ov, 20.0f, 20.0f, 0.1f, 50.0f);
        const Frustum fo = ExtractFrustum(ov);
        std::vector<LightSphere> L;
        for (int i = 0; i < 64; ++i) L.push_back({0.0f, 0.0f, 30.0f + static_cast<float>(i) * 0.1f, 1.0f, 1.0f});
        L.push_back({5.0f, 0.0f, 2.0f, 1.0f, 1.0f});      // 64: 近い
        L.push_back({100.0f, 0.0f, 2.0f, 1.0f, 1.0f});    // 65: 横に外れる
        const u32 n = SelectFallbackLights(L.data(), 66, fo, cam, 64, out);
        bool has64 = false, has65 = false;
        for (u32 i = 0; i < n; ++i) { if (out[i] == 64) has64 = true; if (out[i] == 65) has65 = true; }
        CHECK(n == 64 && has64 && !has65);
    }

    // 7) range 0 のライトは除く。
    {
        std::vector<LightSphere> L = {{0, 0, 5, 0.0f, 1.0f}, {0, 0, 5, 1.0f, 1.0f}};
        const u32 n = SelectFallbackLights(L.data(), 2, fr, cam, 64, out);
        CHECK(n == 1 && out[0] == 1);
    }
    // 8) 視錐台と交わった灯数（切る前）を返す。外れたものと range 0 は数えない。
    {
        std::vector<LightSphere> L;
        for (int i = 0; i < 70; ++i) L.push_back({0, 0, 5.0f + static_cast<float>(i) * 0.5f, 0.5f, 1.0f});
        L.push_back({500.0f, 0, 5, 1.0f, 1.0f});   // 外れる
        L.push_back({0, 0, 5, 0.0f, 1.0f});        // range 0
        u32 cand = 0;
        const u32 n = SelectFallbackLights(L.data(), static_cast<u32>(L.size()), fr, cam, 64, out, &cand);
        CHECK(n == 64 && cand == 70);
    }

    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
