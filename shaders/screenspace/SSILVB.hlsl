// SSILVB.hlsl - 可視性ビットマスクの画面空間ライティング（W3-C5 / LS-07）。
//   AO（コサイン加重の可視率）・近距離の間接拡散（照り返し）・ベント法線を 1 回のトレースで出す。
//   出典（式は論文から自作）:
//     Therrien, Levesque, Gilet 2023 "Screen Space Indirect Lighting with Visibility Bitmask"（arXiv 2301.11376）
//     Jimenez, Wu, Pesce, Jarabo 2016 "Practical Real-Time Strategies for Accurate Indirect Occlusion"（スライスのコサイン加重の積分）
//   ★角度・ビット・厚みの式は src/renderer/SsilvbMath.h が CPU の写し（tests/ssilvb_math_test.cpp）。変えるときは両方を同時に。
//
//   パスの並び（ハーフ解像度。ハーフの画素 p はフルの画素 2p を代表する）:
//     CSCapture  … 不透明まで描いた今フレームの HDR 色を半分に縮める（次フレームの光源。VFX・半透明・ポストは入らない）
//     CSPrep     … 視深度とその縮小 4 段 / ビュー空間の法線 / 前フレームの色を今の画素へ再投影したものとその縮小 4 段
//     CSTrace    … スライスごとに 32 セクタのビットマスク
//     CSTemporal … 再投影 + 深度で棄却 + 近傍の分散でクランプ
//     CSSpatial  … 深度と法線つきの平滑化（履歴が若い画素ほど広い）
//     CSUpsample … フル解像度へ。t8 = 可視率 / ベント法線（ワールド八面体）/ 円錐の cos、t17 = 照り返し / 色の分かった遮蔽の割合
#include "ScreenSpaceCommon.hlsli"

#define LVB_PI      3.14159265
#define LVB_HALF_PI 1.57079633
#define LVB_SECTORS 32.0
#define LVB_MIPS    4
#define LVB_SKY_Z   1.0e6

cbuffer LvbParams : register(b0)
{
    float4x4 g_viewToPrevClip;   // 今のビュー空間 → 前フレームのクリップ（w = 前フレームの視深度）
    float4x4 g_view;             // ワールド → ビュー（回転だけ使う）
    float4   g_proj;             // P00, P11, P20, P21
    float4   g_depthLin;         // P22, P32, 半径(m), 照り返しの強さ
    int4     g_size;             // フル w,h / ハーフ w,h
    float4   g_thick;            // near, scale, 輝度の上限（シーンの単位）, 1 - feedback の feedback
    uint4    g_cfg;              // スライス数, 片側のステップ数, 位相, bit0 = 履歴あり / bit1 = 前フレームの色あり
    uint4    g_in0;              // 深度, G-Buffer, 速度, STBN
    uint4    g_in1;              // 前フレームの色（ハーフ）, シーン色, 視深度の SRV（今）, 視深度の SRV（前）
    uint4    g_in2;              // 法線の SRV, 再投影した色の SRV, トレース A の SRV, トレース B の SRV
    uint4    g_in3;              // 履歴 A の SRV（前）, 履歴 B の SRV（前）, 履歴 A の SRV（今）, 履歴 B の SRV（今）
    uint4    g_in4;              // 平滑後 A の SRV, 平滑後 B の SRV, 縮めた色の UAV, 法線の UAV
    uint4    g_out0;             // 視深度の UAV 0..3
    uint4    g_out1;             // 再投影した色の UAV 0..3
    uint4    g_out2;             // トレース A, B, 履歴 A, B の UAV
    uint4    g_out3;             // 平滑後 A, B, 出力 AO, 出力 GI の UAV
    int4     g_prevSize;         // 前フレームの履歴の大きさ（g_size と同じ並び）
};
SamplerState g_linear : register(s0);

