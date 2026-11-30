// EditorGrid.hlsl - ビューポートの床グリッド（W2-A5 / RM-W2B1）。
//
// ポスト後のバックバッファ（LDR）へ、ビューポートの矩形に全画面の三角形を 1 枚描く。
// ジッタの無い viewProj の逆行列で画素ごとの視線を作り、床の平面（y = planeY）との交点から線を引く。
// TAA・露出・DoF を通らないので、TAA で消えず、EV15 でも黒くならない（BUG-44 / BUG-17）。
//
//   線の被覆 … Pristine Grid（Ben Golus）。式は src/editor/viewport/GridMath.h と同じ（変えるときは両方）。
//   フェード … GG §5.6（距離 / 段 / 地平線）。
//   遮蔽    … シーンの深度（レンダー解像度）を GatherRed の 4 値の最小で読み、線形の深度で比べる。深度へは書かない。
//   合成    … 乗算済みアルファ（ONE, INV_SRC_ALPHA）。バックバッファは UNORM なので GG の sRGB の値のまま重ねる。

cbuffer GridCB : register(b0)
{
    row_major float4x4 invViewProj;   // ジッタ無し（DirectXMath の並びのまま。mul(v, M)）
    float4 camPos;       // xyz = カメラ位置, w = 1 なら正射
    float4 camFwd;       // xyz = カメラの前方（ワールド）, w = 床の高さ
    float4 vpRect;       // バックバッファ上のビューポート: left, top, w, h
    float4 depthInfo;    // x = レンダー解像度 W, y = H, z = proj._33, w = proj._43
    float4 spacing;      // x = 細線の間隔, y = 主線の間隔, zw = 未使用
    float4 phase;        // xy = frac(cam.xz / 細線), zw = frac(cam.xz / 主線)
    float4 params;       // x = 細線の幅 px, y = 主線・原点線の幅 px, z = 濃さ, w = 深度を使うなら 1
    float4 colMinor;     // rgb = sRGB, a = 不透明度
    float4 colMajor;
    float4 colAxisX;     // X 軸（z = 0 の線）
    float4 colAxisZ;     // Z 軸（x = 0 の線）
    float4 fadeA;        // 細線 start, end / 主線 start, end
    float4 fadeB;        // 原点線 start, end / 段 lo, hi（px）
};

Texture2D<float> g_depth : register(t0);
SamplerState     g_point : register(s0);

struct VSOut { float4 pos : SV_POSITION; };

