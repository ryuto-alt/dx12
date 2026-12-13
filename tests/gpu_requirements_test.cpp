// GPU の最低条件の判定（graphics/GpuRequirements.h。純関数）のテスト。
#include <cstdio>
#include <string>

#include "graphics/GpuRequirements.h"

namespace gr = dx12e::gpureq;

static int g_checks = 0, g_failures = 0;
#define CHECK(cond)                                                              \
    do {                                                                         \
        ++g_checks;                                                              \
        if (!(cond)) { ++g_failures; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } \
    } while (0)

static bool Has(const std::string& s, const char* sub) { return s.find(sub) != std::string::npos; }

int main()
{
    CHECK(gr::FormatShaderModel(0x66) == "6.6");
    CHECK(gr::FormatShaderModel(0x69) == "6.9");
    CHECK(gr::FormatShaderModel(0x60) == "6.0");
    CHECK(gr::FormatShaderModel(0) == "不明");

    // 十分な GPU（SM 6.9 / Tier 3 / メッシュシェーダー / DXR 1.2）
    {
        gr::Facts f; f.shaderModel = 0x69; f.resourceBindingTier = 3; f.meshShaderTier = 10; f.raytracingTier = 12;
        const gr::Result r = gr::Evaluate(f);
        CHECK(r.ok && r.unmet.empty() && r.degraded.empty());
    }
    // ちょうど最低（SM 6.6 / Tier 2）: 起動できる。Tier 3・メッシュシェーダー・DXR が無い分は縮退のメモだけ
    {
        gr::Facts f; f.shaderModel = 0x66; f.resourceBindingTier = 2;
        const gr::Result r = gr::Evaluate(f);
        CHECK(r.ok);
        CHECK(r.degraded.size() == 3);
    }
    // SM が足りない
    {
        gr::Facts f; f.shaderModel = 0x64; f.resourceBindingTier = 3;
        const gr::Result r = gr::Evaluate(f);
        CHECK(!r.ok && r.unmet.size() == 1);
        CHECK(r.unmet[0].required == "6.6 以上" && r.unmet[0].actual == "6.4");
        const std::string m = gr::FormatMessage(r, "Test GPU", "1.2.3.4", "Uno Engine");
        CHECK(Has(m, "必要: シェーダーモデル 6.6 以上 / この PC: 6.4"));
        CHECK(Has(m, "GPU: Test GPU / ドライバ: 1.2.3.4"));
        CHECK(Has(m, "ドライバを更新してください"));
        CHECK(Has(m, "Uno Engine"));
    }
    // 取れなかった（0）= 不明として落とす
    {
        gr::Facts f;
        const gr::Result r = gr::Evaluate(f);
        CHECK(!r.ok && r.unmet.size() == 1 && r.unmet[0].name == "シェーダーモデル");   // SM が取れない = 古いランタイム。Tier の 0 は「不明」で、止めない
        const std::string m = gr::FormatMessage(r, "", "", "Uno Engine");
        CHECK(Has(m, "この PC: 不明"));
        CHECK(Has(m, "GPU: 不明 / ドライバ: 不明"));
    }
    // Resource Binding Tier の取得に失敗（0 = 不明）: 止めずに警告だけ
    {
        gr::Facts f; f.shaderModel = 0x66; f.resourceBindingTier = 0; f.meshShaderTier = 10; f.raytracingTier = 12;
        const gr::Result r = gr::Evaluate(f);
        CHECK(r.ok && r.unmet.empty());
        CHECK(r.degraded.size() == 1 && Has(r.degraded[0], "取得できませんでした"));
    }
    // Tier だけ足りない
    {
        gr::Facts f; f.shaderModel = 0x66; f.resourceBindingTier = 1;
        const gr::Result r = gr::Evaluate(f);
        CHECK(!r.ok && r.unmet.size() == 1 && r.unmet[0].name == "Resource Binding Tier" && r.unmet[0].actual == "1");
        CHECK(r.degraded.empty());   // 起動できないときは縮退メモを出さない
    }
    // 2 つとも足りない
    {
        gr::Facts f; f.shaderModel = 0x60; f.resourceBindingTier = 1;
        const gr::Result r = gr::Evaluate(f);
        CHECK(!r.ok && r.unmet.size() == 2);
    }

    std::printf("GpuRequirementsTests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
