// FxGlassBreak.hlsli - 板ガラスが 1 枚まるごと割れて、崩れ落ち、床で砕ける。頂点の動き（FxGlassBreak と FxGlassBreakLens が共に使う）。自作
//   ローカルの +Y = 撃った側の向き（FxHitMark と同じ置き方）。原点 = 板の中心。格子 [11,1] x 192
//   着弾点から放射状の線（枠の 4 隅を必ず通る 16 本）と、いびつな輪の線で、板をすき間なく分ける。外側の 4 割は 2 段がつながった長い破片になる
//   p0 = 板の半分の幅 m, 半分の高さ m, 厚み m, 中心から床までの高さ m
//   p1 = 着弾点 横 m（ローカル +X）, 着弾点 上 m, 弾が押す速さ m/s, 崩れ始めのばらつき 秒
//   p2 = 枠に残る割合 0..1, 回る速さ rad/s, 屈折の強さ, 落ちてから消えるまで 秒
//   colorA = 面に映る空の色, colorB = 面の下地, colorC = 割れ口の色
#include "FxCommon.hlsli"
static const float GB_F[7] = { 0.0f, 0.07f, 0.17f, 0.31f, 0.51f, 0.76f, 1.0f };
float2 GbRim(uint i)      // 枠の上の点。4 辺を 4 つずつに分ける（辺の始まりは必ず隅）
{
    i %= 16u; const uint s = i / 4u, m = i % 4u; const float f = (float(m) + (m == 0u ? 0.0f : 0.62f * (FxRand(i, 1u) - 0.5f))) * 0.25f; const float2 c = gP[0].xy;
    return s == 0u ? float2(lerp(-c.x, c.x, f), c.y) : s == 1u ? float2(c.x, lerp(c.y, -c.y, f)) : s == 2u ? float2(lerp(c.x, -c.x, f), -c.y) : float2(-c.x, lerp(-c.y, c.y, f));
}
float2 GbNode(uint i, uint j)
{
    i %= 16u; const float f = GB_F[j] + ((j == 0u || j == 6u) ? 0.0f : (FxRand(i * 7u + j, 2u) - 0.5f) * 0.62f * min(GB_F[j + 1u] - GB_F[j], GB_F[j] - GB_F[j - 1u]) * 2.0f);
    return lerp(gP[1].xy, GbRim(i), f);
}
FxV2P VSMain(FxVIn i)
{
    const uint ring = (i.iid / 2u) % 6u, sec = i.iid / 12u, half_ = i.iid & 1u, tri_ = i.vid / 3u, vk = i.vid % 3u; const float t = gTime.x;
    const bool merged = ring >= 4u && FxRand(sec, 3u) < 0.40f; const uint quad = merged ? 200u + sec : sec * 6u + ring; const bool split = !merged && ring > 0u && FxRand(quad, 4u) < 0.42f; const uint key = split ? 400u + quad * 2u + half_ : quad;
    if (ring == 0u && half_ == 0u) return FxCull();                                          // 着弾点では 2 点が重なる
    const float2 A = GbNode(sec, ring), B = GbNode(sec + 1u, ring), C = GbNode(sec + 1u, ring + 1u), D = GbNode(sec, ring + 1u);
    const float2 q0 = A, q1 = half_ == 0u ? B : C, q2 = half_ == 0u ? C : D;                  // 半分 0 = 内の辺・放射の辺・対角 / 半分 1 = 対角・外の辺・放射の辺
    float2 cen = split ? (q0 + q1 + q2) / 3.0f : (A + B + C + D) * 0.25f; if (merged) cen = (GbNode(sec, 4u) + GbNode(sec + 1u, 4u) + GbNode(sec, 6u) + GbNode(sec + 1u, 6u)) * 0.25f;
    const float area2 = abs((q1.x - q0.x) * (q2.y - q0.y) - (q1.y - q0.y) * (q2.x - q0.x)); const float3 hgt = area2 / max(float3(length(q2 - q1), length(q2 - q0), length(q1 - q0)), 1e-4f);
    // 向かいの辺が、つながったままの線なら光らせない（x = q1q2, y = q2q0, z = q0q1）
    const bool3 in_ = half_ == 0u ? bool3(false, !split, merged && ring == 5u) : bool3(merged && ring == 4u, false, !split);
    // 1 つの三角を 16 に分けておき、床で砕けたら別々に散る。残りの 6 枚は厚みの側面
    float3 b; uint sub = 0u; float3 sc = 1.0f / 3.0f; const bool side = tri_ >= 16u; float dep = 0.0f; float3 sb = 0.0f;
    if (!side)
    {
        sub = tri_; const uint r = uint(sqrt(float(sub) + 0.5f)), c = sub - r * r; uint2 g[3];
        if ((c & 1u) == 0u) { g[0] = uint2(r, c / 2u); g[1] = uint2(r + 1u, c / 2u); g[2] = uint2(r + 1u, c / 2u + 1u); } else { g[0] = uint2(r, c / 2u); g[1] = uint2(r + 1u, c / 2u + 1u); g[2] = uint2(r, c / 2u + 1u); }
        #define BARY(p_) float3(4.0f - float((p_).x), float((p_).x) - float((p_).y), float((p_).y)) * 0.25f
        b = BARY(g[vk]); sc = (BARY(g[0]) + BARY(g[1]) + BARY(g[2])) / 3.0f; sb = float3(vk == 0u, vk == 1u, vk == 2u);
    }
    else
    {
        const uint e = (tri_ - 16u) / 2u; if (e == 0u ? in_.x : e == 1u ? in_.y : in_.z) return FxCull();
        const bool up = (tri_ & 1u) == 0u; dep = up ? (vk == 2u ? 1.0f : 0.0f) : (vk == 1u ? 0.0f : 1.0f); const bool end_ = up ? vk == 1u : vk != 2u;
        b = 0.0f; b[(e + (end_ ? 2u : 1u)) % 3u] = 1.0f; sc = b;
    }
    const float2 pl = q0 * b.x + q1 * b.y + q2 * b.z, sl = q0 * sc.x + q1 * sc.y + q2 * sc.z;
    // 世界の軸: 横・上・表。板は立っているので、ローカルの Z を上へ向くほうに取る
    const float3 X = FxDirToWorld(float3(1, 0, 0)), N = FxDirToWorld(float3(0, 1, 0)), zz = FxDirToWorld(float3(0, 0, 1)), U = zz.y < 0.0f ? -zz : zz, O = FxToWorld(0.0f);
    const float dist = length(cen - gP[1].xy), r1 = FxRand(key, 5u), r2 = FxRand(key, 6u), r3 = FxRand(key, 7u); const bool stay = !merged && ring == 5u && FxRand(key, 8u) < gP[2].x;
    const float delay = 0.006f + dist * 0.10f + gP[1].w * r1 * r1, age = stay ? 0.0f : max(t - delay, 0.0f), fl = O.y - gP[0].w, ext = min(length(GbNode(sec, ring) - cen), 0.35f);
    const float3 v0 = -N * (gP[1].z * exp(-dist * 4.5f) * (0.6f + 0.8f * r2) - 0.45f * (r3 - 0.35f)) + X * ((cen.x - gP[1].x) * 0.35f + (r2 - 0.5f) * 0.4f) + U * (0.5f * exp(-dist * 5.0f) * (r3 - 0.3f)), C0 = O + X * cen.x + U * cen.y;
    const float h = max(C0.y - fl - ext * 0.45f, 0.01f), tl = (v0.y + sqrt(v0.y * v0.y + 19.6f * h)) / 9.8f, ta = min(age, tl), s = max(age - tl, 0.0f);
    // 初めは下の縁でつかえて前後へ倒れ、離れてから自由に回る
    const float3 ax = normalize(X * (r2 < 0.5f ? 1.0f : -1.0f) + (float3(r1, r2, r3) - 0.5f) * 1.1f); const float an = gP[2].y * (0.35f + r3) * ta * smoothstep(0.0f, 0.22f, ta) + 0.05f * saturate(age * 30.0f) * (r1 - 0.5f);
    const float3 cw = C0 + v0 * ta - float3(0, 4.9f * ta * ta, 0), nw = FxAround(N, ax, an);
    #define PLACE(p_) (cw + FxAround(X * ((p_).x - cen.x) + U * ((p_).y - cen.y), ax, an))
    float3 w = PLACE(pl), n = nw; float gone = 0.0f; const float ls = saturate(s * 1e4f);
    if (side)
    {
        if (s > 0.0f) return FxCull();
        const uint e = (tri_ - 16u) / 2u; const float2 ea = e == 0u ? q1 : e == 1u ? q2 : q0, eb = e == 0u ? q2 : e == 1u ? q0 : q1, ed = normalize(eb - ea + 1e-6f); float2 on = float2(ed.y, -ed.x); if (dot(on, ea - cen) < 0.0f) on = -on;
        w -= nw * (gP[0].z * dep); n = FxAround(X * on.x + U * on.y, ax, an);
    }
    else if (s > 0.0f)
    {
        // 床で砕ける: 16 の粒が外へ滑って散り、寝て止まる
        const uint k = i.iid * 16u + sub; const float a1 = FxRand(k, 9u), a2 = FxRand(k, 10u), a3 = FxRand(k, 11u), a4 = FxRand(k, 12u); const float3 c0 = PLACE(sl); float3 off = (w - c0) * lerp(0.22f, 1.15f, a4 * a4); { const float3 sq = normalize(float3(a3, a1, a2) - 0.5f + 1e-3f); off -= sq * dot(off, sq) * 0.65f * a2; }     // 大きさも形も、粒ごとに変える
        const float3 rad = float3(c0.x - cw.x, 0, c0.z - cw.z); const float3 v = rad * 5.0f + float3(a1 - 0.5f, 0, a2 - 0.5f) * (1.2f + 4.2f * a3 * a3) + float3(v0.x, 0, v0.z) * 0.4f; const float vy = 0.3f + 2.2f * a4 * a3;
        const float y0 = max(c0.y, fl + 0.004f), up_ = vy * s - 4.9f * s * s, land = saturate((y0 + up_ - fl) / 0.03f); const float3 sx = normalize(float3(a2, a3, a1) - 0.5f + 1e-3f); const float sp = (a1 - 0.5f) * 26.0f * min(s, 0.45f);
        off = FxAround(off, sx, sp); n = FxAround(n, sx, sp); off.y *= lerp(0.12f, 1.0f, land); n = normalize(lerp(float3((a1 - 0.5f) * 0.35f, 1.0f, (a2 - 0.5f) * 0.35f), n, land));
        w = c0 + v * ((1.0f - exp(-4.5f * s)) / 4.5f); w.y = max(y0 + up_, fl + 0.004f + 0.004f * a2); w += off; gone = smoothstep(gP[2].w * 0.7f, gP[2].w, s);
    }
    FxV2P o = FxEmit(0.0f, float3(0, 1, 0), pl, i.iid); o.wpos = w; o.nrm = normalize(n + 1e-5f); o.pos = mul(float4(w, 1.0f), gViewProj); o.viewZ = dot(w - gCamPos.xyz, gCamFwd.xyz);
    const float sh = sqrt(max(area2, 1e-6f)) * 0.22f; o.a = float4(ls > 0.5f ? sb * sh : float3(in_.x ? 1.0f : b.x * hgt.x, in_.y ? 1.0f : b.y * hgt.y, in_.z ? 1.0f : b.z * hgt.z), 1.0f - gone);
    o.b = float4(side ? 1.0f : 0.0f, ls, min(stay ? t : age, 1.0f), FxRand(ls > 0.5f ? i.iid * 16u + sub : key, 13u)); return o;      // 側面か, 砕けたか, 板から離れてからの秒, 破片ごとの乱数
}
