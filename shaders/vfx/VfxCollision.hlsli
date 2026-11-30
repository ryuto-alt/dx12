// VfxCollision.hlsli - UnoFX の深度による衝突（W2-D1 / VFX-04a）。
//
// 2 つの部分に分かれる。
//   (1) 純ロジック（資源に触らない）: 法線の選び方、応答、掃引（すり抜け対策）、平面。
//       HLSL と C++ の共通部分集合だけで書く（tests/vfx_collision_test.cpp が薄い shim を当てて、そのまま C++ として
//       include し、本番と同じ式を検証する）。構造体を値で返し、inout / out は使わない。float は必ず `f` つきで書く。
//   (2) 資源の部分（`#ifdef __HLSL_VERSION`）: SimViewCB（b1）と、深度の Load による CollFetch / CollSurface。
//       (1) の CollSweep は (2) の CollFetch / CollSurface を呼ぶ。テストは同じ名前のモックを用意する。
//
// 約束:
//   * 画面の外にいる粒子、near より手前の粒子、深度が far（空）の画素の粒子は、深度の判定をしない（通過させる。消さない）。
//     平面（plane / floor）だけで判定する。
//   * 粒子の flags の新しいビットは bit0 / bit1 だけ（下の kFlagResting / kFlagCollided）。bit8 以上は W1-BD7（フリップブック）等の
//     予約のまま残す。kFlagCollisionMask の外のビットには触らない。
//   * 深度は 1 フレームの値だけを使う（seek の全ステップが同じ深度を読む。カメラが固定なら決定論）。
#ifndef UNO_VFX_COLLISION_HLSLI
#define UNO_VFX_COLLISION_HLSLI

static const uint kFlagResting       = 1u;      // bit0: 面の上で静止（積分を飛ばす）
static const uint kFlagCollided      = 2u;      // bit1: 一度でも当たった
static const uint kFlagCollisionMask = 0xFFu;   // bit0..7 が衝突の持ち分。bit8..31 は他（フリップブック等）の予約

static const uint kCollRespBounce = 0u;
static const uint kCollRespStop   = 1u;
static const uint kCollRespKill   = 2u;

// 面から離す距離（粒子の半径に足す）
static const float kCollSkin = 0.001f;

struct CollParams
{
    float restitution;   // 反発 0..1
    float friction;      // 摩擦 0..1
    float thickness;     // 厚み m（面の後ろ側の、当たりとみなす深さ）
    float radiusMul;     // 半径の倍率
    uint  response;      // kCollResp*
    float restSpeed;     // 静止とみなす速さ m/s
    uint  maxSub;        // 線分の最大の分割数 1..4
    uint  pad;
};

// 画素 1 つぶんの深度の標本（CollFetch が返す。安い）
struct CollSample
{
    uint  valid;   // 0 = 画面の外 / near より手前 / 空 / 深度が無い
    float zs;      // 面の線形のビュー深度
    float zp;      // 粒子の線形のビュー深度
    int   px;
    int   py;
};

// 当たった面（CollSurface が返す。5 タップ。当たったときだけ呼ぶ）
struct CollSurf
{
    float3 spos;    // 面のワールド位置
    float3 n;       // 面の法線（カメラ側を向く）
};

struct CollResp
{
    float3 vel;
    uint   flagsAdd;
    uint   kill;
};

struct CollResult
{
    uint   hit;
    float3 pos;
    float3 vel;
    uint   flagsAdd;
    uint   kill;
};

// ---------------------------------------------------------------------------
// (1) 純ロジック
// ---------------------------------------------------------------------------

