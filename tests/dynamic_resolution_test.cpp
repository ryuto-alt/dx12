// 動的解像度（DRS）の制御の単体テスト（renderer/DynamicResolution.h。GPU 不要）。
// GPU の代わりに「画素に比例する部分 + 変わらない部分 + 揺れ」の模型を 3 フレーム遅れで読ませる。
#include "renderer/DynamicResolution.h"
#include "renderer/TaauMath.h"

#include <cstdio>
#include <random>

using namespace dx12e;

namespace
{
int g_fail = 0;
void Check(bool ok, const char* what) { if (!ok) { ++g_fail; std::printf("FAIL: %s\n", what); } }

struct Sim
{
    drs::Controller c;
    std::mt19937 rng{1234};
    float fixedMs = 3.0f, pixelMs = 8.0f, noise = 0.03f;   // pixelMs は倍率 1.0 のときの値
    struct F { float ms; int level; };
    std::vector<F> frames;
    int switches = 0;

    void Init(float target = 15.5f, drs::Params p = {}) { c.Reset(drs::MakeLevels(p), target); }
    float Cost(int lv)
    {
        const float s = c.Levels()[static_cast<size_t>(lv)];
        std::normal_distribution<float> n(0.0f, noise);
        return (fixedMs + pixelMs * s * s) * (1.0f + std::clamp(n(rng), -3.0f * noise, 3.0f * noise));
    }
    void Step()
    {
        const int before = c.Level();
        const size_t n = frames.size();
        if (n >= 3) c.Update(frames[n - 3].ms, frames[n - 3].level);   // 3 フレーム前の計測が届く
        else        c.Update(0.0f, -1);
        if (c.Level() != before) ++switches;
        frames.push_back({Cost(c.Level()), c.Level()});
    }
    void Run(int n) { for (int i = 0; i < n; ++i) Step(); }
    float P95(int n) const
    {
        std::vector<float> v;
        for (size_t i = frames.size() - static_cast<size_t>(n); i < frames.size(); ++i) v.push_back(frames[i].ms);
        std::sort(v.begin(), v.end());
        return v[static_cast<size_t>(0.95 * n)];
    }
};
} // namespace

