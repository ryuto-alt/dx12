// ステージフック / FeatureRegistry の検査（W05-25）。
// 順序、優先度の帯、登録 0 件なら何も呼ばれない、ステージの選別、OnResize の通知。
#include "renderer/RenderStageHooks.h"
#include "renderer/StagePriority.h"
#include "renderer/StageReadOnlyDsv.h"

#include <cstdio>
#include <cstring>
#include <string>

using namespace dx12e;

static int g_failures = 0, g_checks = 0;
#define CHECK(c) do { ++g_checks; if (!(c)) { ++g_failures; std::printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static std::string g_log;
static int g_resizeCalls = 0;

class Probe final : public IRenderFeature
{
public:
    Probe(const char* name, StageMask mask, i32 prio) : m_name(name), m_mask(mask), m_prio(prio) {}
    const char* Name() const override { return m_name; }
    StageMask   Stages() const override { return m_mask; }
    i32         Priority(Stage) const override { return m_prio; }
    void        OnResize(u32, u32, u32, u32) override { ++g_resizeCalls; }
    void        Record(Stage s, StageCtx& ctx) override
    {
        g_log += m_name;
        g_log += '@';
        g_log += StageName(s);
        g_log += ';';
        if (ctx.cmd) g_log += "CMD;";   // cmd が null のままでも落ちないこと（ここでは触らない）
    }
    u64 VramBytes() const override { return 100; }
    bool Active(Stage) const override { return m_active; }
    bool m_active = true;
private:
    const char* m_name;
    StageMask   m_mask;
    i32         m_prio;
};

