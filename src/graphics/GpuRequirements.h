#pragma once

// ===========================================================================
// GPU の最低条件の判定（純関数。D3D12 のヘッダにも Logger にも依存しない。単体テスト: tests/gpu_requirements_test.cpp）
//
// なぜ要るか: 以前は GraphicsDevice がフィーチャーレベル 11_0 までを受け入れ、シェーダーモデルを確かめていなかった。
// 足りない GPU では起動の途中（PSO の作成）で HRESULT だけの致命的エラーになり、原因が分からなかった。
// 起動の直後に、エンジンが実際に必要とする条件を確かめ、足りなければ「必要な条件と今の値」を示して終了する。
//
// 必要条件の根拠（実コードに基づく。増やす・減らすときはここを直す）:
//   ・シェーダーモデル 6.6 以上
//       - shaders/ShaderManifest.cmake / manifest/lane_*.cmake に cs/ps/vs_6_6（バインドレス ResourceDescriptorHeap[]）が多数ある。
//       - 起動時に必ず作られるパスにも含まれる: TaaPass::CreateV2Pipeline が TaaV2_CS（cs_6_6）と Rcas_CS を ThrowIfFailed で作る
//         （SM 6.6 に非対応のドライバだと CreateComputePipelineState が失敗して起動が止まる）。
//       - 残りの 6_6 シェーダー（VFX / フォグ V2 / RT / パストレ / 仮想ジオメトリなど）も同じ SM を前提にする。
//   ・Resource Binding Tier 2 以上
//       - 記述子テーブルで 65536 個の SRV/UAV ヒープ（m_srvHeap）を引く。Tier 1 は SRV テーブル 1 つ 128 個まで・
//         未初期化の記述子を許さないので組めない。SM 6.6 に対応する GPU は実際には Tier 2 以上（バインドレスは Tier 3）。
// 無くても止めない（その機能を切る。既存の縮退に従う）もの:
//   ・Resource Binding Tier 3（バインドレス。SupportsDynamicResources が false になり、メイン RS のバインドレスを立てない）
//   ・メッシュシェーダー（仮想ジオメトリがプロキシ描画になる）/ DXR（RT 機能が無効）
// ===========================================================================

#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace dx12e::gpureq
{

inline constexpr uint32_t kMinShaderModel         = 0x66;   // D3D_SHADER_MODEL_6_6
inline constexpr uint32_t kMinResourceBindingTier = 2;      // D3D12_RESOURCE_BINDING_TIER_2

// 判定に使う事実（DeviceCaps から写す）。
struct Facts
{
    uint32_t shaderModel         = 0;   // D3D_SHADER_MODEL の値（0x66 = 6.6）。0 = 取れなかった
    uint32_t resourceBindingTier = 0;   // 1..3
    uint32_t meshShaderTier      = 0;   // 0 = 非対応
    uint32_t raytracingTier      = 0;   // 0 / 10 / 11 / 12
};

struct Unmet
{
    std::string name;       // "シェーダーモデル" など
    std::string required;   // "6.6 以上"
    std::string actual;     // "6.4"
};

struct Result
{
    bool                     ok = true;
    std::vector<Unmet>       unmet;       // 1 つでもあれば起動できない
    std::vector<std::string> degraded;    // 起動はするが切れる機能（ログへ。標準語）
};

// 0x66 → "6.6"。0 → "不明"。
inline std::string FormatShaderModel(uint32_t sm)
{
    if (sm == 0) return "不明";
    return std::to_string(sm >> 4) + "." + std::to_string(sm & 0xF);
}

inline Result Evaluate(const Facts& f)
{
    Result r;
    if (f.shaderModel < kMinShaderModel)
        r.unmet.push_back({ "シェーダーモデル", FormatShaderModel(kMinShaderModel) + " 以上", FormatShaderModel(f.shaderModel) });
    // Tier が 0 = 取得に失敗した（D3D12_OPTIONS が読めなかった）。足りないと分かったわけではないので、止めずに警告だけにする。
    // SM 6.6 以上が確認できていれば、実際の GPU はほぼ Tier 2 以上（SM 6.6 の要件）。
    if (f.resourceBindingTier != 0 && f.resourceBindingTier < kMinResourceBindingTier)
        r.unmet.push_back({ "Resource Binding Tier", std::to_string(kMinResourceBindingTier) + " 以上", std::to_string(f.resourceBindingTier) });
    r.ok = r.unmet.empty();

    if (r.ok)
    {
        if (f.resourceBindingTier == 0)
            r.degraded.push_back("Resource Binding Tier を取得できませんでした（不明として扱い、起動は続けます）。バインドレスは使わない側へ倒します");
        else if (f.resourceBindingTier < 3)
            r.degraded.push_back("Resource Binding Tier 3 が無いため、バインドレス（マテリアルグラフの一部・VFX・フォグ V2 など）は使えません");
        if (f.meshShaderTier == 0)
            r.degraded.push_back("メッシュシェーダーが無いため、仮想ジオメトリはプロキシ描画になります");
        if (f.raytracingTier < 11)
            r.degraded.push_back("DXR 1.1（inline raytracing）が無いため、レイトレーシング機能は無効です");
    }
    return r;
}

// 利用者に見せる文言（UTF-8・標準語）。
//   例: 「必要: シェーダーモデル 6.6 以上 / この PC: 6.4
//        GPU: NVIDIA GeForce GTX 750 / ドライバ: 391.35
//        GPU のドライバを更新してください。更新しても解決しない場合は、この GPU は対応していません。」
inline std::string FormatMessage(const Result& r, const std::string& gpuName, const std::string& driver,
                                 const std::string& productName)
{
    std::string m = productName + " を起動できません。この PC の GPU は、必要な条件を満たしていません。\n\n";
    for (const Unmet& u : r.unmet)
        m += "必要: " + u.name + " " + u.required + " / この PC: " + u.actual + "\n";
    m += "GPU: " + (gpuName.empty() ? std::string("不明") : gpuName) + " / ドライバ: " + (driver.empty() ? std::string("不明") : driver) + "\n\n";
    m += "GPU のドライバを更新してください。更新しても解決しない場合は、この GPU は対応していません。";
    return m;
}

// GraphicsDevice::Initialize が（enforceGpuRequirements のとき）最低条件を満たさない GPU で投げる。
// Application が受けて、必要な条件と今の値を MessageBox（自動化では出さずログと終了コード）で示して正常終了する。
struct UnsupportedGpuError : std::runtime_error
{
    Result      result;
    std::string gpuName;
    std::string driver;
    UnsupportedGpuError(Result r, std::string gpu, std::string drv)
        : std::runtime_error("GPU が最低条件を満たしていません"), result(std::move(r)), gpuName(std::move(gpu)), driver(std::move(drv)) {}
};

// 条件を満たさない GPU で終了するときの終了コード（AgilityMissingRedist の 0x2A に続く）。
inline constexpr unsigned kExitUnsupportedGpu = 0x2B;

} // namespace dx12e::gpureq
