// FxCommon.hlsli - UnoFX の「形のあるレイヤー」（.uvfx の layers[]）の共通部。src/renderer/vfx/VfxLayers.h の FxLayerCB と一致させること。
//   1 つのレイヤー = 1 本の hlsl（shaders/vfx/fx/Fx<名前>.hlsl）。頂点バッファは使わない。SV_VertexID から格子（gGrid.x × gGrid.y のマス × gGrid.z 個）を作り、
//   形は VSMain が決める。書き方の約束は docs/VFX_LAYERS.md。
//   * 座標: レイヤーのローカル（m、Y が上、左手系）→ gWorld → gViewProj。行列は転置済みで届くので mul(v, M)。
//   * 色: リニア HDR。トーンマップもガンマもしない。出力は premultiplied（FxAdd / FxAlpha を通す）。
//   * 時刻: gTime だけを使う（フレーム番号や実時計は使わない。vfx_seek で同じ時刻なら同じ絵になる）。
#ifndef UNO_FX_COMMON_HLSLI
#define UNO_FX_COMMON_HLSLI

cbuffer FxLayerCB : register(b0)
{
    float4x4 gViewProj;
    float4x4 gWorld;        // レイヤーのローカル -> ワールド
    float4x4 gInvWorld;
    float4   gCamPos;       // xyz = カメラの位置（ワールド）, w = 正射なら 1
    float4   gCamRight;     // xyz, w = 未使用
    float4   gCamUp;
    float4   gCamFwd;       // xyz = 視線の向き（奥）
    float4   gTime;         // x = レイヤーの時刻（秒。start で 0）, y = 0..1（x / duration）, z = duration, w = エフェクト全体の時刻（秒）
    float4   gLook;         // x = 明るさ（intensity × envelope 済み）, y = soft の距離 m（0 = なし）, z = 乱数の種 0..1, w = gWorld の平均の拡大率
    float4   gColA;         // rgb = 主な色（リニア HDR）, a = 自由
    float4   gColB;
    float4   gColC;
    float4   gP[8];         // params.p0..p7（シェーダーごとに意味を決める。各 hlsl の先頭に書く）
    float4   gDepthP;       // x = projA, y = projB（透視は d = A + B / z、正射は d = A * z + B）, z = 深度あり 1 / なし 0, w = 半解像度で描いている 1
    float4   gScreen;       // x = 幅, y = 高さ, z = 1/幅, w = 1/高さ（今描いている RT。半解像度なら半分の値）
    float4   gSunDir;       // xyz = 表面から太陽へ, w = 1 太陽あり
    float4   gSunCol;       // rgb = 太陽の色 × 強さ
    float4   gAmb;          // rgb = 環境光（一様。IBL の場面では空の明るさを含まないので、FxAmbient を使う）, a = 空の拡散光の強さ
    uint4    gGrid;         // x = segU, y = segV, z = instances, w = 空の拡散光のキューブ（0xFFFFFFFF = 無し）
    uint4    gSrv;          // x = 深度, y = 3D ノイズ（64^3 RGBA8、全方向に繰り返す。中身は下）, z = ゆがみが読むシーン色の写し（blend: distort のときだけ）, w = 半解像度のときの 2x2 の最小 / 最大の線形深度（0xFFFFFFFF = 無し）
    float4   gOwnPos[2];    // このエフェクトの、今光っている lights の強い順に 2 つ。xyz = ワールド位置, w = 届く距離 m（0 = 無し）
    float4   gOwnCol[2];    // rgb = 色 × 強さ（揺らぎと envelope 済み。周りを照らす光と同じ値）
    // 焼いた立体（volume）。直接は使わず、下の FxVolume / FxVolumeGlow / FxVolumeBounds で読む
    float4   gVolA[2];      // 今の時刻の前のコマ: [0] = 箱の lo, w = 次のコマへの割合 0..1、[1] = 箱の hi, w = コマの番号
    float4   gVolB[2];      // 次のコマ: [0] = lo, w = 動きの 1.0 の長さ m、[1] = hi, w = コマの番号
    uint4    gVolTiles;     // xyz = コマを敷き詰めた数, w = コマ数。版 2 は xyz = 濃さ・温度・速度の塊の並び（x, y, 1 枠の奥行き, 枠の数を 8 bit ずつ）, w = 1 枠のページ表の byte 数
    uint4    gVolRes;       // xyz = 格子の数, w = 動きの格子（10 bit ずつ）
    uint4    gVolSrv;       // x = 濃さと温度, y = 動き, z = コマの表（0xFFFFFFFF = volume なし）。版 2 は x = 濃さの塊, y = 速度の塊, z = ページ表, w = 温度と土の塊
    float4   gVolScale;     // x = 濃さの倍率, y = 温度の倍率, z = 1 なら土の割合を持つ, w = 前と次のコマの間の秒
    float4   gQual;         // 時間をかけて描く撮影（docs/VFX_LAYERS.md）: x = 歩幅の倍率, y = 歩数の倍率, z = 歩き出しのずらし 0..1（0 = ずらさない）, w = 主な光へ直接進む歩数（0 = 光の格子を読む）。ふだんは 1, 1, 0, 0
    float4   gVlLo, gVlHi;  // 光の格子の箱（ローカル m）。lo.w = 濃さ 1 の遮り（1/m）, hi.w = 床に落とす影の強さ。読むのは FxVolumeLight.hlsli
    float4   gVlKey;        // 主な光の来る方（ローカル）, w = 1 太陽 / 2 自分の lights / 3 空
    float4   gVlMap;        // xy = 焼いた濃さ → 0..1, zw = 焼いた温度 → 火の強さ
    uint4    gVlSrv;        // x = 光の格子（0xFFFFFFFF = 無し）, yz = 噴くのをやめる時刻と、年齢 1.0 が表す秒（float のビット。VfxLightGrid だけが使う）
    float4   gVolSize;      // 焼いた立体の箱の大きさ（時間の方へならした値）。FxVolumeSize で読む
    float4   gOwnPos2[2], gOwnCol2[2];   // 自分の lights の 3 つ目と 4 つ目（レイヤーに "ownLights": 3 か 4 を書いたときだけ。無ければ w = 0）
    // まわりの灯り（ほかのエフェクトの lights と、場面の点光源・スポット）の強い順に 2 つ。焼いた立体に "light" を書いたレイヤーだけ。読むのは FxVolumeLight.hlsli と VfxLightGrid.hlsl
    float4   gArPos[2];     // xyz = ワールド位置, w = 届く距離 m（0 = 無し）
    float4   gArCol[2];     // rgb = 色 × 強さ × 出し入れの重み, w = スポットの内側の cos
    float4   gArDir[2];     // xyz = スポットの軸, w = 外側の cos（-1 より小さければ点光源）
    float4   gArRest;       // rgb = 選ばれなかった灯りの合計（向きなし）, w = 1 なら物理ライティング単位の減衰
    uint4    gArSrv;        // x = まわりの灯りの格子（0xFFFFFFFF = 無し）, y = 1 なら灯りがある
};
// 3D ノイズ: R = Perlin-Worley（煙・炎の塊）, G = Worley fbm（細かい浸食）, B = リッジ状の fbm（稲妻・血管・炎の筋）, A = なめらかな値ノイズの fbm