// ---- 共通 ------------------------------------------------------------------------------------
float LvbLinearZ(float d) { return (d >= 1.0) ? LVB_SKY_Z : g_depthLin.y / (d - g_depthLin.x); }
// フルの画素番号（連続値。画素の中心 = 整数）と視深度 → ビュー空間の位置
float3 LvbViewPos(float2 fullPx, float z)
{
    const float2 uv  = (fullPx + 0.5) / float2(g_size.xy);
    const float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    return float3((ndc - g_proj.zw) * z / g_proj.xy, z);
}
float LvbLum(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }
float3 LvbClampLum(float3 c, float m)
{
    const float l = LvbLum(c);
    return (l > m) ? c * (m / l) : c;
}
// ベント法線は視点の側（z < 0）を向くので、z を反転した八面体で持つ（平均しても継ぎ目をまたがない）
float2 LvbBentEncode(float3 v) { return SS_OctEncode(float3(v.xy, -v.z)); }
float3 LvbBentDecode(float2 e) { const float3 v = SS_OctDecode(e); return float3(v.xy, -v.z); }

// ---- 角度とビット（SsilvbMath.h と同じ式）--------------------------------------------------------
float LvbThickness(float z) { return clamp(g_thick.x + g_thick.y * z, 0.1, 0.8); }
float LvbArc(float h, float cosN, float sinN, float n) { return 0.25 * (cosN + 2.0 * h * sinN - cos(2.0 * h - n)); }
uint LvbRangeMask(float f0, float f1, float jitter)
{
    const int a = clamp(int(floor(f0 * LVB_SECTORS + jitter)), 0, 32);
    const int b = clamp(int(floor(f1 * LVB_SECTORS + jitter)), 0, 32);
    const int cnt = b - a;
    if (cnt <= 0 || a >= 32) return 0u;
    const uint ones = (cnt >= 32) ? 0xFFFFFFFFu : ((1u << uint(cnt)) - 1u);
    return ones << uint(a);
}
// 近似の acos（Lagarde 2014。最大誤差は約 0.01 rad で、1 セクタ = 0.1 rad より十分細かい）
float LvbAcos(float x)
{
    const float a = abs(x);
    const float r = (-0.156583 * a + LVB_HALF_PI) * sqrt(saturate(1.0 - a));
    return (x >= 0.0) ? r : LVB_PI - r;
}

// ================================================================================================
// CSCapture
// ================================================================================================
[numthreads(8, 8, 1)]
void CSCapture(uint3 id : SV_DispatchThreadID)
{
    if (any(int2(id.xy) >= g_size.zw)) return;
    Texture2D<float4>   scene = ResourceDescriptorHeap[g_in1.y];
    RWTexture2D<float3> dst   = ResourceDescriptorHeap[g_in4.z];
    const int2 b = int2(id.xy) * 2, m = g_size.xy - 1;
    // 平均の前に 1 画素ずつ輝度を抑える（小さな光点が広がってホタルになるのを防ぐ）
    float3 c = 0.0;
    c += LvbClampLum(SS_Sanitize(scene[min(b, m)].rgb), g_thick.z);
    c += LvbClampLum(SS_Sanitize(scene[min(b + int2(1, 0), m)].rgb), g_thick.z);
    c += LvbClampLum(SS_Sanitize(scene[min(b + int2(0, 1), m)].rgb), g_thick.z);
    c += LvbClampLum(SS_Sanitize(scene[min(b + int2(1, 1), m)].rgb), g_thick.z);
    dst[id.xy] = c * 0.25;
}

// ================================================================================================
// CSPrep
// ================================================================================================
groupshared float  gs_z[64];
groupshared float4 gs_c[64];

float LvbDownZ(float4 z)
{
    // 奥の面に寄せた平均。手前の面と混ぜると縁に中間の深度ができて、背景に暗い輪（ハロー）が出る。
    const float zm = max(max(z.x, z.y), max(z.z, z.w));
    const float4 w = saturate(1.0 - (zm - z) / (0.1 * zm)) + 1e-4;
    return dot(z, w) / dot(w, 1.0);
}