int main()
{
    {   // 段階の表と寸法
        const auto v = drs::MakeLevels({});
        Check(v.size() == 11 && std::fabs(v.front() - 0.5f) < 1e-5f && v.back() == 1.0f, "levels 0.5..1.0 step 0.05");
        for (size_t i = 1; i < v.size(); ++i) Check(v[i] > v[i - 1], "levels ascending");
        drs::Params p; p.minScale = 0.9f; p.maxScale = 0.6f;
        Check(drs::MakeLevels(p).size() == 1, "min > max collapses to one level");
        p = {}; p.targetMs = std::nanf("");
        Check(drs::Sanitize(p).targetMs == 15.5f, "NaN target falls back");
        Check(drs::ScaledDim(1920, 1.0f) == 1920 && drs::ScaledDim(1080, 0.5f) == 540 && drs::ScaledDim(1081, 0.75f) % 2 == 0, "dims are even");
        Check(!drs::Params{}.enabled, "default is OFF");
    }
    {   // 既定では OFF の倍率を超えない（上限 = OFF のときの内部解像度）。明示した上限だけが OFF より細かい段階を作る
        using upscale::DlssQuality;
        struct Case { const char* name; upscale::RenderPlanIn in; size_t levels; };
        const unsigned sizes[][2] = { {1920, 1080}, {2560, 1440}, {3840, 2160}, {1366, 768}, {1043, 587}, {1281, 721} };
        for (const auto& o : sizes)
        {
            auto dlss = [&](DlssQuality q) { upscale::RenderPlanIn in; in.kind = upscale::Kind::Dlss; upscale::NominalRenderSize(o[0], o[1], q, in.dlssRenderW, in.dlssRenderH); return in; };
            auto taau = [](float s) { upscale::RenderPlanIn in; in.kind = upscale::Kind::Taau; in.taauScale = s; return in; };
            auto taa  = [](float s) { upscale::RenderPlanIn in; in.renderScale = s; return in; };
            const Case cases[] = { {"DLAA", dlss(DlssQuality::Dlaa), 11}, {"DLSS Quality", dlss(DlssQuality::Quality), 4}, {"DLSS Balanced", dlss(DlssQuality::Balanced), 3},
                                   {"DLSS Performance", dlss(DlssQuality::Performance), 1}, {"TAAU 0.67", taau(0.67f), 4}, {"TAA 1.0", taa(1.0f), 11}, {"TAA 0.4", taa(0.4f), 1} };
            for (Case c : cases)
            {
                c.in.dispW = o[0]; c.in.dispH = o[1];
                const upscale::RenderPlanOut off = upscale::PlanRenderSizes(c.in);
                const drs::Params p = drs::Resolve({}, static_cast<float>(off.renderW) / static_cast<float>(o[0]));
                const auto lv = drs::MakeLevels(p);
                bool within = true;
                for (float s : lv)
                    within = within && drs::CappedDim(o[0], s, off.renderW) <= off.renderW && drs::CappedDim(o[1], s, off.renderH) <= off.renderH;
                if (!within) std::printf("%s %ux%u\n", c.name, o[0], o[1]);
                Check(within, "default max never exceeds the OFF resolution");
                Check(off.renderW - drs::CappedDim(o[0], lv.back(), off.renderW) <= 1u && off.renderH - drs::CappedDim(o[1], lv.back(), off.renderH) <= 1u, "default top level is the OFF resolution");
                if (o[0] == 1920u)
                {
                    std::printf("%s: %zu levels (%.3f..%.3f)\n", c.name, lv.size(), lv.front(), lv.back());
                    Check(lv.size() == c.levels, "number of levels left under the OFF resolution");
                }
            }
        }
        Check(drs::Params{}.maxScale == 0.0f && drs::Sanitize({}).maxScale == 0.0f, "default max is auto and survives Sanitize");
        drs::Params e; e.maxScale = 1.0f;
        Check(drs::Resolve(e, 0.67f).maxScale == 1.0f && drs::MakeLevels(drs::Resolve(e, 0.67f)).size() == 11, "explicit max is kept above the OFF scale");
        e.maxScale = 0.0f; e.minScale = 0.9f;
        Check(drs::Resolve(e, 0.67f).minScale <= 0.67f, "min never exceeds the auto max");
        e.maxScale = -1.0f; Check(drs::Sanitize(e).maxScale == 0.0f, "negative max means auto");
        Check(drs::Resolve({}, std::nanf("")).maxScale == 1.0f, "NaN OFF scale falls back");
    }
    {   // 軽い場面: 上限のまま動かない
        Sim s; s.Init(); s.Run(2000);
        Check(s.switches == 0 && s.c.Level() == s.c.Top(), "light scene stays at max");
    }
    // 急な負荷: 10 フレーム以内に下げ始め、30 フレーム後から先の p95 が目標以内
    for (float heavy : { 16.0f, 20.0f, 26.0f, 34.0f })
    {
        Sim s; s.Init(); s.Run(300);
        s.pixelMs = heavy;
        const size_t at = s.frames.size();
        s.Run(400);
        int react = -1;
        for (size_t i = at; i < s.frames.size(); ++i)
            if (s.frames[i].level < s.c.Top()) { react = static_cast<int>(i - at); break; }
        std::printf("spike %.0f ms: react %d frames, level %d, p95 %.2f, switches %d\n", heavy, react, s.c.Level(), s.P95(300), s.switches);
        Check(react >= 0 && react <= 10, "reacts to a spike within 10 frames");
        const float floorMs = (s.fixedMs + heavy * 0.25f) * 1.1f;
        if (floorMs < 15.0f) Check(s.P95(300) <= 15.5f, "p95 returns within target");
        // 軽くなったら上限へ戻る
        s.pixelMs = 8.0f;
        s.Run(600);
        Check(s.c.Level() == s.c.Top(), "returns to max after the load is gone");
    }
    // 発振しない: どの負荷・揺れでも、落ち着いた後の切り替えは少ない
    for (float noise : { 0.0f, 0.02f, 0.05f, 0.08f })
        for (float px = 8.0f; px <= 44.0f; px += 1.0f)
        {
            Sim s; s.noise = noise; s.Init(); s.pixelMs = px;
            s.Run(600);
            const int before = s.switches;
            s.Run(3000);
            const int n = s.switches - before;
            if (n > 14) std::printf("noise %.2f px %.0f: %d switches in 3000 frames\n", noise, px, n);
            Check(n <= 14, "no oscillation in steady load (<= 14 switches / 50 s)");
            if (n > 0) continue;
            if ((s.fixedMs + px * 0.25f) * (1.0f + 2.0f * noise) < 14.5f) Check(s.P95(3000) <= 15.5f * 1.01f, "steady p95 within target");
        }
    {   // 1 フレームだけの跳ねでは動かない
        Sim s; s.Init(); s.noise = 0.0f; s.Run(100);
        for (int k = 0; k < 10; ++k) { s.fixedMs = 30.0f; s.Step(); s.fixedMs = 3.0f; s.Run(60); }
        Check(s.switches == 0, "single-frame spikes are ignored");
    }
    {   // 古い段階の計測・無効な計測は無視
        drs::Controller c; c.Reset(drs::MakeLevels({}), 15.5f, 5);
        for (int i = 0; i < 50; ++i) c.Update(40.0f, 10);
        for (int i = 0; i < 50; ++i) c.Update(std::nanf(""), 5);
        for (int i = 0; i < 50; ++i) c.Update(0.0f, 5);
        Check(c.Level() == 5, "stale / invalid samples are ignored");
    }
    {   // 下限で止まる
        Sim s; s.Init(); s.fixedMs = 40.0f; s.Run(500);
        Check(s.c.Level() == 0 && s.switches <= 4, "clamps at the minimum");
    }
    std::printf(g_fail ? "%d FAILED\n" : "all passed\n", g_fail);
    return g_fail ? 1 : 0;
}