SamplerState gFxWrap  : register(s0);   // 線形、繰り返し
SamplerState gFxClamp : register(s1);   // 線形、端で止める

static const float FX_PI  = 3.14159265358979f;
static const float FX_TAU = 6.28318530717959f;

// ---- 頂点 ----
struct FxVIn { uint vid : SV_VertexID; uint iid : SV_InstanceID; };

struct FxV2P
{
    float4 pos   : SV_POSITION;
    float2 uv    : TEXCOORD0;                      // 格子の uv（u = 長さの方向, v = 幅の方向）
    float3 wpos  : TEXCOORD1;                      // ワールド位置
    float3 nrm   : TEXCOORD2;                      // ワールド法線（使わないなら 0）
    float4 a     : TEXCOORD3;                      // 自由
    float4 b     : TEXCOORD4;                      // 自由
    float  viewZ : TEXCOORD5;                      // 線形のビュー深度 m
    nointerpolation uint iid : TEXCOORD6;
};

// 格子の uv（0..1）。1 マス = 2 枚の三角形 = 6 頂点。
float2 FxGridUv(uint vid)
{
    const uint cell = vid / 6u, k = vid % 6u;
    const uint cx = cell % gGrid.x, cy = cell / gGrid.x;
    const uint2 c = uint2((k == 1u || k == 2u || k == 4u) ? 1u : 0u, (k == 2u || k == 4u || k == 5u) ? 1u : 0u);
    return float2(cx + c.x, cy + c.y) / float2(gGrid.xy);
}
float3 FxToWorld(float3 p)    { return mul(float4(p, 1.0f), gWorld).xyz; }
float3 FxDirToWorld(float3 d) { return mul(float4(d, 0.0f), gWorld).xyz; }
float3 FxToLocal(float3 p)    { return mul(float4(p, 1.0f), gInvWorld).xyz; }
float3 FxDirToLocal(float3 d) { return mul(float4(d, 0.0f), gInvWorld).xyz; }

// ローカルの位置と法線から出力を作る。
FxV2P FxEmit(float3 localPos, float3 localNrm, float2 uv, uint iid)
{
    FxV2P o;
    o.wpos  = FxToWorld(localPos);
    o.pos   = mul(float4(o.wpos, 1.0f), gViewProj);
    const float3 n = FxDirToWorld(localNrm);
    o.nrm   = n * rsqrt(max(dot(n, n), 1e-12f));
    o.uv    = uv;
    o.a     = 0; o.b = 0;
    o.viewZ = dot(o.wpos - gCamPos.xyz, gCamFwd.xyz);
    o.iid   = iid;
    return o;
}
// 捨てる頂点（画面の外）。見えない時刻のレイヤーや instance に使う
FxV2P FxCull() { FxV2P o = (FxV2P)0; o.pos = float4(2.0f, 2.0f, 2.0f, 1.0f); return o; }

