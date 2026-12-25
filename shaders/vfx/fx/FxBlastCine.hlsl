// FxBlastCine.hlsl - 映画の水準の爆発（銃撃戦の榴弾・ロケット・手榴弾）。形も火も土も、焼いた計算（.uvol 版 2、tools/vfx_bake/volume/blast.py）をそのまま見せる。
//   読む場所を模様で曲げない（近くで液体のマーブル模様に見えるため）。後から足すのは、近くで見たときの縁の侵食と、火の細部（FxFireDetail.hlsli）だけ。光は FxVolumeLight.hlsli。
//   自作。格子 [1,1], blend alpha, resolution half, volume と light を書く
//   p0 = x 縁の始まり, y 縁の終わり（焼いた濃さ。light.edge とそろえる）, z 薄い所の濃さ 0..1, w 近くの細部の強さ 0..1
//   p1 = x 光り始める温度, y 白くなる温度, z 火の強さ, w 照り返しの強さ（1 = 見本の強さ）
//   p2 = x 空の強さ, y 主な光の強さ, z 芯と縁の明るさの差（負 = 薄い縁を明るく）, w 火が消える秒（この後は温度を読まない）
//   p3 = x, y 計算の中で火を急に冷やす時間（始まり・終わり。秒）, z その速さ 1/s（blast.py の out と同じ値。描くときに戻して、裂け目の火を長く残す。0 = 戻さない）, w 火が隣の煙を照らす強さ（0 = 無し）
//   p4 = x 火の大きなむら 0..1（熱さが一様な首で、細部の模様の繰り返しが横縞に見えるのを防ぐ。縦長の塊にする）, y 古い煙の縁の広さ（0 = 1.9 倍）, z 古さの進み方（0 = 1 倍。長い効果は 1 より小さく）
//   colA.rgb = 火の色の掛け算, colB.rgb = すすの地の色, colC.rgb = 土の地の色（床の素材に合わせる）
#include "FxFireDetail.hlsli"
#include "FxSmokeDetail.hlsli"

void     RvBounds(out float3 lo, out float3 hi) { FxVolumeBounds(lo, hi); }
float    RvSkip(float3 p) { return 0.0f; }
RvSample RvField(float3 p, float3 rd) { return (RvSample)0; }   // 進み方は下の PSMain
FxV2P    VSMain(FxVIn i) { return RvBoxVS(i); }

// 焼いた濃さ → 0..1。薄い霞は薄いまま残す（濃い塊と、ちぎれた縁の差）
// 1 秒より後は計算の煙がやわらかくなるので、縁の幅をせばめて塊の輪郭を残す
//   3 秒より古い煙は、逆に広げて柔らかくほどく（せばめたままだと、頭が破いた紙のように切れる）
float Age() { return gTime.x * (gP[4].z > 0.0f ? gP[4].z : 1.0f); }   // 古さを数える時計
float EdgeHi() { return lerp(gP[0].y, gP[0].x + lerp(0.60f, gP[4].y > 0.0f ? gP[4].y : 1.9f, smoothstep(2.6f, 5.2f, Age())) * (gP[0].y - gP[0].x), smoothstep(0.9f, 2.4f, Age())); }
float Shape(float s) { return smoothstep(gP[0].x, EdgeHi(), s) * lerp(gP[0].z, 1.0f, saturate(s)); }
float VlDensity(float3 p) { return Shape(FxVolumeNear(p)); }

