// Lighting.hlsli - 共有ライティング定義
// PerFrame 定数バッファ（b1）と、点光源 / スポットライトの Cook-Torrance 累積。
// Forward.hlsl と ForwardSkinned.hlsl の両方から include し、レイアウトを一致させる。
// C++ 側 src/renderer/FrameConstants.h の FrameConstantsData と完全一致させること。

#ifndef LIGHTING_HLSLI
#define LIGHTING_HLSLI

#include "PBR.hlsli"
#include "BrdfExt.hlsli"
#include "ClusterCommon.hlsli"

#define NUM_CASCADES     4
#define MAX_SHADOW_SPOT  4   // 影を落とせるスポットライトの同時上限（castShadows かつカメラ近い順）
#define MAX_SHADOW_POINT 16  // 影を落とせるポイントライトの同時上限（6面/灯）。Application.h の kMaxShadowPoint と一致
#define SPOT_SHADOW_MAP_SIZE  1024.0  // Application.h の kSpotShadowMapSize
#define POINT_SHADOW_MAP_SIZE 512.0   // Application.h の kPointShadowMapSize

// ★MAX_POINT_LIGHTS / MAX_SPOT_LIGHTS（各 8）は撤廃した。ライトは
//   StructuredBuffer<ClusterLight>（t13）に point/spot 統合で最大 CLUSTER_MAX_SCENE_LIGHTS 灯入り、
//   クラスタードライティング（Forward+）で 1 クラスタあたり
//   CLUSTER_MAX_LIGHTS_PER_CLUSTER 灯まで評価される。
//   影マップの本数（MAX_SHADOW_SPOT / MAX_SHADOW_POINT）は据え置き＝
//   クラスタード化してもシャドウパスの描画回数は 1 回も減らないため（別問題として切り離す）。

// スポット/ポイント影サンプリング用（Forward.hlsl / ForwardSkinned.hlsl の両方で s1 を共有するため
// ここに一元化。CSM の g_shadowMap も同サンプラーを使う。
SamplerComparisonState g_shadowSampler       : register(s1);
Texture2DArray         g_spotShadowMap       : register(t9);   // ArraySize=MAX_SHADOW_SPOT
TextureCubeArray       g_pointShadowMap      : register(t10);  // NumCubes=MAX_SHADOW_POINT

// クラスタードライティング（RootSignature::kSlotClusterSRV = slot 11 のテーブル先頭 3 本）。
// ★同じテーブルの続き 4 本（t18..t21）はデカール（計画06）の予約枠。
//   このファイルで宣言していないので DXC は t13..t15 しか要求しない。
StructuredBuffer<ClusterLight> g_clusterLights     : register(t13);
StructuredBuffer<uint>         g_clusterLightIndex : register(t14);  // 固定ストライド 128/クラスタ
StructuredBuffer<uint>         g_clusterLightCount : register(t15);
// クラスタードを使わないビュー（副ビュー / 正射 / render_clustered=0）の「効くライトの添字」リング（t50。同じテーブルの 28 本目）。
// CPU がビューごとに視錐台と交わる最大 64 灯を選んで書く（renderer/FallbackLightSelect.h）。base / 灯数は PfSlot::FallbackLight
// （_clusterReserved[24]: x=base y=灯数 z=有効）。z が 0 のとき（サムネイル / プレビューなど）は従来どおり先頭 64 灯。
StructuredBuffer<uint>         g_fallbackLightIndex : register(t50);

// DDGI の irradiance アトラス（同じ slot11 テーブルの 8 本目 = デカール予約枠の次）。
// ★無効時は 1x1 黒ダミーが貼られる（ディスクリプタが未初期化だとデバッグレイヤが落とす）。
//   読むかどうかは ddgiOrigin.w > 0 で判断する。s5 は DDGI 専用の LINEAR CLAMP 静的サンプラ
//   （s2 は Forward.hlsl が g_iblSampler として使っているので同じ register を二重宣言できない）。
Texture2D<float4> g_ddgiIrradiance : register(t22);
// 距離モーメント（.r=平均距離 / .g=二乗平均）。Chebyshev 可視性テスト用（段階2）。
Texture2D<float2> g_ddgiDistance   : register(t23);
SamplerState      g_ddgiSampler    : register(s5);
// プローブデータ（GI モード New: xyz = 再配置オフセット / w = 状態）。slot11 テーブルの 10 本目。
// ★Legacy / DDGI 無効のときは 1x1 黒ダミー。読むかどうかは giParams.x（GI モード New）で決める。
Texture2D<float4> g_ddgiProbeData  : register(t30);
#define DDGI_PROBEDATA_LOAD(t) g_ddgiProbeData.Load(int3(int2(t), 0))

// スポットのクッキー（Light Function 相当）と IES プロファイル（同じ slot11 テーブルの t31 / t32）。
// 灯の cookieIndex / iesIndex が -1 の間は一切読まない（絵は従来とビット一致）。LightCookieSystem が埋める。
//   クッキー: 256x256 sRGB の Texture2DArray（スライス = cookieIndex）。UV はスポット軸から見た tan / tan(外側半角)。
//   IES    : R16F、幅 256 = 光軸からの角度 0..180°、高さ 8 = IES ファイルの行。最大 1.0 に正規化済み（強度の倍率）。
Texture2DArray<float4> g_lightCookie : register(t31);
Texture2D<float>       g_lightIes    : register(t32);
#define LIGHT_IES_SAMPLES 256.0
#define LIGHT_IES_ROWS    8.0

// コンタクトシャドウ RT（t11）。RGBA8: R=太陽 / G,B,A=ローカル光（ClusterLight.contactChannel = 1..3）。
// 太陽だけ読む経路は .r。ローカル光の読み出しは contactLocalOn（PerFrame の _clusterReserved[8].x）が立っているときだけ。
Texture2D<float4> g_contactShadow : register(t11);
#include "../ddgi/DdgiCommon.hlsli"

