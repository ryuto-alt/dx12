// FxIceSpike.hlsl - 地面から突き出す氷の結晶（六角柱 + 斜めの先）。不透明（solid。深度を書く）。
//   参考: GLSL Studies (c) Gokay Aydogan, MIT  https://github.com/gokayfem/glsl-studies  vfx_stylized/lib/05（結晶の並べ方と、面ごとの塗り分け）
//   格子: 6 x 3 x 本数（1 マス = 1 つの平らな面）。p0 = 広がりの半径 m, 真ん中の高さ m, 突き出す秒, 割れ始める秒
//   p1 = 割れて散る秒, 太さの倍率, 外への傾きの倍率, 広がる遅れ（秒。外ほど遅い）   p2 = 自ら光る強さ, 縁の線の強さ, 0, 0
//   割れる: 1 マス（面）ごとの破片になって、外へ飛びながら小さくなって消える
//   colorA = 氷の色, colorB = 奥の暗い色, colorC = 縁と先端
#include "FxCommon.hlsli"

FxV2P VSMain(FxVIn i)
{
    const uint id = i.iid, cell = i.vid / 6u, face = cell % gGrid.x;
    const float2 uv = FxGridUv(i.vid);
    const float f = FxRand(id, 1u), q = FxRand(id, 2u), g = FxRand(id, 3u), n = float(max(gGrid.z, 2u));
    // 並べ方: 真ん中に 1 本、内側・中・外の 3 周。黄金角で隙間を散らす
    const float k = float(id) / (n - 1.0f);
    const float az = float(id) * 2.39996f + 0.5f * q;
    const float2 e = float2(cos(az), sin(az));
    const float ring = id == 0u ? 0.0f : lerp(0.18f, 1.0f, pow(k, 0.85f)) * (0.82f + 0.30f * q);
    const float size = gP[0].y * (id == 0u ? 1.0f : k < 0.3f ? 0.50f + 0.34f * f : k < 0.62f ? 0.36f + 0.28f * f : 0.24f + 0.20f * f);
    const float tilt = (id == 0u ? 0.05f : k < 0.3f ? 0.22f + 0.38f * q : k < 0.62f ? 0.62f + 0.42f * q : 0.60f + 0.38f * q) * gP[1].z;
    // 突き出す: 遅れて一気に出て、少し行き過ぎて戻る
    const float t = gTime.x - gP[1].w * ring - 0.035f * q, x = saturate(t / max(gP[0].z, 1e-3f));
    if (t <= 0.0f) return FxCull();
    const float grow = 1.0f - pow(1.0f - x, 3.0f) + 0.16f * sin(x * FX_PI) * (1.0f - x * 0.5f);
    const float h = size * grow, w = size * (0.085f + 0.050f * g) * gP[1].y * (0.55f + 0.45f * grow);

    // 割れるまでの時間。1 本ごとに少しずらす
    const float tb = t + gP[1].w * ring + 0.035f * q - gP[0].w - 0.22f * f - 0.10f * ring;
    // 断面の 4 段: 根元 / 肩 / 首 / 先。首を短くして鋭い先にする
    const float shoulder = 0.50f + 0.18f * f, neck = shoulder + (1.0f - shoulder) * 0.55f;
    const float v = uv.y * 3.0f;
    const float yy = v < 0.5f ? 0.0f : v < 1.5f ? shoulder : v < 2.5f ? neck : 1.0f;
    const float rr = v < 0.5f ? 0.82f : v < 1.5f ? 1.0f : v < 2.5f ? 0.50f : 0.0f;
    const float roll = q * FX_TAU, a = uv.x * FX_TAU + roll;
    const float fa = (float(face) + 0.5f) / float(gGrid.x) * FX_TAU + roll;
    const float sk = 0.55f + 0.9f * FxRand(id * 7u + face, 5u);                               // 面ごとに肩の高さを変えて、結晶らしい不揃いにする
    const float2 lean = float2(cos(roll * 3.0f), sin(roll * 3.0f)) * w * 0.35f * saturate((yy - shoulder) / (1.0f - shoulder));   // 先を中心から外す
    float3 lp = float3(cos(a) * w * rr + lean.x, yy * h, sin(a) * w * rr + lean.y);

    const float st = sin(tilt), ct = cos(tilt);
    const float3 Y = float3(e.x * st, ct, e.y * st), X = normalize(cross(Y, float3(0.01f, 0.0f, 1.0f))), Z = cross(X, Y);
    const float3 base = float3(e.x * ring * gP[0].x, -0.06f * gP[0].y, e.y * ring * gP[0].x);
    float3 p = base + X * lp.x + Y * lp.y + Z * lp.z;

    // 面の法線（1 マスで一定）: 上下の段の半径の差から傾きを出す
    const uint row = cell / gGrid.x;
    const float2 yr0 = row == 0u ? float2(0.0f, 0.82f) : row == 1u ? float2(shoulder, 1.0f) : float2(neck, 0.50f);
    const float2 yr1 = row == 0u ? float2(shoulder, 1.0f) : row == 1u ? float2(neck, 0.50f) : float2(1.0f, 0.0f);
    const float ap = 0.8660254f, slope = (yr0.y - yr1.y) * w * ap / max((yr1.x - yr0.x) * h, 1e-4f);
    const float3 ln = normalize(float3(cos(fa), slope * lerp(1.0f, sk, 0.5f), sin(fa)));
    float3 nl = X * ln.x + Y * ln.y + Z * ln.z;
    const float br = saturate(tb / max(gP[1].x, 1e-3f));
    if (br >= 1.0f) return FxCull();
    if (br > 0.0f)
    {
        // 破片の中心（四隅の平均）を軸に回し、外と上へ飛ばして落とす
        const uint sid = id * 32u + cell; const float r1 = FxRand(sid, 11u), r2 = FxRand(sid, 12u), r3 = FxRand(sid, 13u);
        const float my = 0.5f * (yr0.x + yr1.x) * h, mr = 0.5f * (yr0.y + yr1.y) * w * ap;
        const float3 mid = base + X * (cos(fa) * mr) + Y * my + Z * (sin(fa) * mr);
        const float3 outw = normalize(X * cos(fa) + Z * sin(fa) + float3(r1 - 0.5f, 0.0f, r2 - 0.5f) * 0.9f), axis = normalize(float3(r1, r2, r3) - 0.5f + 1e-3f);
        const float tt = max(tb, 0.0f), ang = tt * (3.0f + 9.0f * r3) * (r1 > 0.5f ? 1.0f : -1.0f), sz = pow(1.0f - br, 0.8f) * (1.0f - 0.45f * smoothstep(0.0f, 0.12f, br));
        p = mid + FxAround((p - mid) * sz, axis, ang) + outw * (0.5f + 1.9f * r2) * (1.0f - exp(-tt * 2.6f)) * 0.8f + float3(0, 1, 0) * (tt * (0.5f + 2.2f * r3 * yr1.x) - 3.4f * tt * tt);
        nl = FxAround(nl, axis, ang);
    }
    FxV2P o = FxEmit(p, nl, uv, id);
    const float hw = w * rr * sin(FX_PI / float(gGrid.x));                                    // その高さの面の半分の幅
    const float side = (uv.x * float(gGrid.x) - float(face)) * 2.0f - 1.0f;
    o.a = float4(side * hw, hw, yy, f);
    o.b = float4(lp, br);
    return o;
}

