// FxSmokePlume.hlsl - 流体計算を焼いた立体（.uvol、版 2、tools/vfx_bake/volume/flareplume.py）で描く、発煙筒の色の付いた煙。渦を巻いて太りながら昇って +X へ流れ、一部は床をはう。
//   温度の欄 = 煙の年齢（口を出てからの秒）。周期は .uvol の頭に入っている。レイヤーの duration は 0、"light" を書く（影の深さは光の格子が作る）。
//   出始め: まだ出ていないはずの古い煙を見せない。終わり（loop: false のとき）: 新しい煙から順に無くなり、元から細って、ちぎれて流れる。
//   自作。格子 [1,1], blend alpha, resolution half。口元の細い噴流と火は FxSmokeNozzle
//   p0 = x 濃さ（1/m。塊の表面。40〜60 で粒の凹凸が読める）, y 25cm ほどの塊を削る深さ, z その細かさ（1 m あたりの周回数）, w 縁の締まり（小さいほど鋭い。0.06〜0.2）
//   p1 = x 終わりの長さ 秒（loop: false のとき、終わりの何秒前に噴くのをやめるか）, y 近くの粒で削る深さ（FxSmokeDetail）, z 遠くの歩幅 m, w 粒の陰影の強さ（1 前後）
//   p2 = x 逆光の縁の強さ, y 自分の光の届き方, z 夜の空の明るさの倍率, w 年齢 1.0 が表す秒（flareplume.py の life）
//   p3 = x 口の高さ m, y 噴流の口の半径 m, z 噴流の広がり（m/m）, w 噴流から立体へ渡し終わる高さ m
//   p4 = 火の上の黒煙（p_fire_wreck）。x 下から照らす炎の強さ（色は colA）, y その光の届く高さ m, z 上へ行くほど濃く太らせる量, w 1 = この使い方（口元の噴流と床の溜まりを使わず、下を火の中へぼかす）。書かなければ 0 で、ふつうの発煙筒
//   colB.rgb = 煙の色（アルベド）, colC.rgb = 陰の色の掛け算（影の側をわずかに寒色へ）
#include "FxSmokeDetail.hlsli"

static float3     gOfs, gGasLo, gGasHi, gGasDir;
static float      gNight, gNightK, gStop, gAgeN;
#define SOOT (gP[4].w > 0.5f)

void     RvBounds(out float3 lo, out float3 hi) { FxVolumeBounds(lo, hi); }
float    RvSkip(float3 p) { return 0.0f; }
RvSample RvField(float3 p, float3 rd) { return (RvSample)0; }   // 進み方は下の PSMain

// 影が読む濃さ（粒は入れない。粒の陰影は SdRelief）
float VlDensity(float3 p)
{
    const float v = FxVolumeNear(p);
    return smoothstep(0.06f, 0.34f, v) * saturate(0.1f + 2.4f * v) * (gTime.x < 4.0f ? 1.0f - FxEmitAhead(p, gTime.x) : 1.0f);   // まだ出ていない煙の影を受けない
}
// 上の方ほど、素材の周期と割り切れない長さでゆっくりしなる（同じ形が同じ場所へ戻って来ないようにする）。箱の横の面では 0
float3 Sway(float3 p)
{
    const float2 e = saturate(min(p.xz - gGasLo.xz, gGasHi.xz - p.xz) / 0.7f);
    const float  k = smoothstep(0.5f, 3.2f, p.y) * e.x * e.y, w = gTime.w;
    p.x += k * (0.30f * sin(w * 0.531f + 1.1f * p.y) + 0.18f * sin(w * 0.337f + 2.0f));
    p.z += k * 0.34f * sin(w * 0.419f + 0.9f * p.y + 1.0f);
    return p;
}

