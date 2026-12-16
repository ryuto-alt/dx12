#include "editor/UiWidgets.h"
#include "editor/UiWidgetsGg.h"
#include "editor/UiTokens.h"
#include "editor/PropertyGrid.h"   // pg:: 2 カラム（フェーズ 1b: 生の ImGui フォームをインスペクタと同じ見た目へ）
#include "editor/panels/VfxEditorPanel.h"
#include "core/AtomicFileJson.h"
#include "editor/EditorContext.h"
#include "editor/UndoSystem.h"
#include "ecs/components/NameTag.h"
#include "ecs/components/ParticleEmitter.h"
#include "ecs/components/Transform.h"
#include <entt/entt.hpp>
#include "graphics/GraphicsDevice.h"
#include "graphics/CommandList.h"
#include "input/VirtualInput.h"   // 仮想入力モード中は OS のカーソルに触らない

#pragma warning(push)
#pragma warning(disable: 4100 4189 4201 4244 4267 4996)
#include <imgui.h>
#pragma warning(pop)

#pragma warning(push)
#pragma warning(disable: 4189 4456 4458 4267 4996)
#include <nlohmann/json.hpp>
#pragma warning(pop)

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <iomanip>

using namespace DirectX;
namespace fs = std::filesystem;

namespace dx12e
{
namespace
{
nlohmann::json SerializeFloat3(const XMFLOAT3& v) { return nlohmann::json::array({v.x, v.y, v.z}); }

XMFLOAT3 DeserializeFloat3(const nlohmann::json& j, XMFLOAT3 def = {0.0f, 0.0f, 0.0f})
{
    if (!j.is_array() || j.size() < 3) return def;
    return { j[0].get<float>(), j[1].get<float>(), j[2].get<float>() };
}

const char* kKindNames[] = { "Glow", "Fire", "Smoke", "Spark", "Magic", "Electric", "Ring", "Star" };
const char* kLuaKindNames[] = { "glow", "fire", "smoke", "spark", "magic", "electric", "ring", "star" };
} // namespace

void VfxEditorPanel::Initialize(GraphicsDevice& device, DescriptorHeap* srvHeap, ResourceManager* resourceManager,
                                const std::wstring& shaderDir)
{
    m_device  = &device;
    m_srvHeap = srvHeap;

    m_previewRtvHeap.Initialize(device, D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1, false);
    float clearColor[4];
    ui::tok::Fill4(ui::tok::K::PreviewClearVfx, clearColor);
    m_previewRT.Initialize(device, &m_previewRtvHeap, srvHeap, kPreviewSize, kPreviewSize,
                           DXGI_FORMAT_R8G8B8A8_UNORM, clearColor);

    // LDR ターゲット向け PSO を自前で構築する独立インスタンス（メインの m_particleSystem とは別物）。
    // srvHeap/resourceManager を渡すことでプレビューでもテクスチャ貼り付けが確認できる。
    m_previewParticles.Initialize(device, DXGI_FORMAT_R8G8B8A8_UNORM,
                                  DXGI_FORMAT_D32_FLOAT, DXGI_FORMAT_R16G16_FLOAT, shaderDir,
                                  srvHeap, resourceManager);

    m_gfxInitialized = true;
    NewAsset();
}

void VfxEditorPanel::RecreatePipelines(GraphicsDevice& device)
{
    m_previewParticles.RecreatePipelines(device);
}

void VfxEditorPanel::RenderPreview3D(EditorContext& ctx, CommandList& cmd, f32 dt)
{
    if (!ctx.showVfxEditor || !m_gfxInitialized) return;

    m_previewTime += dt;
    m_previewParticles.SetTime(m_previewTime);

    // プレビューは rate<=0 でも見た目を確認できるよう最低放出量を保証する。
    const f32 previewRate = (m_current.rate > 0.0f) ? m_current.rate : 20.0f;
    m_emitAccum += previewRate * dt;
    int n = static_cast<int>(m_emitAccum);
    if (n > 0)
    {
        m_emitAccum -= static_cast<f32>(n);
        if (n > 64) n = 64;

        ParticleSystem::EmitParams p;
        p.pos = {0.0f, 0.0f, 0.0f};
        p.count = n;
        p.dir = m_current.dir;               p.spread   = m_current.spread;
        p.speed = m_current.speed;           p.speedVar = m_current.speedVar;
        p.size = m_current.size;             p.sizeEnd  = m_current.sizeEnd;
        p.sizeMid = m_current.sizeMid;
        p.life = m_current.life;             p.lifeVar  = m_current.lifeVar;
        p.color = m_current.color;           p.colorEnd = m_current.colorEnd;
        p.colorMid = m_current.colorMid;     p.hasColorMid = m_current.hasColorMid;
        p.hasColorEnd = true;
        p.intensity = m_current.intensity;
        p.gravity = m_current.gravity;       p.drag = m_current.drag; p.up = m_current.up;
        p.stretch = m_current.stretch;       p.kind = m_current.kind; p.blend = m_current.blend;
        p.orient = m_current.orient;
        p.turbStrength = m_current.turbStrength; p.turbFreq = m_current.turbFreq;
        p.flicker = m_current.flicker;       p.flickerFreq = m_current.flickerFreq;
        p.texturePath = m_current.texturePath;
        // ★プレビューにも歪み/ライトを渡す。渡していなかったので「画面歪み」スライダーを
        //   動かしてもプレビューは一切変わらず、そのまま実シーンへ適用すると
        //   **エフェクトが消えたように見える**（distort>0 の粒子はカラーパスに載らず
        //   歪みバッファへ回るので色の寄与がゼロになる）。真逆の嘘を 2 回ついていた。
        p.distort    = m_current.distort;
        p.light      = m_current.light;
        p.lightRange = m_current.lightRange;
        m_previewParticles.Emit(p);
    }
    m_previewParticles.Update(dt);

    // オービットカメラ（yaw/pitch/dist の球面座標 → LookAt）
    const XMVECTOR target = XMLoadFloat3(&m_camTarget);
    const f32 cp = std::cos(m_camPitch), sp = std::sin(m_camPitch);
    const f32 cy = std::cos(m_camYaw),   sy = std::sin(m_camYaw);
    const XMVECTOR offset = XMVectorScale(XMVectorSet(cp * cy, sp, cp * sy, 0.0f), m_camDist);
    const XMVECTOR eye = XMVectorAdd(target, offset);
    const XMMATRIX view = XMMatrixLookAtLH(eye, target, XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f));
    const XMMATRIX proj = XMMatrixPerspectiveFovLH(XMConvertToRadians(50.0f), 1.0f, 0.05f, 100.0f);
    const XMMATRIX viewProj = view * proj;

