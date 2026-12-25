// FxShield.hlsli - シールド（FxShieldShell / Lens / Plates / Glass / Floor）の共通部。自作。
//   球を正二十面体の面ごとの三角格子で小さな六角に割る。画素側（ShCell）と板の頂点側（ShPlate）が同じ格子を使うので、板がはまった所に線が合う。
//   5 つのレイヤーは同じ p0〜p5 を使う（意味は下の 1 か所だけ）。start は 0 にそろえる。
//     p0 = 半径 m, 面の 1 辺を割る数（六角の数 = 10 x 数^2 + 2）, 組み上がる秒, 砕ける秒
//     p1 = 被弾 1: 向き xyz（ローカル）, 時刻 秒（負 = なし）   p2 = 被弾 2: 同じ
//     p3 = 波の速さ（ラジアン/秒）, 砕ける前にひびが走る秒, 線の太さ（六角の幅に対する割合）, 破片の飛ぶ速さ m/秒
//     p4 = 当たった所の熱い色 rgb, 屈折でずらす量 m   p5 = 床の高さ m（ローカル）, 板の厚み m（0 = 1 枚。FxShieldPlates だけが使う。表・裏・断面 2 枚の 4 組になる）, 0, 0
//     p6 = とどめの被弾: 向き xyz, 時刻 秒（砕ける時刻 - p3.y にそろえる。ひびも破裂もここから広がる）
#ifndef UNO_FX_SHIELD_HLSLI
#define UNO_FX_SHIELD_HLSLI
#include "FxMagic.hlsli"

static const float3 SH_V5 = float3(0.52573111212f, 0.0f, 0.85065080835f), SH_V3 = float3(0.0f, 0.35682208977f, 0.93417235896f);
static const float  SH_DOT = 0.79465447229f;                  // 面の中心と頂点の内積
static const float  SH_L = 1.32316907f;                       // 面（中心までの距離 1）の 1 辺

struct ShHex { float3 c; float d; float2 g; float hash; };    // c = 六角の中心の向き, d = 縁までの距離（六角の半幅 = 1）, g = 中心からの位置（半幅 = 1）

ShHex ShCell(float3 p, float n)
{
    const float3 n3 = float3(-0.5f, -0.80901699437f, 0.30901699437f);
    float3 q = p, mx = float3(1, 0, 0), my = float3(0, 1, 0), mz = float3(0, 0, 1);
    [unroll] for (int k = 0; k < 6; ++k)                      // 鏡で 1 つの三角形へ畳む（FxHexShield と同じ畳み方）
    {
        if (q.x < 0.0f) { q.x = -q.x; mx.x = -mx.x; my.x = -my.x; mz.x = -mz.x; }
        if (q.y < 0.0f) { q.y = -q.y; mx.y = -mx.y; my.y = -my.y; mz.y = -mz.y; }
        const float t = min(dot(q, n3), 0.0f);
        q -= 2.0f * t * n3;
        if (t < 0.0f) { mx -= 2.0f * dot(mx, n3) * n3; my -= 2.0f * dot(my, n3) * n3; mz -= 2.0f * dot(mz, n3) * n3; }
    }
    const float3 O = SH_V5 / SH_DOT, ey = float3(0.0f, 0.93417235896f, -0.35682208977f);
    const float3 P = q / max(dot(q, SH_V3), 0.2f) - O;
    const float  s = SH_L / n; const float2 r = float2(s, s * 1.7320508f), u = float2(P.x, dot(P, ey));
    const float2 a = u - r * round(u / r), b = u - r * (round(u / r - 0.5f) + 0.5f), g = dot(a, a) < dot(b, b) ? a : b, cc = u - g;
    const float3 c = normalize(O + float3(cc.x, 0, 0) + ey * cc.y);
    ShHex o;
    o.g = g * (2.0f / s);
    o.d = 1.0f - max(abs(o.g.x), max(abs(dot(o.g, float2(0.5f, 0.8660254f))), abs(dot(o.g, float2(0.5f, -0.8660254f)))));
    o.c = float3(dot(mx, c), dot(my, c), dot(mz, c));
    const int3 h = int3(round(o.c * 90.0f));
    o.hash = FxHash2(int2(h.x * 263 + h.y, h.z));
    return o;
}

