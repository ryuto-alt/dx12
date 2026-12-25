// FxBeamCore.hlsl - 光線の柱。中身のある管として描く（手前と奥の面に、流れて巻く筋を別々に描く）。白 → 水色 → 青の 3 段の芯・根元で締まって先で開く細い筋の束。終わりは一度膨らみ、根元から当たった所へ抜ける。+Z へ伸びる。混ぜは alpha。
//   自作（先端が届く時刻の扱いは FxBeam と同じ）。
//   格子: 160 x 2 x (2 + 巻きつく帯の本数)。0 番 = 柱, 1 番 = 使わない, 2 番から = 帯
//   p0 = 長さ m, 芯の半径 m, 鞘の半径 m, 帯の巻く半径 m
//   p1 = 先端が届くまでの秒, 終わり始める秒, 根元から抜け切るまでの秒, 終わる直前の膨らみ（0.5 = 1.5 倍）
//   p2 = 流れの速さ m/秒, 帯の太さの半分 m, 巻く速さ（1 = 標準）, 撃った瞬間の太り（1 = 2 倍を 3 コマ保って締まる）
//   p3 = 筋が後ろを遮る濃さ 0..1, 太さの細かい脈の強さ, その間隔 秒, 0
//   p4 = 根元から着弾へ走る太い脈: 出る時刻 秒 x 3（0 = なし）, 端まで走る秒   p5 = 太い脈の太り（1 = 2 倍）, 明るさ, 0, 0
//   colorA = 鞘, colorB = 濃紺（遮る色と外の光）, colorC = 芯
#include "FxMagic.hlsli"