// PerFrame constants (b1)
// CSM 対応で lightViewProj(64B) を cascadeViewProj[4](256B) + cascadeSplitsView(16B) + shadowParams(16B) へ拡張。
// IBL 対応で iblParams(16B) を追加。スポット/ポイント影対応で shadowIndex・spotShadowMatrix[]・
// spotShadowTexel/pointShadowNear を追加。コンタクトシャドウ対応で末尾に 16B を追加。
// C++ src/renderer/FrameConstants.h の FrameConstantsData(1600B) とバイト単位で一致させること。
// ★CPU 側の正本は src/renderer/FrameConstants.h（FrameConstantsData。_clusterReserved の番号は PfSlot）。変えるときは両方を同時に。
cbuffer PerFrameConstants : register(b1)
{
    float4x4 view;                               // 64B  (offset   0)
    float4x4 proj;                               // 64B  (offset  64)
    float3   lightDir;        float time;        // 16B  (offset 128)
    float3   lightColor;      float ambientStrength; // 16B (offset 144)
    float4x4 cascadeViewProj[NUM_CASCADES];      // 256B (offset 160)
    float4   cascadeSplitsView;                  // 16B  (offset 416)  各カスケード遠端の view 空間深度(正値) .x..w
    float4   shadowParams;                       // 16B  (offset 432)  .x=1/shadowMapSize .y=depthBias .z=blendBand .w=showCascadeDebug
    float3   cameraPos;       float aoEnabled;   // 16B  (offset 448)  aoEnabled: 1=実AOを読む, 0=AO読まず ao=1
    uint     numPointLights;  uint  numSpotLights;   // ← 統計/デバッグ用に名前だけ残す（シェーダは読まない）
    float    spotShadowTexel; float pointShadowNear;          // 16B (offset 464)
    // ▼ クラスタードライティング 64B (offset 480)。旧 pointLights[8](256B)/spotLights[8](512B) の跡地。
    float4   clusterParams;    // (offset 480) .x=zNear .y=zFar(クラスタ用) .z=sliceScale .w=sliceBias
    float4   clusterGrid;      // (offset 496) .x=gridX .y=gridY .z=gridZ .w=クラスタード有効(1/0)
    float4   clusterViewport;  // (offset 512) .xy=ビューポート原点(RT px) .zw=(gridX/vpW, gridY/vpH)
    float4   clusterExtra;     // (offset 528) .x=総灯数 .y=maxLightsPerCluster .z=デバッグ表示 .w=予約
    // ▼ PCSS（ソフトシャドウ。計画03）16B (offset 544)。_clusterReserved の先頭 1 本を削って作った。
    //   .x = tan(太陽の角半径)。**0 なら PCSS 無効＝従来の 3x3 PCF**（絵はビット一致）
    //   .y = 半影の上限（テクセル数）  .z = 時間ディザの位相（TAA 無効時は 0）
    //   .w = ブロッカー探索半径（テクセル数）
    float4   pcssParams;                          // 16B  (offset 544)
    // ▼ DDGI（world-space 拡散間接光。計画09 Step 6 / 段階1）48B (offset 560)。
    //   _clusterReserved を 3 本削って作った＝総サイズも既存オフセットも 1 バイトも動かない。
    //   ★ddgiOrigin.w（強さ）が 0 なら g_ddgiIrradiance を一切読まず従来経路（絵はビット一致）。
    //     SSR/SSGI と違いワールド座標からの Sample なので、範囲外 Load の自動ゼロが効かない。
    float4   ddgiOrigin;                          // 16B  (offset 560) .xyz=格子の原点 .w=有効(1/0)
    float4   ddgiSpacing;                         // 16B  (offset 576) .xyz=プローブ間隔 .w=法線バイアス(m)
    float4   ddgiCounts;                          // 16B  (offset 592) .xyz=各軸のプローブ数（1 カスケードぶん）.w=カスケード数（GI モード New。0/1 = 固定ボリューム）
    float4   _clusterReserved[34];                // 544B (offset 608..1151) 予約（[0..1] = 植生の風）
    // ▼ 反射プローブ 16B (offset 1152)。_clusterReserved の末尾 1 本を削って作った＝総サイズも他のオフセットも動かない。
    //   .x=プローブ数（0 なら t33/t34 を読まない＝従来と同じ絵） .y=最大ミップ .z=Multi-bounce AO(1/0) .w=予約
    float4   reflProbeParams;                     // 16B  (offset 1152)
    // ▼ DDGI のカスケード（GI S4。GI モード New のカメラ追従スクロール格子 + 2 カスケード）48B (offset 1168)。_clusterReserved の末尾 3 本を削って作った。
    //   Legacy / 固定ボリュームでは scroll=0・ddgiCounts.w=0/1 ＝従来の値（ビット一致）。
    float4   ddgiC1;                              // 16B  (offset 1168) .xyz=カスケード 1 の窓の原点 .w=カスケード 1 のプローブ間隔
    float4   ddgiScroll0;                         // 16B  (offset 1184) .xyz=カスケード 0 の記憶領域のずらし（整数）
    float4   ddgiScroll1;                         // 16B  (offset 1200) .xyz=カスケード 1 の記憶領域のずらし（整数）
    // ▼ GI モード（シーン単位。GI_FOUNDATION_DESIGN）32B (offset 1216)。_clusterReserved の末尾 2 本を削って作った。
    //   ★giParams.x が 0（Legacy）なら下の New 用の経路は一切走らず、絵はビット一致。
    float4   giParams;                            // 16B  (offset 1216) .x=GI モード New(1/0) .y=視線バイアス(m) .z=法線バイアス(m) .w=鏡面の空遮蔽の強さ
    float4   giParams2;                           // 16B  (offset 1232) 予約（SSGI のミス → DDGI は giParams.x を見る）
    float4x4 spotShadowMatrix[MAX_SHADOW_SPOT];   // 256B (offset 1248)
    // ▼ IBL 制御 16B (offset 1504)
    float  iblIntensity;     // IBL 拡散/反射の全体スケール
    float  maxPrefilterMip;  // prefiltered cube の最大 mip index（=4.0）
    uint   hasIBL;           // 1=IBL テクスチャ有効, 0=従来 ambient フォールバック
    float  skyboxIntensity;  // skybox 描画/反射の明るさ
    // ▼ コンタクトシャドウ制御 16B (offset 1520)
    float  contactShadowEnabled;  // 1=実テクスチャ(t11)を読む, 0=読まず 1.0（白ダミー 1x1 の範囲外 Load 対策）
    // ▼ 法線マップフィルタリング（旧 _csPad の 12B をそのまま使う＝レイアウトは 1 バイトも動かない）
    //   .x=強さ(0 で完全に恒等) .y=α に足せる量の上限 .z=幾何法線へ寄せる強さ
    float3 normalFilterParams;
    // ▼ DDGI のカスケード 2 / 3（末尾追記 64B。既存のオフセットは 1 バイトも動かない）。ddgiCounts.w = カスケード数。
    //   カスケードが 2 以下 / 固定ボリューム / Legacy では 0（読まない）。
    float4   ddgiC2;                              // 16B  (offset 1536) .xyz=カスケード 2 の窓の原点 .w=間隔
    float4   ddgiScroll2;                         // 16B  (offset 1552) .xyz=カスケード 2 の記憶領域のずらし（整数）
    float4   ddgiC3;                              // 16B  (offset 1568)
    float4   ddgiScroll3;                         // 16B  (offset 1584)
};                                               // total = 1600B

