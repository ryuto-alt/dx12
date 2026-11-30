// ScreenSpaceShadow.hlsl - W2-C4 / LS-03 波面方式の画面空間の影（太陽 + ローカル光 3 灯）。
//
// 手法の記述（光源を画面へ投影し、投影点から放射状に画面を掃く。1 ウェーブが主軸方向に揃った 1 本の帯を担当し、
// 各画素が光源側へ主軸を 1 画素ずつ進んで深度と比べる）から自作した実装。配布コードの関数名・構造は参照していない。
// 分割（どのスレッドがどの画素か）は src/renderer/ScreenShadowMath.h の LanePixel と同じ式で、単体テストが
// 「全画素をちょうど 1 回覆う」ことを保証する。
//
// 1 グループ = 主軸の差 a が同じ列の、副軸方向に並ぶ 64 画素。ステップ k のとき 64 画素は主軸方向の同じ列の連続した行を読むので、
// 隣り合うレーンの読み込みはキャッシュ（L1）を共有する。
// 計測（RTX 5060, 1175x547, 太陽 1 灯 60 サンプル）: 共有メモリへ列を読み込む版（バリア付き）は、直接読む版より遅かった（0.6ms 対 0.34ms）
// ので、直接読む。サンプル読み込みの総数（画素数 x サンプル数 x 2 点）がテクスチャのフェッチ律速で、これが性能の支配項。
//
// 比較は 1/z（逆線形深度）の領域で行う。画面上の直線に沿って、平面の 1/z は画素座標のアフィン関数になる。
// したがって影を落とす光線の 1/z も、画素の主軸 1 つ進むごとに一定量だけ変わる（ここが影の「厚み」判定の土台）。
// 副軸方向の補間も 1/z で行うので、平らな面は自己遮蔽（縞）を出さない。
// REVERSE_Z: 深度バッファの値 d から 1/z への変換（InvZFromDepth）と「sky = 1.0」の扱い（InvZOrSky）は標準 Z（0=near）前提。
//            リバース Z（MOD-P-15）へ移るときは両方の式と sky の判定を直すこと。
//
// 出力は灯ごとの R8（1 = 遮蔽なし）。RGBA8 への詰め（と RT の太陽影との min）は CSPack が行い、それが t11 を作る唯一のパス。

Texture2D<float>   g_depth : register(t0);   // カメラ深度（R32_FLOAT）
RWTexture2D<float> g_out   : register(u0);   // この灯の結果（R8_UNORM）

cbuffer SweepDispatch : register(b0)        // ディスパッチ（区画）ごと。32bit 定数 8 個
{
    int  g_lightX;      // 光源の投影点（整数画素。区画の分割用）
    int  g_lightY;
    uint g_sector;      // bit0 = 主軸の符号が負 / bit1 = 副軸の符号が負 / bit2 = y 主軸
    int  g_aMin;
    int  g_bMin;
    uint g_pad0;
    uint g_pad1;
    uint g_pad2;
};

cbuffer SweepLight : register(b1)           // 灯ごと
{
    int4   g_vp;        // ビューポート [x0, y0, x1, y1)
    float4 g_proj;      // x = P00 / y = P11 / z = P22 / w = 1/P32（ビュー → クリップ。行ベクトル規約、LH）
    float4 g_lightVS;   // 太陽: xyz = ライトへ向かう単位ベクトル / ローカル: xyz = 位置（ビュー空間）、w = ローカルなら 1
    float4 g_lightPx;   // xy = 光源の投影点（浮動小数、画素番号の空間） / z = reversed(1/0) / w = range(m。ローカルのみ)
    float4 g_params;    // x = 最大サンプル数 / y = surfaceThickness / z = bilinearThreshold / w = shadowContrast
    float4 g_params2;   // x = intensity / y = maxDistance / z = fadeDistance / w = ignoreEdgePixels(1/0)
};

static const int kHardSamples = 4;    // 最初の 4 サンプルは硬い影
static const int kFadeSamples = 8;    // 最後の 8 サンプルでフェード

float InvZFromDepth(float d)
{
    // d = P22 + P32 / z  →  1/z = (d - P22) / P32（g_proj.w は 1/P32 を持つ。乗算で済ませる）
    return (d - g_proj.z) * g_proj.w;
}