float NightK() { return 1.0f / (1.0f + 4.0f * gSunDir.w * dot(gSunCol.rgb, 0.333f)); }   // 1 = 太陽の無い夜
// 計算の中で急に冷やした分を戻す倍率
float Rewarm()
{
    if (gP[3].z <= 0.0f) return 1.0f;
    const float night = 1.0f + 0.45f * NightK() * smoothstep(0.28f, 0.50f, gTime.x) * (1.0f - smoothstep(0.78f, 1.0f, gTime.x));   // 夜は火の表面を早めに広く見せる
    if (gTime.x <= gP[3].x) return night;
    const float w = max(gP[3].y - gP[3].x, 1e-3f), u = saturate((gTime.x - gP[3].x) / w);
    return night * min(exp(gP[3].z * (w * u * u * u * (1.0f - 0.5f * u) + max(gTime.x - gP[3].y, 0.0f))), 6.0f);
}
// 火のすぐ隣の煙が受ける橙の光。光の格子の fire（火のまわりをぼかした場）をそのまま使う。
//   VlFire は芯で 0 に落とすので、夜は火の隣まで真っ黒になる。こちらは芯にも残し、火に向いた面だけを明るくして形を見せる
//   block = FireBlock の値（0 より小さければ、向きを見ない）
float3 FireFill(VlLight l, float3 alb, float block)
{
    const float k = block < 0.0f ? 0.55f : 0.10f + 1.30f * exp(-1.6f * block);
    return (0.55f * alb + 0.085f) * float3(1.0f, 0.35f, 0.085f) * ((l.fire * l.fire / (l.fire + 0.35f) + 0.03f * l.fire) * k * gP[3].w * lerp(0.36f, 2.0f, NightK()));
}
// 光の格子の、火（grad.fire）と厚み（grad.prof）の傾き。火の照り返しと、暗い場面の下限の両方が使うので、1 回だけ読む
struct Slope { float3 fire, prof; };
float SlopeStep() { return 0.022f * max(gVlHi.x - gVlLo.x, max(gVlHi.y - gVlLo.y, gVlHi.z - gVlLo.z)); }
Slope ReadSlope(VlLight l, float3 p)
{
    const float  h = SlopeStep();
    const float4 x = VlRead(p + float3(h, 0, 0)), y = VlRead(p + float3(0, h, 0)), z = VlRead(p + float3(0, 0, h));
    Slope g; g.fire = float3(x.z, y.z, z.z) - l.fire; g.prof = float3(x.w, y.w, z.w) - l.profile;
    return g;
}
// 火のある方の煙の厚み。FireFill と FireNear の両方が使う
float FireBlock(float3 p, float3 slope)
{
    const float h = SlopeStep();
    return h * VlSigma() * VlDensity(p + slope * (rsqrt(max(dot(slope, slope), 1e-10f)) * 1.1f * h));
}
// VlFire と同じ式。厚みだけ、読んである値を使う
float FireNear(VlLight l, float block)
{
    const float f = l.fire * (1.0f - 0.94f * smoothstep(0.10f, 0.55f, l.profile));
    return f < 0.012f || block < 0.0f ? f : f * exp(-1.9f * block);
}
// 冷えかけの火と煙の間の、赤黒く燻る層。これが無いと、火が黒煙に貼った切り絵に見える
float3 Smoulder(float h) { return float3(0.045f, 0.0072f, 0.0014f) * (smoothstep(-0.26f, 0.02f, h) * (1.0f - smoothstep(0.02f, 0.30f, h))); }
// 暗い屋内に合わせて煙の色を大きく下げた場面（colorB の赤が 0.045 より下）だけの、下限の明るさ。まわりの光に比例し、こぶの上と手前が明るく、谷が暗い。縁は後ろの光を透かす
//   p5.x = 下限の倍率（0 = 1 倍）, p5.y = 縁の透けの倍率（0 = 1 倍）
float DarkK() { return 1.0f - smoothstep(0.020f, 0.045f, gColB.r); }
//   火の光が届く煙には足さない（足すと、橙の明暗に灰色の幕がかかる）。heat = Heat の値（-0.03 より上が光って見える）
float3 DarkFloor(VlLight l, float3 g, float3 toEye, float grain, float heat)
{
    const float unlit = (1.0f - smoothstep(-0.28f, -0.04f, heat)) / (1.0f + 45.0f * l.fire * l.fire);
    const float form = exp(-0.45f * l.tau);   // 谷と影の側は暗く
    // 光の来る側（太陽と窓。少し上と手前へ寄せる）の面を明るく暖かく、反対側を暗く。一様に足すと灰色の幕に見える
    const float  len = length(g), side = -dot(g, normalize(VlKeyDir() + float3(0.0f, 0.5f, 0.0f) + 0.35f * toEye)) / max(len, 1e-4f) * saturate(len / 0.025f), wrap = saturate(0.5f + 0.5f * side);
    const float3 warm = gSunCol.rgb / max(dot(gSunCol.rgb, float3(0.25f, 0.55f, 0.20f)), 1e-3f), sky = lerp(FxAmbient(float3(0, -1, 0)), FxAmbient(float3(0, 1, 0)), 0.65f),
                 env = lerp(dot(sky, float3(0.25f, 0.55f, 0.20f)).xxx, sky, 0.12f) * float3(1.06f, 1.0f, 0.93f) * lerp(1.0f, warm, gSunDir.w > 0.0f ? 0.55f * wrap : 0.0f);
    const float open = 1.0f - l.profile;
    const float early = lerp(1.9f, 1.0f, smoothstep(0.9f, 2.2f, gTime.x));   // 火が残る間は、画面が火に合わせて暗く写るので強める
    return env * (DarkK() * early * unlit) * (0.019f * (gP[5].x > 0.0f ? gP[5].x : 1.0f) * (0.18f + 2.1f * wrap * wrap) * (0.25f + 0.75f * form) * (0.55f + 0.9f * grain) * (1.0f - 0.45f * l.profile)
                         + 0.012f * (gP[5].y > 0.0f ? gP[5].y : 1.0f) * open * open);
}
// 熱さ 0 = 光り始め, 1 = 白。光の色と細部は FxFireDetail.hlsli。時間とともに冷やし、火が消える前に黒い裂け目を広げる
//   同時に熱い所と冷えた所の差を広げる: 裂け目は狭いまま、中の火は遠くからでも橙に見える
float Heat(float t)
{
    const float h = (t * Rewarm() - gP[1].x) / max(gP[1].y - gP[1].x, 1e-3f), k = saturate(gTime.x / max(0.6f * gP[2].w, 1e-3f));
    return (h - 0.22f) * lerp(1.0f, 1.45f, k) + 0.22f + lerp(0.08f, -0.18f, k)
         + 0.20f * NightK() * smoothstep(0.35f, 0.6f, gTime.x)   // 夜は裂け目を広く見せる（昼の絵は変えない）
         - 0.8f * smoothstep(0.86f * gP[2].w, gP[2].w, gTime.x);
}
// 一番明るい所: 出た瞬間だけ白く飛ばし、あとは色の残る明るさに
float Peak() { return gTime.x < 0.10f ? lerp(14.0f, 3.4f, smoothstep(0.02f, 0.10f, gTime.x)) : lerp(3.4f, 2.6f, smoothstep(0.10f, 0.50f, gTime.x)); }
// 太陽の弱い夜は、空の光を増やす（煙が真っ黒な影絵にならないように）
float SkyGain() { return gP[2].x * (1.0f + 8.0f / (1.0f + 4.0f * gSunDir.w * dot(gSunCol.rgb, 0.333f))); }

