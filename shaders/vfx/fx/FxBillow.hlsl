// FxBillow.hlsl - 立ちのぼる煙の柱。丸い塊が次々に生まれ、転がって太りながら昇り、上でほどける。焼け跡の太い柱から、焚き火の薄い煙まで。
//   自作。素材を使わない（塊の並びを式で作り、塊ごとに回る模様で表面を刻む）。格子 [1,1], blend alpha, resolution half, duration 0。原点が煙の出口
//   p0 = x 出口の半径 m, y 広がり（1 m 昇るごとの半径 m）, z 高さ m, w 昇る速さ m/秒
//   p1 = x 濃さ（1/m）, y 縁の柔らかさ（半径に対する割合。0.05 = くっきり, 0.5 = もや）, z 塊の凹凸の深さ（割合）, w 細かい凹凸の深さ（割合）
//   p2 = x 薄まり始める高さ（0..1）, y 先が +X へ流れる量 m, z しなり m, w 夜の空の明るさの倍率
//   p3 = x 塊の間隔 m, y 出口のなじませ m（炎の中から出るとき大きく）, z 自分の光の届き方
//   colB.rgb = 下の色（アルベド）, colC.rgb = 上の色（アルベド）
#include "FxRealVolume.hlsli"

static float gT, gNightM; static float3 gOfs;
float  Rad(float y)  { return gP[0].x + gP[0].y * max(y, 0.0f); }
float2 Drift(float y) { const float k = saturate(y / gP[0].z), w = gT; return float2(gP[2].y * k * sqrt(k) + gP[2].z * k * (0.6f * sin(0.61f * w - 1.1f * y) + 0.4f * sin(0.357f * w + 2.0f)), gP[2].z * k * (0.6f * sin(0.437f * w - 0.8f * y + 1.0f) + 0.4f * sin(0.29f * w))); }
float  AgeAt(float y) { y = max(y, 0.0f); return y / gP[0].w * (1.0f + 0.40f * y / gP[0].z); }   // 上ほど遅い
float  YAt(float a)   { const float c = 0.40f / gP[0].z; return (sqrt(1.0f + 4.0f * c * gP[0].w * max(a, 0.0f)) - 1.0f) / (2.0f * c); }
void RvBounds(out float3 lo, out float3 hi)
{
    gT = gTime.w; const float R = Rad(gP[0].z) * 1.45f, w = gP[2].z; const float top = min(gP[0].z, YAt(gT) + 1.5f * gP[0].x + 0.1f);
    lo = float3(-R - w + min(gP[2].y, 0.0f), 0.0f, -R - w); hi = float3(R + w + max(gP[2].y, 0.0f), top, R + w);
}
float    RvSkip(float3 p) { return 0.0f; }
RvSample RvField(float3 p, float3 rd) { return (RvSample)0; }
FxV2P    VSMain(FxVIn i) { return RvBoxVS(i); }