[numthreads(8, 8, 1)]
void CSPrep(uint3 id : SV_DispatchThreadID, uint3 gid : SV_GroupThreadID, uint gi : SV_GroupIndex)
{
    Texture2D<float>  depthTex = ResourceDescriptorHeap[g_in0.x];
    Texture2D<float4> gbuf     = ResourceDescriptorHeap[g_in0.y];
    Texture2D<float2> velTex   = ResourceDescriptorHeap[g_in0.z];

    const int2  p  = min(int2(id.xy), g_size.zw - 1);
    const int2  fp = min(p * 2, g_size.xy - 1);
    const float z  = LvbLinearZ(depthTex[fp]);
    const bool  inside = all(int2(id.xy) < g_size.zw);

    float3 n = float3(0.0, 0.0, -1.0);
    float4 col = 0.0;
    if (z < LVB_SKY_Z)
    {
        n = normalize(mul(float4(SS_OctDecode(gbuf[fp].xy), 0.0), g_view).xyz);
        if ((g_cfg.w & 2u) != 0u)
        {
            const float2 puv = (float2(fp) + 0.5) / float2(g_size.xy) - velTex[fp];
            if (all(puv > 0.0) && all(puv < 1.0))
            {
                Texture2D<float>  prevZ   = ResourceDescriptorHeap[g_in1.w];
                Texture2D<float3> prevCol = ResourceDescriptorHeap[g_in1.x];
                // 前フレームで見えていた面か（見えていなければ色は「不明」= 0 のまま）
                const float  want = mul(float4(LvbViewPos(float2(fp), z), 1.0), g_viewToPrevClip).w;
                const float  have = prevZ.Load(int3(min(int2(puv * float2(g_prevSize.zw)), g_prevSize.zw - 1), 0));
                if (abs(have - want) < 0.05 * want + 0.05)
                    col = float4(prevCol.SampleLevel(g_linear, puv, 0.0), 1.0);
            }
        }
    }
    gs_z[gi] = z;
    gs_c[gi] = col;
    if (inside)
    {
        RWTexture2D<float>  zOut = ResourceDescriptorHeap[g_out0.x];
        RWTexture2D<float4> cOut = ResourceDescriptorHeap[g_out1.x];
        RWTexture2D<float4> nOut = ResourceDescriptorHeap[g_in4.w];
        zOut[id.xy] = z;
        cOut[id.xy] = col;
        nOut[id.xy] = float4(n * 0.5 + 0.5, 0.0);
    }

    [unroll]
    for (uint m = 1; m < LVB_MIPS; ++m)
    {
        GroupMemoryBarrierWithGroupSync();
        const uint s = 1u << m, h = s >> 1u;
        if (all((gid.xy & (s - 1u)) == 0u))
        {
            const uint i0 = gi, i1 = gi + h, i2 = gi + h * 8u, i3 = gi + h * 9u;
            const float  zd = LvbDownZ(float4(gs_z[i0], gs_z[i1], gs_z[i2], gs_z[i3]));
            const float4 cd = 0.25 * (gs_c[i0] + gs_c[i1] + gs_c[i2] + gs_c[i3]);
            gs_z[gi] = zd;
            gs_c[gi] = cd;
            RWTexture2D<float>  zOut = ResourceDescriptorHeap[(m == 1u) ? g_out0.y : ((m == 2u) ? g_out0.z : g_out0.w)];
            RWTexture2D<float4> cOut = ResourceDescriptorHeap[(m == 1u) ? g_out1.y : ((m == 2u) ? g_out1.z : g_out1.w)];
            zOut[id.xy >> m] = zd;
            cOut[id.xy >> m] = cd;
        }
    }
}

// ================================================================================================
// CSTrace
// ================================================================================================
// 半径のうち画面の中に収まる割合（左・上・右・下）。可視率は写っている物だけで決まるので、これが変わると同じ面でも値が変わる。
float4 LvbInside(float2 q, float z)
{
    const float  rpx = min(g_depthLin.z * g_proj.y * 0.5 * float(g_size.w) / z, 0.5 * float(g_size.z));
    return saturate(float4(q, float2(g_size.zw - 1) - q) / max(rpx, 1.0));
}
// 前フレームの位置 q とで、端までの割合がどれだけ変わったか（一番大きく変わった辺）
float LvbEdgeChange(float2 p, float z, float2 q, float zq)
{
    const float4 e = abs(LvbInside(p, z) - LvbInside(q, zq));
    return max(max(e.x, e.y), max(e.z, e.w));
}

// 今の大きさで数えたハーフの画素番号 q（連続値）→ 前フレームの大きさでの番号（SsilvbMath.h の PrevHalfPixel と同じ式）。
// ハーフの画素 h はフルの画素 2h の中心にある: uv = (2q + 0.5) / 今のフル、番号 = (uv x 前のフル - 0.5) / 2。大きさが同じなら差が 0 なので q のまま（丸めも変わらない）。
float2 LvbPrevPixel(float2 q)
{
    return q + (q + 0.25) * (float2(g_prevSize.xy - g_size.xy) / float2(g_size.xy));
}

