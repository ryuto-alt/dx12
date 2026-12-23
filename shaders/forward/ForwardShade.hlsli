// ForwardShade.hlsli - フォワードのシェーディング尾部（マテリアル評価より後ろの全部）。
//
//   Forward.hlsl / ForwardSkinned.hlsl / Terrain.hlsl が 3 か所に複製していた
//     デカール → 法線フィルタ → CSM + コンタクト影 → 平行光 → クラスタライト
//     → SSAO / SSR / SSGI / DDGI / IBL → 自己発光 → デバッグ可視化 → (LDR)
//   を 1 本の関数 UnoShadeForward に集約したもの。マテリアルグラフ（G2b の ForwardGraph.hlsl）と
//   VG resolve（VG 設計書 §2.2.6）も同じ関数を呼ぶ＝複製が増えない。
//
// ★★ 絵が 1 ビットも変わらないこと（G2a の合否）★★
//   式・演算順は元の Forward.hlsl:174-364 と同一。tools/shader_dxil_equiv.ps1 が
//   外出し前後の DXIL を比較する（Forward_PS / ForwardSkinned_PS / Terrain_PS）。
//   ここを直すときは同じスクリプトで「意図した差だけ」になっていることを確かめること。
//
// ★include 側の前提（リソース宣言は各シェーダの責務。t/s 番号は RootSignature.cpp が正。
//   宣言順を変えると DXIL のリソース ID が動くので、シェーダ側の宣言はこのファイルへ移さない）:
//     Lighting.hlsli（b1 / PBR / クラスタ / DDGI）
//     g_shadowMap(t4) → ShadowPcss.hlsli
//     g_irradianceMap(t5) g_prefilteredMap(t6) g_brdfLUT(t7) g_iblSampler(s2) g_brdfSampler(s3)
//     g_ssao(t8) g_contactShadow(t11) g_ssr(t16) g_ssgi(t17)
//     DecalApply.hlsli
//   このファイルは VS からは使われない（PS 専用の関数だけ）。
//
// ★差し替え点（既定は Forward / ForwardSkinned の挙動。地形などが include の前に #define する）:
//     UNO_SHADE_SANITIZE(x)        SSR / SSGI / DDGI の放射輝度に掛ける前処理（既定: 恒等）
//     UNO_SHADE_ROUGHNESS(r)       ラフネスの下限処理（既定: max(r, 0.04)）
//     UNO_SHADE_ROUGHNESS_BEFORE_NORMAL  定義すると局所変数の宣言順を地形の旧 PSMain に合わせる（DXIL 同値のためだけ。値は不変）
//
// ★UNO_SHADE_LITE（マテリアルグラフ G2c のプレビュー専用。既定は未定義 = 旧経路の DXIL は 1 バイトも変わらない）:
//     影（CSM / コンタクト）・クラスタライト・デカール・SSAO・SSR・SSGI・DDGI を【コンパイル時に】外す。
//     プレビューはこれらを実行時定数で全部無効にして描くので、LITE の絵は「全部無効にした通常経路」と同じ（式は同じ関数 / 同じ順）。
//     コンパイルする HLSL が小さくなるので、編集 → 見た目更新の DXC + PSO が速い。

#ifndef FORWARD_SHADE_HLSLI
#define FORWARD_SHADE_HLSLI

#include "UnoSurface.hlsli"
#ifndef UNO_SHADE_LITE
#include "ReflectionProbe.hlsli"   // 反射プローブ（t33/t34）と Multi-bounce AO
#endif

#ifndef UNO_SHADE_SANITIZE
#define UNO_SHADE_SANITIZE(x) (x)
#endif
#ifndef UNO_SHADE_ROUGHNESS
#define UNO_SHADE_ROUGHNESS(r) max((r), 0.04)
#endif

// ---- CSM（view 空間深度でカスケードを選ぶ。Forward / Skinned / Terrain で同一だった）----
int SelectCascade(float viewDepth)
{
    int c = NUM_CASCADES - 1;
    [unroll]
    for (int i = 0; i < NUM_CASCADES; ++i)
    {
        if (viewDepth <= cascadeSplitsView[i]) { c = i; break; }
    }
    return c;
}

float SampleCascade(int cascade, float3 worldPos, float2 svPos)
{
    // ★実体は ShadowPcss.hlsli（PCSS / 3x3 PCF の切替込み。フォワード系 PS で共有）
    return SampleShadowCascadeCommon(g_shadowMap, cascade, worldPos, svPos, shadowParams.y);
}

float CalcShadow(float3 worldPos, float viewDepth, float2 svPos)
{
    // 正射カメラでは CSM 無効（ComputeCascades が cascadeSplitsView=1e9・identity を設定）。
    // identity フォールバックは原点付近(uv∈[0,1])でクリップ済みシャドウマップ(クリア1.0)と
    // 比較してゴミ影を落とすため、明示的に無影(1.0)を返す。
    if (cascadeSplitsView.x > 1.0e8) return 1.0f;
    int c = SelectCascade(viewDepth);
    // 画面分割の副ビュー: カスケードは主ビューの視錐台に合わせてあるので、選んだカスケードの箱の外なら
    //   この点を含む次のカスケードを使う（主ビューでは選んだものに必ず入るので何も変わらない）
    [loop]
    while (c < NUM_CASCADES - 1 && !ShadowCascadeContains(c, worldPos)) ++c;
    float shadow = SampleCascade(c, worldPos, svPos);
    // カスケード境界ブレンド(任意): 次カスケードと線形混合
    float band = shadowParams.z;
    if (band > 0.0f && c < NUM_CASCADES - 1)
    {
        float edge = cascadeSplitsView[c];
        float t = saturate((edge - viewDepth) / max(band, 1e-4));
        if (t < 1.0f)
            shadow = lerp(SampleCascade(c + 1, worldPos, svPos), shadow, t);
    }
    return shadow;
}

#ifdef UNO_SHADING_V2
// ===== V2: Epic の動的 CSM の受光側（W1-C6 LS-02a）=====
//   受光側の法線オフセット: worldPos += Ng * texelWorld[c] * (base + slope * (1 - |N.L|))（CPU の写しは renderer/EpicCsm.h の ReceiverNormalOffset）。
//   Ng は光の側へ向けた幾何法線。係数は PfSlot::ShadingV2.w（8 ビットずつ base / slope / タップ数）、テクセルの大きさは PfSlot::CsmTexel。
//   Gather の PCSS は UNO_V2_FLAG_GATHER_PCSS のときだけ。フラグが無い V2 のシーン（epicDynamicCsm=false）は従来の CalcShadow を通る。
float SampleCascadeV2(int cascade, float3 worldPos, float3 Ng, float NoLg, float2 svPos, bool gather, float3 dpdx, float3 dpdy)
{
    const uint rb = asuint(_clusterReserved[2].w);
    const float base  = (float)(rb & 255u) * (4.0 / 255.0);
    const float slope = (float)((rb >> 8) & 255u) * (4.0 / 255.0);
    const uint  taps  = (rb >> 16) & 255u;
    const float texelW = _clusterReserved[3][cascade];
    const float off = base + slope * (1.0 - NoLg);
    const float3 p = worldPos + Ng * (texelW * off);
    // W2-C6: High の静的層（C5 の mode 2）。有効マスクが 0 のフレーム / カスケードは従来どおり（静的層を 1 回も読まない）。
    const uint sinfo = asuint(_clusterReserved[22].z);
    [branch] if (((sinfo >> (uint)cascade) & 1u) != 0u)
    {
        const float3 pS = worldPos + Ng * (texelW * _clusterReserved[23].x * off);   // 静的層の 1 テクセルは動的より細かい
        return SampleShadowCascadeDualV2(g_shadowMap, g_brdfSampler, cascade, p, pS, dpdx, dpdy, svPos, shadowParams.y, gather, taps, (sinfo & 8u) != 0u);
    }
    return SampleShadowCascadeCommonV2(g_shadowMap, g_brdfSampler, cascade, p, svPos, shadowParams.y, gather, taps);
}

