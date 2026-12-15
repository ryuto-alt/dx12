// ===========================================================================
// プレイ記録（core/playlog/PlayRecorder）と Application の配線。
// 設計は docs/DEBUG_TOOLS_DESIGN.md §2。Application.h は変えず、private への出入り口は AppAccess の dbg-recorder ブロック。
//   PlaylogBegin / PlaylogEnd   … Play の開始・終了（EnterPlayMode / ExitPlayMode / Shutdown）
//   PlaylogUpdate               … Application::Update の末尾（シミュレーションが走るフレームだけ）
//   PlaylogFrameEnd             … RecordPerfFrame の末尾（ヒッチの内訳は直前のフレームの PerfFrame から取る）
//   PlaylogShotHook / ShotPump  … スクショ（バックバッファの矩形を専用の readback へコピー → フェンス完了で取り出す）
// ===========================================================================
#include "core/ApplicationInternal.h"
#include "core/sub/LoadingState.h"
#include "core/sub/ProjectState.h"
#include "core/AppAccess.h"
#include "core/LogLocation.h"
#include "core/PlayDebugNote.h"
#include "core/Version.h"
#include "core/loading/SceneLoadPipeline.h"
#include "core/PathResolver.h"
#include "core/mcp/McpImageEncode.h"
#include "core/playlog/PlayRecorder.h"
#include "core/playlog/PlaylogKeyNames.h"
#include "scene/SceneSerializer.h"

#include <algorithm>
#include <cmath>
#include <dxgi1_4.h>
#include <fstream>
#include <shlobj.h>

namespace dx12e
{
namespace {

using json = nlohmann::json;

std::string WideToUtf8(const std::wstring& w)
{
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::string CpuName()
{
    char buf[256] = {};
    DWORD sz = sizeof(buf);
    if (RegGetValueA(HKEY_LOCAL_MACHINE, "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", "ProcessorNameString",
                     RRF_RT_REG_SZ, nullptr, buf, &sz) != ERROR_SUCCESS) return {};
    std::string s(buf);
    while (!s.empty() && s.back() == ' ') s.pop_back();
    return s;
}

std::string OsName()
{
    using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
    OSVERSIONINFOW vi{};
    vi.dwOSVersionInfoSize = sizeof(vi);
    if (HMODULE nt = GetModuleHandleW(L"ntdll.dll"))
        if (auto fn = reinterpret_cast<RtlGetVersionFn>(GetProcAddress(nt, "RtlGetVersion")))
            fn(&vi);
    return "Windows " + std::to_string(vi.dwMajorVersion) + "." + std::to_string(vi.dwMinorVersion) + "." + std::to_string(vi.dwBuildNumber);
}

std::string GpuNameOf(ID3D12Device* dev)
{
    if (!dev) return {};
    Microsoft::WRL::ComPtr<IDXGIFactory4> fac;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&fac)))) return {};
    Microsoft::WRL::ComPtr<IDXGIAdapter1> ad;
    if (FAILED(fac->EnumAdapterByLuid(dev->GetAdapterLuid(), IID_PPV_ARGS(&ad)))) return {};
    DXGI_ADAPTER_DESC1 d{};
    if (FAILED(ad->GetDesc1(&d))) return {};
    return WideToUtf8(d.Description);
}

// スクショ 1 枚ぶんの readback（1 枚ずつ。撮っている間は次を撮らない）。
struct ShotState
{
    bool active = false;          // コピーを積んだ
    bool fenceSet = false;
    u64  fence = 0;
    u32  w = 0, h = 0, pitch = 0;
    u64  bytes = 0;
    u32  format = 0;
    playlog::ShotRequest req;
    Microsoft::WRL::ComPtr<ID3D12Resource> readback;
};
ShotState g_shot;

bool IsNan3(const DirectX::XMFLOAT3& v)
{
    return !std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z);
}

} // namespace