// 前フレームの同じ面が履歴にあるか（最も近い 1 点だけの粗い判定。蓄積の本番の判定は CSTemporal）
bool LvbHasHistory(int2 p, float z)
{
    if ((g_cfg.w & 1u) == 0u) return false;
    Texture2D<float2> velTex = ResourceDescriptorHeap[g_in0.z];
    Texture2D<float>  zPrev  = ResourceDescriptorHeap[g_in1.w];
    const float2 q = float2(p) - velTex[min(p * 2, g_size.xy - 1)] * float2(g_size.xy) * 0.5;
    const int2   t = int2(floor(LvbPrevPixel(q) + 0.5));
    if (any(t < 0) || any(t >= g_prevSize.zw)) return false;
    const float want = mul(float4(LvbViewPos(float2(p * 2), z), 1.0), g_viewToPrevClip).w;
    return abs(zPrev.Load(int3(t, 0)) - want) < 0.1 * want && LvbEdgeChange(float2(p), z, q, want) < 0.2;
}

[numthreads(8, 8, 1)]
void CSTrace(uint3 id : SV_DispatchThreadID)
{
    if (any(int2(id.xy) >= g_size.zw)) return;
    Texture2D<float>       zTex = ResourceDescriptorHeap[g_in1.z];
    Texture2D<float4>      nTex = ResourceDescriptorHeap[g_in2.x];
    Texture2D<float4>      cTex = ResourceDescriptorHeap[g_in2.y];
    Texture2DArray<float2> stbn = ResourceDescriptorHeap[g_in0.w];
    RWTexture2D<float4>    outA = ResourceDescriptorHeap[g_out2.x];
    RWTexture2D<float4>    outB = ResourceDescriptorHeap[g_out2.y];

    const int2  p = int2(id.xy);
    const float z = zTex.Load(int3(p, 0));
    if (z >= LVB_SKY_Z * 0.5)
    {
        outA[id.xy] = 0.0;
        outB[id.xy] = float4(1.0, 0.5, 0.5, 0.0);
        return;
    }
    // 自分の面の深度の丸めで遮られないよう、わずかに手前へ寄せる
    const float3 P = LvbViewPos(float2(p * 2), z) * 0.9995;
    const float3 N = normalize(nTex.Load(int3(p, 0)).xyz * 2.0 - 1.0);
    const float3 V = -normalize(P);

    const uint2  np = id.xy & 63u;
    const uint   ph = g_cfg.z & 31u;
    const float2 xi = stbn.Load(int4(np, ph, 0));
    const float  bj = stbn.Load(int4((np + uint2(23u, 41u)) & 63u, ph, 0)).x;

    // 履歴が使えない画素（画面に入ったばかり・隠れていた所・カット）は、この 1 フレームだけスライスを倍にする（まだらが見える時間を短くする）
    const bool fresh  = !LvbHasHistory(p, z);
    const int  slices = int(g_cfg.x) * (fresh ? 2 : 1), steps = int(g_cfg.y);
    // 半径をハーフの画素で。画面の横幅の半分を上限にする（近い面でステップがまばらになりすぎないように）
    const float rpx   = min(g_depthLin.z * g_proj.y * 0.5 * float(g_size.w) / z, 0.5 * float(g_size.z));
    const float reach = max(rpx - float(steps), 0.0);

    float  wSum = 0.0, vis = 0.0;
    float4 gi   = 0.0;
    float3 occDir = 0.0;
    for (int s = 0; s < slices; ++s)
    {
        const float  phi = LVB_PI * (float(s) + xi.x) / float(slices);
        const float2 dir = float2(cos(phi), sin(phi));               // 画面（下が +y）
        const float3 dv  = float3(dir.x, -dir.y, 0.0);               // ビュー空間
        const float3 T   = normalize(dv - V * dot(dv, V));           // スライス面の中で視線に直交する向き
        const float3 ax  = cross(T, V);
        const float3 pn  = N - ax * dot(N, ax);                      // 法線をスライス面へ落とす
        const float  pl  = length(pn);
        if (pl < 1e-3) continue;
        const float cosN = clamp(dot(pn, V) / pl, -1.0, 1.0);
        const float n    = ((dot(pn, T) >= 0.0) ? 1.0 : -1.0) * acos(cosN);
        const float sinN = sin(n);
        const float tot  = max(cosN + n * sinN, 1e-4);
        const float invT = 1.0 / tot;
        const float a0   = LvbArc(n - LVB_HALF_PI, cosN, sinN, n);
        const float jit  = frac(bj + float(s) * 0.61803399);

        uint   occ = 0u;
        float4 sg  = 0.0;
        float3 so  = 0.0;
        [unroll]
        for (int side = 0; side < 2; ++side)
        {
            const float sg1 = (side == 0) ? 1.0 : -1.0;
            float3 prevS  = 0.0;
            float  prevTh = 0.0;
            bool   hasPrev = false;
            [loop]
            for (int i = 0; i < steps; ++i)
            {
                // 近くを密に見る（2 乗の分布）。1 画素より近いサンプルは同じ画素なので始点は 1 画素先
                const float u   = (float(i) + xi.y) / float(steps);
                const float off = 1.0 + float(i) + xi.y + reach * u * u;
                const float2 sp = float2(p) + 0.5 + dir * (off * sg1);
                if (any(sp < 0.0) || any(sp >= float2(g_size.zw))) break;   // 画面の外は「遮られていない」= DDGI / IBL に任せる
                const int  m  = clamp(int(log2(off) - 2.7), 0, LVB_MIPS - 1);
                const int2 mp = min(int2(sp) >> m, max(g_size.zw >> m, 1) - 1);
                const float sz = zTex.Load(int3(mp, m));
                if (sz >= LVB_SKY_Z * 0.01) continue;
                // その縮小の画素が代表するフルの画素（ハーフの画素 q はフルの 2q。2^m 個の平均）
                const float2 fc = float2((mp << uint(m)) * 2) + float((1u << uint(m)) - 1u);
                const float3 S  = LvbViewPos(fc, sz);
                const float3 dF = S - P;
                const float3 dB = dF + S * (LvbThickness(sz) / max(length(S), 1e-4));
                const float  lF = max(length(dF), 1e-5);
                // 半径より遠い物は DDGI / IBL に任せる（DDGI の平均に入っている色を画面からも足さない）。境目が線にならないようスライスごとに揺らす
                if (lF > g_depthLin.z * (0.75 + 0.5 * jit)) { hasPrev = false; continue; }
                float2 th = sg1 * float2(LvbAcos(dot(dF, V) / lF), LvbAcos(dot(dB, V) / max(length(dB), 1e-5)));
                // 1 つ内側のサンプルと同じ平面に載っていれば、その間も埋まっている（ステップが厚みより粗いと、壁の面に隙間が空いて遮蔽が弱くなる）
                const float3 Ns   = nTex.Load(int3(min(int2(sp), g_size.zw - 1), 0)).xyz * 2.0 - 1.0;
                const float3 link = S - prevS;
                const float  join = (hasPrev && abs(dot(link, Ns)) < 0.1 * length(link)) ? prevTh : th.x;
                prevS = S; prevTh = th.x; hasPrev = true;
                th = float2(min(min(th.x, th.y), join), max(max(th.x, th.y), join));
                th = clamp(th, n - LVB_HALF_PI, n + LVB_HALF_PI);
                const float2 arc = float2(LvbArc(th.x, cosN, sinN, n), LvbArc(th.y, cosN, sinN, n));
                const float2 f   = saturate((a0 + float2(th.x < 0.0 ? -arc.x : arc.x, th.y < 0.0 ? -arc.y : arc.y)) * invT);
                const uint range = LvbRangeMask(f.x, f.y, jit);
                const uint fresh = range & ~occ;
                if (fresh == 0u) continue;
                occ |= range;
                const float w  = float(countbits(fresh)) * (1.0 / LVB_SECTORS);
                const float tm = 0.5 * (th.x + th.y);
                so += w * (V * cos(tm) + T * sin(tm));
                // 裏を向いた面は「遮っているが、こちらへ来る光の色は見えていない」
                const float  facing = saturate(-dot(Ns, dF) / lF * 8.0);
                if (facing > 0.0) sg += (w * facing) * cTex.Load(int3(mp, m));
            }
        }
        const float sw = pl * tot;   // このスライスが半球に占める重み
        wSum   += sw;
        vis    += sw * (1.0 - float(countbits(occ)) * (1.0 / LVB_SECTORS));
        gi     += sw * sg;
        occDir += sw * so;
    }
    const float inv = 1.0 / max(wSum, 1e-4);
    vis    = (wSum > 1e-4) ? vis * inv : 1.0;
    gi    *= inv;
    occDir *= inv;
    // 遮蔽の無い半球のコサイン加重の平均の向きは 2/3 N。そこから遮られた向きを引いた残りがベント法線
    float3 bent = N * (2.0 / 3.0) - occDir;
    bent = (dot(bent, bent) > 1e-4) ? normalize(bent) : N;
    outA[id.xy] = float4(LvbClampLum(SS_Sanitize(gi.rgb), g_thick.z), gi.a);
    outB[id.xy] = float4(vis, LvbBentEncode(bent) * 0.5 + 0.5, 0.0);
}

