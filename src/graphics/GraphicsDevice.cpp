#include "GraphicsDevice.h"

#include "DeviceCaps.h"

#include "core/Assert.h"
#include "core/Logger.h"
#include "core/PathResolver.h"
#include "core/vfs/PakFormat.h"   // vfs::kPakFileNameW（ヘッダオンリー）
#include "core/Window.h"
#include "graphics/AgilityRuntime.h"
#include "core/SplashInfoText.h"   // splash::FormatDriverVersion（ドライバ版の表示。ヘッダオンリー）
#include "graphics/GpuRequirements.h"
#include "graphics/DredReport.h"
#include "graphics/UploadRing.h"
#include "graphics/VramBudget.h"

#include <filesystem>

using Microsoft::WRL::ComPtr;

namespace dx12e
{

namespace
{
// 決まった終了コード（Agility のランタイムが無くデバイスを作れなかった）。AgilityMissingRedist が見る。
constexpr UINT kExitMissingAgility = 0x2A;

// <exeDir>\D3D12\D3D12Core.dll が無く、in-box のランタイムが lock の SDK 未満でデバイスを作れなかった。
// GameRuntime（game.unopak が exe の隣にある配布ゲーム）は利用者向けのメッセージを出す。エディタはログだけ。
[[noreturn]] void FailMissingAgility(HRESULT hr)
{
    Logger::Error("D3D12 runtime: D3D12/D3D12Core.dll が <exe>/D3D12/ に無く、デバイスを作れません（0x{:08X}）。"
                  "再インストールしてください。", static_cast<unsigned>(hr));
    Logger::Shutdown();
    wchar_t exe[MAX_PATH * 4] = {};
    const DWORD n = ::GetModuleFileNameW(nullptr, exe, static_cast<DWORD>(std::size(exe)));
    const std::filesystem::path pak = std::filesystem::path(std::wstring(exe, n)).parent_path() / dx12e::vfs::kPakFileNameW;
    std::error_code ec;
    if (std::filesystem::exists(pak, ec))
    {
        ::MessageBoxW(nullptr, L"D3D12 フォルダがありません。再インストールしてください。", L"起動できません",
                      MB_OK | MB_ICONERROR);
    }
    ::ExitProcess(kExitMissingAgility);
}
} // namespace

GraphicsDevice::GraphicsDevice() = default;

GraphicsDevice::~GraphicsDevice()
{
    if (m_allocator)
    {
        UploadRing::Destroy(m_device.Get());   // W2-CF4: Copy キューの転送の完了を待ってから、予算より先に消す
        VramBudget::Destroy(m_allocator);   // W2-CF3: アロケータを指している予算の問い合わせを先に消す
        m_allocator->Release();
        m_allocator = nullptr;
    }
}

void GraphicsDevice::Initialize(Window& /*window*/, const GraphicsDeviceOptions& options)
{
    m_options = options;
    // --- Debug Layer ---
    // ★Debug ビルド限定にしない。このリポジトリでは Debug ビルドが実際には作られておらず
    //   （build/debug が存在しない）、デバッグレイヤの指摘が「誰にも見えない」状態が続いていた。
    //   環境変数で release からも入れられるようにする:
    //     DX12_D3D_DEBUG=1  … デバッグレイヤ + メッセージをエンジンログへ流す
    //     DX12_D3D_GBV=1    … 加えて GPU-based validation（重い。単体では入れない）
    const auto envOn = [](const char* name) {
        size_t len = 0; char buf[8]{};
        return getenv_s(&len, buf, sizeof(buf), name) == 0 && len > 0 && buf[0] == '1';
    };
#ifdef _DEBUG
    const bool wantDebugLayer = true;
    const bool wantGbv        = !envOn("DX12_D3D_NO_GBV");
#else
    const bool wantDebugLayer = envOn("DX12_D3D_DEBUG") || envOn("DX12_D3D_GBV");
    const bool wantGbv        = envOn("DX12_D3D_GBV");
#endif
    if (wantDebugLayer)
    {
        ComPtr<ID3D12Debug3> debugController;
        if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debugController))))
        {
            debugController->EnableDebugLayer();
            debugController->SetEnableGPUBasedValidation(wantGbv ? TRUE : FALSE);
            Logger::Info("D3D12 Debug Layer enabled (GBV={})", wantGbv ? "on" : "off");
            {
                // どの d3d12SDKLayers.dll が読み込まれたか（Agility 版なら <exe>\D3D12\ のはず）をログへ出す。
                const std::wstring layers = LoadedModulePath(L"d3d12SDKLayers.dll");
                int n = WideCharToMultiByte(CP_UTF8, 0, layers.c_str(), static_cast<int>(layers.size()), nullptr, 0, nullptr, nullptr);
                std::string utf8(static_cast<size_t>(n), '\0');
                if (n > 0)
                    WideCharToMultiByte(CP_UTF8, 0, layers.c_str(), static_cast<int>(layers.size()), utf8.data(), n, nullptr, nullptr);
                Logger::Info("D3D12 SDKLayers: {}", utf8.empty() ? std::string("(未読み込み)") : utf8);
            }
        }
        else
        {
            // 黙って続けると「デバッグレイヤーのエラー 0」が空振りで合格する。見えるようにする。
            NoteDebugLayerFailure();
            Logger::Error("D3D12 Debug Layer を要求しましたが D3D12GetDebugInterface が失敗しました"
                          "（<exe>/D3D12/d3d12SDKLayers.dll が無い、または Core と版が違う）");
        }
    }

    // --- DXGI Factory ---
    {
        UINT factoryFlags = 0;
#ifdef _DEBUG
        factoryFlags = DXGI_CREATE_FACTORY_DEBUG;
#endif
        ThrowIfFailed(CreateDXGIFactory2(factoryFlags, IID_PPV_ARGS(&m_factory)));
        Logger::Info("DXGI Factory created");
    }

    // --- Adapter Selection ---
    {
        HRESULT hr = m_factory->EnumAdapterByGpuPreference(
            0,
            DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
            IID_PPV_ARGS(&m_adapter));

        if (FAILED(hr))
        {
            // Fallback: enumerate adapters manually
            ThrowIfFailed(m_factory->EnumAdapters1(0, &m_adapter));
        }

        DXGI_ADAPTER_DESC1 adapterDesc{};
        m_adapter->GetDesc1(&adapterDesc);
        // wchar_t → char 安全変換
        int nameSize = WideCharToMultiByte(CP_UTF8, 0, adapterDesc.Description, -1, nullptr, 0, nullptr, nullptr);
        std::string adapterName(static_cast<size_t>(nameSize), '\0');
        WideCharToMultiByte(CP_UTF8, 0, adapterDesc.Description, -1, adapterName.data(), nameSize, nullptr, nullptr);
        adapterName.pop_back();
        Logger::Info("GPU selected: {}", adapterName);
        m_gpuName = adapterName;
        m_dedicatedVramBytes = adapterDesc.DedicatedVideoMemory;
        // 表示用のドライバ版（起動条件を満たさないときのメッセージに添える）。取れなければ空。
        LARGE_INTEGER umd{};
        if (SUCCEEDED(m_adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umd)))
        {
            const std::wstring drv = splash::FormatDriverVersion(adapterDesc.VendorId,
                static_cast<unsigned>(HIWORD(umd.HighPart)), static_cast<unsigned>(LOWORD(umd.HighPart)),
                static_cast<unsigned>(HIWORD(umd.LowPart)),  static_cast<unsigned>(LOWORD(umd.LowPart)));
            m_gpuDriver = PathResolver::WideToUtf8(drv);
        }
    }

    // --- Agility のランタイムの有無（デバイスを作る前に確かめる）---
    // in-box が lock の SDK 未満だとデバイス作成が 0x887E0003 で失敗するので、先に原因をログへ出す。
    const bool redistPresent = AgilityRedistPresent();
    if (!redistPresent)
        Logger::Error("D3D12 runtime: <exe>/D3D12/D3D12Core.dll がありません。in-box のランタイムに縮退します"
                      "（SDK {} 未満だとデバイスを作れません）", RequiredAgilitySdk());

    // --- DRED（デバイス作成の前に設定する）---
    // 既定はエディタで ON、GameRuntime で OFF。--dred / --no-dred で上書き（perf_gate・スコアカード・夜間の計測は --no-dred）。
    m_options.dred = dred::ResolveEnabled(options.dred);
    if (m_options.dred)
    {
        if (dred::EnableBeforeDeviceCreation()) Logger::Info("DRED: ON（AutoBreadcrumbs / PageFault / BreadcrumbContext）");
        else { Logger::Warn("DRED: 有効化に失敗しました（OFF 扱い）"); m_options.dred = false; }
    }
    else
    {
        // 明示の --no-dred は FORCED_OFF。既定 OFF（出荷ゲームなど）はエンジンが触れない従来どおり SYSTEM_CONTROLLED にして、
        // OS / WER が TDR 多発アプリで DRED を有効にできる余地を残す（同一プロセスの先行デバイスが ON にした設定は上書きして持ち越さない）。
        dred::EnableBeforeDeviceCreation(dred::IsExplicitNoDred() ? dred::Enablement::ForcedOff : dred::Enablement::SystemControlled);
        Logger::Info("DRED: OFF");
    }

    // --- Device Creation ---
    // ★フィーチャーレベルは高い順に試して落ちる。12_1 を無条件要求すると、
    //   D3D12 は動くのに FL は 12_0 止まり、という GPU（AMD GCN/Polaris、Intel Gen9 など）で
    //   **エンジンが 1 度も起動しない**。しかもここは ThrowIfFailed なので
    //   「起動直後に落ちる」という最も原因の分かりにくい形で出る。
    //   このエンジンが実際に使う機能（DXR / SM6.6 バインドレス / Resource Binding Tier 3）は
    //   フィーチャーレベルとは別の CheckFeatureSupport で個別に判定しており、
    //   FL を下げても既存のゲート（m_dxrTier など）がそのまま効く。
    {
        struct FeatureLevelEntry { D3D_FEATURE_LEVEL level; const char* name; };
        static constexpr FeatureLevelEntry kLevels[] = {
            { D3D_FEATURE_LEVEL_12_2, "12_2" },
            { D3D_FEATURE_LEVEL_12_1, "12_1" },
            { D3D_FEATURE_LEVEL_12_0, "12_0" },
            { D3D_FEATURE_LEVEL_11_1, "11_1" },
            { D3D_FEATURE_LEVEL_11_0, "11_0" },
        };

        HRESULT lastHr = E_FAIL;
        for (const auto& entry : kLevels)
        {
            lastHr = D3D12CreateDevice(m_adapter.Get(), entry.level, IID_PPV_ARGS(&m_device));
            if (SUCCEEDED(lastHr))
            {
                m_featureLevel = entry.level;
                Logger::Info("D3D12 Device created (Feature Level {})", entry.name);
                if (entry.level < D3D_FEATURE_LEVEL_12_1)
                {
                    Logger::Warn("フィーチャーレベルが 12_1 未満です({})。"
                                 "レイトレーシングなど一部機能は自動的に無効になります。", entry.name);
                }
                break;
            }
        }
        if (FAILED(lastHr) && !redistPresent && lastHr == static_cast<HRESULT>(0x887E0003L))
            FailMissingAgility(lastHr);
        ThrowIfFailed(lastHr);
    }

    // --- 読み込まれたランタイムのログ（合否は D3D12Core.dll が export する SDK 版だけで判定する）---
    {
        const AgilityInfo ai = QueryAgilityRuntime();
        const std::string path = PathResolver::WideToUtf8(ai.corePath);
        const std::string fver = PathResolver::WideToUtf8(ai.fileVersion);
        Logger::Info("D3D12 runtime: {} {} (loaded SDK {}, required {}, redist={})", path, fver,
                     ai.loadedSdkVersion, RequiredAgilitySdk(), ai.fromRedistDir ? "yes" : "no");
        if (ai.loadedSdkVersion < RequiredAgilitySdk())
            Logger::Error("D3D12 runtime: 読み込まれた SDK {} が必要な {} 未満です（Agility のランタイムで動いていません）",
                          ai.loadedSdkVersion, RequiredAgilitySdk());
        else if (!ai.fromRedistDir)
            Logger::Info("D3D12 runtime: <exe>/D3D12/ ではなく OS 同梱のランタイムが選ばれました（SDK {} 以上なので問題なし）",
                         RequiredAgilitySdk());
        else if (!ai.sha256Match)
            Logger::Warn("D3D12 runtime: D3D12Core.dll の SHA256 が agility.lock.json と一致しません");
        m_device.As(&m_device10);   // 取れなければ nullptr のまま（F1 以降が見る）
    }

    // --- Info Queue (Debug) ---
    // ★指摘を dx12_engine.log へ流す。従来は OutputDebugString へ出るだけで、
    //   デバッガを繋がない限り誰も読めなかった（＝実在するエラーが何ヶ月も放置されていた）。
    //   ログに出れば dx12_get_log からも読める＝AI もエンジンの不正を検出できる。
    if (wantDebugLayer)
    {
        ComPtr<ID3D12InfoQueue1> iq1;
        if (SUCCEEDED(m_device.As(&iq1)))
        {
            DWORD cookie = 0;
            iq1->RegisterMessageCallback(
                [](D3D12_MESSAGE_CATEGORY, D3D12_MESSAGE_SEVERITY sev, D3D12_MESSAGE_ID id,
                   LPCSTR desc, void*)
                {
                    // CORRUPTION/ERROR は error、WARNING は warn。INFO 以下は捨てる（大量に出る）。
                    if (sev <= D3D12_MESSAGE_SEVERITY_ERROR)
                        Logger::Error("[D3D12 id={}] {}", static_cast<int>(id), desc ? desc : "");
                    else if (sev == D3D12_MESSAGE_SEVERITY_WARNING)
                        Logger::Warn("[D3D12 id={}] {}", static_cast<int>(id), desc ? desc : "");
                },
                D3D12_MESSAGE_CALLBACK_FLAG_NONE, nullptr, &cookie);
            Logger::Info("D3D12 InfoQueue: メッセージをエンジンログへ流します");
        }

        // ★break-on-severity は既定で切る。起動時に実在のエラーが出ている状態で
        //   これを立てるとデバッガ無しでは即死するだけで、原因が何も分からない
        //   （実際 2026-07-30 に exit 2170 で落ちて、ログへ流して初めて中身が読めた）。
        //   デバッガで止めたいときだけ環境変数で。
        ComPtr<ID3D12InfoQueue> infoQueue;
        if (envOn("DX12_D3D_BREAK") && SUCCEEDED(m_device.As(&infoQueue)))
        {
            infoQueue->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_CORRUPTION, TRUE);
            infoQueue->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_ERROR, TRUE);
            Logger::Info("D3D12 InfoQueue: ERROR で break します");
        }
    }

    // --- D3D12 Memory Allocator ---
    {
        D3D12MA::ALLOCATOR_DESC allocatorDesc{};
        allocatorDesc.pDevice  = m_device.Get();
        allocatorDesc.pAdapter = m_adapter.Get();
        // Tight Alignment（D3D12MA 3.3 の配置の自動変更）は既定 OFF（VRAM の統計・エイリアス・スコアカードの数字が動くため）。
        // W2-CF3: エンジン設定 gpu.tightAlignment（既定 false）/ 環境変数 DX12E_GPU_TIGHT_ALIGNMENT で ON にできる（再起動後に反映）。
        //   既定を true にするかは W3 の IF が、ON / OFF の VRAM の差とゴールデンの結果を見て決める。
        const bool tight = VramBudget::TightAlignmentRequested();
        allocatorDesc.Flags    = tight ? D3D12MA::ALLOCATOR_FLAG_NONE : D3D12MA::ALLOCATOR_FLAG_DONT_USE_TIGHT_ALIGNMENT;

        ThrowIfFailed(D3D12MA::CreateAllocator(&allocatorDesc, &m_allocator));
        VramBudget::NoteTightAlignment(tight);
        VramBudget::Create(m_adapter.Get(), m_device.Get(), m_allocator);   // Active() をここで設定する
        UploadRing::Create(*this);   // W2-CF4: Copy キューと 64MB のリング（リング本体は最初の転送で確保）。Active() をここで設定する
        Logger::Info("D3D12 Memory Allocator initialized (tightAlignment={})", tight);
    }

    QueryCapabilities();
    CheckGpuRequirements();
}

