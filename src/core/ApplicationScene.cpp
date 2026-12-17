// ===========================================================================
// Application: シーンのロード / Play⇔Editor 遷移 / 永続化
// ---------------------------------------------------------------------------
// Application.cpp から機械分割した実装 TU。分割の全体像は ApplicationInternal.h。
// ===========================================================================
#include "core/SplitScreen.h"
#include "core/sub/PlayState.h"
#include "core/sub/LightingState.h"
#include "ecs/components/AudioSource.h"
#include "ecs/components/Brain.h"
#include "ecs/components/CameraComponent.h"
#include "ecs/components/CharacterController.h"
#include "ecs/components/Colliders.h"
#include "ecs/components/EntityGuid.h"
#include "ecs/components/EntityRefs.h"
#include "ecs/components/GridPlane.h"
#include "ecs/components/Lights.h"
#include "ecs/components/LuaScript.h"
#include "ecs/components/MeshRenderer.h"
#include "ecs/components/NameTag.h"
#include "ecs/components/ReflectionProbe.h"
#include "ecs/components/RigidBody.h"
#include "ecs/components/Transform.h"
#include "ecs/components/Trigger.h"
#include "core/ApplicationInternal.h"
#include "core/sub/LoadingState.h"
#include "core/sub/ProjectState.h"
#include "core/sub/McpJobState.h"
#include "core/sub/McpIoState.h"
#include "core/AtmosphereHost.h"       // kAtmosphereSkyPath（大気の環境の目印）
#include "core/jobs/JobSystem.h"       // HDR / EXR の準備を job へ（IBL）
#include "renderer/IBLBaker.h"
#include "resource/TextureLoader.h"
#include <chrono>
#include "editor/ViewportLogic.h"      // vp::kTargetAspect（画面比 16:9 の出どころ）
#include "editor/EditorSfxControl.h"   // W2-BD-B6b: play.start / play.stop（エディタの Play / Stop だけ）
#include "core/AppAccess.h"           // RQ-B4: OnSceneEntitiesRebuilt（GuidIndex の作り直しの通知）
#include "core/SceneSwitchProfile.h"  // 段 0: シーン切替の計測
#include "core/AtomicFileJson.h"
#include "editor/panels/GitTeamPanel.h"  // 開くときの LFS ロック警告（段階 4-A）
#include "resource/AssetPrewarmer.h"   // BeginAssetPrewarm（バックグラウンドの BC 圧縮先読み）
#include "resource/EnvironmentConvert.h" // .hdr / .exr の判別（スカイボックス）
#include "core/save/PlayerFiles.h"      // settings.bin / 旧 settings.json の移行
#include "core/save/UserData.h"
#include "core/save/SaveService.h"      // save.write の scene（WireScriptCallbacks）
#include "core/SequencerHost.h"       // シーケンサー S1b（Play 直前の復元 / カメラのシェイク）
#include "core/loading/ScenePrepare.h"   // シーンの準備（旧シーンを壊す前の検証）
#include "scene/ScenePartition.h"    // 分割保存のシーンの参照アセット収集（CollectSceneAssetRefs）
#include "scene/Cook.h"               // クック済みシーン（.unoscene）のアセット参照表（CollectSceneAssetRefs）