float CalcShadowV2(float3 worldPos, float3 Ng, float NoLg, float viewDepth, float2 svPos, bool gather, bool dither, float3 dpdx, float3 dpdy)
{
    if (cascadeSplitsView.x > 1.0e8) return 1.0f;
    int c = SelectCascade(viewDepth);
    [loop]
    while (c < NUM_CASCADES - 1 && !ShadowCascadeContains(c, worldPos)) ++c;
    float shadow = SampleCascadeV2(c, worldPos, Ng, NoLg, svPos, gather, dpdx, dpdy);
    float band = shadowParams.z;
    if (band > 0.0f && c < NUM_CASCADES - 1)
    {
        float edge = cascadeSplitsView[c];
        float t = saturate((edge - viewDepth) / max(band, 1e-4));
        if (t < 1.0f)
        {
            // dither: 2 回サンプルして混ぜる代わりに、IGN と時間位相（pcssParams.z。TAA 無効時は 0）で片方だけ選ぶ（TAA / DLSS が平均する）。
            if (dither)
                shadow = (frac(PcssIgn(svPos) + pcssParams.z) < (1.0f - t)) ? SampleCascadeV2(c + 1, worldPos, Ng, NoLg, svPos, gather, dpdx, dpdy) : shadow;
            else
                shadow = lerp(SampleCascadeV2(c + 1, worldPos, Ng, NoLg, svPos, gather, dpdx, dpdy), shadow, t);
        }
    }
    return shadow;
}
#endif // UNO_SHADING_V2

// ---- ピクセルの幾何入力（PSInput の型はシェーダごとに違うので、尾部が読む分だけを束ねる）----
struct UnoShadeInput
{
    float3 worldPos;
    float3 worldNormal;   // 補間された頂点法線（未正規化）。法線フィルタの幾何法線 Ng に使う
    float2 svPos;         // SV_Position.xy（クラスタ / SSAO / SSR / SSGI / デカールの画面座標）
    float  viewDepth;     // view 空間深度（正値）。カスケード選択・デカール
    float3 tangentWS;     // 異方性の向きの基準（UV の +U 方向のワールド接線。0 = 無し → 法線から任意の基底）
    float  tangentW;      // 従法線の符号
};

UnoShadeInput UnoMakeShadeInput(float3 worldPos, float3 worldNormal, float4 positionSV, float viewDepth)
{
    UnoShadeInput si;
    si.worldPos    = worldPos;
    si.worldNormal = worldNormal;
    si.svPos       = positionSV.xy;
    si.viewDepth   = viewDepth;
    si.tangentWS   = float3(0.0, 0.0, 0.0);
    si.tangentW    = 1.0;
    return si;
}

// ---- 本体（3 段）------------------------------------------------------------------------
//   UnoShadeLighting : デカール → 法線フィルタ → 影 → 直接光 → 環境光。戻り値 = ambient + Lo + デカールの自己発光。
//   UnoShadeFinish   : デバッグ可視化 → (LDR)。色だけ返す（alpha は呼び出し側が最後に付ける）。
//   UnoShadeForward  : 上の 2 つを s.emissive でつないだもの。**グラフ材質はこれを呼ぶ**。
//   旧経路（Forward / ForwardSkinned）は自己発光を「ライティングの後ろで」サンプルしていた。
//   その命令順を 1 命令も動かさないために（DXIL 同値の検証）、2 段を直接呼んで間に自分で
//   emissive を足す。結果は UnoShadeForward と同じ（加算の結合順も同じ）。
//
// BRDF LUT（t7）の読み方。V2 の .cso は、V2 のビューが LUT v2（64 x 66。BrdfV2.hlsli）を張っているとき（UNO_BRDF2_CORRELATED）だけ v2 の座標とチャンネルで読む。
//   V1 の .cso は下の 3 つが従来の式そのまま（DXIL 不変）。v2Lut は UnoShadeLighting の局所変数。
#ifdef UNO_SHADING_V2
    #define UNO_LUT_UV(mu, r)    (v2Lut ? UnoV2LutUv((mu), (r)) : float2((mu), (r)))
    #define UNO_LUT_E_DIRECT(l)  (v2Lut ? (l).b : (l).a)   // 直接光のマルチスキャッタ補償の E（v2 は相関型の E_1）
    #define UNO_LUT_SHEEN(l)     (v2Lut ? (l).a : (l).b)   // シーンの方向アルベド
#else
    #define UNO_LUT_UV(mu, r)    float2((mu), (r))
    #define UNO_LUT_E_DIRECT(l)  ((l).a)
    #define UNO_LUT_SHEEN(l)     ((l).b)
#endif

