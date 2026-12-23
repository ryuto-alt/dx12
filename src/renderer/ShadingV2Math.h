#pragma once
// ShadingV2Math.h — UNO_SHADING_V2 のマイクロシャドウ / GTSO / 地平線オクルージョン（W1-C5 / LS-01 x MH-3a）の
//   CPU 側の写しと、PfSlot::ShadingV2 への詰め方。ヘッダだけ（GPU も D3D も要らない）。
//
//   ★正本は shaders/forward/Lighting.hlsli の UnoV2* 関数（-D UNO_SHADING_V2=1 のときだけ存在する）。
//     式を変えるときは両方を同時に直す（tests/shading_v2_math_test.cpp が CPU 側の性質を固定している）。
//
//   PfSlot::ShadingV2（_clusterReserved[2]）: x = shadingFlags（asuint）、y = microShadowK、z = horizonK、w = 予約（C6 / MH-2）。
//   shadingRevision != 2 のときは x = 0（全機能 OFF = V1 と同じ命令列の結果）。V2 の .cso でも x = 0 なら V1 と同じ絵になる。

#include "renderer/EpicCsm.h"
#include "renderer/ShadingSettings.h"
#include "renderer/ShadowPcssSettings.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdint>
#include <thread>
#include <vector>

namespace dx12e::shadingv2
{

// shadingFlags のビット（HLSL の UNO_V2_FLAG_* と 1 対 1）。
inline constexpr std::uint32_t kFlagMicroShadow = 1u << 0;
inline constexpr std::uint32_t kFlagHorizonOcc  = 1u << 1;
inline constexpr std::uint32_t kFlagGtso        = 1u << 2;
inline constexpr std::uint32_t kFlagCsmReceiver  = 1u << 3;   // W1-C6: Epic の動的 CSM の受光側の法線オフセット（V2 の中だけ）
inline constexpr std::uint32_t kFlagGatherPcss    = 1u << 4;   // W1-C6: Gather ベースの PCSS（動的 CSM の分だけ）
inline constexpr std::uint32_t kFlagCascadeDither  = 1u << 5;   // W1-C6: カスケード境界のブレンドを IGN のディザで片方だけサンプルする（TAA / DLSS に平均させる）
inline constexpr std::uint32_t kFlagBentNormalAo   = 1u << 6;   // W3-C5: t8 = SSILVB（可視率 / ベント法線 / 円錐）、t17 = 足す照り返し。ビューごとに WithBentNormalAo で書く
inline constexpr std::uint32_t kFlagMask        = 0xFFu;   // シェーダは下位 8 ビットだけ読む（上は将来の機能のために空ける）

inline constexpr float kMaxStrength = 2.0f;   // microShadowK / horizonK の上限（0 = 効果なし相当、1 = 標準）

inline float ClampStrength(float k)
{
    if (!(k >= 0.0f)) return 0.0f;   // NaN と負は 0
    return std::min(k, kMaxStrength);
}

// ★shadingFlags（PfSlot::ShadingV2 の x）を書くのはこの PackFlags だけ。後続の項目（LS-03 screenShadowMode、MH-6 weatherOn、
//   MH-14 emissiveExpComp、LS-08/09 atlasOn / rtLocalOn など）も必ずここへビットを足す（PackSlot が x を毎フレーム全部書き直すため、別の所で書くと消える）。
// 設定 → shadingFlags。shadingRevision が 2 でなければ 0（V2 の PSO が残っている 1 フレームでも V1 と同じ絵になる）。
inline std::uint32_t PackFlags(const ShadingSettings& s)
{
    if (s.shadingRevision != 2) return 0u;
    std::uint32_t f = 0u;
    if (s.microShadow)      f |= kFlagMicroShadow;
    if (s.horizonOcclusion) f |= kFlagHorizonOcc;
    if (s.gtso)             f |= kFlagGtso;
    return f;
}

// W1-C6: Epic の動的 CSM のビット。シーン全体が V2（shadingRevision=2）かつ epicDynamicCsm のときだけ立つ。
//   gatherPcss は PCSS が有効（enabled）のときだけ意味がある。
inline std::uint32_t PackFlags(const ShadingSettings& s, const ShadowPcssSettings& p)
{
    std::uint32_t f = PackFlags(s);
    if (s.shadingRevision == 2 && p.epicDynamicCsm)
    {
        f |= kFlagCsmReceiver;
        if (p.enabled && p.gatherPcss) f |= kFlagGatherPcss;
        if (p.cascadeDitherBlend) f |= kFlagCascadeDither;
    }
    return f;
}

// W3-C5: SSILVB が t8 / t17 を作ったビューだけ立てる。PackFlags は設定から決まる分だけなので、ビューを描く直前に RenderView がこの関数で付け外しする
//   （副ビューは主ビューの値を写すため、落とす側も要る）。V2 でない（x = 0 の可能性がある）シーンでは SSILVB 自体が走らない。
inline std::uint32_t WithBentNormalAo(std::uint32_t flags, bool on)
{
    return on ? (flags | kFlagBentNormalAo) : (flags & ~kFlagBentNormalAo);
}

// _clusterReserved[2] の x / y / z（w は触らない）。
struct SlotValue
{
    float x = 0.0f;   // asfloat(shadingFlags)
    float y = 0.0f;   // microShadowK
    float z = 0.0f;   // horizonK
};

inline SlotValue PackSlot(const ShadingSettings& s)
{
    SlotValue v;
    const std::uint32_t f = PackFlags(s);
    v.x = std::bit_cast<float>(f);
    v.y = ClampStrength(s.microShadowK);
    v.z = ClampStrength(s.horizonK);
    return v;
}

// ---- マイクロシャドウ（Chan 2018, "Material Advances in Call of Duty: WWII"）----
//   saturate(|N.L| + 2 ao^2 - 1)。ao = SSAO x 材質 AO。強さ k は 1 + k (ms - 1) を saturate（k=1 で標準、0 で恒等）。
//   掛ける先は太陽とクラスタライトの radiance（拡散も鏡面も）。IBL / 間接光には掛けない（AO が既に掛かっている）。
inline float MicroShadow(float NoL, float ao, float k)
{
    const float ms = std::clamp(std::fabs(NoL) + 2.0f * ao * ao - 1.0f, 0.0f, 1.0f);
    return std::clamp(1.0f + k * (ms - 1.0f), 0.0f, 1.0f);
}

// ---- 地平線オクルージョン（Filament / Jimenez 2016 の horizon fade）----
//   反射ベクトル R が幾何法線 Ng の面より下へ潜る分を落とす。saturate(1 + k R.Ng)^2。R が面の上なら 1。
//   法線マップで曲げた N の反射が、実際の面の下へ向かって「裏側の空」を映すのを防ぐ。IBL・反射プローブ・SSR の鏡面に掛ける。
inline float HorizonOcclusion(float rDotNg, float k)
{
    const float h = std::clamp(1.0f + k * rDotNg, 0.0f, 1.0f);
    return h * h;
}

// ---- GTSO（Ground-Truth-based Specular Occlusion。Jimenez 2016 "Practical Real-Time Strategies for Accurate Indirect Occlusion"）----
//   AO から可視円錐（半角 Av。cos^2 Av = 1 - ao）、粗さから反射ローブ円錐（半角 As。cos As = 2^(-3.32193 alpha^2)、alpha = roughness^2）を作り、
//   2 つの球面キャップの重なりの面積で鏡面の可視率を求める（Oat & Sander 2007 の smoothstep 近似）。
//   ★ここでの違い（意図した差）: 重なりを「同じローブと半球（cos = 0）の重なり」で割る。ao = 1（遮蔽なし）なら必ず 1 になり、
//     地平線で切れる分は HorizonOcclusion / スプリットサムの LUT が持つ（二重に暗くしない。掠める角度のフレネルの反射を落とさない）。
//   ベントノーマルを持たないため、軸は N と R の中間（近似）。NoR = N.R。
inline float SphericalCapsIntersection(float cosCap1, float cosCap2, float cosDistance)
{
    const float r1 = std::acos(std::clamp(cosCap1, -1.0f, 1.0f));
    const float r2 = std::acos(std::clamp(cosCap2, -1.0f, 1.0f));
    const float d  = std::acos(std::clamp(cosDistance, -1.0f, 1.0f));
    if (std::min(r1, r2) <= std::max(r1, r2) - d) return 1.0f - std::max(cosCap1, cosCap2);   // 片方がもう片方に含まれる
    if (r1 + r2 <= d) return 0.0f;                                                              // 離れている
    const float delta = std::fabs(r1 - r2);
    const float x = 1.0f - std::clamp((d - delta) / std::max(r1 + r2 - delta, 1.0e-4f), 0.0f, 1.0f);
    const float area = x * x * (3.0f - 2.0f * x);   // smoothstep(0, 1, x)
    return area * (1.0f - std::max(cosCap1, cosCap2));
}

inline float Gtso(float NoR, float ao, float roughness)
{
    const float alpha = std::max(roughness * roughness, 1.0e-4f);
    const float cosAs = std::exp2(-3.32193f * alpha * alpha);
    const float cosAv = std::sqrt(std::clamp(1.0f - ao, 0.0f, 1.0f));
    // 近似ベントノーマル: 軸を N と R の中間へ傾ける（真のベントノーマルが入る LS-07 まで）。軸と R の cos = sqrt((1 + NoR) / 2)。
    //   N のままだと掠める角度（NoR -> 0）で R が可視円錐の外へ出て so -> 0 になり、球の縁が黒くなる。
    const float cosD = std::sqrt(std::clamp(0.5f + 0.5f * NoR, 0.0f, 1.0f));
    const float iv = SphericalCapsIntersection(cosAv, cosAs, cosD);
    const float i0 = SphericalCapsIntersection(0.0f, cosAs, cosD);
    return i0 > 1.0e-4f ? std::clamp(iv / i0, 0.0f, 1.0f) : 1.0f;
}

// ===========================================================================
// W2-C9 / MH-2: 直接光の BRDF v2 の CPU の写し。★正本は shaders/forward/BrdfV2.hlsli（式を変えるときは両方を同時に）。
//   式は論文から自作（Heitz 2014 / Portsmouth-Kutz-Hill 2025 / Karis 2013 / Dupuy-Benyoub 2023）。係数の出どころ: tools/shading/brdf_v2_fit.py。
//   N = +Z。roughness は知覚的ラフネス、alpha = roughness^2。
// ===========================================================================

// ShadingV2b.z（BRDF v2 のフラグ。asuint）のビット。ShadingSettings の brdfV2 / eonDiffuse / sphereRepPoint / sunDisk と 1 対 1（bit2 は brdfV2 と同じスイッチ）。
inline constexpr std::uint32_t kBrdfCorrelatedSmith = 1u << 0;   // height-correlated Smith + LUT v2 + 対称の層の合成（bit2 と同時に立つ）
inline constexpr std::uint32_t kBrdfEon             = 1u << 1;
inline constexpr std::uint32_t kBrdfSymAlbedo       = 1u << 2;
inline constexpr std::uint32_t kBrdfSphereRepPoint  = 1u << 3;
inline constexpr std::uint32_t kBrdfSunDisk         = 1u << 4;

// lutV2Ready = IBLBaker が LUT v2 を焼いていて V2 のブロックを張れるか。false なら bit0 / bit2（LUT v2 を前提にするもの）を立てない（V1 の LUT のまま V2 の式で読むと絵が壊れる）。
inline std::uint32_t PackBrdfFlags(const ShadingSettings& s, bool lutV2Ready = true)
{
    if (s.shadingRevision != 2) return 0u;
    std::uint32_t f = 0u;
    if (s.brdfV2 && lutV2Ready) f |= kBrdfCorrelatedSmith | kBrdfSymAlbedo;
    if (s.eonDiffuse)     f |= kBrdfEon;
    if (s.sphereRepPoint) f |= kBrdfSphereRepPoint;
    if (s.sunDisk)        f |= kBrdfSunDisk;
    return f;
}
// LUT v2（t7 の位置）を張るのは「V2 のビュー」かつ brdfV2 が立っているときだけ。それ以外は V1 の LUT（V2 の .cso も旗を見て V1 の読み方をする）。
inline bool UsesLutV2(const ShadingSettings& s, bool lutV2Ready = true) { return (PackBrdfFlags(s, lutV2Ready) & kBrdfCorrelatedSmith) != 0u; }

// ---- LUT v2 の形（64 x 66 RGBA16F）----------------------------------------------------------------
//   本体 64 x 64（x = N.V、y = roughness。テクセル中心 (i + 0.5)/64）: r = A, g = B（相関型 G の split-sum）、b = E_1 = A + B（F0 = 1 の方向アルベド）、
//     a = シーンの方向アルベド E_sheen(N.V, sheenRoughness)（V2 の .cso は V1 の LUT を読めないのでここへ載せた。EXEC の「a = E_1 の半球平均」は行 64 の b へ移した）。
//   行 64（x = roughness）: r = A_avg, g = B_avg（解析近似 AnalyticA / AnalyticB の半球平均 2∫ A(mu) mu dmu。光の側の E_F と同じ近似で正規化するため）、b = E_1 の半球平均（本体の LUT の平均）。行 65 は予約（0）。
inline constexpr int kLutV2W = 64;
inline constexpr int kLutV2H = 66;
inline constexpr int kLutV2AvgRow = 64;

struct LutV2Texel { float r = 0, g = 0, b = 0, a = 0; };

// サンプラの clamp-to-edge と同じ座標（HLSL の UnoV2LutUv と同じ式）。戻り値は uv（0..1）。
inline void LutV2Uv(float mu, float r, float& u, float& v)
{
    u = std::clamp(mu * 64.0f, 0.5f, 63.5f) / 64.0f;
    v = std::clamp(r * 64.0f, 0.5f, 63.5f) / 66.0f;
}
inline void LutV2AvgUv(float r, float& u, float& v)
{
    u = std::clamp(r * 64.0f, 0.5f, 63.5f) / 64.0f;
    v = 64.5f / 66.0f;
}

// 相関型 Smith（Heitz 2014）の可視項 V = G / (4 NoL NoV)。alpha = roughness^2。
inline float VisSmithCorrelated(float NoL, float NoV, float alpha)
{
    const float a2 = alpha * alpha;
    const float gv = NoL * std::sqrt(NoV * NoV * (1.0f - a2) + a2);
    const float gl = NoV * std::sqrt(NoL * NoL * (1.0f - a2) + a2);
    return 0.5f / std::max(gv + gl, 1.0e-5f);
}

// GGX の D（HLSL の UnoV2D）。分母の下限 1e-7 は V1 と同じ（小さい alpha の針の頂点を a2/1e-7 で頭打ち）。球光 / 太陽の円盤は gain = (alpha/alpha')^2 を掛けるので下限も gain 倍に縮める。
inline float DGgx(float NoH, float alpha, float gain = 1.0f)
{
    const float a2 = alpha * alpha;
    const float d = NoH * NoH * (a2 - 1.0f) + 1.0f;
    return a2 / std::max(3.14159265f * d * d, 1.0e-7f * gain);
}

inline float AnalyticA(float mu, float roughness);   // 下で定義（BuildLutV2 の行 64 が使う）
inline float AnalyticB(float mu, float roughness);

inline float Hammersley1(std::uint32_t i)
{
    std::uint32_t b = i;
    b = (b << 16u) | (b >> 16u);
    b = ((b & 0x55555555u) << 1u) | ((b & 0xAAAAAAAAu) >> 1u);
    b = ((b & 0x33333333u) << 2u) | ((b & 0xCCCCCCCCu) >> 2u);
    b = ((b & 0x0F0F0F0Fu) << 4u) | ((b & 0xF0F0F0F0u) >> 4u);
    b = ((b & 0x00FF00FFu) << 8u) | ((b & 0xFF00FF00u) >> 8u);
    return static_cast<float>(static_cast<double>(b) * 2.3283064365386963e-10);
}

// (A, B) の数値積分（GGX の H を重要度サンプル。LUT のテクセル 1 個ぶん。GPU の IntegrateBRDF.hlsl の CSMainV2 と同じ手順）。
inline void IntegrateAB(float mu, float roughness, std::uint32_t numSamples, float& A, float& B)
{
    const float alpha = roughness * roughness, a2 = alpha * alpha;
    const float vx = std::sqrt(std::max(0.0f, 1.0f - mu * mu)), vz = mu;
    double sa = 0.0, sb = 0.0;
    // 層別の格子（u1 = GGX の CDF の中点、phi = 一様の中点。32 本の phi × numSamples/32 本の u1）。低食い違い列より滑らかに収束する
    //   （Hammersley だと 1024 サンプルで 0.01 ずれた）。numSamples は 32 の倍数。
    const std::uint32_t nPhi = 32u, nU = std::max(numSamples / nPhi, 1u);
    for (std::uint32_t iu = 0; iu < nU * nPhi; ++iu)
    {
        const std::uint32_t i = iu / nPhi, k = iu % nPhi;
        const float u1 = (static_cast<float>(i) + 0.5f) / static_cast<float>(nU), u2 = (static_cast<float>(k) + 0.5f) / static_cast<float>(nPhi);
        const float ch = std::sqrt((1.0f - u1) / (1.0f + (a2 - 1.0f) * u1));
        const float sh = std::sqrt(std::max(0.0f, 1.0f - ch * ch));
        const float phi = 6.28318530718f * u2;
        const float hx = sh * std::cos(phi), hz = ch;   // hy は VoH と L.z に効かない（V は xz 平面）
        const float voh = vx * hx + vz * hz;
        const float lz = 2.0f * voh * hz - vz;
        if (lz <= 0.0f || voh <= 0.0f) continue;
        const float w = 4.0f * VisSmithCorrelated(lz, mu, alpha) * lz * voh / std::max(hz, 1.0e-6f);
        const float fc = std::pow(1.0f - std::clamp(voh, 0.0f, 1.0f), 5.0f);
        sa += static_cast<double>(w) * (1.0 - fc);
        sb += static_cast<double>(w) * fc;
    }
    A = static_cast<float>(sa / (nU * nPhi));
    B = static_cast<float>(sb / (nU * nPhi));
}

// LUT v2 の CPU 版（64 x 66。a = シーンの方向アルベドは CPU の写しでは 0 のまま）。out は kLutV2W * kLutV2H 個。
//   numSamples の既定 32768 = GPU の CSMainV2 の 1024 x 32（4096 だと標本の揺れが 6e-3 出て、512 の基準との差 1e-3 を満たせない）。行ごとにスレッドへ割る（テスト用の CPU 版）。
inline void BuildLutV2(LutV2Texel* out, std::uint32_t numSamples = 32768)
{
    {
        const unsigned nThreads = std::clamp(std::thread::hardware_concurrency(), 1u, 8u);
        std::atomic<int> nextRow{0};
        auto worker = [&]() {
            for (int y = nextRow.fetch_add(1); y < 64; y = nextRow.fetch_add(1))
                for (int x = 0; x < 64; ++x)
                {
                    float A, B;
                    IntegrateAB((static_cast<float>(x) + 0.5f) / 64.0f, (static_cast<float>(y) + 0.5f) / 64.0f, numSamples, A, B);
                    out[y * kLutV2W + x] = {A, B, A + B, 0.0f};
                }
        };
        std::vector<std::thread> pool;
        for (unsigned i = 1; i < nThreads; ++i) pool.emplace_back(worker);
        worker();
        for (auto& t : pool) t.join();
    }
    // 行 64: roughness = x の A_avg / B_avg / E_1 の平均（2 mu 重みの中点則）。
    //   ★A_avg と B_avg は「光ごとの E_F(mu_i) に使う解析近似 AnalyticA / AnalyticB」の半球平均にする（LUT の本当の平均ではない）。
    //     光の側の E_F が解析近似なので、同じ近似の平均で割ると ∫(1 - E_F(mi)) cos dw / (1 - E_F,avg) がちょうど π になり、近似の誤差が白い炉に出ない。
    //   E_1 の平均（b）は本体の LUT の平均。
    for (int x = 0; x < 64; ++x)
    {
        const float r = (static_cast<float>(x) + 0.5f) / 64.0f;
        double a = 0, b = 0, e = 0;
        for (int i = 0; i < 256; ++i)
        {
            const float mu = (static_cast<float>(i) + 0.5f) / 256.0f;
            const double w = 2.0 * static_cast<double>(mu) / 256.0;
            a += w * AnalyticA(mu, r); b += w * AnalyticB(mu, r);
        }
        for (int i = 0; i < 64; ++i)
            e += 2.0 * ((i + 0.5) / 64.0) / 64.0 * out[x * kLutV2W + i].b;   // y = roughness の行 x、x = mu の列 i
        out[kLutV2AvgRow * kLutV2W + x] = {static_cast<float>(a), static_cast<float>(b), static_cast<float>(e), 0.0f};
    }
    for (int x = 0; x < 64; ++x) out[65 * kLutV2W + x] = {};
}

inline LutV2Texel LutV2Bilinear(const LutV2Texel* t, float u, float v)
{
    const float fx = u * kLutV2W - 0.5f, fy = v * kLutV2H - 0.5f;
    const int x0 = static_cast<int>(std::floor(fx)), y0 = static_cast<int>(std::floor(fy));
    const float tx = fx - static_cast<float>(x0), ty = fy - static_cast<float>(y0);
    auto at = [&](int x, int y) { return t[std::clamp(y, 0, kLutV2H - 1) * kLutV2W + std::clamp(x, 0, kLutV2W - 1)]; };
    const LutV2Texel a = at(x0, y0), b = at(x0 + 1, y0), c = at(x0, y0 + 1), d = at(x0 + 1, y0 + 1);
    auto mix = [&](float p, float q, float r, float s) { return (p * (1 - tx) + q * tx) * (1 - ty) + (r * (1 - tx) + s * tx) * ty; };
    return {mix(a.r, b.r, c.r, d.r), mix(a.g, b.g, c.g, d.g), mix(a.b, b.b, c.b, d.b), mix(a.a, b.a, c.a, d.a)};
}

// 光ごとの E_F(mu_i) 用の A, B の解析近似（tools/shading/brdf_v2_fit.py。mu と roughness の有理式。roughness 0.04..1 で当てた）。
inline float RatV2(const float (&c)[15], float m, float r)
{
    const float f[8] = {1.0f, m, r, m * r, m * m, r * r, m * m * r, m * r * r};
    float n = 0.0f, d = 1.0f;
    for (int i = 0; i < 8; ++i) n += c[i] * f[i];
    for (int i = 0; i < 7; ++i) d += c[8 + i] * f[i + 1];
    return n / std::max(d, 0.05f);
}
inline float AnalyticA(float mu, float roughness)
{
    static const float c[15] = {-0.120782378f, 3.20911388f, 2.65753124f, -18.9223994f, 27.5928381f, -1.54456685f, -29.6217810f, 18.9761540f,
                                 2.61262325f, 0.121918267f, -18.5495799f, 26.0221529f, 0.0157068389f, -24.9752514f, 21.9068114f};
    return std::clamp(RatV2(c, std::clamp(mu, 0.0f, 1.0f), std::clamp(roughness, 0.04f, 1.0f)), 0.0f, 1.0f);
}
inline float AnalyticB(float mu, float roughness)
{
    static const float c[15] = {1.00687664f, -2.26681848f, -1.09414045f, 2.19553611f, 1.2261351f, 0.40980452f, -0.8922996f, -0.59944291f,
                                 1.20854957f, 0.40241278f, -21.4072782f, 18.64634954f, 6.96790579f, -29.12346537f, 43.28952556f};
    return std::clamp(RatV2(c, std::clamp(mu, 0.0f, 1.0f), std::clamp(roughness, 0.04f, 1.0f)), 0.0f, 1.0f);
}

// 鏡面層の方向アルベド E_F = (F0 A + F90 B) (1 + F0 (1/E_1 - 1))（マルチスキャッタの補償込み）。F0=1 の E_1 は補償の分母だけ（層の合成の E には使わない）。
inline float LayerAlbedo(float F0, float F90, float A, float B, float E1)
{
    return (F0 * A + F90 * B) * (1.0f + F0 * (1.0f / std::max(E1, 0.05f) - 1.0f));
}
// 対称の albedo scaling（鏡面層の下の拡散）: kD = (1 - E_F(mo)) (1 - E_F(mi)) / (1 - E_F,avg)。
inline float SymmetricKd(float EFo, float EFi, float EFavg)
{
    return (1.0f - EFo) * (1.0f - EFi) / std::max(1.0f - EFavg, 1.0e-3f);
}

// ---- EON（Portsmouth, Kutz, Hill, JCGT 2025）の拡散。Fujii 型の単一散乱 + 相互反射のエネルギー補償 --------------------
//   単一散乱 f_ss = rho/pi * Af (1 + r s/t)、Af = 1/(1 + c1 r)、c1 = 1/2 - 2/(3 pi)。s = L.V - NoL NoV、t = s > 0 ? max(NoL, NoV) : 1。
//   方向アルベド E(mu) = Af (1 + r G(mu))（G(mu) = (1/pi)∫ s/t mu_i dw_i。多項式で近似。G(0) = c1 で掠める角度は 1）、半球平均 E_avg = Af (1 + r kEonGavg)。
//   多重散乱 f_ms = rho_ms/pi * (1 - E(mo)) (1 - E(mi)) / (1 - E_avg)、rho_ms = rho^2 E_avg / (1 - rho (1 - E_avg))（rho = 1 で全体のアルベドがちょうど 1）。
inline constexpr float kEonC1   = 0.28779340f;   // 1/2 - 2/(3 pi)
inline constexpr float kEonGavg = 0.07324890f;   // 2 ∫ G(mu) mu dmu（G の多項式から数値積分）
inline float EonG(float mu)
{
    const float x = 1.0f - std::clamp(mu, 0.0f, 1.0f);
    return (((0.05163484f * x - 0.28873711f) * x + 0.459733f) * x + 0.06617438f) * x;
}
inline float EonAf(float r) { return 1.0f / (1.0f + kEonC1 * r); }
inline float EonAlbedo(float mu, float r) { return EonAf(r) * (1.0f + r * EonG(mu)); }
inline float EonAvg(float r) { return EonAf(r) * (1.0f + r * kEonGavg); }
// f（cos を掛けない）。rho = 拡散の反射率。LoV = dot(L, V)。
inline float EonDiffuse(float rho, float r, float NoV, float NoL, float LoV)
{
    const float Af = EonAf(r);
    const float s = LoV - NoL * NoV;
    const float t = s > 0.0f ? std::max(std::max(NoL, NoV), 1.0e-4f) : 1.0f;
    const float fss = Af * (1.0f + r * s / t);
    const float Eo = EonAlbedo(NoV, r), Ei = EonAlbedo(NoL, r), Ea = EonAvg(r);
    const float rhoMs = rho * rho * Ea / std::max(1.0f - rho * (1.0f - Ea), 1.0e-4f);
    const float fms = rhoMs * (1.0f - Eo) * (1.0f - Ei) / std::max(1.0f - Ea, 1.0e-4f);
    return (rho * fss + fms) * 0.31830988618f;
}

// ---- 幾何法線の面より下の光を当てない（地平線の漏れ。HLSL の UnoV2GeoTerminator）-----------------------------
//   NgoL = dot(幾何法線, 光の向き)。-0.05 以下で 0、+0.05 以上で 1（その間は線形）。強さ k は 1 + k (g - 1)（k = 0 で恒等）。
inline float GeoTerminator(float NgoL, float k)
{
    const float g = std::clamp((NgoL + 0.05f) * 10.0f, 0.0f, 1.0f);
    return std::clamp(1.0f + k * (g - 1.0f), 0.0f, 1.0f);
}

// ---- 球光（Karis 2013 の representative point）と太陽の円盤 --------------------------------------------
//   鏡面の向きを反射ベクトルに最も近い光源上の点へ寄せ、広がった分の正規化 (alpha/alpha')^2 を掛ける。alpha' = saturate(alpha + r/(3d))。
inline float SphereLightAlphaPrime(float alpha, float radius, float dist)
{
    return std::clamp(alpha + radius / (3.0f * std::max(dist, 1.0e-4f)), 0.0f, 1.0f);
}
inline float SpecNormalization(float alpha, float alphaPrime)
{
    const float k = alpha / std::max(alphaPrime, 1.0e-4f);
    return k * k;
}
// 太陽の円盤: R が円盤（半角 theta、cos = cosT、sin = sinT）の中なら L、外なら縁の方向 cosT L + sinT normalize(R - (R.L) L)。
struct Vec3f { float x, y, z; };
inline Vec3f SunDiskSpecDir(Vec3f L, Vec3f R, float cosT, float sinT)
{
    const float rl = R.x * L.x + R.y * L.y + R.z * L.z;
    if (rl >= cosT) return L;
    const Vec3f p{R.x - rl * L.x, R.y - rl * L.y, R.z - rl * L.z};
    const float len = std::sqrt(p.x * p.x + p.y * p.y + p.z * p.z);
    if (len < 1.0e-6f) return L;
    const float inv = sinT / len;
    return {cosT * L.x + p.x * inv, cosT * L.y + p.y * inv, cosT * L.z + p.z * inv};
}
inline float SunAlphaPrime(float alpha, float sinTheta) { return std::clamp(alpha + sinTheta / 3.0f, 0.0f, 1.0f); }

// ---- VNDF（球冠。Dupuy & Benyoub 2023）: 見える法線の分布からの H のサンプル。PT_BRDF_V2 の等方 GGX の鏡面葉 ----------------
//   V = 局所座標（z = 法線）の視線。戻り値 = 局所の半ベクトル。pdf_L = D(H) G1(V) / (4 NoV)（H を反射した L の立体角の密度）。
inline Vec3f SampleVndfCap(Vec3f V, float alpha, float u1, float u2)
{
    Vec3f vh{alpha * V.x, alpha * V.y, V.z};
    const float il = 1.0f / std::sqrt(vh.x * vh.x + vh.y * vh.y + vh.z * vh.z);
    vh = {vh.x * il, vh.y * il, vh.z * il};
    const float phi = 6.28318530718f * u1;
    const float z = (1.0f - u2) * (1.0f + vh.z) - vh.z;
    const float sinT = std::sqrt(std::clamp(1.0f - z * z, 0.0f, 1.0f));
    const Vec3f nh{sinT * std::cos(phi) + vh.x, sinT * std::sin(phi) + vh.y, z + vh.z};
    const Vec3f h{alpha * nh.x, alpha * nh.y, std::max(0.0f, nh.z)};
    const float ih = 1.0f / std::sqrt(h.x * h.x + h.y * h.y + h.z * h.z);
    return {h.x * ih, h.y * ih, h.z * ih};
}
// 厳密 GGX の Smith G1（等方）。
inline float SmithG1(float NoX, float alpha)
{
    const float a2 = alpha * alpha;
    return 2.0f * NoX / std::max(NoX + std::sqrt(a2 + (1.0f - a2) * NoX * NoX), 1.0e-6f);
}

} // namespace dx12e::shadingv2
