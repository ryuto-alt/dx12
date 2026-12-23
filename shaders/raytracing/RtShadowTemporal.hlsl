// RtShadowTemporal.hlsl — RT 影デノイザ 2/3: 時間蓄積（速度で再投影した履歴 + 2 次モーメント）
//
// 入力  t5 = 今フレームのトレース（RG16F: x=可視率, y=遮蔽物までの距離）
//       t7 = 履歴（RGBA16F: x=可視率の平均, y=2 次モーメント, z=履歴の長さ n, w=ビュー Z）
//       t8 = 速度（TAA と同じ。現 UV - 前 UV。ビューポートローカル UV）
// 出力  RGBA16F（履歴と同じ並び）。空間フィルタ(RtShadowSpatial)の入力であり、次フレームの履歴でもある。
//
// 方針（SVGF の時間蓄積を 1 チャンネルに絞ったもの）:
//   ・履歴は 4 近傍の双線形。1 点ごとに「ビュー Z の相対差 5% 以内・画面内・n>0」を確かめ、
//     通った点だけで重みを正規化する（縁で履歴が混ざらない）。1 点も通らなければ n=0 から。
//   ・n = min(n_hist + 1, 上限)、α = lerp(0.05, 1, sqrt(max(8-n,0)/8))（FFX と同じ。最小 0.05）。平均とモーメントを同じ α で更新。
//   ・2 次モーメントは空間フィルタが分散（輝度重み）を作るのに使う。
//   ・★履歴は今フレームの近傍の平均 μ・標準偏差 σ の箱 [μ-0.5σ, μ+0.5σ] へクランプし、外れた分だけ n を縮める。
//     AMD FidelityFX Shadow Denoiser（ffx_denoiser_shadows_tileclassification.h）の式。ただし履歴が今フレームの値 cur と
//     ほぼ一致する画素（|履歴 - cur| < 0.1）だけ、箱を cur まで広げる（FU-E-23。細い影で n が毎フレーム 0 に縮むのを防ぐ）。
//     クランプが無いと、歩くと前のフレームの影の位置が 32 フレーム残り、影の縁が遅れてついてくる
//     （AssetBench・5 m/s で地面の影の縁の 2.3% の画素が停止後と 20/255 以上ずれていた、2026-10-17）。
//     近傍は FFX の 17×17（半径 8・重み exp(-3i²/81)）を 2 画素おきの 9×9 点で近似する（読み込み 289 → 81）。
//   ・★RT_SHADOW_V2（RtShadowTemporalV2_PS.cso）: 1 画素より細い影では、箱を中心の近く（±2 画素）の最小〜最大まで広げる。
//     カメラのジッタで影に入ったり出たりする画素は、平均（= 画素が影に入る割合）が正しい答えだが、上の箱は近傍がほぼ日向なので
//     割合を日向へ引き戻し、毎フレーム影に入る画素だけが真っ黒に残る（遠くの柱の細い影が破線になる）。
//     広げるのは半影が 1 画素に満たず、画面で動いていない画素だけ。影のほうが動いた跡は、混ぜ率の最小を 0.12 に上げて消す
//     （0.05 のままだと、止めて約 10 フレーム後の残りが V1 の箱より 0.1〜0.3 ポイント多い。0.12 で 0.02 ポイント）。
//     ジッタが無いとき（gFrameJitter = 0。TAA / DLSS なし、決定論の撮影）は V1 と同じ計算。
//   ・速度は 3×3 で最も手前の画素のものを使う（FFX の GetClosestVelocity。物の縁で背景の速度を拾わない）。
#include "RtCommon.hlsli"

Texture2D<float2> gShTrace : register(t5);   // 今フレームのトレース
Texture2D<float4> gShHist  : register(t7);   // 履歴
Texture2D<float2> gShVel   : register(t8);   // 速度

#ifdef RT_SHADOW_V2
// 影の境目が画面で 1 画素に満たない度合い（1 = 満たない、0 = 半影が広い）。t = 遮蔽物までの距離。
// 浅い角度の床では半影も |N・V| 倍に潰れるので、画面で縮む向きの幅で見る。
float RtShadowThin(float t, float viewZ, float3 N, float3 P)
{
    const float pxWorld = (gShPixelAngle >= 0.0) ? gShPixelAngle * max(viewZ, 1e-3) : -gShPixelAngle;
    const float widthPx = 2.0 * t * gSunTan / max(pxWorld, 1e-6) * abs(dot(N, normalize(gCameraPos - P)));
    return 1.0 - smoothstep(0.75, 1.5, widthPx);
}
#endif

