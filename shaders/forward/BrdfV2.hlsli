// ===========================================================================
// BrdfV2.hlsli — UNO_SHADING_V2 の区画（W1-C3 MH-0a の枠。W2-C3 で W1-C5 の UnoV2* を移した）。
//
//   -D UNO_SHADING_V2=1 でコンパイルした .cso（shaders/manifest/lane_c.cmake の *V2_PS）と、
//   ForwardGraph の実行時コンパイル（shadingRevision==2 のとき）だけが、この枠の内側を見る。
//   V1 の .cso は UNO_SHADING_V2 を定義しないので、このファイルを #include しても 1 命令も変わらない。
//
//   include するのは forward/Lighting.hlsli だけ（ClusterCommon.hlsli の _clusterReserved の後）。別のファイルから足すときは、
//   同じ変更で src/resource/ShaderRegistry.cpp の依存表（staticDeps）にも "forward/BrdfV2.hlsli" を足すこと
//   （ShaderIncludeDeps テストが漏れを検出する）。配布ビルドは GraphMaterialSystem::BakeForBuild が、
//   プロジェクトのシーンに shadingRevision=2 が 1 つでもあれば、グラフ材質を V1 と V2 の両方で焼く。
//
//   入った / 入る予定のもの（docs/SHADING_V2.md の表）:
//     C5   マイクロシャドウ / GTSO / horizon occlusion のフラグ定数と UnoV2* 関数（W2-C3 で Lighting.hlsli から移動。式は不変。C9 で変える）
//     MH-2 直接光の BRDF v2（height-correlated Smith、EON の拡散、層の合成、球と太陽の円盤、F82）
// ===========================================================================
#ifndef UNO_BRDF_V2_HLSLI
#define UNO_BRDF_V2_HLSLI

#ifdef UNO_SHADING_V2
static const uint UNO_V2_FLAG_MICRO_SHADOW = 1u << 0;
static const uint UNO_V2_FLAG_HORIZON_OCC  = 1u << 1;
static const uint UNO_V2_FLAG_GTSO         = 1u << 2;
static const uint UNO_V2_FLAG_CSM_RECEIVER = 1u << 3;   // W1-C6: Epic の動的 CSM の受光側の法線オフセット
static const uint UNO_V2_FLAG_GATHER_PCSS  = 1u << 4;   // W1-C6: Gather ベースの PCSS（動的 CSM の分だけ）
static const uint UNO_V2_FLAG_CASCADE_DITHER = 1u << 5;   // W1-C6: カスケード境界のブレンドを IGN のディザで片方だけサンプルする

uint UnoV2Flags() { return asuint(_clusterReserved[2].x) & 0xFFu; }

// Chan 2018: saturate(|N.L| + 2 ao^2 - 1)。強さ k は 1 + k (ms - 1)（k=1 で標準、0 で恒等）。
float UnoV2MicroShadow(float NoL, float ao, float k)
{
    const float ms = saturate(abs(NoL) + 2.0 * ao * ao - 1.0);
    return saturate(1.0 + k * (ms - 1.0));
}

// 反射ベクトルが幾何法線の面より下へ潜る分を落とす（Filament の horizon fade）。saturate(1 + k R.Ng)^2。
float UnoV2HorizonOcclusion(float rDotNg, float k)
{
    const float h = saturate(1.0 + k * rDotNg);
    return h * h;
}

// 球面キャップの重なり（Oat & Sander 2007）。cosCap = キャップの半角の cos、cosDistance = 中心どうしの角度の cos。
float UnoV2CapsIntersection(float cosCap1, float cosCap2, float cosDistance)
{
    const float r1 = acos(clamp(cosCap1, -1.0, 1.0));
    const float r2 = acos(clamp(cosCap2, -1.0, 1.0));
    const float d  = acos(clamp(cosDistance, -1.0, 1.0));
    if (min(r1, r2) <= max(r1, r2) - d) return 1.0 - max(cosCap1, cosCap2);
    if (r1 + r2 <= d) return 0.0;
    const float delta = abs(r1 - r2);
    const float x = 1.0 - saturate((d - delta) / max(r1 + r2 - delta, 1.0e-4));
    return (x * x * (3.0 - 2.0 * x)) * (1.0 - max(cosCap1, cosCap2));
}

// GTSO（Jimenez 2016）。可視円錐（cos^2 Av = 1 - ao）と反射ローブ円錐（cos As = 2^(-3.32193 alpha^2)）の重なりを、
// 同じローブと半球の重なりで割る（ao = 1 なら 1。地平線で切れる分は horizon とスプリットサムの LUT が持つ）。NoR = N.R（軸は N と R の中間 = 近似ベントノーマル）。
float UnoV2Gtso(float NoR, float ao, float roughness)
{
    const float alpha = max(roughness * roughness, 1.0e-4);
    const float cosAs = exp2(-3.32193 * alpha * alpha);
    const float cosAv = sqrt(saturate(1.0 - ao));
    // 近似ベントノーマル: 軸を N と R の中間へ傾ける（真のベントノーマルが入る LS-07 まで）。
    //   軸 = normalize(N+R) なら軸と R のなす角は N と R の半分: cos = sqrt((1+NoR)/2)。N のままだと掠める角度で R が円錐の外へ出て黒い縁になる。
    const float cosD = sqrt(saturate(0.5 + 0.5 * NoR));
    const float iv = UnoV2CapsIntersection(cosAv, cosAs, cosD);
    const float i0 = UnoV2CapsIntersection(0.0, cosAs, cosD);
    return (i0 > 1.0e-4) ? saturate(iv / i0) : 1.0;
}
#endif // UNO_SHADING_V2

#endif // UNO_BRDF_V2_HLSLI