// s : マテリアル評価の結果（baseColor / metallic / roughness / ao を使う。emissive / opacity は
//     UnoShadeForward だけが読む。予約欄と normalTS / hasNormal は無視＝法線は N で受ける）
// N : 解決済みのワールド空間シェーディング法線（デカール適用前）
float3 UnoShadeLighting(UnoSurface s, float3 normalWS, UnoShadeInput si)
{
    // ★局所変数の宣言順は旧 PSMain に合わせてある（Forward: albedo → N → metallic → roughness /
    //   地形: albedo → roughness → N → metallic）。デカールのループの phi の並びが宣言順で決まるので、
    //   入れ替えても値は変わらないが DXIL のテキストが動く（tools/shader_dxil_equiv.ps1 が「同一」と言えなくなる）。
#ifdef UNO_SHADE_ROUGHNESS_BEFORE_NORMAL
    float3 albedo    = s.baseColor;
    float  roughness = UNO_SHADE_ROUGHNESS(s.roughness);
    float3 N         = normalWS;
    float  metallic  = s.metallic;
#else
    float3 albedo    = s.baseColor;
    float3 N         = normalWS;
    float  metallic  = s.metallic;
    float  roughness = UNO_SHADE_ROUGHNESS(s.roughness);
#endif

    // ===== デカール（クラスタードフォワードデカール）=====
    // ★マテリアル確定直後・ライティング開始前に適用する。こうすると後続の
    //   ShadePunctual / AccumulatePunctualLights / IBL / 影が一切の変更なしに
    //   デカールの法線とマテリアルで動く。
    // ★デカールが 0 個のシーンでは [branch] で丸ごと飛ぶ（ddx/ddy も関数の中）。
    float3 decalEmissive = 0.0;
#ifndef UNO_SHADE_LITE
    ApplyDecals(si.worldPos, si.svPos, si.viewDepth,
                albedo, N, metallic, roughness, decalEmissive);
#endif

    // ===== 法線マップフィルタリング（分散 → ラフネス / 平均法線の復元）=====
    // ★デカールの後・ライティングの前。normalFilterParams.x=0 なら完全に恒等。
    FilterShadingNormal(N, roughness, normalize(si.worldNormal), normalFilterParams);

    // View & Light
    float3 V = normalize(cameraPos - si.worldPos);
    float3 L = normalize(-lightDir);

    // PBR Cook-Torrance BRDF
    // 誘電体の F0 = 0.08·specular·specularTint（既定 0.5 / 白 → 0.04。従来の定数と同じ値）
    float3 F0 = lerp((0.08 * s.specular) * s.specularTint, albedo, metallic);

    // ===== 拡張シェーディングの文脈（マルチスキャッタ / クリアコート / 異方性 / シーン）=====
    // ★拡張を持たない材質は flags = 0 → 直接光は従来の ShadePunctual と同じ式（UnoShadePunctualCtx の先頭で分岐）。
    //   マルチスキャッタ（Kulla-Conty の E で割る近似）はシーン設定で切れる（_clusterReserved[9].x = 1 で無効）。
    const float NoVs  = max(dot(N, V), 0.0);
    const bool  msOn  = (_clusterReserved[9].x < 0.5);
    UnoBrdfCtx bc = UnoBrdfCtxDefault(albedo, F0, metallic, roughness);
    bc.F90 = lerp(s.specularF90, 1.0, metallic);
#ifdef UNO_SHADING_V2
    const uint  brdf2Flags = UnoV2BrdfFlags();                          // W2-C9: BRDF v2 のフラグ（PfSlot::ShadingV2b.z）
    const bool  v2Lut      = ((brdf2Flags & UNO_BRDF2_CORRELATED) != 0u);   // t7 が LUT v2 か
    bc.v2Brdf = brdf2Flags;
#endif
    float3 msCompIbl = float3(1.0, 1.0, 1.0);   // IBL（split-sum の G）の補償。直接光は bc.msComp（直接光の G）
    uint extFlags = 0u;
    if (s.clearCoat > 0.0)          extFlags |= UNO_EXT_COAT;
    if (s.anisotropy != 0.0)        extFlags |= UNO_EXT_ANISO;
    if (any(s.sheenColor > 0.0))    extFlags |= UNO_EXT_SHEEN;
    bc.flags = extFlags;
    float sheenE = 0.0;
    [branch] if (extFlags != 0u)
    {
        if ((extFlags & UNO_EXT_ANISO) != 0u)
        {
            float3 aT, aB;
            UnoBxAnisoFrame(N, si.tangentWS, si.tangentW, s.anisotropyRotation, s.anisotropy, aT, aB);
            bc.anisoT = aT;
            bc.anisoB = aB;
            const float2 aa = UnoBxAnisoAlpha(roughness, s.anisotropy);
            bc.at = aa.x;
            bc.ab = aa.y;
        }
    }
    // マルチスキャッタ: 遮蔽モデルごとの方向アルベド E で割る（直接光 = LUT .a / IBL = .r + .g）。
    //   異方性は等価ラフネス sqrt(sqrt(αt·αb)) で引く（強さ 0 なら元の粗さ＝連続）。
    if (msOn)
    {
        const bool  anMs = ((extFlags & UNO_EXT_ANISO) != 0u);
        const float rMs  = anMs ? UnoBxAnisoEqRoughness(bc.at, bc.ab) : roughness;
        const float nvMs = anMs ? UnoBxAnisoMsNoV(NoVs, bc.at, bc.ab) : NoVs;
        const float4 lut0 = g_brdfLUT.SampleLevel(g_brdfSampler, UNO_LUT_UV(nvMs, rMs), 0);
        bc.msComp = UnoBxMultiScatterComp(F0, UNO_LUT_E_DIRECT(lut0));
        // IBL の split-sum は元の (N·V, 粗さ) の A+B を使うので、補償も同じ座標の E で割る（異方性でも基底の粗さ）
        const float2 abI = anMs ? g_brdfLUT.SampleLevel(g_brdfSampler, UNO_LUT_UV(NoVs, roughness), 0).rg : lut0.rg;
        msCompIbl = UnoBxMultiScatterComp(F0, abI.x + abI.y);
    }
#ifdef UNO_SHADING_V2
    // W2-C9: 対称の層の合成の視線側。E_F(mu_o) = (F0 A + F90 B)(1 + F0 (1/E_1 - 1))、E_F,avg = F0 A_avg + F90 B_avg（LUT v2 の行 64）。
    //   補償を切っているとき（msOn = false）は E_1 = 1（補償なし）。LUT が V1 のとき（brdfV2 OFF）は使わない（v2Brdf の SYMALBEDO ビットも立たない）。
    [branch] if ((brdf2Flags & UNO_BRDF2_SYMALBEDO) != 0u)
    {
        const float4 lutO = g_brdfLUT.SampleLevel(g_brdfSampler, UnoV2LutUv(NoVs, roughness), 0);
        const float2 avgO = g_brdfLUT.SampleLevel(g_brdfSampler, UnoV2LutAvgUv(roughness), 0).rg;
        bc.v2EFo   = UnoV2LayerAlbedo(F0, bc.F90, lutO.r, lutO.g, msOn ? lutO.b : 1.0);
        bc.v2EFavg = F0 * avgO.x + bc.F90 * avgO.y;
    }
#endif
    float coatMsIbl = 1.0;
    [branch] if (extFlags != 0u)
    {
        if ((extFlags & UNO_EXT_SHEEN) != 0u)
        {
            bc.sheenColor     = saturate(s.sheenColor);
            bc.sheenRoughness = clamp(s.sheenRoughness, 0.07, 1.0);
            sheenE = UNO_LUT_SHEEN(g_brdfLUT.SampleLevel(g_brdfSampler, UNO_LUT_UV(NoVs, bc.sheenRoughness), 0));
            bc.sheenScaleV = 1.0 - UnoBxMax3(bc.sheenColor) * sheenE;
        }
        if ((extFlags & UNO_EXT_COAT) != 0u)
        {
            float3 Nc = normalize(si.worldNormal);
            if (dot(Nc, N) < 0.0) Nc = -Nc;   // 両面の裏（法線を視線側へ返した面）でもコートは同じ側
            bc.Nc            = Nc;
            bc.coat          = saturate(s.clearCoat);
            bc.coatRoughness = UNO_SHADE_ROUGHNESS(saturate(s.clearCoatRoughness));
            const float NcV  = max(dot(Nc, V), 0.0);
            bc.coatAttenV    = 1.0 - bc.coat * (0.04 + 0.96 * pow(saturate(1.0 - NcV), 5.0));
            if (msOn)
            {
                const float4 lc = g_brdfLUT.SampleLevel(g_brdfSampler, UNO_LUT_UV(NcV, bc.coatRoughness), 0);
                bc.coatMs = UnoBxMultiScatterComp(float3(0.04, 0.04, 0.04), UNO_LUT_E_DIRECT(lc)).x;
                coatMsIbl = UnoBxMultiScatterComp(float3(0.04, 0.04, 0.04), lc.r + lc.g).x;
            }
        }
    }

#ifdef UNO_SHADE_LITE
    float shadow = 1.0;
#else
    // Shadow (CSM カスケード選択 PCF)
#ifdef UNO_SHADING_V2
    // W1-C6: Epic の動的 CSM（シーン全体が V2 かつ epicDynamicCsm）は受光側の法線オフセット + Gather PCSS。それ以外の V2 のシーンは従来の CalcShadow。
    float shadow;
    [branch] if ((UnoV2Flags() & UNO_V2_FLAG_CSM_RECEIVER) != 0u)
    {
        float3 Ngs = normalize(si.worldNormal);
        const float ngl = dot(Ngs, L);
        Ngs = (ngl < 0.0) ? -Ngs : Ngs;   // 光の側の法線（裏面でも光へ寄せる）
        shadow = CalcShadowV2(si.worldPos, Ngs, abs(ngl), si.viewDepth, si.svPos, (UnoV2Flags() & UNO_V2_FLAG_GATHER_PCSS) != 0u, (UnoV2Flags() & UNO_V2_FLAG_CASCADE_DITHER) != 0u, ddx(si.worldPos), ddy(si.worldPos));
    }
    else
        shadow = CalcShadow(si.worldPos, si.viewDepth, si.svPos);
#else
    float shadow = CalcShadow(si.worldPos, si.viewDepth, si.svPos);
#endif

    // コンタクトシャドウ（スクリーン空間・フル解像度・同一ビューポートなのでピクセル直読み）。
    // contactShadowEnabled=0（無効/正射/フォールバック）のときは読まず 1.0。
    // 白ダミーは 1x1 のため Load(画面座標) が範囲外で 0 を返し、太陽光を全消しするのを防ぐ。
    if (contactShadowEnabled > 0.5)
        shadow = min(shadow, g_contactShadow.Load(int3(si.svPos, 0)).r);
#endif

#ifdef UNO_SHADING_V2
    // ===== V2: マイクロシャドウ（太陽 + ローカル光。W1-C5）=====
    //   AO は材質 AO だけ（Chan 2018 / Filament と同じ）。SSAO は画面依存で間接光向けなので、直接光には入れない
    //   （入れると日向の接地部が暗くなり、画面端や深度の段差に縁が出る）。AO マップの無い材質では実質 no-op。
    const uint v2Flags = UnoV2Flags();
    float v2Ao = s.ao;
    bc.v2Ao     = v2Ao;
    bc.v2MicroK = ((v2Flags & UNO_V2_FLAG_MICRO_SHADOW) != 0u) ? _clusterReserved[2].y : 0.0;
    [branch] if (bc.v2MicroK > 0.0)
        shadow *= UnoV2MicroShadow(dot(N, L), v2Ao, bc.v2MicroK);
    // W2-C9（W1-C5 の持ち越し。地平線の漏れ）: 幾何法線の面より下にある光は、法線マップで曲げた法線が光へ向いていても当てない（太陽 + ローカル光）。
    //   強さは horizonK（地平線オクルージョンのスイッチと同じ）。BrdfV2.hlsli の UnoV2GeoTerminator。
    {
        float3 NgDirect = normalize(si.worldNormal);
        if (dot(NgDirect, N) < 0.0) NgDirect = -NgDirect;
        bc.v2Ng   = NgDirect;
        bc.v2GeoK = ((v2Flags & UNO_V2_FLAG_HORIZON_OCC) != 0u) ? _clusterReserved[2].z : 0.0;
        [branch] if (bc.v2GeoK > 0.0)
            shadow *= UnoV2GeoTerminator(dot(NgDirect, L), bc.v2GeoK);
    }
#endif

    // Directional Light（影付き）
#ifdef UNO_SHADING_V2
    // W2-C9: 太陽の円盤（SunDisk コンポーネント。ShadingV2b.y = sin θs > 0 のときだけ）。反射ベクトルが円盤の外なら縁の方向、alpha' = saturate(alpha + sin θs / 3)。
    float3 Lo;
    [branch] if ((brdf2Flags & UNO_BRDF2_SUNDISK) != 0u && _clusterReserved[11].y > 0.0)
    {
        const float sinT   = _clusterReserved[11].y;
        const float alphaV = roughness * roughness;
        const float alphaS = saturate(alphaV + sinT / 3.0);
        const float gainS  = (alphaV / max(alphaS, 1.0e-4)) * (alphaV / max(alphaS, 1.0e-4));
        const float3 Ls    = UnoV2SunDiskDir(L, reflect(-V, N), sqrt(saturate(1.0 - sinT * sinT)), sinT);
        Lo = UnoShadePunctualCtxV2(N, V, L, Ls, gainS, lightColor * shadow, bc);
    }
    else
        Lo = UnoShadePunctualCtx(N, V, L, lightColor * shadow, bc);
#else
    float3 Lo = UnoShadePunctualCtx(N, V, L, lightColor * shadow, bc);
#endif

#ifdef UNO_SHADE_FOLIAGE_TRANSMISSION
    // ===== 薄い葉の透過光（植生専用。定義しない経路の DXIL は不変）=====
    //   葉・草は薄いので、太陽が葉の向こうにあると光が透けて黄緑に光る。これが無いと逆光の植生が
    //   影絵のように真っ黒になる（2026-10-15、veg_test）。N は両面処理で視線側へ返してあるので、
    //   太陽が裏側にある＝dot(N, L) < 0 の分を透過として足す。色は albedo（葉の透過色はほぼ反射色と同じ）。
    //   視線が太陽を向くほど前方散乱で強める。shadow は同じ点の太陽の遮蔽（他の葉・幹の陰では透けない）。
    {
        const float back    = saturate(-dot(N, L));
        const float forward = pow(saturate(dot(-V, L)), 4.0);
        const float k       = UNO_SHADE_FOLIAGE_TRANSMISSION * (0.55 + 0.45 * forward);
        Lo += albedo * (1.0 - metallic) * (k * back / PI) * lightColor * shadow;
    }
#endif

    // Point Lights + Spot Lights（クラスタードライティング / Forward+。灯数上限なし）
#ifndef UNO_SHADE_LITE
    Lo += AccumulatePunctualLightsCtx(N, V, si.worldPos, bc, si.svPos);
#endif

    // SSAO（スクリーン空間 AO）: フル解像度・同一ビューポートなのでピクセル直読み。
    // aoEnabled=0（SSAO無効/正射カメラ/編集2Dビュー）のときは AO を読まず 1.0。
    // 白ダミーは 1x1 のため Load(画面座標) が範囲外で 0 を返し、環境光を黒く潰してしまうのを防ぐ。
#ifdef UNO_SHADE_LITE
    float ao = 1.0;
#else
#ifdef UNO_SHADING_V2
    // V2: t8 は float4。SSILVB のフレーム（v2Lvb）は GB にベント法線（ワールド八面体）が入る。GTAO のときは R だけ（従来と同じ値）。
    const bool   v2Lvb  = (aoEnabled > 0.5) && ((UnoV2Flags() & UNO_V2_FLAG_BENT_NORMAL_AO) != 0u);
    const float4 v2T8   = (aoEnabled > 0.5) ? g_ssao.Load(int3(si.svPos, 0)) : float4(1.0, 0.5, 0.5, 0.0);
    float ao = v2T8.r;
    float3 v2Bent = N;
    [branch] if (v2Lvb)
    {
        const float2 v2e = v2T8.gb * 2.0 - 1.0;
        float3 v2b = float3(v2e, 1.0 - abs(v2e.x) - abs(v2e.y));
        const float v2t = saturate(-v2b.z);
        v2b.xy += float2(v2b.x >= 0.0 ? -v2t : v2t, v2b.y >= 0.0 ? -v2t : v2t);
        v2Bent = normalize(v2b);
    }
#else
    float ao = (aoEnabled > 0.5) ? g_ssao.Load(int3(si.svPos, 0)) : 1.0;
#endif
#endif
    ao *= s.ao;   // マテリアル AO（既定 1.0 = 恒等。地形の岩の隙間 / グラフの AmbientOcclusion 出力）
#ifdef UNO_SHADE_LITE
    const bool aoMultiBounce = false;
#else
    // 拡散 AO の Multi-bounce（reflProbeParams.z。0 なら下の式は従来と同一）
    const bool aoMultiBounce = (reflProbeParams.z > 0.5);
    const bool probesOn      = (reflProbeParams.x > 0.5);
#endif

    // SSR / SSGI（無効時は 1x1 黒ダミー → Load が範囲外で 0 = 寄与ゼロ）
    //   ssr .rgb=反射放射輝度 / .a=confidence
    //   ssgi.rgb=半球の間接放射照度（IBL ミスフォールバック込み） / .a=有効度
#ifdef UNO_SHADE_LITE
    float3 ssrRgb   = 0.0;
    float3 ssgiRgb  = 0.0;
    float  ssrConf  = 0.0;
    float  ssgiConf = 0.0;
    float  ddgiConf = 0.0;
    float3 ddgiIrr  = 0.0;
    const bool giNew = false;
    DdgiNewSample gn = (DdgiNewSample)0;
#else
    float4 ssr  = g_ssr.Load(int3(si.svPos, 0));
    float4 ssgi = g_ssgi.Load(int3(si.svPos, 0));
    float3 ssrRgb  = UNO_SHADE_SANITIZE(ssr.rgb);
    float3 ssgiRgb = UNO_SHADE_SANITIZE(ssgi.rgb);
    float  ssrConf  = saturate(ssr.a);
    float  ssgiConf = saturate(ssgi.a);
#ifdef UNO_SHADING_V2
    // SSILVB: t17 は「置き換える放射照度」ではなく「足す照り返し」。下の lerp（置き換え）は使わず UnoV2ComposeIrradiance で組む。
    const float v2Known = ssgiConf;
    if (v2Lvb) ssgiConf = 0.0;
    const float3 v2GiN = v2Lvb ? v2Bent : N;   // 遠方の光を引く向き
#else
    #define v2GiN N
#endif

    // DDGI（world-space の拡散間接光）。OFF なら ddgiConf=0 で以降の lerp が全部恒等になる。
    //   ★GI モード New（giParams.x）: RTXGI 流の補間（再配置オフセット・無効プローブ・surface bias・crush）と
    //     空の可視率・反射方向の irradiance も一緒に引く。Legacy は従来の SampleDdgi のまま（ビット一致）。
    float  ddgiConf = 0.0;
    float3 ddgiIrr;
    const bool giNew = (giParams.x > 0.5);
    DdgiNewSample gn = (DdgiNewSample)0;
    gn.skyVisR = 1.0;
    [branch] if (giNew)
    {
        gn = SampleDdgiNew(si.worldPos, v2GiN, V, reflect(-V, N));
        ddgiIrr  = UNO_SHADE_SANITIZE(gn.irrN);
        ddgiConf = gn.conf;
    }
    else
    {
        ddgiIrr = UNO_SHADE_SANITIZE(SampleDdgi(si.worldPos, v2GiN, ddgiConf));
    }
#endif

    // ===== Ambient / IBL =====
    float3 ambient;
    // 検証用（set_gi_mode の debugStage bit5-7 = giParams2.y）で項ごとに出すための控え。ふだんは読まない。
    float3 dbgDiff = 0.0, dbgSpec = 0.0, dbgIrr = 0.0, dbgIblIrr = 0.0;
    if (hasIBL != 0u)
    {
        float3 R   = reflect(-V, N);
        float  NoV = max(dot(N, V), 0.0);
        // 異方性: 反射が伸びる向きへ曲げた反射ベクトルで引く（split-sum の近似）
        if ((extFlags & UNO_EXT_ANISO) != 0u)
            R = UnoBxAnisoBentReflect(N, V, bc.anisoB, s.anisotropy, roughness);
        float3 F   = FresnelSchlickRoughness(NoV, F0, roughness);
        float3 kD  = (1.0 - F) * (1.0 - metallic);
        // ★GI モード New: 拡散の環境光は視線ごとの Fresnel（NoV が小さい壁・天井で F が 0.3 を超える）で減らさない。
        //   パストレーサーの拡散は半球全体で平均した Fresnel（ほぼ F0）で減るだけなので、
        //   斜めから見た壁が 30〜40% 暗くなる分だけ食い違っていた。Fresnel の分はスペキュラ側が持つ。
        if (giNew) kD = (1.0 - F0) * (1.0 - metallic);

        // 拡散 IBL（irradiance）
        // ★SSGI は irradiance を「置き換える」（足さない）。SSGI はミスしたレイに
        //   IBL の irradiance を積んでいるので、足すと同じ光を二重に数えて全体が倍明るくなる。
        //   SSGI が無効/無効ピクセルでは ssgiConf=0 で完全に従来どおり。
        float3 irradiance = g_irradianceMap.SampleLevel(g_iblSampler, N, 0).rgb;
        // ★GI モード New: DDGI の値はミスしたレイに iblIntensity を掛けて作ってある（パストレーサーと同じ）。
        //   なので IBL 側だけを先にスケールし、末尾の「ambient 全体 × iblIntensity」は外す。
        if (giNew) irradiance *= iblIntensity;
        // ★役割分担は Lumen と同じ「スクリーントレース優先 → 外したら world-space プローブ」。
        //   DDGI が envMap を置き換え、そのうえで SSGI が当てたピクセルは SSGI が勝つ。
        irradiance = lerp(irradiance, ddgiIrr, ddgiConf);
        irradiance = lerp(irradiance, ssgiRgb, ssgiConf);
#ifdef UNO_SHADING_V2
#ifndef UNO_SHADE_LITE
        // SSILVB: 遠方の光（ベント法線の向き）は見えている分だけ、近くの遮蔽物の分は画面の色で足す。
        //   Legacy は末尾で ambient 全体に iblIntensity を掛けるので、画面の色（既に掛かった後の光）は先に割っておく。
        float3 v2NearL = 0.0;   // 遮蔽物の平均の放射輝度（鏡面の遮られた分に使う）
        [branch] if (v2Lvb)
        {
            float3 v2Far = g_irradianceMap.SampleLevel(g_iblSampler, v2Bent, 0).rgb * (giNew ? iblIntensity : 1.0);
            v2Far = lerp(v2Far, ddgiIrr, ddgiConf);
            irradiance = UnoV2ComposeIrradiance(v2Far, ssgiRgb / (giNew ? 1.0 : max(iblIntensity, 1e-3)), v2T8.r, v2Known);
            v2NearL = max(irradiance - v2Far * v2T8.r, 0.0) / max(1.0 - v2T8.r, 0.05);
        }
#endif
#endif
        float3 diffuseIBL = irradiance * albedo;

        // 鏡面 IBL（split-sum: prefiltered * (F*scale + bias)）
        // ★SSR がヒットしていれば prefiltered をその放射輝度で置き換える（confidence で連続に）。
        float  mip = roughness * maxPrefilterMip;
        float3 prefiltered = g_prefilteredMap.SampleLevel(g_iblSampler, R, mip).rgb;
        if (giNew)
        {
            // ★鏡面遮蔽（GI モード New）: 空の反射に「反射方向の空の可視率」を掛ける。遮られた分は反射方向の
            //   DDGI irradiance（その方向の半球の平均放射輝度＝ぼやけた部屋の色）で埋める。ラフネスに関係なく入れる
            //   （滑らかな面を黒にしない）。正式な室内反射は反射プローブ＝山 2。DDGI の範囲外（conf=0）は vis=1 で従来どおり。
            prefiltered *= iblIntensity;
            const float vis = lerp(1.0, gn.skyVisR, saturate(gn.conf * giParams.w));
            // 金属は常に満額（滑らかでも黒にしない）。誘電体はラフネスで 0.. 1（光沢のある床が斜めから見て明るくなりすぎない）。
            const float fillW = lerp(smoothstep(0.1, 0.6, roughness), 1.0, metallic);
            prefiltered = prefiltered * vis + UNO_SHADE_SANITIZE(gn.irrR) * ((1.0 - vis) * fillW);
        }
#ifndef UNO_SHADE_LITE
        // ★反射プローブ: 箱の中の画素は、焼いたキューブ（部屋の中身を含む）で空 / DDGI の埋めを置き換える。
        //   プローブの絵は遮蔽込みなので空の可視率は掛けない。SSR / RT 反射が当たった所は直後の lerp でそちらが勝つ。
        [branch] if (probesOn)
        {
            const float4 pr = SampleReflectionProbes(si.worldPos, R, roughness);
            prefiltered = prefiltered * (1.0 - pr.a) + pr.rgb;
        }
#endif
        prefiltered = lerp(prefiltered, ssrRgb, ssrConf);
        float2 envBRDF = g_brdfLUT.SampleLevel(g_brdfSampler, UNO_LUT_UV(NoV, roughness), 0).rg;
        // ★GI モード New: split-sum の LUT（IntegrateBRDF.hlsl）は Fresnel を積分済み（A = ∫(1-Fc)G, B = ∫Fc G）なので、
        //   掛けるのは F0（Karis 2013 / UE と同じ）。視線依存の FresnelSchlickRoughness を掛けると Fresnel を二重に数え、
        //   斜めから見た誘電体（床・葉・壁）で鏡面の環境光が 2 倍前後になる（空の青白い反射が日陰の色を薄める）。
        //   パストレーサー（GGX + Schlick）と一致するのは F0 の方。Legacy は従来どおり（既存シーンの絵を変えない）。
        const float3 specF = giNew ? F0 : F;
        float3 specularIBL = prefiltered * (specF * envBRDF.x + envBRDF.y * bc.F90);
        // マルチスキャッタ: スペキュラを 1 + F0(1/E - 1) 倍。拡散は残りのエネルギー 1 - E_ms だけにする
        //   （白い炉で 拡散 + 鏡面 = 1 を超えないため。msOn = false なら従来の kD / specularIBL のまま）。
        if (msOn)
        {
            specularIBL *= msCompIbl;
            kD = (1.0 - saturate((specF * envBRDF.x + envBRDF.y * bc.F90) * msCompIbl)) * (1.0 - metallic);
        }

#ifdef UNO_SHADING_V2
        // V2: 地平線オクルージョン（IBL・反射プローブ・SSR が入った後の鏡面に掛ける。幾何法線の面より下へ向く反射を落とす）
        [branch] if ((v2Flags & UNO_V2_FLAG_HORIZON_OCC) != 0u)
        {
            float3 Ng = normalize(si.worldNormal);
            if (dot(Ng, N) < 0.0) Ng = -Ng;
            specularIBL *= UnoV2HorizonOcclusion(dot(R, Ng), _clusterReserved[2].z);
        }
#endif
        // ★AO の掛け方（二重計上の解消）:
        //   SSGI/SSR が担当していない分にだけ AO を掛ける。どちらも「実際に届いた光」を
        //   画面空間で積分した結果なので遮蔽は織り込み済み。そこへ AO を重ねると
        //   窪みが二重に暗くなる。
        float aoDiff = lerp(ao, 1.0, ssgiConf);
#ifdef UNO_SHADING_V2
#ifndef UNO_SHADE_LITE
        if (v2Lvb) aoDiff = s.ao;   // 画面空間の遮蔽は上の放射照度に入っている。残りは材質 AO だけ
#endif
#endif
        float3 aoDiffV = float3(aoDiff, aoDiff, aoDiff);
#ifndef UNO_SHADE_LITE
        if (aoMultiBounce) aoDiffV = UnoGtaoMultiBounce(aoDiff, albedo);
#endif
        // 鏡面遮蔽（Lagarde 2014）: AO と NoV・粗さから鏡面の可視率を近似。ao=1 なら so=1。
        float  soExp = exp2(-16.0 * roughness - 1.0);
        float  so    = saturate(pow(max(NoV + ao, 1e-4), soExp) - 1.0 + ao);
#ifdef UNO_SHADING_V2
        // V2: GTSO（Lagarde の近似を置き換える）。ao は SSAO x 材質 AO。
        [branch] if ((v2Flags & UNO_V2_FLAG_GTSO) != 0u)
#ifdef UNO_SHADE_LITE
            so = UnoV2Gtso(dot(N, R), ao, roughness);
#else
            so = UnoV2Gtso(dot(v2Bent, R), ao, v2Lvb ? max(roughness, 0.55) : roughness);   // SSILVB でなければ v2Bent = N（従来と同じ）
            // ★下限 0.55: 可視の範囲を 1 つの円錐とみなす近似の誤差ぶん、縁をぼかす。滑らかな金属のローブのままだと 0/1 で切れ、球に縁のはっきりした暗い三日月が出る。
#endif
#endif
        float aoSpec = lerp(so, 1.0, ssrConf);
        float3 ambBase = kD * diffuseIBL * aoDiffV + specularIBL * aoSpec;
#ifdef UNO_SHADING_V2
#ifndef UNO_SHADE_LITE
        // SSILVB: 反射の遮られた分は真っ黒ではなく、近くの遮蔽物の平均の色が映る（無いと金属の床側が黒く欠ける）。
        if (v2Lvb) ambBase += (specF * envBRDF.x + envBRDF.y * bc.F90) * v2NearL * ((1.0 - aoSpec) * s.ao);
#endif
#endif
        [branch] if (extFlags != 0u)
        {
            // シーン: 下層を 1 - max3(C)·E(N·V) で減衰し、シーンの方向アルベド × 拡散の放射照度を足す
            //   （シーンの葉は広いので、反射方向のプリフィルタではなく拡散の irradiance で近似する）
            if ((extFlags & UNO_EXT_SHEEN) != 0u)
                ambBase = ambBase * bc.sheenScaleV + bc.sheenColor * (sheenE * irradiance) * aoDiffV;
            // クリアコート: コート法線の反射方向をコートの粗さでもう 1 回引く（反射プローブ・SSR / RT 反射も同じ置き換え）
            if ((extFlags & UNO_EXT_COAT) != 0u)
            {
                const float3 Rc  = reflect(-V, bc.Nc);
                const float  NcV = max(dot(bc.Nc, V), 0.0);
                float3 pc = g_prefilteredMap.SampleLevel(g_iblSampler, Rc, bc.coatRoughness * maxPrefilterMip).rgb;
                if (giNew)
                {
                    pc *= iblIntensity;
                    const float visC = lerp(1.0, gn.skyVisR, saturate(gn.conf * giParams.w));
                    pc = pc * visC + UNO_SHADE_SANITIZE(gn.irrR) * ((1.0 - visC) * smoothstep(0.1, 0.6, bc.coatRoughness));
                }
#ifndef UNO_SHADE_LITE
                [branch] if (probesOn)
                {
                    const float4 prc = SampleReflectionProbes(si.worldPos, Rc, bc.coatRoughness);
                    pc = pc * (1.0 - prc.a) + prc.rgb;
                }
#endif
                pc = lerp(pc, ssrRgb, ssrConf);
                const float2 ec = g_brdfLUT.SampleLevel(g_brdfSampler, UNO_LUT_UV(NcV, bc.coatRoughness), 0).rg;
                const float  coatE = (0.04 * ec.x + ec.y) * coatMsIbl;
                ambBase = ambBase * bc.coatAttenV + (bc.coat * coatE) * pc * aoSpec;
            }
        }
        ambient = ambBase * (giNew ? 1.0 : iblIntensity);
        dbgDiff = kD * diffuseIBL * aoDiffV;
        dbgSpec = specularIBL * aoSpec;
        dbgIrr  = irradiance;
        dbgIblIrr = g_irradianceMap.SampleLevel(g_iblSampler, N, 0).rgb * iblIntensity;
    }
    else
    {
        // 従来フォールバック（ライト ambient のみ）
        // metallic は拡散反射を持たない → (1-metallic) でスケール。F0 項は環境反射の簡易近似。
        float3 ambientDiffuse  = albedo * (1.0 - metallic);
        float3 ambientSpecular = lerp(F0, ssrRgb, ssrConf);
        // 環境光へ AO を乗算（直接光は遮蔽しない）。
        ambient = ambientStrength * (ambientDiffuse + ambientSpecular) * ao;
#ifndef UNO_SHADE_LITE
        const float3 aoDiffMB = aoMultiBounce ? UnoGtaoMultiBounce(ao, albedo) : float3(ao, ao, ao);
        if (aoMultiBounce)
            ambient = ambientStrength * (ambientDiffuse * aoDiffMB + ambientSpecular * ao);
#endif
        // ★屋内は envMap が空＝hasIBL=0 なので、ここが DDGI の本命の経路。
        //   固定 ambient（部屋のどこでも同じ明るさ）をプローブの irradiance で置き換える。
        //   AO は掛けたまま: プローブ間隔 2m は皺や隅の小さな遮蔽を持っていないので、
        //   そこは従来どおり SSAO の担当（SSGI と違い二重計上にならない）。
        ambient = lerp(ambient,
                       (ddgiIrr * ambientDiffuse + ambientStrength * ambientSpecular) * ao,
                       ddgiConf);
#ifndef UNO_SHADE_LITE
        if (aoMultiBounce)
            ambient = lerp(ambientStrength * (ambientDiffuse * aoDiffMB + ambientSpecular * ao),
                           ddgiIrr * ambientDiffuse * aoDiffMB + ambientStrength * ambientSpecular * ao,
                           ddgiConf);
#endif
        // SSGI があるなら拡散側をその放射照度で置き換える（AO は掛けない）。
        ambient = lerp(ambient,
                       ssgiRgb * ambientDiffuse + ambientStrength * ambientSpecular * ao,
                       ssgiConf);
#ifdef UNO_SHADING_V2
#ifndef UNO_SHADE_LITE
        [branch] if (v2Lvb)
        {
            const float3 v2Far = lerp(float3(ambientStrength, ambientStrength, ambientStrength), ddgiIrr, ddgiConf);
            const float3 v2Mat = aoMultiBounce ? UnoGtaoMultiBounce(s.ao, albedo) : float3(s.ao, s.ao, s.ao);
            ambient = UnoV2ComposeIrradiance(v2Far, ssgiRgb, v2T8.r, v2Known) * ambientDiffuse * v2Mat
                    + ambientStrength * ambientSpecular * ao;
        }
#endif
#endif
#ifndef UNO_SHADE_LITE
        // ★反射プローブ（IBL 無しの屋内）: 固定 ambient の鏡面（F0 一色）をプローブの映り込みで置き換える。
        //   split-sum の LUT は IBL ブロックのものと同じ意味だが、ここでは解析近似（Karis 2014）で足りる。
        [branch] if (probesOn)
        {
            const float3 Rp  = reflect(-V, N);
            const float  NoVp = max(dot(N, V), 0.0);
            const float4 pr  = SampleReflectionProbes(si.worldPos, Rp, roughness);
            const float4 c0 = float4(-1.0, -0.0275, -0.572, 0.022);
            const float4 c1 = float4( 1.0,  0.0425,  1.04, -0.04);
            const float4 rr = roughness * c0 + c1;
            const float  aa = min(rr.x * rr.x, exp2(-9.28 * NoVp)) * rr.x + rr.y;
            const float2 ab = float2(-1.04, 1.04) * aa + rr.zw;
            const float  soExp2 = exp2(-16.0 * roughness - 1.0);
            const float  so2    = saturate(pow(max(NoVp + ao, 1e-4), soExp2) - 1.0 + ao);
            float3 probeSpec = pr.rgb * (F0 * ab.x + ab.y) * so2 * msCompIbl;
#ifdef UNO_SHADING_V2
            [branch] if ((v2Flags & UNO_V2_FLAG_HORIZON_OCC) != 0u)
            {
                float3 Ngp = normalize(si.worldNormal);
                if (dot(Ngp, N) < 0.0) Ngp = -Ngp;
                probeSpec *= UnoV2HorizonOcclusion(dot(Rp, Ngp), _clusterReserved[2].z);
            }
#endif
            // 既存の鏡面（F0 * ambientStrength）を重み分だけ引いて、プローブの寄与を足す。SSR が当たった所は SSR 優先。
            ambient -= ambientStrength * ambientSpecular * ao * pr.a * (1.0 - ssrConf);
            ambient += probeSpec * (1.0 - ssrConf);
        }
#endif
    }

#ifndef UNO_SHADE_LITE
    // 検証用（set_gi_mode の debugStage bit3）: 最寄りのプローブの状態を色で見る。赤 = 無効（壁の中）/ 緑 = 有効 /
    // 青 = 再配置オフセットの大きさ（間隔比 0..0.45 を 0..1 に）。ふだんは giParams2.x = 0 で何も読まない。
    if (giNew && giParams2.x > 0.5)
    {
        const uint3 cnt = uint3(ddgiCounts.xyz);
        const float3 g  = (si.worldPos - ddgiOrigin.xyz) / max(ddgiSpacing.xyz, 1e-4);
        const int3 c = clamp(int3(round(g)), int3(0, 0, 0), int3(cnt) - 1);
        const uint3 sc = (uint3(c) + uint3(ddgiScroll0.xyz)) % cnt;   // 記憶領域の座標（カスケード 0 のみ）
        const float4 pd = DdgiLoadProbeData(DdgiProbeIndex(sc, cnt), cnt);
        const float off = saturate(length(pd.xyz) / max(ddgiSpacing.x, 1e-4) / 0.45);
        return float3(pd.w < 0.5 ? 1.0 : 0.0, pd.w >= 0.5 ? 0.6 : 0.0, off);
    }
    // 検証用（set_gi_mode の debugStage bit5-7 → giParams2.y = 1..7）: シーンの単位のまま項を 1 つだけ出す
    //   （パストレーサーの bounces / 光源の ON/OFF と突き合わせて、どの項がずれているかを数値で見る）。
    //   1 = 直接光 / 2 = 拡散の環境光（kD·albedo·irradiance·AO）/ 3 = 鏡面の環境光 / 4 = 拡散に使った irradiance（albedo 前）/
    //   5 = DDGI の irradiance（法線方向）/ 6 = IBL の irradiance キューブ（× iblIntensity）/ 7 = (AO, DDGI conf, SSGI conf)
    if (giNew && giParams2.y > 0.5)
    {
        const uint sel = uint(giParams2.y + 0.5);
        if (sel == 1u) return Lo;
        if (sel == 2u) return dbgDiff;
        if (sel == 3u) return dbgSpec;
        if (sel == 4u) return dbgIrr;
        if (sel == 5u) return ddgiIrr;
        if (sel == 6u) return dbgIblIrr;
        return float3(ao, ddgiConf, ssgiConf);
    }
#endif
    return ambient + Lo + decalEmissive;
}

