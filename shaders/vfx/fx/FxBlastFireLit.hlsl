// FxBlastFireLit.hlsl - 光の格子（layers[].light）のつなぎ方の見本。形・動き・炎の色は FxBlastFire と同じで、煙の照らされ方だけを FxVolumeLight.hlsli に替えた。
//   つなぎ方は 3 か所: VlDensity を書く / 1 点につき VlLightAt を 1 回呼ぶ / 濃さを VlSigma() から決める（影と形がそろう）
//   自作。素材は tools/vfx_bake/volume の計算。格子 [1,1], blend alpha, resolution half, volume に .uvol を書く
//   p0 = x 濃さ（1/m）, y 細かい模様の強さ 0..1, z 模様の細かさ（1 m あたりの周回数）, w 縁の締まり（小さいほど鋭い。0.1〜0.5）
//   p1 = x 光り始める温度, y 白くなる温度, z 光の強さ, w 赤い残り火の強さ
//   p2 = x 消え始め（秒）, y 火に照らされる強さ, z 空から照らされる強さ, w 細かい渦の強さ（読む場所を曲げる割合。0.1 前後）
//   p3 = x 近くの細部の強さ 0..1（VlDetail）
//   colA.rgb = 炎の色の掛け算, colB.rgb = 煙の地の色（アルベド）, colC.rgb = 冷えて灰になった煙の色
#define VL_SKY_GAIN (max(gP[2].z, 0.05f) * min(1.0f + 60.0f / (1.0f + 6.0f * gSunDir.w * dot(gSunCol.rgb, 0.333f)) * smoothstep(0.55f, 1.7f, gTime.x), 5.0f))   // VlSky に掛けている倍率
#include "FxFireDetail.hlsli"

static float3 gBoxLo, gBoxHi;
// 渦で読む場所を曲げる分だけ、焼いた箱の外にも中身がはみ出す。箱を広げないと、縁が箱の面で真っすぐ切れる
float    Ext(float3 lo, float3 hi) { return max(hi.x - lo.x, max(hi.y - lo.y, hi.z - lo.z)); }
void     Widen(inout float3 lo, inout float3 hi, float ext) { const float m = 0.45f * gP[2].w * max(Ext(lo, hi), ext); lo.xz -= m; hi += m; }
void     RvBounds(out float3 lo, out float3 hi) { FxVolumeBounds(lo, hi); if (lo.x < hi.x) { const float4 s = FxVolumeSize(); Widen(lo, hi, max(s.x, max(s.y, s.z))); } }
float    RvSkip(float3 p) { return 0.0f; }
RvSample RvField(float3 p, float3 rd) { return (RvSample)0; }   // 進み方は下の PSMain（中身の濃さで歩幅を変える）

// 温度 → 熱さ（0 = 光り始め, 1 = 白）。冷えるにつれて両方のしきい値を下げ、終わりは上げて、面積を減らして消す（全体を暗くしない）
float Heat(float t, float n)
{
    const float x = gTime.x, k = smoothstep(0.17f, 0.97f, x), late = smoothstep(0.50f, 1.95f, x);
    const float shell = smoothstep(0.13f, 0.25f, x) * (1.0f - 0.8f * smoothstep(0.30f, 0.62f, x));   // 殻が黒く冷え、割れ目だけが光る間
    const float a = gP[1].x * (1.0f - 0.68f * k) + 0.05f * shell + (0.13f + 0.12f * n) * late, b = max(gP[1].y * (1.0f - 0.62f * k) + 0.16f * late, a + 0.12f);
    return (t - a) / (b - a) + (0.17f + 0.16f * n) * smoothstep(0.17f, 0.34f, x) * (1.0f - smoothstep(0.50f, 1.0f, x));
}
// 一番明るい所の明るさ。白いのは最初の 0.1 秒だけで、塊はクリーム色 → 淡い黄に落ちる
float Peak() { return lerp(lerp(14.0f, 3.3f, smoothstep(0.03f, 0.12f, gTime.x)), 2.2f, smoothstep(0.22f, 0.50f, gTime.x)); }
FxV2P VSMain(FxVIn i) { return RvBoxVS(i); }