// ================================================================================================
// CSTemporal（履歴 B の A = 溜めたフレーム数）
// ================================================================================================
[numthreads(8, 8, 1)]
void CSTemporal(uint3 id : SV_DispatchThreadID)
{
    if (any(int2(id.xy) >= g_size.zw)) return;
    Texture2D<float>    zTex   = ResourceDescriptorHeap[g_in1.z];
    Texture2D<float4>   nTex   = ResourceDescriptorHeap[g_in2.x];
    Texture2D<float4>   aTex   = ResourceDescriptorHeap[g_in2.z];
    Texture2D<float4>   bTex   = ResourceDescriptorHeap[g_in2.w];
    RWTexture2D<float4> outA   = ResourceDescriptorHeap[g_out2.z];
    RWTexture2D<float4> outB   = ResourceDescriptorHeap[g_out2.w];

    const int2  p = int2(id.xy);
    const float z = zTex.Load(int3(p, 0));
    float4 a = aTex.Load(int3(p, 0));
    float4 b = bTex.Load(int3(p, 0));
    b.yz = b.yz * 2.0 - 1.0;
    float count = 1.0;   // 履歴なし = このフレームはスライスが倍なので 2 フレーム分に数える

    if ((g_cfg.w & 1u) != 0u && z < LVB_SKY_Z * 0.5)
    {
        Texture2D<float2> velTex = ResourceDescriptorHeap[g_in0.z];
        Texture2D<float>  zPrev  = ResourceDescriptorHeap[g_in1.w];
        Texture2D<float4> hA     = ResourceDescriptorHeap[g_in3.x];
        Texture2D<float4> hB     = ResourceDescriptorHeap[g_in3.y];
        const int2   fp   = min(p * 2, g_size.xy - 1);
        const float3 P    = LvbViewPos(float2(fp), z);
        const float2 vel  = velTex[fp];
        const float  want = mul(float4(P, 1.0), g_viewToPrevClip).w;
        // ハーフの画素 p はフルの画素 2p の位置にある。前フレームの同じ格子の番号（連続値）へ
        const float2 q    = float2(p) - vel * float2(g_size.xy) * 0.5;
        const float2 qp   = LvbPrevPixel(q);   // 履歴の画素番号。q は今の大きさのまま、画面の端との距離の比較に使う
        const int2   q0   = int2(floor(qp));
        const float2 fr   = qp - float2(q0);
        const float3 N    = normalize(nTex.Load(int3(p, 0)).xyz * 2.0 - 1.0);
        // 斜めから見た面は隣の画素との深度の差が大きいので、許す幅を広げる
        const float  tol  = 0.02 * want / max(-dot(N, normalize(P)), 0.15) + 0.01;
        float4 ha = 0.0, hb = 0.0;
        float  ws = 0.0;
        [unroll]
        for (int k = 0; k < 4; ++k)
        {
            const int2 o = int2(k & 1, k >> 1), t = q0 + o;
            if (any(t < 0) || any(t >= g_prevSize.zw)) continue;
            const float2 bw = lerp(1.0 - fr, fr, float2(o));
            const float  w  = bw.x * bw.y * ((abs(zPrev.Load(int3(t, 0)) - want) < tol) ? 1.0 : 0.0);
            ha += w * hA.Load(int3(t, 0));
            hb += w * hB.Load(int3(t, 0));
            ws += w;
        }
        if (ws > 0.05)
        {
            ha /= ws; hb /= ws;
            // 近傍 3x3 の平均と標準偏差で履歴を挟む（1 フレームの値は粗いので広め。動いた物の残像だけを切る）
            float4 ma = 0.0, sa = 0.0; float mb = 0.0, sb = 0.0;
            [unroll]
            for (int y = -1; y <= 1; ++y)
                [unroll]
                for (int x = -1; x <= 1; ++x)
                {
                    const int3   t  = int3(clamp(p + int2(x, y), 0, g_size.zw - 1), 0);
                    const float4 ca = aTex.Load(t);
                    const float  cb = bTex.Load(t).x;
                    ma += ca; sa += ca * ca; mb += cb; sb += cb * cb;
                }
            ma /= 9.0; mb /= 9.0;
            sa = sqrt(max(sa / 9.0 - ma * ma, 0.0));
            sb = sqrt(max(sb / 9.0 - mb * mb, 0.0));
            ha   = clamp(ha, ma - 2.5 * sa - 0.02 * ma, ma + 2.5 * sa + 0.02 * ma);
            const float hv = hb.x;
            hb.x = clamp(hv, mb - 2.5 * sb - 0.02, mb + 2.5 * sb + 0.02);
            // 挟まれた = 履歴が今と食い違う。古い値を引きずらず、若い履歴として作り直す（平滑化も広がる）
            // 画面の端との距離が大きく変わったとき（速い振り向き・小さな飛び）も同じ。前の画角の端の段差を残さない
            count = min(hb.w, 64.0) * saturate(1.0 - 8.0 * abs(hv - hb.x))
                  * saturate(1.0 - 5.0 * max(LvbEdgeChange(float2(p), z, q, want) - 0.02, 0.0));   // ふつうの歩き・見回しでは減らさない
            const float al = max(1.0 / (count + 1.0), 1.0 - g_thick.w);
            a     = lerp(ha, a, al);
            b.xyz = lerp(hb.xyz, b.xyz, al);
        }
    }
    outA[id.xy] = a;
    outB[id.xy] = float4(b.xyz, count + 1.0);
}