// 背景（深度 = 1.0）は遮蔽物ではない。1/z = 0（無限遠）として扱う（遠い面 100m にある板と見なすと空が影を落とす）。
float InvZOrSky(float d) { return (d >= 1.0) ? 0.0 : InvZFromDepth(d); }

float3 ViewRay(float2 pxCenter)   // z = 1 の視線
{
    float2 uv  = (pxCenter - float2(g_vp.xy)) / float2(g_vp.zw - g_vp.xy);
    float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    return float3(ndc.x / g_proj.x, ndc.y / g_proj.y, 1.0);
}

float DepthAt(bool yMajor, int maj, int idx)
{
    return g_depth.Load(int3(yMajor ? int2(idx, maj) : int2(maj, idx), 0));
}

// 副軸の浮動小数座標 minF の隣り合う 2 点 i0, i1（端は複製）と重み fr。false = 副軸が完全に画面の外（ignoreEdgePixels のとき）。
bool TapCoords(bool yMajor, float minF, bool ignoreEdge, out int i0, out int i1, out float fr)
{
    const int lo = yMajor ? g_vp.x : g_vp.y;
    const int hi = (yMajor ? g_vp.z : g_vp.w) - 1;
    const float fl = floor(minF);
    fr = minF - fl;
    i0 = (int)fl; i1 = i0 + 1;
    bool ok = true;
    if (ignoreEdge && (i0 < lo || i1 > hi) && (i1 < lo || i0 > hi)) ok = false;
    i0 = clamp(i0, lo, hi);
    i1 = clamp(i1, lo, hi);
    return ok;
}

// bilinearThreshold: 2 点の 1/z（ia, ib）の差が大きいとき、輪郭（段差）か、斜めの平面（遠い床など。隣の行で 1/z が数 % 違う）かを
// 外側の 1 点ずつ（ic, id）で見分ける。平面なら外挿が反対の点に合う（線形）。段差なら合わない。
bool IsPlanar(float ia, float ib, float ic, float id)
{
    const float tol = g_params.z * max(max(ia, ib), 1e-12);
    if (abs(ia - ib) <= tol) return true;
    return (abs((2.0 * ia - ic) - ib) <= tol) || (abs((2.0 * ib - id) - ia) <= tol);
}

// 1 サンプルの遮蔽量（0..1）。表面が光線より手前（invZs > invZr）で、その差が [relMin, thick)（1/z に対する比）のとき遮蔽。
float OccAt(float invZs, float invZr, int k, float relMin, float thick)
{
    const float delta = invZs - invZr;
    if (delta <= relMin * invZr || delta >= thick * invZr) return 0.0;   // 大半のサンプルはここで終わる（除算なし）
    const float rel = delta / invZr;
    // 最初の 4 サンプルは硬い影。以降は厚みの内側への食い込みと shadowContrast で締める。最後の 8 サンプルでフェード。
    const float o = (k <= kHardSamples) ? 1.0 : saturate((rel - relMin) / thick * g_params.w);
    const float w = saturate((g_params.x - (float)k + 1.0) / (float)kFadeSamples);
    return o * w;
}

// 2 点 + 外側 2 点から、サンプル 1 つの遮蔽量（平面なら補間した 1 点、段差なら 2 点を別々に判定して重みで混ぜる。
// 最近傍へ丸めると、光線が輪郭の画素境界をかすめる所で縞になる）。
float SampleOcc(float ia, float ib, float ic, float id, float fr, float invZr, int k, float relMin, float thick)
{
    if (IsPlanar(ia, ib, ic, id)) return OccAt(lerp(ia, ib, fr), invZr, k, relMin, thick);
    return lerp(OccAt(ia, invZr, k, relMin, thick), OccAt(ib, invZr, k, relMin, thick), fr);
}

