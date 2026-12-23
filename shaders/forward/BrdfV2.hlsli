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
static const uint UNO_V2_FLAG_BENT_NORMAL_AO = 1u << 6;   // W3-C5: t8 / t17 を SSILVB が作った（ベント法線つきの AO と、足す照り返し）
static const uint UNO_V2_FLAG_CASCADE_DITHER = 1u << 5;   // W1-C6: カスケード境界のブレンドを IGN のディザで片方だけサンプルする

// ★-D UNO_BRDFV2_MATH_ONLY=1（IntegrateBRDFV2.hlsl の compute）は PerFrame の cbuffer が無いので、_clusterReserved を読む関数だけ除く。
#ifndef UNO_BRDFV2_MATH_ONLY
uint UnoV2Flags() { return asuint(_clusterReserved[2].x) & 0xFFu; }
#endif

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

// 幾何法線の面より下にある光を当てない（地平線の漏れ。W2-C9）。NgoL = dot(幾何法線, 光の向き)。-0.05 以下で 0、+0.05 以上で 1（その間は線形）。
//   法線マップで曲げたシェーディング法線が光へ向いていても、本当の面は光に背を向けている画素に光が出るのを防ぐ。強さ k は 1 + k (g - 1)（k = 0 で恒等）。
float UnoV2GeoTerminator(float NgoL, float k)
{
    const float g = saturate((NgoL + 0.05) * 10.0);
    return saturate(1.0 + k * (g - 1.0));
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

// W3-C5 / LS-07: SSILVB の結果で環境光の拡散を組み立てる。
//   farIrr  = 遠方の放射照度（DDGI / IBL）、nearIrr = 画面に見えている遮蔽物からの照り返し、vis = コサイン加重の可視率、
//   known   = 遮蔽のうち色が分かった割合（vis + known + 不明 = 1）。
//   ★不明な分（画面の外・裏を向いた面）は、遠方の光の UNO_V2_UNKNOWN_FILL 倍が返ってくるとみなす。0 だと隅が黒く沈み、1 だと接地の遮蔽が消える。
static const float UNO_V2_UNKNOWN_FILL = 0.5;
float3 UnoV2ComposeIrradiance(float3 farIrr, float3 nearIrr, float vis, float known)
{
    return farIrr * (vis + UNO_V2_UNKNOWN_FILL * saturate(1.0 - vis - known)) + nearIrr;
}

// ===========================================================================
// W2-C9 / MH-2: 直接光の BRDF v2。★CPU の写しは src/renderer/ShadingV2Math.h（式を変えるときは両方を同時に。
//   tests/shading_brdf_test.cpp が CPU 側の性質を固定している）。式は論文から自作:
//   height-correlated Smith（Heitz 2014）/ EON（Portsmouth, Kutz, Hill 2025）/ 球光（Karis 2013）/ 球冠 VNDF（Dupuy and Benyoub 2023）。
//   フラグは PfSlot::ShadingV2b（_clusterReserved[11]）。x = 太陽の角半径 θs[rad]、y = sin θs（0 = 円盤なし）、z = BRDF v2 のフラグ（asuint）。
//   Lighting.hlsli / ForwardShade.hlsli は下の関数を呼ぶだけ（式をそちらへ書かない）。
// ===========================================================================
static const uint UNO_BRDF2_CORRELATED = 1u << 0;   // 相関型 Smith + LUT v2（t7 が 64x66 の v2 になる）+ 対称の層の合成（bit2 と同時に立つ）
static const uint UNO_BRDF2_EON        = 1u << 1;
static const uint UNO_BRDF2_SYMALBEDO  = 1u << 2;
static const uint UNO_BRDF2_SPHERE     = 1u << 3;
static const uint UNO_BRDF2_SUNDISK    = 1u << 4;

#ifndef UNO_BRDFV2_MATH_ONLY
uint UnoV2BrdfFlags() { return asuint(_clusterReserved[11].z) & 0x1Fu; }
#endif

// ---- LUT v2（64 x 66 RGBA16F）。rg = A, B / b = E_1 / a = E_sheen。行 64（x = roughness）: rg = A_avg, B_avg / b = E_1 の平均 ----
float2 UnoV2LutUv(float mu, float r)
{
    return float2(clamp(mu * 64.0, 0.5, 63.5) / 64.0, clamp(r * 64.0, 0.5, 63.5) / 66.0);
}
float2 UnoV2LutAvgUv(float r)
{
    return float2(clamp(r * 64.0, 0.5, 63.5) / 64.0, 64.5 / 66.0);
}

// 相関型 Smith の可視項 V = G / (4 NoL NoV)。alpha = roughness^2。
float UnoV2Vis(float NoL, float NoV, float alpha)
{
    const float a2 = alpha * alpha;
    const float gv = NoL * sqrt(NoV * NoV * (1.0 - a2) + a2);
    const float gl = NoV * sqrt(NoL * NoL * (1.0 - a2) + a2);
    return 0.5 / max(gv + gl, 1.0e-5);
}
// GGX の D。分母の下限 1e-7 は V1 と同じ（alpha が小さい面の点光源の針の頂点を a2 / 1e-7 で頭打ちにする）。球光 / 太陽の円盤は gain = (alpha/alpha')^2 を後で掛けるので、
//   下限も gain 倍に縮める（D · gain の頭打ちが a2 / 1e-7 のまま = 広がった像の頂点が潰れない。gain = 1 なら V1 と同じ式）。
float UnoV2D(float NoH, float alpha, float gain)
{
    const float a2 = alpha * alpha;
    const float d = NoH * NoH * (a2 - 1.0) + 1.0;
    return a2 / max(3.14159265 * d * d, 1.0e-7 * gain);
}

// 光ごとの E_F(mu_i) 用の A, B の解析近似（tools/shading/brdf_v2_fit.py。mu と roughness 0.04..1 の有理式。LUT を引かない）。
float UnoV2Rat(float m, float r, float4 n0, float4 n1, float4 d0, float4 d1)
{
    // 単項: 1, m, r, m r, m^2, r^2, m^2 r, m r^2。分母は先頭の 1 を除く 7 項（係数の並びは ShadingV2Math.h の RatV2 と同じ）
    const float mr = m * r;
    const float4 fa = float4(1.0, m, r, mr);
    const float4 fb = float4(m * m, r * r, m * mr, r * mr);
    const float num = dot(n0, fa) + dot(n1, fb);
    const float den = 1.0 + dot(d0.xyz, fa.yzw) + dot(float4(d0.w, d1.xyz), fb);
    return num / max(den, 0.05);
}
float UnoV2AnalyticA(float mu, float rough)
{
    const float m = saturate(mu), r = clamp(rough, 0.04, 1.0);
    return saturate(UnoV2Rat(m, r,
        float4(-0.120782378, 3.20911388, 2.65753124, -18.9223994), float4(27.5928381, -1.54456685, -29.6217810, 18.9761540),
        float4(2.61262325, 0.121918267, -18.5495799, 26.0221529), float4(0.0157068389, -24.9752514, 21.9068114, 0.0)));
}
float UnoV2AnalyticB(float mu, float rough)
{
    const float m = saturate(mu), r = clamp(rough, 0.04, 1.0);
    return saturate(UnoV2Rat(m, r,
        float4(1.00687664, -2.26681848, -1.09414045, 2.19553611), float4(1.2261351, 0.40980452, -0.8922996, -0.59944291),
        float4(1.20854957, 0.40241278, -21.4072782, 18.64634954), float4(6.96790579, -29.12346537, 43.28952556, 0.0)));
}

// 鏡面層の方向アルベド E_F = (F0 A + F90 B)(1 + F0 (1/E_1 - 1))。F0=1 の E_1 は補償の分母だけ（層の合成の E には使わない）。
float3 UnoV2LayerAlbedo(float3 F0, float F90, float A, float B, float E1)
{
    return (F0 * A + F90 * B) * (1.0 + F0 * (1.0 / max(E1, 0.05) - 1.0));
}
// 対称の albedo scaling: kD = (1 - E_F(mo))(1 - E_F(mi)) / (1 - E_F,avg)
float3 UnoV2SymKd(float3 EFo, float3 EFi, float3 EFavg)
{
    return (1.0 - EFo) * (1.0 - EFi) / max(1.0 - EFavg, 1.0e-3);
}

// ---- EON の拡散（rho は色）-----------------------------------------------------------------------------------
float UnoV2EonG(float mu)
{
    const float x = 1.0 - saturate(mu);
    return (((0.05163484 * x - 0.28873711) * x + 0.459733) * x + 0.06617438) * x;
}
float UnoV2EonAf(float r) { return 1.0 / (1.0 + 0.28779340 * r); }
float3 UnoV2EonDiffuse(float3 rho, float r, float NoV, float NoL, float LoV)
{
    const float Af = UnoV2EonAf(r);
    const float s = LoV - NoL * NoV;
    const float t = (s > 0.0) ? max(max(NoL, NoV), 1.0e-4) : 1.0;
    const float fss = Af * (1.0 + r * s / t);
    const float Eo = Af * (1.0 + r * UnoV2EonG(NoV)), Ei = Af * (1.0 + r * UnoV2EonG(NoL)), Ea = Af * (1.0 + r * 0.07324890);
    const float3 rhoMs = rho * rho * Ea / max(1.0 - rho * (1.0 - Ea), 1.0e-4);
    const float3 fms = rhoMs * ((1.0 - Eo) * (1.0 - Ei) / max(1.0 - Ea, 1.0e-4));
    return (rho * fss + fms) * 0.31830988618;
}

// ---- 1 灯ぶんの拡散 / 鏡面（f。cos は掛けない）----------------------------------------------------------------
// 拡散: kD · (EON または Lambert)。flags の SYMALBEDO が立てば対称の層の合成（EFo = 視線側の E_F、EFavg = E_F,avg）、無ければ V1 と同じ (1 - F(V.H))。
float3 UnoV2Diffuse(float NoV, float NoL, float LoV, float VoH, float3 albedo, float3 F0, float F90, float metallic, float roughness,
                    float3 EFo, float3 EFavg, uint flags)
{
    float3 kD;
    [branch] if ((flags & UNO_BRDF2_SYMALBEDO) != 0u)
    {
        const float Ai = UnoV2AnalyticA(NoL, roughness), Bi = UnoV2AnalyticB(NoL, roughness);
        kD = UnoV2SymKd(EFo, UnoV2LayerAlbedo(F0, F90, Ai, Bi, Ai + Bi), EFavg);
    }
    else
        kD = 1.0 - (F0 + (F90 - F0) * pow(saturate(1.0 - VoH), 5.0));
    kD *= (1.0 - metallic);
    const float3 fd = ((flags & UNO_BRDF2_EON) != 0u) ? UnoV2EonDiffuse(albedo, roughness, NoV, NoL, LoV) : albedo * 0.31830988618;
    return kD * fd;
}
// 鏡面: D · V · F · gain。D は本来の alpha で評価する（球光 / 太陽の円盤は NoH を代表点の向きで取り、広がった alpha' は gain = (alpha/alpha')^2 の正規化だけに使う。Karis 2013 の式 (10)(14)）。
float3 UnoV2Specular(float NoV, float NoL, float NoH, float3 F, float alpha, float gain, uint flags)
{
    float vis;
    [branch] if ((flags & UNO_BRDF2_CORRELATED) != 0u)
        vis = UnoV2Vis(NoL, NoV, alpha);
    else
    {
        const float k = (sqrt(alpha) + 1.0) * (sqrt(alpha) + 1.0) / 8.0;   // V1 の分離型 G（BrdfExt.hlsli の UnoBxG1）と同じ
        vis = (NoV / (NoV * (1.0 - k) + k)) * (NoL / (NoL * (1.0 - k) + k)) / (4.0 * NoV * NoL + 0.0001);
    }
    return UnoV2D(NoH, alpha, gain) * vis * F * gain;
}

// ---- VNDF（球冠。Dupuy and Benyoub 2023）: PT_BRDF_V2 の等方 GGX の鏡面葉の半ベクトル（局所座標。z = 法線）----------------------
//   pdf_L = D(H) G1(V) / (4 NoV)。重み f cos / pdf = G(相関型) / G1(V)（NDF のサンプルより分散が小さい）。
float3 UnoV2SampleVndfCap(float3 V, float alpha, float2 u)
{
    const float3 vh = normalize(float3(alpha * V.x, alpha * V.y, V.z));
    const float phi = 6.28318530718 * u.x;
    const float z = (1.0 - u.y) * (1.0 + vh.z) - vh.z;
    const float sinT = sqrt(saturate(1.0 - z * z));
    const float3 nh = float3(sinT * cos(phi) + vh.x, sinT * sin(phi) + vh.y, z + vh.z);
    return normalize(float3(alpha * nh.x, alpha * nh.y, max(0.0, nh.z)));
}
float UnoV2SmithG1(float NoX, float alpha)
{
    const float a2 = alpha * alpha;
    return 2.0 * NoX / max(NoX + sqrt(a2 + (1.0 - a2) * NoX * NoX), 1.0e-6);
}

// ---- 球光（Karis 2013）と太陽の円盤 ----------------------------------------------------------------------------
float UnoV2SphereAlphaPrime(float alpha, float radius, float dist)
{
    return saturate(alpha + radius / (3.0 * max(dist, 1.0e-4)));
}
// 反射ベクトル R に最も近い球上の点への方向（toLight = 光源中心 - 表面点、未正規化）
float3 UnoV2SphereRepDir(float3 toLight, float3 R, float radius)
{
    const float3 cr = dot(toLight, R) * R - toLight;
    return normalize(toLight + cr * saturate(radius / max(length(cr), 1.0e-4)));
}
// 太陽の円盤: R が円盤（半角 θs。cos = cosT、sin = sinT）の中なら L、外なら縁の方向
float3 UnoV2SunDiskDir(float3 L, float3 R, float cosT, float sinT)
{
    const float rl = dot(R, L);
    if (rl >= cosT) return L;
    const float3 p = R - rl * L;
    const float len = length(p);
    if (len < 1.0e-6) return L;
    return cosT * L + p * (sinT / len);
}
#endif // UNO_SHADING_V2

#endif // UNO_BRDF_V2_HLSLI