// 起動時の GPU の最低条件（graphics/GpuRequirements.h。根拠はそちら）。足りなければ、利用者への案内は Application が行う
// （MessageBox か、自動化ではログと終了コード）。ここでは判定してログへ出し、enforceGpuRequirements なら例外で知らせる。
void GraphicsDevice::CheckGpuRequirements()
{
    const DeviceCaps& caps = *m_caps;
    gpureq::Facts facts;
    facts.shaderModel         = caps.highestShaderModel;
    facts.resourceBindingTier = caps.resourceBindingTier;
    facts.meshShaderTier      = caps.meshShaderTier;
    facts.raytracingTier      = caps.raytracingTier;
#ifdef DX12E_TEST_HOOKS
    {
        // 検証用（CMake の -DDX12E_TEST_HOOKS=ON で作ったテスト用ビルドだけ。配布物には入らない）:
        // 条件を満たさない GPU を装い、終了コード・文言・窓なしの経路を実機で確かめる。
        size_t flen = 0; char fbuf[8]{};
        if (::getenv_s(&flen, fbuf, sizeof(fbuf), "DX12E_TEST_FAKE_OLD_GPU") == 0 && flen > 0 && fbuf[0] == '1')
        {
            Logger::Warn("DX12E_TEST_FAKE_OLD_GPU=1: 古い GPU を装います（テスト用ビルド）");
            facts.shaderModel = 0x64;
            facts.resourceBindingTier = 1;
        }
    }
#endif
    // 開発・検証用の逃げ道。使っていることは、条件を満たすかどうかにかかわらず必ずログに残す。
    bool skip = false;
    {
        size_t slen = 0; char sbuf[8]{};
        skip = ::getenv_s(&slen, sbuf, sizeof(sbuf), "DX12_SKIP_GPU_REQUIREMENTS") == 0 && slen > 0 && sbuf[0] == '1';
        if (skip) Logger::Warn("DX12_SKIP_GPU_REQUIREMENTS=1: GPU の最低条件で起動を止めません（検証用。足りない GPU では PSO の作成で失敗する可能性があります）");
    }
    const gpureq::Result r = gpureq::Evaluate(facts);

    Logger::Info("GPU requirements: SM {} (必要 {} 以上) / Resource Binding Tier {} (必要 {} 以上) → {}",
                 gpureq::FormatShaderModel(facts.shaderModel), gpureq::FormatShaderModel(gpureq::kMinShaderModel),
                 facts.resourceBindingTier, gpureq::kMinResourceBindingTier, r.ok ? "OK" : "NG");
    for (const std::string& d : r.degraded) Logger::Warn("GPU: {}", d);
    if (r.ok) return;

    for (const gpureq::Unmet& u : r.unmet)
        Logger::Error("GPU が最低条件を満たしていません: 必要 {} {} / この PC {}（GPU: {} / ドライバ: {}）",
                      u.name, u.required, u.actual, m_gpuName, m_gpuDriver);

    if (skip) return;
    if (m_options.enforceGpuRequirements)
        throw gpureq::UnsupportedGpuError(r, m_gpuName, m_gpuDriver);
}

