#include "editor/viewport/EditorGridFeature.h"

#include <cstring>

#include "core/AppAccess.h"
#include "core/Logger.h"
#include "core/PathResolver.h"
#include "editor/EditorTheme.h"
#include "editor/ThemeGraphite.gen.h"
#include "editor/viewport/EditorGridDraw.h"
#include "editor/viewport/GridFrame.h"
#include "graphics/DescriptorHeap.h"
#include "renderer/RenderStageHooks.h"
#include "renderer/StagePriority.h"
#include "renderer/ViewDesc.h"

namespace dx12e
{
namespace
{
using editorgrid::GridDrawParams;
using editorgrid::GridFrameInputs;

void Put(float* dst, const ImVec4& c) { dst[0] = c.x; dst[1] = c.y; dst[2] = c.z; dst[3] = c.w; }
void Put(float* dst, float r, float g, float b, float a) { dst[0] = r; dst[1] = g; dst[2] = b; dst[3] = a; }

// テーマごとの色。Graphite は GG のトークン（viewport.gridMinor / gridMajor / gridOrigin。原点線は無彩色 = 軸色にしない。K14）、
// それ以外（旧テーマ）は旧のグリッドの色（細線 0.22 / 主線 0.42 / 軸 0.62 の不透明度、X = 赤み / Z = 青み）。
void FillColors(GridFrameInputs& f)
{
    namespace th = dx12e::theme;
    if (th::CurrentVariant() == th::Variant::Graphite)
    {
        Put(f.colMinor, th::gg::kViewport.gridMinor);
        Put(f.colMajor, th::gg::kViewport.gridMajor);
        Put(f.colAxisX, th::gg::kViewport.gridOrigin);
        Put(f.colAxisZ, th::gg::kViewport.gridOrigin);
    }
    else
    {
        Put(f.colMinor, 0.86f, 0.87f, 0.90f, 0.22f);
        Put(f.colMajor, 1.00f, 1.00f, 1.00f, 0.42f);
        Put(f.colAxisX, 1.00f, 0.34f, 0.36f, 0.62f);
        Put(f.colAxisZ, 0.36f, 0.62f, 1.00f, 0.62f);
    }
    f.hairPx   = th::HairPx();
    f.accentPx = th::AccentPx();
}

class EditorGridFeature final : public IRenderFeature
{
public:
    const char* Name() const override { return "EditorGrid"; }
    StageMask   Stages() const override { return StageBit(Stage::EditorOverlay); }
    i32         Priority(Stage) const override { return stage_priority::kEditorOverlay_A.lo; }   // グリッド 300（アイコン 310、補助線 320）
    u64         VramBytes() const override { return m_draw.VramBytes(); }

    // 描かないフレームは何も記録しない（GPU イベントも出さない）。
    bool Active(Stage) const override
    {
        GridFrameInputs f;
        return AppAccess::EditorGridFrame(f) && f.draw;
    }

    void Record(Stage, StageCtx& ctx) override
    {
        if (!ctx.cmd || !ctx.view || !ctx.depth || ctx.depthSrv.ptr == 0 || !ctx.descriptors || !ctx.sceneColor || ctx.vpW == 0 || ctx.vpH == 0) return;
        GridFrameInputs f;
        if (!AppAccess::EditorGridFrame(f) || !f.draw) return;

        if (!m_triedInit)
        {
            m_triedInit = true;
            Microsoft::WRL::ComPtr<ID3D12Device> dev;
            if (SUCCEEDED(ctx.cmd->GetDevice(IID_PPV_ARGS(&dev))))
                m_ok = m_draw.Init(dev.Get(), ctx.sceneColor->GetDesc().Format, PathResolver::ShaderDirW());
            if (!m_ok) Logger::Warn("EditorGrid: 床グリッドの PSO を作れない（EditorGrid_VS/PS.cso を確認）。後段のグリッドは描かない");
        }
        if (!m_ok) return;

        FillColors(f);
        if (f.maskOnly)   // デバッグ出力: ビューポートを黒で塗り、全部の線を不透明な白にする（= 被覆だけ）。露出・DoF に依らず同一になるはず
        {
            const float black[4] = {0.0f, 0.0f, 0.0f, 1.0f};
            const D3D12_RECT rc{static_cast<LONG>(ctx.vpLeft), static_cast<LONG>(ctx.vpTop),
                                static_cast<LONG>(ctx.vpLeft + ctx.vpW), static_cast<LONG>(ctx.vpTop + ctx.vpH)};
            ctx.cmd->ClearRenderTargetView(ctx.sceneRtv, black, 1, &rc);
            for (float* c : {f.colMinor, f.colMajor, f.colAxisX, f.colAxisZ}) { c[0] = c[1] = c[2] = c[3] = 1.0f; }
            f.opacity = 1.0f;
        }
        // 深度を読む（DEPTH_READ を含めること）。呼び出し側が出口で DEPTH_WRITE へ戻す。DSV は束ねない（書かない）。
        ctx.RequireDepth(D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        ID3D12DescriptorHeap* heap = ctx.descriptors->GetHeap();
        ctx.cmd->SetDescriptorHeaps(1, &heap);

        const ViewDesc& v = *ctx.view;
        GridDrawParams p;
        p.viewProj = v.viewProj;   // ★ジッタ無し（viewProjJittered は使わない。使うとグリッドが揺れる）
        p.proj     = v.proj;
        p.camPos   = v.position;
        p.camFwd   = DirectX::XMFLOAT3(v.view._13, v.view._23, v.view._33);
        p.ortho    = v.orthographic;
        p.planeY   = f.planeY;
        p.minorSpacing = f.minorSpacing;
        p.hairPx = f.hairPx; p.accentPx = f.accentPx;
        p.opacity = f.opacity;
        p.vpLeft = ctx.vpLeft; p.vpTop = ctx.vpTop; p.vpW = ctx.vpW; p.vpH = ctx.vpH;
        // レンダー解像度（DLSS の Q = 0.67 / TAAU / native のどれでも、深度は内部解像度。ビューポートの uv で読み換える）
        p.internalW = ctx.internalW ? ctx.internalW : v.width;
        p.internalH = ctx.internalH ? ctx.internalH : v.height;
        p.hasDepth = true;
        std::memcpy(p.colMinor, f.colMinor, 16); std::memcpy(p.colMajor, f.colMajor, 16);
        std::memcpy(p.colAxisX, f.colAxisX, 16); std::memcpy(p.colAxisZ, f.colAxisZ, 16);
        m_draw.Record(ctx.cmd, ctx.frameIndex, ctx.sceneRtv, ctx.depthSrv, p);
    }

private:
    editorgrid::EditorGridDraw m_draw;
    bool m_triedInit = false;
    bool m_ok = false;
};
} // namespace

std::unique_ptr<IRenderFeature> MakeEditorGridFeature() { return std::make_unique<EditorGridFeature>(); }

} // namespace dx12e
