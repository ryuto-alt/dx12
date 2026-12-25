// FxGasFlame.hlsl - 流体計算を焼いた立体（.uvol）で描く、燃え続ける炎。根元は薄く青く、上でちぎれて離れ、黒い煙が下から橙に照らされる。
//   自作。素材は tools/vfx_bake/volume/flamewall.py。格子 [1,1], blend alpha, resolution half, volume に .uvol を書く。
//   duration はエフェクトの duration（= 素材の周期）と同じにする。模様は通しの時刻で流れるので、繰り返しても飛ばない
//   p0 = x 炎の濃さ（1/m）, y 煙の濃さ（炎に対する倍率）, z 細かい模様の強さ 0..1, w 模様の細かさ（1 m あたりの周回数）
//   p1 = x 光り始める温度, y 白くなる温度, z 光の強さ, w 昇る速さ m/s（細かい模様の流れ）
//   p2 = x 根元の青の強さ, y 煙が炎に照らされる強さ, z 上で消え始める高さ m, w 消え終わる高さ m
//   p3 = x 渦で読む場所を曲げる量 m, y 燃え上がる速さ（秒。置いてからの 1 回だけ。小さな火から始まり、-X の端から +X へ走って、一度高く噴く）, z 走る向きの長さ（1 / 全長 m）
//   colA.rgb = 炎の色の掛け算, colB.rgb = 煙の地の色（アルベド）
#define GAS_WARP gP[3].x
#include "FxRealGas.hlsli"