// ---------------------------------------------------------------------------
void AppAccess::PlaylogBegin(Application& a)
{
    if (!a.m_scene) return;
    // 配布ゲーム（封印ランタイム）は記録しない。開発ビルドのゲームは --playlog を付けたときだけ。
    if (a.m_isGameMode && !playlog::GameDevRequested()) return;

    playlog::BeginInfo bi;
    bi.settings = playlog::SettingsFromValues(a.PersistGet("playlog.enabled", 1.0), a.PersistGet("playlog.maxSessions", 30.0),
                                              a.PersistGet("playlog.maxMB", 1024.0), a.PersistGet("playlog.shots", 1.0));
    if (!bi.settings.enabled) return;

    bi.engineVersion = kEngineVersion;
    bi.scene = a.m_currentSceneRel;
    bi.project = a.Sub<ProjectState>().projectInfo.name;
    bi.projectRoot = a.Sub<ProjectState>().projectInfo.rootDir;
    if (a.m_isGameMode)
    {
        bi.mode = "game-dev";
        wchar_t exe[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        const std::string title = bi.project.empty() ? WideToUtf8(std::filesystem::path(exe).stem().wstring()) : bi.project;
        if (bi.project.empty()) bi.project = title;
        wchar_t* lad = nullptr;
        std::filesystem::path base;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &lad)) && lad) base = lad;
        if (lad) CoTaskMemFree(lad);
        if (base.empty()) return;
        const std::string folder = loglocation::SanitizeFolderName(title);
        bi.baseDir = base / mcpimg::PathFromUtf8(folder) / L"playlogs";
    }
    else
    {
        bi.mode = "editor";
        if (a.Sub<ProjectState>().projectInfo.rootDir.empty())
        {
            // プロジェクトを開いていない（組み込みパス）。ユーザー領域へ置く。
            wchar_t* lad = nullptr;
            std::filesystem::path base;
            if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &lad)) && lad) base = lad;
            if (lad) CoTaskMemFree(lad);
            if (base.empty()) return;
            bi.baseDir = base / L"UnoEngine" / L"playlogs";
            if (bi.project.empty()) bi.project = "(builtin)";
        }
        else
        {
            bi.baseDir = mcpimg::PathFromUtf8(a.Sub<ProjectState>().projectInfo.rootDir) / L".uno" / L"playlogs";
        }
    }
    bi.gpu = a.m_graphicsDevice ? GpuNameOf(a.m_graphicsDevice->GetDevice()) : std::string();
    bi.cpu = CpuName();
    bi.os = OsName();

    // 初回だけ: .gitignore に .uno/ が無ければ追記を提案する（勝手に書き換えない）。
    static bool s_gitignoreChecked = false;
    if (!s_gitignoreChecked && !a.m_isGameMode && !a.Sub<ProjectState>().projectInfo.rootDir.empty())
    {
        s_gitignoreChecked = true;
        std::error_code ec;
        const auto gi = mcpimg::PathFromUtf8(a.Sub<ProjectState>().projectInfo.rootDir) / L".gitignore";
        if (std::filesystem::exists(mcpimg::PathFromUtf8(a.Sub<ProjectState>().projectInfo.rootDir) / L".git", ec))
        {
            std::ifstream f(gi, std::ios::binary);
            const std::string t((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            if (t.find(".uno/") == std::string::npos)
                Logger::Info("[playlog] .gitignore に \".uno/\" を足してください（プレイ記録をコミットしないため）");
        }
    }

    auto& rec = playlog::Recorder();
    Application* app = &a;
    playlog::WorldProbe probe;
    probe.entityName = [app](uint32_t id) -> std::string {
        if (!app->m_scene) return {};
        auto& reg = app->m_scene->GetRegistry();
        const entt::entity e = static_cast<entt::entity>(id);
        if (!reg.valid(e)) return {};
        const auto* nt = reg.try_get<NameTag>(e);
        return nt ? nt->name : std::string();
    };
    // プレイヤー: 名前が Player（大文字小文字は問わない）のエンティティ。無ければ CharacterController を持つ最初のもの。
    auto findPlayer = [app]() -> entt::entity {
        static entt::entity cached = entt::null;
        if (!app->m_scene) return entt::null;
        auto& reg = app->m_scene->GetRegistry();
        if (cached != entt::null && reg.valid(cached) && reg.all_of<Transform>(cached)) return cached;
        cached = entt::null;
        for (auto [e, nt, tr] : reg.view<NameTag, Transform>().each())
        {
            (void)tr;
            std::string n = nt.name;
            for (char& c : n) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (n == "player") { cached = e; return e; }
        }
        for (auto e : reg.view<CharacterController, Transform>()) { cached = e; return e; }
        return entt::null;
    };
    probe.player = [app, findPlayer](float out[3]) -> bool {
        const entt::entity e = findPlayer();
        if (e == entt::null) return false;
        const auto& p = app->m_scene->GetRegistry().get<Transform>(e).position;
        out[0] = p.x; out[1] = p.y; out[2] = p.z;
        return true;
    };
    probe.entityCount = [app]() -> size_t { return app->m_scene ? app->m_scene->GetRegistry().view<Transform>().size() : 0; };
    probe.scanAnomalies = [app](std::vector<std::pair<std::string, std::string>>& out) {
        if (!app->m_scene) return;
        auto& reg = app->m_scene->GetRegistry();
        for (auto [e, tr] : reg.view<Transform>().each())
        {
            if (out.size() >= 8) break;
            const bool bad = IsNan3(tr.position) || IsNan3(tr.scale);
            bool fell = false;
            if (!bad && tr.position.y < -500.0f)
            {
                const auto* rb = reg.try_get<RigidBody>(e);
                fell = reg.all_of<CharacterController>(e) || (rb && rb->motionType != MotionType::Static);
            }
            if (!bad && !fell) continue;
            const auto* nt = reg.try_get<NameTag>(e);
            out.emplace_back(bad ? "nan_transform" : "fell_out_of_world", nt ? nt->name : "entity " + std::to_string(static_cast<u32>(e)));
        }
    };
    // しおりの状態（§2.4）: プレイヤーとカメラ・選択中と近く（15m 以内、最大 50 体）のコンポーネント。
    probe.snapshot = [app, findPlayer](json& out) {
        if (!app->m_scene) return;
        auto& reg = app->m_scene->GetRegistry();
        const std::string assets = PathResolver::AssetsDir();
        auto xf = [](const Transform& t) {
            return json{{"position", {t.position.x, t.position.y, t.position.z}}, {"rotation", {t.rotation.x, t.rotation.y, t.rotation.z}}};
        };
        DirectX::XMFLOAT3 center{0, 0, 0};
        bool haveCenter = false;
        const entt::entity pl = findPlayer();
        if (pl != entt::null)
        {
            const auto& t = reg.get<Transform>(pl);
            out["player"] = xf(t);
            if (const auto* nt = reg.try_get<NameTag>(pl)) out["player"]["name"] = nt->name;
            center = t.position; haveCenter = true;
        }
        if (app->m_camera)
        {
            const auto p = app->m_camera->GetPosition();
            out["camera"] = {{"position", {p.x, p.y, p.z}}, {"yaw", app->m_camera->GetYaw()}, {"pitch", app->m_camera->GetPitch()}};
            if (!haveCenter) { center = p; haveCenter = true; }
        }
        std::vector<entt::entity> list;
        json sel = json::array();
        if (app->m_editorCtx)
            for (auto e : app->m_editorCtx->selectedEntities)
                if (reg.valid(e)) { list.push_back(e); if (const auto* nt = reg.try_get<NameTag>(e)) sel.push_back(nt->name); }
        out["selected"] = sel;
        if (haveCenter)
        {
            std::vector<std::pair<float, entt::entity>> nearby;
            for (auto [e, tr] : reg.view<Transform>().each())
            {
                const float dx = tr.position.x - center.x, dy = tr.position.y - center.y, dz = tr.position.z - center.z;
                const float d2 = dx * dx + dy * dy + dz * dz;
                if (d2 <= 15.0f * 15.0f) nearby.emplace_back(d2, e);
            }
            std::sort(nearby.begin(), nearby.end(), [](const auto& l, const auto& r) { return l.first < r.first; });
            for (const auto& n : nearby)
            {
                if (list.size() >= 50) break;
                if (std::find(list.begin(), list.end(), n.second) == list.end()) list.push_back(n.second);
            }
        }
        json ents = json::array();
        for (auto e : list)
        {
            const std::string s = SceneSerializer::SerializeEntity(*app->m_scene, e, assets);
            json j = json::parse(s, nullptr, false);
            if (!j.is_discarded()) ents.push_back(std::move(j));
        }
        out["entities"] = std::move(ents);
    };
    rec.SetProbe(std::move(probe));

    if (!rec.Begin(bi)) return;
    a.m_eventBus.SetTap([](const EngineEvent& e) { playlog::Recorder().OnEngineEvent(e); });
    static bool s_listener = false;
    if (!s_listener) { s_listener = true; a.Sub<LoadingState>().loadPipe.AddListener(playlog::LoadListenerInstance()); }
}

void AppAccess::PlaylogEnd(Application& a, const char* reason)
{
    auto& rec = playlog::Recorder();
    if (!rec.IsRecording()) return;
    a.m_eventBus.SetTap({});
    rec.End(reason);
    g_shot = ShotState{};
}

void AppAccess::PlaylogUpdate(Application& a)
{
    auto& rec = playlog::Recorder();
    if (!rec.IsRecording() || !a.m_inputSystem) return;
    const InputSystem& input = *a.m_inputSystem;
    static playlog::FrameInput fin;   // 毎フレーム作り直さない（256 本の bool を上書きするだけ）
    for (int vk = 0; vk < 256; ++vk) fin.keys[vk] = input.IsKeyDown(vk);
    fin.padConnected = input.IsPadConnected(0);
    fin.padBits = 0;
    if (fin.padConnected)
        for (size_t i = 0;; ++i)
        {
            uint32_t bit = 0;
            if (!playlog::PadBitName(i, bit)) break;
            if (input.IsPadButtonDown(0, static_cast<int>(bit))) fin.padBits |= bit;
        }
    fin.mouseDx = input.GetMouseDeltaX();
    fin.mouseDy = input.GetMouseDeltaY();
    fin.hasCam = a.m_camera != nullptr;
    if (a.m_camera)
    {
        const auto p = a.m_camera->GetPosition();
        fin.camPos[0] = p.x; fin.camPos[1] = p.y; fin.camPos[2] = p.z;
        fin.camYaw = a.m_camera->GetYaw();
        fin.camPitch = a.m_camera->GetPitch();
    }
    fin.fps = a.m_gameClock.GetFPS();
    fin.gameDevMode = a.m_isGameMode;
    rec.Update(fin);
}

void NotePlayDebug(const char* kind, const std::string& msg)
{
    playlog::Recorder().Note(kind ? kind : "note", msg, json::object());
}

void AppAccess::PlaylogFrameEnd(Application& a, double frameMs)
{
    auto& rec = playlog::Recorder();
    if (!rec.IsRecording()) return;
    Application* app = &a;
    rec.OnFrameEnd(frameMs, [app](json& d) {
        // いま書いた PerfFrame（RecordPerfFrame が履歴へ入れた直後）から内訳を取る。0.05ms 未満の項は省く。
        if (app->m_perfTotalFrames == 0) return;
        const auto& f = app->m_perfHistory[static_cast<size_t>((app->m_perfTotalFrames - 1) % Application::kPerfHistory)];
        auto r2 = [](double v) { return std::round(v * 100.0) / 100.0; };
        json cpu = json::object(), gpu = json::object();
        for (u32 s = 0; s < CpuScopeCount; ++s)
            if (f.cpuMs[s] >= 0.05f) cpu[appdetail::CpuScopeName(s)] = r2(static_cast<double>(f.cpuMs[s]));
        for (u32 s = 0; s < Application::kPerfGpuScopes && s < GpuTimer::Count; ++s)
            if (f.gpuMs[s] >= 0.05f) gpu[GpuTimer::Name(s)] = r2(static_cast<double>(f.gpuMs[s]));
        d["workMs"] = r2(static_cast<double>(f.workMs));
        d["fenceWaitMs"] = r2(static_cast<double>(f.fenceWaitMs));
        d["presentMs"] = r2(static_cast<double>(f.presentMs));
        d["drawCalls"] = f.draws;
        d["cpuScopeMs"] = std::move(cpu);
        d["gpuPassMs"] = std::move(gpu);
    });
}

// Render() の ImGui 前（afterImGui=false）で呼ばれる。撮る依頼があれば専用の readback へコピーを積む。
void AppAccess::PlaylogShotHook(Application& a, ID3D12GraphicsCommandList* cmd, ID3D12Resource* backBuffer,
                                u32 vpX, u32 vpY, u32 vpW, u32 vpH)
{
    auto& rec = playlog::Recorder();
    if (!rec.ShotPending() || g_shot.active || !cmd || !backBuffer || !a.m_graphicsDevice) return;
    auto* dev = a.m_graphicsDevice->GetDevice();
    if (!dev) return;
    const D3D12_RESOURCE_DESC bb = backBuffer->GetDesc();
    const u32 fullW = static_cast<u32>(bb.Width), fullH = bb.Height;
    if (vpW == 0 || vpH == 0 || vpX >= fullW || vpY >= fullH) return;   // 最小化・リサイズ中。依頼は残す
    vpW = (std::min)(vpW, fullW - vpX);
    vpH = (std::min)(vpH, fullH - vpY);
    playlog::ShotRequest req;
    if (!rec.PollShotRequest(req)) return;

    D3D12_RESOURCE_DESC rd = bb;
    rd.Width = vpW; rd.Height = vpH;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
    UINT rows = 0;
    UINT64 rowSize = 0, total = 0;
    dev->GetCopyableFootprints(&rd, 0, 1, 0, &fp, &rows, &rowSize, &total);
    D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_READBACK};
    D3D12_RESOURCE_DESC bd{};
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Width = total; bd.Height = 1; bd.DepthOrArraySize = 1; bd.MipLevels = 1;
    bd.Format = DXGI_FORMAT_UNKNOWN; bd.SampleDesc.Count = 1; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    Microsoft::WRL::ComPtr<ID3D12Resource> rb;
    if (FAILED(dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&rb)))) return;

    auto barrier = [&](D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
        D3D12_RESOURCE_BARRIER br{};
        br.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        br.Transition.pResource = backBuffer;
        br.Transition.StateBefore = from; br.Transition.StateAfter = to;
        br.Transition.Subresource = 0;
        cmd->ResourceBarrier(1, &br);
    };
    barrier(D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
    D3D12_TEXTURE_COPY_LOCATION src{};
    src.pResource = backBuffer; src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX; src.SubresourceIndex = 0;
    D3D12_TEXTURE_COPY_LOCATION dst{};
    dst.pResource = rb.Get(); dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; dst.PlacedFootprint = fp;
    const D3D12_BOX box{vpX, vpY, 0, vpX + vpW, vpY + vpH, 1};
    cmd->CopyTextureRegion(&dst, 0, 0, 0, &src, &box);
    barrier(D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);

    g_shot.active = true; g_shot.fenceSet = false;
    g_shot.w = vpW; g_shot.h = vpH; g_shot.pitch = fp.Footprint.RowPitch; g_shot.bytes = total;
    g_shot.format = static_cast<u32>(bb.Format);
    g_shot.req = std::move(req);
    g_shot.readback = std::move(rb);
}

