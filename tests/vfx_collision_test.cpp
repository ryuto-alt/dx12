// UnoFX の深度による衝突の試験（W2-D1 / VFX-04a。vfx_collision_test）。GPU 不要。
//   shaders/vfx/VfxCollision.hlsli の「純ロジック」の部分を、薄い HLSL 互換の shim を当ててそのまま C++ として include し、
//   本番のシェーダと同じ式を検証する（式を写して書き直さない。片方だけ直して食い違うことがない）。
//   * 法線の選び方: 段の縁で、深度が飛んだ側の標本を混ぜない（解析的な床 + 段の深度から作る）
//   * 応答: 反発 0 / 1、摩擦 1 で接線の速度 0、静止（resting）、止まる / 消す
//   * すり抜け: 1 ステップで 0.5m 動く火花が、厚み 5cm の面を抜けない（分割 1 でも 4 でも）。面の後ろを横切るだけの粒子は当たらない
//   * 平面（plane）
//   * .uvfx: collision / plane / shape depthSurface / softMode / nearFade の検証と変換
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>

#include "renderer/vfx/VfxAsset.h"

namespace
{
int g_failures = 0, g_checks = 0;
}
#define CHECK(cond)                                                          \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(cond)) {                                                       \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            ++g_failures;                                                    \
        }                                                                    \
    } while (0)

// ---------------------------------------------------------------------------
// HLSL 互換の shim（VfxCollision.hlsli の純ロジックが使う部分だけ）
// ---------------------------------------------------------------------------
namespace hlsl
{
using uint = std::uint32_t;
struct float3
{
    float x, y, z;
    float3() : x(0), y(0), z(0) {}
    float3(float a, float b, float c) : x(a), y(b), z(c) {}
};
inline float3 operator+(float3 a, float3 b) { return float3(a.x + b.x, a.y + b.y, a.z + b.z); }
inline float3 operator-(float3 a, float3 b) { return float3(a.x - b.x, a.y - b.y, a.z - b.z); }
inline float3 operator*(float3 a, float s) { return float3(a.x * s, a.y * s, a.z * s); }
inline float dot(float3 a, float3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline float3 cross(float3 a, float3 b) { return float3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x); }
inline float rsqrt(float v) { return 1.0f / std::sqrt(v); }
inline float fabsf_(float v) { return std::fabs(v); }
inline float fmaxf_(float a, float b) { return a > b ? a : b; }
#define abs(x) fabsf_(x)
#define max(a, b) fmaxf_((a), (b))
#include "../shaders/vfx/VfxCollision.hlsli"
#undef abs
#undef max

// ---- モック: カメラの原点から +z を向く。面 = z = gWallZ の無限の壁（カメラ向き）----
float gWallZ = 5.0f;
CollSample CollFetch(float3 wp)
{
    CollSample s;
    s.valid = 1u;
    s.zs = gWallZ;
    s.zp = wp.z;
    s.px = 0; s.py = 0;
    return s;
}
CollSurf CollSurface(CollSample, float3 wp)
{
    CollSurf o;
    o.spos = float3(wp.x, wp.y, gWallZ);
    o.n = float3(0.0f, 0.0f, -1.0f);
    return o;
}
} // namespace hlsl

using namespace hlsl;

