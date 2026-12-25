// FxHitMark.hlsl - 弾痕。深度から戻した面へ貼り、くぼみは視線をずらして奥行きを見せる。寿命の終わりに消える（ずっと残すのは、場面のデカールの役目）。
//   ローカルの +Y = 面の外向き。自作。格子 [1,1], blend alpha, order は粉より先
//   p0 = 種類（0 = コンクリート, 1 = 金属, 2 = 木, 3 = ガラス〔深度のない板でも出るよう、面の上に直接張る〕, 4 = 土）, 穴の半径 m, 欠けの半径 m, 深さ m
//   p1 = 粉の付く半径 m, 粉の濃さ, 赤熱の長さ 秒, ひびの長さ m   p2 = 消え始める秒, 0, 0, 0
//   colorA = 割れたての色, colorB = 穴とすすの色, colorC = 赤熱（金属）・ガラスのひびに映る光の色
#include "FxCommon.hlsli"
float Reach() { return max(max(gP[0].z * (gP[0].x > 1.5f && gP[0].x < 2.5f ? 4.4f : 1.7f), gP[1].x), gP[1].w) * 1.05f; }
FxV2P VSMain(FxVIn i)
{
    const float R = Reach(); const float2 uv = FxGridUv(i.vid);
    if (gP[0].x > 2.5f && gP[0].x < 3.5f) { FxV2P g = FxEmit(float3(uv.x * 2.0f - 1.0f, 0.0f, uv.y * 2.0f - 1.0f) * R + float3(0, 0.003f, 0), float3(0, 1, 0), uv, i.iid); return g; }
    const float3 c = FxToWorld(0.0f); const float vz = dot(c - gCamPos.xyz, gCamFwd.xyz), r = R * 1.5f * gLook.w; if (vz < 0.05f || gDepthP.z < 0.5f) return FxCull();
    const float3 to = gCamPos.w > 0.5f ? -gCamFwd.xyz : normalize(gCamPos.xyz - c); const float3 q = c + to * min(r, vz * 0.5f); FxV2P o = FxEmit(0.0f, float3(0, 1, 0), uv, i.iid);
    o.wpos = q + FxBillboard(uv, r, r); o.pos = mul(float4(o.wpos, 1.0f), gViewProj); o.viewZ = dot(o.wpos - gCamPos.xyz, gCamFwd.xyz); return o;
}
// くぼみの深さ 0..1 と、欠けの縁の値（1 = 内側）
float2 Pit(float2 p, float2 seed, int kind)
{
    if (kind == 2)
    {
        // 木: 目に沿って縦に裂ける。細い筋ごとに長さが違い、先がとがる。穴も筋に沿った細い裂け目
        const float sx = p.x / 0.0034f + 1.1f * FxNoise2(float2(p.y * 34.0f, seed.x)) + 0.6f * FxNoise2(float2(p.y * 120.0f, seed.y)), id = floor(sx), h = FxHash2(int2(int(id) + 50, int(seed.x * 40.0f))), h2 = FxHash2(int2(int(id) + 50, int(seed.y * 40.0f) + 9)), da = abs(sx - id - 0.5f) * 2.0f;
        const float near = exp(-pow(abs(p.x) / (gP[0].z * 0.75f), 2.0f)), mid = (h2 - 0.5f) * 0.6f * gP[0].z, Lw = gP[0].z * 4.0f * (0.12f + 0.88f * h * h) * near * (1.0f - 0.55f * da), y = abs(p.y - mid);
        const float e2 = saturate((Lw - y) / max(Lw * 0.30f, 1e-4f)) * step(0.10f, near), slit = saturate((gP[0].y * (0.9f + 3.2f * h2) * (1.0f - 0.5f * da) - y) / (gP[0].y * 0.5f)) * smoothstep(gP[0].y * 1.15f, gP[0].y * 0.45f, abs(p.x));
        return float2(saturate(e2 * (0.12f + 0.42f * h2) * (0.6f + 0.4f * da) + slit), e2);
    }
    const float2 q = p; const float r = length(q), a = atan2(q.y, q.x); const float2 dir = q / max(r, 1e-5f);
    const float ang = FxNoise2(dir * 1.7f + seed) * 0.9f + FxNoise2(dir * 4.6f + seed.yx) * 0.45f, fine = FxNoise2(p * 190.0f + seed), chip = kind == 0 ? (FxNoise2(p * 95.0f + seed) - 0.5f) * 0.55f + (FxNoise2(p * 240.0f + seed.yx) - 0.5f) * 0.30f : 0.0f;
    const float edge = gP[0].z * (0.38f + (kind == 0 ? 0.46f : 0.68f) * ang + chip) * (kind == 1 ? 0.0f : 1.0f) + gP[0].y, e = saturate((edge - r) / max(edge * 0.8f, 1e-4f)), hole = saturate((gP[0].y - r) / (gP[0].y * 0.35f) + 0.5f);
    const float steps = floor(FxNoise2(p * 75.0f + seed.yx * 2.0f) * 3.0f) / 3.0f;                                                            // 欠けの面は段々に割れている
    return float2(saturate(e * (0.45f + 0.30f * steps + 0.18f * fine)) * 0.55f + hole, e);
}
float4 PSMain(FxV2P i) : SV_Target
{
    const int kind = int(gP[0].x + 0.5f); const float t = gTime.x, keep = 1.0f - smoothstep(gP[2].x, max(gTime.z, gP[2].x + 0.01f), t); float3 wp = i.wpos;
    if (kind != 3) { const float z = FxSceneZ(i.pos.xy); if (z > 1e8f) discard; const float3 rd = i.wpos - gCamPos.xyz; wp = gCamPos.w > 0.5f ? i.wpos + gCamFwd.xyz * (z - i.viewZ) : gCamPos.xyz + rd * (z / max(dot(rd, gCamFwd.xyz), 1e-4f)); }
    const float3 lp = FxToLocal(wp); float2 p = lp.xz; const float px = max(FxFloorPx(p, wp), 1e-5f); if (abs(lp.y) > 0.035f || length(p) > Reach()) discard;
    const float2 seed = float2(FxRand(3u, 1u), FxRand(3u, 2u)) * 31.0f; const float turn = kind == 2 ? 0.0f : FxRand(3u, 3u) * FX_TAU; p = FxRot(p, turn); const float r = length(p); const float2 dir = p / max(r, 1e-5f);
    const float3 vl = normalize(FxDirToLocal(gCamPos.w > 0.5f ? -gCamFwd.xyz : gCamPos.xyz - wp)); const float2 vs = FxRot(vl.xz, turn) / max(vl.y, 0.25f);
    float3 add = 0.0f;
    if (kind == 3)
    {
        // ガラス: 小さい穴、まわりの白く砕けた粉、放射と輪のひび
        const float ph = atan2(p.y, p.x) / FX_TAU, N = 13.0f, a = (ph + 0.5f) * N + 0.5f * FxNoise2(dir * 1.3f + r * 6.0f + seed), id = floor(a), jr = 0.25f + 0.5f * FxHash2(int2(int(id) + int(seed.x * 50.0f), 3)), da = abs(a - id - jr) * FX_TAU / N * r;
        const float len = gP[1].w * lerp(0.35f, 1.0f, FxHash2(int2(int(id), int(seed.y * 40.0f)))), w = 0.00055f * saturate(1.15f - r / len); float ln = saturate((w - da) / px + 0.5f) * min(1.0f, w / px * 1.5f) * step(r, len);
        const float b = pow(r / gP[1].w, 0.7f) * 5.0f + 0.6f * FxHash2(int2(int(floor(a - jr)), 21)), ib = floor(b + 0.5f), rr = gP[1].w * pow(max(ib, 0.01f) / 5.0f, 1.43f), w2 = 0.00040f; ln = max(ln, saturate((w2 - abs(b - ib) * gP[1].w * 0.26f) / px + 0.5f) * min(1.0f, w2 / px * 1.5f) * step(0.5f, FxHash2(int2(int(floor(a - jr)), int(ib) + 60))) * step(rr, len) * step(0.5f, ib));
        // 中心は、抜けた穴のまわりに曇った細かいひび（網の目に割れた粒ごとに、曇り方が違う）
        const float2 cg = p * 330.0f + seed + 0.8f * FxNoise2(p * 160.0f); const float2 ci = floor(cg); float d1 = 9.0f, d2 = 9.0f, ch = 0.0f;
        [unroll] for (int cy = -1; cy <= 1; ++cy) [unroll] for (int cx = -1; cx <= 1; ++cx) { const int2 cc = int2(ci) + int2(cx, cy); const float2 o2 = float2(cx, cy) + float2(FxHash2(cc), FxHash2(cc + 57)) - frac(cg); const float dq = dot(o2, o2); if (dq < d1) { d2 = d1; d1 = dq; ch = FxHash2(cc + 113); } else d2 = min(d2, dq); }
        const float craze = saturate((0.085f - (sqrt(d2) - sqrt(d1))) / max(px * 330.0f, 0.05f) + 0.5f);
        const float crush = smoothstep(gP[0].z * (0.7f + 0.8f * FxNoise2(dir * 3.0f + seed)), gP[0].y, r) * (0.10f + 0.28f * ch * ch + 0.50f * craze), hole = saturate((gP[0].y * (0.8f + 0.4f * FxNoise2(dir * 2.2f + seed)) - r) / px + 0.5f);
        const float gl = 0.18f + 1.1f * pow(FxNoise2(float2(id * 3.1f, 0.5f) + vs * 2.0f), 2.0f); const float3 c = gColA.rgb * gColC.rgb * (0.5f * FxAmbient(float3(0, 1, 0)) + 0.5f * FxAmbient(FxDirToWorld(float3(0, 1, 0))) + gSunCol.rgb * 0.12f + FxOwnLight(wp) * 0.35f);
        const float al = saturate(max(ln * gl, crush)) * (1.0f - hole); return FxMix(0.0f, lerp(c, gColB.rgb * 0.05f, hole), saturate(al + hole * 0.80f) * keep);
    }
    float2 q = p, h = 0.0f; [unroll] for (uint k = 0u; k < 4u; ++k) { h = Pit(q, seed, kind); q = p - vs * (h.x * gP[0].w); }                 // 視線をくぼみの底まで進める
    const float E = max(px, 0.0012f); const float hx = Pit(q + float2(E, 0), seed, kind).x - h.x, hy = Pit(q + float2(0, E), seed, kind).x - h.x; const float2 sl = clamp(float2(hx, hy) * (gP[0].w / E), -1.6f, 1.6f);
    const float2 ln = FxRot(sl, -turn); const float3 n = normalize(FxDirToWorld(normalize(float3(ln.x, 1.0f, ln.y)))); const float in_ = smoothstep(0.0f, 0.12f, h.y), hole = smoothstep(0.62f, 0.95f, h.x);
    float3 alb = lerp(gColA.rgb * (0.72f + 0.55f * FxNoise2(q * 260.0f)), gColB.rgb, hole); float al = in_;
    if (kind == 0) alb *= lerp(0.42f, 1.0f, smoothstep(0.05f, 0.75f, h.y)) * (0.75f + 0.5f * FxNoise2(q * 90.0f + seed));      // 欠けの縁は元の面の色へなじませる（白い輪郭を残さない）
    if (kind == 2) { const float gr = FxNoise2(float2(q.x * 900.0f, q.y * 40.0f) + seed); alb *= 0.6f + 0.8f * gr; al = saturate(al * (0.75f + 0.5f * gr)); }
    // まわり: 粉のかぶり・細いひび・金属なら塗装のはげた輪と熱の色
    const float halo = exp(-pow(r / max(gP[1].x * (0.35f + 0.5f * FxNoise2(dir * 2.3f + seed)), 1e-4f), 1.4f)) * gP[1].y * (0.55f + 0.9f * FxNoise2(p * 60.0f + seed)) * smoothstep(0.0f, 0.02f, t) * smoothstep(1.0f, 0.55f, r / Reach()); float3 around = gColA.rgb * 0.9f; float ha = saturate(halo);
    if (kind == 0)   // 粉の汚れ: 穴から放射に吹いた筋と、まだらな粉。まるい輪にしない
    {
        const float jet = smoothstep(0.30f, 0.72f, FxNoise2(dir * 4.2f + seed * 1.7f) * 0.65f + FxNoise2(dir * 12.0f + r * 18.0f + seed) * 0.40f), blot = smoothstep(0.25f, 0.75f, FxNoise2(p * 38.0f + seed.yx) * 0.6f + FxNoise2(p * 130.0f + seed) * 0.4f);
        ha = saturate(halo * (0.20f + 1.25f * jet * blot)); around = lerp(gColA.rgb * 0.62f, gColB.rgb * 1.6f, 0.45f * FxNoise2(p * 22.0f + seed));
    }
    if (kind == 0 && gP[1].w > 0.0f) { const float a = (atan2(p.y, p.x) / FX_TAU + 0.5f) * 9.0f + 1.1f * FxNoise2(p * 30.0f + seed) + 0.35f * FxNoise2(p * 120.0f), id = floor(a), da = abs(a - id - 0.5f) * FX_TAU / 9.0f * r, hl = FxHash2(int2(int(id), int(seed.x * 40.0f))), len = gP[1].w * (0.45f + 0.55f * hl) * step(0.30f, hl), w = 0.0019f * sqrt(saturate(1.0f - r / max(len, 1e-3f))); const float cr = saturate((w - da) / px + 0.5f) * min(1.0f, w / px * 1.5f); around = lerp(around, gColB.rgb * 0.4f, cr); ha = max(ha, 0.85f * cr); ha = max(ha, cr * 0.8f); }
    if (kind == 1)
    {
        const float lip = FxBell((r - gP[0].y * 1.35f) / (gP[0].y * 0.35f)), bare = smoothstep(gP[0].z * (0.6f + 0.7f * FxNoise2(dir * 3.0f + seed)), gP[0].y, r), hot = gP[1].z > 0.0f ? exp(-t * 3.0f / gP[1].z) : 0.0f;
        const float3 mn = normalize(FxDirToWorld(normalize(float3(dir.x, 0, dir.y) * (r - gP[0].y * 1.35f) / gP[0].y * lip * 1.6f + float3(0, 1, 0)))), v = normalize(gCamPos.xyz - wp), rf = reflect(-v, mn); around = 0.0f; ha = saturate(max(bare * 0.92f, ha));
        around = gColA.rgb * (FxAmbient(rf) * (0.7f + 0.6f * FxNoise2(p * 700.0f)) + FxOwnLight(wp) * 0.5f + gSunCol.rgb * 0.15f * pow(saturate(dot(rf, gSunDir.xyz)), 12.0f)); add = gColC.rgb * hot * (exp(-r * r / (gP[0].y * gP[0].y * 1.7f)) + 0.05f * bare) * keep;
        const float3 cc = lerp(around, FxLit(gColB.rgb, n), saturate(in_ + hole)); return FxMix(add, cc, saturate(max(ha, in_)) * keep);
    }
    const float3 ln3 = FxOwnLight(wp) * 0.32f, up = FxDirToWorld(float3(0, 1, 0)); const float ao = 1.0f - 0.75f * saturate(h.x);
    const float3 c = lerp(around * (FxAmbient(up) + gSunCol.rgb * (saturate(dot(up, gSunDir.xyz)) / FX_PI) + ln3), (FxLit(alb, n) + alb * ln3) * ao, al);
    return FxMix(add, c, saturate(max(al * 0.97f, ha)) * keep);
}
