// FxBlastFire.hlsl - 流体計算を焼いた立体（.uvol）で描く、燃える気体と黒い煙。黒い殻を割って、内側から火が巻き上がる。
//   自作。素材は tools/vfx_bake/volume の計算。格子 [1,1], blend alpha, resolution half, volume に .uvol を書く
//   p0 = x 濃さ（1/m）, y 細かい模様の強さ 0..1, z 模様の細かさ（1 m あたりの周回数）, w 縁の締まり（小さいほど鋭い。0.1〜0.5）
//   p1 = x 光り始める温度, y 白くなる温度, z 光の強さ, w 赤い残り火の強さ
//   p2 = x 消え始め（秒）, y 火に照らされる強さ, z 空から照らされる強さ, w 細かい渦の強さ（読む場所を曲げる割合。0.1 前後）
//   colA.rgb = 炎の色の掛け算, colB.rgb = 煙の地の色（アルベド）, colC.rgb = 冷えて灰になった煙の色
#include "FxRealVolume.hlsli"

static float3 gBoxLo, gBoxHi;
// 渦で読む場所を曲げる分だけ、焼いた箱の外にも中身がはみ出す。箱を広げないと、縁が箱の面で真っすぐ切れる
float    Ext(float3 lo, float3 hi) { return max(hi.x - lo.x, max(hi.y - lo.y, hi.z - lo.z)); }
void     Widen(inout float3 lo, inout float3 hi) { const float m = 0.45f * gP[2].w * Ext(lo, hi); lo.xz -= m; hi += m; }
void     RvBounds(out float3 lo, out float3 hi) { FxVolumeBounds(lo, hi); if (lo.x < hi.x) Widen(lo, hi); }
float    RvSkip(float3 p) { return 0.0f; }
RvSample RvField(float3 p, float3 rd) { return (RvSample)0; }   // 進み方は下の PSMain（中身の濃さで歩幅を変える）

// 炎の色。温度が上がるほど急に明るくなる（黒体に近い）: 暗い赤 → 橙 → 黄 → 白
// 白は最初の 0.2 秒だけで、あとは上限が下がり続ける。終わりは光る温度のしきい値を上げて、面積を減らして消す（全体を暗くしない）
float3 Fire(float t, float n)
{
    const float x = gTime.x, k = smoothstep(0.17f, 0.97f, x), late = smoothstep(0.50f, 1.95f, x);
    const float shell = smoothstep(0.13f, 0.25f, x) * (1.0f - 0.8f * smoothstep(0.30f, 0.62f, x));   // 殻が黒く冷え、割れ目だけが光る間
    const float a = gP[1].x * (1.0f - 0.68f * k) + 0.05f * shell + (0.13f + 0.12f * n) * late, b = max(gP[1].y * (1.0f - 0.62f * k) + 0.16f * late, a + 0.12f);
    const float cap = lerp(1.0f, 0.68f, smoothstep(0.16f, 0.42f, x)) - 0.20f * smoothstep(0.38f, 0.85f, x);
    const float h = min(saturate((t - a) / (b - a)), cap);
    const float e = 1.5f * h * gP[1].w * lerp(1.0f, smoothstep(0.0f, 0.22f, h), late) + 26.0f * pow(h, 3.1f + 0.5f * smoothstep(0.14f, 0.34f, x));
    return gColA.rgb * (gP[1].z * e) * float3(1.0f, 0.035f + 0.56f * pow(h, 1.2f), 0.004f + 0.50f * h * h * h);
}
FxV2P VSMain(FxVIn i) { return RvBoxVS(i); }

// 1 点の中身。焼いた立体より細かい渦で読む場所を曲げ（縁がもこもこに割れる）、模様で縁を割る
struct Gas { float dens; float temp; float raw; float n; float n0; float3 at; };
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
    g.raw = v.x; g.temp = v.y;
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
    g.dens = v.x > 0.004f ? smoothstep(0.025f, 0.025f + gP[0].w, s) : 0.0f;
    return g;
}