namespace
{
bool Near(float a, float b, float eps = 1e-4f) { return std::fabs(a - b) <= eps; }
bool NearV(float3 a, float3 b, float eps = 1e-4f) { return Near(a.x, b.x, eps) && Near(a.y, b.y, eps) && Near(a.z, b.z, eps); }

CollParams Params()
{
    CollParams cp{};
    cp.restitution = 0.35f; cp.friction = 0.2f; cp.thickness = 0.25f; cp.radiusMul = 1.0f;
    cp.response = kCollRespBounce; cp.restSpeed = 0.05f; cp.maxSub = 4u; cp.pad = 0u;
    return cp;
}

// ---- 解析的なシーン（法線の選び方の試験用）: 床 y = 0 と、箱 [-1,1] x [0,0.5] x [0,2]。ピンホールのカメラ ----
struct Hit { bool ok; float t; float3 p; float3 n; };
const float3 kCam(0.0f, 2.0f, -6.0f);
float3 Norm3(float3 v) { return v * (1.0f / std::sqrt(dot(v, v))); }
Hit RayScene(float3 o, float3 d)
{
    Hit best{false, 1e30f, float3(), float3()};
    if (d.y < -1e-9f)   // 床
    {
        const float t = -o.y / d.y;
        if (t > 0.0f && t < best.t) best = Hit{true, t, o + d * t, float3(0.0f, 1.0f, 0.0f)};
    }
    // 箱（スラブ法）
    const float lo[3] = {-1.0f, 0.0f, 0.0f}, hi[3] = {1.0f, 0.5f, 2.0f};
    const float oo[3] = {o.x, o.y, o.z}, dd[3] = {d.x, d.y, d.z};
    float t0 = 0.0f, t1 = 1e30f;
    int axis = -1; float sgn = 0.0f;
    for (int a = 0; a < 3; ++a)
    {
        if (std::fabs(dd[a]) < 1e-12f) { if (oo[a] < lo[a] || oo[a] > hi[a]) return best; continue; }
        float ta = (lo[a] - oo[a]) / dd[a], tb = (hi[a] - oo[a]) / dd[a];
        float s = -1.0f;
        if (ta > tb) { const float tmp = ta; ta = tb; tb = tmp; s = 1.0f; }
        if (ta > t0) { t0 = ta; axis = a; sgn = s; }
        if (tb < t1) t1 = tb;
        if (t0 > t1) return best;
    }
    if (axis >= 0 && t0 > 0.0f && t0 < best.t)
    {
        float nn[3] = {0, 0, 0}; nn[axis] = sgn;
        best = Hit{true, t0, o + d * t0, float3(nn[0], nn[1], nn[2])};
    }
    return best;
}
struct Pix { bool ok; float z; float3 p; float3 n; };
Pix Shade(int u, int v)
{
    const float3 fwd = Norm3(float3(0.0f, -0.3f, 1.0f));
    const float3 right(1.0f, 0.0f, 0.0f);
    const float3 up = cross(fwd, right);
    const float f = 800.0f;
    const float3 d = Norm3(fwd + right * ((float(u) + 0.5f - 480.0f) / f) + up * (-(float(v) + 0.5f - 270.0f) / f));
    const Hit h = RayScene(kCam, d);
    if (!h.ok) return Pix{false, 1e30f, float3(), float3()};
    return Pix{true, dot(h.p - kCam, fwd), h.p, h.n};
}
float3 CamDirTo(float3 p) { return Norm3(kCam - p); }

void TestNormalSelection()
{
    // 平らな床と段の側面の中心は、素直に正しい法線
    int fu = -1, fv = -1;
    for (int v = 500; v > 300 && fu < 0; --v)
        for (int u = 60; u < 120; ++u) { const Pix a = Shade(u, v); if (a.ok && Near(a.n.y, 1.0f) && a.p.y < 0.001f) { fu = u; fv = v; break; } }
    CHECK(fu >= 0);
    auto normalAt = [&](int u, int v, bool naive) -> float3
    {
        const Pix c = Shade(u, v), xm = Shade(u - 1, v), xp = Shade(u + 1, v), ym = Shade(u, v - 1), yp = Shade(u, v + 1);
        const float3 toCam = CamDirTo(c.p);
        if (naive)
        {
            float3 n = Norm3(cross(xp.p - xm.p, yp.p - ym.p));
            if (dot(n, toCam) < 0.0f) n = float3(0, 0, 0) - n;
            return n;
        }
        return CollNormalFrom5(c.p, xm.p, xp.p, ym.p, yp.p, c.z, xm.z, xp.z, ym.z, yp.z, toCam);
    };
    CHECK(NearV(normalAt(fu, fv, false), float3(0.0f, 1.0f, 0.0f)));

    // 段の奥の縁（上面の端）: 画面の上の画素は、段の向こうの床（深度が大きく飛ぶ）。選ばない側の法線が混ざらないこと
    int eu = -1, ev = -1;
    for (int v = 120; v < 480 && eu < 0; ++v)
        for (int u = 440; u < 520; ++u)
        {
            const Pix c = Shade(u, v), up = Shade(u, v - 1);
            if (c.ok && up.ok && Near(c.n.y, 1.0f) && c.p.y > 0.49f && up.p.y < 0.01f && up.z - c.z > 0.5f) { eu = u; ev = v; break; }
        }
    CHECK(eu >= 0);
    if (eu >= 0)
    {
        const float3 good = normalAt(eu, ev, false);
        const float3 naive = normalAt(eu, ev, true);
        CHECK(NearV(good, float3(0.0f, 1.0f, 0.0f)));
        CHECK(dot(naive, float3(0.0f, 1.0f, 0.0f)) < 0.99f);   // 中心差分は縁で別の面の標本を混ぜて傾く（この試験が効いている証拠）
    }
    // 段の手前の側面（z = 0 の面。法線 (0,0,-1)）
    int su = -1, sv = -1;
    for (int v = 200; v < 480 && su < 0; ++v)
        for (int u = 400; u < 560; ++u)
        { const Pix c = Shade(u, v); if (c.ok && Near(c.n.z, -1.0f) && c.p.y > 0.2f && c.p.y < 0.3f) { su = u; sv = v; break; } }
    CHECK(su >= 0);
    if (su >= 0) CHECK(NearV(normalAt(su, sv, false), float3(0.0f, 0.0f, -1.0f)));
    // 退化（標本が全部同じ）: カメラ向き
    const float3 tc(0.0f, 0.0f, -1.0f);
    CHECK(NearV(CollNormalFrom5(float3(), float3(), float3(), float3(), float3(), 1, 1, 1, 1, 1, tc), tc));
}

void TestResponse()
{
    CollParams cp = Params();
    const float3 n(0.0f, 1.0f, 0.0f);
    const float3 v(1.0f, -2.0f, 0.5f);
    cp.restitution = 0.0f; cp.friction = 0.0f;
    CollResp r = CollRespond(v, n, cp);
    CHECK(NearV(r.vel, float3(1.0f, 0.0f, 0.5f)));
    CHECK((r.flagsAdd & kFlagCollided) != 0u && r.kill == 0u);
    cp.restitution = 1.0f;
    r = CollRespond(v, n, cp);
    CHECK(NearV(r.vel, float3(1.0f, 2.0f, 0.5f)));
    cp.friction = 1.0f;
    r = CollRespond(v, n, cp);
    CHECK(NearV(r.vel, float3(0.0f, 2.0f, 0.0f)));   // 摩擦 1 で接線の速度 0
    // 離れていく向きの接触は速度を変えない（collided だけ立つ）
    r = CollRespond(float3(0.0f, 3.0f, 0.0f), n, cp);
    CHECK(NearV(r.vel, float3(0.0f, 3.0f, 0.0f)) && (r.flagsAdd & kFlagCollided) != 0u && (r.flagsAdd & kFlagResting) == 0u);
    // 静止: 遅く、法線が上向き
    cp = Params();
    r = CollRespond(float3(0.01f, -0.02f, 0.0f), n, cp);
    CHECK((r.flagsAdd & kFlagResting) != 0u && NearV(r.vel, float3(0.0f, 0.0f, 0.0f)));
    // 法線が横向き（n.y <= 0.7）なら遅くても静止しない
    r = CollRespond(float3(0.0f, -0.02f, 0.01f), Norm3(float3(0.0f, 0.5f, 1.0f)), cp);
    CHECK((r.flagsAdd & kFlagResting) == 0u);
    // 速ければ静止しない
    r = CollRespond(float3(0.0f, -3.0f, 0.0f), n, cp);
    CHECK((r.flagsAdd & kFlagResting) == 0u && r.vel.y > 0.0f);
    // 止まる / 消す
    cp.response = kCollRespStop;
    r = CollRespond(float3(-1.0f, -1.0f, 0.0f), Norm3(float3(1.0f, 0.0f, 0.0f)), cp);
    CHECK(NearV(r.vel, float3()) && (r.flagsAdd & kFlagResting) != 0u);
    cp.response = kCollRespKill;
    r = CollRespond(float3(1.0f, -1.0f, 0.0f), n, cp);
    CHECK(r.kill == 1u);
    // flags の持ち分（bit0..7）の外は、応答が足すビットに含まれない
    CHECK((kFlagCollided | kFlagResting) == 3u && (kFlagCollisionMask & ~0xFFu) == 0u);
}

void TestSweep()
{
    gWallZ = 5.0f;
    CollParams cp = Params();
    cp.thickness = 0.05f;
    const float r = 0.01f;
    for (uint n : {1u, 2u, 4u})
    {
        // 1 ステップで 0.5m 動く火花が、厚み 5cm の面を抜けない（前 → 後ろへ貫通）
        const CollResult o = CollSweep(float3(0.0f, 0.0f, 4.8f), float3(0.0f, 0.0f, 5.3f), float3(0.0f, 0.0f, 30.0f), r, cp, n);
        CHECK(o.hit == 1u);
        CHECK(Near(o.pos.z, gWallZ - r - kCollSkin));
        CHECK((o.flagsAdd & kFlagCollided) != 0u && o.vel.z < 0.0f);   // カメラ側へ跳ね返る
    }
    // 面の後ろ（遠く）を横切るだけの粒子は当たらない（前の標本が「手前」でないので、厚みを足さない）
    CollResult o = CollSweep(float3(-0.5f, 0.0f, 8.0f), float3(0.5f, 0.0f, 8.0f), float3(30.0f, 0.0f, 0.0f), r, cp, 4u);
    CHECK(o.hit == 0u);
    // 手前にいて近づかない粒子も当たらない
    o = CollSweep(float3(0.0f, 0.0f, 4.0f), float3(0.0f, 0.0f, 4.1f), float3(0.0f, 0.0f, 1.0f), r, cp, 1u);
    CHECK(o.hit == 0u && NearV(o.pos, float3(0.0f, 0.0f, 4.1f)));
    // 面の手前から、面の後ろ 1m まで進む: 手前からの貫通は、進んだ距離ぶん厚みを足すので当たる。ただし最初から面の後ろにいる粒子は当たらない
    o = CollSweep(float3(0.0f, 0.0f, 6.0f), float3(0.0f, 0.0f, 6.5f), float3(0.0f, 0.0f, 1.0f), r, cp, 4u);
    CHECK(o.hit == 0u);
    // 通常の厚み内（面の中にいる）粒子は当たる
    o = CollSweep(float3(0.0f, 0.0f, 5.0f), float3(0.0f, 0.0f, 5.02f), float3(0.0f, 0.0f, 1.0f), r, cp, 1u);
    CHECK(o.hit == 1u);
    // 応答の係数が掃引でも効く: 反発 0、摩擦 1 → 当たった粒子は止まる
    cp.restitution = 0.0f; cp.friction = 1.0f;
    o = CollSweep(float3(0.0f, 0.0f, 4.8f), float3(0.1f, 0.0f, 5.3f), float3(1.0f, 0.0f, 30.0f), r, cp, 2u);
    CHECK(o.hit == 1u && NearV(o.vel, float3()));
    // 深度が無い（valid = 0）なら何もしない
    cp = Params();
    // （モックは常に valid。valid = 0 の経路は HLSL の CollFetch の早期 return で、掃引は continue するだけ）
}

void TestPlane()
{
    CollParams cp = Params();
    const float r = 0.01f;
    CollResult o = CollPlaneHit(float3(0.0f, 0.005f, 0.0f), float3(0.0f, -3.0f, 0.0f), r, float3(0.0f, 1.0f, 0.0f), 0.0f, cp);
    CHECK(o.hit == 1u && Near(o.pos.y, 0.005f + (r - 0.005f + kCollSkin)) && o.vel.y > 0.0f);
    o = CollPlaneHit(float3(0.0f, 0.5f, 0.0f), float3(0.0f, -3.0f, 0.0f), r, float3(0.0f, 1.0f, 0.0f), 0.0f, cp);
    CHECK(o.hit == 0u);
    // d: 面は n・p + d = 0。y = 2 の床（d = -2）
    o = CollPlaneHit(float3(0.0f, 1.0f, 0.0f), float3(0.0f, -1.0f, 0.0f), r, float3(0.0f, 1.0f, 0.0f), -2.0f, cp);
    CHECK(o.hit == 1u && o.pos.y > 2.0f);
    // 静止を支えているか（CollStillSupported）
    CollSample s; s.valid = 1u; s.zs = 5.0f; s.zp = 4.99f; s.px = 0; s.py = 0;
    CHECK(CollStillSupported(s, 0.01f, cp) == 1u);
    s.zp = 4.0f;   // 面が 1m 後ろ: 支えていない
    CHECK(CollStillSupported(s, 0.01f, cp) == 0u);
    s.valid = 0u;
    CHECK(CollStillSupported(s, 0.01f, cp) == 0u);
}

void TestAsset()
{
    using namespace dx12e::vfx;
    auto parse = [](const char* update, const char* init, const char* render) -> ParseResult
    {
        const std::string text = std::string(R"({ "uvfx": 1, "name": "t", "emitters": [ { "name": "e", "maxParticles": 64,
            "spawn": { "rate": 10 }, "init": [)") + init + R"(], "update": [)" + update + R"(], "render": )" + render + R"( } ] })";
        return ParseUvfx(text);
    };
    const char* kInit = R"({ "module": "shape", "kind": "point" })";
    const char* kRender = R"({ "kind": "sprite" })";

    ParseResult r = parse(R"({ "module": "gravity" }, { "module": "plane", "normal": [0, 2, 0], "d": -4 }, { "module": "collision", "response": "stop", "maxSteps": 3 })", kInit, kRender);
    CHECK(r.ok);
    if (r.ok)
    {
        CompiledEmitter ce; std::string err;
        CHECK(CompileEmitter(r.asset.emitters[0], ce, err));
        CHECK(ce.update.size() == 3);
        const GOp& pl = ce.update[1];
        CHECK(pl.op == kOpPlane && Near(pl.a[1], 1.0f) && Near(pl.b[0], -2.0f));   // 法線を正規化したぶん d も割る
        const GOp& co = ce.update[2];
        CHECK(co.op == kOpCollide && Near(co.a[0], 0.35f) && Near(co.a[1], 0.2f) && Near(co.a[2], 0.25f));
        CHECK(Near(co.b[0], 1.0f) && Near(co.b[1], 1.0f) && Near(co.b[2], 0.05f) && Near(co.b[3], 3.0f));
        // 書き出し → 読み込みで同じ
        const std::string s1 = SerializeUvfx(r.asset);
        const ParseResult r2 = ParseUvfx(s1);
        CHECK(r2.ok && SerializeUvfx(r2.asset) == s1);
    }
    // collision は update の最後 / 1 個 / plane は collision の前で 4 枚まで・collision が要る
    CHECK(!parse(R"({ "module": "collision" }, { "module": "gravity" })", kInit, kRender).ok);
    CHECK(!parse(R"({ "module": "collision" }, { "module": "collision" })", kInit, kRender).ok);
    CHECK(!parse(R"({ "module": "plane" })", kInit, kRender).ok);
    CHECK(!parse(R"({ "module": "plane" }, { "module": "plane" }, { "module": "plane" }, { "module": "plane" }, { "module": "plane" }, { "module": "collision" })", kInit, kRender).ok);
    CHECK(parse(R"({ "module": "plane" }, { "module": "plane" }, { "module": "plane" }, { "module": "plane" }, { "module": "collision" })", kInit, kRender).ok);
    CHECK(!parse(R"({ "module": "collision", "maxSteps": 2.5 })", kInit, kRender).ok);
    CHECK(!parse(R"({ "module": "collision", "maxSteps": 5 })", kInit, kRender).ok);
    CHECK(!parse(R"({ "module": "collision", "restitution": 1.5 })", kInit, kRender).ok);
    CHECK(!parse(R"({ "module": "plane", "normal": [0, 0, 0] }, { "module": "collision" })", kInit, kRender).ok);
    // shape depthSurface: 半寸法は size
    r = parse(R"({ "module": "gravity" })", R"({ "module": "shape", "kind": "depthSurface", "size": [1.5, 0.5, 2] })", kRender);
    CHECK(r.ok);
    if (r.ok)
    {
        CompiledEmitter ce; std::string err;
        CHECK(CompileEmitter(r.asset.emitters[0], ce, err));
        CHECK(ce.init[0].op == kOpShape && Near(ce.init[0].a[0], 5.0f) && Near(ce.init[0].b[0], 1.5f) && Near(ce.init[0].b[2], 2.0f));
    }
    // render: softMode / softContrast / nearFade
    r = parse("", kInit, R"({ "kind": "sprite", "softMode": "contrast", "softContrast": 3, "nearFade": [0.2, 0.5] })");
    CHECK(r.ok);
    if (r.ok)
    {
        const RenderDesc& rd = r.asset.emitters[0].render;
        CHECK(rd.softMode == SoftMode::Contrast && Near(rd.softContrast, 3.0f) && Near(rd.nearFadeStart, 0.2f) && Near(rd.nearFadeLen, 0.5f));
        const std::string s1 = SerializeUvfx(r.asset);
        const ParseResult r2 = ParseUvfx(s1);
        CHECK(r2.ok && SerializeUvfx(r2.asset) == s1 && r2.asset.emitters[0].render.softMode == SoftMode::Contrast);
    }
    // 既定のままなら新しいキーを書かない（既存のアセットの書き出しを変えない）
    r = parse("", kInit, kRender);
    CHECK(r.ok);
    if (r.ok)
    {
        const RenderDesc& rd = r.asset.emitters[0].render;
        CHECK(rd.softMode == SoftMode::Linear && Near(rd.nearFadeStart, 0.1f) && Near(rd.nearFadeLen, 0.3f));
        const std::string s1 = SerializeUvfx(r.asset);
        CHECK(s1.find("softMode") == std::string::npos && s1.find("nearFade") == std::string::npos && s1.find("softContrast") == std::string::npos);
    }
    CHECK(!parse("", kInit, R"({ "kind": "sprite", "softMode": "foggy" })").ok);
    CHECK(!parse("", kInit, R"({ "kind": "sprite", "nearFade": [0.2] })").ok);
    CHECK(!parse("", kInit, R"({ "kind": "sprite", "softContrast": 0 })").ok);
}
} // namespace

int main()
{
    TestNormalSelection();
    TestResponse();
    TestSweep();
    TestPlane();
    TestAsset();
    std::printf("vfx_collision_test: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
