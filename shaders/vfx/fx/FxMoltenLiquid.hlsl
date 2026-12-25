// FxMoltenLiquid.hlsl - 注がれる溶けた金属と、塊が落ちて跳ね上がるしぶき。厚みのある 1 つの液体の形（距離場）として描くので、断面が丸く、縁が太く、先から粒がちぎれ、重さで溜まりへ戻る。
//   自作。落ちる時刻は FxMolten.hlsli の拍（溜まりの波・火花と同じ）。しぶきは角度ごとの打ち上げの速さと重力だけで決まる
//   格子 [1,1] x 2（0 = 床の近く, 1 = その上の筋）, blend alpha, resolution full。上の端は注ぎ口の中か画面の外に置く
//   p0 = x 落ちる高さ m, y 上の半径 m, z 下の半径 m, w 上の端の横ずれ m（+X）
//   p1 = x 上の端での速さ m/s, y 揺れ m, z しぶきの立つ高さ m（溜まりの面）, w 溜まりへの広がり m
//   p2 = x 太さの変化 0..1, y 膜の量 0..1, z しぶきの打ち上げの速さ m/s, w しぶきの開く半径 m
//   p3 = x 重い塊のふくらみ（筋の半径の何倍か。大きいと炎の形に見える）, y 王冠の縁のそろい方 0..1（1 = 低くそろった輪から、丸い粒が離れる）
//   colA.rgb = 橙, colB.rgb = 冷えかけの赤, colC.rgb = 芯の白
#include "FxMolten.hlsli"
#include "FxRealVolume.hlsli"
#define ML_LOBES 7
static uint   gPart = 0u;
static int    gK[2];
static bool   gOn[2];
static float  gA[2], gV[2], gR[2], gTilt[2];
static float2 gCen[2];
static float4 gLobe[2][ML_LOBES];   // 向き（ラジアン）, 幅, 強さ, 粒の離れる速さ
static float3 gRim[2][ML_LOBES], gDrop[2][ML_LOBES];
static float  gDr[2][ML_LOBES];
static float2 gTop[2];               // しぶき全体の (高さ, 中心からの半径)
static float  gPour;                 // 注ぐ筋までの距離（光のもれ用）
static bool   gFar;                  // Splash が、形から離れた所の仮の距離を返した
static float  gNear;                 // いちばん近い形までの距離（空の所を飛ばすための仮の距離は入れない。縁のにじみと光のもれに使う）

