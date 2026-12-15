#ifndef LTC_HLSLI
#define LTC_HLSLI
// ===========================================================================
// Ltc.hlsli（W3-C4 / LS-06）: LTC（Linearly Transformed Cosines）による面光源（矩形 + バーンドア / 円盤 / チューブ）の直接光。
//   ★UNO_SHADING_V2 の .cso の中だけで include される（Lighting.hlsli の UnoBrdfCtx の後。V1 の .cso には 1 命令も入らない）。
//   表: t35 の Texture2DArray<float4> 64x64 x 2（assets/engine/ltc/ltc_ggx_v2.dds。tools/gen/ltc_fit.py の自作フィット）。
//     [0] = (a, b, c, d)  逆行列 invM = [[a,0,b],[0,1,0],[c,0,d]]（局所フレーム。Z = N、X = V の接平面成分、Y = cross(N, X)）
//     [1] = (A, B, 0, 0)  鏡面アルベドの分解（F0 * A + F90 * B）
//     引数 (roughness 知覚値, NoV)。テクセル x = r * 63、y = sqrt(1 - NoV) * 63。双線形は Load で手書き（サンプラを要らなくする）。
//   式の写し元（Python の参照）: ltc_fit.py の ltc_eval_polygon（地平線を厳密に切る）、lut_lookup、ltc_eval_disk / ltc_eval_line。
//   LightGPU の欄の読み替え: renderer/AreaLightPacking.h の先頭の表。
//   手法: Heitz, Dupuy, Hill, Neubelt, "Real-Time Polygonal-Light Shading with Linearly Transformed Cosines", SIGGRAPH 2016 の論文の文章と式
//         （公開コード・公開の表は読んでいない）。バーンドアは 2D の線分の幾何（BarnClipAxis。renderer/AreaLightPacking.h と同じ式）。
// ===========================================================================

Texture2DArray<float4> g_ltcLut : register(t35);

#define UNO_LTC_SIZE   64
#define UNO_LTC_MAXV   16
#define UNO_LTC_PI     3.14159265358979

// 双線形（CLAMP）。slice: 0 = invM、1 = (A, B)。
float4 UnoLtcFetch(uint slice, float2 xy)
{
    const float2 p  = clamp(xy, 0.0, UNO_LTC_SIZE - 1.0);
    const float2 f0 = floor(p);
    const float2 fr = p - f0;
    const int2 i0 = int2(f0);
    const int2 i1 = min(i0 + 1, UNO_LTC_SIZE - 1);
    const float4 a = g_ltcLut.Load(int4(i0.x, i0.y, slice, 0));
    const float4 b = g_ltcLut.Load(int4(i1.x, i0.y, slice, 0));
    const float4 c = g_ltcLut.Load(int4(i0.x, i1.y, slice, 0));
    const float4 d = g_ltcLut.Load(int4(i1.x, i1.y, slice, 0));
    return lerp(lerp(a, b, fr.x), lerp(c, d, fr.x), fr.y);
}

// 辺 (v1 -> v2)（単位ベクトル）のベクトル形状係数の z 成分 = acos(v1.v2) * normalize(v1 x v2).z
float UnoLtcEdgeZ(float3 v1, float3 v2)
{
    const float3 cr = cross(v1, v2);
    const float  s  = length(cr);
    const float  d  = clamp(dot(v1, v2), -1.0, 1.0);
    return (s > 1.0e-7) ? acos(d) * cr.z / s : 0.0;
}