// 5 タップの法線（中心、±x、±y）。軸ごとに、深度の差が小さい側を選んで、ワールドの位置の差を作り、外積する
// （Turanszki 2019 "Improved normal reconstruction from depth"）。段の縁で、深度が飛んだ側の標本を混ぜない。
// z は線形のビュー深度。toCam は面からカメラへ向かう向き（法線をカメラ側へ揃える）。空の画素は z を巨大にして呼ぶこと。
float3 CollNormalFrom5(float3 pc, float3 pxm, float3 pxp, float3 pym, float3 pyp,
                       float zc, float zxm, float zxp, float zym, float zyp, float3 toCam)
{
    float3 dx = abs(zxp - zc) < abs(zxm - zc) ? (pxp - pc) : (pc - pxm);
    float3 dy = abs(zyp - zc) < abs(zym - zc) ? (pyp - pc) : (pc - pym);
    float3 n = cross(dx, dy);
    float l2 = dot(n, n);
    if (l2 < 1.0e-20f) return toCam;   // 退化（標本が片側しか無い等）: カメラ向きの法線にして、当たりだけは成立させる
    n = n * rsqrt(l2);
    if (dot(n, toCam) < 0.0f) n = float3(0.0f, 0.0f, 0.0f) - n;
    return n;
}

// 応答。v は衝突の直前の速度、n は面の法線（カメラ側）。
//   バウンス: v·n < 0 のとき v' = vt * (1 - 摩擦) - vn * 反発。|v'| < 静止の速さ かつ n.y > 0.7 なら静止（速度 0、resting を立てる）。
//   止まる  : 速度 0、resting を立てる（壁にも張り付く）。 消す: kill。
// 一度でも当たったら collided を立てる（v·n >= 0 の接触でも立てる）。
CollResp CollRespond(float3 v, float3 n, CollParams cp)
{
    CollResp o;
    o.vel = v;
    o.flagsAdd = kFlagCollided;
    o.kill = 0u;
    if (cp.response == kCollRespKill) { o.kill = 1u; return o; }
    const float vnLen = dot(v, n);
    if (vnLen < 0.0f)
    {
        const float3 vn = n * vnLen;
        const float3 vt = v - vn;
        if (cp.response == kCollRespStop)
        {
            o.vel = float3(0.0f, 0.0f, 0.0f);
            o.flagsAdd = o.flagsAdd | kFlagResting;
        }
        else
        {
            const float3 nv = vt * (1.0f - cp.friction) - vn * cp.restitution;
            if (dot(nv, nv) < cp.restSpeed * cp.restSpeed && n.y > 0.7f)
            {
                o.vel = float3(0.0f, 0.0f, 0.0f);
                o.flagsAdd = o.flagsAdd | kFlagResting;
            }
            else
            {
                o.vel = nv;
            }
        }
    }
    return o;
}

// 平面（n·p + d = 0。n の向きが自由な側）。粒子の中心が r より内側に入ったら押し戻して応答する。
CollResult CollPlaneHit(float3 pos, float3 vel, float r, float3 n, float d, CollParams cp)
{
    CollResult o;
    o.hit = 0u;
    o.pos = pos;
    o.vel = vel;
    o.flagsAdd = 0u;
    o.kill = 0u;
    const float dist = dot(n, pos) + d;
    if (dist >= r) return o;
    o.hit = 1u;
    o.pos = pos + n * (r - dist + kCollSkin);
    const CollResp rs = CollRespond(vel, n, cp);
    o.vel = rs.vel;
    o.flagsAdd = rs.flagsAdd;
    o.kill = rs.kill;
    return o;
}

// 面が「粒子を支えている」か（resting の粒子が積分を飛ばしてよいか）。面が粒子の少し後ろ（2r + 2cm 以内）にあり、
// 面より手前（カメラ側）に厚みを超えて飛び出していないとき true。
uint CollStillSupported(CollSample s, float r, CollParams cp)
{
    if (s.valid == 0u) return 0u;
    const float gap = s.zs - s.zp;
    return (gap < 2.0f * r + 0.02f && gap > 0.0f - cp.thickness) ? 1u : 0u;
}

float3 CollSweepAt(float3 p0, float3 p1, uint i, uint n)
{
    if (i >= n) return p1;
    const float t = float(i) / float(n);
    return p0 + (p1 - p0) * t;
}