float FallTime(float drop) { const float v = max(gP[1].x, 0.05f); return (sqrt(v * v + 19.6f * max(drop, 0.0f)) - v) / 9.8f; }
float Born(float y)        { return gTime.x - FallTime((1.0f - y) * gP[0].x); }
float Lump(float b, float s) { return FxNoise2(float2(b, s)) - 0.5f; }
float Heavy(float b)       // 床に届くとしぶきが立つ、重い塊。頭が丸く、後ろに尾を引く
{
    const float land = b + FallTime(gP[0].x); const int k = MoLast(land); float h = 0.0f;
    for (int j = 0; j < 2; ++j) { const float d = land - MoHit(k + j); h = max(h, MoPow(k + j) * FxBell(d / (d < 0.0f ? 0.030f : 0.065f))); }
    return h;
}
float Skirt(float h) { h = max(h + 0.014f, 0.0f); return gP[1].w * (0.7f * exp(-h / 0.035f) + 0.9f * 0.010f / (h + 0.010f)) * smoothstep(0.35f, 0.15f, h); }   // 溜まりへ、すそを引いてなだらかにつながる
float2 Center(float y, float b)
{
    const float d = 1.0f - y; const float2 w = float2(Lump(b * 3.1f, 3.0f), Lump(b * 3.1f, 8.0f)) * (2.0f * gP[1].y * d);
    return float2(gP[0].w * (1.0f - sqrt(saturate(d))) + w.x, w.y);
}
float Radius(float y, float b)
{
    const float d = 1.0f - y, base = lerp(gP[0].z, gP[0].y, pow(saturate(y), 1.5f));
    const float r = base * (1.0f + gP[2].x * ((0.5f + 1.1f * d) * Lump(b * 5.0f, 21.0f) + (0.25f + 1.4f * d) * Lump(b * 13.0f, 33.0f)));
    return max(r, 0.45f * base) + gP[0].z * gP[3].x * Heavy(b) * (0.35f + 0.65f * d) + Skirt(y * gP[0].x - gP[1].z);   // どこでも切れない芯
}
uint Lobe(int j, float th) { return uint(floor(frac((th - gTilt[j]) / FX_TAU) * ML_LOBES + 0.5f)) + ML_LOBES - 1u; }      // 角度に近い 3 つの山の、最初の番号
float Speed(int j, float th)      // その角度の膜の打ち上げの速さ
{
    float v = 0.42f + 0.20f * cos(th - gTilt[j]);
    const uint l0 = Lobe(j, th);
    [unroll] for (uint q = 0u; q < 3u; ++q) { const uint l = (l0 + q) % ML_LOBES; const float d = (frac((th - gLobe[j][l].x) / FX_TAU + 0.5f) - 0.5f) * FX_TAU / gLobe[j][l].y; v += gLobe[j][l].z * exp(-d * d); }
    return v * gV[j];
}
float Lean(float v) { return 0.30f + 0.50f * v / max(gP[2].z, 0.1f); }
void Setup(uint part)
{
    gPart = part; const int k0 = MoLast(gTime.x);
    [unroll] for (int j = 0; j < 2; ++j)
    {
        const int k = k0 - j; const float pw = MoPow(k), a = gTime.x - MoHit(k); gK[j] = k; gA[j] = a; gOn[j] = part == 0u && k >= 0 && a > 0.0f && a < 0.85f;
        gV[j] = gP[2].z * (0.45f + 0.55f * pw); gR[j] = 0.045f + gP[2].w * (0.6f + 0.4f * pw) * (1.0f - exp(-a * 5.5f)); gTilt[j] = MoH(k, 6) * FX_TAU;
        gCen[j] = 0.05f * float2(cos(gTilt[j]), sin(gTilt[j])) * (0.4f + 1.4f * MoH(k, 7));          // 輪の中心は落ちた点からずれる
        [loop] for (int l = 0; l < ML_LOBES; ++l)
        {
            const int s = k * 61 + l; const float h = MoH(s, 12);
            gLobe[j][l] = float4((float(l) + 0.85f * (MoH(s, 11) - 0.5f)) / ML_LOBES * FX_TAU + gTilt[j], lerp(0.20f, 0.42f, MoH(s, 13)), lerp(0.05f, 0.62f, h * h) * (1.0f - 0.6f * gP[3].y), lerp(0.10f, 0.95f, MoH(s, 14)) + 1.4f * gP[3].y);
        }
        gTop[j] = float2(-1.0f, gR[j] + 0.05f);
        [loop] for (int m = 0; m < ML_LOBES; ++m)
        {
            const float th = gLobe[j][m].x, v = Speed(j, th), h = v * a - 4.9f * a * a, e = gLobe[j][m].w * (0.4f + gLobe[j][m].z); const float3 dir = float3(cos(th), 0, sin(th));
            gRim[j][m] = float3(gCen[j].x, gP[1].z, gCen[j].y) + dir * (gR[j] + Lean(v) * max(h, 0.0f)) + float3(0, h, 0);
            gDrop[j][m] = gRim[j][m] + (dir * 0.75f + float3(0, 1, 0)) * (e * max(a - 0.05f, 0.0f));
            gDr[j][m] = lerp(0.009f, 0.021f, MoH(k * 61 + m, 15)) * smoothstep(0.04f, 0.12f, a);
            const float y1 = max(h, gDrop[j][m].y - gP[1].z) + 0.03f; gTop[j].x = max(gTop[j].x, y1);
            if (y1 > 0.0f) gTop[j].y = max(gTop[j].y, max(length(gDrop[j][m].xz - gCen[j]), length(gRim[j][m].xz - gCen[j])) + 0.035f);
        }
        gOn[j] = gOn[j] && gTop[j].x > 0.0f;                                                       // 全部が溜まりへ戻ったら、計算しない
    }
}
void RvBounds(out float3 lo, out float3 hi)
{
    const float cut = 0.80f, top = gP[0].x, side = gP[0].w * (gPart == 0u ? 1.0f - sqrt(1.0f - cut / top) : 1.0f), w = gP[1].w + gP[0].y * 2.6f + gP[1].y + (gPart == 0u ? 0.75f * gP[1].w : 0.0f);
    if (gPart != 0u) { lo = float3(min(side, 0.0f) - w, cut, -w); hi = float3(max(side, 0.0f) + w, top, w); return; }
    float r = 0.0f; [unroll] for (int j = 0; j < 2; ++j) if (gOn[j]) r = max(r, gTop[j].y + length(gCen[j]) + 0.05f);
    lo = float3(min(side, 0.0f) - w, gP[1].z - 0.014f, -w); hi = float3(max(side, 0.0f) + w, cut, w); lo.xz = min(lo.xz, -r); hi.xz = max(hi.xz, r);
}
float SMin(float a, float b, float k) { const float h = max(k - abs(a - b), 0.0f) / k; return min(a, b) - h * h * k * 0.25f; }
float Capsule(float3 p, float3 a, float3 b, float ra, float rb) { const float3 ab = b - a; const float u = saturate(dot(p - a, ab) / max(dot(ab, ab), 1e-8f)); return length(p - a - ab * u) - lerp(ra, rb, u); }
float Splash(float3 p, int j)
{
    const float a = gA[j]; const float2 q = p.xz - gCen[j]; const float rho = length(q), y = p.y - gP[1].z, far = max(rho - gTop[j].y, y - gTop[j].x); gFar = far > 0.03f; if (gFar) return far + 0.01f;
    const float th = atan2(q.y, q.x + 1e-7f), v = Speed(j, th), h = v * a - 4.9f * a * a, ln = Lean(v), up = saturate(y / max(h, 0.02f)), old = smoothstep(0.15f, 0.45f, a);
    // 膜: 根元は太く、上へ薄い。縁は太い丸で、張力で場所ごとに太さが違う
    const float wall = max((abs(rho - gR[j] - ln * clamp(y, 0.0f, max(h, 0.0f))) - lerp(0.013f, 0.006f, up) - 0.022f * exp(-max(y, 0.0f) / 0.022f)) / sqrt(1.0f + ln * ln), y - h);
    const float rim = length(float2(rho - gR[j] - ln * max(h, 0.0f), y - h)) - (0.012f + 0.006f * sin(th * 5.0f + gTilt[j] * 3.0f) + 0.005f * sin(th * 11.0f + gTilt[j] * 7.0f) + 0.005f * old);
    float d = SMin(wall, rim, 0.018f) * 0.58f;
    // 縁の高い所から指が伸び、細くなって切れ、粒になって飛ぶ
    const uint l0 = Lobe(j, th);
    [unroll] for (uint i = 0u; i < 3u; ++i)
    {
        const uint l = (l0 + i) % ML_LOBES; const float3 r = gRim[j][l], o = gDrop[j][l]; const float sep = length(o - r), neck = gDr[j][l] * saturate(1.0f - sep / lerp(0.13f, 0.05f, gP[3].y));
        d = SMin(d, Capsule(p, o, o - normalize(o - r + float3(0, 1e-4f, 0)) * min(sep * 0.35f, 0.03f) * (1.0f - gP[3].y), gDr[j][l], gDr[j][l] * lerp(0.55f, 1.0f, gP[3].y)), 0.012f);
        if (neck > 0.0015f) d = SMin(d, Capsule(p, r, o, 0.013f, neck), 0.014f);
    }
    return d;
}
float Map(float3 p)
{
    const float y = saturate(p.y / gP[0].x), rough = length(p.xz - float2(gP[0].w * (1.0f - sqrt(saturate(1.0f - y))), 0.0f)) - gP[1].y - 0.105f - 0.07f * exp(-max(p.y - gP[1].z, 0.0f) / 0.05f); float d;
    if (rough > 0.03f) { d = rough; }                                                              // 筋から遠い所は、太さの模様を計算しない
    else { const float b = Born(y); d = (length(p.xz - Center(y, b)) - Radius(y, b)) * 0.72f; }
    gNear = d; gPour = d;
    [unroll] for (int j = 0; j < 2; ++j) if (gOn[j]) { const float s = Splash(p, j); d = SMin(d, s, 0.02f); if (!gFar) gNear = SMin(gNear, s, 0.02f); }
    return d;
}
// しぶきの高さと広がりは頂点側で求めて渡す。形のどれにも当たらない画素は、しぶきの準備（いちばん重い）の前に捨てる
bool HitBox(float3 ro, float3 inv, float3 lo, float3 hi, inout float2 span)
{
    const float3 a = (lo - ro) * inv, b = (hi - ro) * inv, tn = min(a, b), tf = max(a, b); const float n = max(tn.x, max(tn.y, tn.z)), f = min(tf.x, min(tf.y, tf.z));
    if (f < max(n, 0.0f)) return false;
    span = float2(min(span.x, n), max(span.y, f)); return true;
}
FxV2P VSMain(FxVIn i) { Setup(i.iid); FxV2P o = RvBoxVS(i); o.a = float4(gOn[0] ? gTop[0] : -1.0f, gOn[1] ? gTop[1] : -1.0f); return o; }
float4 PSMain(FxV2P i) : SV_Target
{
    const bool ortho = gCamPos.w > 0.5f; const float3 ro = ortho ? i.wpos : gCamPos.xyz, rd = ortho ? gCamFwd.xyz : normalize(i.wpos - gCamPos.xyz), lro = FxToLocal(ro), lrd = FxDirToLocal(rd);
    const float3 inv = 1.0f / select(abs(lrd) < 1e-6f, 1e-6f, lrd); float2 span = float2(1e9f, -1e9f); gPart = i.iid; float3 lo, hi;
    gOn[0] = false; gOn[1] = false; RvBounds(lo, hi); HitBox(lro, inv, lo, hi, span);                         // 注ぐ筋だけの箱
    if (gPart == 0u) [unroll] for (int m = 0; m < 2; ++m)
    {
        const float2 top = m == 0 ? i.a.xy : i.a.zw; if (top.y <= 0.0f) continue; const int k = MoLast(gTime.x) - m; const float tl = MoH(k, 6) * FX_TAU, R = top.y + 0.03f;
        const float2 cn = 0.05f * float2(cos(tl), sin(tl)) * (0.4f + 1.4f * MoH(k, 7)); HitBox(lro, inv, float3(cn.x - R, gP[1].z - 0.014f, cn.y - R), float3(cn.x + R, gP[1].z + top.x + 0.03f, cn.y + R), span);
    }
    if (span.y < span.x) discard;
    Setup(i.iid); RvBounds(lo, hi);
    const float3 a = (lo - lro) * inv, b = (hi - lro) * inv, tn = min(a, b), tf = max(a, b);
    float t = max(max(span.x, max(tn.x, max(tn.y, tn.z))), ortho ? 0.0f : 0.02f); const float t1 = min(min(span.y, min(tf.x, min(tf.y, tf.z))), (FxSceneZ(i.pos.xy) - (ortho ? i.viewZ : 0.0f)) / max(dot(rd, gCamFwd.xyz), 1e-3f));
    if (t >= t1) discard;
    const float cone = ortho ? FxPxWorld(1.0f) : FxPxWorld(1.0f) / max(dot(rd, gCamFwd.xyz), 0.1f);          // 1 画素の大きさ（t = 1 m あたり）
    float best = 1e9f, bt = t; bool hit = false;
    float gStrm = 1e9f;
    // 箱の継ぎ目（cut）の面から筋の中へ入る視線は、となりの箱が表面を描いている。切り口を描かない
    if (tn.y >= max(tn.x, tn.z) && t <= tn.y + 1e-4f && (gPart == 0u ? lrd.y < 0.0f : lrd.y > 0.0f) && Map(lro + lrd * t) < 0.0f) discard;
    [loop] for (uint s = 0u; s < 44u && t < t1; ++s)
    {
        const float d = Map(lro + lrd * t) * gLook.w, px = cone * (ortho ? 1.0f : t); if (gNear * gLook.w / px < best) { best = gNear * gLook.w / px; bt = t; } gStrm = min(gStrm, gPour);
        if (d < 0.3f * px) { hit = true; break; }
        t += max(d, 0.9f * px);
    }
    const float px = cone * (ortho ? 1.0f : bt) / max(gLook.w, 1e-4f), cov = (hit ? 1.0f : saturate(1.0f - best * 1.4f)) * (gPart == 0u ? smoothstep(lo.y, lo.y + 0.014f, lro.y + lrd.y * bt) : 1.0f), glow = hit ? 0.0f : 0.35f * exp(-gStrm / 0.022f);
    if (cov <= 0.0f && glow < 0.01f) discard;
    if (cov <= 0.0f) return FxMix(gColB.rgb * (0.30f * glow), 0.0f, 0.0f);          // 光のもれだけの画素は、面の計算をしない
    const float3 p = lro + lrd * bt; const float y = saturate(p.y / gP[0].x), b0 = Born(y); const float2 c = p.xz - Center(y, b0);
    const float2 e = float2(1, -1) * max(0.0022f, px * 0.7f);
    const float3 n = normalize(FxDirToWorld(normalize(e.xyy * Map(p + e.xyy) + e.yyx * Map(p + e.yyx) + e.yxy * Map(p + e.yxy) + e.xxx * Map(p + e.xxx) + 1e-9f)));
    const float nv = saturate(-dot(n, rd)), pulse = MoPulse(gTime.x);
    // 冷え: 筋は落ちるほど、しぶきは時間がたつほど黒い膜が張る。模様は金属と一緒に動く
    const float strm = smoothstep(0.03f, 0.0f, length(c) - Radius(y, b0)); float age = 0.0f, seed = 0.0f; [unroll] for (int j = 1; j >= 0; --j) if (gOn[j]) { age = gA[j]; seed = float(gK[j]) * 0.37f; }
    const float4 ns = FxNoise3(float3(c * 3.0f, b0 * 1.1f + 0.3f), 0.0f), nc = FxNoise3(float3(p.xz * 1.5f, p.y * 1.1f - age * 0.5f + seed), 0.0f), nf = FxNoise3(lerp(p * 4.0f - float3(0, age * 1.5f, 0), float3(c * 8.0f, b0 * 3.0f), strm), 0.0f);
    const float pat = lerp(nc.r, ns.r, strm) * 0.7f + nf.g * 0.3f, coldS = gP[2].y * smoothstep(0.0f, 0.9f, 1.0f - y) * (1.0f - 0.85f * saturate(Heavy(b0))) * smoothstep(0.02f, 0.18f, p.y - gP[1].z), coldC = smoothstep(0.10f, 0.48f, age) * 0.95f;
    const float cold = lerp(coldC, coldS, strm), skin = smoothstep(0.66f - 0.24f * cold, 0.74f - 0.20f * cold, pat + 0.10f * (1.0f - nv)) * saturate(cold * 2.0f);
    // 丸み: 正面の芯は白く、輪郭へ向けて橙から赤へ落ちる
    float heat = 0.70f + 0.30f * smoothstep(0.10f, 0.9f, nv) + 0.75f * (0.47f - pat) - 0.22f * cold + 0.20f * lerp(0.0f, Heavy(b0), strm) + 0.22f * smoothstep(0.07f, 0.0f, p.y - gP[1].z) * strm;
    heat = lerp(heat, lerp(heat - 0.10f, 0.05f + 0.30f * smoothstep(0.52f, 0.36f, nf.g), smoothstep(0.25f, 0.70f, cold)), skin);      // 熱いうちの膜は地金より明るい斑点、冷えると黒い殻
    const float3 rf = reflect(rd, n);
    // 地金は鏡: 上を向けば空、下を向けば光る溜まりと、照らされた床が映る
    const float3 lr = FxDirToLocal(rf); const float ty = lr.y < -0.02f ? (gP[1].z - p.y) / lr.y : -1.0f, hitR = ty > 0.0f ? length(p.xz + lr.xz * ty) : 9.0f;
    const float3 mir = FxAmbient(rf) + MoGlow(0.80f - 0.5f * smoothstep(0.1f, 0.5f, hitR), 0.4f) * (0.55f * smoothstep(0.55f, 0.25f, hitR)) + gColB.rgb * (0.10f * (0.6f + pulse) * smoothstep(0.1f, -0.3f, lr.y) / (0.6f + hitR));
    const float bare = 1.0f - skin, emis = lerp(MO_BARE, MO_SKIN, skin);
    const float3 lit = mir * (bare * 0.70f) + FxLit(0.055f * skin, n) + (FxAmbient(rf) + gSunCol.rgb * (0.35f * gSunDir.w * pow(saturate(dot(rf, gSunDir.xyz)), 30.0f))) * (0.14f + 0.6f * pow(1.0f - nv, 4.0f)) + gColB.rgb * (0.10f + 0.12f * pulse) * saturate(0.5f - n.y);
    return FxMix(MoGlow(heat, emis) * cov + gColB.rgb * (0.30f * glow * (1.0f - cov)), lit, cov);
}
