#pragma once

#include "core/Types.h"

#include <DirectXMath.h>

namespace dx12e
{

// froxel ボリュメトリックフォグのシーン単位設定。
// SSAOSettings / ContactShadowSettings / TaaSettings / SsrSettings と同じ流儀
// （ECS コンポーネントではないレンダ設定）。シリアライズ対象。既定 OFF。
//
// なぜ PostProcessSettings に入れないか:
//   PostProcessSettings は uber パス 1 枚へ渡す「マスク付きエフェクト」の集合だが、
//   ボリュメトリックフォグはシャドウパス直後の compute 3 パス + フォワード直後の合成パスという
//   フレーム構造そのものを変える。性質が違うので SSAO と同じく独立させる。
struct VolumetricFogSettings
{
    bool  enabled           = false;  // 既定 OFF（有効時のみ 3D テクスチャ 28MB を確保する）
    float density           = 0.02f;  // 基準の消散係数 σ_t（1/m 相当）
    DirectX::XMFLOAT3 albedo = {1.0f, 1.0f, 1.0f};  // 散乱アルベド（σ_s = density * albedo）
    float anisotropy        = 0.3f;   // Henyey-Greenstein の g。0=等方 / 0.6-0.8=強い太陽シャフト
    float heightFalloff     = 0.1f;   // 高さ方向の指数減衰（1/m）。0 で高さ無依存
    float heightRef         = 0.0f;   // 減衰の基準高さ（world Y）
    float distance          = 150.0f; // froxel ボリュームの far。ここから先は解析フォグへ引き継ぐ
    float depthDistribution = 2.0f;   // z = far * w^k の k。1=線形 / 2=既定 / 大きいほど近距離が細かい
    DirectX::XMFLOAT3 ambient = {0.20f, 0.24f, 0.32f};  // 環境散乱（等方）
    float sunIntensity      = 1.0f;   // 太陽の散乱寄与スケール
    bool  lightScattering   = true;   // 点光源 / スポットの散乱（クラスタライトリストを引く）
    bool  temporal          = true;   // 時間再投影（OFF にするとジッタも自動で切れる）
    float temporalBlend     = 0.08f;  // 現フレームの比率。小さいほど滑らかだがゴーストが増える
    bool  extendBeyondRange = true;   // distance より遠方を解析的な指数フォグで延長する
    // 目視検証用の一時トグル（シリアライズしない）:
    //   0=off / 1=in-scattering のみ / 2=transmittance のみ / 3=froxel スライスの縞
    int   debugMode         = 0;

    // ▼ W2-C1: LS-05（フォグ V2）と C10 の欄。読むのは V2 の .cso とそれを使う C7 / C10 だけ。既定は従来の挙動＝絵は変わらない。
    int   version           = 1;      // 1 = 従来の .cso / 2 = LS-05 の V2 の .cso
    int   sliceCount        = 64;     // froxel の奥行きの分割数
    int   ambientMode       = 0;      // 0 = 手動 / 1 = 空 / 2 = 空 + DDGI
    bool  cloudShadow       = false;  // 雲の影をフォグへ掛ける
    bool  varianceClip      = false;  // 時間再投影の分散クリップ
    bool  stbnJitter        = false;  // STBN のジッタ
    bool  godRaysAuto       = false;  // ゴッドレイを自動で足す
    bool  composeOrderV2    = false;  // 合成順 V2（C7）
    u8    particleFogMode   = 0;      // C10: 旧系の粒子のフォグ。0 = Off
    bool  spatialFilter     = false;  // 散乱を隣の froxel とならし、合成を 2 次補間にする（V2 だけ読む。時間再投影を切った場面で、影の境目の階段と縞を消す）
    u8    _pad[1]           = {};
    float dropletDiameterUm = 20.0f;  // C7: HG + Draine の位相関数の水滴径 [um]（V2 だけ読む）
    float localLightRadius = 0.5f;    // 霧の中での点光源・スポットの最小の半径 [m]。大きくすると、光源のまわりの明るい玉が消えて広い光になる（V2 だけ読む。面の明るさは変わらない）
};

} // namespace dx12e
