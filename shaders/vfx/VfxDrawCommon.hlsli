// VfxDrawCommon.hlsli - UnoFX の描画の共通部（W2-D2 / VFX-04b）。
//   VfxDraw.hlsl（スプライト）、VfxSpriteDraw.hlsl（フリップブック）、VfxSortedDraw.hlsl（ソート済みの 1 回の描画）が共有する。
//   * 前提: VfxCommon.hlsli（GPart）と VfxSixWay.hlsli（フリップブックの算術）を先に include していること。
//   * ここの関数は cbuffer / 資源のグローバルを読まない（引数で受ける）。既存の 2 本の .cso は、この関数を呼ぶだけで元とバイト一致にする
//     （tools の確認: 移す前の .cso と cmp）。式を変えるとバイトが変わるので、変えるときは既存の絵が変わると心得ること。
//   * VFX-05（半透明のライティング体積。K9）: ShadeParticleLight() の `#if VFX_TLV` の区画だけが VfxLightingSample()（VfxLighting.hlsli）を呼ぶ。
//     VFX_TLV を定義して VfxLighting.hlsli を先に include するのは VfxSortedDraw.hlsl だけ。既存の 2 本は従来の灰色の式のまま。
#ifndef UNO_VFX_DRAW_COMMON_HLSLI
#define UNO_VFX_DRAW_COMMON_HLSLI

static const float2 kCorners[6] = {
    float2(-1, -1), float2(1, -1), float2(1, 1),
    float2(-1, -1), float2(1,  1), float2(-1, 1)
};

float FadeCurve(float t, uint mode)
{
    if (mode == 1) return 1.0 - t;
    if (mode == 2) return (1.0 - t) * (1.0 - t);
    if (mode == 3) return smoothstep(0.0, 0.1, t) * (1.0 - t);
    return 1.0;
}

// ソフトパーティクルの式（W2-D1）。x = 深度の差 / softDistance（0..1）
float SoftContrast(float x, float p)
{
    const float m = x > 0.5 ? 1.0 - x : x;
    const float f = 0.5 * pow(saturate(2.0 * m), p);   // Lorach の contrast 関数（x < 0.5 側を、x > 0.5 へ鏡映）
    return x > 0.5 ? 1.0 - f : f;
}
// sphere: 粒子を半径 r（四角形の半寸法）の球とみなす。c = 四角形の中心からの正規化した位置（|c| < 1）。zc = 四角形の線形深度、zs = 面の線形深度
float SoftSphere(float r, float2 c, float zc, float zs, float nearZ)
{
    const float d2 = dot(c, c);
    const float T = 2.0 * r * sqrt(max(0.0, 1.0 - d2));
    if (T <= 1e-6) return 1.0;
    const float vis = clamp(min(zs, zc + 0.5 * T) - max(nearZ, zc - 0.5 * T), 0.0, T);
    return vis / T;
}

float RootFadeV(float v, float fade)
{
    if (fade <= 0.0) return 1.0;
    return smoothstep(0.0, fade, 1.0 - v);   // VfxFlipbook.h の RootFade と同じ
}

// ---- 頂点: 四角形のワールド位置 ----
// スプライト（VfxDraw の VS）。stretchK > 0 かつ動いている粒子は速度方向へ伸ばす（火花）
float3 SpriteWorldPos(GPart p, float2 c, float size, float3 camRight, float3 camUp, float stretchK)
{
    float2 rot = UnpackHalf2(p.rot);
    float3 right = camRight, up = camUp;
    float2 q = c;
    if (stretchK > 0.0 && dot(p.vel, p.vel) > 1e-4)
    {
        // 速度方向へ伸ばす（火花）
        float3 vd = normalize(p.vel);
        // 幅の軸 = vd × 視線（camRight との外積だと真上へ昇る火花などが真横から見る向きになり消える）
        float3 towardCam = -cross(camRight, camUp);
        float3 axisX = cross(vd, towardCam);
        if (dot(axisX, axisX) < 1e-5) axisX = camRight;   // 速度がほぼ視線方向
        axisX = normalize(axisX);
        float stretch = 1.0 + stretchK * min(length(p.vel), 30.0) * 0.06;
        right = axisX * 0.55; up = vd * stretch;
    }
    else
    {
        float s = sin(rot.x), cs = cos(rot.x);
        q = float2(c.x * cs - c.y * s, c.x * s + c.y * cs);
    }
    return p.pos + right * (q.x * size) + up * (q.y * size);
}