// 1 点の中身。焼いた立体より細かい渦で読む場所を曲げ（縁がもこもこに割れる）、模様で縁を割る
struct Gas { float edge; float dens; float temp; float raw; float n; float n0; float3 at; };
static float3 gOfs; static float gNf, gWarp, gLift, gGone, gNeckY, gNeck;
// 噴き出しの腕: 火の玉の中心 gCore から離れた所。gArm は 0.8 秒までに 0 へ（以後は計算しない）
static float3 gCore; static float gArm, gArmR;
float ArmAt(float3 p, float n) { return smoothstep(0.50f, 0.80f, length(p - gCore) * gArmR + 0.10f * n); }
Gas ReadGas(float3 p)
{
    Gas g;
    // 首（根元）は、模様を縦に引き伸ばして上へ流れる筋にする
    const float  low = max(gNeckY - p.y, 0.0f), nk = gNeck * smoothstep(0.0f, 0.5f * gNeckY, low);
    const float3 q = (p + float3(0.0f, 0.30f * gNeck * low - gLift - 0.9f * nk * gTime.x, 0.0f)) * gNf + gOfs;
    const float4 a = RvNoise(q, gNf), b = RvNoise(q.zxy * 2.0f, gNf * 2.0f);
    g.n0 = 2.1f * (a.r - 0.5f);
    g.n  = 1.25f * (a.r - 0.5f) + 0.60f * (b.g - 0.5f);
    g.at = p + ((a.gba - 0.5f) + 0.30f * (b.bar - 0.5f)) * (2.6f * gWarp);
    g.at.y = max(g.at.y, 0.0f);
    const float2 v = FxVolume(g.at, gTime.x);
    // 縁では濃さと一緒に温度も薄まって焼いてある。濃さで割り戻さないと、どの塊も同じ太さの暗い線で縁取られる（絵の具の輪郭）。
    // 冷えた煙が本当に厚い所は、濃いのに温度が低いので暗いまま残る。割り戻す強さは大きな模様で変え、暗い帯の太さもそろえない
    g.raw = v.x; g.temp = v.y * lerp(1.0f, 1.0f / max(smoothstep(0.0f, 0.42f, v.x), 0.42f), saturate(0.75f + 0.8f * g.n0) * (1.0f - smoothstep(0.38f, 0.62f, gTime.x)));
    float s = v.x + gP[0].y * g.n * smoothstep(0.0f, 0.25f, v.x) * (1.0f - 0.6f * smoothstep(0.5f, 1.0f, v.x)) - 0.55f * gGone * gGone - 0.10f * gGone;
    // 床の 10〜20cm 上でちぎれる（床の面で真っすぐ切れた端を見せない）
    const float  foot = 1.0f - smoothstep(0.02f, 0.30f, p.y - 0.09f - 0.24f * g.n);
    s -= (0.9f - 0.5f * smoothstep(0.9f, 1.5f, gTime.x)) * foot;
    // 終わり: 傘が上からちぎれて穴が開いていき、幹と足元の薄い煙が最後まで残る
    const float un = smoothstep(1.8f, 4.3f, gTime.x), hy = p.y / max(gNeckY / 0.36f, 0.1f);
    s -= un * (0.80f * smoothstep(-0.25f, 0.55f, hy - 1.25f * (1.0f - un) + 0.30f * g.n) + 0.26f * saturate(0.35f + g.n0));
    [branch] if (gArm > 0.0f && v.x > 0.004f)
    {
        // 腕の先は、模様で深く割って丸いかたまりに崩す。0.2 秒ごろまでは内側に火が残り、割れ目からのぞく
        const float r = length(p - gCore) * gArmR, am = gArm * smoothstep(0.50f, 0.80f, r + 0.10f * g.n);
        s -= am * (0.10f + 0.42f * saturate(0.25f - g.n0) + 0.45f * smoothstep(0.80f, 1.12f, r + 0.16f * g.n0));
        g.temp += am * (1.0f - smoothstep(0.13f, 0.34f, gTime.x)) * (0.62f * gP[1].y) * smoothstep(0.12f, 0.60f, s + 0.22f * g.n) * (1.0f - 0.45f * smoothstep(0.75f, 1.05f, r));
    }
    g.temp *= 1.0f + 1.3f * (1.0f - smoothstep(0.0f, 0.09f, gTime.x));   // 出た瞬間は殻まで白い
    g.temp *= 1.0f + (0.2f + 0.95f * nk) * lerp(g.n0, 1.5f * g.n, nk) - 0.26f * nk;   // 首も傘と同じ細かさの、黒い筋の混じった火にする
    const float u = (s - 0.025f) / gP[0].w;
    g.edge = v.x > 0.004f ? (u > 0.0f ? smoothstep(0.0f, 1.0f, u) : u) : min(u, 0.0f);   // 0 で切る前の濃さ。表面の位置を、刻みより細かく決めるのに使う
    g.dens = v.x > 0.004f ? smoothstep(0.025f, 0.025f + gP[0].w, s) : 0.0f;
    [branch] if (g.dens > 0.0f && gP[3].x > 0.0f && VlHasGrid())   // p3.x = 近くの細部の強さ。離れたら足さない
    {
        const float dist = length(FxToWorld(p) - gCamPos.xyz), prof = VlRead(p).w;
        [branch] if (prof < 0.8f && dist < 4.0f)   // 芯は侵食されないので、模様を読まない
        {
            const float er = VlErosion(prof, VlDetail(p - float3(0.0f, gLift, 0.0f), prof, dist), gP[3].x * (1.0f - smoothstep(2.5f, 4.0f, dist)));
            g.edge -= er; g.dens = saturate(g.dens - er);
        }
    }
    return g;
}

