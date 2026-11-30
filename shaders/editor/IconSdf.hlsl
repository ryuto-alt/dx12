// IconSdf.hlsl - ビューポートのアイコン（W2-A6 / RM-W2B2）。SDF のアトラスから一定の大きさの四角形を描く。
//
// ポスト後のバックバッファ（LDR）へ、EditorIconsFeature がビューポートの矩形に重ねる。IconBillboard.hlsl（LINELIST の 1px の線）は
// A/B 用の旧の経路として残してあり、これは新しい経路。TAA・露出を通らないので、ジッタ無しの viewProj で置く。
//
//   四角形 … インスタンスの 1 個 = 1 アイコン。VS で 20 論理 px × DPI（光輪の半径 + 余白の大きさ）の四角形にし、30m より遠いものは 0.8 倍に縮める（α は落とさない）。
//   線     … coverage = saturate((halfStroke − d) / fwidth(d) + 0.5)。d は中心線までの距離（px）。線 1.35 論理 px、光輪（暗い縁）はその外へ膨らませる。
//   輪     … 光輪の半径 13 論理 px（ピッキングと同じ定数 = ScenePick.h の kIconHaloRadiusLogical）。ホバーは t1 55% の縁、選択は白 2px の輪だけ。
//   遮蔽   … シーンの深度（レンダー解像度）をアイコンの中心の 1 画素で読み、手前に面があれば全体を α 35% にする（VS で決める。グリッドと同じ線形深度の式）。
//   合成   … 乗算済みアルファ（ONE, INV_SRC_ALPHA）。色は sRGB の値のまま（バックバッファは UNORM）。
//
// 定数の並びは src/editor/viewport/EditorIconsDraw.cpp の IconCB と一致させること（EditorLines.hlsl も同じ CB）。

cbuffer VpCB : register(b0)
{
    row_major float4x4 viewProj;   // ジッタ無し（DirectXMath の並びのまま。mul(v, M)）
    float4 camPos;       // xyz = カメラ位置, w = 1 なら正射
    float4 camFwd;       // xyz = カメラの前方（ワールド）
    float4 vpRect;       // バックバッファ上のビューポート: left, top, w, h
    float4 depthInfo;    // x = レンダー解像度 W, y = H, z = proj._33, w = proj._43
    float4 params;       // x = DPI 倍率, y = 深度を使うなら 1, z = 隠れたときの α, w = 遠いときの縮小率
    float4 sizes;        // x = 光輪の半径 px, y = 線幅 px, z = 光輪（暗い縁）の膨らみ px, w = 20 論理 px の四角形の大きさ px
    float4 sdf;          // x = アトラスの列数, y = 行数, z = テクセル / 単位, w = セルが覆う単位数
    float4 sdf2;         // x = アトラスの幅, y = 高さ, z = SDF の範囲（テクセル）, w = 描き込まれた線幅（単位）
    float4 colHalo;      // 暗い縁（rgb = sRGB, a = 不透明度）
    float4 colRing;      // 選択の輪（白）
    float4 colHover;     // ホバーの縁
    float4 farInfo;      // x = 縮め始める距離 m, y = 縮め切る距離 m
};

Texture2D<float> g_atlas : register(t0);
Texture2D<float> g_depth : register(t1);
SamplerState     g_lin   : register(s0);

static const uint kFlagHover = 1u;
static const uint kFlagSelected = 2u;

struct VSIn
{
    float3 center : POSITION;
    uint   cell   : TEXCOORD0;
    float4 color  : COLOR;      // R8G8B8A8_UNORM
    uint   flags  : TEXCOORD1;
    float  scale  : TEXCOORD2;
    uint   id     : SV_VertexID;
};

struct VSOut
{
    float4 pos : SV_POSITION;
    float2 lp  : TEXCOORD0;                  // 中心からの画素の位置（px、y 下向き）
    nointerpolation float4 color : COLOR;
    nointerpolation uint   cell  : TEXCOORD1;
    nointerpolation uint   flags : TEXCOORD2;
    nointerpolation float  glyph : TEXCOORD3;   // 16 単位の枠の一辺 px（縮小を含む）
    nointerpolation float  vis   : TEXCOORD4;   // 1 = 見える, params.z = 隠れている
};