// 土の割合。直前の FxVolume の動きを使い回す（読み込みが 1 回減る）
float Soil(float3 p)
{
#ifdef FX_VOLUME2
    if (gVolScale.z < 0.5f) return 0.0f;
    const float f = gVolA[0].w;
    return lerp(FxBrick(3u, uint(gVolA[1].w), p + f * gFxVolD, gVolA[0].xyz, gVolA[1].xyz).x, FxBrick(3u, uint(gVolB[1].w), p - (1.0f - f) * gFxVolD, gVolB[0].xyz, gVolB[1].xyz).x, f);
#else
    return 0.0f;
#endif
}
// 近くで縁を崩す模様 0..1。折り返し（abs）を使わない: 折り返すと等高線のような閉じた線が出て、液体の模様に見える
float Grain(float3 q)
{
    const float n = 0.60f * RvNoise(q * 0.62f + 0.13f, 0.62f).g + 0.40f * RvNoise(q.yzx * 1.7f + 0.61f, 1.7f).r;
    const float late = smoothstep(1.0f, 2.0f, gTime.x);   // 後半は計算の塊がなまるので、50cm ほどの塊も足す
    [branch] if (late > 0.0f) return saturate((lerp(n, 0.55f * n + 0.45f * RvNoise(q.zxy * 0.27f + 0.37f, 0.27f).g, late) - 0.5f) * 2.6f + 0.5f);
    return saturate((n - 0.5f) * 2.4f + 0.5f);
}

