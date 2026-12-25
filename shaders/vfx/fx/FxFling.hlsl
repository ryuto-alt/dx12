// FxFling.hlsl - 刃や当たりから、力の向きへ飛ぶ物。細く伸びる火の筋（点・短い・長い・折れるの 4 通りが混ざる）か、回りながら飛ぶとがった破片。時刻だけで位置が決まる。混ぜは alpha。
//   自作。格子 1 x 1 x 個数
//   p0 = 出方（0 = 点から円錐, 1 = 斬撃の弧, 2 = 床の線から両側へ跳ねるしぶき）, 速さ 最小 m/秒, 最大 m/秒, 大きさ m（筋は太さの半分, 破片は長さの半分）
//   p1 = 寿命 最小 秒, 最大 秒, 出終わるまでの秒（弧では使わない。線では走り切る秒）, 重力 m/秒^2（ワールドの下）
//   p2 = 空気の抵抗（1/秒）, 筋の尾の長さ 秒, 散り 0..1, 床の高さ m（レイヤーの原点から。-99 = なし）
//   p3 = 円錐: 向き xyz, 開き（度） / 弧: 半径 m, 幅 m, 始まりの角度, 振る角度   p4 = 弧: 振り切る秒, 前後のつぶれ, 反り上がり m, 刃の向きの割合 0..1
//   p3 = 線: 始まりの z m, 終わりの z m, 中心からの幅 m, 外への倒れ 0..1   p4 = 線: 走ったあと跳ね続ける秒, 混ぜた破片の大きさの倍率, 破片に掛かる重力の割合（小さいと浮く）, 0
//   p5 = 形（0 = 筋, 1 = 薄い破片, 2 = 角ばった石の塊, 3 = 氷のかけら: 光が中を抜けるので、裏向きの面も暗く沈まない）, 赤熱の残る割合 0..1, 出る場所の散り m, 筋に混ぜる破片の割合 0..1（出方 2 だけ）
//   colorA = 主な色, colorB = 冷えた色（破片では地の色）, colorC = 生まれたときの芯
#include "FxMagic.hlsli"