VSOut VSMain(uint id : SV_VertexID)
{
    VSOut o;
    float2 t = float2((id << 1) & 2, id & 2);          // (0,0) (2,0) (0,2)
    o.pos = float4(t * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    return o;
}

// ---- GridMath.h と同じ式 ----
float2 PristineAxes(float2 uv, float2 uvDeriv, float linePx)
{
    float2 target = linePx * uvDeriv;
    float2 drawW  = clamp(target, uvDeriv, 0.5);
    float2 lineAA = 1.5 * uvDeriv;
    float2 gridUV = 1.0 - abs(frac(uv) * 2.0 - 1.0);
    float2 g      = smoothstep(drawW + lineAA, drawW - lineAA, gridUV);
    g            *= saturate(target / drawW);
    return saturate(lerp(g, target, saturate(2.0 * uvDeriv - 1.0)));
}

float Smooth(float e0, float e1, float x)
{
    float t = saturate((x - e0) / max(e1 - e0, 1e-6));
    return t * t * (3.0 - 2.0 * t);
}

float4 Over(float4 src, float4 dst) { return src + dst * (1.0 - src.a); }

float4 PSMain(VSOut i) : SV_TARGET
{
    float2 p    = i.pos.xy - vpRect.xy;                  // ビューポート内の画素（中心 .5）
    float2 uv01 = p / vpRect.zw;
    float2 ndc  = float2(uv01.x * 2.0 - 1.0, 1.0 - uv01.y * 2.0);

    float4 nearH = mul(float4(ndc, 0.0, 1.0), invViewProj);
    float3 nearW = nearH.xyz / nearH.w;
    const bool ortho = camPos.w > 0.5;
    float3 origin = camPos.xyz;
    float3 dir;
    if (ortho)
    {
        float4 farH = mul(float4(ndc, 1.0, 1.0), invViewProj);
        origin = nearW;
        dir = normalize(farH.xyz / farH.w - nearW);
    }
    else
    {
        dir = normalize(nearW - camPos.xyz);
    }

    // 平面との交差。捨てる条件でも導関数のために最後まで計算する（t = 0 で安全な値にして最後に 0 を返す）。
    const float planeY = camFwd.w;
    bool  valid = abs(dir.y) >= 1e-4;
    float t = valid ? (planeY - origin.y) / dir.y : 0.0;
    valid = valid && (t >= 0.0);
    t = valid ? t : 0.0;

    float3 rel   = origin - camPos.xyz;                  // 透視では 0
    float2 local = rel.xz + dir.xz * t;                  // カメラからの相対 XZ（小さい値なので ddx / ddy が無誤差）
    float3 hv    = rel + dir * t;                        // カメラから交点へのベクトル
    float  dist  = ortho ? length(local) : t;
    float  hf    = saturate((abs(dir.y) - 0.02) / 0.08);

    // ---- 細線・主線（Pristine）----
    float2 uvM = phase.xy + local / spacing.x;
    float2 uvJ = phase.zw + local / spacing.y;
    float2 dM = max(float2(length(float2(ddx(uvM.x), ddy(uvM.x))), length(float2(ddx(uvM.y), ddy(uvM.y)))), 1e-6);
    float2 dJ = max(float2(length(float2(ddx(uvJ.x), ddy(uvJ.x))), length(float2(ddx(uvJ.y), ddy(uvJ.y)))), 1e-6);
    float2 gM = PristineAxes(uvM, dM, params.x);
    float2 gJ = PristineAxes(uvJ, dJ, params.y);
    gM *= float2(Smooth(fadeB.z, fadeB.w, 1.0 / dM.x), Smooth(fadeB.z, fadeB.w, 1.0 / dM.y));   // 段のフェード
    gJ *= float2(Smooth(fadeB.z, fadeB.w, 1.0 / dJ.x), Smooth(fadeB.z, fadeB.w, 1.0 / dJ.y));
    float covM = lerp(gM.x, 1.0, gM.y);
    float covJ = lerp(gJ.x, 1.0, gJ.y);
    covM *= 1.0 - Smooth(fadeA.x, fadeA.y, dist);
    covJ *= 1.0 - Smooth(fadeA.z, fadeA.w, dist);

    // ---- 原点線（x = 0 と z = 0 の 1 本ずつ）----
    float wx = camPos.x + local.x;
    float wz = camPos.z + local.y;
    float dxPx = max(length(float2(ddx(local.x), ddy(local.x))), 1e-6);
    float dzPx = max(length(float2(ddx(local.y), ddy(local.y))), 1e-6);
    float halfW = 0.5 * params.y;
    float covZ  = saturate(halfW + 0.5 - abs(wx) / dxPx);   // x = 0 の線 = Z 軸
    float covX  = saturate(halfW + 0.5 - abs(wz) / dzPx);   // z = 0 の線 = X 軸
    float oFade = 1.0 - Smooth(fadeB.x, fadeB.y, dist);
    covZ *= oFade; covX *= oFade;

    float4 acc = float4(colMinor.rgb, 1.0) * (covM * colMinor.a);
    acc = Over(float4(colMajor.rgb, 1.0) * (covJ * colMajor.a), acc);
    acc = Over(float4(colAxisX.rgb, 1.0) * (covX * colAxisX.a), acc);
    acc = Over(float4(colAxisZ.rgb, 1.0) * (covZ * colAxisZ.a), acc);
    // acc は乗算済み（rgb に a を掛けた形。上の float4(rgb,1) * α で a = α になる）

    // ---- 遮蔽 ----
    float vis = 1.0;
    if (params.w > 0.5)
    {
        uint tw, th;
        g_depth.GetDimensions(tw, th);
        float2 uvTex = uv01 * depthInfo.xy / float2(tw, th);
        float4 g4 = g_depth.GatherRed(g_point, uvTex);
        float zmin = min(min(g4.x, g4.y), min(g4.z, g4.w));
        if (zmin < 0.999999)
        {
            float sceneZ = ortho ? (zmin - depthInfo.w) / depthInfo.z : depthInfo.w / (zmin - depthInfo.z);
            float gridZ  = dot(hv, camFwd.xyz);
            float scale  = max(1.0, vpRect.z / depthInfo.x);
            float soft   = max(fwidth(gridZ) * scale, 1e-6 * max(gridZ, 1.0));
            // 深度は TAA のジッタ付き（最大 ±0.5 画素）、グリッドはジッタ無し。床の板と同一平面だと、斜めの視線では
            // その差が soft と同じ大きさになり、遮蔽の判定がフレームごとに揺れる。ジッタ分（2 soft）だけ余裕を持たせてから縁を落とす。
            vis = saturate(1.0 - (gridZ - (sceneZ * 1.002 + 2.0 * soft)) / soft);
        }
    }

    float k = valid ? hf * vis * params.z : 0.0;
    return acc * k;
}