// 形の部品（uv 0..1 -> 単位の形。半径 1）
float3 FxSphere(float2 uv) { const float a = uv.x * FX_TAU, b = uv.y * FX_PI; return float3(cos(a) * sin(b), cos(b), sin(a) * sin(b)); }
float3 FxDome(float2 uv)   { const float a = uv.x * FX_TAU, b = uv.y * FX_PI * 0.5f; return float3(cos(a) * sin(b), cos(b), sin(a) * sin(b)); }   // v = 0 が頂上、1 が縁
float3 FxTube(float2 uv)   { const float a = uv.x * FX_TAU; return float3(cos(a), uv.y, sin(a)); }                                             // 高さ 0..1
float3 FxDisc(float2 uv)   { const float a = uv.x * FX_TAU; return float3(cos(a) * uv.y, 0.0f, sin(a) * uv.y); }                               // 地面の円盤
float3 FxPlane(float2 uv)  { return float3(uv.x * 2.0f - 1.0f, 0.0f, uv.y * 2.0f - 1.0f); }                                                    // 地面の四角（-1..1）
// カメラを向く四角（ワールドのずらし量。w, h は半寸法 m）
float3 FxBillboard(float2 uv, float w, float h) { return gCamRight.xyz * ((uv.x * 2.0f - 1.0f) * w) + gCamUp.xyz * ((1.0f - uv.y * 2.0f) * h); }
// 帯（リボン）: 進む向き tangent に直交して、カメラを向く幅の向き（ワールド）
float3 FxRibbonSide(float3 worldPos, float3 worldTangent)
{
    const float3 toCam = gCamPos.w > 0.5f ? -gCamFwd.xyz : gCamPos.xyz - worldPos;
    const float3 s = cross(worldTangent, toCam);
    return s * rsqrt(max(dot(s, s), 1e-12f));
}

// ---- 乱数とノイズ（自前。整数のハッシュ）----
uint  FxPcg(uint v) { const uint s = v * 747796405u + 2891336453u; const uint w = ((s >> ((s >> 28u) + 4u)) ^ s) * 277803737u; return (w >> 22u) ^ w; }
float FxRand(uint id, uint salt) { return float(FxPcg(FxPcg(id + salt * 0x9E3779B9u) ^ asuint(gLook.z)) >> 8) * (1.0f / 16777216.0f); }
float FxHash2(int2 p) { return float(FxPcg(asuint(p.x) ^ FxPcg(asuint(p.y))) >> 8) * (1.0f / 16777216.0f); }
float FxNoise2(float2 p)
{
    const float2 i = floor(p), f = p - i, u = f * f * (3.0f - 2.0f * f);
    const int2 q = int2(i);
    return lerp(lerp(FxHash2(q), FxHash2(q + int2(1, 0)), u.x), lerp(FxHash2(q + int2(0, 1)), FxHash2(q + int2(1, 1)), u.x), u.y);
}
float FxFbm2(float2 p, int oct)
{
    float v = 0.0f, a = 0.5f;
    for (int k = 0; k < oct; ++k) { v += a * FxNoise2(p); p = float2(0.8f * p.x - 0.6f * p.y, 0.6f * p.x + 0.8f * p.y) * 2.03f + float2(17.1f, 31.7f); a *= 0.5f; }
    return v;
}
// 3D ノイズのテクスチャ（gSrv.y）。uvw は 1 で一周。無ければ 0.5
float4 FxNoise3(float3 uvw, float lod)
{
    if (gSrv.y == 0xFFFFFFFFu) return float4(0.5f, 0.5f, 0.5f, 0.5f);
    Texture3D<float4> t = ResourceDescriptorHeap[gSrv.y];
    return t.SampleLevel(gFxWrap, uvw, lod);
}

// ---- 動きの部品 ----
float  FxSat(float x) { return saturate(x); }
float  FxBell(float x) { return exp(-x * x); }
float  FxStep(float a, float b, float x) { return smoothstep(a, b, x); }
float  FxGate(float a, float b, float c, float d, float t) { return smoothstep(a, b, t) * (1.0f - smoothstep(c, d, t)); }   // a..b で立ち上がり、c..d で消える
float  FxEaseOut(float x) { return 1.0f - pow(1.0f - saturate(x), 3.0f); }
float  FxEaseIn(float x)  { x = saturate(x); return x * x * x; }
float2 FxRot(float2 p, float a) { const float c = cos(a), s = sin(a); return float2(c * p.x - s * p.y, s * p.x + c * p.y); }
float3 FxAround(float3 v, float3 axis, float a) { const float c = cos(a); return v * c + cross(axis, v) * sin(a) + axis * dot(axis, v) * (1.0f - c); }
// 画面で 1 画素より細くならない線（x = 中心からの距離, w = 太さ）。細いときは薄くする
float  FxLine(float x, float w) { const float px = max(fwidth(x), 1e-6f); const float ww = max(w, px); return FxBell(x / ww) * min(1.0f, w / px); }
// 1 画素より細かい模様は平均（0.5）へならす fbm。q の 1 画素分の変化が細かさの上限になる（PSMain だけ）。1 画素より粗い段は FxFbm2 とまったく同じ
//   細い筋を FxFbm2 で描くと、画素の段ごとに筋が出たり消えたりして点線に見える。帯・斬撃・光線の筋はこちらを使う
float FxFbm2Px(float2 q, int oct)
{
    const float2 w = fwidth(q);
    float px = max(w.x, w.y), v = 0.0f, a = 0.5f; float2 p = q;
    for (int k = 0; k < oct; ++k)
    {
        const float keep = 1.0f - smoothstep(0.40f, 0.90f, px);
        v += a * (keep > 0.0f ? lerp(0.5f, FxNoise2(p), keep) : 0.5f);
        p = float2(0.8f * p.x - 0.6f * p.y, 0.6f * p.x + 0.8f * p.y) * 2.03f + float2(17.1f, 31.7f); a *= 0.5f; px *= 2.03f;
    }
    return v;
}
// 縁の光り（1 = 縁）
float  FxFresnel(float3 worldNrm, float3 worldPos, float p)
{
    const float3 v = gCamPos.w > 0.5f ? -gCamFwd.xyz : normalize(gCamPos.xyz - worldPos);
    return pow(saturate(1.0f - abs(dot(normalize(worldNrm), v))), p);
}
// 黒体の色（最大の成分が 1 になる見た目用の近似。kelvin 800..6000）
float3 FxFire(float kelvin)
{
    const float t = saturate((kelvin - 800.0f) / 5200.0f);
    return float3(1.0f, saturate(pow(t, 0.85f) * 1.32f), saturate(pow(max(t - 0.12f, 0.0f), 1.6f) * 1.25f));
}