    const XMMATRIX invView = XMMatrixInverse(nullptr, view);
    XMFLOAT3 camRight, camUp, camPos;
    XMStoreFloat3(&camRight, invView.r[0]);
    XMStoreFloat3(&camUp,    invView.r[1]);
    XMStoreFloat3(&camPos,   invView.r[3]);

    m_previewRT.Transition(cmd, D3D12_RESOURCE_STATE_RENDER_TARGET);
    float clearColor[4];
    ui::tok::Fill4(ui::tok::K::PreviewClearVfx, clearColor);
    cmd.ClearRenderTarget(m_previewRT.GetRtv(), clearColor);

    ID3D12GraphicsCommandList* native = cmd.GetNative();
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = m_previewRT.GetRtv();
    native->OMSetRenderTargets(1, &rtv, FALSE, nullptr);   // 深度なし（パーティクルのみのプレビュー）
    cmd.SetViewportAndScissor(kPreviewSize, kPreviewSize);

    m_previewParticles.DisableSceneDepth();   // ソフトパーティクル無効（シーン深度が存在しないため）
    m_previewParticles.Render(native, viewProj, camRight, camUp, camPos);

    m_previewRT.Transition(cmd, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void VfxEditorPanel::RefreshAssetList(const std::string& assetsDir)
{
    m_assetNames.clear();
    const std::string dir = assetsDir + "vfx/";
    std::error_code ec;
    if (fs::exists(dir, ec))
    {
        for (auto& entry : fs::directory_iterator(dir, ec))
        {
            if (!entry.is_regular_file()) continue;
            if (entry.path().extension() != ".json") continue;
            m_assetNames.push_back(entry.path().stem().string());
        }
        std::sort(m_assetNames.begin(), m_assetNames.end());
    }
    m_assetListLoaded = true;
}

void VfxEditorPanel::NewAsset()
{
    m_current = VfxAsset{};
    std::snprintf(m_nameBuf, sizeof(m_nameBuf), "%s", m_current.name.c_str());
    m_doc.Reset(std::string(), Snapshot());
    if (m_gfxInitialized) m_previewParticles.Clear();
}

bool VfxEditorPanel::LoadAsset(const std::string& path)
{
    std::ifstream f(path);
    if (!f.is_open()) return false;
    nlohmann::json j;
    try { f >> j; } catch (...) { return false; }

    VfxAsset a;
    a.name        = j.value("name", fs::path(path).stem().string());
    a.kind        = j.value("kind", 1);
    a.blend       = j.value("blend", 0);
    a.orient      = j.value("orient", 0);
    a.rate        = j.value("rate", 30.0f);
    a.playOnStart = j.value("playOnStart", true);
    a.looping     = j.value("looping", true);
    a.duration    = j.value("duration", 1.0f);
    a.burstCount  = j.value("burstCount", 24);
    if (j.contains("dir")) a.dir = DeserializeFloat3(j["dir"], {0.0f, 1.0f, 0.0f});
    a.spread   = j.value("spread", 0.4f);
    a.speed    = j.value("speed", 3.0f);
    a.speedVar = j.value("speedVar", 0.4f);
    a.size     = j.value("size", 0.3f);
    a.sizeMid  = j.value("sizeMid", -1.0f);
    a.sizeEnd  = j.value("sizeEnd", 0.0f);
    a.life     = j.value("life", 0.8f);
    a.lifeVar  = j.value("lifeVar", 0.3f);
    if (j.contains("color"))    a.color    = DeserializeFloat3(j["color"],    {1.0f, 0.6f, 0.2f});
    if (j.contains("colorMid")) a.colorMid = DeserializeFloat3(j["colorMid"], {1.0f, 0.6f, 0.2f});
    if (j.contains("colorEnd")) a.colorEnd = DeserializeFloat3(j["colorEnd"], {1.0f, 0.12f, 0.05f});
    a.hasColorMid = j.value("hasColorMid", false);
    a.intensity   = j.value("intensity", 3.0f);
    a.gravity     = j.value("gravity", 0.0f);
    a.drag        = j.value("drag", 1.0f);
    a.up          = j.value("up", 0.0f);
    a.stretch     = j.value("stretch", 0.0f);
    a.turbStrength = j.value("turbStrength", 0.0f);
    a.turbFreq     = j.value("turbFreq", 1.0f);
    a.flicker      = j.value("flicker", 0.0f);
    a.flickerFreq  = j.value("flickerFreq", 18.0f);
    a.distort   = j.value("distort", 0.0f);
    a.light     = j.value("light", false);
    a.lightRange = j.value("lightRange", 3.0f);
    a.texturePath = j.value("texturePath", std::string());

    m_current = a;
    std::snprintf(m_nameBuf, sizeof(m_nameBuf), "%s", a.name.c_str());
    m_doc.Reset(path, Snapshot());
    if (m_gfxInitialized) m_previewParticles.Clear();
    return true;
}

nlohmann::json VfxEditorPanel::BuildJson() const
{
    nlohmann::json j;
    j["name"] = m_current.name;
    j["kind"] = m_current.kind;   j["blend"] = m_current.blend;
    j["orient"] = m_current.orient;
    j["rate"] = m_current.rate;   j["playOnStart"] = m_current.playOnStart;
    j["looping"] = m_current.looping; j["duration"] = m_current.duration;
    j["burstCount"] = m_current.burstCount;
    j["dir"] = SerializeFloat3(m_current.dir); j["spread"] = m_current.spread;
    j["speed"] = m_current.speed; j["speedVar"] = m_current.speedVar;
    j["size"] = m_current.size; j["sizeMid"] = m_current.sizeMid; j["sizeEnd"] = m_current.sizeEnd;
    j["life"] = m_current.life; j["lifeVar"] = m_current.lifeVar;
    j["color"]    = SerializeFloat3(m_current.color);
    j["colorMid"] = SerializeFloat3(m_current.colorMid);
    j["colorEnd"] = SerializeFloat3(m_current.colorEnd);
    j["hasColorMid"] = m_current.hasColorMid;
    j["intensity"] = m_current.intensity;
    j["gravity"] = m_current.gravity; j["drag"] = m_current.drag;
    j["up"] = m_current.up; j["stretch"] = m_current.stretch;
    j["turbStrength"] = m_current.turbStrength; j["turbFreq"] = m_current.turbFreq;
    j["flicker"] = m_current.flicker; j["flickerFreq"] = m_current.flickerFreq;
    j["distort"] = m_current.distort; j["light"] = m_current.light; j["lightRange"] = m_current.lightRange;
    j["texturePath"] = m_current.texturePath;
    return j;
}

bool VfxEditorPanel::SaveAsset(const std::string& path)
{
    const nlohmann::json j = BuildJson();
    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);
    // 一時ファイル→flush→検証→置き換え（途中で落ちても元の VFX アセットは無傷）
    const bool ok = static_cast<bool>(dx12e::atomicfile::WriteJson(fs::path(path), j, 2));
    if (ok) m_doc.Reset(path, j.dump());   // 保存した状態が「未保存でない」基準（名前を付けて保存でパスも切り替わる）
    return ok;
}

std::string VfxEditorPanel::UnsavedLabel() const
{
    if (!m_doc.DirtyNow([this] { return Snapshot(); })) return {};
    return "パーティクルエディタ（" + m_doc.FileLabel() + "）";
}

bool VfxEditorPanel::SaveForClose(std::string* why)
{
    if (!m_doc.HasPath())
    {
        if (why) *why = "パーティクルエディタは、先に名前を付けて保存してください";
        return false;
    }
    if (!SaveAsset(m_doc.Path()))
    {
        if (why) *why = "パーティクルを保存できませんでした: " + m_doc.FileLabel();
        return false;
    }
    return true;
}

void VfxEditorPanel::OnProjectChanged(bool discardContent)
{
    m_assetNames.clear();
    m_assetListLoaded = false;   // 次に描くとき、新しいプロジェクトの一覧を読み直す
    if (discardContent || !m_doc.DirtyNow([this] { return Snapshot(); })) NewAsset();
    else m_doc.ClearPath();      // 未保存の編集は残す。前のプロジェクトのファイルへ書かないよう、パスだけ外す
}

void VfxEditorPanel::RequestApply(entt::registry& reg, EditorContext& ctx, bool asNewLayer)
{
    const entt::entity e = ctx.selectedEntity;
    if (e == entt::null || !reg.valid(e) || !reg.all_of<ParticleEmitter>(e)) return;

    // 上書きで失われる内容があるときだけ確認（W1-A15）。MCP のセッション中でも仮想入力のときだけ出さない
    // （AI は押せない。Undo で戻せる）。実入力の人には、過去に MCP が接続していても確認する。
    if (vfxapply::ShouldConfirmReplace(reg.get<ParticleEmitter>(e), asNewLayer, ctx.aiSessionEver, vinput::Enabled()))
    {
        m_confirmEntity = e;
        m_confirmReg = &reg;
        m_confirmBefore = reg.get<ParticleEmitter>(e);
        m_openReplaceConfirm = true;
        return;
    }
    ApplyToSelected(reg, ctx, asNewLayer);
}

void VfxEditorPanel::ApplyToSelected(entt::registry& reg, EditorContext& ctx, bool asNewLayer)
{
    ApplyToEntity(reg, ctx, ctx.selectedEntity, asNewLayer);
}

void VfxEditorPanel::ApplyToEntity(entt::registry& reg, EditorContext& ctx, entt::entity e, bool asNewLayer)
{
    if (e == entt::null || !reg.valid(e) || !reg.all_of<ParticleEmitter>(e)) return;

    vfxapply::ApplyWithUndo(reg, e, ctx.undoSystem, m_current, m_doc.Path(), asNewLayer);
    m_statusMsg = "選択エンティティへ適用しました";
    m_statusFlash = 2.0f;
}

void VfxEditorPanel::SpawnEntity(entt::registry& reg, EditorContext& ctx,
                                 Scene* scene, const std::string& assetsDir)
{
    // 新規エンティティは 1 枚だけのエミッタとして作る（Inspector から後で足せる）。
    ParticleEmitter emitter{};
    emitter.layers.emplace_back();
    ParticleLayer& pe = emitter.layers[0];
    pe.name    = m_current.name;
    pe.vfxPath = m_doc.Path();
    pe.kind = m_current.kind;   pe.blend = m_current.blend;
    pe.orient = m_current.orient;
    pe.rate = m_current.rate;   pe.playOnStart = m_current.playOnStart;
    pe.looping = m_current.looping; pe.duration = m_current.duration;
    pe.dir = m_current.dir;     pe.spread = m_current.spread;
    pe.speed = m_current.speed; pe.speedVar = m_current.speedVar;
    pe.size = m_current.size;   pe.sizeEnd = m_current.sizeEnd; pe.sizeMid = m_current.sizeMid;
    pe.life = m_current.life;   pe.lifeVar = m_current.lifeVar;
    pe.color = m_current.color; pe.colorMid = m_current.colorMid; pe.colorEnd = m_current.colorEnd;
    pe.hasColorMid = m_current.hasColorMid;
    pe.intensity = m_current.intensity;
    pe.gravity = m_current.gravity; pe.drag = m_current.drag; pe.up = m_current.up;
    pe.stretch = m_current.stretch;
    pe.turbStrength = m_current.turbStrength; pe.turbFreq = m_current.turbFreq;
    pe.distort = m_current.distort;
    pe.light = m_current.light; pe.lightRange = m_current.lightRange;
    pe.flicker = m_current.flicker; pe.flickerFreq = m_current.flickerFreq;
    pe.texturePath = m_current.texturePath;

    XMFLOAT3 spawnPos{0.0f, 0.0f, 0.0f};
    if (ctx.selectedEntity != entt::null && reg.valid(ctx.selectedEntity) &&
        reg.all_of<Transform>(ctx.selectedEntity))
        spawnPos = reg.get<Transform>(ctx.selectedEntity).position;

    entt::entity e = reg.create();
    reg.emplace<NameTag>(e, NameTag{ m_current.name.empty() ? std::string("ParticleEmitter") : m_current.name });
    reg.emplace<Transform>(e, Transform{ spawnPos, {0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f} });
    reg.emplace<ParticleEmitter>(e, emitter);
    // ★Undo に積む。積まないと誤配置が Ctrl+Z で消えず、別の編集が代わりに戻る。
    if (scene)
        ctx.undoSystem.PushCommand(std::make_unique<SpawnEntityCommand>(scene, assetsDir, e));
    ctx.Select(e);
    m_statusMsg = "新規エンティティとして配置しました";
    m_statusFlash = 2.0f;
}

std::string VfxEditorPanel::BuildLuaSnippet() const
{
    const char* kindName  = (m_current.kind >= 0 && m_current.kind < 8) ? kLuaKindNames[m_current.kind] : "glow";
    const char* blendName = (m_current.blend == 1) ? "alpha" : "additive";

    std::ostringstream ss;
    ss << std::fixed << std::setprecision(3);
    ss << "-- " << m_current.name << "（パーティクルエディタで作成）\n";
    ss << "fx:burst{\n";
    ss << "  x=0, y=0, z=0, count=" << m_current.burstCount << ",\n";
    ss << "  dx=" << m_current.dir.x << ", dy=" << m_current.dir.y << ", dz=" << m_current.dir.z
       << ", spread=" << m_current.spread << ",\n";
    ss << "  speed=" << m_current.speed << ", speedVar=" << m_current.speedVar << ",\n";
    ss << "  size=" << m_current.size << ", sizeEnd=" << m_current.sizeEnd;
    if (m_current.sizeMid >= 0.0f) ss << ", sizeMid=" << m_current.sizeMid;
    ss << ",\n";
    ss << "  life=" << m_current.life << ", lifeVar=" << m_current.lifeVar << ",\n";
    ss << "  r=" << m_current.color.x << ", g=" << m_current.color.y << ", b=" << m_current.color.z << ",\n";
    ss << "  rEnd=" << m_current.colorEnd.x << ", gEnd=" << m_current.colorEnd.y
       << ", bEnd=" << m_current.colorEnd.z << ",\n";
    if (m_current.hasColorMid)
        ss << "  rMid=" << m_current.colorMid.x << ", gMid=" << m_current.colorMid.y
           << ", bMid=" << m_current.colorMid.z << ",\n";
    ss << "  kind=\"" << kindName << "\", blend=\"" << blendName << "\",\n";
    if (m_current.orient == 1)      ss << "  orient=\"horizontal\",\n";
    else if (m_current.orient == 2) ss << "  orient=\"vertical\",\n";
    ss << "  intensity=" << m_current.intensity << ", gravity=" << m_current.gravity
       << ", drag=" << m_current.drag << ", up=" << m_current.up
       << ", stretch=" << m_current.stretch << ",\n";
    if (m_current.turbStrength > 0.0f)
        ss << "  turbStrength=" << m_current.turbStrength << ", turbFreq=" << m_current.turbFreq << ",\n";
    if (m_current.flicker > 0.0f)
        ss << "  flicker=" << m_current.flicker << ", flickerFreq=" << m_current.flickerFreq << ",\n";
    if (m_current.distort > 0.0f)
        ss << "  distort=" << m_current.distort << ",\n";
    if (m_current.light)
        ss << "  light=true, lightRange=" << m_current.lightRange << ",\n";
    if (!m_current.texturePath.empty())
        ss << "  texture=\"" << m_current.texturePath << "\",\n";
    ss << "}\n";
    return ss.str();
}

void VfxEditorPanel::DrawColorGradient()
{
    ImGui::SeparatorText("色の変化 Color Over Life");

    const float barW = ImGui::GetContentRegionAvail().x;
    const float barH = ui::Px(26.0f);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();

    auto toU32 = [](const XMFLOAT3& c) {
        return ImGui::ColorConvertFloat4ToU32(ImVec4(c.x, c.y, c.z, 1.0f));
    };

    if (m_current.hasColorMid)
    {
        const float midX = p0.x + barW * 0.5f;
        dl->AddRectFilledMultiColor(p0, ImVec2(midX, p0.y + barH),
            toU32(m_current.color), toU32(m_current.colorMid),
            toU32(m_current.colorMid), toU32(m_current.color));
        dl->AddRectFilledMultiColor(ImVec2(midX, p0.y), ImVec2(p0.x + barW, p0.y + barH),
            toU32(m_current.colorMid), toU32(m_current.colorEnd),
            toU32(m_current.colorEnd), toU32(m_current.colorMid));
    }
    else
    {
        dl->AddRectFilledMultiColor(p0, ImVec2(p0.x + barW, p0.y + barH),
            toU32(m_current.color), toU32(m_current.colorEnd),
            toU32(m_current.colorEnd), toU32(m_current.color));
    }
    dl->AddRect(p0, ImVec2(p0.x + barW, p0.y + barH), ImGui::GetColorU32(theme::BorderStrong));
    ImGui::Dummy(ImVec2(barW, barH + ui::Px(4.0f)));

    if (pg::Begin("##vfxColor"))
    {
        pg::Checkbox("中間色を使う HasColorMid", &m_current.hasColorMid);
        pg::Color3("開始 Start", &m_current.color.x);
        if (m_current.hasColorMid)
            pg::Color3("中間 Mid", &m_current.colorMid.x);
        pg::Color3("終了 End", &m_current.colorEnd.x);
        pg::End();
    }
}

void VfxEditorPanel::DrawSizeCurve()
{
    ImGui::SeparatorText("サイズの変化 Size Over Life");

    bool useMid = (m_current.sizeMid >= 0.0f);
    if (pg::Begin("##vfxSizeMid"))
    {
        if (pg::Checkbox("中間サイズを使う HasSizeMid", &useMid))
            m_current.sizeMid = useMid ? (m_current.size + m_current.sizeEnd) * 0.5f : -1.0f;
        pg::End();
    }

    const float graphW = ImGui::GetContentRegionAvail().x;
    const float graphH = ui::Px(84.0f);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 p1 = ImVec2(p0.x + graphW, p0.y + graphH);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p0, p1, ImGui::GetColorU32(theme::InputBg));
    dl->AddRect(p0, p1, ImGui::GetColorU32(theme::BorderStrong));