float4 PSMain(FSQuadVSOut i) : SV_TARGET
{
    const int2   ip = int2(i.pos.xy);
    const float  d  = gDepth.Load(int3(ip, 0));
    if (!RtInsideViewport(i.pos.xy) || d >= 1.0) return float4(1.0, 1.0, 0.0, 0.0);

    const float  cur   = gShTrace.Load(int3(ip, 0)).x;
    const float  viewZ = RtViewZFromDepth(i.pos.xy, d);

    // ---- 今フレームの近傍の平均と分散（クランプの箱）----
    const int2 vpLo = int2(gViewport.xy);
    const int2 vpHi = int2(gViewport.xy + gViewport.zw) - 1;
    float nbM1 = 0.0, nbM2 = 0.0, nbW = 0.0;
    [unroll]
    for (int ky = -4; ky <= 4; ++ky)
    {
        [unroll]
        for (int kx = -4; kx <= 4; ++kx)
        {
            const int2  tp = clamp(ip + int2(kx, ky) * 2, vpLo, vpHi);
            const float w  = exp(-3.0 * float(kx * kx + ky * ky) * 4.0 / 81.0);
            const float v  = gShTrace.Load(int3(tp, 0)).x;
            nbM1 += v * w; nbM2 += v * v * w; nbW += w;
        }
    }
    const float nbMean = nbM1 / nbW;
    const float nbSd   = sqrt(max(nbM2 / nbW - nbMean * nbMean, 0.0));

    float histMean = 0.0, histMom = 0.0, histN = 0.0;
#ifdef RT_SHADOW_V2
    float thin = 0.0, movePx = 0.0;   // 1 画素より細い影の度合い（下）と、この画素の動き(px)
#endif
    if (gShHistValid > 0.5)
    {
        // 3×3 で最も手前（標準 Z なので深度が最小）の画素の速度。
        int2 cp = ip; float cd = d;
        [unroll]
        for (int vy = -1; vy <= 1; ++vy)
        {
            [unroll]
            for (int vx = -1; vx <= 1; ++vx)
            {
                const int2  tp = clamp(ip + int2(vx, vy), vpLo, vpHi);
                const float td = gDepth.Load(int3(tp, 0));
                if (td < cd) { cd = td; cp = tp; }
            }
        }
        const float2 vel   = gShVel.Load(int3(cp, 0));
#ifdef RT_SHADOW_V2
        movePx = length(vel * gViewport.zw);
#endif
        const float2 uv    = (i.pos.xy - gViewport.xy) / max(gViewport.zw, 1e-6);
        const float2 puv   = uv - vel;
        // 前フレームのピクセル座標（中心が +0.5）。双線形の基準は 0.5 を引いた連続座標。
        const float2 ppx   = puv * gViewport.zw + gViewport.xy;
        const float2 base  = ppx - 0.5;
        const int2   b0    = int2(floor(base));
        const float2 fr    = base - float2(b0);
        const int2   hi    = int2(gViewport.xy + gViewport.zw) - 1;
        const int2   lo    = int2(gViewport.xy);

        float4 acc = 0.0;
        float  wsum = 0.0;
        [unroll]
        for (int k = 0; k < 4; ++k)
        {
            const int2 o  = int2(k & 1, k >> 1);
            const int2 tp = b0 + o;
            if (any(tp < lo) || any(tp > hi)) continue;                     // 画面外
            const float4 h = gShHist.Load(int3(tp, 0));
            if (h.z < 0.5) continue;                                        // 履歴なし
            if (abs(h.w - viewZ) > 0.05 * abs(viewZ)) continue;             // ビュー Z の相対差 5% 超
            const float w = (o.x ? fr.x : 1.0 - fr.x) * (o.y ? fr.y : 1.0 - fr.y);
            acc  += h * w;
            wsum += w;
        }
        if (wsum > 1e-4)
        {
            acc /= wsum;
            histMean = acc.x; histMom = acc.y; histN = acc.z;
        }
    }

    // ---- 履歴のクランプと n の減衰（FFX 由来: 箱は ±0.5σ（履歴が cur と一致するときだけ cur まで広げる）、減衰は exp(-t²/20)）----
    if (histN > 0.0)
    {
        // ★FU-E-23: 履歴が今フレームの値 cur とほぼ一致するときだけ、箱を cur まで広げる。
        //   広げないと、細い影（遠くの柱の影は 1〜3 画素幅）の画素では近傍がほぼ日向（μ≈0.95・σ 小）なので、
        //   履歴が影（0）のまま正しくても箱の外になり、n が毎フレーム 0 へ縮む → 空間フィルタの輝度重みが効かず
        //   （lumTrust = 0）、日向の隣画素に混ぜられて影が消える（LS-A の 15m / 30m / 60m の柱で捕捉 0.15 / 0.07 / 0）。
        //   cur は 1 spp で半影ではほぼ 0/1 の二値なので、常に広げると影の縁の遅れ（上の AssetBench の件）が戻る。
        //   そのため履歴が cur と一致するときに限る。履歴が cur と食い違う（影が動いた）画素は従来どおり箱で捨てる。
        const bool  agree   = abs(histMean - cur) < 0.1;
#ifdef RT_SHADOW_V2
        float boxLo = agree ? min(nbMean - 0.5 * nbSd, cur) : (nbMean - 0.5 * nbSd);
        float boxHi = agree ? max(nbMean + 0.5 * nbSd, cur) : (nbMean + 0.5 * nbSd);
        // カメラや面が動いている間は広げない（再投影でぼけた影の縁が、箱に守られて残る）。
        const float still = saturate(1.0 - 8.0 * movePx);
        if (gFrameJitter != 0.0 && gGBufferValid > 0.5 && still > 0.0)
        {
            float lo = 1.0, hi = 0.0, tMin = 3.0e38;
            [unroll]
            for (int ny = -2; ny <= 2; ++ny)
            {
                [unroll]
                for (int nx = -2; nx <= 2; ++nx)
                {
                    if (max(abs(nx), abs(ny)) == 2 && ((nx | ny) & 1)) continue;   // 3×3 と、その外側の 8 点
                    const float2 v = gShTrace.Load(int3(clamp(ip + int2(nx, ny), vpLo, vpHi), 0));
                    lo = min(lo, v.x); hi = max(hi, v.x);
                    if (v.y > 0.0) tMin = min(tMin, v.y);   // 遮蔽されたレイだけ（V2 のトレースは遮蔽なしが 0）
                }
            }
            if (tMin < 1.0e38)
            {
                thin = still * RtShadowThin(tMin, viewZ, RtOctDecode(gGBuffer.Load(int3(ip, 0)).xy), RtWorldFromDepth(i.pos.xy, d));
                boxLo = lerp(boxLo, min(boxLo, lo), thin);
                boxHi = lerp(boxHi, max(boxHi, hi), thin);
            }
        }
#else
        const float boxLo   = agree ? min(nbMean - 0.5 * nbSd, cur) : (nbMean - 0.5 * nbSd);
        const float boxHi   = agree ? max(nbMean + 0.5 * nbSd, cur) : (nbMean + 0.5 * nbSd);
#endif
        const float boxMid  = 0.5 * (boxLo + boxHi);
        const float boxHalf = 0.5 * (boxHi - boxLo);
        const float t = (histMean - boxMid) / max(boxHalf, 0.001);
        histN   *= exp(-t * t / 20.0);
        const float clamped = clamp(histMean, boxLo, boxHi);
        // 2 次モーメントは平均を動かした分だけ平行移動する（分散は保つ）。
        histMom  = max(histMom + clamped * clamped - histMean * histMean, 0.0);
        histMean = clamped;
    }

    const float n     = min(histN + 1.0, max(gShMaxN, 1.0));
    // 混ぜ率は FFX の lerp(0.05, 1, sqrt(max(8-n,0)/8))（履歴が短いほど今を信じる、最小 0.05）。
    // 2 次モーメントも同じ率で積む（平均と率が違うと mom - mean² が分散にならない）。
#ifdef RT_SHADOW_V2
    // 細い影では箱が遅れを捨ててくれないので、混ぜ率の最小を上げて、影が動いた跡を早く消す。
    const float a     = max(lerp(0.05, 1.0, sqrt(max(8.0 - n, 0.0) / 8.0)), 0.12 * thin);
#else
    const float a     = lerp(0.05, 1.0, sqrt(max(8.0 - n, 0.0) / 8.0));
#endif
    const float mean  = lerp(histMean, cur, a);
    const float mom   = lerp(histMom, cur * cur, a);
    return float4(mean, mom, n, viewZ);
}