// 局所フレームの多角形 pl[0..n)（n <= UNO_LTC_MAXV - 2）を invM（abcd）で変換し、地平線（z = 0）で厳密に切って、
// 余弦重みの形状係数 Σ edge.z / (2π) を返す（符号つき。表から見ると正、裏から見ると負）。ltc_fit.py の ltc_eval_polygon と同じ手順。
float UnoLtcPolygon(float3 pl[UNO_LTC_MAXV], uint n, float4 abcd)
{
    float3 q[UNO_LTC_MAXV];
    [unroll] for (uint i = 0; i < UNO_LTC_MAXV; ++i) q[i] = 0.0;
    [loop] for (uint k = 0; k < n; ++k)
    {
        const float3 p = pl[k];
        q[k] = float3(abcd.x * p.x + abcd.y * p.z, p.y, abcd.z * p.x + abcd.w * p.z);
    }
    // Sutherland-Hodgman（z >= 0 を残す）。最大 n + 1 頂点（凸多角形は半空間で 1 頂点しか増えない）。
    float3 c[UNO_LTC_MAXV];
    [unroll] for (uint j = 0; j < UNO_LTC_MAXV; ++j) c[j] = 0.0;
    uint m = 0;
    [loop] for (uint e = 0; e < n; ++e)
    {
        const float3 a = q[e];
        const float3 b = q[(e + 1 == n) ? 0 : e + 1];
        const bool ia = a.z >= 0.0, ib = b.z >= 0.0;
        if (ia) { c[m] = a; ++m; }
        if (ia != ib) { c[m] = lerp(a, b, a.z / (a.z - b.z)); ++m; }
    }
    if (m < 3) return 0.0;
    [loop] for (uint v = 0; v < m; ++v) c[v] = normalize(c[v]);
    float fz = 0.0;
    [loop] for (uint w = 0; w < m; ++w) fz += UnoLtcEdgeZ(c[w], c[(w + 1 == m) ? 0 : w + 1]);
    return fz * (0.5 / UNO_LTC_PI);
}

// バーンドア（rect）: 片軸の見える区間 [lo, hi]。h = 半幅、p = 点の横位置、pz = 面からの高さ、angle = 板の開き角（法線から外へ、rad）、len = 板の長さ。
//   renderer/AreaLightPacking.h の arealight::BarnClipAxis と同じ式。
float UnoLtcBarnSide(float h, float q, float pz, float tanA, float cosA, float len)
{
    const float zc = min(len * cosA, pz);
    const float xd = h + zc * tanA;
    if (zc >= pz * 0.999) return (q <= xd) ? h : -h * 2.0;
    const float t = zc / pz;
    return min(h, (xd - q * t) / (1.0 - t));
}
float2 UnoLtcBarnAxis(float h, float p, float pz, float angle, float len)
{
    if (len <= 0.0 || pz <= 1.0e-5) return float2(-h, h);
    const float s = sin(angle), c = cos(angle);
    const float tanA = s / max(c, 1.0e-4);
    return float2(-UnoLtcBarnSide(h, -p, pz, tanA, c, len), UnoLtcBarnSide(h, p, pz, tanA, c, len));
}