// テクスチャのミップバイアス（時間方向アップスケーラ）。内部解像度 < 出力（DLSS Quality など）のときだけ
// log2(内部/出力) の負の値が入り、それ以外は 0 ＝ SampleBias(…, 0) は Sample と同じ結果。
// C++ 側は Application::m_texMipBias（RenderView が _clusterReserved[8].y へ書く。主ビュー以外は 0）。
#define UNO_TEX_MIP_BIAS (_clusterReserved[8].y)

// DDGI の拡散間接光。PerFrame のパラメータで包んだだけの薄いラッパ。
// 戻り値は IBL の irradiance キューブと同じ単位（コサイン加重の平均放射輝度）なので、
// ★足すのではなく「置き換える」こと。足すと同じ光を二重に数える（SSGI と同じ理屈）。
// confidence は格子の境界フェード。無効時は 0 なので lerp が恒等になる。
float3 SampleDdgi(float3 worldPos, float3 N, out float confidence)
{
    confidence = 0.0;
    if (ddgiOrigin.w <= 0.0) return float3(0.0, 0.0, 0.0);   // OFF なら 1 テクセルも読まない
    // ★intensity はここでは掛けない。BlendCS がアトラスへ書く時点で既に掛かっている
    //   （DdgiProbeUpdate.hlsl の `irradiance *= gDdgi.intensity`）。掛けると 2 乗になる。
    return DdgiSampleIrradiance(g_ddgiIrradiance, g_ddgiDistance, g_ddgiSampler, worldPos, N,
                                ddgiOrigin.xyz, ddgiSpacing.xyz,
                                uint3(ddgiCounts.xyz), ddgiSpacing.w, confidence);
}

// GI モード New の DDGI サンプル（フォワード用）。
//   irrN  : 法線方向の irradiance（拡散。IBL と同じ単位）
//   irrR  : 反射方向の irradiance（遮蔽された空の反射を粗く近似する）
//   skyVisR: 反射方向の空の可視率（0 = 空が見えない / 1 = 丸見え）
//   conf  : 格子の境界フェード（範囲外 0。壁の中の 8 個とも無効なら 0）
struct DdgiNewSample
{
    float3 irrN;
    float3 irrR;
    float  skyVisR;
    float  conf;
};

DdgiNewSample SampleDdgiNew(float3 worldPos, float3 N, float3 V, float3 R)
{
    DdgiNewSample o;
    o.irrN = float3(0.0, 0.0, 0.0);
    o.irrR = float3(0.0, 0.0, 0.0);
    o.skyVisR = 1.0;
    o.conf = 0.0;
    if (ddgiOrigin.w <= 0.0 || giParams.x <= 0.5) return o;
    const uint3 counts = uint3(ddgiCounts.xyz);
    const uint  nCasc  = max(uint(ddgiCounts.w), 1u);                 // カスケード数（固定ボリュームは 1）
    const uint3 atlasCounts = uint3(counts.x, counts.y, counts.z * nCasc);
    const uint  perCasc = counts.x * counts.y * counts.z;
    const DdgiVol v0 = DdgiMakeVol(ddgiOrigin.xyz, ddgiSpacing.xyz, counts, int3(ddgiScroll0.xyz), 0u);
    const DdgiVol v1 = DdgiMakeVol(ddgiC1.xyz, ddgiC1.www, counts, int3(ddgiScroll1.xyz), perCasc);
    const DdgiVol v2 = DdgiMakeVol(ddgiC2.xyz, ddgiC2.www, counts, int3(ddgiScroll2.xyz), perCasc * 2u);
    const DdgiVol v3 = DdgiMakeVol(ddgiC3.xyz, ddgiC3.www, counts, int3(ddgiScroll3.xyz), perCasc * 3u);
    // camDir は「カメラ → 点」＝ -V
    const DdgiNewResult r = DdgiSampleNew(g_ddgiIrradiance, g_ddgiDistance, g_ddgiSampler, worldPos, N, -V, R, true,
                                          v0, v1, v2, v3, nCasc, atlasCounts, giParams.y, giParams.z);
    o.conf = r.conf;
    if (r.conf <= 0.0) return o;
    // giParams2.w = DDGI の内部単位 → シーンの単位への倍率（従来単位は 1。物理ライティング単位は 1/kClassicUnitScale）
    o.irrN = r.irrN * giParams2.w;
    o.irrR = r.irrR * giParams2.w;
    o.skyVisR = r.skyVisR;
    return o;
}

// スポットライト影: spotShadowMatrix[idx] で射影し 3x3 PCF（CSM の SampleCascade と同じ流儀）。
float SampleSpotShadow(int idx, float3 worldPos)
{
    float4 clip = mul(float4(worldPos, 1.0), spotShadowMatrix[idx]);
    if (clip.w <= 0.0) return 1.0;
    float3 ndc = clip.xyz / clip.w;
    float2 uv = ndc.xy * 0.5 + 0.5;
    uv.y = 1.0 - uv.y;
    if (any(uv < 0.0) || any(uv > 1.0)) return 1.0;

    float current = ndc.z - shadowParams.y;
    float texel = spotShadowTexel;
    float s = 0.0;
    [unroll]
    for (int y = -1; y <= 1; ++y)
        [unroll]
        for (int x = -1; x <= 1; ++x)
            s += g_spotShadowMap.SampleCmpLevelZero(g_shadowSampler,
                float3(uv + float2(x, y) * texel, (float)idx), current);
    return s / 9.0;
}

// ポイントライト影（旧・硬い 1 タップ）。比較用に残す（呼ぶのは LOCAL_SHADOW_HARD を定義したときだけ）。
// fromLight = worldPos - lightPos（ライトからピクセルへの方向、正規化不要）。range = ライトのrange(=far)。
float SamplePointShadow(int idx, float3 fromLight, float range)
{
    float dist = max(max(abs(fromLight.x), abs(fromLight.y)), abs(fromLight.z));
    float n = pointShadowNear;
    float f = max(range, n + 0.01);
    // 透視深度の再構成: z = f/(f-n) - (f*n)/(f-n)/dist  (D3D の 0..1 深度規約, LH)
    float current = (f / (f - n)) - (f * n) / (f - n) / max(dist, 0.0001) - shadowParams.y;
    return g_pointShadowMap.SampleCmpLevelZero(g_shadowSampler,
        float4(fromLight, (float)idx), current);
}

