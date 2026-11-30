#include "editor/viewport/EditorIconsFeature.h"

#include <Windows.h>

#include <cstring>
#include <filesystem>
#include <vector>

#include "core/AppAccess.h"
#include "core/Logger.h"
#include "core/PathResolver.h"
#include "editor/EditorContext.h"
#include "editor/EditorTheme.h"
#include "editor/ThemeGraphite.gen.h"
#include "editor/viewport/EditorIconsCollect.h"
#include "editor/viewport/EditorIconsDraw.h"
#include "editor/viewport/IconsFrame.h"
#include "editor/viewport/ViewportIconAtlas.h"
#include "graphics/DescriptorHeap.h"
#include "renderer/RenderStageHooks.h"
#include "renderer/StagePriority.h"
#include "renderer/ViewDesc.h"

namespace dx12e
{
namespace
{
using namespace editoricons;

void Put(float* dst, const ImVec4& c, float aMul = 1.0f) { dst[0] = c.x; dst[1] = c.y; dst[2] = c.z; dst[3] = c.w * aMul; }

// エンジン組み込みの assets/editor/icons/viewport_sdf.dds を探す。プロジェクトを開くと PathResolver::AssetsDir() はそのプロジェクトの assets/ へ
// 切り替わり、エディタ専用のアトラスは無い。順に: プロジェクトの assets（上書き用）→ BaseDir の assets → exe の位置から（配布 = exe 隣、
// 開発 = build/release の 2 つ上のリポジトリ直下）。
std::wstring FindAtlasPath()
{
    namespace fs = std::filesystem;
    std::vector<fs::path> cands;
    cands.emplace_back(fs::path(PathResolver::Utf8ToWide(PathResolver::AssetsDir())) / L"editor" / L"icons" / L"viewport_sdf.dds");
    cands.emplace_back(fs::path(PathResolver::Utf8ToWide(PathResolver::BaseDir())) / L"assets" / L"editor" / L"icons" / L"viewport_sdf.dds");
    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    const fs::path dir = fs::path(exe).parent_path();
    for (const char* rel : {"assets", "../../assets", "../assets"})
        cands.emplace_back(dir / rel / L"editor" / L"icons" / L"viewport_sdf.dds");
    std::error_code ec;
    for (const fs::path& c : cands)
        if (fs::exists(c, ec)) return c.wstring();
    return cands.front().wstring();
}

class EditorIconsFeature final : public IRenderFeature
{
public:
    // ★デストラクタで DescriptorHeap（m_heap）に触らない。Application::Shutdown が m_srvHeap を先に reset し、
    //   m_features は ~Application で後から壊れるため、Free すると解放済みヒープを読む。
    //   アトラスの SRV は 1 枠で、ヒープごと消えるので返さなくてよい（機能は Application の寿命の間ずっと 1 つ）。
    ~EditorIconsFeature() override = default;
    const char* Name() const override { return "EditorIcons"; }   // ApplicationRender.cpp の RQ-C4 が名前で探す
    StageMask   Stages() const override { return StageBit(Stage::EditorOverlay); }
    i32         Priority(Stage) const override { return stage_priority::kEditorOverlay_A.lo + 10; }   // グリッド 300 の次（アイコン 310 / 補助線 320 を 1 機能で）
    u64         VramBytes() const override { return m_draw.VramBytes(); }

    bool Active(Stage) const override
    {
        IconsFrameInputs f;
        return AppAccess::EditorIconsFrame(f) && f.draw;
    }

