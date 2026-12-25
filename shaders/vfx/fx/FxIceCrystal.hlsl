// FxIceCrystal.hlsl - 床から突き出す氷の結晶。1 本ずつ、面で囲まれた立体を画素ごとに光線で切り、厚み・裏の稜線・中の気泡とひび・奥の屈折を出す。混ぜは distort（奥の絵を読む）。
//   自作。格子 1 x 1 x (本数 x 6)。前の半分は塊が床に落とす影、後の半分が氷。奥の物から順に描く（深度は書かない）。割れると、大きい結晶だけが塊（全部で 7 個）で残り、あとは破片と粉にまかせる。塊は床で霜の粉に崩れながら沈む
//   p0 = 広がりの半径 m, 真ん中の高さ m, 1 本が生え切る秒, 広がる遅れ（秒。外ほど遅い）
//   p1 = ひびが光り始める秒, 割れる秒, 塊が消えるまでの秒, 床の高さ m（ローカル）
//   p2 = 奥を曲げる強さ m, 青の濃くなりやすさ（1m あたり）, 自ら光る強さ, 本数（1..44）
//   p3 = 外への傾きの倍率, 太さの倍率, 割る一撃が当たる高さ m（床から。ひびはここから走る）, ひびの走る速さ m/秒
//   p4 = 粉の煙の広がり（FxIcePuff の p0 と同じ 4 つ。z = 0 で使わない）, p5 = 同じく p1。塊は、煙に入った深さの分だけ、輪郭ごと隠れる
//   面は塗らずに見せる: 奥の屈折 x 厚みで濃くなる青 + 裏の面での全反射 + 中の白く濁った芯・気泡の列・斜めの割れ面。強い映り込みは 1〜2 面だけ。根元は霜の粉、先は透明。細かい凹凸は近いときだけ計算する
//   colorA = 光の青, colorB = 厚い所の濃い青, colorC = 薄い所・ひび・照り返しの白
#include "FxMagic.hlsli"
static const uint MAXN = 44u;
struct Sp { float3 base, X, Y, Z; float h, w, delay, f; };
Sp Spike(uint id)
{
    const float n = max(gP[2].w, 2.0f), k = float(id) / (n - 1.0f), q = FxRand(id, 2u), g = FxRand(id, 3u); Sp s; s.f = FxRand(id, 1u);
    const float az = float(id) * 2.39996f + 0.7f * q; const float2 e = float2(cos(az), sin(az));
    const float ring = id == 0u ? 0.0f : lerp(0.22f, 1.0f, pow(k, 0.80f)) * (0.80f + 0.32f * q);
    s.h = gP[0].y * (id == 0u ? 1.0f : k < 0.16f ? 0.62f + 0.24f * s.f : k < 0.48f ? 0.36f + 0.26f * s.f : 0.16f + 0.18f * s.f);
    s.w = s.h * (0.072f + 0.040f * g) * gP[3].y + (k < 0.16f ? 0.022f : 0.012f) * gP[0].y;   // 短い結晶も、太い板にしない
    const float tilt = (id == 0u ? 0.06f : k < 0.16f ? 0.24f + 0.22f * q : k < 0.48f ? 0.50f + 0.34f * q : 0.50f + 0.36f * q) * gP[3].x, st = sin(tilt), ct = cos(tilt), roll = q * FX_TAU;
    s.Y = float3(e.x * st, ct, e.y * st);
    const float3 X0 = normalize(cross(s.Y, float3(0.01f, 0.0f, 1.0f))), Z0 = cross(X0, s.Y);
    s.X = X0 * cos(roll) + Z0 * sin(roll); s.Z = cross(s.X, s.Y);
    s.base = float3(e.x * ring * gP[0].x, gP[1].w - 0.05f * gP[0].y, e.y * ring * gP[0].x);
    s.delay = gP[0].w * ring + 0.03f * q;
    return s;
}
struct Fr { float3 c, X, Y, Z; float sc, y0, y1, ym, tb, er; };   // 塊 1 つの置き場所。ローカルの点 = c + (X x + Y (y - ym) + Z z) * sc
Fr Frag(uint fid, Sp s)
{
    const uint id = fid / 3u, seg = fid % 3u; Fr r; const float t = gTime.x;
    r.er = 0.0f; r.tb = t - gP[1].y - 0.030f * length(s.base.xz) / max(gP[0].x, 1e-3f) - 0.012f * s.f; r.X = s.X; r.Y = s.Y; r.Z = s.Z; r.sc = 1.0f;
    const float ca = 0.30f + 0.10f * FxRand(id, 31u), cb = 0.62f + 0.10f * FxRand(id, 32u);
    if (r.tb <= 0.0f)
    {
        r.sc = seg == 0u ? 1.0f : 0.0f; r.y0 = 0.0f; r.y1 = s.h * 1.1f; r.ym = 0.5f * s.h;
        const float x = max(t - s.delay, 0.0f) / max(gP[0].z, 1e-3f), grow = x <= 0.0f ? -0.05f : 1.0f - exp(-x * 5.0f) * cos(x * 6.2f);                          // 行き過ぎて戻る
        r.c = s.base + s.Y * (r.ym - s.h * 1.05f * (1.0f - grow));
        if (x <= 0.0f) r.sc = 0.0f;
        return r;
    }
    r.y0 = s.h * (seg == 0u ? 0.0f : seg == 1u ? ca : cb); r.y1 = s.h * (seg == 0u ? ca : seg == 1u ? cb : 1.1f); r.ym = 0.5f * (r.y0 + min(r.y1, s.h));
    const float r1 = FxRand(fid, 33u), r2 = FxRand(fid, 34u), r3 = FxRand(fid, 35u), up = r.ym / max(gP[0].y, 1e-3f), tt = r.tb;
    const float2 od = normalize(s.base.xz + s.Y.xz * r.ym + float2(r1 - 0.5f, r2 - 0.5f) * 1.8f + 1e-4f);
    const float3 v = float3(od.x, 0, od.y) * (0.5f + 2.6f * r1) * (seg == 0u ? 0.45f : 1.0f) ;
    float3 c = s.base + s.Y * r.ym + v * (0.26f * (1.0f - exp(-tt * 22.0f)) + 0.52f * (1.0f - exp(-tt * 2.4f)));   // 最初の 3〜4 コマで一気に離れ、あとは粘って落ちる
    const float vy = seg == 0u ? 0.35f : 0.3f + 0.6f * r2, fl = gP[1].w + s.w * 0.55f, tl = (vy + sqrt(vy * vy + 19.6f * max(c.y - fl, 0.0f))) / 9.8f;   // tl = 床に着く時刻
    c.y += vy * tt - 4.9f * tt * tt;                       // 縦は、どの塊も同じ重力で落とす（粘らせると、宙に浮いて見える）
    c.y = max(c.y, fl);
    const float3 ax = normalize(float3(r1, r2, r3) - 0.5f + 1e-3f); const float ang = (2.0f + 6.0f * r3) * (r1 > 0.5f ? 1.0f : -1.0f) * (0.06f * (1.0f - exp(-tt * 20.0f)) + 0.50f * (1.0f - exp(-tt * 2.2f))) * (seg == 0u ? 0.55f : 1.0f);
    const float lx = tt / max(gP[1].z * (0.6f + 0.5f * r3), 1e-3f); r.er = smoothstep(tl - 0.02f, tl + 0.30f, tt); c.y -= s.w * 1.1f * r.er * r.er;   // 宙では薄れない。床に着いてから、崩れて沈む
    r.X = FxAround(s.X, ax, ang); r.Y = FxAround(s.Y, ax, ang); r.Z = FxAround(s.Z, ax, ang); r.c = c;
    r.sc = lx < 1.0f && (seg == 0u ? id < 3u : id < 2u) ? 1.0f - 0.12f * r.er : 0.0f;               // 残すのは、大きい結晶の根元 3 個と、飛ぶ塊 4 個だけ（多いと何が起きたか読めない）
    return r;
}
// 塊ごとに決まる値は頂点で 1 回だけ計算して渡す（画素ごとに求め直すと、近くで 1ms 以上かかる）
struct IceV2P { FxV2P v; nointerpolation float4 k0 : ICEA; nointerpolation float4 k1 : ICEB; nointerpolation float4 k2 : ICEC; nointerpolation float4 k3 : ICED; nointerpolation float4 k4 : ICEE; nointerpolation float4 pl[11] : ICEP; };
void Plane(uint k, Sp s, Fr f, out float3 n, out float d);
IceV2P Wrap(FxV2P v) { IceV2P o = (IceV2P)0; o.v = v; return o; }
IceV2P VSMain(FxVIn i)
{
    const uint n = min(uint(gP[2].w), MAXN), m = gTime.x > gP[1].y ? n * 3u : n;
    if (i.iid < n * 3u)                                                                   // 影: 塊が床に近いほど濃い。氷より先に描く
    {
        if (m == n) return Wrap(FxCull());
        const Sp q = Spike(i.iid / 3u); const Fr g = Frag(i.iid, q); if (g.sc <= 0.0f || g.tb <= 0.0f) return Wrap(FxCull());
        const float2 ax = g.Y.xz / max(length(g.Y.xz), 1e-3f), uq = FxGridUv(i.vid) * 2.0f - 1.0f; const float hl = 0.5f * (min(g.y1, q.h) - g.y0), kh = exp(-max(g.c.y - gP[1].w - q.w, 0.0f) * 3.0f) * (1.0f - g.er) * smoothstep(0.0f, 0.12f, g.tb);
        const float2 xz = g.c.xz + ax * (uq.x * (hl * length(g.Y.xz) + q.w * 1.9f)) + float2(-ax.y, ax.x) * (uq.y * q.w * 1.9f);
        FxV2P s0 = MgEmit(FxToWorld(float3(xz.x, gP[1].w + 0.012f, xz.y)), uq, i.iid); s0.b = float4(1, kh, 0, 0); return Wrap(s0);
    }
    i.iid -= n * 3u; if (i.iid >= m) return Wrap(FxCull());
    // 奥から順: i.iid 番目に遠い塊を選ぶ
    float dep[132]; const uint stp = m == n ? 3u : 1u; uint a;
    [loop] for (a = 0u; a < m; ++a) { const uint fd = a * stp; const Fr q = Frag(fd, Spike(fd / 3u)); dep[a] = q.sc <= 0.0f ? -1e9f : dot(FxToWorld(q.c) - gCamPos.xyz, gCamFwd.xyz) + float(a) * 1e-5f; }
    // 全部を並べ替えず、深さの範囲を半分ずつ狭めてから、残った 1〜3 個の中だけで順位を数える（m x m → m x 12 ほど）
    float hiD = -1e8f, loD = 1e8f; uint pick = 0xFFFFu, up_ = 0u;
    [loop] for (a = 0u; a < m; ++a) if (dep[a] > -1e8f) { hiD = max(hiD, dep[a]); loD = min(loD, dep[a]); }
    hiD += 1e-3f; loD -= 1e-3f;                                                           // 選びたい物は常に loD < dep <= hiD。up_ = hiD より遠い数
    [loop] for (uint st = 0u; st < 8u; ++st) { const float md = 0.5f * (loD + hiD); uint ct = 0u; [loop] for (a = 0u; a < m; ++a) ct += dep[a] > md ? 1u : 0u; if (ct > i.iid) loD = md; else { hiD = md; up_ = ct; } }
    [loop] for (a = 0u; a < m; ++a)
    {
        if (dep[a] <= loD || dep[a] > hiD) continue;
        uint rk = up_; [loop] for (uint b = 0u; b < m; ++b) rk += dep[b] > dep[a] && dep[b] <= hiD ? 1u : 0u;
        if (rk == i.iid) { pick = a; break; }
    }
    if (pick == 0xFFFFu || dep[pick] < -1e8f) return Wrap(FxCull());
    const uint fid = pick * stp; const Sp s = Spike(fid / 3u); const Fr f = Frag(fid, s);
    const float2 uv = FxGridUv(i.vid); const float3 Yw = FxDirToWorld(f.Y), c = FxToWorld(f.c); const float w = s.w * 1.22f * f.sc * gLook.w, hl = 0.5f * (min(f.y1, s.h) - f.y0) * f.sc * gLook.w;
    const float3 V = MgToCam(c), sd = FxRibbonSide(c, Yw), up = normalize(cross(sd, V)); const float ya = abs(dot(Yw, up)), hy = hl * ya + w * (0.35f + 0.75f * sqrt(saturate(1.0f - ya * ya)));   // カメラへ向いた塊も、先まで四角に収める
    FxV2P o = MgEmit(c + up * (hy * (1.0f - 2.0f * uv.y)) + sd * (w * (uv.x * 2.0f - 1.0f)) + V * (w + hl * abs(dot(Yw, V))), uv, fid);
    IceV2P w_ = Wrap(o); w_.k0 = float4(f.c, f.sc); w_.k1 = float4(f.X, f.tb); w_.k2 = float4(f.Y, f.er); w_.k3 = float4(f.Z, f.ym); w_.k4 = float4(s.h, s.w, s.f, s.delay);
    const uint seg = fid % 3u, kEnd = f.tb > 0.0f ? (seg == 2u ? 9u : 6u) : 9u;              // 使う面だけ: 柱 6 + 先 3（先のある塊だけ）+ 割れ口 2
    [loop] for (uint k = 0u; k < 11u; ++k)
    {
        float3 pn = float3(0, -1, 0); float pd = 1e3f; if (!(k >= kEnd && (k < 9u || f.tb <= 0.0f || (k == 9u && seg == 2u)))) Plane(k, s, f, pn, pd);
        w_.pl[k] = float4(pn, pd);
    }
    return w_;
}
void Plane(uint k, Sp s, Fr f, out float3 n, out float d)
{
    const uint id = f.tb > -1e8f ? uint(s.f * 16777216.0f) : 0u;
    if (k < 6u) { const float a = (float(k) + 0.22f * (FxRand(id + k, 41u) - 0.5f)) * FX_TAU / 6.0f; n = normalize(float3(cos(a), 0.035f + 0.05f * FxRand(id + k, 42u), sin(a))); d = s.w * (0.74f + 0.34f * FxRand(id + k, 43u)) + n.y * s.h * 0.30f; }
    else if (k < 9u) { const float a = (float(k) + 0.35f * FxRand(id + k, 44u)) * FX_TAU / 3.0f + s.f * 6.0f, sl = (s.h < gP[0].y * 0.45f ? 2.6f : 1.5f) + 1.6f * FxRand(id + k, 45u);   // 短い結晶は先を長く尖らせる（手前で上から見ると、丸い板になる）
        n = normalize(float3(cos(a) * sl, 1.0f, sin(a) * sl)); d = dot(n, float3((s.f - 0.5f) * s.w * 0.7f, s.h, 0.0f)); }
    else { const float2 tl = (float2(FxRand(id + k, 46u), FxRand(id + k, 47u)) - 0.5f) * 1.1f; const bool top = k == 9u; n = normalize(float3(tl.x, 1.0f, tl.y)) * (top ? 1.0f : -1.0f); d = top ? n.y * f.y1 : n.y * f.y0; if (f.tb <= 0.0f) d += 1.0f; }
}
// 氷に映る周り: 空、霜の床（自分の灯りを受けて明るい）、灯りの形。sharp = 灯りの映りの鋭さ
float3 IceCap(float3 c, float m) { return c * (m / max(m, max(c.r, max(c.g, c.b)))); }   // 色合いを保って上限を掛ける（色ごとに切ると、青い灯りが桃色に抜ける）
float3 IceEnv(float3 wp, float3 r, float sharp)
{
    float3 c = dot(FxAmbient(r), 0.3333f) * float3(0.72f, 1.0f, 1.28f); const float dn = smoothstep(0.02f, -0.45f, r.y), hz = exp(-abs(r.y + 0.02f) * 7.0f);
    [unroll] for (uint k = 0u; k < 2u; ++k)
    {
        if (gOwnPos[k].w <= 0.0f) continue;
        const float3 d = gOwnPos[k].xyz - wp; const float l = length(d), a = saturate(1.0f - l / gOwnPos[k].w), m = saturate(dot(r, d / max(l, 1e-3f)));
        c += gOwnCol[k].rgb * (a * a) * (dn * 0.085f + hz * 0.030f + pow(m, 7.0f) * 0.10f + pow(m, sharp) * 2.6f);
    }
    if (gSunDir.w > 0.5f) { const float m = saturate(dot(r, gSunDir.xyz)); c += gSunCol.rgb * (dn * saturate(gSunDir.y) * 0.16f + pow(m, sharp) * 1.6f); }
    return c;
}
float4 PSMain(IceV2P q_) : SV_Target
{
    FxV2P i = q_.v;
    if (i.b.x > 0.5f)                                                                     // 床の影と、氷を抜けた淡い青の照り返し
    {
        const float r2 = dot(i.uv, i.uv), sz0 = FxSceneZ(i.pos.xy); if (r2 >= 1.0f || i.viewZ > sz0 + 0.03f) discard;
        const float k = (1.0f - r2) * (1.0f - r2) * i.b.y, k2 = FxBell((length(i.uv - float2(0.25f, 0.45f)) - 0.25f) / 0.22f) * (1.0f - r2) * i.b.y;
        return float4(gColA.rgb * k2 * (FxAmbient(float3(0, 1, 0)) * 0.30f + gSunCol.rgb * 0.05f + FxOwnLight(i.wpos) * 0.03f + 0.01f) * gLook.x, saturate(k * 0.62f));
    }
    Sp s = (Sp)0; s.h = q_.k4.x; s.w = q_.k4.y; s.f = q_.k4.z; s.delay = q_.k4.w; Fr f = (Fr)0; f.c = q_.k0.xyz; f.sc = q_.k0.w; f.X = q_.k1.xyz; f.tb = q_.k1.w; f.Y = q_.k2.xyz; f.er = q_.k2.w; f.Z = q_.k3.xyz; f.ym = q_.k3.w;
    // 塊の座標へ
    const float3 rdw = gCamPos.w > 0.5f ? gCamFwd.xyz : normalize(i.wpos - gCamPos.xyz), row = gCamPos.w > 0.5f ? i.wpos - rdw * 5.0f : gCamPos.xyz;
    const float3 rl = FxDirToLocal(rdw), ol = FxToLocal(row) - f.c, ld = float3(dot(rl, f.X), dot(rl, f.Y), dot(rl, f.Z)) / f.sc, lo = float3(dot(ol, f.X), dot(ol, f.Y), dot(ol, f.Z)) / f.sc + float3(0, f.ym, 0);
    float t0 = -1e9f, t0b = -1e9f, t1 = 1e9f; float3 N0 = 0.0f; uint fc = 0u;
    [unroll] for (uint k = 0u; k < 11u; ++k)
    {
        const float3 pn = q_.pl[k].xyz; const float den = dot(pn, ld), num = q_.pl[k].w - dot(pn, lo), tt = num / (abs(den) < 1e-6f ? 1e-6f : den);
        if (den < 0.0f) { if (tt > t0) { t0b = t0; t0 = tt; N0 = pn; fc = k; } else t0b = max(t0b, tt); } else t1 = min(t1, tt);
    }
    const float thr = t1 - t0, pxw = FxPxWorld(max(t0, 0.05f) * dot(rdw, gCamFwd.xyz)) * 3.0f / f.sc; if (thr <= 0.0f || t0 <= 0.0f) discard;
    const float hz = t0 * dot(rdw, gCamFwd.xyz), sz = FxSceneZ(i.pos.xy); if (hz >= sz || hz < 0.30f) discard;
    const float cov0 = smoothstep(0.30f, 0.60f, hz) * saturate(thr / pxw * 0.7f) * saturate((sz - hz) / 0.03f);
    const float3 P = lo + ld * t0, L0 = normalize(ld); const float mu = saturate(-dot(N0, L0)), fres = 0.03f + 0.97f * pow(1.0f - mu, 5.0f);
    // 面のうねりと欠け: 平らな板に見えないよう、映り込みと屈折を細かく揺らす
    const float ww0 = s.w; const float4 wv = FxNoise3(P * float3(1.9f, 0.7f, 1.9f) + s.f * 11.0f, 0.0f); float3 bump = (wv.rga - 0.5f) * float3(0.42f, 0.30f, 0.42f);
    const float pw0 = FxPxWorld(hz), near01 = f.tb > 0.0f && i.iid >= 36u ? 0.0f : smoothstep(0.0042f, 0.0016f, pw0);            // 1 画素が 1.6〜4.2 mm の間で消える（遠くは計算しない）
    const float4 w2 = FxNoise3(P * float3(6.1f, 2.7f, 6.1f) + s.f * 5.0f, 0.0f); const float chip = smoothstep(0.50f, 0.74f, w2.r), fcr = FxRand(i.iid / 3u * 16u + fc, 52u);
    float pit = 0.0f; [branch] if (near01 > 0.0f) { const float4 w3 = FxNoise3(P * float3(17.0f, 11.0f, 17.0f) + s.f * 9.0f, 0.0f); pit = smoothstep(0.60f, 0.78f, w3.g) * near01; bump += near01 * ((w2.agr - 0.5f) * 0.34f + (w3.rga - 0.5f) * 0.07f * smoothstep(0.35f, 0.65f, w2.g)); }   // 溶けたくぼみと、貝殻状の細かい欠け
    // 育った跡の段: 面ごとに間隔の違う、横へ波打つ細い段。角には貝殻状の欠け
    const float stp0 = P.y * lerp(7.0f, 15.0f, fcr) + (wv.r - 0.5f) * 1.6f + fcr * 9.0f, sfr = frac(stp0), step_ = smoothstep(0.16f, 0.0f, sfr) * smoothstep(0.44f, 0.60f, w2.b) * smoothstep(0.20f, 0.06f, pxw * 7.0f);
    const float chipE = smoothstep(ww0 * 0.30f, 0.0f, (t0 - t0b)) * chip; bump += float3(0.0f, 0.85f, 0.0f) * step_ + (w2.gab - 0.5f) * (1.3f * chipE);
    const float3 Nf = normalize(N0 + bump); const float3 rd2 = refract(L0, N0, 0.763f);            // 奥の面を選ぶ向き。ここを凹凸で揺らすと、境目が破れた紙のようになる
    float e1 = 1e9f, e1b = 1e9f; float3 N1 = -N0, N1b = -N0;
    [unroll] for (uint j = 0u; j < 11u; ++j) { const float3 pn = q_.pl[j].xyz; const float den = dot(pn, rd2), tt = den <= 1e-5f ? 1e9f : (q_.pl[j].w - dot(pn, P)) / den; if (tt < e1) { e1b = e1; N1b = N1; e1 = tt; N1 = pn; } else if (tt < e1b) { e1b = tt; N1b = pn; } }
    N1 = normalize(lerp(N1, N1b, 0.5f * smoothstep(s.w * 0.30f, 0.0f, e1b - e1) + 1e-4f));
    e1 = max(e1, 0.0f); const float T = min(e1 * f.sc * gLook.w, 1.5f), px = FxPxWorld(hz), ww = s.w;
    const float3 Q = P + rd2 * (e1 * 0.5f);
    #define W(v) FxDirToWorld(f.X * (v).x + f.Y * (v).y + f.Z * (v).z)
    const float3 Nw = normalize(W(Nf)), N1w = normalize(W(N1)), V = -rdw, wp = row + rdw * t0; const float y01 = P.y / s.h, sd = s.f * 7.0f;
    // 奥
    FxV2P jn = i; jn.viewZ = hz;
    float3 bg = MgBehind(jn, MgToScreen(-normalize(W(N0 + (wv.rga - 0.5f) * 0.05f)) * 0.55f - N1w * 0.65f) * (gP[2].x * gLook.w / px));
    bg = lerp(bg, dot(bg, float3(0.30f, 0.50f, 0.20f)) * float3(0.60f, 0.98f, 1.22f), 0.80f);   // 奥の空の茶色を、氷の色へ寄せる
    const float cov = cov0 * smoothstep(0.0f, ww * 0.025f, thr - ww * 0.03f * smoothstep(0.62f, 0.72f, w2.r));         // 輪郭の欠け
    const float3 tr = exp(-T * gP[2].y * float3(1.05f, 0.42f, 0.20f));
    const float4 c1 = FxNoise3((P + rd2 * e1 * 0.30f) * float3(0.55f, 0.16f, 0.55f) + sd, 0.0f); const float4 c2 = FxNoise3((P + rd2 * e1 * 0.70f) * float3(0.75f, 0.24f, 0.75f) + sd * 1.7f, 0.0f);
    // 芯: 光線が軸に一番近づく所で読む。水がゆっくり凍った中心ほど、空気が集まって白く濁る。縦の筋に裂け、先へ向かって消える
    const float h2 = max(dot(rd2.xz, rd2.xz), 1e-4f); const float2 wb = (float2(c1.a, c2.r) - 0.5f) * ww * 0.8f; const float tc = clamp(-dot(P.xz - wb, rd2.xz) / h2, 0.0f, e1); const float3 C = P + rd2 * tc; const float rc = length(C.xz - wb) / ww;
    const float4 st = FxNoise3(C * float3(6.5f, 0.9f, 6.5f) + sd * 2.3f, 0.0f), sv0 = FxNoise3(mul(C, float3x3(0.80f, 0.36f, -0.48f, -0.60f, 0.48f, -0.64f, 0.0f, 0.80f, 0.60f)) * 5.3f + sd, 0.0f);
    const float topk = 1.0f - smoothstep(0.26f, 0.84f, C.y / s.h + 0.30f * (c1.g - 0.5f)), core = saturate(smoothstep(0.95f, 0.20f, rc + 1.0f * (st.g - 0.5f)) * topk * (0.25f + 0.95f * st.a + 0.8f * (sv0.r - 0.5f)));
    // 気泡の列: 縦に並ぶ粒。縁が明るく、中は透ける。遠くでは細い白い筋だけが残る
    float bub = 0.0f; const float bl = smoothstep(0.0060f, 0.0020f, px);
    [unroll] for (uint bk = 0u; bk < 3u; ++bk)
    {
        const uint bh = (i.iid / 3u) * 31u + bk * 7u; const float2 oq = (float2(FxRand(bh, 71u), FxRand(bh, 72u)) - 0.5f) * ww * 1.15f + float2(FxRand(bh, 73u) - 0.5f, FxRand(bh, 74u) - 0.5f) * P.y * 0.10f; const float tq = clamp(-dot(P.xz - oq, rd2.xz) / h2, 0.0f, e1); const float3 bp = P + rd2 * tq;
        const float cell = lerp(0.020f, 0.042f, FxRand(bh, 75u)), yc = bp.y / cell; const uint ci = uint(max(floor(yc), 0.0f)) + bh * 977u; const float r1 = FxRand(ci, 76u), r2 = FxRand(ci, 77u), ra = cell * (0.08f + 0.36f * r1 * r1);
        const float rr = length(float3(bp.xz - oq - (float2(r2, FxRand(ci, 78u)) - 0.5f) * cell * 0.7f, (frac(yc) - 0.5f) * cell)) / ra, on = smoothstep(0.03f, 0.10f, P.y / s.h) * smoothstep(0.90f, 0.70f, bp.y / s.h) * (r2 > 0.30f ? 1.0f : 0.0f);
        bub += on * (bl * smoothstep(1.0f, 0.80f, rr) * (0.18f + 0.95f * smoothstep(0.40f, 0.92f, rr)) + 0.10f * exp(-dot(bp.xz - oq, bp.xz - oq) / (cell * cell * 0.06f)));
    }
    // 斜めの割れ面: 空気の薄い層なので、浅い角度では鏡になる。向きが合った面だけが急に光る
    float ck = 0.0f, sheet = 0.0f, silver = 0.0f; float3 cnB = N0; const float wob = (c1.a - 0.5f) * ww * 0.26f + (c2.a - 0.5f) * ww * 0.12f;
    const uint nq = f.tb > 0.0f ? 2u : 3u;
    [loop] for (uint q = 0u; q < nq; ++q)
    {
        const uint h = (i.iid / 3u) * 8u + q; const float3 cn = normalize(float3(FxRand(h, 61u) - 0.5f, (FxRand(h, 62u) - 0.5f) * 1.6f, FxRand(h, 63u) - 0.5f)); const float cy = s.h * (0.12f + 0.80f * (float(q) + FxRand(h, 64u)) / 3.6f), dd = dot(P - float3(0, cy, 0), cn) + wob, dn = dot(rd2, cn), ts = -dd / (abs(dn) < 0.02f ? 0.02f : dn);
        const float reachq = smoothstep(2.6f, 0.8f, length(P - float3(0, cy, 0)) / ww), lw = max(px * 0.9f, ww * 0.010f); ck += exp(-abs(dd) / lw) * reachq * smoothstep(0.42f, 0.62f, w2.a);
        if (ts > 0.0f && ts < e1)
        {
            const float3 sv = P + rd2 * ts - float3(0, cy, 0); const float rr = length(sv) / ww, ed = dot(sv, normalize(cross(cn, float3(0.37f, 0.21f, 0.9f)))) / ww + (c2.r - 0.5f) * 0.6f, rip = 0.60f + 0.25f * sin(rr * 11.0f + 16.0f * st.g) + 0.9f * (st.a - 0.5f);
            const float sh = smoothstep(1.5f, 0.3f, rr + 1.5f * (c2.a - 0.5f) + 0.9f * (st.b - 0.5f)) * smoothstep(0.42f, 0.66f, st.a + 0.35f * (c2.g - 0.5f)) * smoothstep(0.0f, 0.06f, ed) * exp(-ed * 1.5f), sl = sh * smoothstep(0.66f, 0.28f, abs(dn)) * (0.45f + 0.75f * rip); sheet += sh * (0.4f + 0.6f * rip); if (sl > silver) { silver = sl; cnB = cn; }
        }
    }
    ck = min(ck, 1.3f);
    const float hitD = length(FxToLocal(wp) - float3(0, gP[1].w + gP[3].z, 0)); const float pre = saturate((gTime.x - gP[1].x - hitD / max(gP[3].w, 1e-3f)) / 0.04f) * (0.45f + 0.55f * smoothstep(gP[1].x, gP[1].y, gTime.x)) * (f.tb < 0.0f ? 1.0f : exp(-f.tb * 5.0f)), cut = f.tb > 0.0f && fc >= 9u ? 1.0f : 0.0f;
    // 稜線（手前と裏）
    const float ef = (t0 - t0b), eb = (e1b - e1), lwf = max(ww * 0.030f, px * 1.0f), fe = exp(-ef * f.sc / lwf), be = exp(-eb / max(ww * 0.06f, px * 1.3f)) * tr.g;
    const float brk = smoothstep(0.50f, 0.68f, w2.g * 0.6f + wv.a * 0.4f);                    // 途切れ途切れに
    // 光
    const float fadeE = f.tb > 0.0f ? exp(-f.tb * 5.0f) : 1.0f, fv = FxRand(i.iid / 3u * 16u + fc, 51u), strong = fc < 9u ? smoothstep(0.74f, 0.78f, fv) : 0.0f; const float3 amb = dot(FxAmbient(Nw), 0.3333f) * float3(0.80f, 1.0f, 1.18f), Lk = gSunDir.w > 0.5f ? gSunDir.xyz : normalize(gCamRight.xyz * -0.55f + gCamUp.xyz * 0.9f - gCamFwd.xyz * 0.30f);
    const float3 sun = gSunCol.rgb, ow0 = FxOwnLight(wp) * 0.055f, own = lerp(ow0, dot(ow0, float3(0.30f, 0.45f, 0.25f)) * float3(0.88f, 1.0f, 1.10f), 0.65f);   // 氷の白い所は、灯りの青に染めすぎない（一面の青は、色付きの板に見える）
    const float key = saturate(dot(Nw, Lk)), thru = pow(saturate(dot(rdw, Lk) * 0.5f + 0.5f), 2.0f);
    const float pop = exp(-max(gTime.x - s.delay, 0.0f) * 4.5f), glow = gP[2].z * (0.75f + 3.0f * pop + 1.5f * pre), thick = 1.0f - exp(-T * gP[2].y * 0.55f), face = 0.35f + 0.45f * fv + 0.45f * key;
    const float3 lit = amb * 0.9f + sun * (0.06f + 0.16f * key + 0.10f * thru) + own;
    // 裏の面: 臨界角より浅い光は外へ抜けず、はね返る。幅を持って混ぜる
    const float ci1 = saturate(dot(rd2, N1)), tir = smoothstep(0.92f, 0.45f, ci1); const float3 r3n = normalize(W(reflect(rd2, normalize(N1 + bump * 0.22f))));
    const float3 inner = IceCap(IceEnv(wp, r3n, 14.0f), 1.1f) * float3(0.70f, 0.92f, 1.0f) * (0.40f + 1.1f * st.a * (0.5f + wv.g));   // 一様に光る板にしない
    const float yy = saturate(y01), wav = 0.75f + 0.5f * wv.g;
    float3 c = lerp(bg, inner, tir * 0.72f) * tr * (1.0f - fres);                           // 色のほとんど: 向こう側と、中ではね返った周り
    c += gColB.rgb * thick * thick * (lit * 0.6f + glow * 0.5f) * face * wav;                 // 厚い所の藍
    c += gColA.rgb * thick * (1.0f - 0.6f * thick) * (lit * 0.30f + glow * 0.28f) * face * wav * exp(-yy * 1.6f);   // 水色の散乱は、根元だけにわずか
    c = lerp(c, float3(0.56f, 0.84f, 1.04f) * lerp(1.0f.xxx, tr, 0.45f) * (lit * (0.75f + 0.55f * key) + glow * 0.35f) * (0.50f + 0.75f * st.r + 0.4f * sv0.g), core * 0.86f);   // 濁った芯
    c += gColC.rgb * (sheet * 0.06f + bub * 0.60f + ck * 0.10f) * lit * lerp(0.4f, 1.0f, tr.g);
    [branch] if (silver > 0.02f) c += IceCap(IceEnv(wp, normalize(W(reflect(rd2, cnB))), 9.0f) + lit * 0.35f, 1.8f) * (silver * 0.22f * tr.g);
    c += gColC.rgb * (fe * brk * fadeE * (0.15f + 0.95f * fv) * (lit * 0.95f + glow * 0.4f) + step_ * (0.04f + 0.14f * fv) * lit + chipE * 0.32f * lit) + gColA.rgb * be * 0.20f * lit;   // 角・段・欠け
    const float3 Nr = normalize(W(normalize(N0 + (wv.rga - 0.5f) * 0.07f + float3(0, step_ * 0.4f, 0)))), rf = reflect(rdw, Nr); c += IceCap(IceEnv(wp, rf, lerp(24.0f, 110.0f, strong)), 2.6f) * (fres * lerp(0.55f, 1.0f, strong) + 0.012f + 0.26f * strong * smoothstep(0.15f, 0.55f, wv.b)) + gColC.rgb * strong * pow(saturate(dot(Nw, normalize(Lk + V))), 160.0f) * (sun * 1.2f + own * 5.0f);
    c += lerp(gColA.rgb, gColC.rgb, 0.65f) * (ck + sheet * 0.22f) * pre * fadeE * (2.2f + 3.5f * exp(-abs(gTime.x - gP[1].y) * 14.0f)) * gP[2].z * 3.0f;                                  // 割れる前にひびが光る
    // 根元の霜の粉: 上へ羽のように伸び、細かい粒で白い
    const float3 Pr = mul(P, float3x3(0.80f, 0.36f, -0.48f, -0.60f, 0.48f, -0.64f, 0.0f, 0.80f, 0.60f)), Ps = mul(P, float3x3(0.36f, 0.48f, -0.80f, -0.80f, 0.60f, 0.0f, 0.48f, 0.64f, 0.60f));   // 回した 2 枚を重ねて、模様の繰り返しを消す
    const float4 fn = FxNoise3(P * float3(2.3f, 1.3f, 2.3f) + sd * 3.0f, 0.0f), g1 = FxNoise3(Pr * 7.3f + sd, clamp(log2(max(px * 7.3f * 64.0f, 1.0f)), 0.0f, 4.0f)), g2 = FxNoise3(Ps * 11.9f + sd, clamp(log2(max(px * 11.9f * 64.0f, 1.0f)), 0.0f, 4.0f)); const float gr = saturate(0.5f + 1.3f * (0.5f * (g1.a + g2.b) - 0.5f) + 0.5f * (g1.g - 0.5f)), fn1 = fn.g, grain = smoothstep(0.30f, 0.72f, 0.6f * fn1 + 0.4f * c2.b);
    const float fr = saturate(smoothstep(s.h < gP[0].y * 0.45f ? 0.72f : 0.38f, 0.04f, y01 + 0.34f * (fn.r - 0.5f) + 0.16f * (c1.a - 0.5f)) * (0.55f + 1.1f * gr)) * (f.tb > 0.0f ? 0.55f : 0.92f);
    c = lerp(c, float3(0.68f, 0.92f, 1.10f) * (lit * (2.30f + 0.8f * (gr - 0.5f)) + glow * 0.15f), fr);
    if (cut > 0.0f)                                                                       // 割れた断面: 貝殻状の波と、白くざらついた所・青く透ける所のむら
    {
        const float2 o2 = (float2(s.f, frac(s.f * 7.7f)) - 0.5f) * ww * 1.6f; const float rr = length(P.xz - o2) / ww + 0.35f * (wv.r - 0.5f), wvv = 0.5f + 0.5f * sin(rr * 19.0f + 5.0f * fn1), ed = smoothstep(ww * 0.22f, 0.0f, ef * f.sc);
        c = lerp(c, float3(0.55f, 0.85f, 1.05f) * (lit * (0.75f + 0.75f * wvv * wvv) + glow * 0.2f), saturate((0.22f + 0.55f * grain * smoothstep(0.2f, 1.3f, rr) + 0.45f * ed) * (1.0f - 0.8f * smoothstep(0.0f, 0.4f, f.er))));
    }
    float alive = 1.0f;
    if (f.er > 0.0f)                                                                      // 消えるときは、全体を同じだけ薄くする（角の線だけ残すと、煙の中に輪郭が透ける）
    {
        alive = 1.0f - smoothstep(0.0f, 0.70f, f.er); c = lerp(c, bg * float3(0.55f, 0.95f, 1.25f), 0.5f * (1.0f - alive));
    }
    const float dk = 1.0f - smoothstep(0.02f, 0.10f, dot(c, float3(0.30f, 0.50f, 0.20f))); c = MgCool(c, lerp(0.12f, 0.55f, dk)) + float3(0.0f, 0.0025f, 0.006f) * dk * (0.4f + face) * lerp(1.0f, 0.0f, saturate(f.er * 2.0f));   // 暗い場面ほど、灰緑に沈ませない
    [branch] if (gP[4].z > 0.0f && f.tb > 0.0f)                                           // 粉の煙の中: カメラからここまでの煙の厚みを、だ円の球として見積もる
    {
        const float T0 = f.tb, g = 1.0f - exp(-T0 * gP[4].w), sR = gP[4].x * (0.22f + 0.78f * g) * 0.80f, sH = gP[4].y * (0.35f + 0.65f * g) * lerp(1.0f, 0.45f, 1.0f - exp(-T0 * gP[5].y)) * 0.95f;
        const float3 o = (FxToLocal(wp) - float3(0, gP[5].w * 0.45f * exp(-T0 * gP[5].y) , 0)) / float3(sR, sH, sR), w = -rl / float3(sR, sH, sR); const float A = dot(w, w), B = dot(o, w), D = B * B - A * (dot(o, o) - 1.0f);
        const float len = D > 0.0f ? max((-B + sqrt(D)) / A - max((-B - sqrt(D)) / A, 0.0f), 0.0f) : 0.0f; alive *= exp(-len * gP[4].z * 5.0f);   // 煙が薄れても、もう出てこない
    }
    const float a = alive * cov * lerp(0.80f, 0.985f, saturate(thick * 1.6f + fr + fres + core));
    return float4(max(c, 0.0f) * a * gLook.x, a);
}