// ---- 照明の部品 ----
// 環境光（向き n から来る空の光。面にも煙にも、そのまま色に掛ける）。空の無い場面では一様な gAmb
float3 FxAmbient(float3 n)
{
    if (gGrid.w == 0xFFFFFFFFu) return gAmb.rgb;
    TextureCube<float4> t = ResourceDescriptorHeap[gGrid.w];
    return t.SampleLevel(gFxClamp, n, 0.0f).rgb * gAmb.a;
}
// 自分の lights が worldPos に届ける光（減衰つきの色。向きは見ない）。煙なら位相関数を、面なら dot(n, l) / FX_PI を掛けて使う
float3 FxOwnLight(float3 worldPos)
{
    float3 sum = 0.0f;
    for (uint k = 0u; k < 2u; ++k)
    {
        if (gOwnPos[k].w <= 0.0f) continue;
        const float a = saturate(1.0f - length(gOwnPos[k].xyz - worldPos) / gOwnPos[k].w);
        sum += gOwnCol[k].rgb * (a * a);   // 床や柱に当たるときと同じ減衰
    }
    [branch] if (gOwnPos2[0].w > 0.0f)
        for (uint j = 0u; j < 2u; ++j)
        {
            const float a = saturate(1.0f - length(gOwnPos2[j].xyz - worldPos) / max(gOwnPos2[j].w, 1e-3f));
            sum += gOwnCol2[j].rgb * (a * a);
        }
    return sum;
}
// まわりの灯り k（0 か 1）が worldPos に届ける光（床や物に当たるときと同じ減衰と円錐。向きと煙の影は見ない）
float3 FxAround(uint k, float3 worldPos)
{
    const float3 d = worldPos - gArPos[k].xyz;
    const float  len = length(d), x = len / max(gArPos[k].w, 1e-4f), a = saturate(1.0f - x), w = saturate(1.0f - x * x * x * x);
    const float  cone = gArDir[k].w < -1.0f ? 1.0f : saturate((dot(d, gArDir[k].xyz) / max(len, 1e-4f) - gArDir[k].w) / max(gArCol[k].w - gArDir[k].w, 0.001f));
    return gArCol[k].rgb * ((gArRest.w > 0.5f ? w * w / max(len * len, 0.0625f) : a * a) * cone * cone);
}
// ビュー深度 viewZ での 1 画素の大きさ m（線を 1 画素より細くしないため）
float FxPxWorld(float viewZ)
{
    const float py = length(float3(gViewProj[0][1], gViewProj[1][1], gViewProj[2][1]));
    return (gCamPos.w > 0.5f ? 1.0f : max(viewZ, 0.01f)) * 2.0f * gScreen.w / py;
}
// 火花・糸・帯の太さ（VSMain）。w = 芯の太さ m（明るさが FxBell(距離 / w) で落ちる形の w）, viewZ = その点のビュー深度
//   戻り値 x = 描く芯の太さ m（画面で 1 画素を下回らない）, y = 明るさの倍率（太らせた分だけ下げる。線全体の光の量は同じ）。1 画素以上なら (w, 1) のまま
//   帯は芯の 2.5 倍以上の幅で張り、PSMain は FxBell(距離 / x) * y で塗る。saturate(1 - v * v) のように端で切れる形は、1〜2 画素のとき数珠になるので細い線には使わない
float2 FxThin(float w, float viewZ)
{
    const float ww = max(w, FxPxWorld(viewZ));
    return float2(ww, w / max(ww, 1e-6f));
}
// 深度から戻した床の座標 p（m）の 1 画素の大きさ（PSMain）。length(fwidth(p)) と同じ値で、手前の物の縁をまたぐ所だけ、床としてあり得る大きさに抑える
//   （fwidth のままだと、縁の画素で線の太さが無限大になり、床の模様が白い破線になって出る）。wp = その床のワールド位置
float FxFloorPx(float2 p, float3 wp)
{
    const float3 rd = wp - gCamPos.xyz; const float z = dot(rd, gCamFwd.xyz);
    const float c = gCamPos.w > 0.5f ? abs(gCamFwd.y) : abs(rd.y) * rsqrt(max(dot(rd, rd), 1e-12f));
    return min(length(fwidth(p)), FxPxWorld(z) * 2.0f / max(c, 0.02f) * length(FxDirToLocal(float3(1, 0, 0))));
}