// フリップブック（VfxSpriteDraw の VS）。bx / by / bz = 四角形の実際の軸（6-way の光をこの軸で表す）、angle = 回転角（伸ばすときは 0）
float3 FlipWorldPos(GPart p, float2 c, float size, bool anchorBottom, float3 right, float3 up, float stretchK,
                    out float3 bx, out float3 by, out float3 bz, out float angle)
{
    float2 rot = UnpackHalf2(p.rot);
    angle = rot.x;   // VfxDraw と同じ（角速度は使わない）
    float3 towardCam = -cross(right, up);   // ビュー空間 +z（奥）の反対 = カメラ側
    float3 wp;
    bx = right; by = up; bz = towardCam;
    if (stretchK > 0.0 && dot(p.vel, p.vel) > 1e-4)
    {
        // 速度方向へ伸ばす（火花）。伸ばすときは中心基準
        // 画像の +u（c.x）= 速度方向（火花の頭）、v = 直交方向（NB2 の sparks.dds の規約）。VfxFlipbook.h の StretchOffset と同じ
        float3 vd = normalize(p.vel);
        // 幅の軸 = vd × 視線。四角形の法線 (vd·T)vd - T がカメラ側（T）に向き、どの速度でも画面に出る（camRight との外積だと、真上へ昇る火花などで真横から見る向きになり消える）
        float3 axisX = cross(vd, towardCam);
        if (dot(axisX, axisX) < 1e-5) axisX = right;   // 速度がほぼ視線方向
        axisX = normalize(axisX);
        bx = vd; by = axisX;
        bz = cross(bx, by); if (dot(bz, towardCam) < 0.0) bz = -bz;
        // 注意: ここで bz を反転すると基底の手系が反転し、6-way の左右の光が鏡映しになる。伸ばす描画に smoke6way を付けるときは要見直し（今は炎族のみ）
        float stretch = 1.0 + stretchK * min(length(p.vel), 30.0) * 0.06;
        wp = p.pos + (vd * stretch) * (c.x * size) + (axisX * 0.55) * (c.y * size);
        angle = 0.0;
    }
    else
    {
        float2 q = c;
        if (anchorBottom) q.y += 1.0;   // 下端（c.y = -1）が粒子の位置。回転は根元まわり
        float s = sin(angle), cs = cos(angle);
        q = float2(q.x * cs - q.y * s, q.x * s + q.y * cs);
        wp = p.pos + right * (q.x * size) + up * (q.y * size);
    }
    return wp;
}

// ---- ピクセル: 深度（奥の断片の破棄とソフトパーティクル）。a にかける係数を掛けて返す ----
//   params / params2 / uP は DrawCB の同名の欄（VfxDraw.hlsl の cbuffer のコメント参照）。svPos = SV_POSITION、c = 四角形の中心からの位置（-1..1）。
//   ソート済みの描画ではハードウェアの深度テストが先に隠れた断片を捨てるが、ここの手動の破棄はソフトの計算のために残す。
float ApplyDepthSoft(float4 params, float4 params2, uint4 uP, float4 svPos, float viewZ, float2 c, float sizeW, float a)
{
    const bool orthoView = (uP.z & 2u) != 0u;
    if ((uP.w & 1u) != 0u && uP.y != 0xFFFFFFFFu)
    {
        Texture2D<float> depth = ResourceDescriptorHeap[uP.y];
        float d = depth.Load(int3(int2(svPos.xy), 0));
        if (d < 1.0)
        {
            // ハードウェアの深度テストの代わり（PSO は深度なし）: 不透明の面より奥は softDistance が 0 でも描かない。
            // NDC 深度の比較なので透視・正射のどちらでも正しい（標準 Z）
            if (svPos.z > d) discard;
            const uint softMode = (uP.z >> 2) & 3u;
            if (softMode == 2u)
            {
                // sphere: 粒子の球の見かけの厚み（softDistance は使わない）
                const float A = params2.x, B = params2.y;
                if (abs(A) > 1e-12)
                {
                    const float sceneZ = orthoView ? (d - B) / A : (abs(d - A) > 1e-8 ? B / (d - A) : 1e30);
                    const float selfZ  = orthoView ? (svPos.z - B) / A : viewZ;
                    a *= SoftSphere(sizeW, c, selfZ, sceneZ, -B / A);
                }
            }
            else if (params.y > 0.0)
            {
                // 線形ビュー深度: 透視は d = A + B / z、正射は d = A * z + B（A = proj._33, B = proj._43）
                float den = d - params2.x;
                if (orthoView)
                {
                    if (abs(params2.x) > 1e-12)
                    {
                        float sceneZ = (d - params2.y) / params2.x;
                        float selfZ  = (svPos.z - params2.y) / params2.x;
                        const float x = saturate((sceneZ - selfZ) / params.y);
                        a *= softMode == 1u ? SoftContrast(x, f16tof32(uP.w >> 16)) : x;
                    }
                }
                else if (abs(den) > 1e-8)
                {
                    float sceneZ = params2.y / den;
                    const float x = saturate((sceneZ - viewZ) / params.y);
                    a *= softMode == 1u ? SoftContrast(x, f16tof32(uP.w >> 16)) : x;
                }
            }
        }
    }
    return a;
}