// ===== ローカルライトの柔らかい影（2026-11-06）=====
// UE の Virtual Shadow Map + SourceRadius に相当する見た目を、影マップの PCSS で出す。
//   1) 法線方向オフセット（1 テクセルぶん。グレージング角ほど大きく）でアクネと影の浮きを同時に抑える。
//      深度バイアスは従来の 1/4 だけ残す（オフセットが主役）。
//   2) ブロッカー探索 8 タップ → 平均遮蔽距離 dB。半影の角度 = r·(dR-dB)/(dB·dR)（光源の半径 r）。
//      接地点ではくっきり、遮蔽物から離れるほどぼける（コンタクトハードニング）。
//   3) フィルタ 12 タップ（Vogel 円盤・画素ごとに回転・TAA の位相で毎フレーム回す）。
// r = ClusterLight の _pad（= PointLight/SpotLight::sourceRadius[m]）。0 の灯も最低 2cm として扱う
// （0 = 完全な点光源は現実に無く、1 タップの硬い縁はギザギザにしか見えない）。
// ★ブロッカー探索は比較なしの深度を読む。サンプラは DDGI 用の LINEAR CLAMP(s5) を借りる
//   （ルートシグネチャの静的サンプラを増やさないため。線形補間した深度は平均を取るので害がない）。
#define LS_BLOCKER_TAPS 8
#define LS_FILTER_TAPS  12
#define LS_MIN_SOURCE_RADIUS 0.02

float2 LsVogel(int i, int n, float phi)
{
    float r = sqrt((i + 0.5) / (float)n);
    float t = i * 2.39996323 + phi;
    float sn, cs;
    sincos(t, sn, cs);
    return float2(r * cs, r * sn);
}
float LsIgn(float2 px)
{
    return frac(52.9829189 * frac(dot(px, float2(0.06711056, 0.00583715))));
}
// 0..1 の透視深度 → 線形距離（near=n, far=f。LH・標準 Z）
float LsLinearDepth(float z, float n, float f)
{
    return (f * n) / max(f - z * (f - n), 1.0e-5);
}

float SamplePointShadowSoft(int idx, float3 worldPos, float3 N, float3 lightPos, float range,
                            float srcR, float2 svPos)
{
    const float n = pointShadowNear;
    const float f = max(range, n + 0.01);
    const float texelAng = 2.0 / POINT_SHADOW_MAP_SIZE;          // キューブ面の中央で 1 テクセルが張る角[rad]

    float3 toP   = worldPos - lightPos;
    float  dist  = max(length(toP), 1.0e-4);
    float  NdotL = saturate(dot(N, -toP / dist));
    float3 p     = worldPos + N * (dist * texelAng) * (1.0 + 2.0 * (1.0 - NdotL));
    float3 fl    = p - lightPos;
    float  dR    = max(max(abs(fl.x), abs(fl.y)), abs(fl.z));    // キューブの深度は主軸の距離
    float  zRecv = (f / (f - n)) - (f * n) / (f - n) / max(dR, 1.0e-4) - shadowParams.y * 0.25;

    float3 dir = normalize(fl);
    float3 up  = (abs(dir.y) < 0.99) ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
    float3 T   = normalize(cross(up, dir));
    float3 B   = cross(dir, T);
    const float phi = (LsIgn(svPos) + pcssParams.z) * 6.28318531;
    const float r   = max(srcR, LS_MIN_SOURCE_RADIUS);

    // ブロッカー探索（光源の見かけの大きさぶん。最低 2 テクセル、最大 24 テクセル）
    const float searchAng = clamp(r / max(dR, 0.05), 2.0 * texelAng, 24.0 * texelAng);
    float bSum = 0.0, bCnt = 0.0;
    [unroll]
    for (int i = 0; i < LS_BLOCKER_TAPS; ++i)
    {
        float2 o = LsVogel(i, LS_BLOCKER_TAPS, phi) * searchAng;
        float  z = g_pointShadowMap.SampleLevel(g_ddgiSampler, float4(dir + T * o.x + B * o.y, (float)idx), 0).r;
        if (z < zRecv) { bSum += LsLinearDepth(z, n, f); bCnt += 1.0; }
    }
    if (bCnt < 0.5) return 1.0;                                  // 遮蔽物なし（日向の大半はここで抜ける）

    const float dB     = bSum / bCnt;
    const float penAng = clamp(r * max(dR - dB, 0.0) / max(dB * dR, 1.0e-4), 1.0 * texelAng, 32.0 * texelAng);

    float s = 0.0;
    [unroll]
    for (int j = 0; j < LS_FILTER_TAPS; ++j)
    {
        float2 o = LsVogel(j, LS_FILTER_TAPS, phi + 1.7) * penAng;
        s += g_pointShadowMap.SampleCmpLevelZero(g_shadowSampler, float4(dir + T * o.x + B * o.y, (float)idx), zRecv);
    }
    return s / (float)LS_FILTER_TAPS;
}

// スポット版。半影の角度は点光源と同じ式で求め、影マップの uv へは「中心で 1rad = 1/(2·tan(半画角))」で直す。
float SampleSpotShadowSoft(int idx, float3 worldPos, float3 N, float3 Ldir, float dist, float range,
                           float cosOuter, float srcR, float2 svPos)
{
    // C++ 側の画角 = 外コーン角×2×1.02（ApplicationRender.cpp のスポット影スロット割当）
    const float outer   = acos(clamp(cosOuter, -1.0, 1.0)) * 1.02;
    const float tanHalf = clamp(tan(min(outer, 1.48)), 0.05, 12.0);
    const float texelUV = 1.0 / SPOT_SHADOW_MAP_SIZE;
    const float uvPerRad = 0.5 / tanHalf;

    float NdotL = saturate(dot(N, Ldir));
    float texelWorld = 2.0 * dist * tanHalf * texelUV;
    float3 p = worldPos + N * texelWorld * (1.0 + 2.0 * (1.0 - NdotL));

    float4 clip = mul(float4(p, 1.0), spotShadowMatrix[idx]);
    if (clip.w <= 0.0) return 1.0;
    float3 ndc = clip.xyz / clip.w;
    float2 uv = ndc.xy * 0.5 + 0.5;
    uv.y = 1.0 - uv.y;
    if (any(uv < 0.0) || any(uv > 1.0)) return 1.0;

    const float n = 0.1;
    const float f = max(range, 0.2);
    const float zRecv = ndc.z - shadowParams.y * 0.25;
    const float dR = clip.w;                                     // LH 透視の w = ライト空間の奥行き
    const float phi = (LsIgn(svPos) + pcssParams.z) * 6.28318531;
    const float r   = max(srcR, LS_MIN_SOURCE_RADIUS);

    const float searchUV = clamp(r / max(dR, 0.05) * uvPerRad, 2.0 * texelUV, 24.0 * texelUV);
    float bSum = 0.0, bCnt = 0.0;
    [unroll]
    for (int i = 0; i < LS_BLOCKER_TAPS; ++i)
    {
        float2 o = LsVogel(i, LS_BLOCKER_TAPS, phi) * searchUV;
        float  z = g_spotShadowMap.SampleLevel(g_ddgiSampler, float3(uv + o, (float)idx), 0).r;
        if (z < zRecv) { bSum += LsLinearDepth(z, n, f); bCnt += 1.0; }
    }
    if (bCnt < 0.5) return 1.0;

    const float dB    = bSum / bCnt;
    const float penUV = clamp(r * max(dR - dB, 0.0) / max(dB * dR, 1.0e-4) * uvPerRad, 1.0 * texelUV, 32.0 * texelUV);

    float s = 0.0;
    [unroll]
    for (int j = 0; j < LS_FILTER_TAPS; ++j)
    {
        float2 o = LsVogel(j, LS_FILTER_TAPS, phi + 1.7) * penUV;
        s += g_spotShadowMap.SampleCmpLevelZero(g_shadowSampler, float3(uv + o, (float)idx), zRecv);
    }
    return s / (float)LS_FILTER_TAPS;
}

