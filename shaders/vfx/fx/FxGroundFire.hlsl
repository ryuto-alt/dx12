// FxGroundFire.hlsl - 爆発の跡に残る小さな火。instance 1 つ = 1 か所。根元の太い舌が 3 本、昇りながらちぎれ、順に弱って消える。
//   自作。格子 [1,1], blend alpha, resolution full。火の色は FxFireDetail の FdColor。周りを照らす分は、同じ場所に .uvfx の lights を置く
//   煙に埋もれる分: 煙と同じ .uvol を volume に書くと、カメラから火までの煙の濃さを読んで隠す（煙の後 = order 大に 1 枚だけ置く。start と duration は煙のレイヤーと同じにする）
//   p0 = x 置き場の広がりの倍率, y 置き場の回し rad, z 火の高さ m, w 根元の太さ m
//   p1 = x 明るさ, y 風（高さ 1m あたり +X へ m）, z 点き始める秒, w 点くまでの秒
//   p2 = x 煙の縁の始まり, y 煙の縁の終わり, z 濃さ 1 の遮り 1/m（0 = 隠さない）, w 火の手前を何 m 読むか
//   colA.rgb = 色の掛け算
#include "FxFireDetail.hlsli"
float    VlDensity(float3 p) { return 0.0f; }
void     RvBounds(out float3 lo, out float3 hi) { lo = -1.0f; hi = 1.0f; }
float    RvSkip(float3 p) { return 0.0f; }
RvSample RvField(float3 p, float3 rd) { return (RvSample)0; }

// 置き場（m と rad。中心から）, 大きさ, 消える時刻 0..1。等間隔だと札を並べたように見えるので、2 つは寄せ、1 つは離し、残りは煙の奥へ。lights の置き場も同じ表から出す
static const float4 kSpot[6] = { float4(1.55f, -2.05f, 1.60f, 1.00f), float4(1.98f, -1.80f, 0.62f, 0.52f), float4(2.95f, -0.42f, 0.95f, 0.72f),
                                 float4(1.15f,  1.25f, 1.25f, 0.88f), float4(0.95f, -1.00f, 0.80f, 0.60f), float4(2.35f,  2.90f, 0.42f, 0.40f) };

FxV2P VSMain(FxVIn i)
{
    const uint  id = i.iid;
    const float4 spot = kSpot[id % 6u];
    const float ang = spot.y + gP[0].y, r = spot.x * gP[0].x, size = spot.z, age = gTime.x - gP[1].z - 0.35f * FxRand(id, 12u);
    const float end = max(gTime.z - gP[1].z, 0.1f) * spot.w;
    const float life = smoothstep(0.0f, gP[1].w, age) * (1.0f - smoothstep(0.40f * end, end, age));
    const float flick = 0.86f + 0.30f * (FxNoise2(float2(gTime.x * lerp(8.0f, 4.0f, saturate(size - 0.4f)), 3.1f * float(id))) - 0.5f) * 2.0f;   // 小さい火ほど速く揺れる
    const float3 c = float3(cos(ang) * r, 0.0f, sin(ang) * r);
    const float3 cw = FxToWorld(c);
    if (life <= 0.02f) return FxCull();
    const float  H = gP[0].z * size * (0.25f + 0.75f * life) * flick, W = gP[0].w * size * lerp(0.75f, 1.45f, FxRand(id, 14u)) * (0.5f + 0.5f * life);
    const float2 uv = FxGridUv(i.vid);
    const float  hw = 1.7f * W + 0.30f * H + abs(gP[1].y) * H, hh = 0.62f * H + 1.1f * W;
    const float3 toC = normalize(gCamPos.xyz - cw), side = normalize(cross(float3(0, 1, 0), toC) + float3(1e-5f, 0, 0));
    FxV2P o = (FxV2P)0;
    o.wpos  = FxToWorld(c + float3(0, 0.5f * H, 0)) + side * ((uv.x * 2.0f - 1.0f) * hw) + normalize(cross(toC, side)) * ((1.0f - uv.y * 2.0f) * hh);
    o.pos   = mul(float4(o.wpos, 1.0f), gViewProj);
    o.uv    = uv; o.viewZ = dot(o.wpos - gCamPos.xyz, gCamFwd.xyz); o.iid = id;
    o.a = float4(c, H); o.b = float4(W, life, FxRand(id, 16u), FxRand(id, 17u));
    return o;
}

// カメラと火の間の煙を通って届く割合。火の手前だけを読む
float SmokeSeen(float3 ro, float3 rd, float tFire, float jit)
{
    if (gP[2].z <= 0.0f || gVolSrv.x == 0xFFFFFFFFu) return 1.0f;
    const float a = max(tFire - gP[2].w, 0.02f), st = (tFire - a) / 8.0f;
    float tau = 0.0f;
    gFxVolTemp = false;
    [loop] for (uint k = 0u; k < 8u && tau < 5.0f; ++k)
        tau += smoothstep(gP[2].x, gP[2].y, FxVolume(ro + rd * (a + st * (float(k) + jit)), gTime.x).x) * st * gP[2].z;
    return exp(-tau);
}