// Render() の後（FinishFinalScreenshot の隣）。フェンスが進んだら読み出して書き出しスレッドへ渡す（待たない）。
void AppAccess::PlaylogShotPump(Application& a)
{
    if (!g_shot.active) return;
    auto& rec = playlog::Recorder();
    if (!rec.IsRecording() || !a.m_commandQueue) { g_shot = ShotState{}; return; }
    if (!g_shot.fenceSet) { g_shot.fence = a.m_commandQueue->GetLastSignaledValue(); g_shot.fenceSet = true; return; }
    if (a.m_commandQueue->GetCompletedValue() < g_shot.fence) return;

    void* mapped = nullptr;
    D3D12_RANGE rr{0, static_cast<SIZE_T>(g_shot.bytes)};
    if (SUCCEEDED(g_shot.readback->Map(0, &rr, &mapped)))
    {
        const bool bgraSrc = g_shot.format == DXGI_FORMAT_B8G8R8A8_UNORM || g_shot.format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
        std::vector<uint8_t> px(static_cast<size_t>(g_shot.w) * g_shot.h * 4);
        const auto* base = static_cast<const uint8_t*>(mapped);
        for (u32 y = 0; y < g_shot.h; ++y)
        {
            const uint8_t* in = base + static_cast<size_t>(g_shot.pitch) * y;
            uint8_t* out = &px[static_cast<size_t>(g_shot.w) * 4 * y];
            if (bgraSrc) { std::memcpy(out, in, static_cast<size_t>(g_shot.w) * 4); for (u32 x = 0; x < g_shot.w; ++x) out[x * 4 + 3] = 255; }
            else for (u32 x = 0; x < g_shot.w; ++x) { out[x * 4] = in[x * 4 + 2]; out[x * 4 + 1] = in[x * 4 + 1]; out[x * 4 + 2] = in[x * 4]; out[x * 4 + 3] = 255; }
        }
        D3D12_RANGE wr{0, 0};
        g_shot.readback->Unmap(0, &wr);
        rec.SubmitShot(g_shot.req, std::move(px), g_shot.w, g_shot.h);
    }
    g_shot = ShotState{};
}