// スポットのクッキー × IES の倍率。dirFromLight = ライトから見た表面点の方向（正規化済み）。
float3 SpotCookieIesFactor(ClusterLight L, float3 dirFromLight)
{
    float3 m = 1.0;
    const float cz = dot(dirFromLight, L.direction);
    if (L.cookieIndex >= 0.0 && cz > 0.01)
    {
        const float3 right = L.axisRight;
        const float3 up    = cross(L.direction, right);
        const float2 p  = float2(dot(dirFromLight, right), dot(dirFromLight, up)) / (cz * max(L.cookieTanOuter, 1.0e-3));
        const float2 uv = float2(p.x, -p.y) * 0.5 + 0.5;
        const float3 c  = g_lightCookie.SampleLevel(g_ddgiSampler, float3(uv, L.cookieIndex), 0).rgb;
        m = lerp(1.0.xxx, c, L.cookieStrength);
    }
    if (L.iesIndex >= 0.0)
    {
        const float theta = acos(clamp(cz, -1.0, 1.0)) * (1.0 / 3.14159265);   // 0..1 = 0..180°
        const float2 iuv  = float2((theta * (LIGHT_IES_SAMPLES - 1.0) + 0.5) / LIGHT_IES_SAMPLES,
                                   (L.iesIndex + 0.5) / LIGHT_IES_ROWS);
        m *= g_lightIes.SampleLevel(g_ddgiSampler, iuv, 0);
    }
    return m;
}

// 1 灯ぶんの Cook-Torrance 寄与。L は正規化済みでライトへ向かうベクトル、
// radiance はライト色（減衰・コーン・影を乗じたもの）。
// specScale = マルチスキャッタの補償係数（1 なら従来と同じ値。x * 1.0 は IEEE で x のまま）。
float3 ShadePunctualMS(float3 N, float3 V, float3 L, float3 radiance,
                       float3 albedo, float3 F0, float metallic, float roughness, float3 specScale)
{
    float3 H = normalize(V + L);
    float  NdotV = max(dot(N, V), 0.001);
    float  NdotL = max(dot(N, L), 0.0);

    float  NDF = DistributionGGX(N, H, roughness);
    float  G   = GeometrySmith(N, V, L, roughness);
    float3 F   = FresnelSchlick(max(dot(H, V), 0.0), F0);

    float3 kD   = (1.0 - F) * (1.0 - metallic);
    float3 spec = (NDF * G * F) / (4.0 * NdotV * NdotL + 0.0001);

    return (kD * albedo / PI + spec * specScale) * radiance * NdotL;
}

float3 ShadePunctual(float3 N, float3 V, float3 L, float3 radiance,
                     float3 albedo, float3 F0, float metallic, float roughness)
{
    return ShadePunctualMS(N, V, L, radiance, albedo, F0, metallic, roughness, float3(1.0, 1.0, 1.0));
}

// ===== UNO_SHADING_V2（W1-C5 LS-01 x MH-3a。-D UNO_SHADING_V2=1 の .cso とグラフ材質の実行時コンパイルだけ）=====
//   マイクロシャドウ / 地平線オクルージョン / GTSO。CPU 側の写しと式の説明は src/renderer/ShadingV2Math.h。
//   フラグは PfSlot::ShadingV2（_clusterReserved[2]）。x = shadingFlags（asuint）、y = microShadowK、z = horizonK。
//   V1 の .cso は UNO_SHADING_V2 を定義しないので、この区画は 1 命令も入らない（DXIL 不変）。
// 本体（UnoV2* の関数とフラグ定数）は BrdfV2.hlsli（W2-C3 で移動。式は 1 文字も変えていない）。
#include "BrdfV2.hlsli"

// ===== 拡張シェーディングの文脈（1 画素ぶん。UnoShadeLighting が作り、直接光の全灯で使い回す）=====
//   flags = 0 かつ msComp = 1 なら UnoShadePunctualCtx は ShadePunctual と同じ値（既存の材質は絵が変わらない）。
struct UnoBrdfCtx
{
    float3 albedo;
    float3 F0;
    float  F90;
    float  metallic;
    float  roughness;
    float3 msComp;        // マルチスキャッタの補償（直接光の G の E = LUT .a から。1 = 無効）
    uint   flags;         // UNO_EXT_COAT | UNO_EXT_ANISO | UNO_EXT_SHEEN（UNO_EXT_SPECULAR は F0/F90 に畳み済み）
    // 異方性
    float3 anisoT;
    float3 anisoB;
    float  at;
    float  ab;
    // シーン
    float3 sheenColor;
    float  sheenRoughness;
    float  sheenScaleV;   // 下層の減衰 1 - max3(sheenColor)·E_sheen(N·V)
    // クリアコート
    float3 Nc;            // コートの法線（法線マップを掛けない幾何法線）
    float  coat;
    float  coatRoughness;
    float  coatAttenV;    // 下層の減衰 1 - coat·Fc(Nc·V)
    float  coatMs;        // コートのマルチスキャッタ補償（F0 = 0.04）
#ifdef UNO_SHADING_V2
    // W1-C5: ローカル光のマイクロシャドウ用（0 埋めの既定 = microK 0 = 何もしない）
    float  v2Ao;          // 材質 AO のみ（SSAO は含めない）
    float  v2MicroK;      // マイクロシャドウの強さ（機能 OFF のとき 0）
    // W2-C9: BRDF v2（0 = V1 の式。UnoShadeLighting が UnoV2BrdfFlags() を入れる）
    uint   v2Brdf;
    float3 v2EFo;         // 視線側の鏡面層の方向アルベド E_F(mu_o)（LUT v2 から）
    float3 v2EFavg;       // E_F,avg = F0 A_avg + F90 B_avg
    // W2-C9: 幾何法線の面より下の光を当てない（地平線の漏れ。強さ 0 = 何もしない）
    float3 v2Ng;          // 視線側へ向けた幾何法線
    float  v2GeoK;
#endif
};