    const float maxV = (std::max)({m_current.size, m_current.sizeEnd,
                                    useMid ? m_current.sizeMid : 0.0f, 0.05f}) * 1.35f;
    auto toPt = [&](float t, float v) {
        return ImVec2(p0.x + t * graphW, p1.y - (v / maxV) * graphH);
    };

    const ImVec2 ptStart = toPt(0.0f, m_current.size);
    const ImVec2 ptEnd   = toPt(1.0f, m_current.sizeEnd);
    const ImU32 curveCol = ImGui::GetColorU32(theme::AccentHover);
    if (useMid)
    {
        const ImVec2 ptMid = toPt(0.5f, m_current.sizeMid);
        dl->AddLine(ptStart, ptMid, curveCol, ui::PxF(2.0f));
        dl->AddLine(ptMid, ptEnd,   curveCol, ui::PxF(2.0f));
    }
    else
    {
        dl->AddLine(ptStart, ptEnd, curveCol, ui::PxF(2.0f));
    }

    ImGui::PushID("SizeCurve");
    auto handle = [&](const char* id, ImVec2 pos, float& value) {
        ImGui::SetCursorScreenPos(ImVec2(pos.x - ui::Px(6.0f), pos.y - ui::Px(6.0f)));
        ImGui::InvisibleButton(id, ui::Px(12.0f, 12.0f));
        const bool hovered = ImGui::IsItemHovered();
        const bool active  = ImGui::IsItemActive();
        if (active && ImGui::IsMouseDragging(ImGuiMouseButton_Left))
        {
            value -= ImGui::GetIO().MouseDelta.y / graphH * maxV;
            if (value < 0.0f) value = 0.0f;
        }
        dl->AddCircleFilled(pos, (hovered || active) ? ui::PxF(6.0f) : ui::PxF(4.5f),
            ImGui::GetColorU32(active ? theme::Warn : theme::Text));
    };
    handle("start", ptStart, m_current.size);
    if (useMid) handle("mid", toPt(0.5f, m_current.sizeMid), m_current.sizeMid);
    handle("end", ptEnd, m_current.sizeEnd);
    ImGui::PopID();