float Punch() { return 1.0f + gP[2].w * exp(-max(gTime.x - 0.055f, 0.0f) * 17.0f) + gP[1].w * smoothstep(gP[1].y - 0.17f, gP[1].y - 0.05f, gTime.x); }
float Pulse(float z) { const float s = 0.5f + 0.5f * cos((gTime.x / max(gP[3].z, 0.05f) - z * 0.16f) * FX_TAU); return s * s * s; }   // 太さの脈が先へ走る
float Big(float z)                                                                        // 太い脈。先は切り立ち、後ろへ長く引く
{
    float s = 0.0f;
    [unroll] for (int k = 0; k < 3; ++k) { const float a = gTime.x - gP[4][k]; if (gP[4][k] <= 0.0f || a < 0.0f) continue; const float d = gP[0].x * a / max(gP[4].w, 1e-3f) - z; s += d < 0.0f ? exp(-d * d / 0.35f) : exp(-d * d / 3.2f); }
    return min(s, 1.0f);
}
float Tail(float L) { const float x = saturate((gTime.x - gP[1].y) / max(gP[1].z, 1e-3f)); return x <= 0.0f ? -9.0f : L * 1.08f * x * x * (1.6f - 0.6f * x); }   // 根元から抜けていく尾の位置
float EndT()  { return saturate((gTime.x - gP[1].y) / max(gP[1].z, 1e-3f)); }
static const uint LAST = 7u;                                                             // 終わりに残る筋の本数（2..8 番）
bool  Last(uint id) { return id < 2u + LAST; }
float Rank(uint id) { return Last(id) ? float((id - 2u) * 3u % LAST) / float(LAST - 1u) : FxRand(id, 1u); }   // 0 = 内, 1 = 外
float3 Coil(float z, uint id)
{
    const float r0 = Rank(id), r1 = FxRand(id, 2u), t = gTime.x * gP[2].z, e = EndT();
    const float zz = z < 4.5f ? z : 4.5f + (z - 4.5f) * 0.30f, far01 = smoothstep(2.5f, 9.0f, z);                                             // 壁に近いほど、巻きをほどいて束ねる（後ろから見て網袋に見えない）
    const float a = zz * (2.10f - 0.80f * r0) - t * (15.0f - 6.0f * r0) + r1 * FX_TAU + 0.7f * sin(z * 0.9f - t * 5.0f + r1 * 9.0f);
    const float env = lerp(0.13f, 1.0f, smoothstep(0.0f, 3.4f, z)) * (0.45f + 0.55f * smoothstep(0.0f, 1.2f, gP[0].x - z)) * lerp(1.0f, 0.42f, far01);   // 根元は締まり、先で開く
    const float loose = 1.0f + (Last(id) ? (0.10f + 0.55f * r0) * e : 0.2f * e);                 // 終わりにほどける
    const float rad = gP[0].w * (0.32f + 0.85f * r0) * (0.92f + 0.14f * sin(z * 1.3f + r1 * 9.0f - t * 6.0f)) * env * (0.6f + 0.4f * Punch()) * loose;
    return float3(cos(a) * rad, sin(a) * rad, z);
}
FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid); const float t = gTime.x, x = uv.y * 2.0f - 1.0f, L = gP[0].x;
    const float reach = L * saturate((t + 0.004f) / max(gP[1].x, 1e-3f)), z = uv.x * reach;
    float3 c, tg; float half_, dim = 1.0f, front = 1.0f;
    if (i.iid == 0u)
    {
        if (EndT() >= 1.0f) return FxCull();
        c = FxToWorld(float3(0, 0, z)); tg = FxDirToWorld(float3(0, 0, 1));
        half_ = gP[0].z * gLook.w * (1.7f + gP[2].w * 0.9f * exp(-t * 13.0f) + gP[1].w + gP[3].y * 0.6f + gP[5].x * 0.7f * Big(z));
    }
    else if (i.iid == 1u)
    {
        return FxCull();
    }
    else
    {
        const float e = uv.x > 0.5f ? -0.03f : 0.03f;
        const float3 lp = Coil(z, i.iid);
        c = FxToWorld(lp); tg = (FxToWorld(Coil(z + e, i.iid)) - c) * sign(e);
        const float n = FxNoise2(float2(z * 1.1f - t * gP[2].x * 0.45f + float(i.iid) * 7.0f, 3.0f));
        const float w = gP[2].y * gLook.w * (0.10f + 1.9f * n * n * n * lerp(1.3f, 0.5f, Rank(i.iid))) * smoothstep(0.0f, 0.5f, z + 0.12f) * (reach < L * 0.999f ? smoothstep(0.0f, 1.6f, reach - z - 1.8f * FxRand(i.iid, 6u)) : smoothstep(0.0f, 0.9f, reach - z + 0.25f)) * (0.8f + 0.7f * gP[3].y * Pulse(z)) * (0.6f + 0.4f * Punch());
        const float px = FxPxWorld(dot(c - gCamPos.xyz, gCamFwd.xyz));
        half_ = max(w, px) * 2.5f; dim = w / px;
        front = saturate(0.5f + 0.5f * dot(normalize(FxDirToWorld(float3(lp.xy, 0)) + 1e-6f), MgToCam(c)));
    }
    float3 sd = FxRibbonSide(c, tg) * half_;
    if (i.iid >= 2u)                                                                      // 帯は柱の面に沿わせる: 手前では広く、横へ回ると細く見えて、ねじれて奥へ抜ける
    {
        const float3 rd = normalize(c - FxToWorld(float3(0, 0, z)) + 1e-6f), sc = normalize(sd), S = normalize(cross(normalize(tg), rd)) * half_; const float pr = dot(S, sc), mn = FxPxWorld(dot(c - gCamPos.xyz, gCamFwd.xyz)) * 2.0f;
        sd = S + sc * ((pr < 0.0f ? -1.0f : 1.0f) * max(mn - abs(pr), 0.0f));
    }
    FxV2P o = MgEmit(c + sd * x, float2(uv.x, x), i.iid);
    o.a = float4(z, x * half_ / gLook.w, reach, dim);
    const float3 vd = gCamPos.w > 0.5f ? gCamFwd.xyz : normalize(c - gCamPos.xyz);
    o.b = float4(front, lerp(0.35f, 1.0f, saturate(length(cross(vd, normalize(tg))) * 2.2f)), FxRand(i.iid, 5u), half_);
    return o;
}
// 管の表面の細い筋（面は塗らない）。まわりに細かく、長さに長い。a = まわりの角度, z = 長さ
float2 Skin(float a, float z, float tw, float sp, float ofs)
{
    const float t = gTime.x, ph = a + z * tw - t * sp;
    const float3 q = float3(cos(ph) * 0.36f, sin(ph) * 0.36f, (z - t * gP[2].x) * 0.030f) + ofs;
    const float4 n0 = FxNoise3(q, 0.0f), n1 = FxNoise3(q * float3(2.3f, 2.3f, 1.9f) + 0.37f, 0.0f);
    return float2(n0.a, pow(saturate((n0.b * 0.5f + n1.b * 0.5f - 0.44f) * 4.2f), 2.5f));
}
float4 PSMain(FxV2P i) : SV_Target
{
    const float z = i.a.x, y = i.a.y, reach = i.a.z, t = gTime.x, px = max(fwidth(y), 1e-5f), e = EndT(), L = gP[0].x;
    const float flying = step(reach, L * 0.999f), left = max(reach - z, 0.0f), soft = FxSoft(i);
    if (i.iid >= 2u)                                                                      // 巻きつく帯。両側へほどける
    {
        const float x = i.uv.y * 2.5f, n = MgFbm(float2(z * 0.8f - t * gP[2].x * 0.5f + i.b.z * 50.0f, x * 1.6f), 3, 2.4f), nb = FxNoise2(float2(z * 0.45f - t * 3.0f, i.b.z * 77.0f));
        const float cut = saturate((z - Tail(L)) / 2.6f - 0.5f * Rank(i.iid) * step(1e-4f, e));       // 抜けるときは、尾がちぎれた筋になる
        const float alive = smoothstep(0.0f, 0.18f, n + 0.35f * nb + 0.18f - 0.30f * abs(x) - 1.3f * (1.0f - cut)), f = i.b.x * i.b.x;
        const float3 c = (gColA.rgb * FxBell(x * 0.75f) * 1.5f + gColC.rgb * FxBell(x * lerp(1.0f, 2.3f, saturate(i.a.w * 0.7f - 0.7f))) * lerp(0.45f, 1.0f, saturate(i.a.w * 0.7f - 0.7f)) * (0.06f + 0.75f * f)) * alive * (0.08f + 0.75f * f);
        const float kk = min(i.a.w, 1.0f) * i.b.y * soft * smoothstep(0.0f, 0.25f, z) * smoothstep(0.0f, 0.75f, L - z);
        return FxMix(c * kk * (1.0f + 0.8f * gP[5].y * Big(z)), gColB.rgb * 0.12f, alive * FxBell(x * 0.62f) * smoothstep(0.35f, 0.75f, i.b.x) * 0.55f * kk);   // 手前の帯は、後ろの帯と柱を少し隠す
    }
    // ---- 柱 ----
    const float adv = z - t * gP[2].x;
    const float knot = FxNoise2(float2(adv * 0.55f, 3.0f)), fineW = FxNoise2(float2(adv * 1.7f, 8.0f)), beat = Pulse(z), big = Big(z), tail = saturate((z - Tail(L)) / 3.2f);
    const float nose = lerp(1.0f, sqrt(saturate(left / 1.1f)), flying) * sqrt(saturate((z + 0.004f) / 0.30f)), flare = 1.0f + 0.35f * smoothstep(0.9f, 0.0f, L - z), on = smoothstep(-0.004f, 0.014f, t);
    const float shape = Punch() * (0.50f + 0.42f * knot + 0.16f * fineW + gP[3].y * beat * 0.5f + gP[5].x * big) * nose * flare * on * tail, gone = 1.0f - smoothstep(0.0f, 0.12f, tail);
    const float R = max(gP[0].z * shape * lerp(0.16f, 1.0f, smoothstep(0.0f, 3.6f, z)), 1e-3f), q = y / R, aq = abs(q);
    float3 add = 0.0f; float a = 0.0f;
    if (aq < 1.0f)
    {
        const float th = asin(clamp(q, -0.999f, 0.999f)), edge = sqrt(1.0f - aq);
        const float2 f = Skin(th, z, 0.8f, 9.0f, 0.0f), b = Skin(FX_PI - th, z, 0.8f, 9.0f, 0.0f), g = Skin(asin(clamp(q * 0.9f, -0.999f, 0.999f)), z * 1.2f, -1.1f, -12.0f, 0.41f);
        const float lf = f.y * edge, lb = b.y * edge, lg = g.y * (1.0f - aq);
        add = gColA.rgb * (lf * 1.35f + lb * 0.40f + 0.015f) + lerp(gColA.rgb, gColC.rgb, 0.4f) * lg * 0.9f;
        add *= 1.0f - gone; a = saturate(lf + lg) * gP[3].x * (1.0f - gone);
    }
    // 芯: 白 → 水色 → 青 の 3 段。白は中心だけ
    const float cshape = Punch() * (0.86f + 0.10f * fineW + 0.14f * beat + gP[5].x * 0.8f * big) * nose * flare * on * tail;                    // 芯は根元から壁まで同じ太さで通す
    const float cw = gP[0].y * cshape * lerp(0.75f, 1.0f, smoothstep(0.0f, 1.2f, z)) * (1.0f - gone), ww = max(cw, px), thin = min(1.0f, cw / px), wob = (FxNoise2(float2(adv * 1.3f, 21.0f)) - 0.5f) * cw * 0.5f, yy = abs(y - wob) / ww;
    const float w0 = exp(-pow(yy / (0.40f + 0.16f * beat + 0.22f * saturate(Punch() - 1.0f)), 3.0f)) * thin, w1 = exp(-pow(yy / 1.45f, 2.6f)) * thin, w2 = exp(-pow(yy / 2.7f, 2.0f)) * thin;
    add = add * (1.0f - w1 * 0.8f) + float3(0.008f, 0.13f, 1.25f) * w2 * (1.0f - w1) + float3(0.05f, 0.80f, 1.55f) * w1 * (1.0f - w0) * (0.85f + 0.5f * fineW) + gColC.rgb * w0 * (1.25f + 0.8f * beat);
    // 中を走る暗い筋: 濃紺が光をさえぎり、芯の白を立たせる
    const float dk = smoothstep(0.54f, 0.72f, FxNoise2(float2(adv * 0.42f, q * 4.6f + 1.4f * sin(adv * 0.35f))) * 0.65f + 0.35f * FxNoise2(float2(adv * 1.3f + 9.0f, q * 11.0f))) * saturate(1.0f - aq * aq) * (1.0f - w0) * (1.0f - gone) * smoothstep(0.3f, 1.5f, z);
    add *= (1.0f + gP[5].y * big) * (1.0f - 0.82f * dk); a = max(a, dk * 0.62f);
    const float win = saturate(1.0f - i.uv.y * i.uv.y), hem = FxBell((aq - 1.0f) / 0.28f) * win * (1.0f - gone) * on * 0.42f; a = max(a, hem);       // 外側の濃い青の縁（明るい場面で光線が背景に溶けない）
    add += (gColB.rgb * 1.2f + gColA.rgb * 0.10f) * exp(-abs(y) / (gP[0].z * 0.55f)) * win * win * 0.13f * smoothstep(0.0f, 0.9f, z) * (1.0f - gone) * on;
    float tip = lerp(1.0f, smoothstep(0.0f, 0.25f, left), flying) * smoothstep(0.0f, 0.10f, z);
    add += (gColA.rgb * 1.6f + gColC.rgb * 1.2f) * exp(-(z * z * 9.0f + y * y * 60.0f)) * (0.35f + 1.3f * FxNoise2(float2(atan2(y, z + 0.05f) * 5.0f, t * 24.0f))) * on * (1.0f - gone);   // 筒先: 玉ではなく、根元から前へ開く噴き出し
    add += flying * gColC.rgb * 2.6f * FxBell(length(float2((left - 0.35f) * 0.6f, y)) / (gP[0].y * 1.6f));
    tip *= smoothstep(0.0f, 0.03f + 0.55f * saturate(aq), L - z);                         // 壁の手前で、外側ほど早く消える（柱がまっすぐ切れて見えないように）
    return FxMix(add * tip * i.b.y * soft, gColB.rgb * lerp(0.10f, 0.45f, saturate(hem * 2.4f)), a * tip * soft);
}