UnoBrdfCtx UnoBrdfCtxDefault(float3 albedo, float3 F0, float metallic, float roughness)
{
    UnoBrdfCtx c = (UnoBrdfCtx)0;
    c.albedo = albedo; c.F0 = F0; c.F90 = 1.0; c.metallic = metallic; c.roughness = roughness;
    c.msComp = float3(1.0, 1.0, 1.0);
    c.flags = 0u;
    c.anisoT = float3(1.0, 0.0, 0.0); c.anisoB = float3(0.0, 1.0, 0.0); c.at = 1.0; c.ab = 1.0;
    c.sheenScaleV = 1.0;
    c.Nc = float3(0.0, 0.0, 1.0);
    c.coatAttenV = 1.0; c.coatMs = 1.0;
    return c;
}

#ifdef UNO_SHADING_V2
// W2-C9: BRDF v2 の 1 灯ぶん。式は BrdfV2.hlsli（ここは呼び出しと、拡張（異方性 / シーン / コート）の重ね方だけ）。
//   L = 拡散の向き（光源の中心）/ Ls = 鏡面の向き（球光 / 太陽の円盤は反射ベクトルに最も近い点。点光源は L と同じ）/ specGain = 正規化 (alpha/alpha')^2（点光源は 1）。
float3 UnoShadePunctualCtxV2(float3 N, float3 V, float3 L, float3 Ls, float specGain, float3 radiance, UnoBrdfCtx c)
{
    const float NdotV  = max(dot(N, V), 0.001);
    const float NdotL  = max(dot(N, L), 0.0);
    const float NdotLs = max(dot(N, Ls), 0.0);
    const float3 Hd = normalize(V + L);
    const float3 Hs = normalize(V + Ls);
    const float VoHd = max(dot(Hd, V), 0.0);
    const float VoHs = max(dot(Hs, V), 0.0);
    const float NoHd = max(dot(N, Hd), 0.0);
    const float alpha = c.roughness * c.roughness;
    float3 o;
    [branch] if ((c.flags & UNO_EXT_ANISO) != 0u)
    {
        // 異方性の鏡面は V1 の式（球光 / 円盤の代表点は使わない）。拡散だけ V2。
        const float3 F = UnoBxFresnel(c.F0, c.F90, VoHd);
        const float D = UnoBxD_GGXAniso(NoHd, dot(c.anisoT, Hd), dot(c.anisoB, Hd), c.at, c.ab);
        const float G = UnoBxG1Aniso(max(dot(N, V), 0.0), dot(c.anisoT, V), dot(c.anisoB, V), c.at, c.ab)
                      * UnoBxG1Aniso(NdotL, dot(c.anisoT, L), dot(c.anisoB, L), c.at, c.ab);
        const float3 spec = (D * G * F) / (4.0 * NdotV * NdotL + 0.0001);
        o = (UnoV2Diffuse(NdotV, NdotL, dot(L, V), VoHd, c.albedo, c.F0, c.F90, c.metallic, c.roughness, c.v2EFo, c.v2EFavg, c.v2Brdf)
             + spec * c.msComp) * NdotL;
    }
    else
    {
        const float3 F = UnoBxFresnel(c.F0, c.F90, VoHs);
        const float3 spec = UnoV2Specular(NdotV, NdotLs, max(dot(N, Hs), 0.0), F, alpha, specGain, c.v2Brdf);
        o = UnoV2Diffuse(NdotV, NdotL, dot(L, V), VoHd, c.albedo, c.F0, c.F90, c.metallic, c.roughness, c.v2EFo, c.v2EFavg, c.v2Brdf) * NdotL
          + spec * c.msComp * NdotLs;
    }
    [branch] if ((c.flags & UNO_EXT_SHEEN) != 0u)
    {
        const float Ds = UnoBxD_Charlie(c.sheenRoughness, NoHd);
        const float Vs = UnoBxV_Charlie(NdotL, NdotV, c.sheenRoughness);
        o = o * c.sheenScaleV + c.sheenColor * (Ds * Vs * NdotL);
    }
    [branch] if ((c.flags & UNO_EXT_COAT) != 0u)
    {
        const float NcL = max(dot(c.Nc, L), 0.0);
        const float NcV = max(dot(c.Nc, V), 0.001);
        const float NcH = max(dot(c.Nc, Hd), 0.0);
        const float Fc  = 0.04 + 0.96 * pow(saturate(1.0 - VoHd), 5.0);
        const float Dc  = UnoBxD_GGX(NcH, c.coatRoughness);
        const float Gc  = UnoBxG1(NcV, c.coatRoughness) * UnoBxG1(NcL, c.coatRoughness);
        const float specC = (Dc * Gc * Fc) / (4.0 * NcV * NcL + 0.0001) * c.coatMs;
        o = o * c.coatAttenV + (c.coat * specC * NcL);
    }
    return o * radiance;
}
#endif