// DXR ケーパビリティの一括問い合わせ（計画09 Step 0）。
// 「この GPU で何ができるか」をここ 1 箇所に集約し、以後の全パスが
// SupportsInlineRaytracing() だけを見て安全に分岐できるようにする。
void GraphicsDevice::QueryCapabilities()
{
    // --- 全ての問い合わせは DeviceCaps（唯一の正）で 1 回だけ行う。以下の getter 用メンバはその写し ---
    m_caps = std::make_unique<DeviceCaps>(QueryDeviceCaps(m_device.Get()));
    DeviceCaps& caps = *m_caps;
    D3D12_FEATURE_DATA_ARCHITECTURE arch{};
    m_integratedGpu = SUCCEEDED(m_device->CheckFeatureSupport(D3D12_FEATURE_ARCHITECTURE, &arch, sizeof(arch))) && arch.UMA;

    // --- ① レイトレーシング Tier の実値 ---
    // DXR 非対応 GPU のシミュレーション（環境変数 DX12_DISABLE_DXR=1）。
    // ★フォールバック経路（計画09 §5.3）を対応 GPU 上で実際に踏むための逃げ道。
    //   Tier を丸ごと NOT_SUPPORTED に落とすので、ログ・エディタ UI・診断・
    //   レンダリングの全経路が「本当に非対応な GPU」とまったく同じ挙動になる。
    {
        char buf[8]{};
        size_t len = 0;
        if (::getenv_s(&len, buf, sizeof(buf), "DX12_DISABLE_DXR") == 0 && len > 0 && buf[0] == '1')
        {
            caps.raytracingTier     = 0;
            caps.omm                = false;
            caps.serActuallyReorders = false;
            Logger::Warn("DX12_DISABLE_DXR=1 のため DXR を非対応として扱います（フォールバック検証用）");
        }
    }
    m_raytracingTier = static_cast<D3D12_RAYTRACING_TIER>(caps.raytracingTier);
    m_dxrSupported   = (m_raytracingTier != D3D12_RAYTRACING_TIER_NOT_SUPPORTED);

    // --- ② 最高シェーダモデル / ③ DXR 1.2（SER）/ ③.5 リソースバインディング Tier ---
    m_highestShaderModel  = static_cast<D3D_SHADER_MODEL>(caps.highestShaderModel);
    m_serActuallyReorders = caps.serActuallyReorders;
    m_resourceBindingTier = static_cast<D3D12_RESOURCE_BINDING_TIER>(caps.resourceBindingTier);

    // --- ③.6 メッシュシェーダ Tier（仮想ジオメトリ P3）。DX12_DISABLE_MESHSHADER=1 で非対応として扱う ---
    {
        char buf[8]{};
        size_t len = 0;
        if (::getenv_s(&len, buf, sizeof(buf), "DX12_DISABLE_MESHSHADER") == 0 && len > 0 && buf[0] == '1')
        {
            caps.meshShaderTier = 0;
            caps.meshShader     = false;
            Logger::Warn("DX12_DISABLE_MESHSHADER=1 のためメッシュシェーダを非対応として扱います（縮退検証用。VG はプロキシ描画になる）");
        }
        m_meshShaderTier = static_cast<D3D12_MESH_SHADER_TIER>(caps.meshShaderTier);
        Logger::Info("VG: MeshShaderTier={} / ShaderModel>=6.5={} → メッシュシェーダ {}",
                     m_meshShaderTier >= D3D12_MESH_SHADER_TIER_1 ? "1" : "none",
                     m_highestShaderModel >= D3D_SHADER_MODEL_6_5 ? "yes" : "no",
                     SupportsMeshShaders() ? "使用可" : "使用不可");
    }

    // --- ③.7 caps の 1 行要約（全項目は DeepDiagnostics `caps` と MCP get_device_caps）。この段では読むだけ ---
    Logger::Info("{}", DeviceCapsSummary(caps));

    // --- ④ 起動ログ 1 行（dx12_get_log / DeepDiagnostics `dxr` の一次情報）---
    const int tierMajor = (m_raytracingTier >= D3D12_RAYTRACING_TIER_1_0)
                        ? static_cast<int>(m_raytracingTier) / 10 : 0;
    const int tierMinor = (m_raytracingTier >= D3D12_RAYTRACING_TIER_1_0)
                        ? static_cast<int>(m_raytracingTier) % 10 : 0;
    const int smMajor = static_cast<int>(m_highestShaderModel) >> 4;
    const int smMinor = static_cast<int>(m_highestShaderModel) & 0xF;

    if (m_dxrSupported)
    {
        Logger::Info("DXR: Tier {}.{} / ShaderModel {}.{} / InlineRT={} / DynamicResources(SM6.6+Tier3)={}"
                     " (bindingTier={}) / DXR1.2={} / SER={}",
            tierMajor, tierMinor, smMajor, smMinor,
            SupportsInlineRaytracing() ? "yes" : "no",
            SupportsDynamicResources() ? "yes" : "no",
            static_cast<int>(m_resourceBindingTier),
            SupportsDxr12()            ? "yes" : "no",
            m_serActuallyReorders      ? "yes" : "no");
    }
    else
    {
        Logger::Info("DXR: Tier none / ShaderModel {}.{} / InlineRT=no", smMajor, smMinor);
    }

    if (!SupportsInlineRaytracing())
    {
        // ★Error にしない。エラーではなく「機能の不在」（計画09 §5.3）。
        Logger::Warn("この GPU では inline raytracing (RayQuery) が使えません "
                     "（要 DXR Tier 1.1 かつ Shader Model 6.5。RTX 20 系 / RX 6000 系以降）。"
                     "レイトレーシング機能は無効のまま従来の描画で動作します");
    }
}

} // namespace dx12e