static float3 gRise;   // 模様を煙と一緒に昇らせる
static float gNear, gClose;   // gNear = 火の抑え（1 = 3m より近い、0 = 6m より遠い）, gClose = 煙の粒（1.5m のとき 1。3m で使うと、大きな塊が毛羽立って平らに見える）
struct Gas { float edge, dens, temp, raw, grain; SdDetail sd; };
// 歩の両端の熱さと煤から、間の光をならして返す。熱さの変わり目は 1 歩より薄いので、端の光だけだと等高線が出る
float3 FireSpan(float h0, float h1, float s0, float s1, float dens, float peak)
{
    float3 c = 0.0f;
    [unroll] for (uint j = 0u; j < 4u; ++j) { const float u = (float(j) + 0.5f) * 0.25f; c += FdColor(FdThin(lerp(h0, h1, u), dens), peak) * (1.0f - lerp(s0, s1, u)); }
    c *= 0.25f;
    c.gb = max(c.gb, c.r * float2(0.20f, 0.045f));   // 冷えた火は赤でなく焦げた橙に（手本の #754531）。赤のままだと、明るい煙に重なって桃色に見える
    // 出た直後の塊はクリーム色（手本の #FAE8D7）。火の色の段のままだと黄色に寄る
    const float cream = 0.75f * (1.0f - smoothstep(0.12f, 0.26f, gTime.x)) * smoothstep(0.25f, 0.65f, c.g / max(c.r, 1e-3f));
    return lerp(c, c.r * float3(1.0f, 0.84f, 0.68f), cream);
}
Gas ReadGas(float3 p, float dist, float T, bool inside)
{
    Gas g;
    g.sd = (SdDetail)0; g.sd.h = 0.5f;
    const float2 v = FxVolume(p, gTime.x);
    g.raw  = v.x; g.temp = v.y; g.grain = 0.5f;
    g.dens = Shape(v.x);
    g.edge = v.x > gP[0].x ? g.dens : (v.x - gP[0].x) / max(EdgeHi() - gP[0].x, 1e-3f);
    // 高く飛んだ薄い切れ端は消す（まわりに煙が少ない = 格子の profile が低い）。塊の縁は残る
    const float wisp = smoothstep(0.15f, 0.25f, gTime.x) * (1.0f - smoothstep(1.2f, 2.0f, gTime.x)) * smoothstep(0.7f, 1.5f, p.y);
    [branch] if (wisp > 0.0f && g.dens > 0.0f && VlHasGrid())
    {
        const float keep = lerp(1.0f, smoothstep(0.02f, 0.11f, VlRead(p).w), wisp);
        g.dens *= keep; g.edge = min(g.edge, g.dens);
    }
    [branch] if (g.dens > 0.0f && T > 0.35f && gP[0].w > 0.0f && dist < 22.0f && VlHasGrid())
    {
        const float prof = VlRead(p).w;
        [branch] if (prof < 0.85f || dist < 5.0f)
        {
            g.grain = lerp(0.5f, Grain(p - gRise), smoothstep(0.35f, 0.65f, T));
            const float er = VlErosion(prof, g.grain, gP[0].w * lerp(1.0f, 0.75f, smoothstep(2.0f, 3.0f, Age())) * (1.0f - 0.85f * smoothstep(2.8f, 4.8f, Age())) * (1.0f - smoothstep(12.0f, 22.0f, dist)) * smoothstep(0.35f, 0.65f, T)) * lerp(0.15f, 1.0f, saturate(v.x * 2.2f));   // 薄い煙は弱く（強いままだと、薄まった煙がちぎれて早く消える）
            g.edge -= er; g.dens = saturate(g.dens - er);
        }
    }
    // 近く: 冷えた煙と土の表面を、流れに乗る 8〜1.5cm の粒で削り、縁を締め、遮りを濃くする。火の所は FxFireDetail に任せる。表面を探す間は使わない
    [branch] if (inside && gClose > 0.0f && T > 0.22f && g.dens > 0.0f)
    {
        const float cool = 1.0f - smoothstep(-0.45f, 0.0f, Heat(g.temp));
        const float str = 0.75f * gClose * smoothstep(0.22f, 0.48f, T) * (0.55f + 0.45f * g.grain) * smoothstep(0.10f, 0.45f, gTime.x) * cool;
        [branch] if (str > 0.02f)
        {
            const float old = smoothstep(1.8f, 4.5f, Age());
            g.sd = SdRead(p, 0.35f * FxVolumeFlow(p, gTime.x), 1.0f - saturate(1.6f * v.x), dist, str);
            const float c = SdCarve(g.dens, g.sd, 0.62f, old);
            g.dens = lerp(c, smoothstep(0.03f, 0.30f, c) * lerp(0.55f, 1.0f, c), str * (1.0f - 0.6f * old)) * (1.0f + 1.6f * str * (1.0f - old));
        }
    }
    return g;
}