// 拡張込みの 1 灯ぶん（N はシェーディング法線）。式は shaders/forward/BrdfExt.hlsli、パストレーサーの PtEvalBrdf と同じ。
float3 UnoShadePunctualCtx(float3 N, float3 V, float3 L, float3 radiance, UnoBrdfCtx c)
{
#ifdef UNO_SHADING_V2
    [branch] if (c.v2Brdf != 0u)
        return UnoShadePunctualCtxV2(N, V, L, L, 1.0, radiance, c);
#endif
    [branch] if (c.flags == 0u)
        return ShadePunctualMS(N, V, L, radiance, c.albedo, c.F0, c.metallic, c.roughness, c.msComp);

    const float3 H = normalize(V + L);
    const float NdotV = max(dot(N, V), 0.001);
    const float NdotL = max(dot(N, L), 0.0);
    const float NoH   = max(dot(N, H), 0.0);
    const float VoH   = max(dot(H, V), 0.0);
    const float3 F    = UnoBxFresnel(c.F0, c.F90, VoH);
    float3 spec;
    [branch] if ((c.flags & UNO_EXT_ANISO) != 0u)
    {
        const float D = UnoBxD_GGXAniso(NoH, dot(c.anisoT, H), dot(c.anisoB, H), c.at, c.ab);
        const float G = UnoBxG1Aniso(max(dot(N, V), 0.0), dot(c.anisoT, V), dot(c.anisoB, V), c.at, c.ab)
                      * UnoBxG1Aniso(NdotL, dot(c.anisoT, L), dot(c.anisoB, L), c.at, c.ab);
        spec = (D * G * F) / (4.0 * NdotV * NdotL + 0.0001);
    }
    else
    {
        const float NDF = UnoBxD_GGX(NoH, c.roughness);
        const float G   = UnoBxG1(max(dot(N, V), 0.0), c.roughness) * UnoBxG1(NdotL, c.roughness);
        spec = (NDF * G * F) / (4.0 * NdotV * NdotL + 0.0001);
    }
    const float3 kD = (1.0 - F) * (1.0 - c.metallic);
    float3 col = kD * c.albedo / PI + spec * c.msComp;
    [branch] if ((c.flags & UNO_EXT_SHEEN) != 0u)
    {
        const float Ds = UnoBxD_Charlie(c.sheenRoughness, NoH);
        const float Vs = UnoBxV_Charlie(NdotL, NdotV, c.sheenRoughness);
        col = col * c.sheenScaleV + c.sheenColor * (Ds * Vs);
    }
    float3 o = col * NdotL;
    [branch] if ((c.flags & UNO_EXT_COAT) != 0u)
    {
        const float NcL = max(dot(c.Nc, L), 0.0);
        const float NcV = max(dot(c.Nc, V), 0.001);
        const float NcH = max(dot(c.Nc, H), 0.0);
        const float Fc  = 0.04 + 0.96 * pow(saturate(1.0 - VoH), 5.0);
        const float Dc  = UnoBxD_GGX(NcH, c.coatRoughness);
        const float Gc  = UnoBxG1(NcV, c.coatRoughness) * UnoBxG1(NcL, c.coatRoughness);
        const float specC = (Dc * Gc * Fc) / (4.0 * NcV * NcL + 0.0001) * c.coatMs;
        o = o * c.coatAttenV + (c.coat * specC * NcL);
    }
    return o * radiance;
}

#ifdef UNO_SHADING_V2
// W3-C4 / LS-06: 面光源（type 2 rect / 3 disk / 4 tube）の LTC 評価。UnoBrdfCtx の後で include する（V1 の .cso には入らない）。
#include "Ltc.hlsli"
#endif

// ピクセル座標 + view 空間深度 から、クラスタの線形 index を求める。
// ★svPosXY は SV_Position.xy ＝ レンダーターゲット座標。シーンは m_sceneRT の
//   サブ矩形に描かれる（エディタのビューポート）ので、タイル計算の前に必ず原点を引くこと。
//   ゲームモードは原点 (0,0) なので、ここを忘れるとエディタでだけライトが横にずれる。
uint ClusterIndexFromPixel(float2 svPosXY, float viewZ)
{
    float2 p = svPosXY - clusterViewport.xy;
    uint2  tile = (uint2)clamp(p * clusterViewport.zw,
                               float2(0.0, 0.0),
                               float2(clusterGrid.x - 1.0, clusterGrid.y - 1.0));
    uint slice = ClusterSliceFromViewZ(viewZ, clusterParams.x,
                                       clusterParams.z, clusterParams.w, clusterGrid.z);
    return ClusterLinearIndex(tile.x, tile.y, slice, (uint)clusterGrid.x, (uint)clusterGrid.y);
}