// 影の最初の 2 点が読む濃さ。曲げる量と模様は、今いる点の値を使い回す（読み込みは焼いた立体だけ）
static float3 gHereOfs; static float gHereN;
float VlDensity(float3 p)
{
    const float v = FxVolumeNear(p + gHereOfs);
    return v > 0.004f ? smoothstep(0.025f, 0.025f + gP[0].w, v + 0.6f * gP[0].y * gHereN * smoothstep(0.0f, 0.25f, v)) : 0.0f;
}

float4 PSMain(FxV2P i) : SV_Target
{
    const bool   ortho = gCamPos.w > 0.5f;
    const float3 ro = ortho ? i.wpos : gCamPos.xyz, rd = ortho ? gCamFwd.xyz : normalize(i.wpos - gCamPos.xyz);
    const float3 lro = FxToLocal(ro), lrd = FxDirToLocal(rd);
    const float  invScale = 1.0f / max(gLook.w, 1e-4f);
    float3 lo, hi;
    FxVolumeBounds(lo, hi);
    const float4 size = FxVolumeSize();   // 模様の細かさと高さは、ならした大きさで決める（箱の段で模様が飛ばない）
    const float ext = max(size.x, max(size.y, size.z)), top = size.w;
    Widen(lo, hi, ext);
    const float3 sgn = float3(lrd.x < 0.0f ? -1.0f : 1.0f, lrd.y < 0.0f ? -1.0f : 1.0f, lrd.z < 0.0f ? -1.0f : 1.0f);
    const float3 inv = sgn / max(abs(lrd), 1e-6f), a = (lo - lro) * inv, b = (hi - lro) * inv, tn = min(a, b), tf = max(a, b);
    float t = max(max(tn.x, max(tn.y, tn.z)), ortho ? 0.0f : 0.02f);
    const float zScene = FxSceneZ(i.pos.xy) - (ortho ? i.viewZ : 0.0f);
    const float t1 = min(min(tf.x, min(tf.y, tf.z)), zScene / max(dot(rd, gCamFwd.xyz), 1e-3f));
    if (t >= t1) return 0.0f;

// 画素ごとのずらしは入れない（薄い縁で、行ごとにずれた櫛の縞になる）
    const uint  kSteps = FxSteps(96u);
    const float fine = gQual.x * ext / 62.0f * gLook.w * (1.0f + 0.28f * smoothstep(1.4f, 2.1f, gTime.x)) * (gP[3].x > 0.0f ? lerp(0.6f, 1.0f, smoothstep(2.0f, 4.0f, t)) : 1.0f);   // 近くは細部のために細かく。 中身の中の 1 歩。煙だけになった後半は粗くてよい（画面で一番大きく、一番重い時間）
    // 夜は暗いまま（月の側の縁だけが薄く見える）。明るさは場面の灯りと残り火が作る
    const float  nightSky = 1.0f + 60.0f / (1.0f + 6.0f * gSunDir.w * dot(gSunCol.rgb, 0.333f)) * smoothstep(0.55f, 1.7f, gTime.x);
    const float3 ldir = normalize(lrd);
    const float  gone = smoothstep(gP[2].x, max(gTime.z, gP[2].x + 0.1f), gTime.x);
    const float  ash = smoothstep(0.9f, 2.6f, gTime.x);
    gNf = gP[0].z * 3.4f / max(ext, 0.5f); gOfs = RvSeedOfs(); gLift = 0.3f * ext; gWarp = gP[2].w * ext * 0.29f; gGone = gone; gNeckY = 0.36f * top; gNeck = smoothstep(0.28f, 0.6f, gTime.x); gCore = float3(0.0f, 0.34f * top, 0.0f); gArmR = 2.0f / max(ext, 0.5f); gArm = 1.0f - smoothstep(0.45f, 0.8f, gTime.x);   // 模様は火の玉と一緒に広がる
    gRvPix = FxPxWorld(t * dot(rd, gCamFwd.xyz)) * invScale;

    const float  thin = lerp(1.0f, 0.5f, ash), sig0 = VlSigma() * thin * invScale, r1 = 0.035f * ext;
    const float  cosKey = dot(ldir, VlKeyDir());
    const float  ember = saturate((gTime.x - 0.22f) / 0.5f) * exp(-max(gTime.x - 0.87f, 0.0f) / 1.0f);
    float  T = 1.0f, last = t, far = t, d0 = 0.0f;
    float3 emit = 0.0f, scat = 0.0f, e0 = 0.0f, s0 = 0.0f;
    uint   halve = 0u;
    float  eLast = 0.0f, eFar = 0.0f;   // 表面の手前と奥の、縁の値（侵食の前）
    bool   inside = false, first = false;
    t += fine * 0.85f;
    [loop] for (uint k = 0u; k < kSteps; ++k)
    {
        if (t >= t1 || T < 0.03f) break;
        const float rest = (t1 - t) / float(kSteps - k) * 0.5f;
        const float3 p = lro + lrd * t;
        [branch] if (!inside && halve == 0u && VlEmpty(p)) { last = t; eLast = 0.0f; t += max(3.0f * fine, rest); continue; }
        gFxVolTemp = inside || halve == 1u;   // 色を付ける点だけ温度を読む
        Gas g = ReadGas(p);
        // 表面を探す。当たったら二分して、位置を歩幅より細かく決める（画素ごとの歩幅のばらつきが、明るい所で砂の粒に見えるのを防ぐ）
        if (!inside)
        {
            const bool hit = g.dens > 0.02f;
            if (halve == 0u)
            {
                if (!hit) { last = t; eLast = g.edge; t += max(fine * (g.raw < 0.004f ? 1.2f : 0.45f), rest); continue; }
                far = t; eFar = g.edge; halve = 4u;
            }
            else if (hit) { far = t; eFar = g.edge; } else { last = t; eLast = g.edge; }
            if (--halve > 0u) { 
                // 最後は、縁の値の比で間を取る。二分だけだと位置が決まった刻みに丸まり、正面を向いた明るい面に等高線が出る
                const float e = 0.02f;
                t = halve == 1u ? lerp(last, far, eFar > e && eLast < e ? saturate((e - eLast) / (eFar - eLast)) : 1.0f) : 0.5f * (last + far);
                continue;
            }
            inside = true; first = true;   // ここの t は、いちばん手前の「中身のある点」
        }
        float3 e1 = 0.0f, s1 = 0.0f;
        if (g.dens > 0.002f)
        {
            // 0.1〜0.45 秒は、塊の間に影の割れ目を入れる。手前の煙に隠れた奥の点は、細部を読まない（急に切り替えると、そこだけ白いかけらや穴に見えるので、混ぜながら移る）
            const FdFire fd = FdDetail(p, Heat(g.temp, g.n0), g.n0, 0.55f * smoothstep(0.03f, 0.12f, gTime.x) * (1.0f - 0.6f * smoothstep(0.4f, 0.6f, gTime.x)), t + 12.0f * (1.0f - smoothstep(0.18f, 0.42f, T)));
            const float raw0 = g.dens;
            g.dens *= fd.dens;
            const float crev = 0.55f + 0.9f * saturate(0.5f - g.n);
            gHereOfs = g.at - p; gHereN = g.n;
            const bool deep = T < 0.3f && gQual.y <= 1.01f;
            VlLight L = VlLightAt(p, deep);
            L.tau *= thin; L.tauSky *= thin;
            // 黒い煙が育った後は、縁に出た火も橙までにする（白いかけらが煙に貼り付いて見えない）
            e1 = gColA.rgb * (gP[1].z * (1.0f - fd.soot)) * FdColor(FdThin(fd.heat, min(raw0, lerp(1.0f, 2.4f * L.profile, smoothstep(0.35f, 0.55f, gTime.x)))), Peak());
            const float em = deep || ember < 0.02f || p.y * 0.42f > 4.0f ? 0.0f : ember * exp(-4.0f * FxVolumeNear(float3(g.at.x, max(g.at.y - r1, 0.0f), g.at.z))) * exp(-0.42f * max(p.y, 0.0f)) * crev;
            // 残り火: 芯は橙黄、縁だけ暗い赤。照らされた煙の色ではなく自分の光として足す（昼に煙の白と混ざって桃色にならない）
            const float late1 = smoothstep(0.95f, 1.45f, gTime.x), eh = em * (0.55f + 0.9f * saturate(0.5f + g.n0));
            e1 += lerp(float3(0.55f, 0.055f, 0.004f), float3(1.9f, 0.50f, 0.055f), smoothstep(0.18f, 0.62f, eh)) * (late1 * gP[1].w * 0.75f * smoothstep(0.07f, 0.55f, eh) * eh);
            const float char1 = 1.0f - 0.75f * late1 * smoothstep(0.06f, 0.35f, eh);
            const float fire = !deep ? VlFire(L, p) : 0.4f * L.fire * (1.0f - L.profile);
            // 腕は、白く輝く火の玉の側から強く照らされる（向かう側が橙、裏と割れ目が暗い）
            float3 lit = 0.0f;
            [branch] if (gArm > 0.0f)
            {
                const float3 tc = gCore - p; const float dc = length(tc);
                const float  kf = exp(-4.5f * FxVolumeNear(g.at + tc * (1.4f * r1 / max(dc, 1e-3f)))) * crev, rr = dc * gArmR;
                lit = float3(1.0f, 0.46f, 0.18f) * (0.4f * gArm * ArmAt(p, g.n) * kf * 9.0f / (0.35f + rr * rr) * (1.0f - 0.75f * smoothstep(0.12f, 0.45f, gTime.x)));
            }
            // 土の割合を持つ素材（.uvol 版 2）では、巻き上げた土を塗り分ける。土の色は p3.yzw、書かなければ暗い茶の土
            const float3 alb = VlAlbedo(lerp(gColB.rgb, gColC.rgb, ash), dot(gP[3].yzw, 1.0f) > 0.0f ? gP[3].yzw : float3(0.17f, 0.135f, 0.10f), FxVolumeSoil(g.at, gTime.x));
            const float3 near = FdBounce(fire, alb) * (22.0f * crev) + (lit + float3(0.42f, 0.13f, 0.03f) * (em * (1.0f - late1))) * (0.16f / (0.10f + alb.r));
            s1 = alb * ((0.82f + 0.7f * g.n) * char1) * (VlSky(L) * (gP[2].z * min(nightSky, 5.0f)) + VlKeyColor(p) * (gVlKey.w < 1.5f ? 1.0f : min(1.1f * nightSky, 32.0f)) * (VlSun(L, cosKey, alb) + VlInner(L) * alb) + near * (gLook.x * gP[2].y));
        }
        if (!first)   // 区間の両端の平均で積む
        {
            const float w = g.dens / max(g.dens + d0, 1e-5f), al = 1.0f - exp(-0.5f * (g.dens + d0) * sig0 * (t - last));
            emit += (T * al) * FdThrough(T) * lerp(e0, e1, w);
            scat += (T * al) * lerp(s0, s1, w);
            T *= 1.0f - al;
        }
        const bool leave = !first && g.dens < 0.002f && d0 < 0.002f;
        const float lead = first ? FxFirstStep() : 1.0f;
        first = false; last = t; e0 = e1; s0 = s1; d0 = g.dens;
        if (leave) { inside = false; t += fine; continue; }
        t += max(clamp(FxStride(0.40f) / (max(g.dens, 0.02f) * gP[0].x) * gLook.w, fine * 0.30f, fine), rest) * (lead * lerp(1.8f, 1.0f, smoothstep(0.12f, 0.45f, T)));
    }
    const float A = saturate((1.0f - T) * (1.0f / 0.97f));
    return FxMix(emit, scat / max(A, 1e-3f), A);
}