// ---- ピクセル: フリップブックの色（テクスチャを引いて、チャンネルごとに陰影をつける）。a は sh.a（不透明度）に tint の α を掛ける前の値 ----
//   fTex / fGrid / fP0 は FlipCB の同名の欄。amb / sun は 6-way の環境光と太陽の色（既存の 2 本は FlipCB の fAmb.rgb / fSun.rgb、
//   ソート済みの描画は VFX-05 が有効なら TLV の値で置き換える）。fLightW = fLight.w（tempMin）、fSunW = fSun.w（tempMax）、fAmbW = fAmb.w（放射の倍率）。
FbShaded FlipShade(uint4 fTex, uint4 fGrid, float4 fP0, float fLightW, float fSunW, float fAmbW, float3 amb, float3 sun,
                   SamplerState smp, float2 uv, uint2 frames, float ft, float tLife, float3 lightB, float3 tint)
{
    uint2 grid = fGrid.xy;
    uint channel = fTex.w & 15u;
    float2 pa = uv, pb = uv;
    if (fTex.z != 0xFFFFFFFFu)
    {
        Texture2D<float2> mv = ResourceDescriptorHeap[fTex.z];
        FbResolveTaps(mv, smp, grid, fP0.y, uv, ft, frames.x, frames.y, pa, pb);
    }
    Texture2D<float4> tex0 = ResourceDescriptorHeap[fTex.x];
    float4 s0 = lerp(FbSampleFrame(tex0, smp, grid, frames.x, pa),
                     FbSampleFrame(tex0, smp, grid, frames.y, pb), ft);
    FbShaded sh;
    if (channel == 0u)
    {
        sh = FbShadeFire(s0, tLife, float3(fLightW, fSunW, fAmbW), fP0.zw);
        sh.rgb *= tint;
    }
    else if (channel == 1u)
    {
        Texture2D<float4> tex1 = ResourceDescriptorHeap[fTex.y];
        float4 s1 = lerp(FbSampleFrame(tex1, smp, grid, frames.x, pa),
                         FbSampleFrame(tex1, smp, grid, frames.y, pb), ft);
        sh = FbShadeSmoke(s0, s1, normalize(lightB), tLife, tint, amb, sun, fP0.zw);
    }
    else
    {
        sh.rgb = s0.rgb * tint;
        sh.a = s0.a;
    }
    return sh;
}

// ---- VFX-05（K9）: 半透明のライティング体積の窓口 ----
//   粒子の中心の 1 点で評価する（頂点シェーダ）。valid=false（tlv が無いフレーム。C が体積を作っていない）は仮の値＝従来の灰色の式と同じ結果になる
//   （環境光 / 太陽は FlipCB の値のまま、フォグなし）。ビット一致の条件。
struct ParticleLight
{
    float3 ambient;       // 6-way の環境光
    float  sunScale;      // 太陽の色にかける係数（太陽の可視度）
    float3 fogT;          // フォグの透過率（1 = 霞なし）
    float3 fogInscatter;  // フォグの散乱光（加算。alpha ブレンドの粒子にだけ足す。0 = 霞なし）
};

ParticleLight ParticleLightDefault(float3 fAmbRgb)
{
    ParticleLight o;
    o.ambient = fAmbRgb;
    o.sunScale = 1.0;
    o.fogT = float3(1, 1, 1);
    o.fogInscatter = float3(0, 0, 0);
    return o;
}

#ifdef VFX_TLV
// tlvSrv / gridParams: インスタンスの表（gInst）の先頭の共通の欄。valid: StageCtx::tlv->valid。
//   VfxLightingSample() の形（構造体の欄・引数の並び）は BD との契約（VfxLighting.hlsli）。ここでは変えない。
ParticleLight ShadeParticleLight(float3 fAmbRgb, bool valid, uint4 tlvSrv, float4 gridParams, float3 worldPos, float viewZ, float2 screenUv)
{
    ParticleLight o = ParticleLightDefault(fAmbRgb);
    if (valid)
    {
        VfxLightingIn li;
        li.worldPos = worldPos; li.viewZ = viewZ; li.screenUv = screenUv;
        VfxLightingOut lo = VfxLightingSample(li, tlvSrv, gridParams);
        o.ambient = lo.ambient;
        o.sunScale = lo.sunVisibility;
        o.fogT = lo.fogTransmittance;
        o.fogInscatter = lo.fogInscatter;
        // localL1（局所光の L1）は W2 では読まない（6-way は環境光 + 太陽の 2 項。局所光の寄与は W3 で 6-way の基底へ射影する）
    }
    return o;
}
#else
ParticleLight ShadeParticleLight(float3 fAmbRgb, bool valid, uint4 tlvSrv, float4 gridParams, float3 worldPos, float viewZ, float2 screenUv)
{
    return ParticleLightDefault(fAmbRgb);
}
#endif

#endif // UNO_VFX_DRAW_COMMON_HLSLI