// ================================================================================================
// CSSpatial
// ================================================================================================
static const int2 kLvbTap[12] = {
    int2(1, 0), int2(-1, 0), int2(0, 1), int2(0, -1), int2(1, 1), int2(-1, -1), int2(1, -1), int2(-1, 1),
    int2(3, 1), int2(-3, -1), int2(-1, 3), int2(1, -3) };

[numthreads(8, 8, 1)]
void CSSpatial(uint3 id : SV_DispatchThreadID)
{
    if (any(int2(id.xy) >= g_size.zw)) return;
    Texture2D<float>    zTex = ResourceDescriptorHeap[g_in1.z];
    Texture2D<float4>   nTex = ResourceDescriptorHeap[g_in2.x];
    Texture2D<float4>   aTex = ResourceDescriptorHeap[g_in3.z];
    Texture2D<float4>   bTex = ResourceDescriptorHeap[g_in3.w];
    RWTexture2D<float4> outA = ResourceDescriptorHeap[g_out3.x];
    RWTexture2D<float4> outB = ResourceDescriptorHeap[g_out3.y];

    const int2  p = int2(id.xy);
    const float z = zTex.Load(int3(p, 0));
    float4 a = aTex.Load(int3(p, 0));
    float4 b = bTex.Load(int3(p, 0));
    if (z < LVB_SKY_Z * 0.5)
    {
        const float3 P = LvbViewPos(float2(p * 2), z);
        const float3 N = normalize(nTex.Load(int3(p, 0)).xyz * 2.0 - 1.0);
        const int    r = (b.w < 4.0) ? 3 : ((b.w < 12.0) ? 2 : 1);   // 履歴が若い画素は広く均す
        const float  invPlane = 1.0 / (0.004 * z * float(r) + 0.004);
        float ws = 1.0;
        [unroll]
        for (int k = 0; k < 12; ++k)
        {
            const int2  q  = p + kLvbTap[k] * r;
            if (any(q < 0) || any(q >= g_size.zw)) continue;
            const float qz = zTex.Load(int3(q, 0));
            const float3 Q = LvbViewPos(float2(q * 2), qz);
            const float3 M = nTex.Load(int3(q, 0)).xyz * 2.0 - 1.0;
            const float nd = saturate(dot(N, M));
            const float n2 = nd * nd, n4 = n2 * n2;
            const float w  = saturate(1.0 - abs(dot(Q - P, N)) * invPlane) * n4 * n4 * ((k < 8) ? 0.8 : 0.45);
            a     += w * aTex.Load(int3(q, 0));
            b.xyz += w * bTex.Load(int3(q, 0)).xyz;
            ws    += w;
        }
        a /= ws; b.xyz /= ws;
    }
    outA[id.xy] = a;
    outB[id.xy] = b;
}