float Seen(float T) { return max(T - 0.03f, 0.0f) * (1.0f / 0.97f); }
float4 PSMain(FxV2P i) : SV_Target
{
    const bool   ortho = gCamPos.w > 0.5f;
    const float3 ro = ortho ? i.wpos : gCamPos.xyz, rd = ortho ? gCamFwd.xyz : normalize(i.wpos - gCamPos.xyz);
    const float3 lro = FxToLocal(ro), lrd = FxDirToLocal(rd);
    const float  scale = max(gLook.w, 1e-4f), invScale = 1.0f / scale;
    float3 lo, hi;
    FxVolumeBounds(lo, hi);
    const float4 size = FxVolumeSize();
    const float  ext = max(size.x, max(size.y, size.z));
    const float3 sgn = float3(lrd.x < 0.0f ? -1.0f : 1.0f, lrd.y < 0.0f ? -1.0f : 1.0f, lrd.z < 0.0f ? -1.0f : 1.0f);
    const float3 inv = sgn / max(abs(lrd), 1e-6f), a = (lo - lro) * inv, b = (hi - lro) * inv, tn = min(a, b), tf = max(a, b);
    float t = max(max(tn.x, max(tn.y, tn.z)), ortho ? 0.0f : 0.02f);
    const float zScene = FxSceneZ(i.pos.xy) - (ortho ? i.viewZ : 0.0f);
    const float t1 = min(min(tf.x, min(tf.y, tf.z)), zScene / max(dot(rd, gCamFwd.xyz), 1e-3f));
    if (t >= t1) return 0.0f;

    const uint  kSteps = FxSteps(112u);
    // 1 歩 = 焼いた格子の約 1.3 マス（256 立方で 5cm ほど）。遠くは 1 画素の大きさに合わせて粗く
    const float cell = ext / max(float(gVolRes.x), 32.0f) * scale;
    const float3 mid = 0.5f * (lo + hi);
    const float dRef = max(t, (ortho ? 6.0f : length(float3(mid.x, lo.y + 0.2f * (hi.y - lo.y), mid.z) - lro) * scale - 0.24f * ext * scale));   // 煙の濃い所までの、おおよその距離
    const float away = gQual.y > 1.01f ? 0.0f : smoothstep(2.0f, 5.5f, dRef);   // 遠いほど歩幅を広げる（細かい所は画素に入らない）
    const float fine = gQual.x * max(cell * 1.3f, 1.5f * FxPxWorld(dRef * dot(rd, gCamFwd.xyz))) * 1.1f * lerp(1.0f, 1.95f, away) * lerp(1.0f, 1.35f, smoothstep(0.6f, 1.05f, gTime.x / max(gP[2].w, 0.1f))) * lerp(1.0f, 1.3f, max(smoothstep(2.2f, 3.4f, gTime.x), 0.6f * smoothstep(2.1f, 3.2f, gTime.x / max(gP[2].w, 0.1f))));
    // カメラが煙の中か、すぐ前にあるとき: 画面いっぱいが目の前の煙になり、細かい粒は見えない。歩幅を広げ、奥ほどさらに広げる
    const float deep = gQual.y > 1.01f ? 0.0f : 1.0f - smoothstep(0.35f, 1.3f, dRef), grow = gQual.y > 1.01f ? 0.0f : 0.16f * (1.0f - away);
    const float stride = lerp(1.0f, 1.35f, deep), hotStep = lerp(1.0f, 0.42f, smoothstep(2.0f, 3.5f, dRef));
    float tIn = 1e9f;   // 最初に煙に入った所
    gRvPix = max(FxPxWorld(dRef * dot(rd, gCamFwd.xyz)), 0.22f * fine) * invScale;   // 歩幅で拾えない細かさはならす（火の表面に等高線のような筋を出さない）
    gNear = smoothstep(6.0f, 3.2f, dRef); gClose = smoothstep(3.2f, 2.0f, dRef);
    gRise = float3(0.35f * max(gTime.x - 0.8f, 0.0f), 0.9f * gTime.x / (1.0f + 0.5f * gTime.x), 0.0f);

    const float sig = VlSigma() * invScale, cosKey = dot(normalize(lrd), VlKeyDir());
    float  T = 1.0f, last = t, far = t, d0 = 0.0f, eLast = 0.0f, eFar = 0.0f;
    float3 emit = 0.0f, scat = 0.0f, s0 = 0.0f;
    float  h0 = -1.0f, k0 = 0.0f;   // 前の点の熱さと煤
    const float skyGain = SkyGain(), embers = gOwnPos[0].w > 0.0f ? smoothstep(0.85f, 1.25f, gTime.x / max(gP[2].w, 0.1f)) * lerp(0.20f, 2.3f, 1.0f / (1.0f + 4.0f * gSunDir.w * dot(gSunCol.rgb, 0.333f))) : 0.0f;   // 残り火が煙の根元を照らす分
    const bool hot = gTime.x < gP[2].w;   // 火が消えた後は温度を読まない
    // 火が消えた煤は、空気と混ざって灰色に寄る。黒のままだと、塊の濃淡も縁の透けも見えない一枚の影になる
    const float soot = lerp(1.0f, 1.55f, smoothstep(0.9f, 2.4f, gTime.x)), sheer = smoothstep(1.0f, 2.4f, gTime.x);
    uint   halve = 0u;
    bool   inside = false, first = false;
    t += fine * 0.85f;
    [loop] for (uint k = 0u; k < kSteps; ++k)
    {
        if (t >= t1 || T < 0.03f) break;
        // 歩数が足りなくなりそうなときだけ広げる。いつも効かせると、奥の柱の有無や歩数の 1 の違いで歩幅が変わり、火の中に等高線と縦の線が出る
        const float  rest = (t1 - t) / float(kSteps - k) * 0.5f * smoothstep(0.5f, 0.9f, float(k) / float(kSteps));
        const float3 p = lro + lrd * t;
        [branch] if (!inside && halve == 0u && VlEmpty(p)) { last = t; eLast = 0.0f; t += max(3.0f * fine * stride, rest); continue; }
        gFxVolTemp = hot && (inside || halve == 1u);
        Gas g = ReadGas(p, t, T, inside);
        if (!inside)   // 表面を探す。当たったら二分し、最後は 0 で切る前の濃さの比で決める（等高線を出さない）
        {
            const bool hit = g.dens > 0.02f;
            if (halve == 0u)
            {
                if (!hit) { last = t; eLast = g.edge; t += max(fine * stride * (g.raw < 0.004f ? 1.2f : lerp(0.55f, 0.75f, away)), rest); continue; }
                far = t; eFar = g.edge; halve = 4u;
            }
            else if (hit) { far = t; eFar = g.edge; } else { last = t; eLast = g.edge; }
            if (--halve > 0u)
            {
                t = halve == 1u ? lerp(last, far, eFar > 0.02f && eLast < 0.02f ? saturate((0.02f - eLast) / (eFar - eLast)) : 1.0f) : 0.5f * (last + far);
                continue;
            }
            inside = true; first = true; tIn = min(tIn, t);
        }
        float3 s1 = 0.0f; float h1 = -1.0f, k1 = 0.0f;
        if (g.dens > 0.002f)
        {
            // 奥ほど計算を省く。T の境目で急に切り替えると、等高線のような段が見えるので、混ぜながら移る
            const bool  deep = T < lerp(0.32f, 0.45f, away) && gQual.y <= 1.01f;
            const float near = gQual.y > 1.01f ? 1.0f : smoothstep(lerp(0.36f, 0.45f, away), lerp(0.62f, 0.70f, away), T);
            const VlLight L = VlLightAt(p, deep);
            const float soil = Soil(p);
            const float3 alb = VlAlbedo(gColB.rgb * soot, gColC.rgb, soil) * (1.0f + gP[2].z * (L.profile - 0.5f));
            float block = -1.0f;
            const bool lit = near > 0.0f && L.fire > 0.004f, dark = gColB.r < 0.045f;
            Slope grad = (Slope)0;
            [branch] if ((lit || dark) && VlHasGrid()) grad = ReadSlope(L, p);
            [branch] if (lit && VlHasGrid()) block = FireBlock(p, grad.fire);
            const float  fire = lerp(0.4f * L.fire * (1.0f - L.profile), near > 0.0f ? FireNear(L, block) : 0.0f, near);
            float h = Heat(g.temp);
            float big = 0.0f;
            [branch] if (hot && gP[4].x > 0.0f && h > -0.6f)
            {
                const float roll = smoothstep(0.45f, 0.95f, gTime.x);   // 初めは縦に長い舌、あとは転がる丸いこぶ（縦長のままだと、火が幕のように垂れて見える）
                const float3 q = float3(0.8f * p.x + 0.6f * p.z, lerp(0.42f, 0.85f, roll) * (p.y - 2.2f * gTime.x), 0.8f * p.z - 0.6f * p.x) * lerp(0.37f, 0.23f, roll);
                big = clamp(2.6f * (0.55f * RvNoise(q, 0.37f).g + 0.45f * RvNoise(q.zxy * float3(0.43f, 0.51f, 0.43f) + 0.31f, 0.17f).g - 0.5f), -1.0f, 1.0f);   // 大きさの違う 2 段（1 段だけだと、遠くで豹柄に見える）
                h += gP[4].x * lerp(0.42f, 0.62f, roll) * big * smoothstep(0.45f, 0.9f, gTime.x);
            }
            // 近くでは白く飛んだ所を抑え、細かい上下と煤の筋が見えるようにする
            const float hs = 0.42f + 0.34f * (1.0f - exp(-max(h - 0.42f, 0.0f) / 0.34f));
            h = lerp(h, min(h, hs), gNear * smoothstep(0.20f, 0.40f, gTime.x));
            [branch] if (hot && h > -0.45f)
            {
                const FdFire f = FdDetail(p, h, big, 0.0f, t + 12.0f * (1.0f - near));
                const float skin = lerp(0.2f * gNear, 1.0f, gClose) * smoothstep(0.20f, 0.40f, gTime.x);   // 1.5m では火を少し濃くして表面として見せる（薄いと、奥まで重なった光が細部をならして、のっぺりする。濃くしすぎると等高線が出る）
                h1 = h + (f.heat - h) * (1.0f + 0.8f * skin); k1 = f.soot;
                g.dens *= f.dens * lerp(1.0f, 1.6f, skin * smoothstep(0.05f, 0.35f, h));
            }
            const float3 own = embers > 0.0f ? FxOwnLight(FxToWorld(p)) * (embers * 0.16f * (1.0f - 0.7f * L.profile)) : 0.0f;   // VlOwn は夜の煙で 1ms 増え、根元まで暗くなるので使わない
            const float crev = lerp(1.0f, 0.45f + 1.1f * g.grain, 1.0f - smoothstep(5.0f, 9.0f, t));   // 模様の谷は暗く
            s1 = alb * crev * (SdCrevice(g.sd) * (own + VlSky(L) * (skyGain * (1.0f + 0.12f * sheer))) + VlKeyColor(p) * (gP[2].y * (VlSun(L, cosKey, alb) * SdRelief(p, g.sd, VlKeyDir(), 1.4f) + VlInner(L) * alb / FX_PI + sheer * 0.045f * (1.0f - L.profile) * exp(-0.35f * L.tau))) + FdBounce(fire, alb) * (22.0f * gP[1].w * gLook.x))
               + (gP[3].w > 0.0f && L.fire > 0.0f ? FireFill(L, alb, block) * lerp(1.0f, crev, 0.6f) * SdCrevice(g.sd) * Rewarm() : 0.0f);
            [branch] if (hot && h > -0.26f) s1 += Smoulder(h) * (gP[1].z * gLook.x * (0.4f + 0.6f * g.grain));
            [branch] if (dark) s1 += DarkFloor(L, grad.prof, -lrd, g.grain, hot ? h : -1.0f);
        }
        if (!first)
        {
            const float w = g.dens / max(g.dens + d0, 1e-5f), T1 = T * exp(-0.5f * (g.dens + d0) * sig * (t - last));
            const float seen = Seen(T) - Seen(T1);   // 打ち切る所で寄与がちょうど 0 になる重み。倍率で埋めると、歩数の変わり目が等高線になる
            [branch] if (hot && max(h0, h1) > -0.03f)
                emit += (seen * gP[1].z * saturate(0.25f + 1.5f * (g.dens + d0))) * gColA.rgb * FireSpan(h0 < -0.9f ? h1 : h0, h1 < -0.9f ? h0 : h1, k0, k1, 0.5f * (g.dens + d0), Peak()) * lerp(1.0f, FdThrough(T), 0.5f);   // 薄い縁は光らせない（青空に重なると桃色に見える）
            scat += seen * lerp(s0, s1, w);
            T = T1;
        }
        const bool  leave = !first && g.dens < 0.002f && d0 < 0.002f;
        const float lead = first ? FxFirstStep() : 1.0f;
        first = false; last = t; h0 = h1; k0 = k1; s0 = s1; d0 = g.dens;
        if (leave) { inside = false; t += fine; continue; }
        // 遠くから見る火は細かく進む（歩幅が粗いと、丸い火の塊に等高線のような輪が出る）
        const float wide = (h1 > -0.35f ? hotStep : 1.0f) * stride * (1.0f + grow * max(t - tIn - 0.5f, 0.0f));
        t += max(clamp(FxStride(lerp(0.88f, 1.05f, away)) * stride / (max(g.dens, 0.02f) * sig), fine * 0.28f * stride, fine * wide), rest) * (lead * lerp(1.8f, 1.0f, smoothstep(0.12f, 0.45f, T)));
    }
    emit *= lerp(1.0f, 1.0f + (3.2f - 1.5f * gNear) * NightK(), smoothstep(0.35f, 0.55f, gTime.x));   // 夜は、裂け目の火が遠くからも橙に見えるように
    const float A = 1.0f - Seen(T);
    return FxMix(emit, scat / max(A, 1e-3f), A);
}