// 点光源 + スポットライトをまとめて累積する（クラスタードライティング / Forward+）。
//
// 減衰式 saturate(1-dist/range)^2 ・コーン式 saturate((cd-cosOuter)/(cosInner-cosOuter))^2 ・
// 影サンプルは旧 8 灯経路と完全に同一。dist >= range の早期 continue だけが新規だが、
// そこは減衰が 0 なので見た目は変わらない（8 灯以下のシーンは従来と同じ絵になる）。
float3 AccumulatePunctualLightsCtx(float3 N, float3 V, float3 worldPos, UnoBrdfCtx bc, float2 svPosXY)
{
    float3 Lo = 0.0;

    uint first, count;
    if (clusterGrid.w > 0.5)
    {
        // クラスタード有効
        float viewZ = mul(float4(worldPos, 1.0), view).z;   // LH: 前方 +Z
        uint  ci    = ClusterIndexFromPixel(svPosXY, viewZ);
        first = ci * (uint)clusterExtra.y;
        count = g_clusterLightCount[ci];
    }
    else
    {
        // フォールバック（正射カメラ / カメラプレビュー / サムネイル / render_clustered=0）。
        // インデックスリストを引かず先頭から総当たり。旧 8 灯より緩い（既定 64 灯）。
        first = 0xFFFFFFFFu;
        count = min((uint)clusterExtra.x, 64u);
    }
    // フォールバックの選択済みリスト（CPU がビューごとに選んだ最大 64 灯。無効なら従来の先頭 64 灯）。
    const bool fbList = (clusterGrid.w <= 0.5) && (_clusterReserved[24].z > 0.5);
    const uint fbBase = fbList ? (uint)_clusterReserved[24].x : 0u;
    if (fbList) count = min((uint)_clusterReserved[24].y, 64u);

    [loop]
    for (uint k = 0; k < count; ++k)
    {
        // ★HLSL の ?: は短絡しない（両辺が評価され得る）ので、フォールバック時に
        //   g_clusterLightIndex[0xFFFFFFFF + k] を踏まないよう添字の方を先に丸める。
        //   構造化バッファは範囲外読みが 0 を返すだけだが、GPU ベース検証が騒ぐので避ける。
        uint listIdx = (first == 0xFFFFFFFFu) ? 0u : (first + k);
        uint li;
        if (fbList)                    li = g_fallbackLightIndex[fbBase + k];
        else if (first == 0xFFFFFFFFu) li = k;
        else                           li = g_clusterLightIndex[listIdx];
        ClusterLight L = g_clusterLights[li];

        float3 d    = L.position - worldPos;
        float  dist = length(d);
        if (dist >= L.range) continue;              // 減衰 0。影サンプルを丸ごと省く
        float3 Ldir = d / max(dist, 0.0001);

#ifdef UNO_SHADING_V2
        // W3-C4 / LS-06: 面光源（type 2 以上）は LTC で解析的に評価する。★スポットの分岐（type > 0.5）より前に置くこと
        //   （逆だと面光源がスポットとして評価される）。影響半径の端は滑らかな窓（最後の 25%）で落とす。
        if (L.type > 1.5)
        {
            const float tw  = saturate((1.0 - dist / L.range) * 4.0);
            const float win = tw * tw * (3.0 - 2.0 * tw);
            Lo += UnoShadeAreaLightV2(L, N, V, worldPos, bc) * win;
            continue;
        }
#endif

#ifdef UNO_PHYSICAL_LIGHTS
        // ★物理ライティング単位（Q2。-D UNO_PHYSICAL_LIGHTS=1 の別 .cso だけ。既定の .cso はこの #else 側のまま = DXIL 不変）。
        //   逆二乗 1/max(d², r²) に、影響半径 range の滑らかな窓 saturate(1-(d/range)^4)^2 を掛ける（UE と同じ形）。
        //   r = 光源の半径[m]（ClusterLight の旧 _pad。CPU が PointLight/SpotLight::sourceRadius を入れる）。
        //   L.color = 光度[cd]（color × intensity）なので、面の照度 = I·cosθ/d²[lux]。式は renderer/PhotometricMath.h PhysicalFalloff と同じ。
        float att;
        {
            const float srcR = max(L._pad, 0.01);
            const float d2   = max(dist * dist, srcR * srcR);
            const float xr   = dist / max(L.range, 1.0e-4);
            const float win  = saturate(1.0 - xr * xr * xr * xr);
            att = win * win / d2;
        }
#else
        float att = saturate(1.0 - dist / L.range);
        att *= att;
#endif

        float3 radiance = L.color * att;

        if (L.type > 0.5)   // spot
        {
            // コーン減衰: スポット軸と (-Ldir) の角度を inner..outer でフェード
            float cd   = dot(L.direction, -Ldir);
            float cone = saturate((cd - L.cosOuter) / max(L.cosInner - L.cosOuter, 0.001));
            cone *= cone;
            if (cone <= 0.0) continue;
            radiance *= cone;
            if (L.cookieIndex >= 0.0 || L.iesIndex >= 0.0)
                radiance *= SpotCookieIesFactor(L, -Ldir);
            if (L.shadowIndex >= 0.0)
                radiance *= SampleSpotShadowSoft((int)L.shadowIndex, worldPos, N, Ldir, dist, L.range,
                                                 L.cosOuter, L._pad, svPosXY);
        }
        else                // point
        {
            if (L.shadowIndex >= 0.0)
                radiance *= SamplePointShadowSoft((int)L.shadowIndex, worldPos, N, L.position, L.range,
                                                  L._pad, svPosXY);
        }

        // ローカル光のコンタクトシャドウ（ContactShadowPass が G/B/A に書いた画面空間の近接遮蔽。0 = 遮蔽）。
        // contactLocalOn が 0（無効 / t11 が別パスの出力に差し替わった）のときは読まない。
        if (L.contactChannel > 0.5 && _clusterReserved[8].x > 0.5)
            radiance *= g_contactShadow.Load(int3(int2(svPosXY), 0))[(int)L.contactChannel];

#ifdef UNO_SHADING_V2
        [branch] if (bc.v2MicroK > 0.0)
            radiance *= UnoV2MicroShadow(dot(N, Ldir), bc.v2Ao, bc.v2MicroK);
        [branch] if (bc.v2GeoK > 0.0)
            radiance *= UnoV2GeoTerminator(dot(bc.v2Ng, Ldir), bc.v2GeoK);
        // UnoFX の光: 点光源の sinOuter = 鏡面を弱める量（ClusterLight::specular = 1 - これ。ほかの点光源は 0 なのでここへ来ない）。拡散は変えない
        [branch] if (L.type < 0.5 && L.sinOuter > 0.0 && bc.v2Brdf != 0u)
        {
            Lo += UnoShadePunctualCtxV2(N, V, Ldir, Ldir, 1.0 - L.sinOuter, radiance, bc);
            continue;
        }
        // W2-C9: 球光（sourceRadius = L._pad）。鏡面の向きを反射ベクトルに最も近い球上の点へ、alpha' = saturate(alpha + r/(3d))、(alpha/alpha')^2 で正規化。拡散は点光源のまま。
        [branch] if ((bc.v2Brdf & UNO_BRDF2_SPHERE) != 0u && L._pad > 0.0)
        {
            const float alphaV2 = bc.roughness * bc.roughness;
            const float alphaP  = UnoV2SphereAlphaPrime(alphaV2, L._pad, dist);
            const float gainV2  = (alphaV2 / max(alphaP, 1.0e-4)) * (alphaV2 / max(alphaP, 1.0e-4));
            Lo += UnoShadePunctualCtxV2(N, V, Ldir, UnoV2SphereRepDir(d, reflect(-V, N), L._pad), gainV2, radiance, bc);
            continue;
        }
#endif
        Lo += UnoShadePunctualCtx(N, V, Ldir, radiance, bc);
    }

    return Lo;
}

// 従来の呼び口（水面など。拡張もマルチスキャッタも無し＝従来と同じ値）
float3 AccumulatePunctualLights(float3 N, float3 V, float3 worldPos,
                                float3 albedo, float3 F0, float metallic, float roughness,
                                float2 svPosXY)
{
    return AccumulatePunctualLightsCtx(N, V, worldPos, UnoBrdfCtxDefault(albedo, F0, metallic, roughness), svPosXY);
}

// クラスタのデバッグ可視化（clusterExtra.z: 0=off / 1=ライト複雑度ヒートマップ / 2=クラスタ境界）。
// CSM のカスケード可視化（shadowParams.w）と同じ流儀で、最終カラーへ後掛けする。
float3 ApplyClusterDebug(float3 color, float2 svPosXY, float3 worldPos)
{
    if (clusterExtra.z <= 0.5 || clusterGrid.w <= 0.5) return color;

    float viewZ = mul(float4(worldPos, 1.0), view).z;
    uint  ci    = ClusterIndexFromPixel(svPosXY, viewZ);

    if (clusterExtra.z < 1.5)
    {
        // ヒートマップ: 青(0灯) → 緑 → 赤(上限灯)。上限に張り付いたクラスタは白で警告。
        float n = (float)g_clusterLightCount[ci];
        float t = saturate(n / max(clusterExtra.y, 1.0));
        float3 heat = (t < 0.5) ? lerp(float3(0.0, 0.0, 0.4), float3(0.0, 0.9, 0.2), t * 2.0)
                                : lerp(float3(0.0, 0.9, 0.2), float3(1.0, 0.1, 0.0), (t - 0.5) * 2.0);
        if (n >= clusterExtra.y - 0.5) heat = float3(1.0, 1.0, 1.0);   // 128 灯で切り捨て中
        return heat;
    }

    // クラスタ境界の目視用（黄金比で散らした市松）
    return color * (0.4 + 0.6 * frac((float)ci * 0.618034));
}

#endif // LIGHTING_HLSLI