[numthreads(64, 1, 1)]
void CSSweep(uint3 gid : SV_GroupID, uint3 tid : SV_GroupThreadID)
{
    const bool yMajor = (g_sector & 4u) != 0;
    const int  sMaj   = (g_sector & 1u) ? -1 : 1;
    const int  sMin   = (g_sector & 2u) ? -1 : 1;
    const int  slack  = yMajor ? 1 : 0;
    const int  a      = g_aMin + (int)gid.x;
    const int  bGroup = g_bMin + (int)gid.y * 64;
    if (bGroup > a - slack) return;                       // グループ全体が wedge の外（グループで一様）
    const int  b      = bGroup + (int)tid.x;

    // ---- グループで一様な量 ----
    const bool  reversed = g_lightPx.z > 0.5;
    const int   majC     = yMajor ? g_lightY : g_lightX;
    const int   minC     = yMajor ? g_lightX : g_lightY;
    const int   majPi    = majC + sMaj * a;               // このグループの主軸の座標
    const float majL     = yMajor ? g_lightPx.y : g_lightPx.x;
    const float minL     = yMajor ? g_lightPx.x : g_lightPx.y;
    const float dMaj     = majL - (float)majPi;           // 光源までの主軸の差（符号つき）
    const float absD     = max(abs(dMaj), 1e-3);
    const float stepMaj  = ((dMaj >= 0.0) ? 1.0 : -1.0) * (reversed ? -1.0 : 1.0);   // 1 サンプルの主軸の進み（±1）
    int nMax = (int)g_params.x;
    if (!reversed) nMax = min(nMax, (int)ceil(absD) - 1);   // 光源へ届いたらそこまで（反転のときは画面の外まで）
    const int   lo  = yMajor ? g_vp.x : g_vp.y;
    const int   hi  = (yMajor ? g_vp.z : g_vp.w) - 1;
    const int   mLo = yMajor ? g_vp.y : g_vp.x;
    const int   mHi = (yMajor ? g_vp.w : g_vp.z) - 1;
    // surfaceThickness は 1/z に対する比。既定 0.005 で奥行きの 8%（光線が表面の奥へこの割合まで潜っても「その表面が遮った」と見なす）。
    const float thick      = max(g_params.y, 1e-6) * 16.0;
    const float relMin     = thick * 0.1;
    const bool  ignoreEdge = g_params2.w > 0.5;

    // ---- スレッドごとの画素と光線 ----
    const int2 p = yMajor ? int2(g_lightX + sMin * b, g_lightY + sMaj * a)
                          : int2(g_lightX + sMaj * a, g_lightY + sMin * b);
    const bool inLane = (b <= a - slack) && p.x >= g_vp.x && p.x < g_vp.z && p.y >= g_vp.y && p.y < g_vp.w;
    float result = 1.0;
    bool  alive  = false;
    float invZ0 = 0.0, dInv = 0.0, stepMin = 0.0, distFade = 0.0, minP = 0.0;
    if (inLane)
    {
        const float d0 = g_depth.Load(int3(p, 0));
        if (d0 < 1.0 && a > 0 && nMax >= 1)
        {
            invZ0 = InvZFromDepth(d0);
            const float  z0 = 1.0 / max(invZ0, 1e-9);
            const float3 P0 = ViewRay(float2(p) + 0.5) * z0;
            const bool  isLocal = g_lightVS.w > 0.5;
            const float3 D = isLocal ? (g_lightVS.xyz - P0) : g_lightVS.xyz;
            const bool  inRange = !isLocal || (dot(D, D) <= g_lightPx.w * g_lightPx.w);
            distFade = saturate((g_params2.y - z0) / max(g_params2.z, 1e-4));
            if (inRange && distFade > 0.0)
            {
                const float2 pc   = float2(p);
                minP    = yMajor ? pc.x : pc.y;
                stepMin = (minL - minP) / absD * stepMaj * ((dMaj >= 0.0) ? 1.0 : -1.0);   // 主軸 1 あたりの副軸の変化
                // 光線の 1/z の勾配: k = 1 の画素の視線と、光線 P0 + s*D の交点から求める（画面上の直線に沿って 1/z はアフィン）。
                const float2 q1 = yMajor ? float2(pc.x + stepMin, pc.y + stepMaj) : float2(pc.x + stepMaj, pc.y + stepMin);
                const float3 r1 = ViewRay(q1 + 0.5);
                const float denX = D.x - r1.x * D.z, denY = D.y - r1.y * D.z;
                float s1;
                if (abs(denX) >= abs(denY)) s1 = (r1.x * P0.z - P0.x) / (abs(denX) > 1e-12 ? denX : 1e-12);
                else                        s1 = (r1.y * P0.z - P0.y) / (abs(denY) > 1e-12 ? denY : 1e-12);
                const float t1 = P0.z + s1 * D.z;
                if (t1 > 1e-4 && s1 > 0.0)
                {
                    dInv  = 1.0 / t1 - invZ0;
                    alive = true;
                }
            }
        }
    }

    float occ = 0.0;
    if (alive)
    {
        // 光源側（反転のときは遠ざかる向き）へ主軸を 1 画素ずつ進み、副軸の 2 点の 1/z を光線の 1/z と比べる。
        // 隣り合うレーンは同じ列の隣の行を読むので、テクスチャのキャッシュがグループ内で共有される。
        [loop] for (int k = 1; k <= nMax; ++k)
        {
            const int mj = majPi + (int)stepMaj * k;
            if (mj < mLo || mj > mHi) break;
            const float invZr = invZ0 + dInv * (float)k;
            if (invZr <= 1e-9) break;
            int i0, i1; float fr;
            if (!TapCoords(yMajor, minP + stepMin * (float)k, ignoreEdge, i0, i1, fr)) break;
            const float ia = InvZOrSky(DepthAt(yMajor, mj, i0)), ib = InvZOrSky(DepthAt(yMajor, mj, i1));
            float ic = ia, id = ib;
            if (abs(ia - ib) > g_params.z * max(max(ia, ib), 1e-12))   // 段差か斜めの平面か（外側の 2 点が要るときだけ読む）
            {
                ic = InvZOrSky(DepthAt(yMajor, mj, clamp(i0 - 1, lo, hi)));
                id = InvZOrSky(DepthAt(yMajor, mj, clamp(i1 + 1, lo, hi)));
            }
            occ = max(occ, SampleOcc(ia, ib, ic, id, fr, invZr, k, relMin, thick));
            if (occ >= 1.0) break;
        }
    }

    if (inLane)
    {
        result = 1.0 - occ * saturate(g_params2.x) * distFade;
        g_out[p] = result;
    }
}