    void Record(Stage, StageCtx& ctx) override
    {
        if (!ctx.cmd || !ctx.view || !ctx.sceneColor || !ctx.descriptors || ctx.vpW == 0 || ctx.vpH == 0) return;
        IconsFrameInputs f;
        if (!AppAccess::EditorIconsFrame(f) || !f.draw || !f.reg || !f.ctx) return;

        if (!m_triedInit)
        {
            m_triedInit = true;
            Microsoft::WRL::ComPtr<ID3D12Device> dev;
            if (SUCCEEDED(ctx.cmd->GetDevice(IID_PPV_ARGS(&dev))))
            {
                vpicons::AtlasImage img;
                const std::wstring atlasPath = FindAtlasPath();
                const bool pso = m_draw.Init(dev.Get(), ctx.sceneColor->GetDesc().Format, PathResolver::ShaderDirW());
                const bool loaded = pso && vpicons::LoadAtlasFile(atlasPath, img);
                if (pso && !loaded) Logger::Warn("EditorIcons: アトラスを読めない: {}", PathResolver::WideToUtf8(atlasPath));
                if (loaded && m_draw.CreateAtlas(dev.Get(), ctx.cmd, img.r8.data(), img.w, img.h))
                {
                    m_heap = ctx.descriptors;
                    m_atlasIndex = m_heap->AllocateIndex();
                    if (m_atlasIndex != DescriptorHeap::kInvalidIndex)
                    {
                        D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
                        sv.Format = DXGI_FORMAT_R8_UNORM;
                        sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
                        sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
                        sv.Texture2D.MipLevels = 1;
                        dev->CreateShaderResourceView(m_draw.Atlas(), &sv, m_heap->GetCpuHandle(m_atlasIndex));
                        m_ok = true;
                    }
                }
            }
            if (!m_ok) Logger::Warn("EditorIcons: アイコンの SDF アトラス / PSO を作れない（viewport_sdf.dds と IconSdf / EditorLines の .cso を確認）。アイコンは描かない");
        }
        if (!m_ok) return;
        if (m_recorded < 16 && ++m_recorded == 16) m_draw.ReleaseUpload();   // 転送は数フレームで終わる（in-flight は最大 3）

        const ViewDesc& v = *ctx.view;
        CollectView cv;
        cv.viewProj = v.viewProj;   // ★ジッタ無し
        cv.camPos = v.position;
        cv.vpLeft = static_cast<float>(ctx.vpLeft); cv.vpTop = static_cast<float>(ctx.vpTop);
        cv.vpW = static_cast<float>(ctx.vpW); cv.vpH = static_cast<float>(ctx.vpH);
        cv.dpi = theme::Scale();
        cv.hasMouse = f.hasMouse; cv.mouseX = f.mouseX; cv.mouseY = f.mouseY;
        cv.groundY = f.groundY;
        CollectStats st;
        CollectIconsAndLines(*f.reg, *f.ctx, f.viewThroughCamera, cv, m_icons, m_lines, st);
        IconsLastStats ls;
        ls.cameraIcons = st.cameraIcons; ls.frustums = st.frustums; ls.icons = st.icons; ls.lineSegments = st.lineSegments;
        AppAccess::EditorIconsReport(ls);
        if (m_icons.empty() && m_lines.empty()) return;

        ctx.RequireDepth(D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        ID3D12DescriptorHeap* heap = ctx.descriptors->GetHeap();
        ctx.cmd->SetDescriptorHeaps(1, &heap);

        OverlayParams p;
        p.viewProj = v.viewProj;
        p.proj33 = v.proj._33; p.proj43 = v.proj._43;
        p.camPos = v.position;
        p.camFwd = DirectX::XMFLOAT3(v.view._13, v.view._23, v.view._33);
        p.ortho = v.orthographic;
        p.vpLeft = ctx.vpLeft; p.vpTop = ctx.vpTop; p.vpW = ctx.vpW; p.vpH = ctx.vpH;
        p.internalW = ctx.internalW ? ctx.internalW : v.width;
        p.internalH = ctx.internalH ? ctx.internalH : v.height;
        p.hasDepth = ctx.depth && ctx.depthSrv.ptr != 0;
        p.dpi = cv.dpi;
        namespace gg = theme::gg;
        Put(p.colHalo, gg::kViewport.iconHalo);
        Put(p.colRing, gg::kViewport.selOutline);
        Put(p.colHover, theme::Text, 0.55f);   // t1 55%
        const auto atlasGpu = m_heap->GetGpuHandle(m_atlasIndex);
        m_draw.Record(ctx.cmd, ctx.frameIndex, ctx.sceneRtv, atlasGpu, p.hasDepth ? ctx.depthSrv : D3D12_GPU_DESCRIPTOR_HANDLE{},
                      p, m_icons.data(), static_cast<unsigned>(m_icons.size()), m_lines.data(), static_cast<unsigned>(m_lines.size()));
    }

private:
    editoricons::EditorIconsDraw m_draw;
    std::vector<IconInstance> m_icons;
    std::vector<LineInstance> m_lines;
    DescriptorHeap* m_heap = nullptr;
    u32  m_atlasIndex = DescriptorHeap::kInvalidIndex;
    bool m_triedInit = false;
    bool m_ok = false;
    unsigned m_recorded = 0;
};
} // namespace

std::unique_ptr<IRenderFeature> MakeEditorIconsFeature() { return std::make_unique<EditorIconsFeature>(); }

} // namespace dx12e
