// FxBlastSpark.hlsl - 爆発から飛び出す、速くて細い火花の筋。空気に押し戻されながら弧を描き、床で 1 回跳ね、2 回目で止まって消える。
//   粒子の衝突（collision）は画面の深度を読むので、同じ時刻でも絵が変わる。こちらは時刻だけの式なので、いつ見ても同じ。床は原点の高さの平らな面とみなす。
//   自作。格子 [1,1], instances = 本数, blend add, resolution full。1 本は後ろの端から先端までの真っすぐな帯 1 枚
//   p0 = x 速さの最小 m/s, y 最大, z 空気の抵抗（1/秒）, w 重力 m/s2（正の数）
//   p1 = x 筋の長さ（秒。この間に進んだ分が 1 本になる）, y 太さ m（半分の幅）, z 出る場所の半径 m, w 出る高さ m
//   p2 = x 寿命の最小（秒）, y 最大, z 跳ね返り 0..1, w 向きの下限（度。0 = 真横まで）
//   p3 = x 向きの偏り 0..1（0 = 均等。1 = 数か所へ集まる）, y 出る場所の広がり m（火の玉の中のあちこちから出る）
//   colA.rgb = 出た時の色, colB.rgb = 冷めた色
#include "FxCommon.hlsli"

static float gK, gG;
float3 Fly(float3 p, float3 v, float t)
{
    const float e = (1.0f - exp(-gK * t)) / gK;
    return float3(p.x + v.x * e, p.y + (v.y + gG / gK) * e - gG * t / gK, p.z + v.z * e);
}
float3 Speed(float3 v, float t) { const float e = exp(-gK * t); return float3(v.x * e, (v.y + gG / gK) * e - gG / gK, v.z * e); }
float Land(float3 p, float3 v)   // 床に着く時刻（頂上より後で高さが 0 になる所を二分する）
{
    float lo = max(log(max(1.0f + v.y * gK / gG, 1e-3f)) / gK, 0.0f), hi = lo + 4.0f;
    [unroll] for (int j = 0; j < 16; ++j) { const float m = 0.5f * (lo + hi); if (Fly(p, v, m).y > 0.0f) lo = m; else hi = m; }
    return lo;
}
FxV2P VSMain(FxVIn i)
{
    const uint id = i.iid;
    gK = max(gP[0].z, 0.05f); gG = max(gP[0].w, 0.1f);
    const float life = lerp(gP[2].x, gP[2].y, FxRand(id, 1u)), t = gTime.x - 0.09f * FxRand(id, 2u) * FxRand(id, 20u);
    if (t <= 0.0f || t >= life) return FxCull();
    // 向きは 5 つの束に寄せる。束ごとに濃さ・高さが違い、間は空く
    const uint  grp = min(uint(5.0f * pow(FxRand(id, 11u), 1.5f)), 4u);
    const float a0 = (float(id) + FxRand(id, 3u)) * 2.39996f, ab = (float(grp) + 0.9f * FxRand(grp, 12u)) * (FX_TAU / 5.0f) * 2.0f + 1.1f * (FxRand(id, 13u) + FxRand(id, 14u) - 1.0f);
    const float a = FxRand(id, 15u) < gP[3].x ? ab : a0, sn = lerp(sin(radians(gP[2].w)), 1.0f, pow(FxRand(id, 4u), 1.35f)), cs = sqrt(saturate(1.0f - sn * sn));
    const float r = FxRand(id, 5u);
    const float3 dir = float3(cos(a) * cs, sn, sin(a) * cs);
    float3 v = dir * lerp(gP[0].x, gP[0].y, r * r), p = dir * (gP[1].z * FxRand(id, 6u)) + float3(FxRand(id, 16u) - 0.5f, 0.8f * FxRand(id, 17u), FxRand(id, 18u) - 0.5f) * gP[3].y + float3(0.0f, gP[1].w, 0.0f);
    const float slow = 1.0f + 0.25f * FxRand(id, 7u);
    gK *= slow;
    // 今いる区間（飛んでいる間 → 1 回跳ねた後）。筋の後ろの端は、区間の始まりより前へは戻らない
    float s = t, dim = 1.0f;
    const float t0 = Land(p, v);
    if (t > t0)
    {
        p = Fly(p, v, t0); p.y = 0.0f;
        v = Speed(v, t0) * float3(0.55f, -gP[2].z, 0.55f);
        s = t - t0; dim = 0.6f;
        if (v.y < 0.4f || s > Land(p, v)) return FxCull();
    }
    const float2 uv = FxGridUv(i.vid);
    const float head = s, tail = max(s - gP[1].x * lerp(0.35f, 1.5f, FxRand(id, 19u)), 0.0f), mid = 0.5f * (head + tail);
    const float3 qh = Fly(p, v, head), qt = Fly(p, v, tail);
    FxV2P o = FxEmit(lerp(qh, qt, uv.x) + float3(0.0f, 0.015f, 0.0f), normalize(qh - qt + Speed(v, mid) * 1e-4f), uv, id);
    const float px = FxPxWorld(o.viewZ), w = gP[1].y * gLook.w * lerp(0.45f, 2.3f, pow(FxRand(id, 8u), 3.0f)), ww = max(w, 1.55f * px);
    o.wpos += FxRibbonSide(o.wpos, o.nrm) * ((uv.y * 2.0f - 1.0f) * ww * 1.6f);
    o.pos = mul(float4(o.wpos, 1.0f), gViewProj);
    // カメラへ真っすぐ向かう（遠ざかる）火花は、画面では点になる。同じ中心から出た別の筋の上に必ず重なって数珠に見えるので、消しておく
    const float3 cam = gCamPos.w > 0.5f ? -gCamFwd.xyz : normalize(gCamPos.xyz - o.wpos);
    const float  end_on = smoothstep(0.28f, 0.55f, length(cross(o.nrm, cam)));
    const float age = t / life;
    o.a = float4(age, dim * end_on * saturate(w / ww) * (1.0f - age * age) * smoothstep(0.0f, 0.02f, t), 0.0f, 0.0f);   // 1 画素より細い分は明るさで返す
    return o;
}
float4 PSMain(FxV2P i) : SV_Target
{
    const float v = i.uv.y * 2.0f - 1.0f, u = i.uv.x;
    const float prof = FxBell(v * 1.6f * 1.09f), along = smoothstep(0.0f, 0.10f, u) * (1.0f - u) * (1.0f - u * 0.5f);   // 先が明るく、後ろへ細く消える
    return FxAdd(lerp(gColA.rgb, gColB.rgb, smoothstep(0.05f, 0.9f, i.a.x)) * (prof * prof * along * i.a.y * FxSoft(i)));
}