static float3 gOfs;
static float  gLit;    // 0 = まだ火が届いていない
static float  gRise;   // 燃え上がりの高さの倍率（点いた直後は低く、一度高く噴いてから 1 に落ち着く）
// 端（-X）から +X へ火が走る。置いてからの 1 回だけ
float Rise(float3 p)
{
    const float T = max(gP[3].y, 0.01f), u = gTime.w / T;
    gLit = 1.0f;
    if (u > 6.5f) return 1.0f;
    const float c = FxNoise3(float3(p.x * 0.42f, 0.37f, p.z * 0.25f) + gOfs.zxy, 0.0f).r;
    const float lead = u - 1.15f * saturate(0.5f + p.x * gP[3].z) - 1.1f * saturate(0.62f - c), w = max(lead, 0.0f);
    gLit = smoothstep(-0.42f, -0.05f, lead);
    return 0.055f + 0.10f * saturate(c * 2.0f - 0.6f) * (1.0f - saturate(w)) + (1.0f - 0.055f) * (1.0f - exp(-2.6f * w * w)) * (1.0f + 0.62f * exp(-0.9f * (w - 1.2f) * (w - 1.2f)));
}
Gas GasRead(float3 p)
{
    Gas g = (Gas)0;
    gRise = Rise(p);
    // 左右の端: 外へ行くほど低く、まばらに（引きで見て、垂直に切れた箱に見せない）
    float side = 0.0f;
    const float ex = abs(p.x);
    [branch] if (ex > 0.75f)
    {
        const float c = FxNoise3(float3(p.x * 1.5f, p.y * 0.35f - 0.45f * gTime.w, p.z * 0.8f) + gOfs.yxz, 0.0f).g - 0.5f;
        gRise *= 1.0f - 0.66f * smoothstep(0.75f, 2.05f, ex + 0.7f * c);
        side = smoothstep(1.15f, 2.25f, ex + 1.1f * c + 0.10f * p.y);
    }
    const float f = gP[0].w, up = saturate(p.y / 0.9f);
    const float3 stretch = float3(1.0f, 0.42f, 1.0f);
    const float4 a = GasFlow(p, f * stretch, float3(0.15f, gP[1].w, 0.0f), gOfs);
    const float4 b = GasFlow(p.zxy * float3(1.0f, 1.0f, 1.0f), f * 2.3f * stretch.xzy, float3(0.0f, 0.15f, gP[1].w * 1.1f), gOfs.yzx);
    g.n = 1.2f * (a.r - 0.5f) + 0.75f * (b.g - 0.5f);
    g.at = p + ((a.gba - 0.5f) * float3(1.0f, 1.3f, 1.0f) + 0.40f * (b.bar - 0.5f)) * (gP[3].x * (0.25f + 0.75f * up));
    g.at.y = max(g.at.y, 0.0f) / gRise;
    const float2 v = FxVolume(g.at, gTime.x);
    g.raw = v.x;
    if (v.x < 0.004f) return g;
    const float top = smoothstep(gP[2].z, gP[2].w, p.y);
    // 根元: 床から離れる高さを場所ごとに変え、所々で途切れさせる（下の端を真っすぐにしない）
    float foot = 0.0f;
    [branch] if (p.y < 0.55f)
    {
        const float c = smoothstep(0.36f, 0.66f, RvNoise(float3(p.x * 0.66f, 0.10f * gTime.w, p.z * 1.1f) + gOfs.yzx, 1.1f).g);
        foot = 1.0f - smoothstep(0.0f, 0.16f, p.y + 0.03f - (0.15f * c + 0.15f * g.n) * saturate(2.0f * gRise));
    }
    const float s = v.x + gP[0].z * g.n * smoothstep(0.0f, 0.15f, v.x) - 0.75f * top - 0.60f * foot - 1.3f * (1.0f - gLit) - 0.85f * side;
    g.dens = smoothstep(0.03f, 0.24f, s) * (1.0f + 0.9f * (1.0f - smoothstep(0.1f, 0.7f, p.y)));   // 根元は濃く（昼の床が透けて白い脚に見えない）
    g.temp = v.y * (1.0f + 0.55f * g.n);
    const float hot = smoothstep(gP[1].x, gP[1].x + 0.25f, g.temp);
    g.sig = lerp(gP[0].y, 1.0f, hot);
    return g;
}
void GasShade(Gas g, float3 p, out float3 emit, out float3 scat)
{
    // 炎: 温度が上がるほど急に明るい。暗い赤 → 橙 → 黄 → 白
    //   根元はまだ混ざっていない燃料で温度が低い: 暗くするのではなく、同じ色の並びの上で橙の側へ戻す
    //   細い筋: 縦に長く引き伸ばした模様で、舌の中と先に鋭い明暗を入れる
    const float3 ff = float3(2.6f, 0.62f, 2.6f);
    const float  fil = saturate(0.42f + 1.15f * GasFlow(p + (g.at - p) * 0.6f, ff, float3(0.1f, gP[1].w * 1.25f, 0.0f), gOfs.zxy).b);
    const float root = (1.0f - smoothstep(0.04f, 0.34f + 0.25f * g.n, p.y)) * smoothstep(0.02f, 0.25f, g.raw);
    const float h = saturate((g.temp - gP[1].x) / max(gP[1].y - gP[1].x, 1e-3f)) * (1.0f - 0.56f * root) * fil
        // 両端は燃料を足して計算してあり、根元に熱がたまって丸い白い塊になる。端の低い所だけ抑え、模様を深くする
        * (1.0f - smoothstep(0.9f, 1.5f, abs(p.x)) * (1.0f - smoothstep(0.45f, 1.1f, p.y)) * saturate(0.36f - 0.7f * g.n));
    const float e = 2.9f * h + 15.0f * pow(h, 2.7f);
    emit = gColA.rgb * (gP[1].z * e) * float3(1.0f, 0.070f + 0.50f * pow(h, 1.1f), 0.004f + 0.42f * h * h * h);
    // 青い炎（ガスの火のときだけ）。橙に重ねると桃色になるので、光っていない所にだけ出す
    emit += float3(0.02f, 0.16f, 0.75f) * (gP[2].x * root * saturate(0.5f + g.n) * (1.0f - smoothstep(0.02f, 0.12f, h)));
    // 煙: 下と中の火に照らされる
    const float r1 = 0.09f;
    const float sky = exp(-3.5f * FxVolume(g.at + float3(0.0f, r1, 0.0f), gTime.x).x);
    const float under = exp(-3.0f * FxVolume(g.at - float3(0.0f, r1, 0.0f), gTime.x).x);
    const float ky = exp(-4.0f * FxVolume(g.at + gGasKey * r1, gTime.x).x);
    const float glow = FxVolumeGlow(float3(p.x, p.y / gRise, p.z), gTime.x);
    const float crev = 0.6f + 0.8f * saturate(0.5f - g.n);
    const float3 fire = float3(1.0f, 0.27f, 0.045f) * ((14.0f * glow + 2.4f * under * exp(-0.55f * p.y)) * gP[2].y * gLook.x);
    scat = gColB.rgb * crev * (lerp(gRvSkyDn * 0.2f, gRvSkyUp, sky) * 0.7f + gGasKeyCol * (1.7f * ky) + fire + FxOwnLight(FxToWorld(p)) * (0.05f * under));
}
FxV2P  VSMain(FxVIn i) { return RvBoxVS(i); }
float4 PSMain(FxV2P i) : SV_Target
{
    gOfs = RvSeedOfs();
    return GasMarch(i, 66u, gP[0].x, 0.056f);
}