VSOut VSMain(VSIn v)
{
    VSOut o;
    o.color = v.color;
    o.cell  = v.cell;
    o.flags = v.flags;
    o.lp    = float2(0, 0);
    o.glyph = 0;
    o.vis   = 1;

    float4 c = mul(float4(v.center, 1.0), viewProj);
    if (c.w <= 1e-4 || c.z < 0.0)      // カメラの後ろ / 近面の手前
    {
        o.pos = float4(2.0, 2.0, 2.0, 1.0);
        return o;
    }
    const float3 rel = v.center - camPos.xyz;
    const float  viewZ = dot(rel, camFwd.xyz);
    const float  farK = lerp(1.0, params.w, saturate((viewZ - farInfo.x) / max(farInfo.y - farInfo.x, 1e-3)));
    const float  sc = farK * v.scale;

    // 光輪の半径 + 輪の太さぶんの余白が入る大きさ（ピクセルの半径）。輪は縮めない（ピッキングと同じ定数）。
    const float quadHalf = sizes.x + 2.0 * params.x + 1.0;
    const float2 corner = float2((v.id & 1) ? 1.0 : -1.0, (v.id & 2) ? -1.0 : 1.0);   // y 上向き = +1（id 2, 3 が下）
    const float2 offPx = corner * quadHalf;
    c.xy += offPx * float2(2.0, 2.0) / vpRect.zw * c.w;
    o.pos = c;
    o.lp = float2(offPx.x, -offPx.y);
    o.glyph = sizes.w * sc;

    // 遮蔽: 中心の 1 画素の深度。手前に面があれば全体を暗くする。
    if (params.y > 0.5)
    {
        const float2 ndc = c.xy / c.w - (offPx * 2.0 / vpRect.zw);   // 中心の NDC
        const float2 uv01 = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
        uint tw, th;
        g_depth.GetDimensions(tw, th);
        const int2 px = int2(clamp(uv01 * depthInfo.xy, float2(0, 0), float2(tw - 1, th - 1)));
        const float z = g_depth.Load(int3(px, 0));
        if (z < 0.999999)
        {
            const float sceneZ = camPos.w > 0.5 ? (z - depthInfo.w) / depthInfo.z : depthInfo.w / (z - depthInfo.z);
            // アイコンの実体（ライトのメッシュなど）の中に中心がある場合を隠れ扱いにしないため、2% と 10cm の余裕を持つ。
            if (sceneZ < viewZ * 0.98 - 0.1) o.vis = params.z;
        }
    }
    return o;
}

float4 PSMain(VSOut i) : SV_TARGET
{
    const float R = sizes.x;                       // 光輪の半径 px
    const float r = length(i.lp);

    // ---- 線（SDF）----
    const float pxPerUnit = i.glyph / 16.0;
    const float2 u = i.lp / pxPerUnit + 8.0;       // 16 単位のグリッド座標
    const float2 texel = (u + (sdf.w - 16.0) * 0.5) * sdf.z;     // セルの中のテクセル座標（余白ぶんを足す）
    const float cellPx = sdf.w * sdf.z;            // 64
    float dcPx = 1e4;
    if (all(texel > 0.0) && all(texel < cellPx))
    {
        const uint cx = i.cell % (uint)sdf.x;
        const uint cy = i.cell / (uint)sdf.x;
        const float2 auv = (float2(cx, cy) * cellPx + clamp(texel, 0.5, cellPx - 0.5)) / sdf2.xy;
        const float v = g_atlas.SampleLevel(g_lin, auv, 0);
        const float sdfTex = (v - 0.5) * 2.0 * sdf2.z;                    // 縁からの符号つき距離（テクセル）
        const float dcTex = sdfTex + 0.5 * sdf2.w * sdf.z;                // 中心線までの距離（テクセル）
        dcPx = dcTex / sdf.z * pxPerUnit;
    }
    const float fw = max(fwidth(dcPx), 1e-3);
    const float halfW = 0.5 * sizes.y;
    const float ink  = saturate((halfW - dcPx) / fw + 0.5);
    const float halo = saturate((halfW + sizes.z - dcPx) / fw + 0.5);

    float4 o = float4(0, 0, 0, 0);
    // 暗い縁（乗算済み）
    o = float4(colHalo.rgb, 1.0) * (halo * colHalo.a);
    // 線の本体
    const float4 ic = float4(i.color.rgb, 1.0) * (ink * i.color.a);
    o = ic + o * (1.0 - ic.a);
    o *= i.vis;      // 隠れたアイコンは本体も縁も α 35%（輪は隠れても出す）

    // ---- 輪（ホバー / 選択）----
    const float fr = max(fwidth(r), 1e-3);
    if (i.flags & kFlagSelected)
    {
        const float w = max(2.0 * params.x, 2.0);
        const float cov = saturate((0.5 * w - abs(r - (R - 0.5 * w))) / fr + 0.5);
        const float4 rc = float4(colRing.rgb, 1.0) * (cov * colRing.a);
        o = rc + o * (1.0 - rc.a);
    }
    else if (i.flags & kFlagHover)
    {
        const float w = max(params.x, 1.0);
        const float cov = saturate((0.5 * w - abs(r - (R - 0.5 * w))) / fr + 0.5);
        const float4 rc = float4(colHover.rgb, 1.0) * (cov * colHover.a);
        o = rc + o * (1.0 - rc.a);
    }
    return o;
}