namespace dx12e
{
using namespace appdetail;


void Application::LoadEditorIcons(ID3D12GraphicsCommandList* cmdList)
{
    auto load = [&](const char* name) -> u64
    {
        std::string p = PathResolver::AssetsDir() + "editor/icons/" + name + ".png";
        if (!std::filesystem::exists(p)) return 0;
        std::wstring wp = PathResolver::Utf8ToWide(p);
        Texture* t = m_resourceManager->GetOrLoadTexture(wp, cmdList, true);
        if (!t) return 0;
        return m_srvHeap->GetGpuHandle(t->GetSrvIndex()).ptr;
    };
    m_icons.logo        = load("logo");
    m_icons.newProject  = load("new_project");
    m_icons.openProject = load("open_project");
    m_icons.recent      = load("recent");
    m_icons.save        = load("save");
    m_icons.git         = load("git");
    m_icons.github      = load("github");
    m_icons.commit      = load("commit");
    m_icons.push        = load("push");
    m_icons.pull        = load("pull");
    m_icons.fetch       = load("fetch");
    m_icons.merge       = load("merge");
    m_icons.refresh     = load("refresh");

    // ツールバー
    m_icons.file        = load("file");
    m_icons.play        = load("play");
    m_icons.stop        = load("stop");
    m_icons.build       = load("build");
    m_icons.gizmoMove   = load("gizmo_move");
    m_icons.gizmoRotate = load("gizmo_rotate");
    m_icons.gizmoScale  = load("gizmo_scale");
    m_icons.spaceWorld  = load("space_world");
    m_icons.spaceLocal  = load("space_local");
    m_icons.window      = load("window");
    m_icons.uiMode      = load("ui_mode");

    // エンティティ / コンポーネント種別
    m_icons.entMesh     = load("ent_mesh");
    m_icons.entLight    = load("ent_light");
    m_icons.entCamera   = load("ent_camera");
    m_icons.entAudio    = load("ent_audio");
    m_icons.entScript   = load("ent_script");
    m_icons.entPhysics  = load("ent_physics");
    m_icons.entCollider = load("ent_collider");
    m_icons.entUi       = load("ent_ui");
    m_icons.entEmpty    = load("ent_empty");

    // プロジェクトテンプレート
    m_icons.tmplFps     = load("tmpl_fps");
    m_icons.tmplTps     = load("tmpl_tps");
    m_icons.tmpl2d      = load("tmpl_2d");
    m_icons.tmplEmpty   = load("tmpl_empty");

    // 各パネルが EditorContext 経由で参照できるようにポインタを配る
    if (m_editorCtx)
        m_editorCtx->icons = &m_icons;

    Logger::Info("Editor UI icons loaded");
}

// ---------------------------------------------------------------------------
// 手続きスカイ（Scene.h の kProceduralSkyPath）。.dds を 1 枚も用意しなくても
// 背景と IBL が最初から効くようにするための、その場生成のキューブマップ。
// ---------------------------------------------------------------------------

// 方向 → 空の色（リニア HDR）。天頂の青 → 地平の白 → 地面側の灰。
// ponytail: 太陽は焼き込まない。シーンの DirectionalLight と向きが食い違うのと、
//           mip を 1 枚しか作らないので輝点があると IBL プリフィルタでちらつくため。
static DirectX::PackedVector::XMHALF4 ProceduralSkySample(float dx, float dy, float dz)
{
    const float len = std::sqrt(dx * dx + dy * dy + dz * dz);
    const float y   = dy / len;

    // 表示基準(sRGB風)で決めた色をリニアへ。Skybox_PS はリニアのまま出力する。
    const float zenith[3]  = {0.29f, 0.48f, 0.80f};
    const float horizon[3] = {0.80f, 0.86f, 0.93f};
    const float ground[3]  = {0.33f, 0.32f, 0.31f};  // 明るめの灰＝地平より下が黒く沈まない

    float rgb[3];
    if (y >= 0.0f)
    {
        const float t = std::pow(y, 0.45f);   // 地平付近のグラデーションを厚めに取る
        for (int i = 0; i < 3; ++i) rgb[i] = horizon[i] + (zenith[i] - horizon[i]) * t;
    }
    else
    {
        const float t = std::min(-y / 0.35f, 1.0f);
        const float s = t * t * (3.0f - 2.0f * t);   // smoothstep
        for (int i = 0; i < 3; ++i) rgb[i] = horizon[i] + (ground[i] - horizon[i]) * s;
    }
    return DirectX::PackedVector::XMHALF4(std::pow(rgb[0], 2.2f), std::pow(rgb[1], 2.2f),
                                          std::pow(rgb[2], 2.2f), 1.0f);
}

// 64^2 × 6 面の RGBA16F キューブを CPU で作って GPU へ上げる。形式は IBL パイプラインと
// HDR の .dds に合わせてある（32F はフィルタリング対応がハード依存で安全でない）。
// ponytail: 単一 mip。IBL 側は 32(irradiance) / 128(prefilter) へ畳むので、
//           なめらかなグラデーションが相手ならこれで十分（〜200KB）。
static std::unique_ptr<Texture> MakeProceduralSkyCube(GraphicsDevice& device,
                                                      ID3D12GraphicsCommandList* cmd)
{
    using Half4 = DirectX::PackedVector::XMHALF4;
    constexpr u32 kSize  = 64;
    constexpr u32 kFaces = 6;

    std::vector<std::vector<Half4>> pixels(
        kFaces, std::vector<Half4>(static_cast<size_t>(kSize) * kSize));

    for (u32 f = 0; f < kFaces; ++f)
    {
        for (u32 py = 0; py < kSize; ++py)
        {
            const float v = 1.0f - 2.0f * (static_cast<float>(py) + 0.5f) / kSize;
            for (u32 px = 0; px < kSize; ++px)
            {
                const float u = 2.0f * (static_cast<float>(px) + 0.5f) / kSize - 1.0f;
                float d[3];
                switch (f)   // D3D のキューブ面順: +X -X +Y -Y +Z -Z
                {
                    case 0:  d[0] =  1; d[1] =  v; d[2] = -u; break;
                    case 1:  d[0] = -1; d[1] =  v; d[2] =  u; break;
                    case 2:  d[0] =  u; d[1] =  1; d[2] = -v; break;
                    case 3:  d[0] =  u; d[1] = -1; d[2] =  v; break;
                    case 4:  d[0] =  u; d[1] =  v; d[2] =  1; break;
                    default: d[0] = -u; d[1] =  v; d[2] = -1; break;
                }
                pixels[f][static_cast<size_t>(py) * kSize + px] =
                    ProceduralSkySample(d[0], d[1], d[2]);
            }
        }
    }

    D3D12_RESOURCE_DESC desc{};
    desc.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width            = kSize;
    desc.Height           = kSize;
    desc.DepthOrArraySize = static_cast<u16>(kFaces);
    desc.MipLevels        = 1;
    desc.Format           = DXGI_FORMAT_R16G16B16A16_FLOAT;
    desc.SampleDesc       = {1, 0};
    desc.Layout           = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    desc.Flags            = D3D12_RESOURCE_FLAG_NONE;

    D3D12_SUBRESOURCE_DATA sub[kFaces]{};
    for (u32 f = 0; f < kFaces; ++f)
    {
        sub[f].pData      = pixels[f].data();
        sub[f].RowPitch   = static_cast<LONG_PTR>(kSize) * sizeof(Half4);
        sub[f].SlicePitch = sub[f].RowPitch * static_cast<LONG_PTR>(kSize);
    }

    auto tex = std::make_unique<Texture>();
    tex->Initialize(device, cmd, desc, sub, kFaces);
    return tex;
}

// HDR / EXR の準備（読み出し + ハッシュ + デコード + キューブ変換）を回している job（Application.h の m_skyPrep）
struct Application::SkyPrepare
{
    std::string path;
    std::chrono::steady_clock::time_point start;
    jobs::JobHandle<std::shared_ptr<TextureLoader::PreparedCube>> job;
};

void Application::LoadSkyboxIfNeeded(ID3D12GraphicsCommandList* cmd)
{
    if (!m_scene || !m_iblBaker) return;

    const auto& sky = m_scene->GetSkyboxSettings();
    m_iblIntensity    = sky.iblIntensity;
    m_skyboxIntensity = sky.skyboxIntensity;
    m_drawSkybox      = sky.drawSkybox;

    // ★物理ベース大気 A1: 大気が環境の元（enabled && driveIBL）なら、環境キューブを大気から作って IBL を焼く（envMapPath は無視）。
    //   OFF のときは false を返すだけ＝従来の経路には 1 行も触れない。
    if (LoadAtmosphereEnvironment(cmd)) return;

    // セットのキー（パス + 焼き込みパラメータ）。空パス = ダミー（環境なし）のセット。
    const u64 setKey = IblSetCache::MakeKey(sky.envMapPath, IBLBaker::IrradianceSize(), IBLBaker::PrefilterSize(),
                                            IBLBaker::PrefilterMipCount());
    constexpr u32 kNoSrv = DescriptorHeap::kInvalidIndex;

    // パス未指定: IBL 無し（ダミーを1度だけベイクしてテーブルは常に有効化）
    if (sky.envMapPath.empty())
    {
        // 「ダミー再ベイク」が要るのは、(a) まだ一度もベイクしていない
        // (=!m_iblReady)か、(b) 実 env が読み込まれている(=直前は別シーンで envMap 有り)
        // のいずれか。判定を m_loadedSkyboxPath 文字列ではなく実 env の有無で行うことで、
        // シーンロード時に m_loadedSkyboxPath をクリアしても env→empty 切替を取りこぼさない。
        const bool hasRealEnv = (m_envCubeTex != nullptr) || m_iblBaker->HasEnvironment();
        if (hasRealEnv || !m_iblReady)
        {
            // ダミーベイク（env=null）。焼き込み先は GPU が読んでいないセット（旧セットは CommitIblBake が退避する）
            const int target = AcquireIblBakeTarget();
            m_iblBaker->Bake(*m_graphicsDevice, cmd, *m_srvHeap, nullptr);
            m_iblReady = m_iblBaker->IsValid();
            CommitIblBake(target, setKey, /*cacheable=*/true, nullptr, kNoSrv);
        }
        m_loadedSkyboxPath = "";
        return;
    }

    // 同一パスかつ既に有効ならスキップ
    if (sky.envMapPath == m_loadedSkyboxPath && m_iblReady && m_iblBaker->HasEnvironment())
        return;

    // ここへ来るのは「焼き直しが要る」とき（ResolveSkybox がキャッシュヒットを先に処理している）。
    // ★既存の IBL / env は、新しい物が焼けるまで触らない（旧セットは GPU がまだ読んでいる）。
    std::unique_ptr<Texture> envTex;

    // 拡張子（.hdr / .exr = equirect。キューブへ変換して読む。結果は texcache に残り、次回以降は変換しない）
    std::string envExt = std::filesystem::path(sky.envMapPath).extension().string();
    for (char& ch : envExt) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    const bool envIsEquirect = envconv::IsEquirectExtension(envExt);

    // 手続きスカイ: ファイルを読まずにその場で生成する（新規プロジェクトの既定）
    if (sky.envMapPath == kProceduralSkyPath)
    {
        envTex = MakeProceduralSkyCube(*m_graphicsDevice, cmd);
    }
    else if (envIsEquirect && m_iblReady)
    {
        // ★HDR / EXR のデコード + ハッシュ + キューブ変換は job（ワーカー）へ。切替の間もメインを止めない（設計書 §4.4）。
        //   できあがるまでは前の環境のまま描き、毎フレーム見に来る（m_skyboxDirty を立て直す）。最初の 1 回（!m_iblReady）は同期。
        StartSkyPrepare(sky.envMapPath, envExt);
        const double waited = std::chrono::duration<double>(std::chrono::steady_clock::now() - m_skyPrep->start).count();
        if (!m_skyPrep->job.IsDone() && waited < 2.0)
        {
            m_skyboxDirty = true;   // まだ。次のフレームでもう一度見る
            return;
        }
        std::shared_ptr<TextureLoader::PreparedCube> prepared;
        try { m_skyPrep->job.Wait(); prepared = m_skyPrep->job.Take(); }
        catch (const std::exception& e) { Logger::Warn("環境マップの準備に失敗: {}", e.what()); }
        m_skyPrep.reset();
        if (prepared) envTex = TextureLoader::UploadPreparedCube(*m_graphicsDevice, cmd, *prepared);
    }
    // VFS 経由でまず試みる（ゲームモード = pak から復号、ディスクモード = loose file）
    else
    {
        auto envBytes = vfs::ReadAsset(sky.envMapPath);
        if (!envBytes.empty())
        {
            envTex = envIsEquirect
                ? TextureLoader::LoadCubeFromEquirectMemory(*m_graphicsDevice, cmd, envBytes.data(),
                                                            envBytes.size(), envExt, sky.envMapPath)
                : TextureLoader::LoadCubeFromMemory(*m_graphicsDevice, cmd,
                                                    envBytes.data(), envBytes.size(), /*srgb=*/false);
        }
        else
        {
            // disk fallback（ディスクモードかつファイルが存在する場合）
            std::string fullPath = PathResolver::AssetsDir() + sky.envMapPath;
            if (!std::filesystem::exists(fullPath))
            {
                Logger::Warn("スカイボックスの環境マップが見つかりません: {}", fullPath);
                // ダミーベイクしてフォールバック
                const int target = AcquireIblBakeTarget();
                m_iblBaker->Bake(*m_graphicsDevice, cmd, *m_srvHeap, nullptr);
                m_iblReady = m_iblBaker->IsValid();
                CommitIblBake(target, setKey, /*cacheable=*/false, nullptr, kNoSrv);
                m_loadedSkyboxPath = sky.envMapPath;
                return;
            }
            std::wstring wpath = PathResolver::Utf8ToWide(fullPath);
            if (envIsEquirect)
            {
                std::ifstream envFile(std::filesystem::path(wpath), std::ios::binary);
                std::vector<uint8_t> raw((std::istreambuf_iterator<char>(envFile)), std::istreambuf_iterator<char>());
                if (!raw.empty())
                    envTex = TextureLoader::LoadCubeFromEquirectMemory(*m_graphicsDevice, cmd, raw.data(),
                                                                       raw.size(), envExt, sky.envMapPath);
            }
            else
                envTex = TextureLoader::LoadCubeFromFile(*m_graphicsDevice, cmd, wpath, /*srgb=*/false);
        }
    }
    if (!envTex)
    {
        Logger::Warn("スカイボックス（キューブマップ / .hdr / .exr）の読み込みに失敗: {}", sky.envMapPath);
        const int target = AcquireIblBakeTarget();
        m_iblBaker->Bake(*m_graphicsDevice, cmd, *m_srvHeap, nullptr);
        m_iblReady = m_iblBaker->IsValid();
        CommitIblBake(target, setKey, /*cacheable=*/false, nullptr, kNoSrv);
        m_loadedSkyboxPath = sky.envMapPath;
        return;
    }

    // env cube の TextureCube SRV を shader-visible ヒープに作成
    const u32 envSrv = m_srvHeap->AllocateIndex();
    envTex->CreateCubeSRV(*m_graphicsDevice, m_srvHeap->GetCpuHandle(envSrv), envTex->GetMipLevels());

    // 派生をベイク（GPU が読んでいないセットへ。Direct キューの順序で、本体フレームより先に実行される）
    const int target = AcquireIblBakeTarget();
    m_iblBaker->Bake(*m_graphicsDevice, cmd, *m_srvHeap, envTex->GetResource());
    m_iblReady = m_iblBaker->IsValid();
    CommitIblBake(target, setKey, /*cacheable=*/true, std::move(envTex), envSrv);
    m_loadedSkyboxPath = sky.envMapPath;

    // 1 件ごとのログは Debug。要約（Info）は 1 行だけ。
    Logger::Info("Skybox loaded: {} (set {}, ibl={}, sky={})", sky.envMapPath, target, m_iblIntensity, m_skyboxIntensity);
}

// ---------------------------------------------------------------------------
// IBL セットの LRU（設計書 §4.4）。環境キューブを持つアクティブなセットの物は m_envCubeTex / m_envCubeSrvIndex、
// それ以外は m_iblParkedEnv* に退避してある。
// ---------------------------------------------------------------------------
void Application::StartSkyPrepare(const std::string& path, const std::string& ext)
{
    if (m_skyPrep && m_skyPrep->path == path) return;
    auto prep = std::make_shared<SkyPrepare>();
    prep->path  = path;
    prep->start = std::chrono::steady_clock::now();
    prep->job   = jobs::JobSystem::Global().Submit(
        [path, ext]() -> std::shared_ptr<TextureLoader::PreparedCube>
        {
            std::vector<uint8_t> bytes = vfs::ReadAsset(path);   // pak の復号 + 展開 / loose file
            if (bytes.empty())
            {
                // disk fallback（ディスクモードかつファイルが存在する場合）
                std::ifstream f(std::filesystem::path(PathResolver::Utf8ToWide(PathResolver::AssetsDir() + path)),
                                std::ios::binary);
                bytes.assign((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            }
            if (bytes.empty()) return nullptr;
            return TextureLoader::PrepareCubeFromEquirectMemory(bytes.data(), bytes.size(), ext, path);
        },
        jobs::Priority::Normal);
    m_skyPrep = std::move(prep);
}

int Application::AcquireIblBakeTarget()
{
    // 焼き込み先 = アクティブでなく、退役フェンスが完了済みのセット。無ければ（3 セットが全部直近で使われた）最も古い退役を待つ
    //   （WaitIdle ではなくそのフェンスだけ）。
    int t = Sub<LightingState>().iblCache.PickBakeTarget(m_commandQueue->GetCompletedValue());
    if (t == IblSetCache::kNone)
    {
        t = Sub<LightingState>().iblCache.PickOldestNonActive();
        m_commandQueue->WaitForValue(Sub<LightingState>().iblCache.Get(t).retireFence);
    }
    m_iblBaker->SetBakeTarget(t);
    return t;
}

void Application::CommitIblBake(int set, u64 key, bool cacheable, std::unique_ptr<Texture> envTex, u32 envSrv)
{
    // このセットに残っていた退避中の環境（上書きされる）は返す。ディスクリプタ / リソースの解放はどちらも遅延（フェンス連動）。
    if (Sub<LightingState>().iblParkedEnvSrv[set] != DescriptorHeap::kInvalidIndex && m_srvHeap)
        m_srvHeap->Free(Sub<LightingState>().iblParkedEnvSrv[set]);
    Sub<LightingState>().iblParkedEnvSrv[set] = DescriptorHeap::kInvalidIndex;
    Sub<LightingState>().iblParkedEnvTex[set].reset();

    const int prev = Sub<LightingState>().iblCache.Active();
    if (prev != IblSetCache::kNone && prev != set)
    {
        // これまでアクティブだった環境は退避（GPU がまだ読んでいる。このセットを上書きするまで生かす）
        Sub<LightingState>().iblParkedEnvTex[prev] = std::move(m_envCubeTex);
        Sub<LightingState>().iblParkedEnvSrv[prev] = m_envCubeSrvIndex;
    }
    else if (m_envCubeSrvIndex != DescriptorHeap::kInvalidIndex && m_srvHeap)
    {
        m_srvHeap->Free(m_envCubeSrvIndex);   // アクティブが無い / その場の焼き直し: そのまま返す
    }
    m_envCubeTex      = std::move(envTex);
    m_envCubeSrvIndex = envSrv;

    ++Sub<LightingState>().iblTick;
    Sub<LightingState>().iblCache.MarkBaked(set, key, cacheable, Sub<LightingState>().iblTick);
    Sub<LightingState>().iblCache.Activate(set, Sub<LightingState>().iblTick, m_commandQueue->GetLastSignaledValue());
}

void Application::ActivateIblSet(int set)
{
    const int prev = Sub<LightingState>().iblCache.Active();
    if (set == prev) return;
    if (!m_iblBaker->ActivateSet(set)) return;
    if (prev != IblSetCache::kNone)
    {
        Sub<LightingState>().iblParkedEnvTex[prev] = std::move(m_envCubeTex);
        Sub<LightingState>().iblParkedEnvSrv[prev] = m_envCubeSrvIndex;
    }
    m_envCubeTex      = std::move(Sub<LightingState>().iblParkedEnvTex[set]);
    m_envCubeSrvIndex = Sub<LightingState>().iblParkedEnvSrv[set];
    Sub<LightingState>().iblParkedEnvSrv[set] = DescriptorHeap::kInvalidIndex;
    ++Sub<LightingState>().iblTick;
    Sub<LightingState>().iblCache.Activate(set, Sub<LightingState>().iblTick, m_commandQueue->GetLastSignaledValue());
    m_iblReady = m_iblBaker->IsValid();
}

void Application::ReleaseIblEnvResources()
{
    for (int i = 0; i < IblSetCache::kMaxSets; ++i)
    {
        if (Sub<LightingState>().iblParkedEnvSrv[i] != DescriptorHeap::kInvalidIndex && m_srvHeap)
            m_srvHeap->Free(Sub<LightingState>().iblParkedEnvSrv[i]);
        Sub<LightingState>().iblParkedEnvSrv[i] = DescriptorHeap::kInvalidIndex;
        Sub<LightingState>().iblParkedEnvTex[i].reset();
    }
    m_skyPrep.reset();
}

// シーン切替からの同期要求: パスを消さない。同じ環境なら ResolveSkybox が何もせずに済ませる（以前は毎回焼き直していた）。
void Application::RequestSkyboxSync()
{
    // 物理大気が環境の元（または今の環境が大気）のときは従来どおり（大気の環境はシーンごとに作り直す）
    if (AtmosphereWantsEnvironment() || m_loadedSkyboxPath == kAtmosphereSkyPath)
    {
        m_loadedSkyboxPath.clear();
        m_skyboxDirty = true;
        m_skyboxAllowCache = false;
        return;
    }
    if (!m_skyboxDirty) m_skyboxAllowCache = true;   // 明示の再ベイク要求が先に立っているときは、そちらを優先（キャッシュを使わない）
    m_skyboxDirty = true;
}

void Application::ForceSkyboxRebake()
{
    m_loadedSkyboxPath.clear();   // 旧パス一致による再ロードスキップを防ぐ
    m_skyboxDirty = true;
    m_skyboxAllowCache = false;
    m_skyPrep.reset();            // 古い準備結果を使わない（ファイルが変わったかもしれない）
}

// CPU だけで決められること（同じ環境 / キャッシュヒット）を片付け、GPU の焼き込みが要るときだけ NeedBake を返す。
Application::SkyAction Application::ResolveSkybox()
{
    if (!m_scene || !m_iblBaker) return SkyAction::None;
    if (AtmosphereWantsEnvironment()) return SkyAction::NeedBake;   // 大気: 従来どおり（LoadAtmosphereEnvironment が判断）
    const auto& sky = m_scene->GetSkyboxSettings();
    const bool allowCache = m_skyboxAllowCache;
    m_skyboxAllowCache = false;

    const u64 setKey = IblSetCache::MakeKey(sky.envMapPath, IBLBaker::IrradianceSize(), IBLBaker::PrefilterSize(),
                                            IBLBaker::PrefilterMipCount());
    if (sky.envMapPath.empty())
    {
        const bool hasRealEnv = (m_envCubeTex != nullptr) || m_iblBaker->HasEnvironment();
        if (!hasRealEnv && m_iblReady) { m_loadedSkyboxPath = ""; return SkyAction::None; }
    }
    else if (sky.envMapPath == m_loadedSkyboxPath && m_iblReady && m_iblBaker->HasEnvironment())
    {
        return SkyAction::None;   // 同じ環境のまま（切替の大半はこれ）
    }

    if (allowCache)
    {
        const int hit = Sub<LightingState>().iblCache.Find(setKey);
        if (hit != IblSetCache::kNone)
        {
            ActivateIblSet(hit);   // 焼かずに切り替え（GPU 作業なし）
            m_loadedSkyboxPath = sky.envMapPath;
            if (m_skyPrep && m_skyPrep->path != sky.envMapPath) m_skyPrep.reset();   // 別の環境の準備 job の残りを捨てる
            return SkyAction::None;
        }
    }
    else
    {
        Sub<LightingState>().iblCache.Invalidate(setKey);   // 明示の再ベイク: ファイルが変わったかもしれないので古い物は引かない
    }

    // HDR / EXR の準備（job）がまだなら、GPU の焼き込み用 cmdList を作らずに次のフレームへ持ち越す（2 秒を超えたら待つ）。
    if (!sky.envMapPath.empty() && sky.envMapPath != kProceduralSkyPath && m_iblReady)
    {
        std::string ext = std::filesystem::path(sky.envMapPath).extension().string();
        for (char& ch : ext) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        if (envconv::IsEquirectExtension(ext))
        {
            StartSkyPrepare(sky.envMapPath, ext);
            const double waited = std::chrono::duration<double>(std::chrono::steady_clock::now() - m_skyPrep->start).count();
            if (!m_skyPrep->job.IsDone() && waited < 2.0)
            {
                m_skyboxDirty = true;
                m_skyboxAllowCache = allowCache;
                return SkyAction::None;
            }
        }
    }
    return SkyAction::NeedBake;
}


// ---- ユーザー設定の永続化（settings.json）--------------------------------
// 数値のみのフラット JSON。Lua の savePersist/loadPersist と映像設定(video_*)が使う。

std::filesystem::path Application::PersistPath() const
{
    if (m_isGameMode)
    {
        wchar_t exe[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        return std::filesystem::path(exe).parent_path() / L"settings.json";
    }
    // ★AssetsDir() は末尾が '/'（ProjectShaderDir() が s_assets + "shaders/" で
    //   組み立てているのと同じ規約）。path("…/assets/").parent_path() は "…/assets" を
    //   返すので、意図した「assets の隣」ではなく **assets の中** に書いていた。
    //   assets 配下はゲームビルドで game.pak に丸ごと詰められるので、開発機の
    //   音量や解像度が配布物に混ざる。
    std::filesystem::path assets(PathResolver::AssetsDir());
    if (!assets.has_filename()) assets = assets.parent_path();   // 末尾の '/' を落とす
    const std::filesystem::path path = assets.parent_path() / "settings.json";

    // 旧位置(assets/settings.json)に既にあるなら、そちらを読み続ける。
    // 黙って場所が変わると「設定が全部戻った」に見えるため。
    std::error_code ec;
    if (!std::filesystem::exists(path, ec))
    {
        const std::filesystem::path legacy = assets / "settings.json";
        if (std::filesystem::exists(legacy, ec)) return legacy;
    }
    return path;
}

void Application::LoadPersistStore()
{
    if (m_persistLoaded) return;
    m_persistLoaded = true;
    m_persistStore.clear();
    m_persistDefaults.clear();
    // 配布ゲーム（SCENE_LOAD_UNOPAK_DESIGN §7）: プレイヤーの設定は %LOCALAPPDATA%/<ゲーム名>/settings.bin（exe の隣へは書かない）。
    // 出荷時の既定値（pak の許可リスト）は「別の層」として持ち、プレイヤーのファイルへ焼き込まない。
    // 初回起動で、旧版が exe の隣へ置いた settings.json があれば新形式へ移行して *.migrated へ改名する。
    if (m_isGameMode)
    {
        std::map<std::string, double> shipped;
        if (vfs::ReadShippedSettings(shipped))
            for (const auto& [k, v] : shipped) m_persistDefaults[k] = v;
        std::map<std::string, double> mine;
        const auto bin = save::SettingsBinPath();
        std::error_code bec;
        if (std::filesystem::exists(bin, bec))
        {
            if (!save::ReadSettingsFile(bin, mine))
                Logger::Warn("settings.bin が壊れています。既定の設定で起動します: {}", save::PathToUtf8(bin));
        }
        else
        {
            const auto r = save::MigrateLegacySettings(PersistPath(), bin, mine);
            if (r == save::MigrateResult::Migrated)
                Logger::Info("旧形式の settings.json を settings.bin へ移行しました（元は .migrated）: {}", save::PathToUtf8(bin));
            else if (r == save::MigrateResult::Failed)
                Logger::Warn("旧形式の settings.json の移行に失敗しました（読めた分だけ使います）");
        }
        for (const auto& [k, v] : mine) m_persistStore[k] = v;
        return;
    }
    std::ifstream f(PersistPath());
    if (!f) return;
    try
    {
        nlohmann::json j = nlohmann::json::parse(f);
        for (auto& [k, v] : j.items())
            if (v.is_number()) m_persistStore[k] = v.get<double>();
    }
    catch (const std::exception& e)
    {
        Logger::Warn("settings.json の読み込みに失敗: {}", e.what());
    }
}

void Application::SavePersistStore()
{
    if (m_isGameMode)
    {
        // プレイヤーが変えた値だけを書く（出荷時の既定値の層は書かない）。原子的な書き込み。
        std::map<std::string, double> mine(m_persistStore.begin(), m_persistStore.end());
        const auto bin = save::SettingsBinPath();
        std::string err;
        if (!save::WriteSettingsFile(bin, mine, &err))
            Logger::Warn("設定の保存に失敗しました: {} ({})", save::PathToUtf8(bin), err);
        return;
    }
    nlohmann::json j = nlohmann::json::object();
    for (auto& [k, v] : m_persistStore) j[k] = v;
    const auto path = PersistPath();
    // ★失敗を黙って捨てない。配布ゲームの PersistPath は exe の隣なので、
    //   Program Files 配下へインストールされると設定・進行度の保存が**全部無言で消える**
    //   （Lua の savePersist は void で、成功したように見える）。
    //   兄弟の SaveActionBindings は同じ失敗を警告しているので、片方だけ抜けていた。
    // 原子的に書く（途中で落ちても settings.json を壊さない）。
    const atomicfile::Result wr = atomicfile::WriteJson(path, j, 2);
    if (!wr.ok)
    {
        Logger::Warn("設定の保存に失敗しました（書き込み権限？）: {} ({})", path.string(), wr.error);
        return;
    }
}

double Application::PersistGet(const std::string& key, double def)
{
    LoadPersistStore();
    return save::LayeredGet(m_persistStore, m_persistDefaults, key, def);   // プレイヤーの値 → 出荷時の既定値 → def
}

void Application::PersistSet(const std::string& key, double v)
{
    LoadPersistStore();
    // 既定値と同じ値は、プレイヤーのファイルへ保存しない（既定が将来変わったときに追従できるように）。
    save::LayeredSet(m_persistStore, m_persistDefaults, key, v);
    SavePersistStore();
}

// 既定トランジション（「トランジション」窓のプリセット）を settings.json から読み直す。
// エディタは LoadProject（プロジェクトごとに settings.json が違う）、
// ゲームは Initialize から呼ぶ。書き込みは「トランジション」窓のタイル/スライダーと Scene Flow 窓の長さスライダー。
void Application::LoadTransitionPrefs()
{
    ApplyBackupPolicyFromSettings();   // バックアップの方針も settings.json から（プロジェクトを開くたび / ゲーム起動時に同じ場所で読む）
    const int t = static_cast<int>(PersistGet("scene_transition_type",
                                              static_cast<double>(m_defaultTransitionType)));
    // 保存値が壊れていても（型を減らした・手で書き換えた）落とさない。範囲外は暗転へ倒す。
    m_defaultTransitionType = (t >= 0 && t < kTransitionTypeCount) ? t : 0;
    m_defaultTransitionDur  = std::clamp(
        static_cast<f32>(PersistGet("scene_transition_dur",
                                    static_cast<double>(m_defaultTransitionDur))), 0.1f, 5.0f);
}

void Application::WireScriptCallbacks()
{
    if (!m_scriptEngine) return;

    // アクションマップ（キーリバインド）。Play/Stop で ScriptEngine は作り直されるが
    // 割り当ては設定なので Application 側で持ち続ける＝ここで借り直すだけ。
    m_scriptEngine->SetActionMap(&Sub<PlayState>().actionMap);
    m_scriptEngine->SetHardware(m_hardware.get());   // Lua の hw.* と actions の擬似キー表（Play のたびに ScriptEngine は作り直される）
    m_scriptEngine->SetActionSaveCallback([this]() { SaveActionBindings(); });
    m_scriptEngine->SetActionSaveUserCallback([this]() { SaveUserActionBindings(); });
    // 画面分割（scene:setSplitScreen 等）。要求は m_split->req を共有し、矩形はゲーム矩形（GetDisplayViewport）。
    if (m_split)
        m_scriptEngine->SetSplitScreen(&m_split->req,
            [this](unsigned& x, unsigned& y, unsigned& w, unsigned& h) { GetDisplayViewport(x, y, w, h); });

    m_scriptEngine->SetLoadSceneCallback(
        [this](const std::string& rel) { m_editorCtx->pendingGameLoadPath = rel; });
    // loadScene / fadeToScene / sceneTransition / transitionToScene の末尾の表（ロード演出の上書き。次のロード 1 回だけ）
    m_scriptEngine->SetLoadOptionsCallback(
        [this](const std::string& rel, const loading::OptionMap& om) { StashLoadOptions(rel, om); });

    m_scriptEngine->SetNextSceneCallback(
        [this]() {
            if (m_sceneFlow)
            {
                // 読み込み中（OnStart の中の nextScene）は、いま読み込んだシーンを起点にする（m_currentSceneRel は S6 で確定するため）
                std::string n = m_sceneFlow->Next(Sub<LoadingState>().loadingSceneRel.empty() ? m_currentSceneRel : Sub<LoadingState>().loadingSceneRel);
                if (!n.empty()) m_editorCtx->pendingGameLoadPath = n;
            }
        });

    m_scriptEngine->SetQuitCallback(
        [this]() { if (m_window) PostMessageW(m_window->GetHwnd(), WM_CLOSE, 0, 0); });

    // type < 0 / dur <= 0 は「プロジェクトの既定（「トランジション」窓のプリセット）を使う」の意。
    // 型を明示しない経路（Lua の sceneTransition、Trigger の FadeToScene）がこれを通る。
    m_scriptEngine->SetTransitionCallback(
        [this](const std::string& rel, int type, float dur) {
            if (!m_sceneTransition) return;
            // 優先順: Lua の表の transition > 明示の型（fadeToScene = 0 / transitionToScene）> loading.json の closeTransition > プロジェクトの既定
            type = loading::ResolveCloseTransition(type, Sub<LoadingState>().loadOptStash.HasFor(rel) ? Sub<LoadingState>().loadOptStash.Peek().closeTransition : std::nullopt,
                                                   Sub<LoadingState>().loadingConfig.closeTransition, m_defaultTransitionType, kTransitionTypeCount);
            dur = loading::ResolveCloseSeconds(dur, Sub<LoadingState>().loadingConfig.closeMs, m_defaultTransitionDur);
            m_transitionTargetScene = rel;
            m_sceneTransition->Start(static_cast<TransitionType>(type), dur);
        });

    // preloadScene: cmdList が要るのでフレーム境界まで遅延（pendingGameLoadPath と同じ流儀）
    m_scriptEngine->SetPreloadSceneCallback(
        [this](const std::string& rel) { Sub<LoadingState>().pendingScenePreloads.push_back(rel); });

    // preloadSceneAsync / scenePreloadProgress / scenePreloadCurrent:
    // 同期版と同じ「参照アセットを温める」だが、1 フレームに数 ms ずつしか進めない。
    // 読んでいる間もゲームの OnUpdate と描画が回るので、ロード画面を動かしたままにできる。
    {
        ScriptEngine::ScenePreloadCallbacks spc;
        spc.begin = [this](const std::string& rel) {
            // 毎フレーム呼ばれても壊れないように、同じシーンの二重要求は無視する。
            // （握り潰さないと進捗が毎フレーム 0 に戻り、帯が永久に動かない）
            if (Sub<LoadingState>().scenePreloadJob && Sub<LoadingState>().scenePreloadJob->rel == rel) return;
            if (Sub<LoadingState>().pendingScenePreloadAsync == rel) return;
            Sub<LoadingState>().pendingScenePreloadAsync = rel;
            // ★ジョブはフレーム境界で作る。ここで 0 にしておかないと、要求直後の
            //   scenePreloadProgress() が 1 を返して「もう読み終わった」に見える。
            Sub<LoadingState>().scenePreloadProgress = 0.0f;
        };
        spc.progress = [this]() -> float { return Sub<LoadingState>().scenePreloadProgress; };
        spc.isPreloaded = [this](const std::string& rel) { return Sub<LoadingState>().preloadedScenes.count(rel) != 0; };
        spc.cancel = [this]() { CancelScenePreloadJob(); };
        spc.current  = [this]() -> std::string { return GetScenePreloadCurrent(); };
        m_scriptEngine->SetScenePreloadCallbacks(std::move(spc));
    }

    m_scriptEngine->SetUiFocusCallback(
        [this](std::uint32_t id) {
            if (m_uiSystem)
                m_uiSystem->SetFocus(static_cast<entt::entity>(id));
        });

    // ゲーム内 UI（即時モード）コールバック
    m_scriptEngine->SetUiCallbacks(
        [this](float x, float y, const std::string& text, float size, float r, float g, float b, float a) {
            UICommand c; c.type = UICommand::Type::Text;
            c.x = x; c.y = y; c.size = size; c.text = text;
            c.r = r; c.g = g; c.b = b; c.a = a;
            m_uiCommands.push_back(std::move(c));
        },
        [this](float x, float y, float w, float h, const std::string& label) -> bool {
            UICommand c; c.type = UICommand::Type::Button;
            c.x = x; c.y = y; c.w = w; c.h = h; c.text = label;
            m_uiCommands.push_back(std::move(c));
            // 前フレームに押されたか
            return m_pressedButtons.count(label) > 0;
        },
        [this](float x, float y, float w, float h, const std::string& path) {
            UICommand c; c.type = UICommand::Type::Image;
            c.x = x; c.y = y; c.w = w; c.h = h; c.text = path;
            m_uiCommands.push_back(std::move(c));
        });

    m_scriptEngine->SetUiRectCallback(
        [this](float x, float y, float w, float h, float r, float g, float b, float a, float rounding) {
            UICommand c; c.type = UICommand::Type::Rect;
            c.x = x; c.y = y; c.w = w; c.h = h; c.size = rounding;
            c.r = r; c.g = g; c.b = b; c.a = a;
            m_uiCommands.push_back(std::move(c));
        });

    // 映像設定（Lua display.*）。set 系は即適用し settings.json にも保存する。
    // 保存キー: video_vsync / video_fps / video_mode(0=win,1=borderless,2=full) / video_w / video_h
    {
        ScriptEngine::DisplayCallbacks dc;
        // m_persistedVsync も揃える（エディタ側の「変化を見て保存する」判定が
        // 毎フレーム同じ値を書き直さないように）。
        dc.setVsync = [this](bool b) {
            m_useVsync = m_persistedVsync = b;
            PersistSet("video_vsync", b ? 1.0 : 0.0);
        };
        dc.getVsync = [this] { return m_useVsync; };
        dc.setFpsLimit = [this](int v) {
            m_fpsLimit = static_cast<f32>(std::max(0, v));
            PersistSet("video_fps", static_cast<double>(m_fpsLimit));
        };
        dc.getFpsLimit = [this] { return static_cast<int>(m_fpsLimit); };
        dc.setWindowMode = [this](const std::string& m) {
            WindowMode mode = m == "borderless" ? WindowMode::Borderless
                            : m == "fullscreen" ? WindowMode::Fullscreen
                                                : WindowMode::Windowed;
            if (m_window)
                m_window->SetMode(mode, static_cast<u32>(PersistGet("video_w", 0)),
                                        static_cast<u32>(PersistGet("video_h", 0)));
            PersistSet("video_mode", static_cast<double>(mode));
        };
        dc.getWindowMode = [this]() -> std::string {
            if (!m_window) return "windowed";
            switch (m_window->GetMode())
            {
            case WindowMode::Borderless: return "borderless";
            case WindowMode::Fullscreen: return "fullscreen";
            default:                     return "windowed";
            }
        };
        dc.setResolution = [this](int w, int h) {
            PersistSet("video_w", w);
            PersistSet("video_h", h);
            if (!m_window) return;
            if (m_window->GetMode() == WindowMode::Fullscreen)
                m_window->SetMode(WindowMode::Fullscreen, static_cast<u32>(w), static_cast<u32>(h));
            else
                m_window->SetClientSize(static_cast<u32>(w), static_cast<u32>(h));
        };
        dc.getResolution = [this](int& w, int& h) {
            w = m_window ? static_cast<int>(m_window->GetWidth()) : 0;
            h = m_window ? static_cast<int>(m_window->GetHeight()) : 0;
        };
        dc.getResolutions = [] {
            std::vector<std::pair<int, int>> out;
            for (auto& [w, h] : Window::EnumResolutions())
                out.emplace_back(static_cast<int>(w), static_cast<int>(h));
            return out;
        };
        // 内部解像度の倍率。PersistSet しない（SetRenderScale と違い、ゲームが画面ごとに一時的に切り替える。保存済みの render_scale を上書きしない）。
        dc.setRenderScale = [this](float s) {
            const f32 v = std::clamp(s, 0.25f, 1.0f);
            if (v == m_renderScale) return;
            m_renderScale    = v;
            m_renderResFlush = true;
        };
        dc.getRenderScale = [this] { return static_cast<float>(m_renderScale); };
        m_scriptEngine->SetDisplayCallbacks(std::move(dc));

        m_scriptEngine->SetPersistCallbacks(
            [this](const std::string& key, double v) { PersistSet(key, v); },
            [this](const std::string& key, double def) { return PersistGet(key, def); });
        // game.saveState のスロット置き場（savePersist の settings.json と同じ流儀: エディタは <プロジェクト>/、ゲームは exe の隣。gamestate/<スロット>.json）
        m_scriptEngine->SetGameStateDir([this]() {
            const auto dir = PersistPath().parent_path() / L"gamestate";
            const auto u8  = dir.u8string();
            return std::string(u8.begin(), u8.end());
        });
        // OnFixedUpdate: 物理の固定ステップごと・Jolt を進める直前
        if (m_physicsSystem)
            m_physicsSystem->SetFixedUpdateCallback([this](f32 fixedDt) {
                if (m_scriptEngine && m_engineMode == EngineMode::Playing) m_scriptEngine->CallFixedUpdate(fixedDt);
            });
    }

    // セーブの本体に「どのシーンで保存したか」を書くための問い合わせ口（save.write / save.list の scene）。
    // ★読み込み中（Lua の OnStart など S5 の間）は、いま読み込んだシーンを返す（m_currentSceneRel は S6 の入口で確定するため）。
    save::SaveService::Get().SetSceneProvider([this]() { return Sub<LoadingState>().loadingSceneRel.empty() ? m_currentSceneRel : Sub<LoadingState>().loadingSceneRel; });

    // C++ EventBus を ScriptEngine へ注入（events:on/emit/clear が薄いバインドになる）。
    m_scriptEngine->SetEventBus(&m_eventBus);

    // マルチプレイシステムを Lua net API へ注入（net:host/join 等が薄いバインドになる）。
    m_scriptEngine->SetNetworkSystem(m_networkSystem.get());
    m_scriptEngine->SetUiSystem(m_uiSystem.get());   // input:isUiCapturing* 用
    m_scriptEngine->SetAiSystem(m_aiSystem.get());   // nav.agent* / ai.* / Brain
    if (m_sequencer) m_scriptEngine->SetSequenceApi(m_sequencer.get());   // Sequence.play / stop / seek …
    m_scriptEngine->SetDebugDraw(&m_debugDraw);   // D5: debug.* の出力先
}

void Application::ApplyCameraTransformToGlobal(entt::entity camEntity)
{
    using namespace DirectX;
    auto& reg = m_scene->GetRegistry();
    if (!reg.valid(camEntity) || !reg.all_of<Transform>(camEntity)) return;
    const auto& tf = reg.get<Transform>(camEntity);

    // ローカル euler からカメラ規約の forward を構築（pitch 反転は従来同様。
    // エディタのギズモ/フラスタム(Euler)と Camera(forward.y=sin(pitch)) は符号が逆）。
    // 親なしのときはこの forward がそのまま使われ、従来挙動と完全に一致する。
    const f32 yawL   = XMConvertToRadians(tf.rotation.y);
    const f32 pitchL = XMConvertToRadians(-tf.rotation.x);
    const f32 cosP   = std::cos(pitchL);
    XMVECTOR fwd = XMVectorSet(std::sin(yawL) * cosP, std::sin(pitchL), std::cos(yawL) * cosP, 0.0f);

    // 親階層のワールド回転を forward に乗せる＝親オブジェクトの回転に追従する。
    if (tf.parent != entt::null && reg.valid(tf.parent))
        fwd = XMVector3TransformNormal(fwd, ComputeWorldMatrix(reg, tf.parent));
    fwd = XMVector3Normalize(fwd);

    XMFLOAT3 f; XMStoreFloat3(&f, fwd);
    const f32 yaw   = std::atan2(f.x, f.z);
    const f32 pitch = std::asin(std::clamp(f.y, -1.0f, 1.0f));

    // 親階層込みのワールド位置を抽出（親オブジェクトの移動に追従する）。
    XMFLOAT3 worldPos; XMStoreFloat3(&worldPos, ComputeWorldMatrix(reg, camEntity).r[3]);

    // シーケンサーのカメラシェイク: 描画側の加算オフセット（Transform は書き換えない＝復元不要）
    {
        f32 sx = 0, sy = 0, sz = 0;
        if (m_sequencer && m_sequencer->ShakeFor(camEntity, sx, sy, sz))
        { worldPos.x += sx; worldPos.y += sy; worldPos.z += sz; }
    }

    m_camera->SetPosition(worldPos);
    m_camera->SetYaw(yaw);
    m_camera->SetPitch(pitch);
    // roll は forward に現れないので euler からそのまま渡す（SetYaw/SetPitch が 0 に
    // 戻すので、この順で最後に呼ぶこと）。ヘッドボブはこれで効く。
    m_camera->SetRoll(XMConvertToRadians(tf.rotation.z));
}

void Application::SyncActiveCameraToGlobal()
{
    auto& reg = m_scene->GetRegistry();
    // ★シーケンサーのカットのカメラを優先する（FindActiveCameraEntity。カットが無ければ従来どおり isActive の先頭）
    const entt::entity e = FindActiveCameraEntity();
    if (e == entt::null) return;
    const auto* camPtr = reg.try_get<CameraComponent>(e);
    if (!camPtr || !reg.all_of<Transform>(e)) return;
    const CameraComponent& cam = *camPtr;
    {
        // 位置・向きは親階層込みのワールド変換で同期（親にアタッチしたカメラの追従）。
        ApplyCameraTransformToGlobal(e);
        u32 dvx = 0, dvy = 0, dvw = 1, dvh = 1;
        GetDisplayViewport(dvx, dvy, dvw, dvh);   // 表示矩形の比（既定 16:9。ゲームは窓の比に関係なく 16:9）
        const f32 camAspect = static_cast<f32>(dvw) / static_cast<f32>(dvh);
        if (cam.projection == CameraProjection::Orthographic)
            m_camera->SetOrthographic(2.0f * cam.orthoSize, camAspect, cam.nearClip, cam.farClip);
        else
            m_camera->SetPerspective(
                DirectX::XMConvertToRadians(cam.fovDegrees), camAspect, cam.nearClip, cam.farClip);
    }
}

// 読み込みの要約（1 件ごとのログは Debug に下げたので、シーン 1 つにつき Info を 1 行だけ出す。設計書 §4.5）。
//   キャッシュにミスして読んだ件数と合計時間 + BC キャッシュの当たり具合（pak = 配布に焼いた物 / disk = 実行時のローカル / miss = 圧縮し直し）。
static void LogSceneLoadSummary(ResourceManager* rm, const std::string& rel)
{
    if (!rm) return;
    const ResourceManager::LoadSummary s = rm->TakeLoadSummary();
    const TextureLoader::CacheStats c = TextureLoader::TakeCacheStats();
    Logger::Info("シーン読み込み: {} テクスチャ {} 枚 ({:.0f} ms) モデル {} 件 ({:.0f} ms) / BC キャッシュ pak {} disk {} ミス {} / 用途不明(毎回デコード) {}",
                 rel, s.textures, s.textureMs, s.models, s.modelMs, c.pakHit, c.diskHit, c.miss, c.unknownUsage);
}

// ランタイム切替の S4〜S5（旧 DoRuntimeSceneLoad の後半。中身の順序は変えていない）。
// 前半（Lua の DestroyAllScripts → 物理の作り直し）は S1 の SceneLoadDestroyOld が済ませてある。
// ★m_currentSceneRel は【ここでは触らない】（S6 の入口で確定する。ネットの SceneReady の判定が見ている）。
bool Application::RuntimeBuild(const std::string& full, const std::string& rel, ID3D12GraphicsCommandList* cmdList)
{
    // シーン再構築（S4）
    m_scene->Initialize(m_resourceManager.get(), m_graphicsDevice.get(), m_srvHeap.get(), cmdList);
    if (!SceneSerializer::Load(*m_scene, full, PathResolver::AssetsDir()))
    {
        Logger::Warn("loadScene: 読み込みに失敗しました: {}", full);
        return false;
    }
    m_editorCtx->currentScenePath = full;
    Sub<LoadingState>().loadingSceneRel = rel;   // SaveService へ「いま読み込んだシーン」を見せる（m_currentSceneRel は S6 で確定）
    Sub<LoadingState>().loadPipe.AdvanceTo(loading::LoadState::S5_Finish);

    // ★Lua state を捨てる前に、ネットワークが握っている RPC ハンドラを外す。
    //   ハンドラは Lua の関数を値で持っているので、lua_close 後まで残すと
    //   破棄済みの lua_State を参照する（次の受信 RPC か、同名の再登録による
    //   古いハンドラの破棄で踏む）。接続自体は切らない＝シーンをまたいで繋がったまま。
    if (m_networkSystem) m_networkSystem->ClearRpcHandlers();

    // ScriptEngine 作り直し（コールバック再注入）
    {
        loadprof::ScopedTrackedTimer t(loadprof::Slot::LuaRebuild);
        m_scriptEngine->Shutdown();
        m_scriptEngine->Initialize(m_scene.get(), m_inputSystem.get(), m_camera.get(),
                                   m_audioSystem.get(), m_physicsSystem.get(), PathResolver::AssetsDir());
        WireScriptCallbacks();
    }
    // 順序: Initialize → WireScriptCallbacks → BeginPlay → LoadGameScript(OnStart) → OnPlayStart。
    // BeginPlay が前シーンの購読（m_eventBus）・タイマー・AI を消す（game.lua の OnStart の後に消さない）。
    {
        loadprof::ScopedTrackedTimer t(loadprof::Slot::LuaBeginPlay);
        m_scriptEngine->BeginPlay();
    }
    {
        loadprof::ScopedTrackedTimer t(loadprof::Slot::LuaOnStart);
        LoadGameScript(/*callOnStart=*/true);   // ランタイムのシーン切替もゲームプレイの一部
    }

    // アクティブカメラがなければ最初のものを有効化
    {
        auto& reg = m_scene->GetRegistry();
        auto camView = reg.view<CameraComponent>();
        bool hasActive = false;
        for (auto [e, c] : camView.each()) if (c.isActive) { hasActive = true; break; }
        if (!hasActive && !camView.empty())
            reg.get<CameraComponent>(*camView.begin()).isActive = true;
    }

    // （前シーンの購読の消去は BeginPlay が担当。ここで Clear すると game.lua の OnStart の購読が消える）
    // 前シーンのボタンに対する保留クリックも破棄（新シーンのハンドラへ誤配信しない）
    if (m_uiSystem)
        m_uiSystem->ResetRuntimeState(m_scene->GetRegistry());
    {
        loadprof::ScopedTrackedTimer t(loadprof::Slot::LuaOnPlayStart);
        m_scriptEngine->OnPlayStart();
    }
    // ランタイムのシーン切替でも新シーンのクリップを頭出しする（Play 開始と同じ規律）
    if (m_uiAnimRuntime) m_uiAnimRuntime->OnPlayStart(m_scene->GetRegistry());
    if (m_particleSystem) { m_particleSystem->Clear(); m_detStepPrimed = false; }  // シーン切替時に前シーンの粒子を消す
    if (m_gpuParticles) m_gpuParticles->Clear();
    // 前ステージの振動を持ち込まない（Stop 側と同じ理由）
    if (m_inputSystem)
        for (int pad = 0; pad < 4; ++pad) m_inputSystem->SetPadVibration(pad, 0.0f, 0.0f);
    // ★前シーンの効果音も消す。ここだけ抜けていた（Play→Stop 経路にはある）。
    //   AudioSource(loop=true) の環境音は BuffersQueued が永久に 0 にならないので
    //   空きスロット探索で回収されず、ステージ↔タイトルを数往復すると 16 スロットを
    //   ゾンビが埋め尽くし、**以降すべての SE が同じスロットを奪い合って即座に切れる**。
    //   BGM は「シーンをまたいで鳴らし続ける」用途があるので触らない。
    //   リスナー位置の上書きも戻す（次シーンで setListener を呼ばないと前ステージの
    //   座標にリスナーが固定されたままになる）。
    if (m_audioSystem)
    {
        m_audioSystem->StopAllSFX();
        m_audioSystem->ClearListenerOverride();
    }
    SyncActiveCameraToGlobal();

    // 新シーンの RigidBody を物理登録
    auto physRegTimer = std::make_unique<loadprof::ScopedTrackedTimer>(loadprof::Slot::PhysicsRegister);   // 次の CharacterController 登録まで含む
    {
        auto& reg = m_scene->GetRegistry();
        for (auto [e, rb] : reg.view<RigidBody>().each())
        {
            if (rb.bodyId != kInvalidBodyId) m_physicsSystem->UnregisterBody(reg, e);
            m_physicsSystem->RegisterBody(reg, e);
        }
    }

    // 新シーンの CharacterController を CharacterVirtual として生成
    {
        auto& reg = m_scene->GetRegistry();
        for (auto [e, cc] : reg.view<CharacterController>().each())
        {
            if (cc._registered) m_physicsSystem->UnregisterCharacter(reg, e);
            m_physicsSystem->RegisterCharacter(reg, e);
        }
    }
    m_physicsSystem->ResetAccumulator();
    physRegTimer.reset();   // 登録区間はここまで

    // ランタイムでシーンが切り替わったので、新シーンの SkyboxSettings で IBL/skybox を
    // 次フレーム冒頭に環境を確認する。★パスは消さない（設計書 §4.4）: 同じ環境なら何もせず、別の環境でも焼き済みのセットへ
    // 切り替えるだけで済む。焼き直しが要るときだけ GPU を使う（物理大気のシーンは従来どおり作り直す）。
    RequestSkyboxSync();
    ++m_psoPrewarmGeneration;   // ランタイムの切替でも PSO の先作りを見直す（m_sceneGeneration は動かさない）
    LogSceneLoadSummary(m_resourceManager.get(), rel);

    Logger::Info("Runtime scene loaded: {}", rel);
    return true;
}

// ===== シーンの参照アセット（先読み／段階ロード共通）=====
namespace
{
bool EndsWithCI(const std::string& s, const char* suf)
{
    const size_t n = std::strlen(suf);
    return s.size() >= n && _stricmp(s.c_str() + s.size() - n, suf) == 0;
}
bool IsTextureRef(const std::string& s)
{
    return EndsWithCI(s, ".png") || EndsWithCI(s, ".jpg") || EndsWithCI(s, ".jpeg")
        || EndsWithCI(s, ".dds") || EndsWithCI(s, ".tga");
}
bool IsModelRef(const std::string& s)
{
    return EndsWithCI(s, ".obj") || EndsWithCI(s, ".fbx")
        || EndsWithCI(s, ".gltf") || EndsWithCI(s, ".glb");
}

// シーン JSON を走査して、参照されているテクスチャ/モデルの assets 相対パスを集める（重複除去）。
//
// ★テクスチャは「どのキーから来たか」で色空間と圧縮形式が変わる。ResourceManager の
//   キャッシュキーにも (srgb, usage) が入っているので、種別を取り違えると
//   **先読みが一度も当たらないうえ、非圧縮のフル解像度が丸ごと余計に載る**
//   （実際そうなっていた: 先読みは usage 既定 Unknown = 圧縮しない、
//     描画は BaseColor/Normal/NonColor で要求するのでキーが一致しない）。
//   JSON のキー名から種別を決める（法線は "normal"、ORM は "metalRoughness"、他は色）。
// 読み込み済みの JSON から集める版（PrepareSceneData が 1 回読んだ結果を使い回す）。rel は分割保存のセルの場所を決めるのに使う。
// unos が非 null のときはクック済み（.unoscene）: JSON は使わず、アセット参照表（パス + 入っていたキー）だけから集める。
std::vector<SceneAssetRef> CollectSceneAssetRefsFromJson(const nlohmann::json& j, const std::string& rel,
                                                         const dx12e::cook::UnosInfo* unos = nullptr)
{
    std::vector<SceneAssetRef> out;
    // 同じパスでも種別が違えば別エントリ（キャッシュキーが別なので両方温める必要がある）
    std::unordered_set<std::string> seen;
    // 文字列 1 個（s）と、それが入っていた JSON のキー（key）から、先読みの対象なら out へ足す
    auto consider = [&](const std::string& s, const std::string& key) {
        {
            SceneAssetRef r;
            r.path = s;
            if (IsTextureRef(s))
            {
                const bool isNormal = (key.find("normal") != std::string::npos)
                                   || (key.find("Normal") != std::string::npos);
                const bool isMR     = (key.find("metalRoughness") != std::string::npos)
                                   || (key.find("MetalRoughness") != std::string::npos);
                // materialTextureOverrides の "albedo" は BaseColor で要求される
                const bool isAlbedo = (key == "albedo") || (key.find("Albedo") != std::string::npos);
                r.isTexture = true;
                r.srgb  = !(isNormal || isMR);
                // ★既定は Unknown（GetOrLoadTexture の既定と同じ）。
                //   スプライト / パーティクル / UI 画像 / LUT の実ロードは
                //   `GetOrLoadTexture(path, cmd)` と既定引数で呼んでいるので、
                //   ここで BaseColor にすると**今度はそちらと不一致になる**。
                //   明示的な usage を渡すのはマテリアル上書きの 3 キーだけ
                //   （ApplicationPipeline.cpp が BaseColor/Normal/NonColor で要求する）。
                r.usage = isNormal ? TextureUsage::Normal
                        : isMR     ? TextureUsage::NonColor
                        : isAlbedo ? TextureUsage::BaseColor
                                   : TextureUsage::Unknown;
            }
            else if (IsModelRef(s))
            {
                r.isTexture = false;
            }
            else return;

            const std::string dedup = s + "|" + std::to_string(static_cast<int>(r.usage))
                                    + (r.srgb ? "1" : "0");
            if (seen.insert(dedup).second) out.push_back(std::move(r));
        }
    };

    // クック済み（.unoscene）: シーン全体を復号せず、アセット参照表だけを使う。
    // ★JSON として parse すると空になり、配布ゲームの先読み・進捗が壊れる。
    if (unos)
    {
        for (const auto& a : unos->assets) consider(a.path, a.key);
        return out;
    }

    std::function<void(const nlohmann::json&, const std::string&)> walk =
        [&](const nlohmann::json& node, const std::string& key) {
        if (node.is_string())
        {
            consider(node.get<std::string>(), key);
        }
        else if (node.is_object())
        {
            for (auto it = node.begin(); it != node.end(); ++it) walk(it.value(), it.key());
        }
        else if (node.is_array())
        {
            for (const auto& c : node) walk(c, key);   // 配列は親のキーを引き継ぐ
        }
    };
    walk(j, std::string());
    // 分割保存のシーン（§4.3）: セルファイルの参照も集める（<シーン名>.parts/<file>）
    if (j.is_object() && j.contains("parts"))
    {
        const size_t dot = rel.rfind('.');
        const std::string partsRel = (dot == std::string::npos ? rel : rel.substr(0, dot)) + ".parts/";
        for (const std::string& name : dx12e::scenepart::PartNames(j))
        {
            auto pb = dx12e::vfs::ReadAsset(partsRel + name);
            if (pb.empty()) continue;
            nlohmann::json pj = nlohmann::json::parse(pb.begin(), pb.end(), nullptr, false);
            if (!pj.is_discarded()) walk(pj, std::string());
        }
    }
    return out;
}

std::vector<SceneAssetRef> CollectSceneAssetRefs(const std::string& rel)
{
    auto bytes = dx12e::vfs::ReadAsset(rel);
    if (bytes.empty()) return {};
    // クック済み（.unoscene）: 復号せず、アセット参照表だけを読む（配布ゲームの先読み）
    if (dx12e::cook::IsUnoscene(reinterpret_cast<const char*>(bytes.data()), bytes.size()))
    {
        dx12e::cook::UnosInfo info;
        std::string err;
        if (!dx12e::cook::ReadUnosceneInfo(reinterpret_cast<const char*>(bytes.data()), bytes.size(), info, err))
            return {};
        return CollectSceneAssetRefsFromJson(nlohmann::json(), rel, &info);
    }
    nlohmann::json j = nlohmann::json::parse(bytes.begin(), bytes.end(), nullptr, false);
    if (j.is_discarded()) return {};
    return CollectSceneAssetRefsFromJson(j, rel);
}

bool DecodeUnosForPrepare(const std::string& bytes, nlohmann::json& root, std::string& err)
{
    bool hadParts = false;
    return dx12e::cook::DecodeUnoscene(bytes.data(), bytes.size(), root, hadParts, err);
}

// シーンの「準備」: 実体化（S4）より前に、ファイルを読んで解釈できるかを確かめ、参照アセットも同じ読みで集める。
// ★S1 で旧シーンを壊す【前に】呼ぶ（壊れたシーンへ切り替えて空のシーンが残るのを防ぐ）。
// 形式に依らない 1 つの入口。JSON もクック済み .unoscene（UNOS）も、どちらの壊れ方もここで断る（S1 の前）。
// 解釈した木は PreparedScene::root に保持する（S4 が BeginLoad / LoadIncremental へ切り替わるときに使い回す）。
bool PrepareSceneData(const std::string& fullPath, const std::string& rel, PreparedScene& out, std::string& err)
{
    out = PreparedScene{};
    std::vector<uint8_t> bytes = dx12e::vfs::ReadAssetAbs(fullPath);
    std::string text(bytes.begin(), bytes.end());
    if (text.empty())
    {
        std::ifstream ifs(fullPath, std::ios::binary);
        if (!ifs.is_open()) { err = "シーンファイルを開けません"; return false; }
        std::ostringstream ss;
        ss << ifs.rdbuf();
        text = ss.str();
    }
    const dx12e::loading::SceneTextFormat fmt = dx12e::loading::DetectSceneFormat(text);
    auto j = std::make_shared<nlohmann::json>();
    if (!dx12e::loading::ValidateSceneText(text, fmt, *j, err, &DecodeUnosForPrepare)) return false;
    out.format = (fmt == dx12e::loading::SceneTextFormat::Unoscene) ? "unoscene" : "json";
    out.bytes  = text.size();
    // 復号した UNOS の木は JSON と同じキー名を持つので、同じ走査で参照が取れる（テクスチャの種別もキーで決まる）。
    out.refs   = CollectSceneAssetRefsFromJson(*j, rel);
    out.root   = std::move(j);
    out.valid  = true;
    return true;
}
} // namespace

// 参照 1 件をキャッシュへ載せる。キャッシュキーは実ロード経路と同一の絶対パス形式
// (テクスチャ=wide絶対+srgb既定true / モデル=assetsDir+相対)に合わせる。
void Application::WarmSceneAssetRef(const SceneAssetRef& r, ID3D12GraphicsCommandList* cmdList)
{
    if (!m_resourceManager || !cmdList) return;
    if (r.isTexture)
        m_resourceManager->GetOrLoadTexture(
            PathResolver::Utf8ToWide(PathResolver::AssetsDir() + r.path), cmdList, r.srgb, r.usage);
    else
        m_resourceManager->GetOrLoadModel(PathResolver::AssetsDir() + r.path, cmdList);
}

// 参照のテクスチャへ Prepare ジョブ（ワーカー）を投げる。キーは WarmSceneAssetRef と同じ（実ロード経路と一致）。
size_t Application::KickTexturePrepare(const std::vector<SceneAssetRef>& refs)
{
    if (!m_resourceManager) return 0;
    size_t n = 0;
    for (const SceneAssetRef& r : refs)
    {
        if (!r.isTexture) continue;
        ++n;
        m_resourceManager->BeginTexturePrepare(
            PathResolver::Utf8ToWide(PathResolver::AssetsDir() + r.path), r.srgb, r.usage);
    }
    return n;
}

// シーン JSON を走査し、参照されているテクスチャ/モデルをキャッシュへ先読みする。
// シーンは構築しない(エンティティ/物理/スクリプトに影響なし)。
void Application::DoScenePreload(const std::string& rel, ID3D12GraphicsCommandList* cmdList)
{
    const auto refs = CollectSceneAssetRefs(rel);
    if (refs.empty())
    {
        Logger::Warn("preloadScene: シーンが見つからないか参照アセットがありません: {}", rel);
        return;
    }
    for (const auto& s : refs) WarmSceneAssetRef(s, cmdList);
    Logger::Info("preloadScene: {} (アセット{}件)", rel, refs.size());
}

// ===== シーン読み込みの状態への薄い窓口（R4 段 6。旧 Application.h のインライン。LoadingState.h の完全型が要るのでここで定義）=====
bool Application::SceneBuilding() const { return Sub<LoadingState>().loadPipe.IsBuilding(); }
// リサイズを保留しておくか（読み込み中は保留。ただし S4 のあとで保留中のリサイズを通すために覆いを 1 枚はさんでいる間は通す）
bool Application::SceneLoadBlocksResize() const
{
    return Sub<LoadingState>().loadPipe.BlocksResize()
        && !(Sub<LoadingState>().sceneLoadJob && Sub<LoadingState>().sceneLoadJob->resizeWindow);
}
bool Application::IsSceneLoadJobActive() const { return Sub<LoadingState>().sceneLoadJob != nullptr; }
loading::SceneLoadPipeline& Application::SceneLoadPipelineRef() { return Sub<LoadingState>().loadPipe; }
f32 Application::GetScenePreloadProgress() const { return Sub<LoadingState>().scenePreloadProgress; }
std::string Application::GetScenePreloadCurrent() const
{
    return Sub<LoadingState>().scenePreloadJob ? Sub<LoadingState>().scenePreloadJob->current : std::string();
}

// ===== 非同期シーン先読み（Lua: preloadSceneAsync）=====
// DoScenePreload と同じ仕事を【フレームに分けて】やる。1 フレームの持ち分は
// kScenePreloadBudgetMs だけで、超えた分は次フレームへ回す＝その間ずっとゲームの
// OnUpdate と描画が回り続ける。Lua は scenePreloadProgress() で 0..1 を読める。
//
// ★段取りは 3 段。順番に意味がある:
//   0) 要求を受けた次のフレームまで何もしない  … ゲームがロード画面を 1 枚出せるように
//   1) 参照アセットの走査                      … 1.4MB のシーンで数十 ms 掛かるので単独フレームで
//   2) BC 圧縮だけワーカーへ逃がす             … 1 枚数秒の圧縮をメインで踏むと予算が効かない
//   3) 予算ぶんずつキャッシュへ載せる          … ここは .texcache ヒット前提なので細かく刻める
void Application::UpdateScenePreloadJob(ID3D12GraphicsCommandList* cmdList)
{
    if (!cmdList) return;

    // ---- 段0: 保留中の要求を拾ってジョブにする（同時に 1 本だけ）----
    if (!Sub<LoadingState>().scenePreloadJob)
    {
        if (Sub<LoadingState>().pendingScenePreloadAsync.empty()) return;
        Sub<LoadingState>().scenePreloadJob        = std::make_unique<ScenePreloadJob>();
        Sub<LoadingState>().scenePreloadJob->rel   = Sub<LoadingState>().pendingScenePreloadAsync;
        Sub<LoadingState>().scenePreloadJob->start = std::chrono::steady_clock::now();
        Sub<LoadingState>().pendingScenePreloadAsync.clear();
        Sub<LoadingState>().scenePreloadProgress = 0.0f;
        return;   // 走査すらしない。このフレームは呼び出し側に 1 枚描かせる
    }

    ScenePreloadJob& job = *Sub<LoadingState>().scenePreloadJob;

    // ---- 段1: 参照アセットの走査 ----
    if (job.needsScan)
    {
        job.needsScan = false;
        job.assets    = CollectSceneAssetRefs(job.rel);
        if (job.assets.empty())
        {
            Logger::Warn("preloadSceneAsync: シーンが見つからないか参照アセットがありません: {}",
                         job.rel);
            Sub<LoadingState>().scenePreloadJob.reset();
            Sub<LoadingState>().scenePreloadProgress = 1.0f;   // 待たせない（無いものは読み終わったのと同じ）
            return;
        }
        Logger::Info("preloadSceneAsync 開始: {} (アセット{}件)", job.rel, job.assets.size());
        return;   // 走査に使ったフレームでは読まない（絵を必ず 1 回更新する）
    }

    // ---- 段2: BC 圧縮キャッシュ作りをワーカーへ ----
    if (!job.prewarmDone)
    {
        if (!job.prewarmStarted)
        {
            job.prewarmStarted = true;
            // ゲーム(pak 配布)は .texcache 同梱が前提。ワーカーはディスクへ書くので回さない。
            if (!m_isGameMode)
            {
                if (!m_assetPrewarmer) m_assetPrewarmer = std::make_unique<AssetPrewarmer>();
                // ★起動時の全体先読みが走っている最中なら【何もしない】。
                //   Stop() は圧縮 1 枚ぶんの join でメインスレッドを数秒止めるので、
                //   割り込むために呼ぶのは本末転倒（それが直したかった症状そのもの）。
                if (!m_assetPrewarmer->Running())
                {
                    std::vector<AssetPrewarmer::Item> items;
                    for (const SceneAssetRef& r : job.assets)
                    {
                        if (!r.isTexture) continue;   // モデルは cmdList が要る＝段3 の仕事
                        AssetPrewarmer::Item it;
                        it.absPath = PathResolver::Utf8ToWide(PathResolver::AssetsDir() + r.path);
                        it.srgb    = r.srgb;
                        it.usage   = r.usage;
                        items.push_back(std::move(it));
                    }
                    job.prewarmTotal = items.size();
                    m_assetPrewarmer->Start(std::move(items));
                }
            }
        }
        if (job.prewarmTotal > 0 && m_assetPrewarmer && m_assetPrewarmer->Running())
        {
            const size_t total = job.prewarmTotal + job.assets.size();
            Sub<LoadingState>().scenePreloadProgress =
                static_cast<f32>(m_assetPrewarmer->Done()) / static_cast<f32>(total);
            job.current = m_assetPrewarmer->Current();
            return;   // 圧縮中は段3 へ進まない（同じファイルを両側から触らない）
        }
        job.prewarmDone = true;
    }

    // ---- 段3: キャッシュへ載せる（1 フレームの予算ぶんだけ）----
    //   テクスチャは Prepare をワーカーへ（デコード・ミップ・BC をメインで踏まない）、メインは Commit だけを予算つきで。
    //   モデルは従来どおり同期ロードを予算で刻む（段 B 2a と同じ分担）。
    const auto t0 = std::chrono::steady_clock::now();
    if (!job.prepStarted)
    {
        job.prepStarted = true;
        job.texTotal = KickTexturePrepare(job.assets);
        for (const auto& a : job.assets) if (!a.isTexture) ++job.modelsTotal;
    }
    const size_t texPending = m_resourceManager
        ? m_resourceManager->PumpTextureCommits(cmdList, kSceneCommitBudgetMs, kSceneCommitBytesPerFrame) : 0;
    bool firstModel = true;
    while (job.next < job.assets.size())
    {
        const SceneAssetRef& a = job.assets[job.next];
        if (a.isTexture) { ++job.next; continue; }
        if (!firstModel)
        {
            const f64 ms = std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - t0).count();
            if (ms >= kScenePreloadBudgetMs) break;   // 1件は必ず処理してから測る（進まないと終わらない）
        }
        firstModel = false;
        // 先に current を更新してから読む。1 件で止まったときに
        // 「どのファイルで止まっているか」が Lua 側から見えるようにするため。
        job.current = a.path;
        WarmSceneAssetRef(a, cmdList);
        ++job.next;
        ++job.modelsDone;
    }

    const size_t progTotal = job.prewarmTotal + job.texTotal + job.modelsTotal;
    const size_t texDone = job.texTotal > texPending ? job.texTotal - texPending : 0;
    if (progTotal > 0)
        Sub<LoadingState>().scenePreloadProgress =
            static_cast<f32>(job.prewarmTotal + texDone + job.modelsDone) / static_cast<f32>(progTotal);

    if (job.next < job.assets.size() || texPending > 0) return;   // 続きは次フレーム（この間も絵は動く）
    Sub<LoadingState>().preloadedScenes.insert(job.rel);

    const f64 sec = std::chrono::duration<f64>(
                        std::chrono::steady_clock::now() - job.start).count();
    // 行頭の "preloadSceneAsync" は ASCII の目印（ログを機械的に追う計測用）。
    Logger::Info("preloadSceneAsync done: {} (アセット{}件, {:.2f} 秒)",
                 job.rel, job.assets.size(), sec);
    Sub<LoadingState>().scenePreloadJob.reset();
    Sub<LoadingState>().scenePreloadProgress = 1.0f;
}

// シーン切替が始まったら先読みは用済み（切替側が同じアセットを読む）。
// 残しておくと切替後も無駄に予算を食い、Play 停止後もジョブが生き残る。
void Application::CancelScenePreloadJob()
{
    Sub<LoadingState>().pendingScenePreloadAsync.clear();
    if (!Sub<LoadingState>().scenePreloadJob) return;
    Sub<LoadingState>().scenePreloadJob.reset();
    Sub<LoadingState>().scenePreloadProgress = 1.0f;
}

namespace
{
// glTF が参照するテクスチャを、ModelLoader と同じ (srgb, usage) で拾う。
//
// ★シーン JSON を見るだけでは足りない。実測(Junction)ではシーンから拾えるのは 12 枚で、
//   時間を食っている大半は「モデルが持ち込むテクスチャ」だった（glTF 216 個が 26 枚を参照）。
//   モデルの読み込みには cmdList が要るので先読みできないが、モデルが【どのテクスチャを
//   どの用途で使うか】は .gltf が JSON なので読むだけで分かる。
//
// ★用途の対応は ModelLoader.cpp と必ず一致させること。ズレるとキャッシュキーが変わり、
//   先読みが 1 件も当たらないうえ余計な .dds がゴミとして残る。
//     baseColorTexture        -> srgb=true,  BaseColor   (ModelLoader: aiTextureType_BASE_COLOR/DIFFUSE)
//     normalTexture           -> srgb=false, Normal      (aiTextureType_NORMALS)
//     metallicRoughnessTexture-> srgb=false, NonColor    (aiTextureType_METALNESS)
//   emissive/occlusion は ModelLoader が読まないのでここでも拾わない。
void CollectGltfTextureRefs(const std::string& assetsDir,
                            std::vector<AssetPrewarmer::Item>& out,
                            std::unordered_set<std::string>& seen,
                            size_t& gltfCount)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    if (!fs::exists(assetsDir, ec)) return;

    for (fs::recursive_directory_iterator it(assetsDir, fs::directory_options::skip_permission_denied, ec), end;
         it != end && !ec; it.increment(ec))
    {
        if (!it->is_regular_file(ec)) continue;
        const fs::path& p = it->path();
        if (p.extension() != ".gltf") continue;   // .glb はバイナリなのでここでは扱わない
        ++gltfCount;

        std::ifstream f(p, std::ios::binary);
        if (!f) continue;
        nlohmann::json j = nlohmann::json::parse(f, nullptr, false);
        if (j.is_discarded() || !j.contains("images") || !j.contains("materials")) continue;

        const auto& images   = j["images"];
        const auto& textures = j.contains("textures") ? j["textures"] : nlohmann::json::array();

        // textures[i].source -> images の添字
        auto imageOf = [&](int texIndex) -> int {
            if (texIndex < 0 || texIndex >= static_cast<int>(textures.size())) return -1;
            return textures[static_cast<size_t>(texIndex)].value("source", -1);
        };

        // images の添字 -> (srgb, usage)。同じ画像が複数の用途で使われることもあるので集合。
        std::vector<std::pair<int, std::pair<bool, TextureUsage>>> wanted;
        auto want = [&](int texIndex, bool srgb, TextureUsage usage) {
            const int img = imageOf(texIndex);
            if (img >= 0) wanted.emplace_back(img, std::make_pair(srgb, usage));
        };

        for (const auto& mat : j["materials"])
        {
            if (mat.contains("pbrMetallicRoughness"))
            {
                const auto& pbr = mat["pbrMetallicRoughness"];
                if (pbr.contains("baseColorTexture"))
                    want(pbr["baseColorTexture"].value("index", -1), true, TextureUsage::BaseColor);
                if (pbr.contains("metallicRoughnessTexture"))
                    want(pbr["metallicRoughnessTexture"].value("index", -1), false, TextureUsage::NonColor);
            }
            if (mat.contains("normalTexture"))
                want(mat["normalTexture"].value("index", -1), false, TextureUsage::Normal);
        }

        const fs::path modelDir = p.parent_path();
        for (const auto& [imgIdx, mode] : wanted)
        {
            if (imgIdx < 0 || imgIdx >= static_cast<int>(images.size())) continue;
            const std::string uri = images[static_cast<size_t>(imgIdx)].value("uri", std::string());
            if (uri.empty() || uri.rfind("data:", 0) == 0) continue;   // 埋め込みはファイルが無い

            // ModelLoader::ResolveTexturePath と同じ探索順・同じ正規化にすること。
            const fs::path raw = fs::path(PathResolver::Utf8ToWide(uri));
            fs::path resolved;
            for (const fs::path& cand : { modelDir / raw.filename(),
                                          modelDir / raw,
                                          modelDir / "textures" / raw.filename() })
            {
                std::error_code fec;
                if (fs::exists(cand, fec)) { resolved = cand; break; }
            }
            if (resolved.empty()) continue;
            const std::wstring abs = resolved.lexically_normal().generic_wstring();

            AssetPrewarmer::Item item;
            item.absPath = abs;
            item.srgb    = mode.first;
            item.usage   = mode.second;

            const std::string key = PathResolver::WideToUtf8(abs) + "|"
                                  + (item.srgb ? "s" : "l") + "|"
                                  + std::to_string(static_cast<int>(item.usage));
            if (!seen.insert(key).second) continue;
            out.push_back(std::move(item));
        }
    }
}
} // namespace

void Application::BeginAssetPrewarm()
{
    // 封印ランタイム(ゲーム)は pak 配布で .texcache も同梱される前提なので何もしない。
    if (m_isGameMode) return;

    const std::string scenesDir = PathResolver::AssetsDir() + "scenes/";
    std::error_code ec;
    if (!std::filesystem::exists(scenesDir, ec)) return;

    // プロジェクト内の全シーンから参照テクスチャを集める。
    // ★「今開くシーン」だけでは足りない。困っているのは “別のシーンに切り替えた瞬間” と
    //   “ブランチを切り替えた後” なので、先に全部温めておく必要がある。
    // ★(パス, srgb, usage) の 3 つでキャッシュキーが決まるので、3 つ揃えて重複除去する。
    //   パスだけで潰すと、同じ画像を法線として使っている分の先読みが漏れる。
    std::vector<AssetPrewarmer::Item> items;
    std::unordered_set<std::string>   seen;
    size_t sceneCount = 0;

    for (const auto& entry : std::filesystem::directory_iterator(scenesDir, ec))
    {
        if (ec) break;
        if (!entry.is_regular_file(ec)) continue;
        if (entry.path().extension() != ".json") continue;

        const std::string rel = "scenes/" + entry.path().filename().string();
        ++sceneCount;
        for (const SceneAssetRef& r : CollectSceneAssetRefs(rel))
        {
            if (!r.isTexture) continue;   // モデルは cmdList が要るので先読み対象外(かつ十分速い)
            const std::string key = r.path + "|" + (r.srgb ? "s" : "l") + "|"
                                  + std::to_string(static_cast<int>(r.usage));
            if (!seen.insert(key).second) continue;

            AssetPrewarmer::Item item;
            item.absPath = PathResolver::Utf8ToWide(PathResolver::AssetsDir() + r.path);
            item.srgb    = r.srgb;
            item.usage   = r.usage;
            items.push_back(std::move(item));
        }
    }

    // モデル(.gltf)が持ち込むテクスチャも集める。実測ではこちらが本体で、
    // シーン JSON からだけだと 12 件しか拾えず先読みの意味がほとんど無かった。
    const size_t fromScenes = items.size();
    size_t gltfCount = 0;
    CollectGltfTextureRefs(PathResolver::AssetsDir(), items, seen, gltfCount);

    if (items.empty()) return;

    if (!m_assetPrewarmer) m_assetPrewarmer = std::make_unique<AssetPrewarmer>();
    Logger::Info("AssetPrewarm start: シーン {} 件から {} 枚 / glTF {} 個から {} 枚 = 計 {} 枚",
                 sceneCount, fromScenes, gltfCount, items.size() - fromScenes, items.size());
    m_assetPrewarmer->Start(std::move(items));
}

// ===== シーンの読み込み: 状態機械（SceneLoadPipeline S0〜S6）の駆動 =====
// 重いシーンを1フレームで読むとメッセージポンプが止まり「エンジンが固まった」ように見える。
// 参照アセットの読み込みをフレームに分散し、その間はローディング UI を出し続ける。
// 各段の中身（旧 BeginSceneLoadJob / UpdateSceneLoadJob / FinishSceneLoad / DoRuntimeSceneLoad）は、ここから段ごとに呼ぶ形に分けただけで、
// 実際にやる仕事とその順序は変えていない。
//
// ★順序の制約（壊さないこと。設計の確認用に列挙）:
//   ・S1: InvalidateTemporalHistory → 反射プローブの台帳 → （ランタイム）Lua の DestroyAllScripts → 物理の UnregisterAll* + Shutdown/Initialize → シーンの Clear。
//         Lua の OnDestroy は物理・シーンがまだ生きている間に走る（Clear の最中にユーザーの Lua を走らせない）。
//   ・S4: Scene::Initialize(cmdList) → SceneSerializer::Load。ランタイムはその後 ClearRpcHandlers → ScriptEngine の Shutdown/Initialize/WireScriptCallbacks
//         → BeginPlay → LoadGameScript(OnStart) → UI の保留クリック破棄 → OnPlayStart → UiAnim の頭出し → 粒子・SE の掃除 → 物理の RegisterBody / RegisterCharacter。
//   ・S5 の終わり: RequestSkyboxSync（パスは消さない）→ ++m_psoPrewarmGeneration（m_sceneGeneration は動かさない）。
//   ・S6: m_currentSceneRel を確定（ネットの SceneReady の判定が見る）。その後、最初のフレームを描いて Present してから End。
// 軽いシーン（段階ロードにしないもの）は S1〜S5 を 1 回の呼び出しで通り、同じフレームの描画で S6 になる（従来と同じ見え方）。
void Application::StartSceneLoad(const loading::LoadRequest& reqIn)
{
    loading::LoadRequest req = reqIn;
    if (req.fullPath.empty()) req.fullPath = PathResolver::AssetsDir() + req.scene;
    const std::string fullPath = req.fullPath;
    const std::string rel      = req.scene;
    const bool runtime         = req.runtime;
    if (Sub<LoadingState>().sceneLoadJob || Sub<LoadingState>().loadPipe.IsLoading()) return;   // 同時に1本だけ（呼ぶ側が保留へ振り分ける）

    // ランタイムはシーンが pak 内＝ディスクに無いので vfs::Exists で確認する（旧 DoRuntimeSceneLoad の頭）。
    // 無ければ何も壊さずに戻る（旧: 構築区間の計測だけ開いて閉じる）。
    if (runtime && !dx12e::vfs::Exists(rel))
    {
        Logger::Warn("loadScene: シーンが見つかりません: {}", rel);
        CancelScenePreloadJob();   // 旧: 構築区間の入口で先読みを止めていた（見つからなくても止める）
        sceneswitch::ScopedBuild swBuild;
        return;
    }

    sceneswitch::MarkCover();     // 計測: 要求→覆い切って読み込み開始

    // シーン切替が始まった＝非同期先読みは用済み（ここから先は切替側が同じ物を読む）。
    CancelScenePreloadJob();

    // ---- シーンの準備（read + parse）。★旧シーンを壊す S1 より【前】に行う ----
    // 壊れた・空・途中で切れたシーンへ切り替えて、旧シーンだけが消えた空のシーンが残るのを防ぐ。
    // 解釈できなければ警告だけ出して、旧シーンには一切触れずに戻る。
    PreparedScene prepared;
    std::string prepErr;
    if (!PrepareSceneData(fullPath, rel, prepared, prepErr))
    {
        Logger::Warn("シーンを読み込めないので切り替えません: {} ({})", rel, prepErr);
        if (runtime)
        {
            sceneswitch::ScopedBuild swBuild;   // 計測の窓を閉じる
        }
        else
        {
            EditorLoadFailed(fullPath, rel, prepErr);   // 旧: EditorBuild の失敗側と同じ後始末（保存を止める・MCP の応答）
        }
        return;
    }

    // 「重い」の判定は参照アセット数だけでは足りない。エンティティが数万あるシーンは
    // 参照アセットが数件でも SceneSerializer::Load 自体に秒単位かかる（＝固まって見える）。
    // JSON のサイズも見て、大きいシーンは必ずローディング UI を出す経路に乗せる。
    const bool bigFile = prepared.bytes >= kSceneLoadBigFileBytes;

    // 参照アセットは準備の読みで集め済み（旧: 大きいシーンは UI を出してから走査していた。いまは検証のために先に読むので走査は不要）。
    auto refs = std::move(prepared.refs);

    // 軽いシーンは分割しない（オーバーレイが1フレームだけ光って見えるのを避ける）。
    // ★ただしテクスチャのデコードは、同期ロード（DoRuntimeSceneLoad / FinishSceneLoad）の前にワーカーへ投げておく。
    //   同期側の GetOrLoadTexture は準備中のジョブを待って Commit するだけ＝デコードをメインで踏まない。
    const bool staged = bigFile || refs.size() >= kSceneLoadAsyncThreshold;
    if (!staged)
        KickTexturePrepare(refs);

    req.staged = staged;
    // ロード演出: ゲーム領域の矩形を渡し、Lua の表（loadScene(path, {…})）があれば次の 1 回だけ上書きする（OnBeginLoading より前）
    SyncLoadingOverlayViewport(true);
    ApplyStashedLoadOptions(req.scene);
    if (!Sub<LoadingState>().loadPipe.Request(req)) return;   // 通常は来ない（上で読み込み中を弾いている）。来たら保留に入っている

    Sub<LoadingState>().sceneLoadJob = std::make_unique<SceneLoadJob>();
    Sub<LoadingState>().sceneLoadJob->fullPath  = fullPath;
    Sub<LoadingState>().sceneLoadJob->rel       = rel;
    Sub<LoadingState>().sceneLoadJob->runtime   = runtime;
    Sub<LoadingState>().sceneLoadJob->assets    = std::move(refs);
    Sub<LoadingState>().sceneLoadJob->needsScan = false;
    Sub<LoadingState>().sceneLoadJob->staged    = staged;
    Sub<LoadingState>().sceneLoadJob->prepareFormat = prepared.format;
    if (staged)
    {
        if (bigFile)
            Logger::Info("シーンを分割ロード: {} (大きいシーン {}KB, アセット{}件)", rel, prepared.bytes / 1024, Sub<LoadingState>().sceneLoadJob->assets.size());
        else
            Logger::Info("シーンを分割ロード: {} (アセット{}件)", rel, Sub<LoadingState>().sceneLoadJob->assets.size());
    }
}

// 毎フレーム（フレーム境界。ProcessFrameBoundaryCommands）。受け箱を空にして、状態機械を進められるだけ進める。
void Application::PumpSceneLoad(ID3D12GraphicsCommandList* cmdList)
{
    using LS = loading::LoadState;
    using loading::LoadStage;

    if (Sub<LoadingState>().loadPipe.IsLoading()) SyncLoadingOverlayViewport(false);   // 窓の移動・リサイズ・ゲームビューの変化に追従（変化したときだけ）

    // ---- (1) 受け箱 → 状態機械（ランタイムの切替の入口。Play 中だけ受け付ける）----
    if (m_editorCtx && !m_editorCtx->pendingGameLoadPath.empty())
    {
        std::string rel = std::move(m_editorCtx->pendingGameLoadPath);
        m_editorCtx->pendingGameLoadPath.clear();
        if (m_engineMode == EngineMode::Playing)
        {
            loading::LoadRequest r;
            r.scene    = std::move(rel);
            r.runtime  = true;
            r.fullPath = PathResolver::AssetsDir() + r.scene;
            if (Sub<LoadingState>().loadPipe.IsLoading()) Sub<LoadingState>().loadPipe.Request(r);   // 読み込み中: 最後の 1 件だけ保留（§4.7）
            else                        StartSceneLoad(r);
        }
        // Play 中でなければ無視（誤発火防止。従来と同じ）
    }
    // 終わった読み込みの後ろに保留があれば続けて行う（モードが変わっていたら捨てる）
    if (!Sub<LoadingState>().loadPipe.IsLoading() && Sub<LoadingState>().loadPipe.HasPending())
    {
        std::optional<loading::LoadRequest> p = Sub<LoadingState>().loadPipe.TakePending();
        if (p && (p->runtime ? m_engineMode == EngineMode::Playing : m_engineMode == EngineMode::Editor))
            StartSceneLoad(*p);
    }
    if (!Sub<LoadingState>().loadPipe.IsLoading() || !Sub<LoadingState>().sceneLoadJob || !cmdList) return;

    SceneLoadJob& job = *Sub<LoadingState>().sceneLoadJob;
    job.spin += m_gameClock.GetDeltaTime();

    // 例外はフレームのループへ漏らす（従来と同じ。ReportFrameError / 復帰の処理）が、状態機械は必ず片づけてから。
    auto abortLoad = [this]() { CancelSceneLoad("exception"); };   // 構築区間の計測もここで閉じる

    loading::LoadProgressAggregator& prog = Sub<LoadingState>().loadPipe.Progress();
    bool pumpedCommits = false;   // このフレームで PumpTextureCommits を済ませたか（予算を二重に使わない）

    for (;;)   // 同じフレームで進められるだけ進める（軽いシーンは S1〜S5 を一度に通る）
    {
        switch (Sub<LoadingState>().loadPipe.State())
        {
        case LS::S0_Accept:
            Sub<LoadingState>().loadPipe.AdvanceTo(LS::S1_Cover);
            continue;

        case LS::S1_Cover:
        {
            if (!job.destroyed)
            {
                // 計測の「構築」区間: 軽いシーンは S1 から、段階ロードは S4 から（S2/S3 の待ちは「構築」に入れない）。
                if (!job.staged) { sceneswitch::BuildBegin(); job.buildScoped = true; }
                if (m_editorCtx) m_editorCtx->sceneLoadProgress = 0.0f;
                try { SceneLoadDestroyOld(cmdList); } catch (...) { abortLoad(); throw; }
                job.destroyed = true;
                // 段階ロード: ここで 1 フレーム返す＝覆いの絵が必ず 1 回 Present される（旧: 最初の 1 フレームは何もしない）。
                // これをしないと、参照アセットが少ない（けどエンティティが多い）シーンで画面に何も出ないまま固まって見える。
                if (job.staged) return;
            }
            Sub<LoadingState>().loadPipe.AdvanceTo(job.staged ? LS::S2_Prepare : LS::S4_Build);
            continue;
        }

        case LS::S2_Prepare:
        {
            // 大きいシーンの参照アセット走査は【UI を 1 枚出した後】のここで行う。
            // 走査中の 1 フレームは動かないが、オーバーレイは既に出ているので無情報の暗転にはならない。
            if (job.needsScan)
            {
                job.needsScan = false;
                job.assets    = CollectSceneAssetRefs(job.rel);
                Logger::Info("シーンの参照アセット走査: {} ({}件)", job.rel, job.assets.size());
                return;   // 走査に使ったフレームでは先読みしない（UI を必ず 1 回更新する）
            }

            // ---- 設計書 §4.2: テクスチャは Prepare（ワーカー。デコード・ミップ・BC 圧縮）→ Commit（メイン。予算つき）----
            //   モデルは Assimp + メッシュ生成 + 転送が 1 本の同期処理のままなので、従来どおり予算（kSceneLoadBudgetMs）で刻む。
            const auto t0 = std::chrono::steady_clock::now();
            if (!job.warmStarted)
            {
                job.warmStarted = true;
                job.warmStart = t0;
                job.texTotal = KickTexturePrepare(job.assets);   // 全テクスチャ参照の Prepare を Critical で一斉に投げる
                for (const auto& a : job.assets) if (!a.isTexture) ++job.modelsTotal;
                job.prepStarted = true;
            }
            auto stagedTimer = std::make_unique<loadprof::ScopedTrackedTimer>(loadprof::Slot::StagedPrewarm);   // 計測: このフレームぶんの先読み
            size_t texPending = m_resourceManager ? m_resourceManager->PumpTextureCommits(cmdList, kSceneCommitBudgetMs, kSceneCommitBytesPerFrame) : 0;
            pumpedCommits = true;
            job.texPending = texPending;
            {
                // 残りの予算でモデルを進める。1 件は必ず処理する（進まないと永久に終わらない）。
                bool first = true;
                while (job.next < job.assets.size())
                {
                    const SceneAssetRef& a = job.assets[job.next];
                    if (a.isTexture) { ++job.next; continue; }   // テクスチャは上の Prepare / Commit が担当
                    if (!first)
                    {
                        const f64 ms = std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - t0).count();
                        if (ms >= kSceneLoadBudgetMs) break;
                    }
                    first = false;
                    job.current = a.path;   // 先に current を更新してから読む（1 件に数秒かかる場合に、止まっているファイルが画面に出る）
                    WarmSceneAssetRef(a, cmdList);
                    ++job.next;
                    ++job.modelsDone;
                }
            }
            stagedTimer.reset();
            const bool modelsFinished = job.next >= job.assets.size();

            // ステータスバー用の進捗（ローディングオーバーレイと同じ割合）と、状態機械の進捗の報告口（ILoadProgress）
            const size_t progTotal = job.texTotal + job.modelsTotal;
            if (progTotal > 0)
            {
                const size_t texDone = job.texTotal > texPending ? job.texTotal - texPending : 0;
                if (m_editorCtx)
                    m_editorCtx->sceneLoadProgress = static_cast<f32>(texDone + job.modelsDone) / static_cast<f32>(progTotal);
                prog.OnItem(LoadStage::S2_Prepare, job.current, static_cast<uint32_t>(texDone + job.modelsDone),
                            static_cast<uint32_t>(progTotal));
            }
            if (!modelsFinished) return;   // 続きは次フレーム（この間もUIは動く）
            Sub<LoadingState>().loadPipe.AdvanceTo(LS::S3_Register);
            continue;
        }

        case LS::S3_Register:
        {
            // 残りのテクスチャの Commit（SRV 確保・UploadRing へ。1 フレーム 4ms / 16MB の予算つき）
            size_t texPending = job.texPending;
            if (!pumpedCommits)
            {
                texPending = m_resourceManager ? m_resourceManager->PumpTextureCommits(cmdList, kSceneCommitBudgetMs, kSceneCommitBytesPerFrame) : 0;
                pumpedCommits = true;
            }
            job.texPending = texPending;
            const size_t texDone = job.texTotal > texPending ? job.texTotal - texPending : 0;
            if (job.texTotal > 0)
            {
                prog.OnItem(LoadStage::S3_Register, std::string_view{}, static_cast<uint32_t>(texDone), static_cast<uint32_t>(job.texTotal));
                if (m_editorCtx)
                    m_editorCtx->sceneLoadProgress =
                        static_cast<f32>(texDone + job.modelsDone) / static_cast<f32>(job.texTotal + job.modelsTotal);
            }
            if (texPending > 0) return;   // 続きは次フレーム
            job.current.clear();
            Sub<LoadingState>().loadPipe.AdvanceTo(LS::S4_Build);
            continue;
        }

        case LS::S4_Build:
        {
            // 先読み完了 → 実体化（S4 → S5。S5 へは RuntimeBuild / EditorBuild の中で進める）。参照アセットは全てキャッシュ済みなのでここは短時間で終わる。
            if (m_editorCtx) m_editorCtx->sceneLoadProgress = -1.0f;
            if (job.staged) { sceneswitch::BuildBegin(); job.buildScoped = true; }
            bool ok = false;
            try
            {
                const std::string full = job.fullPath, rel = job.rel;
                ok = job.runtime ? RuntimeBuild(full, rel, cmdList) : EditorBuild(full, rel, cmdList);
            }
            catch (...) { abortLoad(); throw; }
            job.buildOk = ok;
            if (job.buildScoped) { sceneswitch::BuildEnd(); job.buildScoped = false; }
            if (!ok)
            {
                // 読めなかった: シーンは空 / 旧シーンのまま。最初のフレームの通知は無く、そのまま終わる。
                Sub<LoadingState>().loadPipe.End(false);
                Sub<LoadingState>().sceneLoadJob.reset();
                Sub<LoadingState>().loadingSceneRel.clear();
                if (m_editorCtx) m_editorCtx->sceneLoadProgress = -1.0f;
                return;
            }
            // 構築の途中でリサイズが保留されている（読み込み中は保留していた）。このまま S6 で描くと、新しいシーンの最初のフレームが
            // 古い大きさのバックバッファ/ビューポートのまま出てしまう。覆いのフレームを 1 枚はさんで、次のフレームの頭でリサイズを通してから S6 へ入る。
            if (m_window && m_window->WasResized())
            {
                job.resizeWindow = true;
                return;   // 状態は S5 のまま（構築中扱い＝覆いのフレームを描く）
            }
            // ★m_currentSceneRel は S6 の入口で初めて確定する（ネットの SceneReady の判定が見ている。§4.3）。成功した読み込みだけ（autosave 復旧の "" もそのまま入れる）
            m_currentSceneRel = Sub<LoadingState>().loadingSceneRel;
            Sub<LoadingState>().loadPipe.AdvanceTo(LS::S6_Reveal);
            return;   // この後の描画（S6）が最初のフレーム。Present したら SceneLoadReveal が終わらせる
        }

        case LS::S5_Finish:
        {
            // 構築は済んでいて、リサイズを通すために 1 フレーム待っていた（Run の頭でリサイズ済み）。S6 へ入る。
            if (!job.buildOk) return;
            job.resizeWindow = false;
            m_currentSceneRel = Sub<LoadingState>().loadingSceneRel;
            Sub<LoadingState>().loadPipe.AdvanceTo(LS::S6_Reveal);
            return;
        }

        default:   // S6 / Idle: ここへ来る状態ではない
            return;
        }
    }
}

// S1: 旧シーンを壊す。従来（FinishSceneLoad の頭 → DoRuntimeSceneLoad の前半）と同じ順序。
void Application::SceneLoadDestroyOld(ID3D12GraphicsCommandList* cmdList)
{
    (void)cmdList;
    const bool runtime = Sub<LoadingState>().sceneLoadJob ? Sub<LoadingState>().sceneLoadJob->runtime : true;

    // TAA: 別のシーンの絵を履歴として持ち越さない（持ち越すと切替直後に前のシーンが半透明で残る）。
    InvalidateTemporalHistory();
    if (m_reflProbes) m_reflProbes->ResetAll();   // 反射プローブ: 台帳を捨てる（新しいシーンの ReflectionProbe は同期で拾って焼く）

    if (runtime)
    {
        // ★シーンを Clear する前に、全コンポーネントの OnDestroy(self) と所有物の解除を済ませる（OnPlayStop 相当）。
        //   Clear（registry.clear）の最中にユーザーの Lua を走らせない（破棄の途中で scene:remove / spawn が再入するため）。
        //   物理・シーンがまだ生きているこの時点なら、OnDestroy の中で普通の API が使える。
        {
            loadprof::ScopedTrackedTimer t(loadprof::Slot::LuaDestroy);
            if (m_scriptEngine) m_scriptEngine->DestroyAllScripts();
        }

        // 物理リセット
        {
            loadprof::ScopedTrackedTimer t(loadprof::Slot::PhysicsRebuild);
            m_physicsSystem->UnregisterAllBodies(m_scene->GetRegistry());
            m_physicsSystem->UnregisterAllCharacters(m_scene->GetRegistry());
            m_physicsSystem->Shutdown();
            m_physicsSystem->Initialize();
        }

        // 旧シーンの破棄（従来は S4 の SceneSerializer::Load の頭の Clear。物理の作り直しの後という順序は同じ）。
        m_scene->Clear();
        // 覆いの間、前シーンの効果音を鳴らし続けない（BGM は触らない。S5 の RuntimeBuild でも従来どおり止める）
        if (m_audioSystem) m_audioSystem->StopAllSFX();
    }
    else
    {
        // ---- エディタでシーンを開く ----
        // ★シーンの Clear は S4 の SceneSerializer::Load の頭のまま（読めないファイル・壊れた JSON のときに今のシーンを残す従来の挙動を保つ）。
        m_editorCtx->ClearSelection();
        McpUndoAutoClose("scene_changed");   // 履歴ごと消えるので、開いているトランザクションは確定扱いで閉じる
        m_editorCtx->undoSystem.Clear();
        // 前のシーンの粒子・トレイルを持ち込まない（ランタイム側と同じ規律）
        if (m_particleSystem) { m_particleSystem->Clear(); m_detStepPrimed = false; }
        if (m_gpuParticles)   m_gpuParticles->Clear();
    }
}

// S6: 最初のフレームを Present した直後（Render の最後）。表示側へ通知して、状態機械を終わらせる。
void Application::SceneLoadReveal()
{
    if (Sub<LoadingState>().loadPipe.State() != loading::LoadState::S6_Reveal) return;
    Sub<LoadingState>().loadPipe.NotifyFirstFramePresented();
    Sub<LoadingState>().loadPipe.End(true);
    Sub<LoadingState>().sceneLoadJob.reset();
    Sub<LoadingState>().loadingSceneRel.clear();
    if (m_editorCtx) m_editorCtx->sceneLoadProgress = -1.0f;
}

// 窓を閉じた / Play を止めた / 例外: 読み込みを捨てる（§4.7）。ジョブ・保留・待ちの Prepare を片づけ、表示側へ End(false) を通知する。
void Application::CancelSceneLoad(const char* why)
{
    const bool was = Sub<LoadingState>().loadPipe.IsLoading() || Sub<LoadingState>().sceneLoadJob != nullptr || Sub<LoadingState>().loadPipe.HasPending();
    Sub<LoadingState>().loadPipe.Cancel();
    if (Sub<LoadingState>().sceneLoadJob)
    {
        if (Sub<LoadingState>().sceneLoadJob->buildScoped) sceneswitch::BuildEnd();
        Sub<LoadingState>().sceneLoadJob.reset();
    }
    Sub<LoadingState>().loadingSceneRel.clear();
    // 開いている MCP open_scene の遅延応答は、取り消しで永遠に返らなくなる。失敗として返して空にする。
    if (Sub<McpIoState>().loadReply.client != 0)
    {
        FailMcp(Sub<McpIoState>().bridge.get(), Sub<McpIoState>().loadReply, McpErr::ModeConflict, "scene load aborted");
        Sub<McpIoState>().loadReply = {};
    }
    if (m_resourceManager) m_resourceManager->CancelTexturePrepares();
    if (m_editorCtx)
    {
        m_editorCtx->sceneLoadProgress = -1.0f;
        m_editorCtx->pendingGameLoadPath.clear();
    }
    if (was) Logger::Warn("シーンの読み込みを取り消しました（{}）", why ? why : "");
}

// S4〜S5（エディタでシーンを開く）。旧 FinishSceneLoad の後半（Load → 開いたあとの後始末 → MCP の遅延応答）。
// ★m_currentSceneRel は S6 の入口で確定する（ここでは Sub<LoadingState>().loadingSceneRel へ控える）。
bool Application::EditorBuild(const std::string& fullPath, const std::string& rel, ID3D12GraphicsCommandList* cmdList)
{
    // S1 から S4 までの間にユーザーが触った選択・Undo もここで捨てる（旧: 同じ関数の中で Load の直前に捨てていた）
    m_editorCtx->ClearSelection();
    m_editorCtx->undoSystem.Clear();

    m_scene->Initialize(m_resourceManager.get(), m_graphicsDevice.get(), m_srvHeap.get(), cmdList);
    const bool loaded = SceneSerializer::Load(*m_scene, fullPath, PathResolver::AssetsDir());
    Sub<LoadingState>().loadPipe.AdvanceTo(loading::LoadState::S5_Finish);
    if (loaded)
    {
        m_editorCtx->sceneLoadFailedPath.clear();   // 開けた＝保存を止める理由は無くなった
        m_editorCtx->showSceneBackups = false;
        // 開いた直後はディスクの内容と一致している＝未保存ではない。
        // ★オートセーブは消さない（この後 CheckAutosaveRecovery で復旧を聞くため）。
        MarkSceneClean(/*dropAutosave=*/false);
        m_editorCtx->currentScenePath = fullPath;
        Sub<LoadingState>().loadingSceneRel = rel;
        RecordSceneDiskBaseline();   // パスが決まってから、今ディスクにある版を覚える（上の MarkSceneClean は旧パスで覚えてしまう）
        ProjectManager::SaveLastOpenedScene(fullPath);
        m_editorCtx->Notify(ui::ToastKind::Info, "シーンを開きました: " + std::filesystem::path(fullPath).filename().string());
        GitTeamPanel::WarnIfLockedByOther(*m_editorCtx, fullPath, "編集");   // 4-A: 他の人が LFS のロックを持っているシーン（開くのは止めない）
        m_editorLayer->RefreshAssetBrowser();
        // 開いたシーン(既存ゲーム / プロジェクト / Grid 無しテンプレ)に Grid が無ければ補う。
        // Scene::Initialize 済み(有効 cmdList)なのでここでメッシュ生成して安全。
        EnsureEditorGrid();
        // ロードしたシーンの SkyboxSettings(envMapPath/iblIntensity 等) を反映するため
        // 次フレーム冒頭で再ベイクを要求。別 envMapPath のシーンを開いても自動追従する。
        // ★パスは消さない（同じ環境なら焼き直さない。別の環境でも焼き済みのセットへ切り替えるだけ）。
        RequestSkyboxSync();
        ++m_sceneGeneration;   // 古い entity id を無効化(MCP の STALE_SCENE 検出用)
        Sub<McpJobState>().idempotency.clear();   // 別シーンの entity を idempotentReplay で誤返却しないようクリア
        AppAccess::OnSceneEntitiesRebuilt(*this);   // RQ-B4: シーンの読み込みの完了（A3 の GuidIndex の作り直し）
        Logger::Info("Scene loaded: {}", fullPath);

        if (!m_autosaveRestoreTarget.empty())
        {
            // オートセーブから復旧した。パスを本来のシーンへ戻す。
            // 戻さないと次の Ctrl+S が .autosave/scene.json を上書きしてしまう。
            m_editorCtx->currentScenePath = m_autosaveRestoreTarget;
            Sub<LoadingState>().loadingSceneRel             = ToAssetRel(m_autosaveRestoreTarget);
            m_autosaveRestoreTarget.clear();
            // 復旧した内容はディスクの本体と違う＝未保存。ここを落とすと
            // 「復旧したのに保存し忘れて閉じる」が無警告で通ってしまう。
            m_editorCtx->undoSystem.MarkEdited();
            Logger::Info("自動保存から復旧しました。保存先: {}", m_editorCtx->currentScenePath);
        }
        else
        {
            CheckAutosaveRecovery(fullPath);
        }
    }
    else
    {
        EditorLoadFailed(fullPath, rel, SceneSerializer::LastLoadError());
        return false;
    }

    // MCP open_scene の遅延応答（成功）。
    if (Sub<McpIoState>().loadReply.client != 0)
    {
        auto& reg = m_scene->GetRegistry();
        int entityCount = 0;
        for (auto e : reg.view<NameTag>()) { (void)e; ++entityCount; }
        CompleteMcp(Sub<McpIoState>().bridge.get(), Sub<McpIoState>().loadReply,
            nlohmann::json{{"sceneName", std::filesystem::path(fullPath).stem().string()},
                           {"path", rel},
                           {"entityCount", entityCount},
                           {"sceneGeneration", m_sceneGeneration}});
        Sub<McpIoState>().loadReply = {};
    }
    return true;
}

// エディタでシーンを開けなかったとき（準備の段で解釈できなかった / Load が false）の後始末。旧 EditorBuild の失敗側と同じ。
void Application::EditorLoadFailed(const std::string& fullPath, const std::string& /*rel*/, const std::string& why)
{
    // 壊れた・空・途中で切れたシーン。黙って空のシーンにして、後の保存で本体を上書きしてしまわない。
    // （オートセーブからの復旧で開けなかったときは、本来のシーンを対象に案内する）
    const std::string failedFor = m_autosaveRestoreTarget.empty() ? fullPath : m_autosaveRestoreTarget;
    m_autosaveRestoreTarget.clear();
    OnSceneLoadFailed(failedFor);

    // MCP open_scene の遅延応答（失敗）。
    if (Sub<McpIoState>().loadReply.client != 0)
    {
        FailMcp(Sub<McpIoState>().bridge.get(), Sub<McpIoState>().loadReply, McpErr::Internal,
                "scene load failed: " + fullPath + " (" + why + ")",
                "壊れた・空のシーンです。空のシーンで上書きしないよう保存を止めました。dx12_call {name:\"scene_backups\", args:{op:\"list\"}} で以前の版を探し、op:\"restore\" で戻せます");
        Sub<McpIoState>().loadReply = {};
    }
}

// フレームで例外が出たときの後始末（Run の catch から）。S6 まで来ていれば新シーンは構築済み＝表示して終える。
// それより前（構築中・準備中）なら取り消す（旧シーンは壊れている可能性があるが、ジョブとホールドは必ず解放する）。
void Application::RecoverSceneLoadAfterException()
{
    if (!Sub<LoadingState>().loadPipe.IsLoading() && !Sub<LoadingState>().sceneLoadJob) return;
    using LS = loading::LoadState;
    if (Sub<LoadingState>().loadPipe.State() == LS::S6_Reveal) { SceneLoadReveal(); return; }
    if (Sub<LoadingState>().loadPipe.State() == LS::S5_Finish && Sub<LoadingState>().sceneLoadJob && Sub<LoadingState>().sceneLoadJob->buildOk)
    {
        m_currentSceneRel = Sub<LoadingState>().loadingSceneRel;
        Sub<LoadingState>().loadPipe.AdvanceTo(LS::S6_Reveal);
        SceneLoadReveal();
        return;
    }
    CancelSceneLoad("フレームの例外");
}

void Application::RenderSceneLoadingOverlay()
{
    if (!Sub<LoadingState>().sceneLoadJob || !SceneBuilding()) return;   // 覆っている間（S1〜S5）だけ。S6 の最初のフレームは新しいシーンを見せる
    const SceneLoadJob& job = *Sub<LoadingState>().sceneLoadJob;

    // ゲームは全画面、エディタは3Dビューポート矩形だけ覆う（パネルは操作できるまま）。
    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImVec2 pos = vp->Pos, size = vp->Size;
    if (!m_isGameMode && m_editorLayer && m_editorLayer->GetViewportSize().x > 1.0f)
    {
        pos  = m_editorLayer->GetViewportPos();
        size = m_editorLayer->GetViewportSize();
    }

    ImGui::SetNextWindowPos(pos);
    ImGui::SetNextWindowSize(size);
    ImGui::SetNextWindowViewport(vp->ID);
    // 不透明: 旧シーン／構築途中の新シーンを隠す役目はこのオーバーレイが持つ。
    // ゲームは純黒（トランジションの暗幕と地続きに見せる）、エディタは進捗 UI の下地。
    ImGui::PushStyleColor(ImGuiCol_WindowBg,
        m_isGameMode ? ImVec4(0.0f, 0.0f, 0.0f, 1.0f) : ImVec4(0.04f, 0.05f, 0.07f, 1.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::Begin("##SceneLoadingOverlay", nullptr,
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings
        | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing);

    // 配布ゲーム(GameRuntime)は目隠しの一枚で終わる。スピナー・進捗%・アセット名・経過秒は
    // どれも開発者向けの情報で、プレイヤーに見せる画面ではない。
    // 目隠しそのものは残す必要がある: ここを素通りさせると、ロード中の旧シーンや
    // 構築途中の新シーンがそのまま見えてしまう。
    // トランジション中は、この黒の上から同じ矩形をトランジション自身が塗る
    // （ApplicationRender.cpp の遷移オーバーレイ。ゲームでは段階ロード中も描く）。
    if (m_isGameMode)
    {
        ImGui::End();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
        return;
    }

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 c(pos.x + size.x * 0.5f, pos.y + size.y * 0.5f);

    // スピナー（プロジェクト読込のオーバーレイと同じ意匠）
    const float r = theme::Px(30.0f);   // DPI
    const int   segs = 28;
    const float t = job.spin * 3.2f;
    for (int i = 0; i < segs; ++i)
    {
        const float a0 = t + static_cast<float>(i) / segs * 6.2831853f;
        const float a1 = t + static_cast<float>(i + 1) / segs * 6.2831853f;
        const ImU32 col = ImGui::ColorConvertFloat4ToU32(
            ImVec4(0.39f, 0.58f, 0.93f, static_cast<float>(i) / segs));
        dl->AddLine(ImVec2(c.x + cosf(a0) * r, c.y + sinf(a0) * r),
                    ImVec2(c.x + cosf(a1) * r, c.y + sinf(a1) * r), col, theme::PxF(5.0f));
    }

    auto centerText = [&](const char* s, float dy, ImU32 col) {
        const ImVec2 ts = ImGui::CalcTextSize(s);
        dl->AddText(ImVec2(c.x - ts.x * 0.5f, c.y + dy), col, s);
    };
    const bool warming = job.next < job.assets.size();
    // 進捗率。%が出せるのは先読みフェーズだけなので、見出しにも同じ値を出す。
    const float frac = job.assets.empty()
                     ? 0.0f
                     : static_cast<float>(job.next) / static_cast<float>(job.assets.size());

    {
        char head[128];
        if (job.needsScan)
            snprintf(head, sizeof(head), "シーンを解析中...");
        else if (warming)
            snprintf(head, sizeof(head), "アセットを読み込み中...  %d%%",
                     static_cast<int>(frac * 100.0f + 0.5f));
        else
            snprintf(head, sizeof(head), "シーンを構築中...");
        centerText(head, r + theme::Px(22.0f), IM_COL32(235, 235, 235, 255));
    }
    centerText(job.rel.c_str(), r + theme::Px(44.0f), IM_COL32(140, 143, 152, 255));

    // 「今なにをしているか」。件数だけだと 1 件に数秒かかる初回 BC 圧縮で
    // 止まって見えるので、処理中のファイル名まで出す。
    if (warming && !job.assets.empty())
    {
        char line[320];
        const std::string& cur = job.current;
        const size_t slash = cur.find_last_of('/');
        const char* base = (slash == std::string::npos) ? cur.c_str() : cur.c_str() + slash + 1;
        snprintf(line, sizeof(line), "%zu / %zu   %s", job.next, job.assets.size(), base);
        centerText(line, r + theme::Px(66.0f), IM_COL32(120, 124, 134, 255));

        // 経過と残り時間の見込み。%が動かない時間が長い（1 枚の BC7 圧縮に数秒かかる）ので、
        // 秒が増えていること自体が「生きている」証拠になる。
        // 残りは「ここまでの平均 × 残件数」の素朴な推定。最初の数件は当てにならないので出さない。
        if (job.warmStarted)
        {
            const f64 elapsed = std::chrono::duration<f64>(
                std::chrono::steady_clock::now() - job.warmStart).count();
            char timeLine[128];
            if (job.next >= 3 && frac > 0.0f)
            {
                const f64 remain = elapsed / static_cast<f64>(job.next)
                                 * static_cast<f64>(job.assets.size() - job.next);
                snprintf(timeLine, sizeof(timeLine), "経過 %.0f 秒 / 残り約 %.0f 秒", elapsed, remain);
            }
            else
            {
                snprintf(timeLine, sizeof(timeLine), "経過 %.0f 秒", elapsed);
            }
            centerText(timeLine, r + theme::Px(88.0f), IM_COL32(120, 124, 134, 255));
        }
    }

    // 進捗バー（アセット先読みの消化率）。件数が分かるのは先読みフェーズだけなので、
    // 構築フェーズでは端から端へ往復するバーにする＝満タンのまま止まって見せない。
    const float barW = (std::min)(size.x * 0.5f, theme::Px(320.0f)), barH = theme::Px(6.0f);
    const float y    = c.y + r + theme::Px(116.0f);   // 経過/残り時間の行(r+88)より下
    const float x0   = c.x - barW * 0.5f;
    dl->AddRectFilled(ImVec2(x0, y), ImVec2(x0 + barW, y + barH),
                      IM_COL32(40, 42, 50, 255), barH * 0.5f);
    if (!job.assets.empty())
    {
        dl->AddRectFilled(ImVec2(x0, y), ImVec2(x0 + barW * frac, y + barH),
                          IM_COL32(76, 141, 255, 255), barH * 0.5f);
    }
    else
    {
        const float segW = barW * 0.3f;
        const float sx   = x0 + (barW - segW) * (0.5f - 0.5f * cosf(job.spin * 3.0f));
        dl->AddRectFilled(ImVec2(sx, y), ImVec2(sx + segW, y + barH),
                          IM_COL32(76, 141, 255, 255), barH * 0.5f);
    }

    ImGui::End();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
}

void Application::EnsureEditorGrid()
{
    // 封印ランタイム(ゲーム)では編集用グリッドは不要。
    if (m_isGameMode)
        return;

    auto& reg = m_scene->GetRegistry();

    // 既に GridPlane を持つエンティティがあれば何もしない（二重生成を防ぐ）。
    auto gridView = reg.view<GridPlane>();
    if (gridView.begin() != gridView.end())
        return;

    // グリッド未配置のシーン（旧データ / Grid 無しテンプレ）に編集用グリッドを追加。
    // SpawnPlane はメッシュ生成に Scene の cmdList を使うので、呼び出し側で有効化済みであること。
    m_scene->SpawnPlane("Grid", {0, 0, 0}, kEditorGridSize, true);
    Logger::Info("EnsureEditorGrid: グリッド未配置のシーンへ編集用グリッドを追加");
}

void Application::LaunchNetTestClient()
{
    // ホスト(自分)の待ち受けポートへ 127.0.0.1 で自動接続する検証用の別ウィンドウを起動する。
    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);

    // ★ホストが待ち受けている実ポートへ繋ぐ（net_setup で port を変えていたら defaultPort ではない）
    const u16 port = (m_editorCtx && m_editorCtx->netTestJoinPort != 0)
                   ? m_editorCtx->netTestJoinPort
                   : (m_networkSystem ? m_networkSystem->Config().defaultPort : u16(7777));
    std::wstring cmd = L"\"" + std::wstring(exe) + L"\" --editor --net-client 127.0.0.1:"
                     + std::to_wstring(port);
    if (!Sub<ProjectState>().projectInfo.rootDir.empty())
    {
        // rootDir は UTF-8。日本語パスでも化けないように wide へ変換してから渡す。
        int n = MultiByteToWideChar(CP_UTF8, 0, Sub<ProjectState>().projectInfo.rootDir.c_str(), -1, nullptr, 0);
        std::wstring wroot(n > 0 ? static_cast<size_t>(n) : 0, L'\0');
        if (n > 0)
        {
            MultiByteToWideChar(CP_UTF8, 0, Sub<ProjectState>().projectInfo.rootDir.c_str(), -1, wroot.data(), n);
            wroot.pop_back();
        }
        cmd += L" --project \"" + wroot + L"\"";
    }
    // ★仮想入力モード / --background の間に子エディタを普通に起こすと、人の画面に新しい窓が出て
    //   フォーカスを取る。同じ静かさで起動させる（子も AI が MCP で触れる前提）。
    if (m_bgOptions.Active())
    {
        cmd += L" --background=";
        for (const char* p = BackgroundModeName(m_bgOptions.mode); *p; ++p) cmd += static_cast<wchar_t>(*p);
        cmd += m_bgOptions.toolWindow ? L",tool" : L",notool";
    }
    else if (vinput::Enabled())
    {
        cmd += L" --virtual-input";
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi))
    {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        Logger::Info("テストクライアントを起動しました (127.0.0.1:{})", port);
    }
    else
    {
        Logger::Warn("テストクライアントの起動に失敗しました (GetLastError={})", GetLastError());
    }
}

void Application::EnterPlayMode()
{
    // ★シーケンサーのエディタ・スクラブが書き換えた値を、Play のスナップショット（SaveToString）より【前】に元へ戻す。
    //   （保存フックでも戻るが、ここで明示的に閉じる = 設計書 §3.4 の復元点 (c)）
    if (m_sequencer) m_sequencer->EditorEnd();
    InvalidateTemporalHistory();   // Editor の絵を Play の履歴に持ち越さない
    Sub<McpIoState>().cameraOverride = false;   // MCP の撮影用カメラ固定はモード遷移で必ず解除する
    m_viewLockCamEntity = entt::null;
    if (m_editorCtx) m_editorCtx->paused = false;   // 一時停止(F1)もモード遷移で必ず解除する
    if (m_editorCtx) { m_editorCtx->playTimeScale = 1.0f; m_editorCtx->playStepRequest = false; m_editorCtx->playSimFrames = 0; m_editorCtx->playSimSec = 0.0; }   // D5: 時間倍率もモード遷移で戻す
    m_gameClock.SetTimeScale(1.0f); m_gameClock.ConsumeStep();

    // カメラ設置チェック
    {
        auto& reg = m_scene->GetRegistry();
        auto camCheck = reg.view<const CameraComponent>();
        if (camCheck.empty())
        {
            // ★配布したゲームではここで詰む。ゲームモードは起動時に一度だけ
            //   m_modeChangeRequested を立てて消費するので**再試行しない**うえ、
            //   errorMessage を出す ToolbarPanel はエディタでしか描かれない。
            //   結果「Play へ入れず Editor モードのまま、フリーカメラの絵だけが出続ける」
            //   ＝ゲームが無言で動かない。理由を必ず見せてから終了する。
            Logger::Error("Play を中止しました: アクティブな CameraComponent がありません");
            if (m_isGameMode)
            {
                MessageBoxW(nullptr,
                            L"開始シーンに Camera がありません。\n"
                            L"エディタでシーンに Camera を追加してからビルドし直してください。",
                            L"起動できません", MB_OK | MB_ICONERROR);
                m_isRunning = false;   // 動かないウィンドウを残さない
                return;
            }
            m_editorCtx->errorMessage = "Play できません: シーンに Camera が配置されていません。\nヒエラルキーの右クリック → Camera で追加してください。";
            m_editorCtx->errorFlash = 1.0f;
            return;
        }
    }

    // AI のトランザクションが開いていたら確定扱いで閉じる（Stop で MCP のトランザクションは閉じるので、
    // 開いたまま Play に入っても rollback できない。MCP の play は開いている間は断っている）。
    McpUndoAutoClose("play");

    // GPU を待機してコマンドリスト状態を安全にする
    m_commandQueue->WaitIdle();

    // カメラ状態保存
    m_cameraSnapshot.position = m_camera->GetPosition();
    m_cameraSnapshot.yaw = m_camera->GetYaw();
    m_cameraSnapshot.pitch = m_camera->GetPitch();
    m_cameraSnapshot.moveSpeed        = m_camera->GetMoveSpeed();
    m_cameraSnapshot.mouseSensitivity = m_camera->GetMouseSensitivity();

    // Lua が触る前のエディタ状態を Stop 時の完全復元用に保存
    // W05-11: Stop で Undo 履歴を残すため、各エンティティの entt id（"_eid"）・選択の GUID・Undo の位置を控える。
    //   ★SaveToString が GUID を未付与のエンティティへ振るので、選択の GUID はその後に読む。
    m_playSceneJson = SceneSerializer::SnapshotScene(*m_scene, PathResolver::AssetsDir(), /*writeEntityIds=*/true);   // §6.4: 型付きバイナリ（中身は SnapshotAsJson で JSON に戻せる）
    m_editorCtx->playUndoSeq   = m_editorCtx->undoSystem.PushSeq();
    m_editorCtx->playHumanSeq  = m_editorCtx->undoSystem.LastHumanEditSeq();
    m_editorCtx->playSelectionGuids.clear();
    for (entt::entity se : m_editorCtx->selectedEntities)
    {
        if (!m_scene->GetRegistry().valid(se)) continue;
        if (const auto* g = m_scene->GetRegistry().try_get<EntityGuid>(se); g && g->value != 0)
            m_editorCtx->playSelectionGuids.push_back(g->value);
    }
    // RQ-B4: Play の開始。SaveToString が GUID を振り終えた後＝エンティティの集合が固まった所で通知する（A3 の GuidIndex の作り直し）。
    AppAccess::OnSceneEntitiesRebuilt(*this);
    AppAccess::PlayKeepOnPlayStart(*this);   // E1: Play 中の人の編集の記録を空から始める

    // ★「isActive なカメラが無ければ先頭を有効化」はこのスナップショットより**後**に置く。
    //   前に置くと自動有効化が JSON に焼き付き、全カメラを非アクティブにしてあるシーンで
    //   Play を押しただけで Stop 後もそのカメラが有効なまま残る（未保存フラグも立たない）。
    {
        auto& reg = m_scene->GetRegistry();
        auto camCheck = reg.view<const CameraComponent>();
        bool hasActive = false;
        for (auto [e, cam] : camCheck.each())
            if (cam.isActive) { hasActive = true; break; }
        if (!hasActive && camCheck.begin() != camCheck.end())
        {
            auto first = *camCheck.begin();
            reg.get<CameraComponent>(first).isActive = true;
            Logger::Info("Auto-activated first CameraComponent for play mode");
        }
    }

    // ★saveNum のストアは Play をまたいで残っていた（シーンまたぎの受け渡しが目的で
    //   Shutdown では消さない設計）。Play を押し直したら初期状態から始まるべきなので
    //   ここで消す（ランタイムのシーン切替から呼ばれる OnPlayStart に入れてはいけない）。
    if (m_scriptEngine) m_scriptEngine->ClearBlackboard();

    // シーンパスも退避（Play 中の loadScene/goToScene が書き換えるため。Stop で復元）
    m_playScenePathSnapshot = m_editorCtx->currentScenePath;
    m_playSceneRelSnapshot  = m_currentSceneRel;

    // ゲーム用カメラ: アクティブな CameraComponent をグローバル Camera に同期
    SyncActiveCameraToGlobal();

    // OnPlayStart 直後に Lua が変えた値を打ち消すため、
    // Transform / RigidBody / Light / Material PBR を覚えておく
    m_editorSnapshots.clear();
    {
        auto& reg = m_scene->GetRegistry();
        auto view = reg.view<NameTag, Transform>();
        for (auto [entity, name, transform] : view.each())
        {
            EntitySnapshot snap;
            snap.position      = transform.position;
            snap.rotation      = transform.rotation;
            snap.scale         = transform.scale;
            snap.quaternion    = transform.quaternion;
            snap.useQuaternion = transform.useQuaternion;

            snap.hasRigidBody = reg.all_of<RigidBody>(entity);
            if (snap.hasRigidBody)
                snap.rigidBodyData = reg.get<RigidBody>(entity);

            snap.hasPointLight = reg.all_of<PointLight>(entity);
            if (snap.hasPointLight)
                snap.pointLightData = reg.get<PointLight>(entity);

            snap.hasDirectionalLight = reg.all_of<DirectionalLight>(entity);
            if (snap.hasDirectionalLight)
                snap.directionalLightData = reg.get<DirectionalLight>(entity);

            snap.hasSpotLight = reg.all_of<SpotLight>(entity);
            if (snap.hasSpotLight)
                snap.spotLightData = reg.get<SpotLight>(entity);

            snap.hasMeshRenderer = reg.all_of<MeshRenderer>(entity);
            if (snap.hasMeshRenderer)
            {
                const auto& mr = reg.get<MeshRenderer>(entity);
                snap.materialMetallicOverride  = mr.overrideMetallic;
                snap.materialRoughnessOverride = mr.overrideRoughness;
                snap.alphaModeOverride   = mr.alphaModeOverride;
                snap.alphaCutoffOverride = mr.alphaCutoffOverride;
                snap.alphaOpacity        = mr.opacity;
                snap.emissiveColorOverride     = mr.overrideEmissiveColor;
                snap.emissiveIntensityOverride = mr.overrideEmissiveIntensity;
                snap.aoStrengthOverride        = mr.overrideAoStrength;
                snap.shadingOverride           = mr.overrideShading;
            }

            m_editorSnapshots[name.name] = snap;
        }
    }

    m_inputSystem->SetMouseCapture(false);

    // スクリプトエンジン初期化（エンティティにアタッチされた LuaScript 用）
    // ※ 以前ここには「グローバルな game.lua の OnStart は呼ばない」とあったが、
    //   docs/API_REFERENCE.md は OnStart / OnUpdate の両方をライフサイクルとして書いており、
    //   実際 CallOnStart の呼び出し元は 1 つも無かった＝ドキュメント側が正しく実装が欠けていた。
    //   Play 開始はゲームプレイの開始なので、ここで呼ぶ（下の LoadGameScript(true)）。
    m_scriptEngine->Shutdown();
    m_scriptEngine->Initialize(m_scene.get(), m_inputSystem.get(),
                               m_camera.get(), m_audioSystem.get(),
                               m_physicsSystem.get(), PathResolver::AssetsDir());
    WireScriptCallbacks();

    // 順序: Initialize → WireScriptCallbacks → BeginPlay → LoadGameScript(OnStart) → OnPlayStart。
    // BeginPlay が前 Play の購読（m_eventBus）・タイマー・AI を完全消去する。以前はここで LoadGameScript の
    // **後**に Clear していたので、game.lua の OnStart で張った購読が消えていた（P-01）。
    m_scriptEngine->BeginPlay();
    LoadGameScript(/*callOnStart=*/true);
    // playOnStart のクリップ/シートを頭出し。events:on の登録より前だと発火を取りこぼすので、
    // Lua の OnPlayStart より**後**に置く（最初の実評価は次フレームの Update）。
    m_scriptEngine->OnPlayStart();
    // プレイセッション記録を開始（Play を押した時点で自動。開始用ツールは要らない）。
    // OnPlayStart の後＝ここまでに出た Lua のロードエラーもログ経由で記録に載る。
    Sub<PlayState>().session.Start(m_gameClock.GetTotalTime());
    AppAccess::PlaylogBegin(*this);   // プレイ記録（.uno/playlogs）。設定が OFF / 配布ゲームなら何もしない
    if (m_uiAnimRuntime) m_uiAnimRuntime->OnPlayStart(m_scene->GetRegistry());
    if (m_particleSystem) { m_particleSystem->Clear(); m_detStepPrimed = false; }  // Play 開始時に粒子をリセット
    if (m_gpuParticles) m_gpuParticles->Clear();

    // マルチプレイ ローカルテストループ(フェーズ⑨): ツールバーのPlayドロップダウンで
    // 選んだロールに従い、Luaを書かずに net:host()/net:join() 相当を自動実行する。
    // m_eventBus.Clear() より後なので、net.hostStarted/net.connected イベントは
    // OnStart() 内の events:on 登録に間に合う(Post→Flushはフレーム末)。
    if (m_networkSystem && m_editorCtx->netTestRole != NetTestRole::Offline)
    {
        std::string netErr;
        if (m_editorCtx->netTestRole == NetTestRole::Host)
        {
            // ★netTestJoinPort はクライアント分岐だけが見ていて、ホストは defaultPort 固定だった。
            //   `dx12_net_setup(role="host", port=9000)` は {"port":9000} を返して成功するのに
            //   実際は 7777 で待ち受ける＝**別マシンから繋がらないのにログも出ない**。
            const u16 hostPort = m_editorCtx->netTestJoinPort != 0
                               ? m_editorCtx->netTestJoinPort
                               : m_networkSystem->Config().defaultPort;
            if (!m_networkSystem->Host(hostPort, m_networkSystem->Config().maxPlayers, netErr))
                Logger::Warn("テストロール: ホスト開始に失敗しました: {}", netErr);
        }
        else if (m_editorCtx->netTestRole == NetTestRole::Client)
        {
            const u16 port = m_editorCtx->netTestJoinPort != 0
                           ? m_editorCtx->netTestJoinPort           // --net-client ip:port の明示指定
                           : m_networkSystem->Config().defaultPort;
            if (!m_networkSystem->Join(m_editorCtx->netTestJoinAddress, port, netErr))
                Logger::Warn("テストロール: 接続開始に失敗しました: {}", netErr);
        }
    }

    // エディタのスナップショットで上書き（Luaが勝手に変えた状態をエディタの状態に戻す）
    {
        auto& reg = m_scene->GetRegistry();
        auto view = reg.view<NameTag, Transform>();
        for (auto [entity, name, transform] : view.each())
        {
            auto it = m_editorSnapshots.find(name.name);
            if (it == m_editorSnapshots.end()) continue;
            const auto& snap = it->second;

            // Transform 復元
            transform.position      = snap.position;
            transform.rotation      = snap.rotation;
            transform.scale         = snap.scale;
            transform.quaternion    = snap.quaternion;
            transform.useQuaternion = snap.useQuaternion;

            // Physics: エディタで外してたら Lua が付けたものを削除
            if (!snap.hasRigidBody)
            {
                reg.remove<RigidBody>(entity);
                reg.remove<ConvexHullCollider>(entity);
                reg.remove<MeshCollider>(entity);
                reg.remove<BoxCollider>(entity);
                reg.remove<SphereCollider>(entity);
                reg.remove<CapsuleCollider>(entity);
            }
            else
            {
                // エディタのパラメータで上書き（Luaのデフォルト値ではなくエディタの設定値を使う）
                auto rb = snap.rigidBodyData;
                rb.bodyId = kInvalidBodyId;
                reg.emplace_or_replace<RigidBody>(entity, rb);
            }

            // Lighting: エディタで設定したライトを Play 初期化後も維持する。
            // LuaScript の OnStart が同じエンティティへ既定ライト値を入れても、配置値を優先する。
            if (snap.hasPointLight)
                reg.emplace_or_replace<PointLight>(entity, snap.pointLightData);
            else
                reg.remove<PointLight>(entity);

            if (snap.hasDirectionalLight)
            {
                auto dl = snap.directionalLightData;
                dl._prevRot = transform.rotation;
                dl._prevRotInit = true;
                reg.emplace_or_replace<DirectionalLight>(entity, dl);
            }
            else
            {
                reg.remove<DirectionalLight>(entity);
            }

            if (snap.hasSpotLight)
            {
                auto sl = snap.spotLightData;
                sl._prevRot = transform.rotation;
                sl._prevRotInit = true;
                reg.emplace_or_replace<SpotLight>(entity, sl);
            }
            else
            {
                reg.remove<SpotLight>(entity);
            }

            // Material PBR 復元（エディタで持っていた override 状態をそのまま戻す）。
            // Material を持たないプリミティブ床へ有効 override を捏造すると metallic=1 になり、
            // 床だけ拡散光が消えて暗くなるので、-1(=Material/既定値を使う) も保持する。
            if (snap.hasMeshRenderer && reg.all_of<MeshRenderer>(entity))
            {
                auto& mr = reg.get<MeshRenderer>(entity);
                mr.overrideMetallic  = snap.materialMetallicOverride;
                mr.alphaModeOverride   = snap.alphaModeOverride;
                mr.alphaCutoffOverride = snap.alphaCutoffOverride;
                mr.opacity             = snap.alphaOpacity;
                mr.overrideEmissiveColor     = snap.emissiveColorOverride;
                mr.overrideEmissiveIntensity = snap.emissiveIntensityOverride;
                mr.overrideAoStrength        = snap.aoStrengthOverride;
                mr.overrideShading           = snap.shadingOverride;
                mr.overrideRoughness = snap.materialRoughnessOverride;
            }
        }
    }

    AppAccess::PlaylogApplyStartOverride(*this);   // プレイ記録パネルの「この位置からテストプレイ」（無ければ何もしない）

    // 物理のタイムステップ蓄積をリセット
    m_physicsSystem->ResetAccumulator();

    // 全 RigidBody を物理エンジンに登録（エディタで復元した状態で）
    {
        auto& reg = m_scene->GetRegistry();
        auto view = reg.view<RigidBody>();
        for (auto [entity, rb] : view.each())
        {
            if (rb.bodyId != kInvalidBodyId)
                m_physicsSystem->UnregisterBody(reg, entity);
            m_physicsSystem->RegisterBody(reg, entity);
        }
    }

    // 全 CharacterController を CharacterVirtual として生成
    {
        auto& reg = m_scene->GetRegistry();
        for (auto [entity, cc] : reg.view<CharacterController>().each())
        {
            if (cc._registered) m_physicsSystem->UnregisterCharacter(reg, entity);
            m_physicsSystem->RegisterCharacter(reg, entity);
        }
    }

    // ホットリロード用タイムスタンプ更新（エディタ）
    {
        std::string scriptPath = PathResolver::GameLuaPath();
        if (std::filesystem::exists(scriptPath))
            m_scriptLastWriteTime = std::filesystem::last_write_time(scriptPath);
    }

    m_engineMode = EngineMode::Playing;
    Logger::Info("Entered PLAY mode");
    // W2-BD-B6b: エディタの Play 開始の 1 音（A 群＝控えめでも鳴る）。配布ゲームでは鳴らさない。カメラ無しで中止した経路では鳴らない。
    if (!m_isGameMode) ui::sfx::Play(ui::sfx::Cue::PlayStart);
}

void Application::EnterEditorMode()
{
    DX_ASSERT(!m_playSceneJson.empty(),
              "EnterEditorMode requires a prior EnterPlayMode snapshot");
    // W2-BD-B6b: エディタの Play 停止の 1 音（Play 中からの Stop だけ。ゲームモードでは鳴らさない）。
    if (!m_isGameMode && m_engineMode == EngineMode::Playing) ui::sfx::Play(ui::sfx::Cue::PlayStop);

    InvalidateTemporalHistory();   // Play の絵を Editor の履歴に持ち越さない
    AppAccess::PlayKeepBeforeRestore(*this);   // E1: 復元の前に、Stop 直前の値で「残す候補」を集める
    Sub<McpIoState>().cameraOverride = false;   // MCP の撮影用カメラ固定はモード遷移で必ず解除する
    m_viewLockCamEntity = entt::null;
    if (m_editorCtx) m_editorCtx->paused = false;   // 一時停止(F1)もモード遷移で必ず解除する
    if (m_editorCtx) { m_editorCtx->playTimeScale = 1.0f; m_editorCtx->playStepRequest = false; }   // D5
    m_gameClock.SetTimeScale(1.0f); m_gameClock.ConsumeStep();

    m_commandQueue->WaitIdle();

    // Play 中に Lua が書いた物理ハードウェアの出力（LED・振動・ペルチェ）を安全値へ戻す。
    // ★Play を止めた後も光りっぱなし / 熱いままにならないように（ファーム側の心拍切れだけに頼らない）。
    if (m_hardware) m_hardware->ResetOutputs();

    // Play 中に鳴っていた SE（空間含む）と BGM を停止（Stop で鳴り続けるのを防ぐ）
    if (m_audioSystem)
    {
        m_audioSystem->StopAllSFX();
        m_audioSystem->StopBGM();
        // ★Lua の setListener による上書きを解除する。呼んでいたのはランタイムの
        //   loadScene 経路だけだったので、`setListener` を使うステージを Play → Stop すると
        //   **次の Play でも前セッションの座標にリスナーが固定**されたままだった
        //   （タイトルや別ステージの空間 SE が全部そこ基準で定位する）。
        m_audioSystem->ClearListenerOverride();
        // ゲームが設定したミックス（リバーブ域・既定の響き・スナップショット）も初期状態へ戻す。
        // 戻さないと、洞窟の中で Stop したエディタでプレビュー再生した音まで響き続ける。
        m_audioSystem->ResetMixForStop();
    }

    // ★パッドの振動も止める。`padVibrate(1,1)`（seconds 省略＝手動で止めるまで鳴り続ける形）の
    //   最中に Stop すると、エディタに戻ってもコントローラーが震えたままで、止める UI が無い。
    //   音・粒子・ネットワークは全部ここで畳んでいるのに、振動だけ抜けていた。
    if (m_inputSystem)
        for (int pad = 0; pad < 4; ++pad) m_inputSystem->SetPadVibration(pad, 0.0f, 0.0f);

    // ★Play 中の粒子・トレイルも消す。Clear は Play 開始側にしか無かった。
    //   Application::Update はエディタ中も粒子シムを回すので、爆発の途中で Stop すると
    //   寿命ぶん（fx:burst{life=8} なら 8 秒）エディタのビューポートで飛び続ける。
    //   トレイルはもっと悪い: ParticleSystem::m_trails のキーが u64(entt::entity) で、
    //   Stop はレジストリを作り直す＝id が再利用されるため、**新しいエンティティが
    //   前のエンティティの軌跡を相続して**、離れた 2 点間にリボンが張られる。
    if (m_particleSystem) { m_particleSystem->Clear(); m_detStepPrimed = false; }
    if (m_gpuParticles)   m_gpuParticles->Clear();

    // Play 中に張ったネットワーク接続を Stop で確実に切る（次の Play に持ち越さない）。
    if (m_networkSystem) m_networkSystem->Disconnect();

    // OnPlayStop は ScriptEngine::Shutdown より前に呼ぶ（Shutdown で Lua state が消える）
    if (m_engineMode == EngineMode::Playing)
        m_scriptEngine->OnPlayStop();
    // 記録を閉じる（中身は次の Play まで残す＝遊び終えてから MCP で取りに来られる）。
    Sub<PlayState>().session.Stop(m_gameClock.GetTotalTime());
    AppAccess::PlaylogEnd(*this, "stop");   // プレイ記録を閉じる（台帳へ合流・保持の上限）

    // EventBus には Play 中に登録された Lua ハンドラのラムダが残っている。
    // 物理を Shutdown→Initialize で作り直す前に購読を消し、物理側の EventBus 参照も外す。
    // こうしておくと Initialize と ScriptEngine::Shutdown の間に万一 Flush が走っても
    // 半壊状態の古いハンドラが発火しない（呼び順が将来変わっても安全）。
    m_eventBus.Clear();
    m_physicsSystem->SetEventBus(nullptr);

    // retained UI の保留クリック/ボタン状態を破棄（次の Play へ持ち越さない）
    if (m_uiSystem)
        m_uiSystem->ResetRuntimeState(m_scene->GetRegistry());
    if (m_uiAnimRuntime)
        m_uiAnimRuntime->OnPlayStop(m_scene->GetRegistry());

    m_physicsSystem->UnregisterAllBodies(m_scene->GetRegistry());
    m_physicsSystem->UnregisterAllCharacters(m_scene->GetRegistry());
    m_physicsSystem->Shutdown();
    m_physicsSystem->Initialize();
    // 新しい物理システムに同じ EventBus を再注入（接触イベントの配信先を復帰）。
    m_physicsSystem->SetEventBus(&m_eventBus);

    m_inputSystem->SetMouseCapture(false);

    m_camera->SetPosition(m_cameraSnapshot.position);
    m_camera->SetYaw(m_cameraSnapshot.yaw);
    m_camera->SetPitch(m_cameraSnapshot.pitch);
    // ゲームが camera:setMoveSpeed / setMouseSensitivity を触っていた場合に備えて戻す
    // （エディタのフライカメラとツールバーの「カメラ速度」が同じ値を読むため）。
    m_camera->SetMoveSpeed(m_cameraSnapshot.moveSpeed);
    m_camera->SetMouseSensitivity(m_cameraSnapshot.mouseSensitivity);

    // ★Play 中に始まった段階ロード（Lua の loadScene）が生き残ると、Stop で復元した
    //   直後のシーンを数フレーム後に丸ごと差し替える＝編集内容が無言で消える。
    //   UpdateSceneLoadJob はモードを見ずに毎フレーム進むので、ここで捨てる。
    //   状態機械ごと取り消す（保留の要求・待ちの Prepare も捨てる。m_currentSceneRel は下の Play 前の値への復元が確定させる）。
    if (Sub<LoadingState>().sceneLoadJob || Sub<LoadingState>().loadPipe.IsLoading() || Sub<LoadingState>().loadPipe.HasPending())
        CancelSceneLoad("Stop: 進行中のランタイムシーン読み込みを破棄");
    // 非同期先読み（Lua の preloadSceneAsync）も同じ理由で捨てる。
    // 切替はしないので編集内容は壊さないが、Stop 後もエディタの裏で予算を食い続ける。
    CancelScenePreloadJob();

    // ★環境マップ / IBL はシーン JSON の復元では戻らない（ベイク結果は
    //   m_loadedSkyboxPath でキャッシュされ、m_skyboxDirty 経由でしか焼き直さない）。
    //   ランタイムのシーン切替をしたあと Stop すると、空と環境光だけが切替先のまま残り、
    //   「明るさは合っているのに背景と色味だけ違う」という気づきにくい形になる。
    RequestSkyboxSync();   // パスは消さない（旧シーンと同じ環境なら何もしない / 別なら焼き済みのセットへ切り替え）

    // 選択は復元後に GUID から張り直す（W05-11）。ここでは一旦外す（古い entity を指したままにしない）。
    m_editorCtx->ClearSelection();

    // Play 中のランタイムシーン切替で汚れたシーンパスを Play 開始時点に戻す。
    // これをしないとパス無し save_scene / Ctrl+S / エディタ終了時の自動保存が
    // 別シーン(タイトル等)を上書きする。下のディスク再読込フォールバックも復元後のパスで行う。
    // ★以前は `if (!m_playScenePathSnapshot.empty())` で囲っていた。Play 開始時が
    //   未保存の新規シーン（パス空）だと復元自体を飛ばすので、Lua の loadScene で
    //   移った先のパスが残り、以後の Ctrl+S / 自動保存が**そのシーンを上書きする**。
    //   このコメントが防ごうとした事故が、まさにこの経路だけ通っていた。無条件に戻す。
    m_editorCtx->currentScenePath = m_playScenePathSnapshot;
    m_currentSceneRel             = m_playSceneRelSnapshot;
    m_playScenePathSnapshot.clear();
    m_playSceneRelSnapshot.clear();

    bool idsPreserved = false;       // W05-11: 全エンティティが Play 前と同じ id で戻ったか
    bool usedDiskFallback = false;
    // JSON スナップショットからシーン全体を完全復元
    {
        auto* cmdList = m_frameResources->BeginFrame(*m_commandQueue);

        // Scene::Spawn は内部で m_cmdList を使うので最新の cmdList で更新する
        m_scene->Initialize(m_resourceManager.get(), m_graphicsDevice.get(),
                            m_srvHeap.get(), cmdList);

        // スナップショットからシーンを完全復元する。失敗(空/破損 JSON、復元中の例外)すると
        // ApplySceneJson が scene.Clear() 後に中断してシーンが空になる(= Stop 後に list_entities が
        // count:0 になる原因)。失敗を握りつぶさず、ディスク上の現在シーンから読み直してフォールバックする
        // (ユーザが手動で open_scene し直して復旧していた動作を自動化)。
        // ★焼いたナビメッシュは JSON スナップショットに載らない（実体は .nav サイドカー）。
        //   復元は Scene::Clear() を通るので、退避しておかないと Play → Stop するだけで
        //   焼いた結果が消える（利用者から見ると「再生したらナビメッシュが無くなった」）。
        nav::NavMesh savedNav = std::move(m_scene->GetNavMesh());

        // Undo コマンドはランタイム所有のハンドル（Mesh* / 物理ボディ ID など）を持たない（UndoValueTraits）ので、
        // Scene::Clear() で Mesh が解放されても、id を保ったまま Undo 履歴を残して安全。

        bool restored = false;
        SceneSerializer::SceneLoadOptions loadOpts;
        loadOpts.preserveEntityIds = true;   // W05-11: Undo の履歴が握っている entt id をそのまま復元する
        try {
            restored = SceneSerializer::LoadFromString(*m_scene, m_playSceneJson, PathResolver::AssetsDir(), &loadOpts);
        } catch (const std::exception& ex) {
            Logger::Error("EnterEditorMode: スナップショット復元で例外が発生: {}", ex.what());
        }
        if (!restored && !m_editorCtx->currentScenePath.empty()) {
            usedDiskFallback = true;
            Logger::Error("EnterEditorMode: スナップショット復元に失敗。ディスクから再読込します: {}",
                          ToAssetRel(m_editorCtx->currentScenePath));
            try {
                restored = SceneSerializer::Load(*m_scene, m_editorCtx->currentScenePath,
                                                 PathResolver::AssetsDir());
            } catch (const std::exception& ex) {
                Logger::Error("EnterEditorMode: ディスクからの再読込にも失敗: {}", ex.what());
            }
        }
        // ディスクからの再読込（id は新規）に落ちた場合も、id が一致しなかった場合も、Undo 履歴は使えない。
        idsPreserved = restored && loadOpts.idsPreserved && !usedDiskFallback;
        if (!restored)
            Logger::Error("EnterEditorMode: Stop 後のシーンが空です（有効なスナップショットもディスクのシーンもありません）");

        // 退避しておいたナビメッシュを戻す。ディスクから読み直した経路では隣の .nav が
        // 既に読まれているので、そちら（ファイルの内容）を優先して上書きしない。
        if (m_scene->GetNavMesh().Empty() && !savedNav.Empty())
            m_scene->GetNavMesh() = std::move(savedNav);

        // Undo 履歴の整理は Lua 状態を壊す前に済ませる（Play 中に積まれたエントリが sol の環境などを
        // 握ったまま lua_State が先に消えると、後始末が死んだ状態を触る。防御のための順序）。
        // W2-A3: Undo のコマンドは guid（EntityRef）でエンティティを引くので、id が変わっても履歴は使える。
        //   常に Play 中に積まれた分だけ捨てる（以前は id を保てなかったときに Clear していた）。
        //   復元で作り直したエンティティの索引（guid → entt）をここで作り直してから履歴を整理する。
        McpUndoAutoClose("play");
        AppAccess::OnStopRestoreUndo(*this, idsPreserved);   // 索引の作り直しと履歴の整理（A3 の区画。本体は ApplicationMcpLaneA.cpp）

        m_scriptEngine->Shutdown();
        m_scriptEngine->Initialize(m_scene.get(), m_inputSystem.get(),
                                   m_camera.get(), m_audioSystem.get(),
                                   m_physicsSystem.get(), PathResolver::AssetsDir());
        WireScriptCallbacks();

        ThrowIfFailed(cmdList->Close());
        m_commandQueue->ExecuteCommandList(cmdList);
        m_commandQueue->WaitIdle();
        m_resourceManager->FinishUploads();
        m_frameResources->EndFrame(*m_commandQueue);
    }

    // 古い JSON で誤復元しないよう、消費後はクリアする
    m_playSceneJson.clear();
    m_playSceneJson.shrink_to_fit();

    // シーン再構築でエンティティ ID が変わり Undo スタックの参照が無効になるためクリア
    // W05-11: id が保たれたなら Undo 履歴を残し、Play 中に積まれた分だけ捨てる。選択は GUID から張り直す。
    //   保てなかった（id の衝突・ディスクからの再読込）ときだけ従来どおり履歴を消す。
    //   注意: Play 中に 1 件でも Push されると redo 側は消える（Play 前の redo は Stop 後に戻らない）。
    // （Undo 履歴の整理は m_scriptEngine->Shutdown() の前に済ませてある）
    // 選択は GUID から張り直す（id が保てた場合も保てなかった場合も同じ。後者でも選択は失わない）。
    m_editorCtx->ClearSelection();
    for (uint64_t g : m_editorCtx->playSelectionGuids)
    {
        const entt::entity ne = FindEntityByGuid(m_scene->GetRegistry(), g);
        if (ne != entt::null) m_editorCtx->AddToSelection(ne);
    }
    m_editorCtx->playSelectionGuids.clear();

    // Stop はシーンを作り直す（W05-11 以降、エディタの Undo 用の id は保つが、MCP が握る id は別契約）。
    // open_scene/new_scene と同様に世代を進めて MCP の古い id を無効化する(これが無いと Stop 後に古い id が別 entity に化けて
    // "invalid entity id" や誤動作になる)。dx12_stop の応答に新しい sceneGeneration が乗る。
    ++m_sceneGeneration;

    // Play 中に CameraComponent の FOV を採用してた可能性があるためエディタ用に戻す
    m_camera->SetPerspective(DirectX::XM_PIDIV4, vp::kTargetAspect, 0.1f, 1000.0f);   // 目標比（毎フレームの PrepareFrame が表示矩形の比で上書きする）

    m_inputSystem->SetMouseCapture(false);
    m_engineMode = EngineMode::Editor;
    AppAccess::PlayKeepAfterRestore(*this);   // E1: 復元後の値を before に入れ、設定に従って残す / 捨てる / 聞く
    Logger::Info("Entered EDITOR mode");
}

void Application::LoadGameScript(bool callOnStart)
{
    // ゲームモードでは game.lua はディスクに無く game.pak 内に在る（exists() は false）。
    // LoadScript は VFS 経由で pak から読むので、InGameMode 時は存在チェックを迂回する。
    // ※ ScriptEngine を作り直すたび（EnterPlayMode / シーン切替 / プロジェクト読込）に
    //   グローバル OnUpdate も作り直されるので、その都度ここを呼ぶ必要がある。
    // ★ゲームモードでも存在確認する。以前は InGameMode なら無条件に LoadScript を
    //   呼んでいたので、グローバル game.lua を持たないプロジェクト（持つかどうかは任意）では
    //   **配布物のログに毎回「Luaエラー（スクリプト読み込み）」が出ていた**。
    //   無いだけならエラーではないし、本物のエラーが埋もれる。
    //   GameLuaPath() は vfs 対応済みなので、同じ判定で両モードを見られる。
    std::string scriptPath = PathResolver::GameLuaPath();
    if (dx12e::vfs::ExistsAbs(scriptPath) || std::filesystem::exists(scriptPath))
    {
        m_scriptEngine->LoadScript(scriptPath);
        // ★OnStart はここでしか呼ばれない。以前は ScriptEngine::CallOnStart の呼び出し元が
        //   **リポジトリ全体で 0 件**で、OnUpdate だけが配線されていた。
        //   docs/API_REFERENCE.md は両方あると書いているので、
        //   「ファイルは明らかに読めていて OnUpdate は毎フレーム動くのに OnStart だけ死んでいる」
        //   という一番たちの悪い形になっていた（初期化・BGM 開始・キー割り当てが全部無言で消える）。
        if (callOnStart) m_scriptEngine->CallOnStart();
    }
    else if (!m_isGameMode && m_showLauncher)
    {
        // 起動直後（ランチャー表示中）はプロジェクトがまだ開かれていない。ここで見ているのはエンジン側の既定の場所で、
        // プロジェクトの <root>/scripts/game.lua ではない。プロジェクトを開くと BeginProjectLoad が読み直すので、
        // 見つからなくても警告にしない（W1-A16 / R1-10）。
        Logger::Info("グローバル game.lua は未読み込み（プロジェクトを開くと <project>/scripts/game.lua を読みます）");
    }
    else
    {
        // 任意のファイルなので、無いのは警告ではなく情報。プロジェクトの場所（SetProjectRoot 後は <root>/scripts/）を示す。
        Logger::Info("グローバル game.lua はありません（任意）: {}", scriptPath);
    }
}

// エンジン診断が検査前に現在のシーンを退避するための保存先。assets 配下に置くのは、
// シーンJSON がアセットを assets 相対で参照するため（外に出すと復元時に解決できない）。
std::string Application::SaveSceneSnapshot()
{
    if (!m_scene || !m_editorCtx)
        return {};

    const std::string assetsDir = PathResolver::AssetsDir();
    const std::string path      = assetsDir + "scenes/.diagnostics_snapshot.json";
    std::error_code ec;
    std::filesystem::create_directories(assetsDir + "scenes", ec);
    if (!SceneSerializer::Save(*m_scene, path, assetsDir))
    {
        Logger::Warn("診断: シーンの退避に失敗しました: {}", path);
        return {};
    }
    return path;
}

void Application::RequestSceneRestore(const std::string& path)
{
    // ★同じ「波括弧の無い if」がここにもあった。skipConfirm は無条件に立っていたので、
    //   path が空（退避に失敗した等）でも次のシーン読み込みが未保存確認を飛ばす＝
    //   編集内容を聞かずに捨てうる。
    if (m_editorCtx && !path.empty())
    {
        m_editorCtx->pendingLoadPath        = path;   // フレーム境界で SceneSerializer::Load される
        m_editorCtx->pendingLoadSkipConfirm = true;   // 診断のシーン復元。人間の操作ではないので聞かない
    }
}



} // namespace dx12e