// ---- 板 1 枚（instance）: 面 f の格子点 (i, j)。辺と頂点で重なる点は、番号の小さい面だけが持つ ----
float3 ShFace(uint f)     // 面の中心の向き（20 個）
{
    const float G = 1.61803398875f, H = 0.61803398875f; const float3 sg = float3(f & 1u ? -1.0f : 1.0f, f & 2u ? -1.0f : 1.0f, f & 4u ? -1.0f : 1.0f);
    if (f < 8u) return sg * 0.57735026919f;
    const uint k = (f - 8u) / 4u; const float3 v = float3(0.0f, H * sg.x, G * sg.y) * 0.57735026919f;
    return k == 0u ? v : k == 1u ? v.zxy : v.yzx;
}
float3 ShVert(uint i)     // 頂点（12 個）
{
    const float3 v = float3((i & 1u ? -1.0f : 1.0f) * 0.52573111212f, 0.0f, (i & 2u ? -1.0f : 1.0f) * 0.85065080835f);
    const uint k = i / 4u; return k == 0u ? v : k == 1u ? v.zxy : v.yzx;
}
struct ShPlateGeo { bool ok; float3 c; float3 k0; float3 k1; float hash; };   // 中心, 角 2 つ（球の上の向き）
ShPlateGeo ShPlate(uint id, uint wedge)
{
    ShPlateGeo o = (ShPlateGeo)0;
    const uint n = uint(gP[0].y + 0.5f), per = (n + 1u) * (n + 2u) / 2u, f = id / per; uint k = id % per;
    if (f >= 20u) return o;
    uint row = 0u; [loop] while (k >= n + 1u - row) { k -= n + 1u - row; ++row; }
    const float3 N = ShFace(f); float3 v[3] = { N, N, N }; uint m = 0u;
    [loop] for (uint i = 0u; i < 12u && m < 3u; ++i) { const float3 w = ShVert(i); if (dot(w, N) > 0.7f) { v[m] = w; ++m; } }
    const float fi = float(row) / float(n), fj = float(k) / float(n);
    const float3 C = v[0] * fi + v[1] * fj + v[2] * (1.0f - fi - fj);
    const float own = dot(normalize(C), N);
    [loop] for (uint g = 0u; g < f; ++g) if (dot(normalize(C), ShFace(g)) > own - 1e-4f) return o;
    const float3 e1 = (v[0] - v[2]) / float(n), e2 = (v[1] - v[2]) / float(n);
    const float3 d[6] = { e1, e2, e2 - e1, -e1, -e2, e1 - e2 };
    o.ok = true; o.c = normalize(C);
    o.k0 = normalize(C + (d[wedge % 6u] + d[(wedge + 1u) % 6u]) / 3.0f);
    o.k1 = normalize(C + (d[(wedge + 1u) % 6u] + d[(wedge + 2u) % 6u]) / 3.0f);
    const int3 h = int3(round(o.c * 90.0f));
    o.hash = FxHash2(int2(h.x * 263 + h.y, h.z));
    return o;
}

