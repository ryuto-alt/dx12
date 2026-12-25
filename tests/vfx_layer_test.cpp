// UnoFX の layers / lights / events（docs/VFX_LAYERS.md）の読み書き・検証・時刻・明るさ・3D ノイズ。GPU 不要。
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "renderer/vfx/VfxAsset.h"
#include "renderer/vfx/VfxCapture.h"
#include "renderer/vfx/VfxLayerMath.h"
#include "renderer/vfx/VfxLightGridMath.h"
#include "renderer/vfx/VfxLightShadow.h"
#include "renderer/vfx/VfxNoise.h"
#include "renderer/vfx/VfxScreenMath.h"

using namespace dx12e;
using namespace dx12e::vfx;

namespace
{
int g_checks = 0, g_failures = 0;
#define CHECK(cond)                                                     \
    do {                                                                \
        ++g_checks;                                                     \
        if (!(cond)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_failures; } \
    } while (0)

bool Near(float a, float b, float e = 1.0e-4f) { return std::fabs(a - b) <= e; }
// 失敗し、エラー文に場所（と理由）が入っている
bool Fails(const std::string& text, const char* where)
{
    const ParseResult r = ParseUvfx(text);
    const bool ok = !r.ok && r.error.find(where) != std::string::npos;
    if (!ok) std::printf("  ok=%d error='%s' (期待: %s)\n", r.ok ? 1 : 0, r.error.c_str(), where);
    return ok;
}
std::string Layer(const std::string& body) { return R"({"uvfx":1,"layers":[{"shader":"ShockRing"},{"shader":"ShockRing",)" + body + "}]}"; }

const char* kFull = R"({
  "uvfx": 1, "name": "x", "duration": 1.2, "loop": false,
  "layers": [ { "name": "blade", "shader": "SlashArc", "grid": [96, 8], "instances": 2, "blend": "alpha", "start": 0.1, "duration": 0.5,
    "offset": [0, 1, 0], "rotate": [10, 20, 30], "scale": [1, 2, 1], "intensity": 4.0, "envelope": [[0, 0], [0.1, 1], [1, 0]],
    "softDistance": 0.3, "order": 120, "resolution": "half", "bounds": 3.0, "colorA": [0.1, 0.5, 1.6], "colorB": [1, 0.7, 0.2, 0.5],
    "params": { "p0": [1.5, 0.25], "p7": [0, 0, 0, 9] } } ],
  "lights": [ { "offset": [0, 0.5, 0], "color": [1, 0.5, 0.25], "intensity": 6, "range": 7, "radius": 0.3, "specular": 1, "envelope": [[0, 1], [1, 0]], "flicker": { "amount": 0.25, "speed": 9 } } ],
  "events": [ { "t": 0.5, "name": "late" }, { "t": 0.25, "name": "hit", "offset": [0, 0, 1.25], "radius": 1.75 } ]
})";
} // namespace