struct Gas { float big; float s; float raw; float age; float low; float rim; float tail; float veil; };   // s = 削る前の濃さ（0 で縁）
// 模様で削る前の形。表面を探すときはこれだけを読む（読み込みは立体と、大きなむら 1 回）
Gas Hull(float3 p)
{
    Gas g = (Gas)0; g.s = -1.0f;
    float2 v = FxVolume(p, gTime.x);
    v.x = SOOT ? min(v.x * (1.0f + gP[4].z * smoothstep(0.3f, 2.4f, p.y)), 1.0f) : v.x;
    g.raw = v.x;
    if (v.x < 0.004f) return g;
    const float big = RvNoise(p * 0.23f + gOfs.zxy - float3(0.05f, 0.11f, 0.03f) * frac(gTime.w / 100.0f) * 100.0f, 0.23f).r - 0.5f;   // 周期の外で動く大きなむら（輪郭が毎回変わる）
    const float age = v.y * gP[2].w, tear = saturate(0.08f + 0.40f * age), n = 1.6f * big;
    float s = v.x + 0.05f * smoothstep(0.0f, 0.10f, v.x) + 0.60f * big * smoothstep(0.6f, 1.6f, p.y) * smoothstep(0.0f, 0.18f, v.x);
    // 出始めと終わり: この煙が口を出た時刻で決める
    const float born = gTime.x - age + 0.9f * tear * n;
    s -= 1.1f * (1.0f - smoothstep(-0.05f, 0.30f, born));
    s -= FxEmitAhead(p + (0.55f * big) * normalize(p + float3(0.0f, 0.3f, 0.0f)), gTime.x);   // 先頭より先に、離れた切れ端を見せない
    s -= 1.1f * smoothstep(gStop - 1.1f, gStop + 0.25f, born) + gAgeN * gAgeN * (0.10f + 0.9f * saturate(0.5f + n));
    s -= 0.24f * (1.0f - smoothstep(1.5f, 3.6f, gTime.x)) * (1.0f - smoothstep(0.05f, 0.34f, v.x));   // 出始めは、薄い切れ端を早く消す
    // 口元は噴流（FxSmokeNozzle）に任せ、立体は噴流の幅の中だけにする。床にこぼれた煙は残す
    const float up = p.y - gP[3].x, rj = gP[3].y + gP[3].z * max(up, 0.0f);
    [branch] if (SOOT)   // 火の先から立つ煙: 口も床も無い。下は炎の中へ、ちぎれながら消える
    {
        s -= 1.3f * (1.0f - smoothstep(0.10f, 0.75f, p.y + 0.45f * n));
        g.s = s; g.age = age; g.big = big;
        return g;
    }
    s -= smoothstep(rj, 1.9f * rj, length(p.xz) * (1.0f - 0.45f * n)) * (1.0f - smoothstep(0.45f * gP[3].w, gP[3].w, p.y)) * smoothstep(0.14f, 0.28f, p.y);
    // 床をはう煙は、離れるほど薄く、縁をぼかして終わらせる。床に触れる所は薄くほどく
    g.low = 1.0f - smoothstep(0.10f, 0.45f, p.y); g.rim = g.low * smoothstep(0.25f, 1.7f, length(p.xz));
    s -= 0.34f * g.rim + 0.22f * (1.0f - smoothstep(0.0f, 0.10f, p.y - 0.10f * n));
    g.s = s; g.age = age; g.big = big; g.tail = smoothstep(gStop - 1.9f, gStop - 0.4f, born);   // tail = 噴き終わりぎわに出た煙 1。後ろの煙がもう無い
    return g;
}
float3 Muted(float3 c) { return lerp(dot(c, float3(0.25f, 0.55f, 0.20f)).xxx * 0.80f, c, 0.05f); }   // 空の青を抜き、煙の色のまま暗く
// 照らされた色。d = 近くの粒
float3 Shade(Gas g, float3 p, SdDetail d, float bulk, bool cheap)
{
    const float3 dir = VlKeyDir();
    const float  h = 0.012f * max(gVlHi.x - gVlLo.x, max(gVlHi.y - gVlLo.y, gVlHi.z - gVlLo.z));
    VlLight L;
    [branch] if (cheap || !VlHasGrid()) L = VlLightAt(p, cheap);
    else
    {
        const float4 c = VlRead(p);
        L.tau = (1.0f - g.tail) * VlDensity(p + dir * (1.2f * h)) * (2.4f * h) * VlSigma() + VlRead(p + dir * (3.0f * h)).x; L.tauSky = c.y; L.fire = c.z; L.profile = c.w; L.at = p;
    }
    const float bury = max(g.low, gAgeN);   // 床の溜まりと消えぎわは、格子が知る形より内側まで削って描く。埋もれた分の影を引く（引かないと黒い塊が残る）
    L.tau = max(L.tau - 2.6f * bury, 0.0f) * (1.0f - 0.5f * bury); L.tauSky *= 1.0f - 0.65f * bury;
    L.tau *= 1.0f - 0.55f * g.veil; L.tauSky *= 1.0f - 0.5f * g.veil;   // ほつれた縁は、光が透けて明るい
    const float relief = cheap ? 1.0f : SdRelief(p, d, dir, gP[1].w * lerp(1.0f, 0.75f, saturate(1.5f - g.age))), crev = SdCrevice(d) * lerp(0.65f, 1.12f, smoothstep(0.05f, 0.85f, bulk));
    const float lone = max(1.0f - smoothstep(0.3f, 3.0f, gTime.x), smoothstep(gStop - 0.6f, gStop + 2.0f, gTime.x));   // 出始めと終わりは、まわりの煙が少ない分だけ空が開く
    const float sky = lerp(0.72f * exp(-0.6f * L.tauSky) + 0.28f * exp(-0.10f * L.tauSky), 1.0f, 0.75f * lone) * crev;
    const float thin = exp(-3.5f * g.raw);                                           // 薄い所は光が抜ける
    const bool  day = gNightK < 0.5f;                                                // 月は「太陽」の枠で来るので、有無でなく明るさで見る
    const float back = day ? pow(saturate(dot(gGasDir, dir) * 0.5f + 0.5f), 3.0f) * thin * gP[2].x : 0.0f;
    const float3 up = day ? gRvSkyUp : Muted(gRvSkyUp);   // 夜は、煙の色が空の青に負けないように
    const float3 amb = lerp((day ? gRvSkyDn : Muted(gRvSkyDn)) * 0.4f, up, saturate(sky)) * (0.22f + 0.78f * sky) * gNight;
    const float  reach = 1.4f * exp(-1.2f * max(length(p - float3(0.0f, gP[3].x, 0.0f)) - 0.35f, 0.0f)) * gP[2].y;   // 奥は煙に遮られて届かない
    float3 own = 0.0f;
    [branch] if (reach > 0.03f) own = VlOwn(L, p) * (reach * crev * (0.35f + 0.65f * exp(-2.0f * g.raw)));
    [branch] if (gArSrv.y != 0u) own += VlAround(L) * crev;   // まわりの灯り
    [branch] if (gP[4].x > 0.0f)   // 下の炎の照り返し。火に向いた下側の面だけが橙に光り、上へ行くほど黒い
    {
        const float under = saturate(0.30f + 1.5f * (L.profile - VlRead(p - float3(0.0f, 4.0f * h, 0.0f)).w)), y = max(p.y, 0.0f) / max(gP[4].y, 0.05f);
        own += gColA.rgb * (gP[4].x * exp(-y * y - 0.6f * y) * (0.12f + 0.88f * under * under) * crev * (0.85f + 0.15f * sin(gTime.w * 13.0f + 2.0f * p.x) * sin(gTime.w * 7.3f + 1.7f * p.z)));
    }
    const float3 mouth = SOOT ? 0.0f : float3(1.0f, 0.36f, 0.10f) * (gNightK * 1.15f * exp(-max(length(p - float3(0.0f, gP[3].x + 0.05f, 0.0f)) - 0.06f, 0.0f) / 0.14f) * (1.4f - 0.8f * d.h));   // 夜は、根元の煙が火を透かす
    return gColB.rgb * mouth + gColB.rgb * lerp(lerp(gColC.rgb, dot(gColC.rgb, 0.333f), gNightK), 1.0f, saturate(exp(-0.5f * L.tau) + 0.5f * sky)) * (amb + (day ? VlKeyColor(p) : Muted(VlKeyColor(p))) * ((VlSun(L, dot(gGasDir, dir), gColB.rgb) * relief + VlInner(L) * gColB.rgb * crev) * (day ? 1.5f : 1.3f * gNight) + 0.7f * back) + own);
}
FxV2P  VSMain(FxVIn i) { return RvBoxVS(i); }
float4 PSMain(FxV2P i) : SV_Target
{
    if (gVolSrv.x == 0xFFFFFFFFu) return 0.0f;
    const bool   ortho = gCamPos.w > 0.5f;
    const float3 ro = ortho ? i.wpos : gCamPos.xyz, rd = ortho ? gCamFwd.xyz : normalize(i.wpos - gCamPos.xyz);
    const float3 lro = FxToLocal(ro), lrd = FxDirToLocal(rd);
    const float  scale = max(gLook.w, 1e-4f), invScale = 1.0f / scale;
    FxVolumeBounds(gGasLo, gGasHi);
    const float3 sgn = float3(lrd.x < 0.0f ? -1.0f : 1.0f, lrd.y < 0.0f ? -1.0f : 1.0f, lrd.z < 0.0f ? -1.0f : 1.0f);
    const float3 inv = sgn / max(abs(lrd), 1e-6f), a = (gGasLo - lro) * inv, b = (gGasHi - lro) * inv, tn = min(a, b), tf = max(a, b);
    float t = max(max(tn.x, max(tn.y, tn.z)), ortho ? 0.0f : 0.02f);
    const float zScene = FxSceneZ(i.pos.xy) - (ortho ? i.viewZ : 0.0f);
    const float t1 = min(min(tf.x, min(tf.y, tf.z)), zScene / max(dot(rd, gCamFwd.xyz), 1e-3f));
    if (t >= t1) return 0.0f;

    gOfs = RvSeedOfs(); gGasDir = normalize(lrd);
    gStop = gTime.z > 0.0f ? gTime.z - gP[1].x : 1e6f;
    gAgeN = gTime.z > 0.0f ? saturate((gTime.x - gStop - 1.35f) / 4.0f) : 0.0f;
    const float dim = 1.0f / (1.0f + 6.0f * gSunDir.w * dot(gSunCol.rgb, 0.333f));
    gNightK = smoothstep(0.15f, 0.45f, dim);
    gNight = lerp(1.0f, max(gP[2].z, 1.0f), dim);
    gRvSkyUp = FxAmbient(float3(0, 1, 0)); gRvSkyDn = FxAmbient(float3(0, -1, 0));

    const uint  kSteps = FxSteps(120u);
    const float coarse = FxStride(gP[1].z) * scale, zk = dot(rd, gCamFwd.xyz), away = smoothstep(2.0f, 6.0f, t), sig0 = gP[0].x * invScale * lerp(1.0f, 0.6f, away), bulkCut = gP[0].y * lerp(1.0f, 1.5f, away);   // 離れて粒が見えなくなる分は、塊を深く削る
    float  T = 1.0f, last = t, far = t, d0 = 0.0f, sLast = -1.0f, sFar = 0.0f;
    float3 scat = 0.0f, s0 = 0.0f;
    uint   halve = 0u;
    bool   inside = false, first = false;
    t += 0.5f * coarse;
    [loop] for (uint k = 0u; k < kSteps; ++k)
    {
        if (t >= t1 || T < 0.03f) break;
        const float  rest = (t1 - t) / float(kSteps - k) * 0.5f * smoothstep(0.5f, 0.9f, float(k) / float(kSteps));
        const float3 p = Sway(lro + lrd * t);
        [branch] if (!inside && halve == 0u && VlEmpty(p)) { last = t; sLast = -1.0f; t += max(3.0f * coarse, rest); continue; }
        gRvPix = max(FxPxWorld(t * zk), 0.3f * SdStep(t)) * invScale;
        gFxVolTemp = true;
        Gas g = Hull(p);
        if (!inside)   // 削る前の表面を探す。二分し、最後は値の比で決めるので、位置は画素の間でなめらかに変わる（段が出ない）
        {
            const bool hit = g.s > 0.0f;
            if (halve == 0u)
            {
                if (!hit) { last = t; sLast = g.s; t += max(coarse * (g.raw < 0.004f ? 1.4f : 0.6f), rest); continue; }
                far = t; sFar = g.s; halve = 4u;
            }
            else if (hit) { far = t; sFar = g.s; } else { last = t; sLast = g.s; }
            if (--halve > 0u) { t = halve == 1u ? lerp(last, far, saturate(-sLast / max(sFar - sLast, 1e-4f))) : 0.5f * (last + far); continue; }
            inside = true; first = true;
        }
        float3 s1 = 0.0f; float d1 = 0.0f;
        [branch] if (g.s > 0.0f)
        {
            // 25cm ほどの塊 → 近くの粒の順に削る
            const float thin = 1.0f - smoothstep(0.06f, 0.30f, g.raw);
            const float3 vel = FxVolumeFlow(p, gTime.x);
            const float  old = smoothstep(0.7f, 1.9f, g.age);
            float3 oB; const float bulk = SdFlow(p, vel * min(1.0f, 1.2f * rsqrt(max(dot(vel, vel), 1e-6f))), gP[0].z, 0.8f, 0.0f, 0.0f, oB);
            const float soft = max(1.0f - smoothstep(0.5f, 1.6f, g.age), 0.85f * g.low);   // 出たての煙と床の溜まり: 皮のような輪郭にせず、縁の 3〜6cm をほつれさせる
            [branch] if (soft > 0.02f && t < 4.0f && T > 0.4f && g.s < 0.6f)   // 濃さの格子（約 3cm）の折れ目が、なめらかな面に段で出るのをならす
            {
                const float3 c = 0.55f * (gGasHi - gGasLo) / float3(gVolRes.xyz), q = p + 0.16f * soft * (RvNoise(p * 1.1f + gOfs, 1.1f).rgb - 0.5f);   // 5cm ほどゆがめて、丸い輪郭と格子の線を崩す
                g.s += soft * (1.0f - smoothstep(2.5f, 4.0f, t)) * clamp(0.25f * (FxVolumeNear(q + c) + FxVolumeNear(q + c * float3(1, -1, -1)) + FxVolumeNear(q + c * float3(-1, 1, -1)) + FxVolumeNear(q + c * float3(-1, -1, 1))) - g.raw, -0.40f * g.raw, 0.2f);   // 薄い膜に穴を開けない
            }
            float s = g.s - (1.0f - bulk) * min(bulkCut, lerp(1.15f, 0.8f, old) * g.s) * (1.0f - smoothstep(0.45f, 0.9f, g.s));
            SdDetail d = (SdDetail)0; d.h = 0.5f;
            [branch] if (s > 0.0f && T > 0.12f) { d = SdRead(p, vel, thin, t, smoothstep(0.12f, 0.35f, T) * lerp(0.78f, 1.0f, smoothstep(0.0f, 1.0f, g.age)) * (1.0f - 0.7f * g.tail) * lerp(0.70f, 1.0f, smoothstep(-0.15f, 0.15f, g.big + 0.35f * (bulk - 0.5f)))); s = SdCarve(s, d, gP[1].y, old); }
            g.veil = soft * (1.0f - smoothstep(0.04f, 0.42f, s));
            d1 = smoothstep(0.0f, gP[0].w * (1.0f + 4.2f * soft * smoothstep(0.15f, 0.5f, g.raw) + 1.6f * g.low + 0.8f * thin + 4.0f * g.tail), s) * (1.0f - 0.55f * g.rim) * lerp(0.12f, 1.0f, smoothstep(0.02f, 0.32f, g.raw));   // 薄まった煙は薄いまま
            s1 = s0;   // 目に届く分がごくわずかな点は、前の点の色を使い回す
            [branch] if (d1 > 0.004f && (first || d0 <= 0.0f || T * d1 * sig0 * (t - last) > 0.006f)) s1 = Shade(g, p, d, bulk, T < 0.12f && gQual.y <= 1.01f);
        }
        if (!first)
        {
            const float w = d1 / max(d1 + d0, 1e-5f), al = 1.0f - exp(-0.5f * (d1 + d0) * sig0 * (t - last));
            scat += (T * al) * lerp(s0, s1, w);
            T *= 1.0f - al;
        }
        const float lead = first ? FxFirstStep() : 1.0f;
        first = false; last = t; s0 = s1; d0 = d1;
        if (g.s <= -0.02f) { inside = false; sLast = g.s; t += 0.6f * coarse; continue; }
        // 表面の近くは細かく。奥（見えにくい所）と、薄くて変わり目の無い所は粗く
        const float near = FxStride(SdStep(t)) * scale;
        t += max(clamp(FxStride(0.32f) / (max(d1, 0.02f) * sig0), near, max(near, coarse * lerp(0.5f, 1.0f, smoothstep(2.0f, 6.0f, t)))), rest) * (lead * lerp(2.4f, 1.0f, smoothstep(0.10f, 0.60f, T)));
    }
    const float A = saturate((1.0f - T) * (1.0f / 0.97f));
    return FxMix(0.0f, scat / max(A, 1e-3f), A);
}