struct Puff { float3 c; float r; float age; float id; };
Puff PuffAt(int n)
{
    Puff b; const float dt = gP[3].x / gP[0].w, h1 = FxHash2(int2(n, 17)), h2 = FxHash2(int2(n, 43)), h3 = FxHash2(int2(n, 71));
    b.age = gT - (float(n) + 0.5f * (h1 - 0.5f)) * dt; const float y = YAt(b.age), R = Rad(y), a = float(n) * 2.39996f + h2 * 1.4f;
    b.r = R * lerp(0.62f, 1.05f, h3); b.c = float3(cos(a), 0.0f, sin(a)) * (R * lerp(0.15f, 0.62f, h1)); b.c.xz += Drift(y); b.c.y = y; b.id = float(n); return b;
}
// なめらかにつないだ塊の表面までの距離（中が負）。one / two = 一番近い 2 つ。数える 6 個の両端は重さを 0 にして、入れ替わりの段を出さない
float Shape(float3 p, out Puff one, out Puff two, out float mixw)
{
    const float R = Rad(p.y), k = 0.16f * R, nf = (gT - AgeAt(p.y)) * gP[0].w / gP[3].x; const int n0 = int(floor(nf));
    float sum = 0.0f, w1 = 0.0f, w2 = 0.0f; one = (Puff)0; two = (Puff)0;
    [loop] for (int j = -2; j <= 3; ++j)
    {
        const int n = n0 + j; if (n < 0) continue;
        const Puff b = PuffAt(n); if (b.age <= 0.0f) continue;
        const float d = length((p - b.c) * float3(1.0f, 1.12f, 1.0f)) - b.r, w = exp(-max(d / k, -12.0f)) * saturate(3.0f - abs(float(n) - nf));
        sum += w; if (w > w1) { two = one; w2 = w1; one = b; w1 = w; } else if (w > w2) { two = b; w2 = w; }
    }
    mixw = w1 / max(w1 + w2, 1e-20f);
    return sum > 1e-12f ? -k * log(sum) : 6.0f * k;
}
// 光の厚みを見積もるための、軽い版（近い 4 個だけ）
float Near(float3 p)
{
    const float R = Rad(p.y), nf = (gT - AgeAt(p.y)) * gP[0].w / gP[3].x; const int n0 = int(floor(nf)); float m = 1e3f;
    [unroll] for (int j = -1; j <= 2; ++j) { const Puff b = PuffAt(max(n0 + j, 0)); const float d = length(p - b.c) - b.r + 0.5f * R * saturate(abs(float(n0 + j) - nf) - 1.0f); m = min(m, d); }
    return m;
}
// 塊と一緒に昇り、外側が下へ巻き込むように転がる模様。x = 大きな丸み, y = 細かい丸み（どちらも 平均 0.5、大きいほど膨らむ）
float2 Roll(float3 p, Puff b, float fine)
{
    const float3 q0 = (p - b.c) / b.r; const float rr = length(q0.xz); const float3 ax = rr > 1e-3f ? float3(-q0.z, 0.0f, q0.x) / rr : float3(1, 0, 0);
    const float3 q = FxAround(q0, ax, -0.36f * log(1.0f + 1.6f * b.age) * smoothstep(0.0f, 0.5f, rr));
    const float3 s = q * 0.30f + float3(b.id * 0.371f, b.id * 0.173f, b.id * 0.619f) + gOfs + 0.012f * b.age; const float f = 0.30f / b.r;
    float2 n; n.x = 1.0f - RvNoise(s, f).g; n.y = 0.5f; [branch] if (fine > 0.01f) n.y = lerp(0.5f, 1.0f - RvNoise(s.zxy * 3.1f, f * 3.1f).g, fine); return n;
}
float4 PSMain(FxV2P i) : SV_Target
{
    const bool   ortho = gCamPos.w > 0.5f;
    const float3 ro = ortho ? i.wpos : gCamPos.xyz, rd = ortho ? gCamFwd.xyz : normalize(i.wpos - gCamPos.xyz);
    const float3 lro = FxToLocal(ro), lrd = FxDirToLocal(rd);
    float3 lo, hi; RvBounds(lo, hi);
    const float3 sgn = float3(lrd.x < 0.0f ? -1.0f : 1.0f, lrd.y < 0.0f ? -1.0f : 1.0f, lrd.z < 0.0f ? -1.0f : 1.0f);
    const float3 inv = sgn / max(abs(lrd), 1e-6f), a = (lo - lro) * inv, b = (hi - lro) * inv, tn = min(a, b), tf = max(a, b);
    float t = max(max(tn.x, max(tn.y, tn.z)), ortho ? 0.0f : 0.02f);
    const float zScene = FxSceneZ(i.pos.xy) - (ortho ? i.viewZ : 0.0f);
    const float t1 = min(min(tf.x, min(tf.y, tf.z)), zScene / max(dot(rd, gCamFwd.xyz), 1e-3f));
    if (t >= t1) return 0.0f;
    gOfs = RvSeedOfs(); gRvSkyUp = FxAmbient(float3(0, 1, 0)); gRvSkyDn = FxAmbient(float3(0, -1, 0));
    const float dim = 1.0f / (1.0f + 6.0f * gSunDir.w * dot(gSunCol.rgb, 0.333f)); gNightM = lerp(1.0f, max(gP[2].w, 1.0f), dim);
    gRvSkyUp = lerp(gRvSkyUp, dot(gRvSkyUp, float3(0.25f, 0.55f, 0.20f)).xxx * float3(0.92f, 0.98f, 1.10f), 0.85f) * gNightM; gRvSkyDn *= gNightM;
    const float  scale = max(gLook.w, 1e-4f), inv1 = 1.0f / scale, zk = dot(rd, gCamFwd.xyz), cs = dot(normalize(lrd), RvSunLocal()); const float3 L = gSunDir.w > 0.5f ? RvSunLocal() : normalize(float3(0.3f, 1.0f, 0.2f));
    // 遠く（far01）は歩幅を広く
    const float far01 = smoothstep(3.0f, 6.0f, length(FxToWorld(0.0f) - ro) * inv1); const uint N = FxSteps(uint(lerp(48.0f, 36.0f, far01))); float T = 1.0f, last = t, d0 = 0.0f; float3 sc = 0.0f, s0 = 0.0f; float eL = -1e3f; bool in_ = false;
    [loop] for (uint k = 0u; k < N; ++k)
    {
        if (t >= t1 || T < 0.03f) break;
        const float3 p = lro + lrd * t; const float R = Rad(p.y), rest = (t1 - t) / float(N - k) * 0.35f;
        Puff o, w; float m; const float s = Shape(p, o, w, m), reach = 0.62f * (gP[1].z + gP[1].w) * R + gP[1].y * R;
        if (s > reach) { last = t; d0 = 0.0f; eL = -1e3f; in_ = false; t += max(max(0.75f * (s - reach) * scale, 0.06f * R * scale), rest); continue; }
        gRvPix = max(FxPxWorld(t * zk), 0.012f * R * scale) * inv1;
        const float fine = gP[1].w > 0.0f ? 1.0f - smoothstep(7.0f, 16.0f, t) : 0.0f, hy = p.y / gP[0].z;
        float2 n = Roll(p, o, fine); [branch] if (m < 0.97f) n = lerp(Roll(p, w, fine), n, m);
        const float up = smoothstep(gP[2].x, 1.0f, hy), th = (n.x - 0.5f) * 1.7f, tf2 = (n.y - 0.5f) * 1.7f;
        float e = -s + R * (gP[1].z * (1.0f + 0.6f * up) * th + gP[1].w * tf2);  // 正 = 中
        e -= R * 1.15f * up * up + R * 1.2f * (1.0f - smoothstep(0.0f, max(gP[3].y, 1e-3f), p.y + 0.3f * gP[3].y * th));
        // 縁を越えたら、値の比で表面の位置まで戻る（戻らないと、歩幅の段が大理石の筋に見える）
        if (e > 0.0f && !in_ && eL > -100.0f) { in_ = true; t = lerp(last, t, saturate(-eL / max(e - eL, 1e-5f))) + 0.002f * R * scale; continue; }
        in_ = e > 0.0f; eL = e;
        const float soft = gP[1].y * R * (1.0f + 3.0f * up), d1 = smoothstep(0.0f, soft, e) * (1.0f - 0.80f * up) * (Rad(0.35f * gP[0].z) / max(R, Rad(0.35f * gP[0].z)));
        float3 s1 = 0.0f;
        [branch] if (d1 > 0.003f)
        {
            // 光: 塊の並びだけで、太陽の方と真上の厚みを 2 点ずつ見積もる
            const float a1 = Near(p + L * (0.35f * R)), a2 = Near(p + L * (1.1f * R)), a3 = Near(p + float3(0, 0.8f * R, 0));
            const float sig = min(gP[1].x, 9.0f / R), tau = d1 * sig * R * (0.45f * smoothstep(0.15f * R, -0.45f * R, a1 - 0.25f * R * th) + 0.75f * smoothstep(0.1f * R, -0.7f * R, a2)), open = 1.0f - 0.75f * smoothstep(0.2f * R, -0.7f * R, a3);
            const float crev = lerp(1.0f, 0.42f + 1.16f * saturate(0.5f + 0.75f * th + 0.55f * tf2), saturate(3.0f * gP[1].z) * (1.0f - 0.5f * up));   // 塊の谷は暗く、頭は明るい
            const float3 alb = lerp(gColB.rgb, gColC.rgb, smoothstep(0.0f, 0.7f, hy));
            s1 = RvSmokeLit(alb, 0.55f * tau, saturate(open), cs, p, 0.0f) * crev + alb * FxOwnLight(FxToWorld(p)) * (gP[3].z * crev);
        }
        const float al = 1.0f - exp(-0.5f * (d1 + d0) * gP[1].x * inv1 * (t - last)); sc += (T * al) * lerp(s0, s1, d1 / max(d1 + d0, 1e-5f)); T *= 1.0f - al;
        last = t; s0 = s1; d0 = d1;
        const float stepIn = max(0.45f / (max(d1, 0.05f) * gP[1].x) * scale, max(0.004f * t, lerp(0.018f, 0.032f, far01) * R * scale));
        t += max(FxStride(e > 0.0f ? min(stepIn, 0.22f * R * scale) : clamp(0.6f * -e * scale, lerp(0.030f, 0.050f, far01) * R * scale, 0.3f * R * scale)), rest);
    }
    const float A = saturate((1.0f - T) * (1.0f / 0.97f));
    return FxMix(0.0f, sc / max(1.0f - T, 1e-3f), A);
}