int main()
{
    // 枚数の上限
    {
        std::string many = R"({"uvfx":1,"layers":[{"shader":"ShockRing"})";
        for (u32 i = 1; i < kMaxLayersPerAsset; ++i) many += R"(,{"shader":"ShockRing"})";
        CHECK(kMaxLayersPerAsset == 24 && ParseUvfx(many + "]}").ok);
        CHECK(Fails(many + R"(,{"shader":"ShockRing"}]})", "layers"));
    }
    // 立体の重さの上限
    {
        const auto one = BudgetVolumes({ { 1, 1.0f }, { 1, 1.0f } });   // 1 つのエフェクトだけなら、上限を超えていても下げない
        CHECK(one[0] == 1.0f && one[1] == 1.0f);
        const auto few = BudgetVolumes({ { 1, 0.15f }, { 2, 0.15f } });
        CHECK(few[0] == 1.0f && few[1] == 1.0f);
        std::vector<VolumeLoad> many;
        for (u64 i = 0; i < 8; ++i) many.push_back({ i, 0.5f - 0.05f * float(i) });
        const auto q = BudgetVolumes(many);
        for (size_t i = 1; i < q.size(); ++i) CHECK(q[i] <= q[i - 1] && q[i] >= kVolumeMinQuality);   // 小さいものから先に下がる
        many[7].heat = 1.0f;                                       // 一番小さくても、炎は煙が下げきるまで変えない
        const auto fire = BudgetVolumes(many);
        CHECK(fire[7] == 1.0f && fire[6] < 1.0f);
        for (auto& m : many) m.heat = 1.0f;
        for (float f : BudgetVolumes(many)) CHECK(f >= kVolumeMinFire && f < 1.0f);
        // 3 つ目が少しずつ加わる間も、火が消えて煙に変わる間も、画質は飛ばない
        std::vector<VolumeLoad> two = { { 1, 0.8f }, { 2, 0.7f }, { 3, 0.6f, 0.0f, 0.0f } };
        auto prev = BudgetVolumes(two);
        for (int s = 1; s <= 200; ++s)
        {
            two[2].ramp = float(s) / 200.0f;
            const auto now = BudgetVolumes(two);
            for (size_t i = 0; i < now.size(); ++i) CHECK(std::fabs(now[i] - prev[i]) < 0.05f);
            float ms = 0.0f; for (size_t i = 0; i < now.size(); ++i) ms += VolumeCostMs(two[i].cover) * two[i].ramp * VolumeCostScale(now[i]);
            CHECK(ms <= kVolumeBudgetMs * 1.01f);
            prev = now;
        }
        two[0].heat = 1.0f; prev = BudgetVolumes(two);
        for (int s = 1; s <= 200; ++s)
        {
            two[0].heat = 1.0f - float(s) / 200.0f;
            const auto now = BudgetVolumes(two);
            for (size_t i = 0; i < now.size(); ++i) CHECK(std::fabs(now[i] - prev[i]) < 0.05f);
            prev = now;
        }
    }
    // 焼いた立体のパス
    {
        const ParseResult r = ParseUvfx(Layer(R"("volume":"engine/vfx2/volumes/e1.uvol")"));
        CHECK(r.ok && r.warnings.empty() && r.asset.layers[0].volume.empty() && r.asset.layers[1].volume == "engine/vfx2/volumes/e1.uvol");
        const std::string text = SerializeUvfx(r.asset);
        const ParseResult again = ParseUvfx(text);
        CHECK(again.ok && again.asset.layers[1].volume == r.asset.layers[1].volume && text.find("\"volume\"") == text.rfind("\"volume\""));   // 無いレイヤーには書かない
        CHECK(Fails(Layer(R"("volume":"a.dds")"), "layers[1]") && Fails(Layer(R"("volume":"../a.uvol")"), "layers[1]") && Fails(Layer(R"("volume":3)"), "layers[1]"));
    }
    // 読み込み
    {
        const ParseResult r = ParseUvfx(kFull);
        CHECK(r.ok && r.warnings.empty());
        if (!r.ok) { std::printf("%s\n", r.error.c_str()); return 1; }
        const VfxAsset& a = r.asset;
        CHECK(a.emitters.empty() && a.layers.size() == 1 && a.lights.size() == 1 && a.events.size() == 2 && a.HasExtras());
        const LayerDesc& l = a.layers[0];
        CHECK(l.shader == "SlashArc" && l.gridU == 96 && l.gridV == 8 && l.instances == 2 && l.blend == LayerBlend::Alpha && l.resolution == Resolution::Half);
        CHECK(l.order == 120 && Near(l.colorA[2], 1.6f) && Near(l.colorA[3], 1.0f) && Near(l.colorB[3], 0.5f) && l.envelope.size() == 3);
        CHECK(Near(l.params[0][0], 1.5f) && Near(l.params[0][1], 0.25f) && l.params[0][2] == 0.0f && l.params[7][3] == 9.0f);
        CHECK(Near(a.lights[0].radius, 0.3f) && Near(a.lights[0].specular, 1.0f));
        CHECK(Near(a.lights[0].flickerAmount, 0.25f) && Near(a.lights[0].flickerSpeed, 9.0f));
        CHECK(a.events[0].name == "hit" && a.events[1].name == "late");   // t の順
        // 往復しても正規形は同じ
        const std::string s = SerializeUvfx(a);
        const ParseResult r2 = ParseUvfx(s);
        CHECK(r2.ok && r2.warnings.empty() && SerializeUvfx(r2.asset) == s);
    }
    // 無いファイルの正規形にはキーが出ない。粒子も形も光も無いものは従来どおりエラー
    {
        const ParseResult r = ParseUvfx(R"({"uvfx":1,"emitters":[{"name":"a"}]})");
        CHECK(r.ok && !r.asset.HasExtras());
        const std::string s = SerializeUvfx(r.asset);
        CHECK(s.find("layers") == std::string::npos && s.find("lights") == std::string::npos && s.find("events") == std::string::npos);
        CHECK(Fails(R"({"uvfx":1})", "emitters"));
        CHECK(Fails(R"({"uvfx":1,"emitters":[],"events":[{"t":0,"name":"a"}]})", "emitters"));
        CHECK(ParseUvfx(R"({"uvfx":1,"lights":[{}]})").ok);
        CHECK(SerializeUvfx(ParseUvfx(R"({"uvfx":1,"lights":[{}]})").asset).find("radius") == std::string::npos);
        CHECK(Fails(R"({"uvfx":1,"lights":[{"specular":2}]})", "lights[0].specular"));
    }
    // 検証（場所つき）
    CHECK(Fails(R"({"uvfx":1,"layers":[{"name":"a"}]})", "layers[0].shader"));
    CHECK(Fails(R"({"uvfx":1,"layers":[{"shader":"../evil"}]})", "layers[0].shader"));
    CHECK(Fails(R"({"uvfx":1,"layers":{}})", "layers は配列"));
    CHECK(Fails(Layer(R"("blend":"multiply")"), "layers[1].blend"));
    CHECK(Fails(Layer(R"("blend":"solid","resolution":"half")"), "layers[1].resolution"));
    CHECK(Fails(Layer(R"("grid":[0,4])"), "layers[1].grid"));
    CHECK(Fails(Layer(R"("grid":[1024,1024])"), "layers[1].grid"));
    CHECK(ParseUvfx(Layer(R"("instances":1024)")).ok);
    CHECK(Fails(Layer(R"("instances":1025)"), "layers[1].instances"));
    CHECK(Fails(Layer(R"("scale":[1,0,1])"), "layers[1].scale"));
    CHECK(Fails(Layer(R"("envelope":[[0.5,1],[0.2,1]])"), "layers[1].envelope"));
    CHECK(Fails(Layer(R"("params":{"p3":[1,2,3,4,5]})"), "layers[1].params.p3"));
    CHECK(Fails(Layer(R"("intensity":-1)"), "layers[1].intensity"));
    CHECK(Fails(R"({"uvfx":1,"lights":[{"range":0}]})", "lights[0].range"));
    CHECK(Fails(R"({"uvfx":1,"lights":[{"flicker":{"amount":2}}]})", "lights[0].flicker.amount"));
    CHECK(Fails(R"({"uvfx":1,"lights":[{},{},{},{},{},{},{},{},{}]})", "lights は 8"));
    CHECK(Fails(R"({"uvfx":1,"lights":[{}],"events":[{"name":"a"}]})", "events[0].t"));
    CHECK(Fails(R"({"uvfx":1,"lights":[{}],"events":[{"t":1}]})", "events[0].name"));
    {
        const ParseResult r = ParseUvfx(Layer(R"("zzz":1,"params":{"p9":[1]})"));
        CHECK(r.ok && r.warnings.size() == 2);
        CHECK(ParseUvfx(R"({"uvfx":1,"loop":false,"duration":1,"layers":[{"shader":"A","start":0.5,"duration":1}]})").warnings.size() == 1);
    }
    // ゆがみと画面の反応の書式
    {
        const ParseResult d = ParseUvfx(Layer(R"("blend":"distort")"));
        CHECK(d.ok && d.asset.layers[1].blend == LayerBlend::Distort && SerializeUvfx(d.asset).find("distort") != std::string::npos);
        CHECK(Fails(Layer(R"("blend":"distort","resolution":"half")"), "layers[1].resolution"));
        const ParseResult r = ParseUvfx(R"({"uvfx":1,"screen":[{"type":"shake","t":0.1,"duration":0.4,"amount":1.5,"radius":20,"speed":30,"offset":[0,1,0]},
            {"type":"flash","color":[1,0.5,0.25],"envelope":[[0,1],[1,0]]},{"type":"timeScale","amount":0.9}]})");
        CHECK(r.ok && r.warnings.empty() && r.asset.HasExtras() && r.asset.screen.size() == 3);
        CHECK(r.asset.screen[0].type == ScreenType::Shake && Near(r.asset.screen[0].radius, 20.0f) && Near(r.asset.screen[0].speed, 30.0f) && Near(r.asset.screen[0].offset[1], 1.0f));
        const std::string s = SerializeUvfx(r.asset);
        CHECK(ParseUvfx(s).ok && ParseUvfx(s).warnings.empty() && SerializeUvfx(ParseUvfx(s).asset) == s);
        CHECK(SerializeUvfx(ParseUvfx(R"({"uvfx":1,"lights":[{}]})").asset).find("screen") == std::string::npos);
        CHECK(Fails(R"({"uvfx":1,"screen":[{}]})", "screen[0].type"));
        CHECK(Fails(R"({"uvfx":1,"screen":[{"type":"zoom"}]})", "screen[0].type"));
        CHECK(Fails(R"({"uvfx":1,"screen":[{"type":"shake","duration":0}]})", "screen[0].duration"));
        CHECK(ParseUvfx(R"({"uvfx":1,"screen":[{"type":"flash","t":0},{"type":"flash","t":0.2},{"type":"flash","t":0.4},{"type":"flash","t":0.6}]})").warnings.size() == 1);
        CHECK(ParseUvfx(R"({"uvfx":1,"screen":[{"type":"flash","t":0},{"type":"flash","t":0.4},{"type":"flash","t":0.8},{"type":"flash","t":1.2}]})").warnings.empty());
    }
    // lights[].castShadow: 明るい順に 2 つ。入れ替わる瞬間は影の濃さが 0
    {
        const ParseResult p = ParseUvfx(R"({"uvfx":1,"lights":[{"castShadow":true},{}]})");
        CHECK(p.ok && p.warnings.empty() && p.asset.lights[0].castShadow && !p.asset.lights[1].castShadow);
        CHECK(Fails(R"({"uvfx":1,"lights":[{"castShadow":1}]})", "lights[0].castShadow"));
        auto pick = [](std::vector<float> s) { std::vector<ShadowCandidate> c; for (size_t i = 0; i < s.size(); ++i) c.push_back({ s[i], static_cast<u32>(i + 1), i, 0.0f }); PickShadowLights(c); return c; };
        CHECK(pick({}).empty() && pick({ 3.0f }).size() == 1 && pick({ 3.0f })[0].strength == 1.0f);
        const auto a = pick({ 1.0f, 9.0f, 5.0f });
        CHECK(a.size() == 2 && a[0].light == 1 && a[1].light == 2 && a[0].strength == 1.0f && a[1].strength == 1.0f);
        const auto b = pick({ 9.0f, 5.0f, 5.0f });
        CHECK(b.size() == 1 && b[0].light == 0);
        const auto m = pick({ 9.0f, 5.35f, 5.0f });
        CHECK(m.size() == 2 && m[1].strength > 0.1f && m[1].strength < 0.9f);
        CHECK(ShadowScore(5.0f, 8.0f, 4.0f) == 40.0f && ShadowScore(5.0f, 8.0f, 80.0f) < 5.0f);
    }
    // lights[].rise: 置いてからの時間で 1 回だけ立ち上がる。書かなければ倍率はちょうど 1
    {
        const ParseResult p = ParseUvfx(R"({"uvfx":1,"lights":[{"rise":0.4},{}]})");
        CHECK(p.ok && p.warnings.empty() && Near(p.asset.lights[0].rise, 0.4f) && p.asset.lights[1].rise == 0.0f);
        const std::string s = SerializeUvfx(p.asset);
        const ParseResult q = ParseUvfx(s);
        CHECK(q.ok && Near(q.asset.lights[0].rise, 0.4f) && s.find("rise") == s.rfind("rise"));
        CHECK(Fails(R"({"uvfx":1,"lights":[{"rise":-1}]})", "lights[0].rise"));
        CHECK(LightRise(0.0f, 0.0) == 1.0f && LightRise(0.0f, -1.0) == 1.0f && LightRise(0.4f, 0.0) == 0.0f && Near(LightRise(0.4f, 0.2), 0.5f));
        CHECK(LightRise(0.4f, 0.4) == 1.0f && LightRise(0.4f, 3.3) == 1.0f && LightRise(0.4f, 0.1) < LightRise(0.4f, 0.15));
    }
    // 画面の反応の強さ: 時刻だけで決まる・距離で弱まる・全体の強さ・timeScale は別
    {
        CHECK(ScreenFalloff(50.0f, 0.0f) == 1.0f && ScreenFalloff(0.0f, 10.0f) == 1.0f && ScreenFalloff(10.0f, 10.0f) == 0.0f && Near(ScreenFalloff(5.0f, 10.0f), 0.5f));
        const float mid[2] = {0.25f, 0.75f};
        LayerTime t; t.active = true; t.t = 0.1f; t.t01 = 0.0f; t.duration = 0.4f;
        auto one = [&](ScreenType ty, float amount, float atten = 1.0f, float all = 1.0f)
        {
            ScreenDesc d; d.type = ty; d.amount = amount;
            ScreenState s; AddScreen(s, d, t, atten, mid, true, 5u, all); return s;
        };
        CHECK(!ScreenState{}.Visible() && one(ScreenType::Shake, 1.0f).Visible());
        const ScreenState a = one(ScreenType::Shake, 1.0f), b = one(ScreenType::Shake, 1.0f), h = one(ScreenType::Shake, 1.0f, 0.5f);
        CHECK(a.shake[0] == b.shake[0] && a.shake[1] == b.shake[1] && a.roll == b.roll && Near(h.shake[0], a.shake[0] * 0.5f, 1e-6f));
        CHECK(std::fabs(one(ScreenType::Shake, 10.0f).shake[0]) <= kShakeMax);
        CHECK(!one(ScreenType::Shake, 1.0f, 0.0f).Visible() && !one(ScreenType::Flash, 1.0f, 1.0f, 0.0f).Visible());
        CHECK(Near(one(ScreenType::Flash, 0.5f).flashKeep, 0.5f) && Near(one(ScreenType::Flash, 0.5f).flash[0], 0.5f) && Near(one(ScreenType::Darken, 0.7f).dark, 0.7f));
        CHECK(Near(one(ScreenType::RadialBlur, 0.5f).blur, 0.5f) && Near(one(ScreenType::RadialBlur, 0.5f).center[0], 0.25f) && Near(one(ScreenType::Chroma, 0.5f).chroma, 0.5f));
        CHECK(Near(one(ScreenType::TimeScale, 0.9f, 1.0f, 0.0f).timeScale, 0.1f) && Near(one(ScreenType::TimeScale, 5.0f).timeScale, kMinTimeScale) && !one(ScreenType::TimeScale, 0.9f).Visible());
        // timeScale: 距離で弱まらない。envelope が無ければ最後まで同じ強さで、終わりで戻る
        {
            ScreenDesc d; d.type = ScreenType::TimeScale; d.amount = 0.8f;
            LayerTime u = t; u.t01 = 0.99f;
            ScreenState far1, late, done; AddScreen(far1, d, t, 0.0f, mid, true, 5u, 1.0f); AddScreen(late, d, u, 1.0f, mid, true, 5u, 1.0f);
            u.active = false; AddScreen(done, d, u, 1.0f, mid, true, 5u, 1.0f);
            CHECK(Near(far1.timeScale, 0.2f) && Near(late.timeScale, 0.2f) && done.timeScale == 1.0f);
        }
        // 揺れの拡大: 傾けてずらした画面の四隅が、いつも元の絵の中に収まる。揺れていなければ 1、なめらかに変わる
        {
            CHECK(ShakeZoom(ScreenState{}, 16.0f / 9.0f) == 1.0f);
            float last = 1.0f; bool inside = true, smooth = true;
            for (int i = 0; i < 400; ++i)
            {
                ScreenDesc d; d.type = ScreenType::Shake; d.amount = 2.0f;
                LayerTime u = t; u.t = i * 0.001f; u.t01 = u.t / 0.4f;
                ScreenState s; AddScreen(s, d, u, 1.0f, mid, true, 5u, 1.0f);
                const float asp = 16.0f / 9.0f, z = ShakeZoom(s, asp), c = std::cos(s.roll), n = std::sin(s.roll);
                for (const float sx : { -0.5f, 0.5f }) for (const float sy : { -0.5f, 0.5f })
                {
                    const float x = sx * asp * z, y = sy * z;
                    if (std::fabs(c * x - n * y + s.shake[0]) > 0.5f * asp + 1e-5f || std::fabs(n * x + c * y + s.shake[1]) > 0.5f + 1e-5f) inside = false;
                }
                if (i > 0 && std::fabs(z - last) > 0.006f) smooth = false;
                last = z;
            }
            CHECK(inside && smooth && last > 0.99f);
        }
        int flips = 0; float prev = 0.0f, big = 0.0f;
        for (int i = 0; i < 1000; ++i)
        {
            const float w = ShakeWave(i * 0.001f, 20.0f, 3u, 0u);
            if (w * prev < 0.0f) ++flips;
            prev = w; big = std::fmax(big, std::fabs(w));
        }
        CHECK(flips >= 18 && flips <= 21 && big <= 1.0f && big > 0.7f);   // 1 秒に speed 回、向きが変わる
    }
    // 時刻
    {
        LayerTime t = ResolveLayerTime(0.05, false, 1.0f, 0.1f, 0.5f);
        CHECK(!t.active);
        t = ResolveLayerTime(0.35, false, 1.0f, 0.1f, 0.5f);
        CHECK(t.active && Near(t.t, 0.25f) && Near(t.t01, 0.5f) && Near(t.duration, 0.5f));
        CHECK(!ResolveLayerTime(0.6001, false, 1.0f, 0.1f, 0.5f).active);
        CHECK(!ResolveLayerTime(1.0, false, 1.0f, 0.8f, 0.5f).active);   // エフェクトの終わりで切れる
        t = ResolveLayerTime(0.75, false, 1.0f, 0.5f, 0.0f);             // 最後まで
        CHECK(t.active && Near(t.t01, 0.5f) && Near(t.duration, 0.5f));
        t = ResolveLayerTime(4.35, true, 2.0f, 0.1f, 0.5f);              // loop は繰り返す
        CHECK(t.active && Near(t.t, 0.25f) && Near(t.t01, 0.5f));
        CHECK(!ResolveLayerTime(5.0, true, 2.0f, 0.1f, 0.5f).active);
        t = ResolveLayerTime(100.0, true, 0.0f, 0.0f, 0.0f);             // 常に
        CHECK(t.active && Near(t.t, 100.0f) && t.t01 == 0.0f);
        t = ResolveLayerTime(9.5, true, 4.0f, 0.5f, 0.0f);               // loop で duration 0: 巻き戻らない
        CHECK(t.active && Near(t.t, 9.0f) && t.t01 == 0.0f && t.duration == 0.0f);
    }
    // 種: 置いた物ごとに違い、同じ物なら同じ
    {
        const float p0[3] = {0, 0, 0}, p1[3] = {1, 0, 0};
        CHECK(LookSeed(0, "a", p0) == LookSeed(0, "a", p0));
        CHECK(LookSeed(0, "a", p0) != LookSeed(0, "b", p0) && LookSeed(0, "a", p0) != LookSeed(0, "a", p1) && LookSeed(1, "a", p0) != LookSeed(2, "a", p0));
        CHECK(LookSeed(5, "a", p0) == LookSeed(5, "b", p1));   // seed があれば、動かしたり名前を変えても見た目は同じ
    }
    // 明るさ
    {
        CHECK(SampleEnvelope({}, 0.3f) == 1.0f);
        const std::vector<EnvPoint> e = { {0.2f, 1.0f}, {0.6f, 3.0f}, {0.6f, 0.0f} };
        CHECK(Near(SampleEnvelope(e, 0.0f), 1.0f) && Near(SampleEnvelope(e, 0.4f), 2.0f) && Near(SampleEnvelope(e, 1.0f), 0.0f));
        CHECK(Flicker(0.0f, 9.0f, 1.0, 1u) == 1.0f);
        float lo = 2.0f, hi = -1.0f;
        for (int i = 0; i < 2000; ++i)
        {
            const float f = Flicker(0.4f, 9.0f, i * 0.01, 7u);
            CHECK(f == Flicker(0.4f, 9.0f, i * 0.01, 7u));
            lo = std::fmin(lo, f); hi = std::fmax(hi, f);
        }
        CHECK(lo >= 0.6f - 1.0e-4f && hi <= 1.0f && hi - lo > 0.15f);
        CHECK(Flicker(0.4f, 9.0f, 1.234, 7u) != Flicker(0.4f, 9.0f, 1.234, 8u));
    }
    // 3D ノイズ: 決定論、大きさ、値の広がり、端が繰り返しでつながる
    {
        const auto a = GenerateFxNoise();
        CHECK(a.size() == kFxNoiseMips && a == GenerateFxNoise());
        for (u32 m = 0; m < kFxNoiseMips; ++m) { const size_t n = kFxNoiseRes >> m; CHECK(a[m].size() == n * n * n * 4); }
        const size_t n = kFxNoiseRes;
        auto at = [&](size_t x, size_t y, size_t z, size_t c) { return int(a[0][((z * n + y) * n + x) * 4 + c]); };
        for (size_t c = 0; c < 4; ++c)
        {
            int lo = 255, hi = 0;
            double seam = 0.0, inner = 0.0;
            for (size_t z = 0; z < n; ++z) for (size_t y = 0; y < n; ++y)
            {
                for (size_t x = 0; x < n; ++x) { lo = std::min(lo, at(x, y, z, c)); hi = std::max(hi, at(x, y, z, c)); }
                seam += std::abs(at(n - 1, y, z, c) - at(0, y, z, c));
                inner += std::abs(at(31, y, z, c) - at(32, y, z, c));
            }
            CHECK(lo <= 2 && hi >= 253);
            size_t hist[256] = {};
            double sum = 0.0;
            for (size_t i = c; i < a[0].size(); i += 4) { ++hist[a[0][i]]; sum += a[0][i]; }
            const size_t cnt = n * n * n;
            auto pct = [&](double f) { size_t acc = 0; for (int v = 0; v < 256; ++v) { acc += hist[v]; if (static_cast<double>(acc) >= f * static_cast<double>(cnt)) return v / 255.0; } return 1.0; };
            const double mean = sum / static_cast<double>(cnt) / 255.0;
            std::printf("noise %c: mean %.3f  p5 %.3f  p50 %.3f  p95 %.3f\n", "RGBA"[c], mean, pct(0.05), pct(0.5), pct(0.95));
            CHECK(std::fabs(mean - 0.5) < 0.02 && pct(0.05) < 0.25 && pct(0.95) > 0.75);
            CHECK(seam < inner * 1.5 + 1.0);
        }
    }
    // 当たりの回数（コマの前後の差が、そのコマで呼ぶ回数）
    {
        CHECK(EventCount(-1.0, false, 1.0f, 0.0f) == 0 && EventCount(0.0, false, 1.0f, 0.0f) == 1);
        CHECK(EventCount(0.21, false, 1.0f, 0.22f) == 0 && EventCount(0.5, false, 1.0f, 0.22f) == 1 && EventCount(9.0, false, 1.0f, 0.22f) == 1);
        CHECK(EventCount(0.4, true, 1.0f, 0.5f) == 0 && EventCount(0.5, true, 1.0f, 0.5f) == 1 && EventCount(1.49, true, 1.0f, 0.5f) == 1 && EventCount(2.6, true, 1.0f, 0.5f) == 3);
        CHECK(EventCount(5.0, true, 0.0f, 0.5f) == 1);   // 終わりの無い loop は 1 回
    }
    // rootFadeLit: 書いたときだけ正規形に出る（書かない既存のファイルの正規形を変えない）
    {
        const char* head = R"({"uvfx":1,"emitters":[{"render":{"kind":"flipbook","texture":"a.dds","flipbook":{"cols":2,"rows":2,"channels":"fire")";
        const ParseResult a = ParseUvfx(std::string(head) + "}}}]}"), b = ParseUvfx(std::string(head) + R"(,"rootFadeLit":0.12}}}]})");
        CHECK(a.ok && b.ok && b.warnings.empty());
        CHECK(a.asset.emitters[0].render.flipRootFadeLit < 0.0f && Near(b.asset.emitters[0].render.flipRootFadeLit, 0.12f));
        CHECK(SerializeUvfx(a.asset).find("rootFadeLit") == std::string::npos && SerializeUvfx(b.asset).find("rootFadeLit") != std::string::npos);
    }
    // floorMirror（床への映り込み）: 書いたときだけ正規形に出る。範囲外はエラー
    {
        const ParseResult a = ParseUvfx(R"({"uvfx":1,"lights":[{}]})"), b = ParseUvfx(R"({"uvfx":1,"lights":[{}],"floorMirror":{"strength":1.5,"height":-0.01}})");
        CHECK(a.ok && a.asset.mirrorStrength == 0.0f && SerializeUvfx(a.asset).find("floorMirror") == std::string::npos);
        CHECK(b.ok && b.warnings.empty() && Near(b.asset.mirrorStrength, 1.5f) && Near(b.asset.mirrorHeight, -0.01f));
        CHECK(SerializeUvfx(b.asset).find("floorMirror") != std::string::npos);
        CHECK(Fails(R"({"uvfx":1,"lights":[{}],"floorMirror":{"strength":9}})", "floorMirror.strength"));
    }
    {   // 光の格子の書き方。書いて読み直しても同じ
        const std::string vol = R"("volume":"engine/vfx2/volumes/e1.uvol",)";
        const ParseResult r = ParseUvfx(Layer(vol + R"("light":{"res":64,"sigma":26,"edge":[0.03,0.3],"fire":[0.2,0.9],"margin":0.05,"fade":0.7,"rise":0.4,"shadow":0.8,"stop":[2.6,8]})"));
        CHECK(r.ok && r.asset.layers[1].light.res == 64 && r.asset.layers[1].light.shadow == 0.8f && r.asset.layers[1].light.stop[1] == 8.0f);
        CHECK(SerializeUvfx(r.asset).find("\"stop\"") != std::string::npos && SerializeUvfx(ParseUvfx(Layer(vol + R"("light":{})")).asset).find("\"stop\"") == std::string::npos);
        CHECK(ParseUvfx(Layer(vol + R"("light":{})")).asset.layers[1].light.res == 96);
        CHECK(Fails(Layer(R"("light":{})"), "layers[1]") && Fails(Layer(vol + R"("light":{"res":8})"), "layers[1]") && Fails(Layer(vol + R"("light":{"edge":[0.3,0.1]})"), "layers[1]"));
    }
    {
        const ParseResult r = ParseUvfx(Layer(R"("resolution":"half","refine":0.3)"));
        CHECK(r.ok && r.asset.layers[1].refine == 0.3f && Fails(Layer(R"("refine":-1)"), "layers[1]"));
        const ParseResult o = ParseUvfx(Layer(R"("ownLights":4)"));
        CHECK(o.ok && o.asset.layers[1].ownLights == 4 && r.asset.layers[1].ownLights == 2 && Fails(Layer(R"("ownLights":5)"), "layers[1]"));
    }
    {   // 光の格子の上限: 8 個、64MB。小さい順に粗く、それでも超えたら格子なし
        const LightGridWant big{ 1.0f, 96, {4, 4, 4} };
        std::vector<LightGridWant> w(10, big);
        for (size_t i = 0; i < w.size(); ++i) w[i].screen = 1.0f - 0.05f * static_cast<float>(i);
        const std::vector<u32> r = AssignLightGrids(w);
        u64 sum = 0; u32 n = 0; bool order = true;
        for (size_t i = 0; i < r.size(); ++i)
        {
            if (r[i]) { ++n; sum += LightGridBytes(LightGridDims(r[i], big.ext)); }
            if (i && r[i] > r[i - 1]) order = false;
        }
        CHECK(n == 8 && r[0] == 96 && r[7] == 64 && r[8] == 0 && order && sum < kLightGridBudget);
        CHECK(AssignLightGrids({ big })[0] == 96 && AssignLightGrids(w, 1)[0] == 0);
        const float tall[3] = { 1.0f, 3.0f, 1.0f };
        const GridDims d = LightGridDims(96, tall);
        CHECK(d.x == 32 && d.y == 96 && d.z == 32);
    }
    for (const auto& dir : { std::array<float, 3>{0.0f, 1.0f, 0.0f}, {-0.6f, 0.7f, 0.39f}, {0.9f, -0.2f, 0.39f}, {0.1f, 0.3f, -0.95f} })
    {   // ずらした格子: どの格子の点も列の中に入り、光へ 1 歩進むと同じ列の 1 つ前になる
        const GridDims g{ 64, 96, 48 };
        const float ext[3] = { 3.0f, 4.0f, 2.0f };
        const LightSweep s = MakeLightSweep(g, ext, dir.data());
        CHECK(s.w <= LightSweepSide(g) && s.h <= LightSweepSide(g));
        const u32 dim[3] = { g.x, g.y, g.z }, a = s.axis, b = (a + 1) % 3, c = (a + 2) % 3;
        bool in = true, line = true;
        for (u32 m : { 0u, dim[a] - 1 }) for (u32 u : { 0u, dim[b] - 1 }) for (u32 v : { 0u, dim[c] - 1 })
        {
            const float k = static_cast<float>(s.fromHigh ? dim[a] - 1 - m : m);
            const float i = static_cast<float>(u) - s.ofs[0] - s.shear[0] * k, j = static_cast<float>(v) - s.ofs[1] - s.shear[1] * k;
            if (i < 0.0f || j < 0.0f || i > static_cast<float>(s.w - 1) || j > static_cast<float>(s.h - 1)) in = false;
            const float du = dir[b] * s.step * static_cast<float>(dim[b]) / ext[b], dv = dir[c] * s.step * static_cast<float>(dim[c]) / ext[c];
            if (std::fabs(du + s.shear[0]) > 1.0e-4f || std::fabs(dv + s.shear[1]) > 1.0e-4f) line = false;
        }
        CHECK(in && line);
    }
    {   // まわりの灯り: 自分の灯りを除いて強い順に 2 つ。順番が入れ替わっても、届く光の合計が飛ばない
        const float lo[3] = { -1, 0, -1 }, hi[3] = { 1, 2, 1 };
        const auto lamp = [](float x, float power, u64 owner = ~0ull) { AroundLight l; l.pos[0] = x; l.pos[1] = 1.0f; l.range = 8.0f; l.col[0] = power; l.owner = owner; return l; };
        CHECK(!PickAroundLights({}, lo, hi, 1).Any() && !PickAroundLights({ lamp(3, 5, 1) }, lo, hi, 1).Any() && !PickAroundLights({ lamp(20, 5) }, lo, hi, 1).Any());
        const AroundPick one = PickAroundLights({ lamp(3, 1), lamp(3, 5, 1), lamp(-3, 5, 2) }, lo, hi, 1);
        CHECK(one.count == 2 && one.light[0] == 2 && one.light[1] == 0 && one.weight[0] == 1.0f && one.weight[1] == 1.0f && one.rest[0] == 0.0f);
        const auto total = [&](const AroundPick& p, const std::vector<AroundLight>& l, u32 which)   // 灯り which が受け持つ分
        {
            float s = 0.0f;
            for (u32 n = 0; n < p.count; ++n) if (p.light[n] == which) s = p.weight[n] * l[which].col[0];
            return s;
        };
        float prev[3] = {}, worst = 0.0f, rest = 0.0f, worstRest = 0.0f;
        for (int i = 0; i <= 1000; ++i)
        {
            const std::vector<AroundLight> l = { lamp(3, 2.0f + 6.0f * i / 1000.0f), lamp(-3, 5.0f), lamp(3.5f, 4.5f) };
            const AroundPick p = PickAroundLights(l, lo, hi, 0);
            for (u32 k = 0; k < 3; ++k) { const float t = total(p, l, k); if (i) worst = std::max(worst, std::fabs(t - prev[k])); prev[k] = t; }
            if (i) worstRest = std::max(worstRest, std::fabs(p.rest[0] - rest));
            rest = p.rest[0];
        }
        CHECK(worst < 0.15f && worstRest < 0.08f);
        AroundLight spot = lamp(3, 5); spot.dir[0] = 1.0f; spot.dir[2] = 0.0f; spot.cosOuter = 0.88f; spot.cosInner = 0.95f;
        CHECK(!PickAroundLights({ spot }, lo, hi, 0).Any());   // 逆を向いたスポット
        spot.dir[0] = -1.0f;
        CHECK(PickAroundLights({ spot }, lo, hi, 0).count == 1);
    }
    {   // 時間をかけて描く撮影: 既定は何もしない値、k ごとの時刻はシャッターの中に等分、同じ k なら同じ値
        const ShotSample none = MakeShotSample(ShotQuality{}, 3);
        CHECK(!none.active && none.stride == 1.0f && none.steps == 1.0f && none.march == 0.0f && none.time == 0.0);
        ShotQuality q; q.samples = 8; q.shutter = 0.5f; q.fps = 60.0f;
        double sum = 0.0;
        for (u32 k = 0; k < 8; ++k)
        {
            const ShotSample s = MakeShotSample(q, k);
            CHECK(s.active && s.time > 0.0 && s.time < 0.5 / 60.0 && s.march > 0.0f && s.march < 1.0f && s.march == MakeShotSample(q, k).march);
            sum += s.time;
        }
        CHECK(std::fabs(sum / 8.0 - 0.25 / 60.0) < 1.0e-9);
        q.samples = 1;
        CHECK(MakeShotSample(q, 0).time == 0.0 && MakeShotSample(q, 0).march == 0.0f);
    }
    std::printf("%s: %d checks, %d failures\n", g_failures ? "FAIL" : "OK", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
