// FxSmokeNozzle.hlsl - 発煙筒の口元。細く速い噴流と、煙の根元を内側から照らす小さな火。上は FxSmokePlume の立体に渡す。
//   自作。格子 [1,1], blend alpha, resolution half。レイヤーの duration は 0
//   p0 = x 濃さ（1/m）, y 流れの速さ m/s, z 終わりの長さ 秒（FxSmokePlume の p1.x と同じ）, w 火の高さ m
//   p1 = x 自分の光の届き方, y 夜の空の明るさの倍率
//   p3 = FxSmokePlume の p3 と同じ（x 口の高さ, y 口の半径, z 広がり, w 渡し終わる高さ）
//   colA.rgb = 火の色と強さ, colB.rgb = 煙の色（アルベド）
#include "FxRealVolume.hlsli"

static float  gOn, gTop, gNightN, gNightK, gJet;
static float3 gOfs;
void Setup()
{
    const float stop = gTime.z > 0.0f ? gTime.z - gP[0].z : 1e6f;
    gOn = smoothstep(-0.02f, 0.10f, gTime.x) * (1.0f - smoothstep(stop - 0.9f, stop + 0.1f, gTime.x));   // 噴く勢い
    gJet = gP[3].w * (1.0f + 1.0f * (1.0f - smoothstep(0.30f, 0.90f, gTime.x)));   // 出だしの 0.5 秒は、立体が育つまで噴流が高く伸びる
    gTop = min(gJet, gP[3].x + 0.03f + gP[0].y * 1.1f * gTime.x);                                       // 出始めは先端が伸びる
    gOfs = RvSeedOfs();
    const float dim = 1.0f / (1.0f + 6.0f * gSunDir.w * dot(gSunCol.rgb, 0.333f));
    gNightK = smoothstep(0.15f, 0.45f, dim); gNightN = lerp(1.0f, max(gP[1].y, 1.0f), dim);
}
float Rad(float y) { const float u = max(y - gP[3].x, 0.0f); return (gP[3].y + gP[3].z * u) * lerp(0.35f, 1.0f, gOn) * (1.0f + 0.7f * exp(-6.0f * gTime.x)); }   // 出だしは勢いで太い
float2 Lean(float y) { const float u = max(y - gP[3].x, 0.0f); return float2(0.10f * u + 0.16f * u * u, 0.03f * u) + 0.10f * u * float2(sin(3.1f * gTime.w), sin(2.3f * gTime.w + 1.0f)) * 0.4f; }
void RvBounds(out float3 lo, out float3 hi)
{
    Setup();
    const float r = 1.5f * Rad(gJet) + 0.10f;
    lo = float3(-r, 0.0f, -r); hi = float3(r + 0.1f, gTop, r);
    if (gOn <= 0.0f) lo.x = hi.x + 1.0f;
}
float RvSkip(float3 p) { return (length(p.xz - Lean(p.y)) - 1.5f * Rad(p.y)) * 0.8f; }
RvSample RvField(float3 p, float3 rd)
{
    RvSample s = (RvSample)0;
    gRvSkyUp = lerp(gRvSkyUp, dot(gRvSkyUp, float3(0.25f, 0.55f, 0.20f)).xxx, gNightK); gRvSkyDn = lerp(gRvSkyDn, dot(gRvSkyDn, float3(0.25f, 0.55f, 0.20f)).xxx, gNightK);   // 夜は空の青を抜く（FxSmokePlume とそろえる。何度掛けても同じ）
    const float r = Rad(p.y), u = max(p.y - gP[3].x, 0.0f);
    const float2 q = (p.xz - Lean(p.y)) / r;
    // 噴流と一緒に速く昇る模様。太るほど塊も大きくなる
    const float  f = 0.5f / (r + 0.03f), along = log(1.0f + u * gP[3].z / gP[3].y) / max(gP[3].z, 0.01f) * 0.18f;
    const float4 n = RvNoise(float3(q.x * 0.16f, along - frac(gTime.w * gP[0].y * 0.42f), q.y * 0.16f) + gOfs, f * 0.4f) - 0.5f;
    const float  grow = smoothstep(0.0f, 0.25f, u);
    float e = 0.95f - length(q + n.gb * 0.9f * grow) + (0.25f + 0.9f * grow) * n.r;
    e -= 2.2f * smoothstep(0.40f * gJet, 0.95f * gJet, p.y + 0.25f * n.g);
    e -= 1.5f * smoothstep(gTop - 0.12f, gTop, p.y + 0.10f * n.r) * step(gTop, gJet - 1e-4f);
    const float d = smoothstep(0.0f, 0.45f, e) * gOn * (1.0f - smoothstep(0.50f * gJet, 0.92f * gJet, p.y));
    if (d < 0.002f) return s;
    s.sigma = d * gP[0].x / (1.0f + 5.0f * u) * (1.0f - 0.8f * smoothstep(0.35f, 0.9f, u / max(gJet - gP[3].x, 0.05f)));   // 上へ行くほど、立体に溶け込ませる
    // 火: 口のすぐ上の芯。ちらつきながら上でちぎれる
    const float flick = 0.8f + 0.35f * sin(gTime.w * 41.0f) * sin(gTime.w * 27.0f + 1.3f);
    const float h = u / max(gP[0].w * flick, 1e-3f);
    const float fire = saturate(1.15f - h - 0.55f * dot(q, q) + 1.1f * n.a) * step(gP[3].x - 0.02f, p.y);
    s.emit = gColA.rgb * (fire * fire * gOn) * float3(1.0f, 0.30f + 0.55f * fire, 0.05f + 0.45f * fire * fire);
    const float3 near = gColA.rgb * float3(1.0f, 0.42f, 0.16f) * (lerp(0.055f, 0.105f, gNightK) * gOn * flick * exp(-u / lerp(0.13f, 0.30f, gNightK)) * (0.6f + 0.8f * saturate(0.5f - n.r)));   // 煙の中で散った火の光
    s.emit += gColB.rgb * near;
    s.scat = RvSmokeLit(gColB.rgb, 1.1f * d * saturate(1.0f - dot(normalize(float3(q.x, 0.2f, q.y)), RvSunLocal())), 0.6f + 0.35f * saturate(length(q)), dot(rd, RvSunLocal()), p, 0.0f);
    s.scat += gColB.rgb * gRvSkyUp * (0.55f * (gNightN - 1.0f)) + gColB.rgb * FxOwnLight(FxToWorld(p)) * gP[1].x;
    return s;
}
FxV2P  VSMain(FxVIn i) { return RvBoxVS(i); }
float4 PSMain(FxV2P i) : SV_Target { return RvMarch(i, 28u); }