// ---- 時刻 ----
float ShLand(float3 c, float hash)      // 板がはまる時刻: 下から、巻き上がるように
{
    const float a = atan2(c.z, c.x + 1e-6f) / FX_TAU + 0.5f, up = 0.5f + 0.5f * c.y;
    return gP[0].z * (0.22f + 0.62f * up + 0.10f * a + 0.06f * hash);
}
// 被弾の波。x = 輪, y = 当たった所の熱, z = 輪が通ったあとの残り, w = 当たった点からの角度
float4 ShHit(float4 h, float3 n)
{
    const float t = gTime.x - h.w; const float3 ax = normalize(h.xyz + float3(0, 1e-4f, 0));
    const float th = acos(clamp(dot(n, ax), -1.0f, 1.0f));
    if (h.w < 0.0f || t < 0.0f || t > 1.7f) return float4(0, 0, 0, th);
    const float fr = gP[3].x * 0.52f * (1.0f - exp(-t / 0.52f)) + 0.05f, w = 0.13f + 0.10f * t;   // 速く出て、粘る
    const float ring = FxBell((th - fr) / w) * exp(-1.5f * t) + 0.40f * FxBell((th - fr * 0.62f) / (w * 0.6f)) * exp(-2.4f * t);
    return float4(ring, exp(-th * th * 17.0f) * exp(-8.5f * max(t - 0.033f, 0.0f)), smoothstep(fr, fr - 0.7f, th) * exp(-th * 0.9f) * exp(-4.2f * t), th);
}
float4 ShHits(float3 n) { const float4 a = ShHit(gP[1], n), b = ShHit(gP[2], n), c = ShHit(gP[6], n); return float4(a.xyz + b.xyz + c.xyz * 1.35f, c.w); }
float ShRand(uint id, uint salt) { return float(FxPcg(FxPcg(id + salt * 0x9E3779B9u) ^ 0x51ED27u) >> 8) * (1.0f / 16777216.0f); }   // レイヤーをまたいで同じ数（FxRand はレイヤーごとに種が違い、板と屈折の場所がずれる）
// 明るい場面ほど 1。昼は光を足しても見えないので、膜と板の色を濃くする
float ShDay() { return smoothstep(0.25f, 1.1f, dot(FxAmbient(float3(0, 1, 0)) + gSunCol.rgb * (gSunDir.w * 0.3f), 0.333f)); }
// 球の上の 1 画素（向きの単位）。fwidth は三角形の継ぎ目の画素で乱れるので使わない
float ShPx(FxV2P i, float mu) { return FxPxWorld(i.viewZ) / max(gP[0].x * gLook.w, 1e-3f) * (0.55f + 0.45f / max(abs(mu), 0.12f)); }
// ひびで分かれる大きな塊: 球の上のボロノイ。画素側はひびの線に、頂点側はどの塊で飛ぶかに使う
struct ShChunk { float3 c; float e; float hash; };       // 塊の中心（格子の座標）, 境目までの距離, 乱数
static const float SH_CH = 2.7f;
ShChunk ShChunkAt(float3 n, float ch)       // ch = 細かさ（球の単位での、塊の数の密度）
{
    const float3 w = float3(sin(n.y * 7.0f + n.z * 5.0f), sin(n.z * 8.0f + n.x * 6.0f), sin(n.x * 7.0f - n.y * 6.0f)) * 0.07f + float3(sin(n.z * 23.0f), sin(n.x * 21.0f), sin(n.y * 22.0f)) * 0.025f;
    const float3 p = n * ch + w * (1.5f * ch / SH_CH), ip = floor(p); float f1 = 9.0f, f2 = 9.0f; float3 c1 = 0.0f, c2 = 0.0f;
    [unroll] for (int x = -1; x <= 1; ++x) [unroll] for (int y = -1; y <= 1; ++y) [unroll] for (int z = -1; z <= 1; ++z)
    {
        const float3 g = ip + float3(x, y, z); const int3 q = int3(g);
        const float3 o = g + float3(FxHash2(int2(q.x * 31 + q.y, q.z)), FxHash2(int2(q.x * 31 + q.y, q.z + 517)), FxHash2(int2(q.x * 31 + q.y + 911, q.z)));
        const float d = dot(o - p, o - p);
        if (d < f1) { f2 = f1; c2 = c1; f1 = d; c1 = o; } else if (d < f2) { f2 = d; c2 = o; }
    }
    ShChunk k; k.c = c1; k.e = (f2 - f1) / max(length(c1 - c2), 1e-3f) * 0.5f; k.hash = FxHash2(int2(int(c1.x * 911.0f), int(c1.y * 733.0f + c1.z * 377.0f)));
    return k;
}
ShChunk ShChunkOf(float3 n) { return ShChunkAt(n, SH_CH); }
// 塊の境目までの正確な距離（2 番目に近い点が入れ替わる所でも、線の太さが跳ねない）
float ShChunkEdge(float3 n)
{
    const float3 w = float3(sin(n.y * 7.0f + n.z * 5.0f), sin(n.z * 8.0f + n.x * 6.0f), sin(n.x * 7.0f - n.y * 6.0f)) * 0.07f + float3(sin(n.z * 23.0f), sin(n.x * 21.0f), sin(n.y * 22.0f)) * 0.025f;
    const float3 p = n * SH_CH + w * 1.5f, c1 = ShChunkOf(n).c, ip = floor(c1); float e = 9.0f;
    const float off = length(p - c1);
    [loop] for (int ring = 0; ring < 2; ++ring)   // 隣の塊は 2 マス先にもある（1 マスで止めると、線がマスの境で真っすぐ切れる）。外側は、届きうるマスだけ見る
    {
        if (ring == 1 && 0.5f - off > min(e, 0.14f)) break;                                     // 0.14 より遠い境目は、線にも光にも効かない
        [loop] for (int x = -1 - ring; x <= 1 + ring; ++x) for (int y = -1 - ring; y <= 1 + ring; ++y) for (int z = -1 - ring; z <= 1 + ring; ++z)
        {
            const float3 g = ip + float3(x, y, z); if (ring == 1 && (max(abs(x), max(abs(y), abs(z))) < 2 || 0.5f * length(max(abs(g + 0.5f - c1) - 0.5f, 0.0f)) - off > min(e, 0.14f))) continue;
            const int3 q = int3(g); const float3 o = g + float3(FxHash2(int2(q.x * 31 + q.y, q.z)), FxHash2(int2(q.x * 31 + q.y, q.z + 517)), FxHash2(int2(q.x * 31 + q.y + 911, q.z))), d = o - c1; const float L = dot(d, d);
            if (L > 1e-4f) e = min(e, dot(0.5f * (c1 + o) - p, d * rsqrt(L)));
        }
    }
    return max(e, 0.0f);
}
// 維持している間の脈: 1.05 秒ごと。砕ける前に一度強まる
float ShPulse() { const float a = gTime.x - gP[0].z, p = frac(a / 1.05f) * 1.05f; return a < 0.0f ? 0.0f : smoothstep(0.0f, 0.10f, p) * exp(-p * 3.6f) * 0.9f + 1.2f * smoothstep(gP[0].w - 0.40f, gP[0].w, gTime.x); }
// とどめの一撃のひび: 1 コマで球の全体に出そろう（ガラスのひびは音より速い）。先頭の角度（ラジアン）
float ShCrackFront() { const float a = gTime.x - gP[0].w + gP[3].y; return a < -0.002f ? -1.0f : 4.4f; }
#endif