float3 Ball(uint id, uint salt)
{
    const float z = FxRand(id, salt) * 2.0f - 1.0f, a = FxRand(id, salt + 1u) * FX_TAU, r = sqrt(saturate(1.0f - z * z));
    return float3(r * cos(a), z, r * sin(a));
}
bool Chunk(uint id) { return gP[5].x > 1.5f || (gP[0].x > 1.5f && FxRand(id, 30u) < gP[5].w); }
float3 Path(float3 p, float3 v, float t, float floorY, float g)
{
    const float k = max(gP[2].x, 0.01f), e = (1.0f - exp(-k * t)) / k;
    float3 q = p + v * e; q.y -= g * (t - e) / k;
    if (q.y < floorY) q.y = floorY + min((floorY - q.y) * 0.32f, 0.16f) * exp(-t * 1.6f);
    return q;
}
FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid); const uint id = i.iid;
    const float r0 = FxRand(id, 1u), r1 = FxRand(id, 2u), r2 = FxRand(id, 3u);
    const float sp = lerp(gP[0].y, gP[0].z, r2 * r2);
    const float3 b = Ball(id, 4u);
    float3 p, dir; float t0;
    if (gP[0].x > 1.5f)
    {
        const float sg = r1 > 0.5f ? 1.0f : -1.0f, late = FxRand(id, 7u);
        p = float3(sg * gP[3].z * (0.5f + r2), gP[2].w + 0.01f, lerp(gP[3].x, gP[3].y, r0));
        dir = normalize(float3(sg * gP[3].w * (0.4f + 1.2f * FxRand(id, 8u)), 1.0f, 0.35f) + b * gP[2].z);
        t0 = r0 * gP[1].z + late * late * gP[4].x;
    }
    else if (gP[0].x > 0.5f)
    {
        const float s = 0.06f + 0.93f * pow(r0, 0.75f), a = radians(gP[3].z + gP[3].w * s), rad = gP[3].x - gP[3].y * 0.35f * r1 * r1;
        const float3 n = float3(cos(a), 0, sin(a)), tg = float3(-sin(a), 0, cos(a)) * sign(gP[3].w);
        t0 = MgPassed(s, gP[4].x);
        p = float3(n.x * rad, (s - 0.5f) * gP[4].z, n.z * rad * gP[4].y);
        dir = normalize(tg * gP[4].w + n * (1.0f - gP[4].w)) + b * gP[2].z;
    }
    else
    {
        const float3 ax = normalize(gP[3].xyz + 1e-5f), up = abs(ax.y) > 0.9f ? float3(1, 0, 0) : float3(0, 1, 0), sx = normalize(cross(up, ax)), sy = cross(ax, sx);
        const float th = radians(gP[3].w) * sqrt(r1), ph = FxRand(id, 7u) * FX_TAU;
        dir = ax * cos(th) + (sx * cos(ph) + sy * sin(ph)) * sin(th) + b * gP[2].z * 0.3f;
        t0 = r0 * gP[1].z; p = b * gP[5].z;
    }
    const float life = lerp(gP[1].x, gP[1].y, FxRand(id, 10u)), age = gTime.x - t0, x = age / life;
    if (age < 0.0f || x >= 1.0f) return FxCull();
    const float3 wp = FxToWorld(p), wv = FxDirToWorld(dir * sp);
    const float fl = gP[2].w < -90.0f ? -1e6f : FxToWorld(0.0f).y + gP[2].w;
    const bool ck = Chunk(id); const bool mix_ = gP[0].x > 1.5f; const float g = gP[1].w * (ck && mix_ ? gP[4].z : 1.0f);
    const float3 A = Path(wp, wv, age, fl, g), B = Path(wp, wv, max(age - gP[2].y * (r1 < 0.28f ? 0.16f : r1 < 0.55f ? 0.65f : 1.35f), 0.0f), fl, g);   // 筋の形は 3 種: 点・短い・細長い
    const float big = FxRand(id, 11u), sz = gP[0].w * gLook.w * (0.35f + 1.9f * big * big * big) * (ck ? (mix_ ? gP[4].y : 1.0f) * (0.45f + 1.3f * big * big * big * big) : 1.0f);
    const float3 dl = A - B; const float L = length(dl); const float3 tg = L > 1e-5f ? dl / L : float3(0, 1, 0);
    FxV2P o = (FxV2P)0;
    if (gP[5].x > 0.5f || ck)                                                             // 破片: 対角の (0,0)-(1,1) が長い軸の凧形。真ん中で折れている
    {
        const float at = gP[0].x > 0.5f && gP[0].x < 1.5f ? smoothstep(0.06f, 0.40f, age) : 1.0f;   // 弧から出た破片は、しばらく刃の流れに沿って飛ぶ（刃に直角に刺さって見えない）
        const float3 ax0 = Ball(id, 14u); const float spin = age * lerp(6.0f, 26.0f, r1) * exp(-age * 0.8f) + r2 * FX_TAU;
        const float3 ax = FxAround(normalize(lerp(tg, ax0, 0.45f * at)), Ball(id, 16u), spin * 0.55f * at);
        const float3 sd = normalize(cross(ax, Ball(id, 18u) + 0.01f)), nn = cross(ax, sd);
        const float sc = sz * smoothstep(0.0f, 0.10f, age) * (1.0f - smoothstep(0.55f, 1.0f, x)), wd = (ck ? 0.62f : 0.16f) + (ck ? 0.38f : 0.24f) * FxRand(id, 20u), c = uv.x - uv.y, l = uv.x + uv.y - 1.0f;
        const float3 off = ax * (l * sc * (l > 0.0f ? 1.25f : 0.75f)) + sd * (c * wd * sc) + nn * (c != 0.0f ? -0.10f * sc : 0.05f * sc);
        o = MgEmit(A + off, uv, id);
        o.nrm = normalize(nn + sd * c * 0.6f);
    }
    else
    {
        const float viewZ = dot(A - gCamPos.xyz, gCamFwd.xyz), px = FxPxWorld(viewZ), w = sz * (1.0f - 0.6f * x), ww = max(w, px);
        const float3 side = FxRibbonSide(A, tg); const float2 q = uv * 2.0f - 1.0f;
        o = MgEmit((A + B) * 0.5f + tg * (q.x * (0.5f * L + ww * 2.0f)) + side * (q.y * ww * 2.4f), uv, id);
        o.a = float4(q, w / px, L / ww);
    }
    o.b = float4(x, big, age, FxRand(id, 12u));
    return o;
}
float4 PSMain(FxV2P i) : SV_Target
{
    const float x = i.b.x;
    if (Chunk(i.iid))                                                                     // 塊: 不揃いの多角形を 3 つの面に割り、面ごとに明るさを変える
    {
        const float2 p = i.uv * 2.0f - 1.0f; float d = 1e3f, d2 = 1e3f; float3 fn = 0.0f;
        [unroll] for (uint k = 0u; k < 6u; ++k)
        {
            const float a = (float(k) + 0.75f * FxRand(i.iid * 8u + k, 40u)) * FX_TAU / 6.0f, h = 0.36f + 0.42f * FxRand(i.iid * 8u + k, 41u); const float2 n2 = float2(cos(a), sin(a));
            d = min(d, h - dot(p, n2)); if (k < 3u) { const float2 m2 = float2(cos(a * 2.0f + 1.0f), sin(a * 2.0f + 1.0f)); const float q = 0.5f + 0.35f * h - dot(p, m2) * (0.7f + h); if (q < d2) { d2 = q; fn = float3(m2, 0.8f); } }
        }
        const float px = max(fwidth(d), 1e-4f), al = saturate(d / px + 0.5f); if (al <= 0.0f) discard;
        const float3 n0 = normalize(i.nrm) * (dot(i.nrm, MgToCam(i.wpos)) < 0.0f ? -1.0f : 1.0f), n = normalize(n0 * 0.8f + gCamRight.xyz * fn.x * 0.8f + gCamUp.xyz * fn.y * 0.8f);
        if (gP[5].x > 2.5f)
        {
            const float3 v = MgToCam(i.wpos), all = (FxAmbient(float3(0, 1, 0)) + FxAmbient(float3(0, -1, 0)) + FxAmbient(n)) / 3.0f + gSunCol.rgb * 0.13f + FxOwnLight(i.wpos) * 0.22f;
            const float fr = pow(1.0f - saturate(dot(n, v)), 3.0f), ed = smoothstep(0.14f, 0.0f, d), k = al * FxSoft(i);
            float gl = 0.0f; [unroll] for (uint g = 0u; g < 2u; ++g) if (gOwnPos[g].w > 0.0f) gl += pow(saturate(dot(n, normalize(normalize(gOwnPos[g].xyz - i.wpos) + v))), 60.0f);
            const float3 ice = gColB.rgb * all * (0.45f + 0.9f * FxRand(i.iid, 43u) + 0.8f * ed + 0.7f * fr); return FxMix(gColC.rgb * min(gl, 1.5f) * all * 3.0f * k, MgCool(ice, 0.70f), k * (0.42f + 0.40f * ed + 0.18f * fr));
        }
        const float heat = gP[5].y * exp(-x * 3.6f); const float3 lit = (FxLit(gColB.rgb, n) + FxOwnLight(i.wpos) * gColB.rgb * 0.30f * saturate(0.35f + 0.65f * n.y)) * (0.7f + 0.6f * FxRand(i.iid, 43u));
        const float3 add = gColA.rgb * heat * (0.25f + 1.6f * smoothstep(0.16f, 0.0f, d) * saturate(0.5f - fn.y));
        return FxMix(add * al * FxSoft(i), lit, al * FxSoft(i));
    }
    if (gP[5].x > 0.5f)
    {
        const float e = min(min(i.uv.x, 1.0f - i.uv.x), min(i.uv.y, 1.0f - i.uv.y)), px = max(fwidth(e), 1e-4f);
        const float heat = gP[5].y * exp(-x * 3.2f), rim = (1.0f - smoothstep(0.0f, 0.13f + px, i.uv.x));   // 光るのは 1 辺だけ。全部の辺が光ると枠に見える
        const float3 n = normalize(i.nrm) * (dot(i.nrm, MgToCam(i.wpos)) < 0.0f ? -1.0f : 1.0f);
        const float3 lit = FxLit(gColB.rgb, n) + FxOwnLight(i.wpos) * gColB.rgb * 0.30f;
        const float gl = pow(saturate(dot(n, normalize(MgToCam(i.wpos) + float3(0.3f, 0.8f, 0.2f)))), 24.0f);
        const float3 add = gColA.rgb * (rim * (0.25f + 2.2f * heat) + heat * 0.55f * saturate(0.4f + 0.6f * n.y) + gl * 0.7f) + gColC.rgb * rim * heat * heat * 2.0f;
        const float cv = saturate(e / px * 1.2f); return FxMix(add * cv * FxSoft(i), lit, cv * 0.96f * FxSoft(i));
    }
    const float kink = i.b.w > 0.78f && i.a.z > 1.3f && i.a.w > 5.0f ? 1.0f : 0.0f;       // 5 本に 1 本は途中で折れる
    const float y = i.a.y * 2.4f + kink * (abs(i.a.x) * 1.6f - 0.7f), along = i.a.x * 0.5f + 0.5f, st = saturate(i.a.w / 9.0f), tap = lerp(FxBell(i.a.x * 1.7f), pow(along, 1.4f) * smoothstep(1.0f, 0.90f, along), st);   // 尾は細く、頭が太い
    const float wd0 = lerp(0.9f, 0.25f + 0.75f * along, st), wd = max(wd0, saturate(1.0f / max(i.a.z, 1e-3f))), dim = min(1.0f, i.a.z), core = FxBell(y / wd), fade = smoothstep(1.0f, 0.55f, x) * (0.8f + 0.2f * sin(i.b.z * 47.0f + i.b.w * 40.0f));
    const float3 c = lerp(gColA.rgb, gColB.rgb, smoothstep(0.15f, 0.9f, x)) * (core * 1.7f + 0.10f * saturate(1.0f - y * y / 5.76f)) + gColC.rgb * core * core * 2.4f * (1.0f - smoothstep(0.0f, 0.45f, x));
    return FxAdd(c * tap * fade * dim * lerp(dim, 1.0f, 0.5f) * (wd0 / wd) * FxSoft(i));
}