float4 PSMain(FxV2P i) : SV_Target
{
    const bool   ortho = gCamPos.w > 0.5f;
    const float3 ro = ortho ? i.wpos : gCamPos.xyz, rd = ortho ? gCamFwd.xyz : normalize(i.wpos - gCamPos.xyz);
    const float3 lro = FxToLocal(ro), lrd = FxDirToLocal(rd);
    const float  invScale = 1.0f / max(gLook.w, 1e-4f);
    float3 lo, hi;
    FxVolumeBounds(lo, hi);
    const float ext = Ext(lo, hi), top = hi.y;
    Widen(lo, hi);
    const float3 sgn = float3(lrd.x < 0.0f ? -1.0f : 1.0f, lrd.y < 0.0f ? -1.0f : 1.0f, lrd.z < 0.0f ? -1.0f : 1.0f);
    const float3 inv = sgn / max(abs(lrd), 1e-6f), a = (lo - lro) * inv, b = (hi - lro) * inv, tn = min(a, b), tf = max(a, b);
    float t = max(max(tn.x, max(tn.y, tn.z)), ortho ? 0.0f : 0.02f);
    const float zScene = FxSceneZ(i.pos.xy) - (ortho ? i.viewZ : 0.0f);
    const float t1 = min(min(tf.x, min(tf.y, tf.z)), zScene / max(dot(rd, gCamFwd.xyz), 1e-3f));
    if (t >= t1) return 0.0f;

// 画素ごとのずらしは入れない（薄い縁で、行ごとにずれた櫛の縞になる）
    const uint  kSteps = 96u;
    const float fine = ext / 62.0f * gLook.w * (1.0f + 0.28f * smoothstep(1.4f, 2.1f, gTime.x));   // 中身の中の 1 歩。煙だけになった後半は粗くてよい（画面で一番大きく、一番重い時間）
    // 夜の場面では、暗い煙に空の青をよけいに当てる（真っ黒な切り抜きにしない。もこもこの面が読める）
    const float  nightSky = 1.0f + 60.0f / (1.0f + 6.0f * gSunDir.w * dot(gSunCol.rgb, 0.333f)) * smoothstep(0.55f, 1.7f, gTime.x);
    const float3 skyUp = lerp(dot(FxAmbient(float3(0, 1, 0)), float3(0.25f, 0.55f, 0.20f)).xxx, FxAmbient(float3(0, 1, 0)), 0.65f), skyDn = FxAmbient(float3(0, -1, 0)), sun = RvSunLocal(), ldir = normalize(lrd);
    const float  phase = RvPhase(dot(ldir, sun));
    const float  gone = smoothstep(gP[2].x, max(gTime.z, gP[2].x + 0.1f), gTime.x);
    const float  ash = smoothstep(0.9f, 2.6f, gTime.x);
    gNf = gP[0].z * 3.4f / max(ext, 0.5f); gOfs = RvSeedOfs(); gLift = 0.3f * ext; gWarp = gP[2].w * ext * 0.29f; gGone = gone; gNeckY = 0.36f * top; gNeck = smoothstep(0.28f, 0.6f, gTime.x); gCore = float3(0.0f, 0.34f * top, 0.0f); gArmR = 2.0f / max(ext, 0.5f); gArm = 1.0f - smoothstep(0.45f, 0.8f, gTime.x);   // 模様は火の玉と一緒に広がる
    gRvPix = FxPxWorld(t * dot(rd, gCamFwd.xyz)) * invScale;

    // 光の来る方（太陽が無ければ、カメラの左上から空の光を当てて、もこもこの面を見せる）
    const float3 key = gSunDir.w > 0.5f ? sun : normalize(FxDirToLocal(-gCamRight.xyz * 0.55f - gCamFwd.xyz * 0.62f) + float3(0.0f, 0.55f, 0.0f));
    const float3 keyCol = gSunDir.w > 0.5f ? gSunCol.rgb * (phase / FX_PI) : FxAmbient(normalize(FxDirToWorld(key))) * 1.5f;
    const float  sig0 = gP[0].x * lerp(1.0f, 0.5f, ash) * (1.0f - gone) * invScale, r1 = 0.035f * ext;
    const float  ember = saturate((gTime.x - 0.22f) / 0.5f) * exp(-max(gTime.x - 0.87f, 0.0f) / 1.0f);
    float  T = 1.0f, last = t, far = t, d0 = 0.0f;
    float3 emit = 0.0f, scat = 0.0f, e0 = 0.0f, s0 = 0.0f;
    uint   halve = 0u;
    bool   inside = false, first = false;
    t += fine * 0.85f;
    [loop] for (uint k = 0u; k < kSteps; ++k)
    {
        if (t >= t1 || T < 0.012f) break;
        const float rest = (t1 - t) / float(kSteps - k) * 0.5f;
        const float3 p = lro + lrd * t;
        const Gas g = ReadGas(p);
        // 表面を探す。当たったら二分して、位置を歩幅より細かく決める（画素ごとの歩幅のばらつきが、明るい所で砂の粒に見えるのを防ぐ）
        if (!inside)
        {
            const bool hit = g.dens > 0.02f;
            if (halve == 0u)
            {
                if (!hit) { last = t; t += max(fine * (g.raw < 0.004f ? 1.2f : 0.45f), rest); continue; }
                far = t; halve = 5u;
            }
            else if (hit) far = t; else last = t;
            if (--halve > 0u) { t = halve == 1u ? far : 0.5f * (last + far); continue; }
            inside = true; first = true;   // ここの t は、いちばん手前の「中身のある点」
        }
        float3 e1 = 0.0f, s1 = 0.0f;
        if (g.dens > 0.002f)
        {
            e1 = Fire(g.temp, g.n0);
            // もこもこの 1 つずつの陰影: 曲げた位置のまま、光の方・上・下へ少し進んだ所の濃さで、面の向きを知る
            const float crev = 0.55f + 0.9f * saturate(0.5f - g.n);
            const float sky = (0.75f * exp(-5.0f * FxVolume(g.at + float3(0.0f, r1, 0.0f), gTime.x).x) + 0.25f * exp(-1.6f * FxVolume(p + float3(0.0f, 4.0f * r1, 0.0f), gTime.x).x)) * crev;
            const float ky = exp(-5.5f * FxVolume(g.at + key * r1, gTime.x).x) * crev;
            const float em = ember * exp(-4.0f * FxVolume(float3(g.at.x, max(g.at.y - r1, 0.0f), g.at.z), gTime.x).x) * exp(-0.42f * max(p.y, 0.0f)) * crev;
            // 残り火: 芯は橙黄、縁だけ暗い赤。照らされた煙の色ではなく自分の光として足す（昼に煙の白と混ざって桃色にならない）
            const float late1 = smoothstep(0.95f, 1.45f, gTime.x), eh = em * (0.55f + 0.9f * saturate(0.5f + g.n0));
            e1 += lerp(float3(0.55f, 0.055f, 0.004f), float3(1.9f, 0.50f, 0.055f), smoothstep(0.18f, 0.62f, eh)) * (late1 * gP[1].w * 0.75f * smoothstep(0.07f, 0.55f, eh) * eh);
            const float char1 = 1.0f - 0.75f * late1 * smoothstep(0.06f, 0.35f, eh);
            const float glow = FxVolumeGlow(p, gTime.x);                         // 近くの火に、煙が内側から照らされる
            const float3 own = FxOwnLight(FxToWorld(p)) * (0.05f * sky);
            const float3 near = float3(1.0f, 0.27f, 0.035f) * (26.0f * glow * (1.0f - 0.88f * smoothstep(0.75f, 1.75f, gTime.x))) + float3(0.75f, 0.17f, 0.018f) * (em * (1.0f - late1));
            // 腕は、白く輝く火の玉の側から強く照らされる（向かう側が橙、裏と割れ目が暗い）
            float3 lit = 0.0f;
            [branch] if (gArm > 0.0f)
            {
                const float3 tc = gCore - p; const float dc = length(tc);
                const float  kf = exp(-4.5f * FxVolume(g.at + tc * (1.4f * r1 / max(dc, 1e-3f)), gTime.x).x) * crev, rr = dc * gArmR;
                lit = float3(1.0f, 0.36f, 0.075f) * (gArm * ArmAt(p, g.n) * kf * 9.0f / (0.35f + rr * rr) * (1.0f - 0.75f * smoothstep(0.12f, 0.45f, gTime.x)));
            }
            s1 = lerp(gColB.rgb, gColC.rgb, ash) * ((0.82f + 0.7f * g.n) * char1) * (lerp(skyDn * 0.15f, skyUp, sky) * (0.55f * gP[2].z * nightSky) + keyCol * (ky * 1.9f * (gSunDir.w > 0.5f ? 1.0f : 0.55f * nightSky)) + ((near + lit) * gLook.x + own) * gP[2].y);
        }
        if (!first)   // 区間の両端の平均で積む
        {
            const float w = g.dens / max(g.dens + d0, 1e-5f), al = 1.0f - exp(-0.5f * (g.dens + d0) * sig0 * (t - last));
            emit += (T * al) * lerp(e0, e1, w);
            scat += (T * al) * lerp(s0, s1, w);
            T *= 1.0f - al;
        }
        const bool leave = !first && g.dens < 0.002f && d0 < 0.002f;
        first = false; last = t; e0 = e1; s0 = s1; d0 = g.dens;
        if (leave) { inside = false; t += fine; continue; }
        t += max(clamp(0.40f / (max(g.dens, 0.02f) * gP[0].x) * gLook.w, fine * 0.30f, fine), rest);
    }
    const float A = saturate((1.0f - T) * (1.0f / 0.988f));
    return FxMix(emit, scat / max(A, 1e-3f), A);
}