float4 PSMain(FxV2P i) : SV_Target
{
    const float alt = i.a.z, seed = i.a.w; const float3 lp = i.b.xyz;
    const float3 n = normalize(i.nrm), V = gCamPos.w > 0.5f ? -gCamFwd.xyz : normalize(gCamPos.xyz - i.wpos);
    const float  mu = saturate(abs(dot(n, V))), side = i.a.x / max(i.a.y, 1e-5f);               // side = 面の中の左右 -1..1
    const uint   face = min(uint(i.uv.x * float(gGrid.x)), gGrid.x - 1u), row = min(uint(i.uv.y * float(gGrid.y)), gGrid.y - 1u);
    const float  fr = FxRand(i.iid * 8u + face, 21u), fr2 = FxRand(i.iid * 32u + face * 4u + row, 22u);   // 面ごとの違い

    // 中の濁りとひび: 視線を中へ少し進めた所のノイズ。面が違うと違う模様に見える（厚みの代わり）
    const float3 vl = FxDirToLocal(-V - n * 0.55f);
    const float4 in1 = FxNoise3((lp + vl * 0.06f) * float3(1.6f, 0.35f, 1.6f) + seed * 5.0f, 0.0f), in2 = FxNoise3((lp + vl * 0.20f) * float3(1.1f, 0.4f, 1.1f) + seed * 9.0f, 0.0f);
    const float3 L = gSunDir.w > 0.5f ? gSunDir.xyz : normalize(gCamRight.xyz * -0.6f + gCamUp.xyz * 0.9f - gCamFwd.xyz * 0.35f);
    const float key = saturate(dot(n, L)), back = saturate(dot(-n, L)), rim = pow(1.0f - mu, 3.0f);

    // 厚い根元は深い色、薄い先と縁は光が抜けて明るい
    const float thin = saturate(pow(saturate(alt), 1.5f) * 1.05f + 0.30f * rim + 0.45f * (in1.a - 0.5f) + 0.22f * (fr - 0.5f));
    float3 body = lerp(gColB.rgb + gColA.rgb * 0.05f, gColA.rgb * 0.62f, smoothstep(0.05f, 0.80f, thin));
    body = lerp(body, lerp(gColA.rgb, gColC.rgb, 0.50f), smoothstep(0.58f, 1.02f, thin));
    body *= 0.30f + 1.05f * key + 0.40f * back + 0.55f * (fr2 - 0.35f);
    body += gColA.rgb * smoothstep(0.55f, 0.74f, in2.a) * (0.12f + 0.40f * (1.0f - thin));      // 奥に透ける明るい筋
    body += gColC.rgb * FxBell((in1.b - 0.70f) * 30.0f) * smoothstep(0.45f, 0.75f, in2.g) * 0.22f * mu;   // ひびは所々だけ
    // 鋭い照り返し: 一部の面だけに、斜めの帯が 2 本入る
    const float sh = side * 0.5f + alt * lerp(1.3f, 2.4f, fr) - fr2 * 1.6f, aa = max(fwidth(sh), 1e-4f);
    const float band = smoothstep(0.0f, aa * 1.5f, sh) * (1.0f - smoothstep(0.26f, 0.26f + aa * 1.5f, sh)) + 0.6f * smoothstep(0.34f, 0.34f + aa * 1.5f, sh) * (1.0f - smoothstep(0.41f, 0.41f + aa * 1.5f, sh));
    body += gColC.rgb * band * step(0.64f, fr) * (0.22f + 0.75f * key + 0.5f * rim);
    const float3 H = normalize(L + V);
    body += gColC.rgb * (pow(saturate(dot(n, H)), 60.0f) * 2.6f + rim * 0.22f);
    // 稜線: 1 本ごとに強さを変え、途切れさせる。1 画素より細くしない
    const uint  eid = (face + (side > 0.0f ? 1u : 0u)) % gGrid.x;
    const float ev = FxRand(i.iid * 8u + eid, 23u), ed = max(i.a.y - abs(i.a.x), 0.0f), px = max(length(float2(ddx(ed), ddy(ed))), 1e-6f);
    const float lw = 0.0021f * gP[0].y * (0.35f + 1.3f * ev * ev), edge = FxBell(ed / max(lw, px)) * min(1.0f, lw / px);
    const float glint = smoothstep(0.42f, 0.95f, ev) * smoothstep(0.38f, 0.66f, in1.r + 0.25f * alt);
    body += gColC.rgb * edge * gP[2].y * (0.10f + 1.5f * glint);

    // 場面の明るさに合わせる分 + 自ら光る分（夜でも読める）
    const float3 amb = FxAmbient(n) + gSunCol.rgb * 0.28f + FxOwnLight(i.wpos) * 0.04f;
    float3 c = body * amb * 0.9f + body * gP[2].x;
    const float root = exp(-max(alt, 0.0f) * 7.0f), pop = exp(-gTime.x * 3.2f), crackle = exp(-i.b.w * 9.0f) * step(1e-5f, i.b.w);
    c += gColA.rgb * root * gP[2].x * (0.30f + 5.0f * pop) + gColC.rgb * pop * gP[2].x * 0.8f * (rim + edge);
    c += lerp(gColA.rgb, gColC.rgb, 0.4f) * gP[2].x * crackle * (0.30f * (0.4f + fr2) + 2.0f * edge);                                  // 割れた瞬間に光る
    return FxSolid(c);
}