// 掃引。p0 → p1 を n 点に分けて手前から順に調べる。
//   当たり: zs < zp + r かつ zp - r < zs + 厚み。
//   すり抜け対策: 前の標本が面の手前にいたなら、そこからこの標本までに進んだ視線方向の距離だけ、厚みを足す
//   （1 ステップで厚みより長く動く火花が、薄い面を抜けない。面の後ろを横切るだけの粒子は、距離が離れていて足しても届かないので当たらない）。
// 当たったら、面の点 + n * (r + 1mm) に戻して応答する。
CollSample CollFetch(float3 wp);
CollSurf   CollSurface(CollSample s, float3 wp);

CollResult CollSweep(float3 p0, float3 p1, float3 v, float r, CollParams cp, uint nSub)
{
    CollResult o;
    o.hit = 0u;
    o.pos = p1;
    o.vel = v;
    o.flagsAdd = 0u;
    o.kill = 0u;

    uint  prevFront = 0u;
    float prevZp = 0.0f;
    const CollSample s0 = CollFetch(p0);
    if (s0.valid != 0u)
    {
        prevFront = (s0.zs >= s0.zp + r) ? 1u : 0u;
        prevZp = s0.zp;
    }
    const uint n = nSub < 1u ? 1u : nSub;
    for (uint i = 1u; i <= n; ++i)
    {
        const float3 pos = CollSweepAt(p0, p1, i, n);
        const CollSample s = CollFetch(pos);
        if (s.valid == 0u) { prevFront = 0u; continue; }
        const float travel = prevFront != 0u ? max(0.0f, s.zp - prevZp) : 0.0f;
        const bool penetrating = s.zs < s.zp + r;
        if (penetrating && (s.zp - r < s.zs + cp.thickness + travel))
        {
            const CollSurf surf = CollSurface(s, pos);
            o.hit = 1u;
            o.pos = surf.spos + surf.n * (r + kCollSkin);
            const CollResp rs = CollRespond(v, surf.n, cp);
            o.vel = rs.vel;
            o.flagsAdd = rs.flagsAdd;
            o.kill = rs.kill;
            return o;
        }
        prevFront = penetrating ? 0u : 1u;
        prevZp = s.zp;
    }
    return o;
}

// ---------------------------------------------------------------------------
// (2) 資源の部分（HLSL だけ）
// ---------------------------------------------------------------------------
#ifdef __HLSL_VERSION

// シミュレーションの主ビュー（b1。ルート CBV。フレームに 1 回アップロードする 3 本のリング）。src/renderer/vfx/VfxSystem.cpp の SimViewCB と一致させること（208B）。
cbuffer SimViewCB : register(b1)
{
    float4x4 svViewProj;       // ジッタ無し。転置済み（mul(float4(p, 1), M)）
    float4x4 svInvViewProj;    // 転置済み
    float4   svViewRowZ;       // dot(svViewRowZ, float4(p, 1)) = 線形のビュー深度
    float4   svScreen;         // W, H, 1/W, 1/H（深度バッファの大きさ）
    uint4    svU;              // x = 深度の SRV 番号, y = bit0: 深度あり, bit1: 正射
    float4   svNF;             // x = near, y = far, z = projA, w = projB（透視は d = A + B / z、正射は d = A * z + B）
    float4   svCam;            // xyz = カメラ位置, w = sortFar（D2 のソートの深度の範囲 = min(projFar, 2000m)）
};

float CollLinearZ(float d)
{
    if ((svU.y & 2u) != 0u) return abs(svNF.z) > 1.0e-12f ? (d - svNF.w) / svNF.z : 0.0f;
    const float den = d - svNF.z;
    return abs(den) > 1.0e-9f ? svNF.w / den : 1.0e30f;
}

float3 CollUnproject(int2 px, float d)
{
    const float2 ndc = float2((float(px.x) + 0.5f) * svScreen.z * 2.0f - 1.0f, 1.0f - (float(px.y) + 0.5f) * svScreen.w * 2.0f);
    const float4 w = mul(float4(ndc.x, ndc.y, d, 1.0f), svInvViewProj);
    return w.xyz / w.w;
}