// ---- 深度 ----
float FxSceneZ(float2 svPos)   // 奥の不透明な面までの線形のビュー深度 m（無ければ 1e9）
{
    if (gDepthP.z < 0.5f || gSrv.x == 0xFFFFFFFFu) return 1e9f;
    if (gDepthP.w > 0.5f)   // 半解像度: 同じ場所の 2x2 画素で一番手前の面。合成が同じ値で画素を選ぶので、物の縁でにじまない
    {
        Texture2D<float2> mm = ResourceDescriptorHeap[gSrv.w];
        const float z = mm.Load(int3(int2(svPos), 0)).x;
        return z >= 59999.0f ? 1e9f : z;
    }
    Texture2D<float> t = ResourceDescriptorHeap[gSrv.x];
    uint w, h; t.GetDimensions(w, h);
    const float d = t.Load(int3(int2(svPos * float2(w, h) * gScreen.zw), 0));
    if (d >= 1.0f) return 1e9f;
    if (gCamPos.w > 0.5f) return (d - gDepthP.y) / gDepthP.x;
    return gDepthP.y / min(d - gDepthP.x, -1e-9f) ;
}
// 物との境目をなじませる（0 = 接している, 1 = 離れている）
float FxSoft(FxV2P i)
{
    if (gLook.y <= 0.0f) return gDepthP.w > 0.5f && FxSceneZ(i.pos.xy) < i.viewZ ? 0.0f : 1.0f;   // 半解像度は深度テストが粗いので、ここで隠す
    return saturate((FxSceneZ(i.pos.xy) - i.viewZ) / gLook.y);
}