// 面光源 1 灯ぶん（type 2 = rect / 3 = disk / 4 = tube）。P = 着目点、戻り = 出射放射輝度（BRDF * cos * 光の積分。呼び出し側が窓を掛ける）。
//   拡散 = albedo (1 - metallic) (1 - 鏡面アルベド) * Lambert の形状係数（LTC の恒等形）。EON のアルベド比は掛けない（W3 の省略。docs/SHADING_V2.md §11）。
//   鏡面 = (F0 A + F90 B) * LTC の形状係数 * マルチスキャッタ補償。異方性 / シーン / クリアコートは評価しない（面光源には乗らない）。
float3 UnoShadeAreaLightV2(ClusterLight L, float3 N, float3 V, float3 P, UnoBrdfCtx bc)
{
    const float NoV = clamp(dot(N, V), 1.0e-4, 1.0);
    // 局所フレーム
    float3 T1 = V - N * dot(V, N);
    const float t1l = length(T1);
    T1 = (t1l > 1.0e-5) ? (T1 / t1l) : ((abs(N.z) < 0.99) ? normalize(cross(float3(0, 0, 1), N)) : float3(1, 0, 0));
    const float3 T2 = cross(N, T1);

    // 光のフレーム
    const float3 ln = L.direction;
    const float3 lr = L.axisRight;
    const float3 lu = cross(ln, lr);
    const float  hx = L.cosInner;
    const float  hy = abs(L.cookieTanOuter);
    const float3 rel = L.position - P;                     // 着目点から中心へ
    const float3 pl  = -rel;                               // 光の中心から見た着目点
    const float  px = dot(pl, lr), py = dot(pl, lu), pz = dot(pl, ln);

    // 多角形（着目点基準 -> 局所フレームの座標）。表から見て正になる巻き（-,-）（-,+）（+,+）（+,-）。
    float3 poly[UNO_LTC_MAXV];
    [unroll] for (uint i = 0; i < UNO_LTC_MAXV; ++i) poly[i] = 0.0;
    uint n = 0;
    bool twoSided = false;
    if (L.type < 2.5)   // rect（バーンドア）
    {
        float2 rx = float2(-hx, hx), ry = float2(-hy, hy);
        if (L.cookieStrength > 0.0)
        {
            rx = UnoLtcBarnAxis(hx, px, pz, L.iesIndex, L.cookieStrength);
            ry = UnoLtcBarnAxis(hy, py, pz, L.iesIndex, L.cookieStrength);
            if (rx.y <= rx.x || ry.y <= ry.x) return 0.0;
        }
        const float3 w0 = rel + lr * rx.x + lu * ry.x;
        const float3 w1 = rel + lr * rx.x + lu * ry.y;
        const float3 w2 = rel + lr * rx.y + lu * ry.y;
        const float3 w3 = rel + lr * rx.y + lu * ry.x;
        poly[0] = w0; poly[1] = w1; poly[2] = w2; poly[3] = w3;
        n = 4;
    }
    else if (L.type < 3.5)   // disk（12 角形。面積を揃える半径補正 1/sqrt(sin(2π/n)/(2π/n))）
    {
        const float rad = hx / 0.9770;
        [unroll] for (uint k = 0; k < 12; ++k)
        {
            const float a = -(float)k * (2.0 * UNO_LTC_PI / 12.0);   // 表から見て正になる向き
            poly[k] = rel + (lr * cos(a) + lu * sin(a)) * rad;
        }
        n = 12;
    }
    else   // tube: 点から見て正対する細い矩形（長さ 2 hx、幅 2 radius）。全方向に光るので符号は絶対値
    {
        const float3 axis = lr * hx;
        float3 side = cross(axis, rel);
        const float sl = length(side);
        side = (sl > 1.0e-6) ? side / sl * max(L._pad, 1.0e-3) : lu * max(L._pad, 1.0e-3);
        poly[0] = rel - axis - side; poly[1] = rel - axis + side; poly[2] = rel + axis + side; poly[3] = rel + axis - side;
        n = 4;
        twoSided = true;
    }
    // 局所フレームへ
    [loop] for (uint v = 0; v < n; ++v)
        poly[v] = float3(dot(T1, poly[v]), dot(T2, poly[v]), dot(N, poly[v]));

    // 表の引き
    const float r = saturate(bc.roughness);
    const float2 xy = float2(r, sqrt(saturate(1.0 - NoV))) * (UNO_LTC_SIZE - 1.0);
    const float4 abcd = UnoLtcFetch(0, xy);
    const float2 AB   = UnoLtcFetch(1, xy).xy;

    float fSpec = UnoLtcPolygon(poly, n, abcd);
    float fDiff = UnoLtcPolygon(poly, n, float4(1, 0, 0, 1));
    if (twoSided) { fSpec = abs(fSpec); fDiff = abs(fDiff); }
    fSpec = max(fSpec, 0.0);
    fDiff = max(fDiff, 0.0);

    const float3 specAlb = bc.F0 * AB.x + bc.F90 * AB.y;
    const float3 spec = specAlb * fSpec * bc.msComp;
    const float3 diff = bc.albedo * (1.0 - bc.metallic) * saturate(1.0 - specAlb) * fDiff;
    return (diff + spec) * L.color;
}

#endif // LTC_HLSLI