float4 PSMain(FxV2P i) : SV_Target
{
    const float  H = i.a.w, W = i.b.x, life = i.b.y;
    const float3 ro = FxToLocal(gCamPos.xyz) - i.a.xyz, rd = normalize(FxToLocal(i.wpos) - i.a.xyz - ro);
    // 火のまわりの縦の円柱だけを進む
    const float  R = 1.6f * W + 0.2f * H, a = max(dot(rd.xz, rd.xz), 1e-5f), b = dot(ro.xz, rd.xz), q = b * b - a * (dot(ro.xz, ro.xz) - R * R);
    if (q <= 0.0f) discard;
    const float s = sqrt(q);
    float t0 = max((-b - s) / a, 0.02f), t1 = (-b + s) / a;
    if (rd.y < -1e-4f) t1 = min(t1, -ro.y / rd.y);
    t1 = min(t1, FxSceneZ(i.pos.xy) / max(dot(FxDirToWorld(rd), gCamFwd.xyz), 1e-3f));
    if (t1 <= t0) discard;
    const uint  n = FxSteps(clamp(uint((t1 - t0) / 0.045f), 10u, 28u));   // 太い火ほど細かく（粗いと根元に輪が出る）
    const float dt = (t1 - t0) / float(n), up = 1.5f * gTime.x;
    gRvPix = max(FxPxWorld(i.viewZ), 0.5f * dt);
    float T = 1.0f, tSum = 0.0f; float3 e = 0.0f;
    [loop] for (uint k = 0u; k < n && T > 0.04f; ++k)
    {
        const float3 p = ro + rd * (t0 + dt * (float(k) + 0.5f));
        const float  h = p.y / H;
        if (h < -0.02f || h > 1.15f) continue;
        const float3 np = float3(p.x, p.y * 0.45f - 0.45f * up, p.z);
        const float4 m = RvNoise(np * 1.3f + i.b.zwz, 1.3f), f = RvNoise(np * 3.1f + i.b.wzz * 1.7f, 3.1f);
        float d = -1.0f;
        [unroll] for (uint j = 0u; j < 3u; ++j)   // 高さと位置のちがう舌を 3 本
        {
            const float ja = (float(j) + i.b.z) * 2.2f, jh = j == 0u ? 1.0f : 0.45f + 0.35f * frac(i.b.w * float(j) * 3.7f + 0.25f * sin(gTime.x * (5.0f + float(j)) + ja));
            const float2 c = float2(cos(ja), sin(ja)) * (j == 0u ? 0.12f : 0.55f) * W + float2(gP[1].y * p.y, 0.0f) + (m.ra - 0.5f) * (0.55f * h * H);
            const float  u = saturate(h / jh), w = W * (j == 0u ? 0.75f : 0.5f) * pow(1.0f - u, 0.75f) * (0.75f + 0.8f * u);
            d = max(d, h > jh ? -1.0f : 1.0f - length(p.xz - c) / max(w, 1e-3f));
        }
        const float v = d + (1.5f * (f.a - 0.5f) + 0.9f * (f.g - 0.5f)) * (0.35f + 0.9f * h);
        const float den = smoothstep(0.0f, 0.35f, v) * smoothstep(-0.10f, 0.12f, h + 0.16f * (m.g - 0.5f));   // 根元は不ぞろいに薄くする（平らに切れると、板に見える）
        if (den <= 0.0f) continue;
        const float al = 1.0f - exp(-den * dt * 9.0f / max(W, 0.05f) * 0.35f);
        const float heat = 0.18f + 0.75f * saturate(v) * (1.0f - 0.55f * h) + 0.10f * life;
        e += T * al * FdColor(heat, 3.2f);
        tSum += T * al * (t0 + dt * (float(k) + 0.5f));
        T *= 1.0f - al;
    }
    if (T > 0.996f) discard;
    float seen = SmokeSeen(FxToLocal(gCamPos.xyz), rd, tSum / (1.0f - T), 0.5f);
    // 根元が煙に隠れた火は、全体も隠す（上だけ残ると、床から離れて浮いて見える）
    const float3 eye = FxToLocal(gCamPos.xyz), foot = float3(i.a.x, 0.10f * H, i.a.z) - eye;
    const float  root = SmokeSeen(eye, normalize(foot), length(foot), 0.5f);
    seen = min(seen, root) * smoothstep(0.10f, 0.40f, root);
    seen *= smoothstep(0.01f, 0.12f, seen);   // ほとんど隠れた火は形を見せない（煙が照る分は lights が受け持つ）
    const float A = (1.0f - T) * 0.85f * seen;
    if (A < 0.003f) discard;
    return FxMix(e * gColA.rgb * gP[1].x * seen, 0.0f, A);
}
