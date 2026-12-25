// FxGasDust.hlsl - 計算を焼いた立体（.uvol）で描く、光らない粉と煙（着弾の土煙・発煙筒）。温度の欄には「空の見え方」（gas3d.sky_visible）が入っている。
//   もこもこの陰影、影の側の暗さ、薄い縁の透け（逆光で光る）を持つ。夜でも空の青で面が読める。
//   自作。格子 [1,1], blend alpha, resolution half, volume に .uvol を書く
//   p0 = x 濃さ（1/m）, y 細かい模様の強さ 0..1, z 模様の細かさ（1 m あたりの周回数）, w 縁の締まり（小さいほど鋭い。0.1〜0.5）
//   p1 = x 消え始め（秒。繰り返しは大きくする）, y 渦で読む場所を曲げる量 m, z 歩幅 m, w 模様の流れる速さ m/s（上へ。繰り返しの素材で使う）
//   p2 = x 逆光の縁の強さ, y 自分の光の届き方, z 夜の空の明るさの倍率, w 消え方のちぎれ 0..1
//   p3 = x 夜の空の青みを抜く割合 0..1（0 = 抜かない。土の色を残して、青い雲に見せない）
//        y 霞になって消える割合 0..1（0 = ちぎれて消える。1 = 模様と縁がやわらぎ、広い薄い霞のまま薄まる）, z 霞み始める秒, w 霞み終わる秒
//   colB.rgb = 粉の色（アルベド）, colC.rgb = 陰の色の掛け算（影の側をわずかに寒色へ）
#define GAS_WARP gP[1].y
#include "FxRealGas.hlsli"

static float3 gOfs;
static float  gGone, gNight, gGrey, gHaze;
Gas GasRead(float3 p)
{
    Gas g = (Gas)0;
    const float f = gP[0].z;
    const float3 vel = float3(0.0f, gP[1].w, 0.0f);
    const float4 a = GasFlow(p, f.xxx, vel, gOfs), b = GasFlow(p.zxy, (f * 2.1f).xxx, vel.zxy, gOfs.yzx);
    g.n = 1.2f * (a.r - 0.5f) + 0.7f * (b.g - 0.5f);
    g.at = p + ((a.gba - 0.5f) + 0.35f * (b.bar - 0.5f)) * (gP[1].y * smoothstep(0.0f, 0.5f, gTime.w + 0.2f));
    g.at.y = max(g.at.y, 0.0f);
    const float2 v = FxVolume(g.at, gTime.x);
    g.raw = v.x; g.temp = v.y; g.sig = 1.0f;
    if (v.x < 0.004f) return g;
    const float low = (1.0f - smoothstep(0.10f, 0.42f, p.y)) * smoothstep(0.05f, 0.30f, gTime.x);   // 床にふれる所は薄く広がって消える（下の縁を一直線に切らない）
    const float s = v.x + gP[0].y * (1.0f - 0.72f * gHaze) * g.n * smoothstep(0.0f, 0.18f, v.x) - gGone * (0.18f + gP[2].w * saturate(0.55f + 1.1f * g.n));
    g.dens = smoothstep(0.02f, 0.02f + gP[0].w + 0.55f * gHaze + 0.40f * low, s) * lerp(1.0f, smoothstep(-0.02f, 0.26f, p.y + 0.20f * g.n), 0.94f * low) * (0.35f + 0.65f * saturate(v.x * 1.8f)) * (1.0f - 0.88f * gGone);
    return g;
}
void GasShade(Gas g, float3 p, out float3 emit, out float3 scat)
{
    emit = 0.0f;
    const float r1 = 0.030f * gGasExt;
    const float k1 = FxVolume(g.at + gGasKey * r1, gTime.x).x, k2 = FxVolume(p + gGasKey * (3.2f * r1), gTime.x).x;
    const float ky = 0.80f * exp(-3.2f * k1 - 2.6f * k2) + 0.20f * exp(-0.7f * (k1 + k2));
    const float crev = 0.62f + 0.76f * saturate(0.5f - g.n);
    const float sky = saturate(g.temp) * crev;
    const float thin = exp(-3.5f * g.raw);                                    // 薄い縁は光が抜ける
    const bool  day = gSunDir.w > 0.5f;
    const float back = day ? pow(saturate(dot(gGasDir, gGasKey) * 0.5f + 0.5f), 3.0f) * thin * gP[2].x : 0.0f;
    float3 amb = lerp(gRvSkyDn * 0.4f, gRvSkyUp, sky) * (0.35f + 0.65f * sky) * gNight, kc = gGasKeyCol, cool = gColC.rgb;
    amb = lerp(amb, dot(amb, float3(0.25f, 0.55f, 0.20f)), gGrey); kc = lerp(kc, dot(kc, float3(0.25f, 0.55f, 0.20f)), gGrey); cool = lerp(cool, dot(cool, 0.333f), gGrey);
    const float3 own = FxOwnLight(FxToWorld(p)) * (gP[2].y * (0.35f + 0.65f * sky));
    scat = gColB.rgb * lerp(cool, 1.0f, saturate(ky + 0.5f * sky)) * (0.85f + 0.4f * g.n) * (amb + kc * (2.0f * ky * (day ? 1.0f : 0.4f * gNight) + 2.2f * back) + own);
}
FxV2P  VSMain(FxVIn i) { return RvBoxVS(i); }
float4 PSMain(FxV2P i) : SV_Target
{
    gOfs = RvSeedOfs();
    gGone = gP[1].x > 0.0f ? smoothstep(gP[1].x, max(gTime.z, gP[1].x + 0.1f), gTime.x) : 0.0f;
    gHaze = gP[3].y > 0.0f ? gP[3].y * smoothstep(gP[3].z, max(gP[3].w, gP[3].z + 0.1f), gTime.x) : 0.0f;
    const float dark = 1.0f / (1.0f + 6.0f * gSunDir.w * dot(gSunCol.rgb, 0.333f));
    gNight = lerp(1.0f, max(gP[2].z, 1.0f), dark); 
    const float blue = saturate(1.6f * (gSunCol.b - gSunCol.r) / max(gSunCol.b, 1e-4f));   // 青い月明かりでも、土の色を保つ
    gGrey = gP[3].x * max(dark, blue);
    return GasMarch(i, 80u, gP[0].x, gP[1].z);
}