// ---------------------------------------------------------------------------------------------
// 詰め: 灯ごとの R8 → RGBA8（R = min(太陽, RT の太陽影) / GBA = ローカル光 1..3）。t11 を書くのはここだけ。
// ---------------------------------------------------------------------------------------------
Texture2D<float>   g_sun   : register(t0);
Texture2D<float>   g_loc0  : register(t1);
Texture2D<float>   g_loc1  : register(t2);
Texture2D<float>   g_loc2  : register(t3);
Texture2D<float>   g_rtSun : register(t4);   // RT の太陽影（最終出力。flags の bit4 が立つときだけ読む）
RWTexture2D<float4> g_packed : register(u0);

cbuffer PackParams : register(b0)
{
    int4 g_packVp;      // ビューポート [x0, y0, x1, y1)
    uint g_flags;       // bit0 = 太陽の結果あり / bit1..3 = ローカル光 1..3 の結果あり / bit4 = RT の太陽影あり
    uint3 g_packPad;
};

[numthreads(8, 8, 1)]
void CSPack(uint3 dtid : SV_DispatchThreadID)
{
    uint w, h;
    g_packed.GetDimensions(w, h);
    if (dtid.x >= w || dtid.y >= h) return;
    int2 p = int2(dtid.xy);
    float4 o = float4(1, 1, 1, 1);
    if (p.x >= g_packVp.x && p.x < g_packVp.z && p.y >= g_packVp.y && p.y < g_packVp.w)
    {
        if (g_flags & 1u)  o.x = g_sun.Load(int3(p, 0));
        if (g_flags & 16u) o.x = min(o.x, g_rtSun.Load(int3(p, 0)));
        if (g_flags & 2u)  o.y = g_loc0.Load(int3(p, 0));
        if (g_flags & 4u)  o.z = g_loc1.Load(int3(p, 0));
        if (g_flags & 8u)  o.w = g_loc2.Load(int3(p, 0));
    }
    g_packed[p] = o;
}