// ---- 出力（premultiplied）----
float4 FxAdd(float3 rgb)              { return float4(max(rgb, 0.0f) * gLook.x, 0.0f); }                    // 加算
float4 FxAlpha(float3 rgb, float a)   { a = saturate(a); return float4(max(rgb, 0.0f) * gLook.x * a, a); }  // 透過
float4 FxMix(float3 add, float3 rgb, float a) { a = saturate(a); return float4(max(add, 0.0f) * gLook.x + max(rgb, 0.0f) * a, a); }   // 光る成分 + 遮る成分（煙の中の炎など）
float4 FxSolid(float3 rgb)            { return float4(max(rgb, 0.0f), 1.0f); }                              // 不透明（blend: solid。深度を書く）
// ---- 立体の歩き方（時間をかけて描く撮影で細かくなる。ふだんは渡した値のまま）----
uint  FxSteps(uint n)    { return max(uint(float(n) * gQual.y + 0.5f), 1u); }
float FxStride(float s)  { return s * gQual.x; }
float FxFirstStep()      { return gQual.z > 0.0f ? 0.15f + 0.85f * gQual.z : 1.0f; }   // 中へ入って最初の 1 歩だけに掛ける。枚数を重ねると、歩幅の段が消える
// ---- 焼いた立体（レイヤーの "volume": "….uvol"）----
//   p = ローカルの位置 m, t = 立体の時刻（秒）。ふつうは gTime.x。ほかの時刻も読めるが、1 回ごとにコマの表を引くので重い
//   コマの間は、次のコマの動きに沿って両側から寄せて混ぜる（コマの切り替わりが見えない）。最初より前と最後より後は、そのコマで止まる
struct FxVolRow { float t; float3 lo, hi; float motion; };                  // 32 byte。VfxVolume.h の VolumeFrame と一致
struct FxVolPair { float3 loA, hiA, loB, hiB; float f, motion; uint a, b; };
FxVolRow FxVolLoad(uint i)
{
    ByteAddressBuffer tb = ResourceDescriptorHeap[gVolSrv.z];
    const float4 r0 = asfloat(tb.Load4(i * 32u)), r1 = asfloat(tb.Load4(i * 32u + 16u));
    FxVolRow r; r.t = r0.x; r.lo = r0.yzw; r.hi = r1.xyz; r.motion = r1.w;
    return r;
}
FxVolPair FxVolAt(float t)
{
    FxVolPair v;
    v.loA = gVolA[0].xyz; v.hiA = gVolA[1].xyz; v.loB = gVolB[0].xyz; v.hiB = gVolB[1].xyz;
    v.f = gVolA[0].w; v.motion = gVolB[0].w; v.a = uint(gVolA[1].w); v.b = uint(gVolB[1].w);
#ifndef FX_VOLUME2
    if (t < gTime.x || t > gTime.x)   // 版 2 は、今の時刻のコマしか GPU に無い
    {
        uint lo = 0u, hi = gVolTiles.w - 1u;                                // t 以下で一番後のコマ
        [loop] while (lo < hi) { const uint m = (lo + hi + 1u) >> 1u; if (FxVolLoad(m).t <= t) lo = m; else hi = m - 1u; }
        const FxVolRow A = FxVolLoad(lo), B = FxVolLoad(min(lo + 1u, gVolTiles.w - 1u));
        v.loA = A.lo; v.hiA = A.hi; v.loB = B.lo; v.hiB = B.hi; v.motion = B.motion;
        v.a = lo; v.b = min(lo + 1u, gVolTiles.w - 1u);
        v.f = B.t > A.t ? saturate((t - A.t) / (B.t - A.t)) : 0.0f;
    }
#endif
    return v;
}
// 箱の中の位置 → 敷き詰めた 1 枚の uvw。半マス内側で止める（隣のコマが混ざらない。箱の端は 0 で焼いてあるので外も 0 になる）
float3 FxVolUv(float3 p, float3 lo, float3 hi, uint i, float3 res)
{
    const float3 half1 = 0.5f / res, u = clamp((p - lo) / (hi - lo), half1, 1.0f - half1);
    const uint3 tile = uint3(i % gVolTiles.x, i / gVolTiles.x % gVolTiles.y, i / (gVolTiles.x * gVolTiles.y));
    return (float3(tile) + u) / float3(gVolTiles.xyz);
}
float3 FxVolMotionRes() { return float3(gVolRes.w & 1023u, (gVolRes.w >> 10u) & 1023u, gVolRes.w >> 20u); }
// ---- 版 2（中身のある塊だけ）: ページ表を 1 回引いてから塊を読む ----
// GPU のページ表は u32: 塊の置き場 x | y << 8 | z << 16（枠の中。CPU が番号から直しておく。PS で割り算をしない）、0xFFFFFFFF = 空
// 版 1 と版 2 は、実行時の分岐ではなく別のシェーダーにする（1 本にまとめると、版 1 の爆発まで 1.5 倍遅くなった）。版 2 用は FX_VOLUME2=1 を付けて Fx<名前>_PS2 に
#ifdef FX_VOLUME2
#define FxVolBricks() true
#else
#define FxVolBricks() false
#endif
// kind 0 濃さ, 1 温度, 2 速度（w = 近くの火）, 3 土の割合。slot = 枠の番号
float4 FxBrick(uint kind, uint slot, float3 p, float3 lo, float3 hi)
{
    const uint3 nd = gVolRes.xyz, nt = (nd + 1u) / 2u, nv = (nd + 3u) / 4u, n = kind == 0u ? nd : kind == 2u ? nv : nt;
    const uint3 pd = (nd + 13u) / 14u, pt = (nt + 13u) / 14u, pv = (nv + 13u) / 14u, pn = kind == 0u ? pd : kind == 2u ? pv : pt;
    const uint  cd = pd.x * pd.y * pd.z, ct = pt.x * pt.y * pt.z, first = kind == 0u ? 0u : kind == 1u ? cd : kind == 2u ? cd + ct : cd + ct + pv.x * pv.y * pv.z;
    const float3 g = clamp((p - lo) / (hi - lo) * float3(n), 0.5f, float3(n) - 0.5f);
    const uint3 b = uint3((g - 0.5f) / 14.0f);
    ByteAddressBuffer pages = ResourceDescriptorHeap[gVolSrv.z];
    const uint  id = pages.Load(slot * gVolTiles.w + (first + b.x + pn.x * (b.y + pn.y * b.z)) * 4u);
    [branch] if (id == 0xFFFFFFFFu) return 0.0f;
    const uint  k = kind == 0u ? gVolTiles.x : kind == 2u ? gVolTiles.z : gVolTiles.y;
    const uint3 a = uint3(k & 255u, (k >> 8u) & 255u, (k >> 16u) & 255u);
    const uint3 c = uint3(id & 255u, (id >> 8u) & 255u, (id >> 16u) + slot * a.z);
    const float3 uvw = (float3(c * 16u) + g - float3(b * 14u) + 1.0f) / (16.0f * float3(a.xy, a.z * (k >> 24u)));
    Texture3D<float4> tex = ResourceDescriptorHeap[kind == 0u ? gVolSrv.x : kind == 2u ? gVolSrv.y : gVolSrv.w];
    return tex.SampleLevel(gFxClamp, uvw, 0);
}
// 温度。火の明るさは温度の約 3.6 乗なので、半分の格子を直線補間で読むと、補間の折れ目が四角と筋に見える。
// 時間をかけて描く撮影では 3 次 B-spline（直線補間 8 回）で読む。ふだんは 1 回（素材の側で、書き出す前に軽くぼかしてある）
float FxBrickTemp(uint slot, float3 p, float3 lo, float3 hi)
{
    [branch] if (gQual.y <= 1.01f) return FxBrick(1u, slot, p, lo, hi).x;
    const float3 n = float3((gVolRes.xyz + 1u) / 2u), cell = (hi - lo) / n, g = (p - lo) / cell - 0.5f, i = floor(g), f = g - i, f2 = f * f, f3 = f2 * f;
    const float3 w0 = (1.0f - 3.0f * f + 3.0f * f2 - f3) / 6.0f, w1 = (4.0f - 6.0f * f2 + 3.0f * f3) / 6.0f, w3 = f3 / 6.0f, a = w0 + w1, b = 1.0f - a;
    const float3 q[2] = { lo + (i - 0.5f + w1 / a) * cell, lo + (i + 1.5f + w3 / b) * cell };   // 2 マスずつをまとめて読む位置
    float s = 0.0f;
    [loop] for (uint k = 0u; k < 8u; ++k)
    {
        const uint3 c = uint3(k & 1u, (k >> 1u) & 1u, k >> 2u);
        s += (c.x ? b.x : a.x) * (c.y ? b.y : a.y) * (c.z ? b.z : a.z) * FxBrick(1u, slot, float3(q[c.x].x, q[c.y].y, q[c.z].z), lo, hi).x;
    }
    return s;
}
float3 FxVolMotion(FxVolPair v, float3 p)
{
    if (FxVolBricks()) return FxBrick(2u, v.b, p, v.loB, v.hiB).xyz * v.motion;
    Texture3D<float4> m = ResourceDescriptorHeap[gVolSrv.y];
    return m.SampleLevel(gFxClamp, FxVolUv(p, v.loB, v.hiB, v.b, FxVolMotionRes()), 0).xyz * v.motion;
}
static float3 gFxVolD;           // 最後に FxVolume が読んだ動き
static bool   gFxVolTemp = true;  // false の間、版 2 の FxVolume は温度を読まない（表面を探すだけの点を安くする）
// 直前の FxVolume の場所の流れ（ローカル m/s。読み込みは増えない）。1 コマしか無ければ 0
float3 FxVolumeVel() { return gVolScale.w > 1e-4f ? gFxVolD / -gVolScale.w : 0.0f; }
// 前後のコマの速度を時刻で混ぜた流れ（m/s）。FxVolumeVel は次のコマの速度だけなので、コマの替わり目で飛ぶ。模様を長めに流すときはこちら（読み込みが 1 回増える。FxVolume の直後に呼ぶ）
float3 FxVolumeFlow(float3 p, float t)
{
    if (gVolSrv.x == 0xFFFFFFFFu || gVolScale.w <= 1e-4f) return 0.0f;
    FxVolPair v = FxVolAt(t);
    const float f = v.f;
    v.b = v.a; v.loB = v.loA; v.hiB = v.hiA;
    return lerp(FxVolMotion(v, p), gFxVolD, f) / -gVolScale.w;
}
// x = 濃さ, y = 温度
float2 FxVolume(float3 p, float t)
{
    if (gVolSrv.x == 0xFFFFFFFFu) return 0.0f;
    const FxVolPair v = FxVolAt(t);
    const float3 d = FxVolMotion(v, p), res = float3(gVolRes.xyz);
    gFxVolD = d;
    [branch] if (FxVolBricks())
    {
        const float3 pa = p + v.f * d, pb = p - (1.0f - v.f) * d;
        const float da = FxBrick(0u, v.a, pa, v.loA, v.hiA).x, db = FxBrick(0u, v.b, pb, v.loB, v.hiB).x;
        const float ta = gFxVolTemp && da > 0.0f ? FxBrickTemp(v.a, pa, v.loA, v.hiA) : 0.0f, tb = gFxVolTemp && db > 0.0f ? FxBrickTemp(v.b, pb, v.loB, v.hiB) : 0.0f;
        return lerp(float2(da, ta), float2(db, tb), v.f) * gVolScale.xy;
    }
    Texture3D<float2> tex = ResourceDescriptorHeap[gVolSrv.x];
    const float2 a = tex.SampleLevel(gFxClamp, FxVolUv(p + v.f * d, v.loA, v.hiA, v.a, res), 0);
    const float2 b = tex.SampleLevel(gFxClamp, FxVolUv(p - (1.0f - v.f) * d, v.loB, v.hiB, v.b, res), 0);
    return lerp(a, b, v.f) * gVolScale.xy;
}
// 濃さだけを、今の時刻で読む。動きは、直前の FxVolume の値を使い回す（影のために、すぐ近くを読む用。版 2 では読み込みが 1/2 以下）
float FxVolumeNear(float3 p)
{
    if (gVolSrv.x == 0xFFFFFFFFu) return 0.0f;
    const float  f = gVolA[0].w;
    const float3 pa = p + f * gFxVolD, pb = p - (1.0f - f) * gFxVolD, loA = gVolA[0].xyz, hiA = gVolA[1].xyz, loB = gVolB[0].xyz, hiB = gVolB[1].xyz;
    const uint   a = uint(gVolA[1].w), b = uint(gVolB[1].w);
    [branch] if (FxVolBricks()) return lerp(FxBrick(0u, a, pa, loA, hiA).x, FxBrick(0u, b, pb, loB, hiB).x, f) * gVolScale.x;
    const float3 res = float3(gVolRes.xyz);
    Texture3D<float2> tex = ResourceDescriptorHeap[gVolSrv.x];
    return lerp(tex.SampleLevel(gFxClamp, FxVolUv(pa, loA, hiA, a, res), 0).x, tex.SampleLevel(gFxClamp, FxVolUv(pb, loB, hiB, b, res), 0).x, f) * gVolScale.x;
}
// 近くの火の明るさ 0..1（粗い格子。煙が内側から照らされる分）
float FxVolumeGlow(float3 p, float t)
{
    if (gVolSrv.x == 0xFFFFFFFFu) return 0.0f;
    const FxVolPair v = FxVolAt(t);
    const float3 d = FxVolMotion(v, p), res = FxVolMotionRes();
    if (FxVolBricks()) return saturate(lerp(FxBrick(2u, v.a, p + v.f * d, v.loA, v.hiA).w, FxBrick(2u, v.b, p - (1.0f - v.f) * d, v.loB, v.hiB).w, v.f));
    Texture3D<float4> m = ResourceDescriptorHeap[gVolSrv.y];
    return saturate(lerp(m.SampleLevel(gFxClamp, FxVolUv(p + v.f * d, v.loA, v.hiA, v.a, res), 0).w,
                         m.SampleLevel(gFxClamp, FxVolUv(p - (1.0f - v.f) * d, v.loB, v.hiB, v.b, res), 0).w, v.f));
}
// 時間の方へならした箱の幅 xyz と、上の端 w。模様の細かさや高さの目安は、FxVolumeBounds ではなくこちらで決める（箱は段で変わるので、模様が 1 コマで飛ぶ）
float4 FxVolumeSize() { return gVolSize; }
// 濃さのうち土が占める割合 0..1（0 = すす、1 = 土）。持たない素材では 0。色は VlAlbedo(すす, 土, 割合) で混ぜる
float FxVolumeSoil(float3 p, float t)
{
    if (gVolSrv.x == 0xFFFFFFFFu || !FxVolBricks() || gVolScale.z < 0.5f) return 0.0f;
    const FxVolPair v = FxVolAt(t);
    const float3 d = FxVolMotion(v, p);
    return lerp(FxBrick(3u, v.a, p + v.f * d, v.loA, v.hiA).x, FxBrick(3u, v.b, p - (1.0f - v.f) * d, v.loB, v.hiB).x, v.f);
}
// 今の時刻（gTime.x）の箱。コマの間もなめらかに動く。volume が無ければ lo > hi（RvBoxVS は描かない）
void FxVolumeBounds(out float3 lo, out float3 hi)
{
    if (gVolSrv.x == 0xFFFFFFFFu) { lo = 1.0f; hi = -1.0f; return; }
    lo = lerp(gVolA[0].xyz, gVolB[0].xyz, gVolA[0].w);
    hi = lerp(gVolA[1].xyz, gVolB[1].xyz, gVolA[0].w);
}
// 口から噴き出した煙の先頭より先か（0 = まだ届いていない所の手前, 1 = 先）。繰り返しの素材の出始めに、まだ出ていない煙の形と影を消す（FxSmokePlume と光の格子で同じ式を使う）
float FxEmitAhead(float3 p, float t) { return smoothstep(0.0f, 0.35f, length(p - float3(0.0f, 0.16f, 0.0f)) - 0.35f - 2.6f * t / (1.0f + t) - 0.30f * pow(max(t - 1.0f, 0.0f), 2.0f)); }
// ---- 空気のゆがみ（blend: "distort" のレイヤーだけ）----
// PSMain の最後に return FxDistort(offset, mask);（PSMain の引数の名前は i のまま）。
//   offset = ずらす量（画面の高さ = 1、+x 右 / +y 下）。intensity × envelope が掛かる。mask 0..1 = 効かせる割合（縁を 0 へ落とすと境目が出ない）
//   FxDistortRGB(offset, mask, spread) は、赤と青を offset の ±spread 倍だけ離す（0.1〜0.3）
#define FxDistort(offset, mask)            FxDistortAt(i, offset, mask, 0.0f)
#define FxDistortRGB(offset, mask, spread) FxDistortAt(i, offset, mask, spread)

