// FxShieldPlates.hlsli - シールドの板の頂点（FxShieldPlates と FxShieldGlass が共に使う）。六角 1 枚 = 三角 6 枚 = 格子 3 マス。1 instance に grid.x / 3 枚を入れる（厚みがあるときは、表・裏・断面 2 枚の 4 組で分ける。断面の三角は、板が溶けるときに光の粒になる）。板は 1024 個より多い。
//   組み上がり: 外から回りながら飛んで来て、行き過ぎて、はまる。砕けるとき: とどめの着弾点に近い側から順に、速く大きく飛ぶ。1〜7 枚がつながった小片・欠けた六角・粉。床で跳ね、縁から削れて、光の粒になって昇る。
#include "FxShield.hlsli"
static const float SH_PC = 6.2f, SH_P0 = 0.55f;   // 小片の細かさ（六角 1〜7 枚に収まる値）と、小片のまま飛ぶ割合
FxV2P VSMain(FxVIn i)
{
    const uint tri_ = (i.vid / 3u) % 6u, vk = i.vid % 3u, copies = gP[5].y > 0.0f ? 4u : 1u, per = max(gGrid.x / (3u * copies), 1u), qd = i.vid / 18u, id = i.iid * per + qd % per, role = qd / per; const bool back_ = role == 1u, side_ = role >= 2u; const float t = gTime.x, R = gP[0].x;
    const bool out_ = t >= gP[0].w - 0.002f;
#ifdef SH_GLASS
    if (out_ && t < gP[0].w + 0.012f) return FxCull();   // 砕ける最初の 1 コマは、まだ残っている膜の屈折（FxShieldLens）が受け持つ。二重に掛けない
#endif
    if (!out_ && (side_ || t > gP[0].z * 1.15f)) return FxCull();
    const ShPlateGeo g = ShPlate(id, tri_); if (!g.ok) return FxCull();
    const ShChunk ch = ShChunkAt(g.c, SH_PC); const float sort_ = ShRand(id, 11u);
    // 砕けた物の種類: 0 = 六角 1〜7 枚がつながったまま飛ぶ小片（半分ほど）, 1 = 欠けた六角, 2 = 粉
    const uint kind = !out_ ? 0u : ch.hash < SH_P0 ? 0u : sort_ < 0.42f ? 1u : 2u;
    const uint pieces = kind == 0u ? 1u : kind == 1u ? 1u + uint(g.hash * 1.99f) : 3u, grp = pieces == 1u ? 0u : (tri_ * pieces) / 6u, key = id * 7u + grp;   // どの破片に入るか
    const uint m0 = uint(ShRand(id, 12u) * 5.99f), mc = kind == 1u && pieces == 1u ? 1u + uint(ShRand(id, 13u) * 2.99f) : 0u;                               // 欠けた角
    #define LOST(w_) (((w_) + 6u - m0) % 6u < mc)
    if (LOST(tri_)) return FxCull();
    // 頂点: 表と裏は六角の扇、断面は外の辺に立つ帯。溶け始めた断面の三角は、板の上の 1 点から離れる光の粒になる
    const uint mk = id * 16u + tri_ + 6u * role; const float melt = 0.50f + 0.34f * ShRand(mk, 21u);
    const float3 loc[3] = { g.c, g.k0, g.k1 }; const bool wb = role == 3u, wk1 = wb ? vk < 2u : vk == 1u, wback = wb ? vk > 0u : vk == 2u; bool mote = false; float ma = 0.0f;
    float3 at = side_ ? (wk1 ? g.k1 : g.k0) : loc[vk];
    float3 off = (at - g.c) * R, C = g.c * R; const float3 ax = normalize(float3(ShRand(key, 1u), ShRand(key, 2u), ShRand(key, 3u)) - 0.5f + 1e-3f);
    float k = 1.0f, small_ = 1.0f, life = 0.0f, glow = 0.0f; float3 nn = g.c; 
    if (!out_)
    {
        const float land = ShLand(g.c, g.hash), x = (t - land + 0.24f) / 0.24f; if (x <= 0.0f || t > land + 0.05f) return FxCull();
        const float e = saturate(x), back = 1.0f - pow(1.0f - e, 3.0f) * (1.0f + 1.9f * e);     // 少し沈んで戻る
        const float a = (1.0f - e) * (1.0f - e) * 2.6f;
        off = FxAround(off, ax, a) * (0.35f + 0.65f * e); nn = FxAround(nn, ax, a);
        C *= 1.0f + 0.45f * (1.0f - back); C = FxAround(C, float3(0, 1, 0), (1.0f - e) * (1.0f - e) * 0.5f);
        k = smoothstep(0.0f, 0.35f, e); glow = 0.25f + 1.0f * smoothstep(0.7f, 1.0f, e);
    }
    else
    {
        const float3 cn = normalize(ch.c), hx = normalize(gP[6].xyz); const float th = acos(clamp(dot(kind == 0u ? cn : g.c, hx), -1.0f, 1.0f)), near_ = 1.0f - th / FX_PI, sf = lerp(0.55f, 1.85f, near_ * near_);
        const float r1 = ShRand(key, 5u), r2 = ShRand(key, 6u), age0 = max(t - gP[0].w - 0.048f * th - (kind == 0u ? 0.02f : 0.16f * min(ch.e, 0.5f)), 0.0f), L = kind == 0u ? 0.80f + 0.30f * ch.hash / SH_P0 : kind == 1u ? 0.50f + 0.55f * r1 * r1 : 0.22f + 0.45f * r1; life = age0 / L;
        mote = side_ && life > melt; if (mote) { ma = age0 - melt * L; const float u1 = ShRand(mk, 22u), u2 = ShRand(mk, 23u); at = g.c + (g.k0 - g.c) * u1 + (g.k1 - g.c) * (u2 * (1.0f - u1)); off = (at - g.c) * R; }
        const float age = mote ? melt * L : age0, ML = 0.42f + 0.60f * ShRand(mk, 24u);
        if (mote ? ma >= ML : life >= 1.0f) return FxCull();
        if (mote) life = melt;
        if (side_ && !mote && kind == 0u && ShChunkAt(normalize(normalize(g.k0 + g.k1) * (2.0f * dot(g.c, normalize(g.k0 + g.k1))) - g.c), SH_PC).hash == ch.hash) return FxCull();   // となりと同じ小片なら、断面は無い
        const float drag = 4.6f, d = (1.0f - exp(-drag * age)) / drag + 0.10f * age, fall = 3.6f * age * age / (1.0f + 0.5f * age) * (kind > 0u && ShRand(key, 14u) < 0.32f ? 2.1f : 1.0f), fl = gP[5].x + 0.03f;   // 着弾側ほど速く。飛び出して、急に粘る
        if (kind > 0u)
        {
            float3 gc = 0.0f; [unroll] for (uint q = 0u; q < 6u; ++q) if ((q * pieces) / 6u == grp) { const ShPlateGeo h = ShPlate(id, q); gc += h.k0 + h.k1; }
            const float grow = kind == 1u ? 0.60f + 0.55f * r2 * r2 : 0.16f + 0.34f * r2 * r2;
            gc = lerp(g.c, gc * (float(pieces) / 12.0f), pieces == 1u ? 0.0f : 0.667f); off = (at - gc) * (R * lerp(1.0f, grow * (0.75f + 0.5f * near_), smoothstep(0.0f, 0.05f, age))); C = gc * R;
            const float sp = gP[3].w * sf * (kind == 1u ? 0.7f + 1.7f * r1 * r2 : 0.9f + 3.0f * r2 * r2); C += normalize(g.c + 0.35f * hx * near_ + (kind == 1u ? 0.45f : 0.8f) * (ax - 0.1f) + float3(0, 0.18f, 0)) * (sp * d);
            const float a = (1.0f - exp(-age * 1.8f)) * (4.0f + 12.0f * r1); off = FxAround(off, ax, a) * (1.0f - 0.25f * life); nn = FxAround(nn, ax, a); small_ = 0.0f;
        }
        else
        {
            // 小片: 六角がつながったまま、塊の中心を軸に回って飛ぶ。終わりぎわに端から外れる
            const float hs = ch.hash / SH_P0; const float3 cx = normalize(cross(cn, float3(hs - 0.5f, 0.3f, frac(hs * 17.0f) - 0.5f)) + 1e-3f), piv = cn * R;
            const float a = (1.0f - exp(-age * 1.3f)) * (1.2f + 4.2f * frac(hs * 7.0f)), br = smoothstep(0.5f, 1.0f, life) * r2 * r2 * 0.5f; const float3 rel = FxAround(C - piv, cx, a);
            off = FxAround(off, cx, a); nn = FxAround(nn, cx, a);
            C = piv + rel + (ax * 0.4f - cn) * br + normalize(cn + 0.4f * hx * near_ + float3(0, 0.16f, 0)) * (gP[3].w * sf * (0.65f + 0.75f * frac(hs * 31.0f)) * d);
        }
        if (kind == 0u) { const float py = cn.y * R + normalize(cn + 0.4f * hx * near_ + float3(0, 0.16f, 0)).y * gP[3].w * sf * d - fall, u2 = max(fl + 0.22f - py, 0.0f); C.y += u2 - fall + 0.22f * abs(sin(min(u2 * 2.6f, 6.2832f))) * exp(-u2 * 1.5f); }   // 小片は、板ごとでなく塊で跳ねる
        else C.y -= fall;
        if (kind > 0u && C.y < fl) { const float k2 = (fl - C.y); C.y = fl + 0.30f * abs(sin(min(k2 * 2.6f, 6.2832f))) * exp(-k2 * 1.5f) * (kind == 2u ? 0.5f : 1.0f); }   // 床で跳ねる
        glow = exp(-age * 9.0f) * 1.1f;
        if (mote)   // 光の粒: 飛んでいた向きの勢いが抜けて、ゆらぎながら昇る。大きさと明るさは粒ごとに違い、またたいて消える
        {
            const float3 dr = float3(ShRand(mk, 25u), ShRand(mk, 26u), ShRand(mk, 27u)) - 0.5f; const float u = ma / ML, e = (1.0f - exp(-4.0f * ma)) * 0.25f;
            C += off + (g.c * 0.9f + dr * 1.6f + float3(0, 0.5f, 0)) * e + float3(0, 0.55f, 0) * ma * ma + dr.zxy * (0.10f * sin(ma * 9.0f + 6.0f * dr.x));
            const float3 w = FxToWorld(C), rgt = gCamRight.xyz, upw = gCamUp.xyz; const float rr = ShRand(mk, 28u), sz = lerp(0.0060f, 0.019f, rr * rr * rr) * (1.0f - 0.5f * u) * gLook.w; const float2 c2 = float2(vk == 0u ? 0.0f : vk == 1u ? 1.7320508f : -1.7320508f, vk == 0u ? 2.0f : -1.0f);
            FxV2P m = FxEmit(C, g.c, 0.0f, id); const float vz = dot(w - gCamPos.xyz, gCamFwd.xyz), s2 = max(sz, FxPxWorld(vz) * 0.7f);
            m.wpos = w + (rgt * c2.x + upw * c2.y) * s2; m.pos = mul(float4(m.wpos, 1.0f), gViewProj); m.viewZ = dot(m.wpos - gCamPos.xyz, gCamFwd.xyz);
            m.a = float4(c2, rr, smoothstep(0.0f, 0.10f, u) * (1.0f - u) * (0.55f + 0.45f * sin(ma * 40.0f * (0.5f + rr) + 9.0f * dr.y)) * min(1.0f, pow(sz / s2, 2.0f)) * smoothstep(0.3f, 1.0f, vz)); m.b = float4(u, 0, 0, 2.0f);
            return m;
        }
    }
    if (copies > 1u) off += normalize(nn) * (gP[5].y * (back_ || (side_ && wback) ? -0.5f : 0.5f) * (kind == 0u ? 1.0f : 0.6f));
    const float ha_ = (float(tri_) + (vk == 2u ? 1.0f : 0.0f)) * (FX_TAU / 6.0f); FxV2P o = FxEmit(C + off, nn, vk == 0u ? 0.0f : float2(cos(ha_), sin(ha_)), id); if (back_) { k *= 0.45f; glow *= 0.3f; }
    if (side_) { o.nrm = normalize(FxDirToWorld(off) + 1e-5f); o.a = float4(wk1 ? 1.0f : 0.0f, wback ? 1.0f : 0.0f, 0.0f, k); o.b = float4(life, glow, small_ > 0.5f ? ch.hash : g.hash, 3.0f); return o; }
    { const FxV2P q = FxEmit(g.c * R, g.c, 0.0f, id); if (dot(q.nrm, MgToCam(q.wpos)) < 0.0f) { k *= out_ ? 0.42f : 0.75f; glow *= 0.5f; } }   // 向こう側の半分は沈めて、手前の板を読ませる
    // 三角の中の位置: x = 外の辺からの距離 0..1（1 = 中心）, y, z = 両わきの辺からの距離。割れた辺だけ光らせる
    const uint gn = (((tri_ + 1u) % 6u) * pieces) / 6u, gp = (((tri_ + 5u) % 6u) * pieces) / 6u;
    o.a = float4(vk == 0u ? 1.0f : 0.0f, vk == 2u || ((gp == grp && !LOST((tri_ + 5u) % 6u))) ? 1.0f : 0.0f, vk == 1u || ((gn == grp && !LOST((tri_ + 1u) % 6u))) ? 1.0f : 0.0f, k);
    o.b = float4(life, glow, small_ > 0.5f && out_ ? ch.hash : g.hash, small_);
    return o;
}
// 縁から削れて消える割合（板と屈折で同じ形にする）
float ShLeft(FxV2P i, float e) { const float n0 = FxNoise2(i.uv * 2.6f + i.b.z * 61.0f) * 0.65f + FxNoise2(i.uv * 7.5f + i.b.z * 23.0f) * 0.35f; return e * 0.40f + n0 * 0.75f + 0.08f - 1.25f * smoothstep(0.34f, 0.97f, i.b.x); }   // 削られる縁までの残り（0 以下 = 無い）
float ShGone(FxV2P i, float e) { return smoothstep(0.0f, 0.10f, ShLeft(i, e)); }