CollSample CollFetch(float3 wp)
{
    CollSample s;
    s.valid = 0u; s.zs = 0.0f; s.zp = 0.0f; s.px = 0; s.py = 0;
    if ((svU.y & 1u) == 0u) return s;
    const float4 wp4 = float4(wp.x, wp.y, wp.z, 1.0f);
    const float zv = dot(svViewRowZ, wp4);
    if (zv <= svNF.x) return s;                       // near より手前（カメラの後ろを含む）
    const float4 clip = mul(wp4, svViewProj);
    if (clip.w <= 0.0f) return s;
    const float2 ndc = clip.xy / clip.w;
    const float2 pix = float2(ndc.x * 0.5f + 0.5f, 0.5f - ndc.y * 0.5f) * svScreen.xy;
    if (pix.x < 0.0f || pix.y < 0.0f || pix.x >= svScreen.x || pix.y >= svScreen.y) return s;   // 画面の外は通過させる
    const int2 px = int2(pix);
    Texture2D<float> depth = ResourceDescriptorHeap[svU.x];
    const float d = depth.Load(int3(px, 0));
    if (d >= 1.0f) return s;                          // 空
    s.valid = 1u; s.zs = CollLinearZ(d); s.zp = zv; s.px = px.x; s.py = px.y;
    return s;
}

CollSurf CollSurface(CollSample smp, float3 wp)
{
    const int2 c = int2(smp.px, smp.py);
    const int2 hi = int2(int(svScreen.x) - 1, int(svScreen.y) - 1);
    Texture2D<float> depth = ResourceDescriptorHeap[svU.x];
    const int2 tap[5] = { c, clamp(c + int2(-1, 0), int2(0, 0), hi), clamp(c + int2(1, 0), int2(0, 0), hi),
                          clamp(c + int2(0, -1), int2(0, 0), hi), clamp(c + int2(0, 1), int2(0, 0), hi) };
    float  z[5];
    float3 w[5];
    for (int i = 0; i < 5; ++i)
    {
        const float d = depth.Load(int3(tap[i], 0));
        if (d >= 1.0f) { z[i] = 1.0e30f; w[i] = float3(0.0f, 0.0f, 0.0f); }   // 空は選ばれない（差が巨大）
        else           { z[i] = CollLinearZ(d); w[i] = CollUnproject(tap[i], d); }
    }
    for (int j = 1; j < 5; ++j) if (z[j] > 1.0e29f) w[j] = w[0];
    CollSurf o;
    o.spos = w[0];
    const float3 toCam = (svU.y & 2u) != 0u ? float3(0.0f, 0.0f, 0.0f) - svViewRowZ.xyz : normalize(svCam.xyz - w[0]);
    o.n = CollNormalFrom5(w[0], w[1], w[2], w[3], w[4], z[0], z[1], z[2], z[3], z[4], toCam);
    return o;
}

// 線分 p0 → p1 の分割数。画面へ投影した長さが 2px を超えたら、2px ごとに最大 maxSub まで。
uint CollSubdivisions(float3 p0, float3 p1, uint maxSub)
{
    if (maxSub <= 1u || (svU.y & 1u) == 0u) return 1u;
    const float4 c0 = mul(float4(p0.x, p0.y, p0.z, 1.0f), svViewProj);
    const float4 c1 = mul(float4(p1.x, p1.y, p1.z, 1.0f), svViewProj);
    if (c0.w <= 1.0e-4f || c1.w <= 1.0e-4f) return 1u;
    const float2 d = (c1.xy / c1.w - c0.xy / c0.w) * 0.5f * svScreen.xy;
    const float len = length(d);
    if (len <= 2.0f) return 1u;
    return min(maxSub, (uint)ceil(len * 0.5f));
}