// color : 自己発光まで足し終えたリニア HDR の色。
// ★alpha をここへ渡さない理由: 旧 PSMain は alpha（albedo.a * opacity）を return の位置で計算していた。
//   引数にすると呼び出しの前に評価され、命令が上へ動く（DXIL のテキストが変わる。意味は同じ）。
float3 UnoShadeFinish(float3 color, UnoShadeInput si)
{
#ifndef UNO_SHADE_LITE
    // カスケード可視化デバッグ（shadowParams.w>0.5）
    if (shadowParams.w > 0.5f)
    {
        float3 tint[4] = { float3(1,0.4,0.4), float3(0.4,1,0.4), float3(0.4,0.4,1), float3(1,1,0.4) };
        color *= tint[SelectCascade(si.viewDepth)];
    }

    // クラスタ可視化デバッグ（clusterExtra.z: 1=ライト複雑度ヒートマップ / 2=クラスタ境界）
    color = ApplyClusterDebug(color, si.svPos, si.worldPos);
    // デカール枚数ヒートマップ（clusterExtra.z == 3。dx12_render_debug decalCount）
    color = ApplyDecalDebug(color, si.svPos, si.worldPos);
#endif

#ifdef UNO_PHYSICAL_LIGHTS
    // 物理ライティング単位（Q2）: シーン RT の 1.0 = 1 nit。R16G16B16A16_FLOAT の上限（65504）を超えると inf になり、
    // ポスト（ブルーム / TAA）が NaN を撒く。鏡面のピークなど極端な値はここで頭打ちにする（表示の白は EV100 で決まる）。
    color = min(color, 6.0e4);
#endif

#ifdef LDR_OUTPUT
    // LDR 直出力バリアント（サムネイル等、ポストプロセスを通らない R8G8B8A8 RT 用）
    color = ACESFilm(color);
    color = pow(color, 1.0 / 2.2);
#endif
    // 通常経路はリニア HDR のまま scene RT(R16G16B16A16_FLOAT) へ出力する。
    // トーンマップ(ACES)+ガンマは PostProcess の最終段で一括適用（bloom が
    // トーンマップ前の正しい輝度エネルギーを拾えるようにするため）。

    return color;
}

// 戻り値: rgb = リニア HDR の最終色 / a = s.opacity（BLEND PSO でだけ意味を持つ。不透明 PSO は無視）
float4 UnoShadeForward(UnoSurface s, float3 N, UnoShadeInput si)
{
    const float3 lit = UnoShadeLighting(s, N, si);
    // ===== 自己発光（emissive）=====
    // ★影・AO・ライティングを一切通さずそのまま足す（デカールの emissive と同じ扱い）。
    //   リニア HDR のまま出すので、1 を超えた分はブルームがそのまま拾う。
    const float3 color = lit + s.emissive;
    return float4(UnoShadeFinish(color, si), s.opacity);
}

#endif // FORWARD_SHADE_HLSLI