    ImGui::SetCursorScreenPos(ImVec2(p0.x, p1.y + ui::Px(6.0f)));

    if (pg::Begin("##vfxSize"))
    {
        pg::Float("開始 Start", &m_current.size, 0.01f, 0.0f, 20.0f);
        if (useMid)
            pg::Float("中間 Mid", &m_current.sizeMid, 0.01f, 0.0f, 20.0f);
        pg::Float("終了 End", &m_current.sizeEnd, 0.01f, 0.0f, 20.0f);
        pg::End();
    }
}

void VfxEditorPanel::RenderWindow(entt::registry& reg, EditorContext& ctx, const std::string& assetsDir,
                                  Scene* scene)
{
    if (!ctx.showVfxEditor) return;
    if (!m_doc.Initialized()) m_doc.Reset(m_doc.Path(), Snapshot());   // 初期状態を「未保存でない」基準にする
    if (!m_assetListLoaded) RefreshAssetList(assetsDir);
    const bool dirty = m_doc.DirtyThisFrame([this] { return Snapshot(); });

    // ID を専用にして過去バージョン(旧: 右下タブに強制ドックしていた時代)の imgui.ini 保存状態
    // （小さくドックされた Pos/Size/DockId）を引き継がないようにする。タイトル表示は "###" の前だけ。
    ImGui::SetNextWindowSize(ui::Px(900.0f, 720.0f), ImGuiCond_FirstUseEver);
    // NoDocking: 右下タブ領域(狭い)へ誤ってドッキングされて再び手狭になるのを防ぐ。常にフローティング。
    const std::string winTitle = std::string(dirty ? "パーティクルエディタ *" : "パーティクルエディタ") + "###VfxEditorPanelFloating";
    if (!ImGui::Begin(winTitle.c_str(), &ctx.showVfxEditor, ImGuiWindowFlags_NoDocking))
    {
        ImGui::End();
        return;
    }
    m_doc.RenderModals(ctx);
    // 3Dビューポートの上に重なって浮かぶことがあるので、ホバー中はシーンカメラのドラッグ/ホイール
    // 操作が同時に反応しないよう EditorContext 経由で伝える(プレビューのオービット操作漏れ対策)。
    // ThisFrame に書き、読む側は前フレームの確定値を見る。
    if (ImGui::IsWindowHovered(ImGuiHoveredFlags_RootAndChildWindows
                               | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem
                               | ImGuiHoveredFlags_AllowWhenBlockedByPopup))
        ctx.floatingToolWindowHoveredThisFrame = true;

    // ---- 左: アセット一覧 ----
    ImGui::BeginChild("##VfxAssetList", ImVec2(ui::Px(170.0f), 0.0f), true);
    ImGui::TextDisabled("VFX アセット");
    ImGui::Separator();
    if (ui::v2::Button("＋ 新規 New", ImVec2(-1.0f, 0.0f)))
        m_doc.RequestDiscardThen(dirty, [this] { NewAsset(); });   // 未保存の変更があれば確認してから
    if (ui::v2::Button("更新 Refresh", ImVec2(-1.0f, 0.0f))) RefreshAssetList(assetsDir);
    ImGui::Separator();
    for (auto& nm : m_assetNames)
    {
        const std::string path = assetsDir + "vfx/" + nm + ".json";
        const bool selected = (m_doc.Path() == path);
        if (ImGui::Selectable(nm.c_str(), selected) && !selected)
            m_doc.RequestDiscardThen(dirty, [this, path, &ctx] {
                if (!LoadAsset(path))
                    ctx.Notify(ui::ToastKind::Error, "読み込めませんでした: " + path);
            });
    }
    ImGui::EndChild();
    ImGui::SameLine();

    // ---- 右: プレビュー + パラメータ編集 ----
    ImGui::BeginChild("##VfxMain", ImVec2(0.0f, 0.0f));

    ImGui::SetNextItemWidth(ui::Px(220.0f));
    if (ui::InputText("名前 Name", m_nameBuf, sizeof(m_nameBuf)))
        m_current.name = m_nameBuf;

    ImGui::SameLine();
    // 保存: 開いているファイルがあればそこへ（名前欄は表示名）、無ければ名前欄から作る。
    // 名前を付けて保存: 名前欄の名前で保存（既にあれば上書きを確認。開いているファイル自身は確認なし）。
    // ファイル名の検証・上書き確認・失敗のトーストは共通部品（ToolDocSession）が行う。
    auto onSaved = [this, assetsDir](const std::string&) { RefreshAssetList(assetsDir); };
    auto doSave  = [this](const std::string& path) { return SaveAsset(path); };
    if (ui::v2::Button("保存 Save"))
        m_doc.RequestSave(ctx, assetsDir + "vfx/", m_current.name, /*saveAs=*/false, doSave, onSaved);

    ImGui::SameLine();
    if (ui::v2::Button("名前を付けて保存 Save As"))
        m_doc.RequestSave(ctx, assetsDir + "vfx/", m_current.name, /*saveAs=*/true, doSave, onSaved);

    if (m_doc.HasPath())
    {
        ImGui::SameLine();
        if (ui::v2::Button("削除 Delete"))
        {
            // 確認 → ごみ箱 → 結果を見てから通知。成功したら新規の状態へ戻す。
            m_doc.RequestDelete(m_doc.Path(), [this, assetsDir] { RefreshAssetList(assetsDir); NewAsset(); });
        }
    }
    // 名前欄（表示名）と開いているファイル名がずれているときは、どのファイルへ保存されるかを見せる
    if (m_doc.HasPath())
    {
        const std::string fileStem = fs::path(m_doc.Path()).stem().string();
        ImGui::TextDisabled("ファイル: %s.json%s", fileStem.c_str(),
                            fileStem != m_current.name ? "（名前を付けて保存で名前と揃えられます）" : "");
    }
    else
    {
        ImGui::TextDisabled("未保存の新規（保存すると vfx/%s.json）", m_current.name.c_str());
    }

    ImGui::Spacing();

    // プレビュー
    ImGui::BeginGroup();
    if (m_gfxInitialized)
    {
        // ImGui::Image は「掴めない」アイテムのため、その上で左ドラッグを始めるとImGui標準の
        // ウィンドウ移動として扱われ、回転操作と一緒に窓ごと動いてしまう。InvisibleButton を
        // 敷いてドラッグをアイテムとして捕捉し、画像は DrawList で重ね描きする(MaterialEditorPanelと同じ対処)。
        const D3D12_GPU_DESCRIPTOR_HANDLE h = m_srvHeap->GetGpuHandle(m_previewRT.GetSrvIndex());
        const ImVec2 imgPos = ImGui::GetCursorScreenPos();
        ImGui::InvisibleButton("##vfxPreviewOrbit", ui::Px(256.0f, 256.0f));
        ImGui::GetWindowDrawList()->AddImage(static_cast<ImTextureID>(h.ptr),
            imgPos, ImVec2(imgPos.x + ui::Px(256.0f), imgPos.y + ui::Px(256.0f)));

        ImGuiIO& io = ImGui::GetIO();
        // カーソル固定オービット(無限回転)。Win32 の物理カーソル位置を直接読み書きする
        // (GetCursorPos で移動量→SetCursorPos で即アンカーへ戻す)。MaterialEditorPanel と同じ対処。
        // ★仮想入力モード(AI 操作)は OS のカーソルに触らない: ImGui の MouseDelta で回す。
        if (vinput::Enabled())
        {
            if (ImGui::IsItemActive() && ImGui::IsMouseDown(ImGuiMouseButton_Left))
            {
                m_camYaw   += io.MouseDelta.x * 0.01f;
                m_camPitch += io.MouseDelta.y * 0.01f;
                m_camPitch = std::clamp(m_camPitch, -1.5f, 1.5f);
            }
        }
        else
        {
        if (ImGui::IsItemActivated())
        {
            POINT p;
            ::GetCursorPos(&p);
            m_orbitAnchorX = static_cast<f32>(p.x);
            m_orbitAnchorY = static_cast<f32>(p.y);
        }
        if (ImGui::IsItemActive() && ImGui::IsMouseDown(ImGuiMouseButton_Left))
        {
            POINT p;
            ::GetCursorPos(&p);
            m_camYaw   += (static_cast<f32>(p.x) - m_orbitAnchorX) * 0.01f;
            m_camPitch += (static_cast<f32>(p.y) - m_orbitAnchorY) * 0.01f;
            m_camPitch = std::clamp(m_camPitch, -1.5f, 1.5f);

            ::SetCursorPos(static_cast<int>(m_orbitAnchorX), static_cast<int>(m_orbitAnchorY));
            ImGui::SetMouseCursor(ImGuiMouseCursor_None);
        }
        }
        if (ImGui::IsItemHovered() && io.MouseWheel != 0.0f)
            m_camDist = std::clamp(m_camDist - io.MouseWheel * 0.4f, 1.0f, 30.0f);
    }
    else
    {
        ImGui::Dummy(ui::Px(256.0f, 256.0f));
    }
    if (ui::v2::Button("プレビューをクリア Clear", ImVec2(ui::Px(256.0f), 0.0f)))
        m_previewParticles.Clear();
    ImGui::TextDisabled("ドラッグ:回転 / ホイール:ズーム");
    ImGui::EndGroup();

    ImGui::SameLine();
    ImGui::BeginChild("##VfxEmission", ImVec2(0.0f, ui::Px(256.0f)), false);
    if (pg::Begin("##vfxEmission"))
    {
        pg::Combo("見た目 Kind", &m_current.kind, kKindNames, IM_ARRAYSIZE(kKindNames));
        const char* blends[] = { "加算 Additive", "アルファ Alpha" };
        pg::Combo("合成 Blend", &m_current.blend, blends, IM_ARRAYSIZE(blends));
        {
            const char* orients[] = { "ビルボード(カメラ正対)", "水平(地面向き)", "垂直(+Z正対)" };
            pg::Combo("向き Orient", &m_current.orient, orients, IM_ARRAYSIZE(orients),
                      "粒子クアッドの向き。水平=リング/衝撃波/魔法陣向け。\n"
                      "stretch>0 の速度ストレッチ時と GPUパーティクルでは無効");
        }

        {
            static char texBuf[260] = "";
            pg::Label("テクスチャ Texture",
                      "指定すると Kind の数式模様の代わりに画像をビルボード貼り付け表示する。\n"
                      "色は寿命カーブの頂点色で乗算、アルファは画像のアルファをそのまま使用。\n"
                      "assets からの相対パス。空=プロシージャル質感");
            ImGui::PushID("vfxtex");
            ui::InputTextWithHint("##vfxtex", "assets からの相対パス（空=プロシージャル）",
                                     texBuf, sizeof(texBuf));
            if (ImGui::IsItemDeactivatedAfterEdit()) m_current.texturePath = texBuf;
            if (!ImGui::IsItemActive() && m_current.texturePath != texBuf)
            {
                size_t n = m_current.texturePath.size();
                if (n >= sizeof(texBuf)) n = sizeof(texBuf) - 1;
                std::memcpy(texBuf, m_current.texturePath.c_str(), n);
                texBuf[n] = '\0';
            }
            ImGui::PopID();
        }
        pg::Group("放出（配置エンティティ用）");
        pg::Float("放出レート Rate(/s)", &m_current.rate, 0.5f, 0.0f, 500.0f);
        pg::Checkbox("Play開始で放出 PlayOnStart", &m_current.playOnStart);
        pg::Checkbox("ループ Looping", &m_current.looping);
        if (!m_current.looping)
            pg::Float("継続秒 Duration", &m_current.duration, 0.05f, 0.0f, 60.0f);
        pg::Int("Luaバースト数 BurstCount", &m_current.burstCount, 1, 1, 2000, nullptr,
                "「Luaコードをコピー」で生成する fx:burst{} が一度に出す粒子数");
        pg::End();
    }
    ImGui::EndChild();

    ImGui::Separator();

    ImGui::BeginChild("##VfxScroll", ImVec2(0.0f, -ui::Px(68.0f)));
    DrawColorGradient();
    ImGui::Spacing();
    DrawSizeCurve();
    if (pg::Begin("##vfxParams"))
    {
        pg::Group("寿命・輝度");
        pg::Float("寿命 Life(s)", &m_current.life, 0.01f, 0.01f, 30.0f);
        pg::SliderFloat("寿命ばらつき LifeVar", &m_current.lifeVar, 0.0f, 1.0f);
        pg::Float("輝度 Intensity", &m_current.intensity, 0.05f, 0.0f, 30.0f);
        pg::Group("動き");
        pg::Float3("方向 Dir", &m_current.dir.x, 0.01f);
        pg::SliderFloat("拡がり Spread", &m_current.spread, 0.0f, 1.0f);
        pg::Float("速度 Speed", &m_current.speed, 0.02f, 0.0f, 50.0f);
        pg::SliderFloat("速度ばらつき SpeedVar", &m_current.speedVar, 0.0f, 1.0f);
        pg::Float("重力 Gravity", &m_current.gravity, 0.02f, -50.0f, 50.0f);
        pg::Float("抵抗 Drag", &m_current.drag, 0.02f, 0.0f, 10.0f);
        pg::Float("上向き Up", &m_current.up, 0.02f, 0.0f, 10.0f);
        pg::Float("ストレッチ Stretch", &m_current.stretch, 0.02f, 0.0f, 10.0f);
        pg::Float("乱流 TurbStrength", &m_current.turbStrength, 0.01f, 0.0f, 10.0f);
        if (m_current.turbStrength > 0.0f)
            pg::Float("乱流の細かさ TurbFreq", &m_current.turbFreq, 0.01f, 0.01f, 10.0f);
        pg::Group("特殊効果");
        pg::SliderFloat("画面歪み Distort", &m_current.distort, 0.0f, 3.0f);
        pg::Checkbox("ライト放出 Light", &m_current.light);
        if (m_current.light)
            pg::Float("光の距離 LightRange", &m_current.lightRange, 0.05f, 0.1f, 50.0f);
        pg::SliderFloat("明滅 Flicker", &m_current.flicker, 0.0f, 1.0f);
        if (m_current.flicker > 0.0f)
            pg::Float("明滅の速さ FlickerFreq", &m_current.flickerFreq, 0.2f, 0.1f, 60.0f);
        pg::End();
    }
    ImGui::EndChild();

    ImGui::Separator();
    const bool canApply = ctx.selectedEntity != entt::null && reg.valid(ctx.selectedEntity)
                        && reg.all_of<ParticleEmitter>(ctx.selectedEntity);
    if (!canApply) ImGui::BeginDisabled();
    if (ui::v2::Button("選択エンティティへ適用")) RequestApply(reg, ctx, /*asNewLayer=*/false);
    ImGui::SetItemTooltip("選択中の放出器の 1 枚目を、このアセットの内容で置き換えます");
    ImGui::SameLine();
    if (ui::v2::Button("レイヤーとして追加"))    ApplyToSelected(reg, ctx, /*asNewLayer=*/true);
    ImGui::SetItemTooltip("既存のレイヤーを残したまま 1 枚足します。\n"
                          "炎の上に煙、その上に火の粉、のように重ねられます");
    if (!canApply) ImGui::EndDisabled();
    ImGui::SameLine();
    if (ui::v2::Button("新規エンティティとして配置")) SpawnEntity(reg, ctx, scene, assetsDir);
    ImGui::SameLine();
    if (ui::v2::Button("Luaコードをコピー"))
    {
        ImGui::SetClipboardText(BuildLuaSnippet().c_str());
        m_statusMsg = "Luaコードをクリップボードにコピーしました";
        m_statusFlash = 2.0f;
    }
    if (m_statusFlash > 0.0f)
    {
        ImGui::SameLine();
        ImGui::TextColored(theme::Good, "%s", m_statusMsg.c_str());
        m_statusFlash -= ImGui::GetIO().DeltaTime;
    }

    // ---- W1-A15: 「適用」の置き換え確認（レイヤー 0 に中身があるとき） ----
    if (m_openReplaceConfirm)
    {
        ImGui::OpenPopup("レイヤー 0 を置き換えます###VfxReplaceLayer0Popup");
        m_openReplaceConfirm = false;
    }
    // GG の確認の語彙（題 + 主尺 + 本文 + Esc / Tab の案内 + 破壊的は取り消しが先にフォーカス）。W2-A9
    const ui::ConfirmDesc replaceDesc{ "レイヤー 0 を置き換えます", "選択中の放出器のレイヤー 0 を、このアセットの内容で置き換えます。", "置き換え",
                                       "Ctrl+Z で元に戻せます。残したいときは「レイヤーとして追加」を使ってください。", true };
    const ui::ConfirmResult replaceRes = ui::ConfirmModal("レイヤー 0 を置き換えます###VfxReplaceLayer0Popup", replaceDesc);
    {
        if (replaceRes == ui::ConfirmResult::Confirm)
        {
            // 確認中に選択が変わっても、確認を出した相手に適用する
            // シーンが入れ替わっていたら（別レジストリ、または同じ id の別の放出器）適用せず閉じる
            if (m_confirmEntity != entt::null && m_confirmReg == &reg && reg.valid(m_confirmEntity)
                && reg.all_of<ParticleEmitter>(m_confirmEntity)
                && reg.get<ParticleEmitter>(m_confirmEntity) == m_confirmBefore)
            {
                ApplyToEntity(reg, ctx, m_confirmEntity, /*asNewLayer=*/false);
            }
            else
            {
                m_statusMsg = "確認中に対象が変わったため、適用しませんでした";
                m_statusFlash = 3.0f;
            }
            m_confirmEntity = entt::null; m_confirmReg = nullptr; m_confirmBefore = ParticleEmitter{};
        }
        else if (replaceRes == ui::ConfirmResult::Cancel)
        {
            m_confirmEntity = entt::null; m_confirmReg = nullptr; m_confirmBefore = ParticleEmitter{};
        }
    }

    ImGui::EndChild();
    ImGui::End();
}

} // namespace dx12e