// プレイ記録パネルの「この位置からテストプレイ」。名前が Player のエンティティ（無ければ CharacterController を持つ最初のもの）と
// カメラを、しおりの位置へ置く。1 回で消える。見つからなければログ 1 行だけ（Play は普通に始まる）。
void AppAccess::PlaylogApplyStartOverride(Application& a)
{
    if (!a.m_editorCtx || !a.m_editorCtx->playStartOverride.pending) return;
    const auto o = a.m_editorCtx->playStartOverride;
    a.m_editorCtx->playStartOverride = {};
    if (a.m_scene && o.hasPlayer)
    {
        auto& reg = a.m_scene->GetRegistry();
        entt::entity pl = entt::null;
        for (auto [e, nt, tr] : reg.view<NameTag, Transform>().each())
        {
            (void)tr;
            std::string n = nt.name;
            for (char& c : n) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (n == "player") { pl = e; break; }
        }
        if (pl == entt::null)
            for (auto e : reg.view<CharacterController, Transform>()) { pl = e; break; }
        if (pl != entt::null)
        {
            auto& t = reg.get<Transform>(pl);
            t.position = {o.player[0], o.player[1], o.player[2]};
            Logger::Info("[playlog] しおりの位置からテストプレイ: プレイヤーを ({:.1f}, {:.1f}, {:.1f}) へ置きました", o.player[0], o.player[1], o.player[2]);
        }
        else Logger::Warn("[playlog] しおりの位置からテストプレイ: プレイヤー（Player / CharacterController）が見つかりません");
    }
    if (a.m_camera && o.hasCamera)
    {
        a.m_camera->SetPosition({o.camPos[0], o.camPos[1], o.camPos[2]});
        a.m_camera->SetYaw(o.camYaw);
        a.m_camera->SetPitch(o.camPitch);
    }
}

std::filesystem::path AppAccess::PlaylogBaseDir(Application& a)
{
    auto cur = playlog::Recorder().CurrentSessionDir();
    if (!cur.empty()) return cur.parent_path();
    if (a.m_isGameMode || a.Sub<ProjectState>().projectInfo.rootDir.empty()) return {};
    return mcpimg::PathFromUtf8(a.Sub<ProjectState>().projectInfo.rootDir) / L".uno" / L"playlogs";
}

} // namespace dx12e