int main()
{
    // ステージ数と名前。
    CHECK(kStageCount == 15);
    for (u32 i = 0; i < kStageCount; ++i) CHECK(std::strcmp(StageName(static_cast<Stage>(i)), "?") != 0);

    // W2-C1: 既存のステージの値は動かない（末尾に足しただけ）。BeforeParticles は Count の直前。新しい口は既定が null / 無効。
    {
        CHECK(static_cast<u32>(Stage::EditorPreview) == 13);
        CHECK(static_cast<u32>(Stage::BeforeParticles) == 14 && static_cast<u32>(Stage::Count) == 15);
        CHECK(std::strcmp(StageName(Stage::BeforeParticles), "BeforeParticles") == 0);
        StageCtx c;
        CHECK(c.fog == nullptr && c.csmStatic == nullptr && c.tlv == nullptr);
        CHECK(c.velocityRtv.ptr == 0 && !c.RequireVelocity(D3D12_RESOURCE_STATE_RENDER_TARGET));
        const TranslucencyLightingView t{};
        CHECK(!t.valid);
        // 帯（K12 / RQ-C3）。VFX-05 は AfterTranslucent の VfxDraw（帯 100〜）の前の C の帯に収まる。
        using namespace stage_priority;
        CHECK(kBeforeTranslucent_C.Contains(kVfxLightingVolume) && kVfxLightingVolume == 50);
        CHECK(kEditorOverlay_A.lo == 300 && kEditorOverlay_A.hi == 399);
        CHECK(kBeforeParticles_BdB.lo == 200 && kBeforeParticles_BdB.hi == 299);
        CHECK(kVfxLightingVolume < kAfterTranslucent_Vfx.lo);
    }

    // FU-E-21: 読み取り専用 DSV。既定は 0（得られない）。記述子は READ_ONLY_DEPTH / D32_FLOAT。
    {
        StageCtx c;
        CHECK(c.depthDsvReadOnly.ptr == 0);
        const D3D12_DEPTH_STENCIL_VIEW_DESC d = MakeReadOnlyDsvDesc();
        CHECK(d.Format == DXGI_FORMAT_D32_FLOAT);
        CHECK(d.ViewDimension == D3D12_DSV_DIMENSION_TEXTURE2D);
        CHECK((d.Flags & D3D12_DSV_FLAG_READ_ONLY_DEPTH) != 0);
        D3D12_RESOURCE_DESC r{};
        r.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; r.DepthOrArraySize = 1; r.SampleDesc = {1, 0};
        r.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL; r.Format = DXGI_FORMAT_R32_TYPELESS;
        CHECK(CanMakeReadOnlyDsv(r));
        r.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;  CHECK(!CanMakeReadOnlyDsv(r));
        r.Format = DXGI_FORMAT_D32_FLOAT;          CHECK(CanMakeReadOnlyDsv(r));
        r.SampleDesc.Count = 4;                    CHECK(!CanMakeReadOnlyDsv(r));
        r.SampleDesc.Count = 1; r.Flags = D3D12_RESOURCE_FLAG_NONE; CHECK(!CanMakeReadOnlyDsv(r));
    }

    // 登録 0 件: 全ステージが Empty で、Run しても何も起きない。
    {
        FeatureRegistry reg;
        StageCtx ctx;
        g_log.clear();
        CHECK(reg.Empty());
        for (u32 i = 0; i < kStageCount; ++i)
        {
            CHECK(reg.Empty(static_cast<Stage>(i)));
            reg.Run(static_cast<Stage>(i), ctx);
        }
        CHECK(g_log.empty());
        CHECK(reg.TotalVramBytes() == 0);
    }

    // Active: 非 Active の機能は数えず、全部そうなら何も記録しない（イベントも出さない）。
    {
        FeatureRegistry reg;
        auto a = std::make_unique<Probe>("A", StageBit(Stage::AfterTranslucent), 10);
        auto b = std::make_unique<Probe>("B", StageBit(Stage::AfterTranslucent), 20);
        Probe* pa = a.get(); Probe* pb = b.get();
        reg.Add(std::move(a)); reg.Add(std::move(b));
        StageCtx ctx;
        pa->m_active = false;
        CHECK(!reg.Empty(Stage::AfterTranslucent));
        g_log.clear(); GpuMarker::ResetStats();
        reg.Run(Stage::AfterTranslucent, ctx);
        CHECK(g_log == "B@AfterTranslucent;");
        CHECK(GpuMarker::Stats().begins == 1);
        pb->m_active = false;
        CHECK(reg.Empty(Stage::AfterTranslucent));
        CHECK(!reg.Empty());   // 登録自体は残る
        g_log.clear(); GpuMarker::ResetStats();
        reg.Run(Stage::AfterTranslucent, ctx);
        CHECK(g_log.empty());
        CHECK(GpuMarker::Stats().begins == 0 && GpuMarker::Stats().ends == 0);
        pa->m_active = true;
        CHECK(!reg.Empty(Stage::AfterTranslucent));
    }

    // 順序: 優先度の昇順、同じ優先度は登録順。ステージの選別。
    {
        using namespace stage_priority;
        FeatureRegistry reg;
        reg.Add(std::make_unique<Probe>("B_bdb", StageBit(Stage::AfterTranslucent), kAfterTranslucent_BdB.lo));
        reg.Add(std::make_unique<Probe>("V_vfx", StageBit(Stage::AfterTranslucent) | StageBit(Stage::AfterDepthPrepass),
                                        kAfterTranslucent_Vfx.lo));
        reg.Add(std::make_unique<Probe>("C_glass", StageBit(Stage::AfterTranslucent), kAfterTranslucent_C.lo));
        reg.Add(std::make_unique<Probe>("V2_vfx", StageBit(Stage::AfterTranslucent), kAfterTranslucent_Vfx.lo));
        CHECK(reg.Count() == 4);
        CHECK(reg.Has("C_glass") && reg.Has("B_bdb") && !reg.Has("EditorIcons") && !reg.Has(nullptr));   // W2-C1b（RQ-C4）: 名前での登録の問い合わせ
        CHECK(!reg.Empty(Stage::AfterTranslucent));
        CHECK(!reg.Empty(Stage::AfterDepthPrepass));
        CHECK(reg.Empty(Stage::BeforeShadows));

        StageCtx ctx;
        g_log.clear();
        GpuMarker::ResetStats();
        reg.Run(Stage::AfterTranslucent, ctx);
        CHECK(g_log == "C_glass@AfterTranslucent;V_vfx@AfterTranslucent;V2_vfx@AfterTranslucent;B_bdb@AfterTranslucent;");
        CHECK(GpuMarker::Stats().begins == 1 && GpuMarker::Stats().ends == 1);   // 複数登録でもステージ 1 つにつきイベント 1 対（W05-27）
        CHECK(GpuMarker::Stats().depth == 0);
        g_log.clear();
        reg.Run(Stage::AfterDepthPrepass, ctx);
        CHECK(g_log == "V_vfx@AfterDepthPrepass;");
        g_log.clear();
        GpuMarker::ResetStats();
        reg.Run(Stage::BeforeShadows, ctx);   // 空のステージは何もしない
        CHECK(g_log.empty());
        CHECK(GpuMarker::Stats().begins == 0 && GpuMarker::Stats().ends == 0);   // 空のステージはイベントを出さない
        CHECK(reg.TotalVramBytes() == 400);

        auto order = reg.OrderOf(Stage::AfterTranslucent);
        CHECK(order.size() == 4);

        // 帯の検査: C < Vfx < BdB が重ならない。
        CHECK(kAfterTranslucent_C.hi < kAfterTranslucent_Vfx.lo);
        CHECK(kAfterTranslucent_Vfx.hi < kAfterTranslucent_BdB.lo);
        CHECK(kAfterDepthPrepass_C.hi < kAfterDepthPrepass_VfxSim.lo);
        CHECK(kAfterTranslucent_Vfx.Contains(kFirstVfx));
        CHECK(!kAfterTranslucent_C.Contains(kFirstVfx));

        // 解像度の通知: 初回は必ず、同じ値なら 2 回目は通知しない、変われば通知する。
        g_resizeCalls = 0;
        reg.SyncResize(1280, 720, 1920, 1080);
        CHECK(g_resizeCalls == 4);
        reg.SyncResize(1280, 720, 1920, 1080);
        CHECK(g_resizeCalls == 4);
        reg.SyncResize(1280, 720, 2560, 1440);
        CHECK(g_resizeCalls == 8);
    }

    // StageCtx の既定は全部「未提供」（ptr==0 / null）で、呼び出しが安全。
    {
        StageCtx ctx;
        CHECK(ctx.cmd == nullptr && ctx.hiZSrv.ptr == 0 && ctx.velocitySrv.ptr == 0 && ctx.perFrameGpuVa == 0);
        ctx.SetTexMipBias(-1.0f);       // 未結線でも落ちない
        ctx.RequestVelocityPrepass();   // 同上
        bool req = false;
        ctx.velocityPrepassRequest = &req;
        ctx.RequestVelocityPrepass();
        CHECK(req);
    }

    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