// shape depthSurface（init）: 放出体のローカルの箱（半寸法 hext）を画面へ投影した矩形の中の画素を乱数で選び、
// 深度からワールドの位置を戻す。箱の外、または空なら 0 を返す（その粒子は出さない）。乱数は (seed, id) のハッシュだけ。
//   r0..r2 = 放出体のローカル→ワールド（行 i = (m_i0, m_i1, m_i2, 平行移動 i)）。lpos = 箱の中のローカル位置、nLocal = 面の法線のローカル。
uint DepthSurfaceSample(uint seed, uint id, float4 r0, float4 r1, float4 r2, float3 hext, out float3 lpos, out float3 nLocal)
{
    lpos = float3(0.0f, 0.0f, 0.0f);
    nLocal = float3(0.0f, 1.0f, 0.0f);
    if ((svU.y & 1u) == 0u) return 0u;

    // 箱を投影した矩形（カメラの後ろに角があれば画面全体）
    float2 lo = float2(1.0e30f, 1.0e30f), hi = float2(-1.0e30f, -1.0e30f);
    bool wholeScreen = false;
    for (uint k = 0u; k < 8u; ++k)
    {
        const float3 l = float3((k & 1u) != 0u ? hext.x : -hext.x, (k & 2u) != 0u ? hext.y : -hext.y, (k & 4u) != 0u ? hext.z : -hext.z);
        const float4 w4 = float4(dot(r0.xyz, l) + r0.w, dot(r1.xyz, l) + r1.w, dot(r2.xyz, l) + r2.w, 1.0f);
        const float zv = dot(svViewRowZ, w4);
        const float4 clip = mul(w4, svViewProj);
        if (zv <= svNF.x || clip.w <= 1.0e-4f) { wholeScreen = true; break; }
        const float2 pix = float2(clip.x / clip.w * 0.5f + 0.5f, 0.5f - clip.y / clip.w * 0.5f) * svScreen.xy;
        lo = min(lo, pix); hi = max(hi, pix);
    }
    if (wholeScreen) { lo = float2(0.0f, 0.0f); hi = svScreen.xy; }
    lo = max(lo, float2(0.0f, 0.0f));
    hi = min(hi, svScreen.xy);
    if (hi.x <= lo.x || hi.y <= lo.y) return 0u;

    const float2 uv = float2(Hash01(seed, id, 300u), Hash01(seed, id, 301u));
    const int2 hiPx = int2(int(svScreen.x) - 1, int(svScreen.y) - 1);
    const int2 px = clamp(int2(lerp(lo, hi, uv)), int2(0, 0), hiPx);
    Texture2D<float> depth = ResourceDescriptorHeap[svU.x];
    const float d = depth.Load(int3(px, 0));
    if (d >= 1.0f) return 0u;                                  // 空

    const float3 world = CollUnproject(px, d);
    const float3 rel = world - float3(r0.w, r1.w, r2.w);
    // 3x3 の逆行列（余因子）。回転・拡大縮小・せん断のどれでも戻せる
    const float3 a = r0.xyz, b = r1.xyz, c = r2.xyz;
    const float3 cb = cross(b, c);
    const float det = dot(a, cb);
    if (abs(det) < 1.0e-12f) return 0u;
    const float3 inv0 = cb / det, inv1 = cross(c, a) / det, inv2 = cross(a, b) / det;   // 逆行列の列 0, 1, 2
    const float3 local = inv0 * rel.x + inv1 * rel.y + inv2 * rel.z;
    if (abs(local.x) > hext.x || abs(local.y) > hext.y || abs(local.z) > hext.z) return 0u;   // 箱の外

    CollSample smp;
    smp.valid = 1u; smp.zs = 0.0f; smp.zp = 0.0f; smp.px = px.x; smp.py = px.y;
    const CollSurf surf = CollSurface(smp, world);
    // 法線のローカル化: ワールド = M * ローカル なので、ローカル = M^-1 * n
    const float3 nl = inv0 * surf.n.x + inv1 * surf.n.y + inv2 * surf.n.z;
    const float nl2 = dot(nl, nl);
    lpos = local;
    nLocal = nl2 > 1.0e-12f ? nl * rsqrt(nl2) : float3(0.0f, 1.0f, 0.0f);
    return 1u;
}

#endif   // __HLSL_VERSION

#endif   // UNO_VFX_COLLISION_HLSLI