// svPos を線形補間するときに混ざる 4 画素のうち、一番手前の線形深度（1 回の読み取り）
float FxNearZ4(float2 svPos)
{
    if (gDepthP.z < 0.5f || gSrv.x == 0xFFFFFFFFu) return 1e9f;
    Texture2D<float> t = ResourceDescriptorHeap[gSrv.x];
    const float4 g = t.GatherRed(gFxClamp, svPos * gScreen.zw);
    const float  d = min(min(g.x, g.y), min(g.z, g.w));   // 深度は奥ほど大きい
    if (d >= 1.0f) return 1e9f;
    return gCamPos.w > 0.5f ? (d - gDepthP.y) / gDepthP.x : gDepthP.y / min(d - gDepthP.x, -1e-9f);
}
// ずらした先が、ゆがみの面より手前の物なら、ずらす量を縮める（手前の物の色がにじまない）。3 色で同じ割合にする（色の切れ目が出ない）
//   色ずれがあるときは一番外と一番内の 2 点で見る（その間に収まる細い物は見落とす）
//   画面の外を読む向きは、端の手前でなめらかに縮める（端の色が帯に伸びない。端までの半分より短いずれは変えない）
float2 FxClearOffset(FxV2P i, float2 offPx, float spread)
{
    const float2 room = max(lerp(i.pos.xy - 0.5f, gScreen.xy - 0.5f - i.pos.xy, step(0.0f, offPx)), 1e-3f), k0 = max(abs(offPx) * (1.0f + abs(spread)) / room, 0.5f);
    offPx *= (1.0f - 0.25f / k0) / k0;   // k0 = 0.5 で 1
    [unroll] for (uint k = 0u; k < 3u; ++k)
    {
        float z = FxNearZ4(clamp(i.pos.xy + offPx * (1.0f + spread), 0.5f, gScreen.xy - 0.5f));
        if (spread != 0.0f) z = min(z, FxNearZ4(clamp(i.pos.xy + offPx * (1.0f - spread), 0.5f, gScreen.xy - 0.5f)));
        if (z >= i.viewZ) break;
        offPx *= k < 2u ? 0.45f : 0.0f;
    }
    return offPx;
}
float4 FxDistortAt(FxV2P i, float2 offset, float mask, float spread)
{
    if (gSrv.z == 0xFFFFFFFFu || mask <= 0.0f) discard;
    // 接している所は、なじませる（物を突き抜けた面の切り口が見えない）
    mask = saturate(mask) * FxSoft(i);
    const float2 px = FxClearOffset(i, offset * (gLook.x * gScreen.y), spread);
    Texture2D<float4> t = ResourceDescriptorHeap[gSrv.z];
    uint w, h; t.GetDimensions(w, h);   // 写しは描画の大きさ以上（余りは読まない）
    const float2 inv = 1.0f / float2(w, h), lim = gScreen.xy - 0.5f;
    float3 c = t.SampleLevel(gFxClamp, clamp(i.pos.xy + px, 0.5f, lim) * inv, 0).rgb;
    if (spread != 0.0f)
    {
        c.r = t.SampleLevel(gFxClamp, clamp(i.pos.xy + px * (1.0f + spread), 0.5f, lim) * inv, 0).r;
        c.b = t.SampleLevel(gFxClamp, clamp(i.pos.xy + px * (1.0f - spread), 0.5f, lim) * inv, 0).b;
    }
    return float4(c * mask, mask);
}

// 不透明の部品の簡単な照明（太陽 + 環境光）
float3 FxLit(float3 albedo, float3 n) { return albedo * (FxAmbient(n) + gSunCol.rgb * (saturate(dot(n, gSunDir.xyz)) / FX_PI)); }

#endif