// ================================================================================================
// CSUpsample
// ================================================================================================
[numthreads(8, 8, 1)]
void CSUpsample(uint3 id : SV_DispatchThreadID)
{
    const int2 fp = int2(id.xy);
    if (any(fp >= g_size.xy)) return;
    Texture2D<float>    depthTex = ResourceDescriptorHeap[g_in0.x];
    RWTexture2D<float4> outAo = ResourceDescriptorHeap[g_out3.z];
    RWTexture2D<float4> outGi = ResourceDescriptorHeap[g_out3.w];
    const float z = LvbLinearZ(depthTex[fp]);
    if (z >= LVB_SKY_Z * 0.5)
    {
        outAo[id.xy] = float4(1.0, 0.5, 0.5, 0.0);
        outGi[id.xy] = 0.0;
        return;
    }
    Texture2D<float4> gbuf = ResourceDescriptorHeap[g_in0.y];
    Texture2D<float>  zTex = ResourceDescriptorHeap[g_in1.z];
    Texture2D<float4> nTex = ResourceDescriptorHeap[g_in2.x];
    Texture2D<float4> aTex = ResourceDescriptorHeap[g_in4.x];
    Texture2D<float4> bTex = ResourceDescriptorHeap[g_in4.y];
    const float3 N = normalize(mul(float4(SS_OctDecode(gbuf[fp].xy), 0.0), g_view).xyz);
    const float3 P = LvbViewPos(float2(fp), z);
    const int2   h0 = fp >> 1;
    const float2 fr = float2(fp & 1) * 0.5;
    const float  invPlane = 1.0 / (0.01 * z + 0.005);
    float4 a = 0.0; float3 b = 0.0; float ws = 0.0;
    [unroll]
    for (int k = 0; k < 4; ++k)
    {
        const int2   o  = int2(k & 1, k >> 1);
        const int2   q  = min(h0 + o, g_size.zw - 1);
        const float2 bw = lerp(1.0 - fr, fr, float2(o));
        const float  qz = zTex.Load(int3(q, 0));
        const float3 Q  = LvbViewPos(float2(q * 2), qz);
        const float3 M  = nTex.Load(int3(q, 0)).xyz * 2.0 - 1.0;
        const float  nd = saturate(dot(N, M));
        // 合う画素が 1 つも無いときに 0 除算にならないよう、面からの距離に反比例する小さな重みを残す
        const float  pd = abs(dot(Q - P, N)) * invPlane;
        const float  w  = (bw.x * bw.y + 1e-3) * (saturate(1.0 - pd) * nd * nd * nd * nd + 1e-3 / (1.0 + pd));
        a  += w * aTex.Load(int3(q, 0));
        b  += w * bTex.Load(int3(q, 0)).xyz;
        ws += w;
    }
    a /= ws; b /= ws;
    // ベント法線をワールドへ（g_view の回転の逆 = 転置）
    const float3 bw3 = normalize(mul(g_view, float4(LvbBentDecode(b.yz), 0.0)).xyz);
    const float  vis = saturate(b.x);
    outAo[id.xy] = float4(vis, SS_OctEncode(bw3) * 0.5 + 0.5, sqrt(1.0 - vis));
    outGi[id.xy] = float4(a.rgb * g_depthLin.w, min(a.a, 1.0 - vis));
}
