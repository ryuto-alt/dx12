#pragma once

// 旧 ecs/Components.h の 178-380 行を逐語で移したもの(docs/REFACTOR_MAP.md)。
#include "ecs/components/ComponentCommon.h"
#include "renderer/ShadingExt.h"

namespace dx12e
{

struct MeshRenderer
{
    std::string modelPath; // アセット相対パス（シーン保存/読み込み用）
    std::vector<Mesh*>     meshes;
    std::vector<Material*> materials;
    std::vector<DirectX::XMFLOAT4X4> meshNodeTransforms;
    // 仮想ジオメトリの自動 cook（resource/VgAutoCook）で modelPath の代わりに描く .vgeo の絶対パス（非保存。読み込み時に
    // CachedModel::vgAutoVgeo から写す）。空 = 自動 cook ではない。meshes はそのとき .vgeo のプロキシ（≤ 25 万三角形）。
    std::string vgAutoPath;

    // エディタ用 PBR オーバーライド（Material ポインタに依存しない直接値）
    float overrideMetallic  = -1.0f;  // < 0 = Material の値を使う
    float overrideRoughness = -1.0f;

    // ---- 自己発光（emissive）のエンティティ単位オーバーライド ----
    // 実効値 = overrideEmissiveColor(x<0 なら Material の色) × overrideEmissiveIntensity(<0 なら
    // Material の強度) × emissive テクスチャ。合成は必ず ResolveEmissiveParams()
    // （renderer/Material.h）に一本化すること（描画・Inspector・保存で規則がズレると必ず食い違う）。
    // ★既定は「継承」＝ Material 側が黒×0 なら加算値はゼロ＝絵は 1 ピクセルも変わらない。
    // シーン JSON は "material": { "emissiveColor": [r,g,b], "emissiveIntensity": 4.0 }
    // MCP は dx12_set_pbr の emissiveColor / emissiveIntensity、テクスチャは
    // dx12_set_texture の slot:"emissive"。
    DirectX::XMFLOAT3 overrideEmissiveColor{-1.0f, -1.0f, -1.0f};  // x<0 = Material に従う
    float             overrideEmissiveIntensity = -1.0f;           // <0  = Material に従う

    // ---- マテリアル AO（ORM の R / glTF occlusionTexture）の強さの上書き ----
    // <0 = モデルの値（glTF occlusionTexture.strength）に従う / 0..1 = その強さ（0 で AO オフ）。
    // ★モデルが AO を持たない（Material::occlusionInMR=false）ときは何を入れても効かない＝絵は変わらない。
    // 間接光（IBL・アンビエント・GI）だけに掛かり、直接光には掛からない。MCP は dx12_set_pbr の aoStrength。
    float overrideAoStrength = -1.0f;

    // ---- 拡張シェーディング（クリアコート / 異方性 / シーン / スペキュラ・IOR）のエンティティ単位の上書き ----
    // 各欄「負 = 材質に従う」（renderer/ShadingExt.h の ShadingExtOverride）。合成は必ず ResolveShadingExt。
    // シーン JSON は "material": { "clearCoat": .., "sheenColor": [..] ... }（設定した欄だけ書く）。MCP は dx12_set_pbr。
    ShadingExtOverride overrideShading;

    // ---- 影を落とすか（UE の Cast Shadow）。2026-11-06 ----
    // false = 影マップ（CSM / スポット / ポイント）に描かない。本体は普通に描かれ、影は受ける。
    // 照明器具の筐体（灯を中に入れると器具が自分の灯を遮ってまだらな影になる）・薄い飾り・
    // 大量の小物の負荷落としに使う。シーン JSON はエンティティ直下の "castShadows": false（true は書かない）。
    // ★RT の加速構造（RT 影・DDGI・RT 反射）には今は効かない（影マップの経路だけ）。
    bool castShadows = true;

    // UV タイリング（頂点バッファへ焼き込む方式。値を変えると Mesh::ApplyUVScale で VB を作り直す）
    float uvScaleU = 1.0f;
    float uvScaleV = 1.0f;

    // --- UVスクロール(uv/秒)。滝・溶岩・コンベア・流れる雲など。頂点は触らず、シェーダーの
    // b2 ルート定数 uvScaleOffset に毎フレーム値を積むだけなので VB 再生成は起きない。
    // uvScaleU/V(タイリング)とは併用できる(タイル済みの UV の上をスクロールする)。
    // 既定 Forward / ForwardSkinned で効く。カスタムシェーダーは自前で b2 を読む必要がある。
    // Lua `scene:setMeshUvScroll(entity, u, v)`
    float uvScrollU = 0.0f;
    float uvScrollV = 0.0f;

    // --- 連番アニメ(スプライトシート)。animFrames>0 で有効。アルベドを animCols x N グリッドと
    // みなし frame = floor(t*animFps) のセルだけを UV に写す(炎/水しぶき/爆発の板ポリ、
    // アニメする看板やモニタ)。有効時は uvScaleU/V と uvScrollU/V より優先される。
    // UV 計算は Sprite2D/UIImage と同じ renderer/SpriteAnim.h の純関数。Lua `scene:setMeshAnim`
    int   animFrames = 0;      // 総フレーム数(0=アニメなし)
    float animFps    = 8.0f;   // 再生速度(フレーム/秒)
    int   animCols   = 0;      // シートの列数(0=animFramesと同じ=横1行ストリップ)
    int   animRow    = 0;      // シート内の開始行(複数アニメを行で並べたシート用)
    int   animRows   = 0;      // シートの総行数(0=自動: animRow + ceil(animFrames/animCols))
    int   animMode   = 0;      // 0=ループ 1=単発(最終フレームで停止) 2=往復(ピンポン)
    // 再生位置(秒。非シリアライズ)。Application::Update が毎フレーム dt を足す
    float _animT = 0.0f;

    // カスタムシェーダー割当（プロジェクト assets/shaders/ 相対パス、空 = 既定の Forward）。
    // 静的メッシュのみ対応（スキンド/インスタンシングは既定へフォールバック）。ShaderManager 経由で
    // 実行時コンパイル・ホットリロードされる。Registry(エンジン組み込みシェーダー)と一致するパスは
    // 上書き扱いになり全体に効くため、個別割当の選択肢からは除外する(InspectorPanel側)。
    std::string shaderPath;

    // カスタムシェーダーのアルファブレンド有効化(shaderPath 指定時のみ意味を持つ)。
    // false(既定) = 不透明固定(BlendEnable=FALSE、DepthWrite=ON)。PSシェーダーが float4 の
    // alpha を書いても Forward 既定 PSO と同様に無視される(これが「カスタムシェーダーでアルファが
    // 効かない」不具合の原因だった)。true にすると SrcAlpha/InvSrcAlpha の通常アルファブレンドで
    // DepthWrite=OFF(半透明物の定石、ForwardGrid と同じ考え方)の専用 PSO を使う。
    bool shaderAlphaBlend = false;

    // カスタムシェーダーへ渡す汎用の進捗/強度値(0..1等、意味はシェーダー依存)。Sprite2D::effectValue と
    // 同じ役割のメッシュ版。Lua `scene:setMeshEffect(entity, value)` で実行時に書き換え可能
    // (ルート定数なので毎フレーム呼んでも安価、VB再生成なし)。既定シェーダー(Forward)では未使用。
    float effectValue = 0.0f;

    // 旧 `_pad`(3 float)。ルート定数では常に 0 埋めしていた詰め物だったが、HLSL のパッキング上
    // ここも立派な自由枠なので、名前付きパラメーター(resource/ShaderParams.h)で使えるようにした。
    // 既定シェーダー(Forward)はこの領域を読まないので、0 のままなら従来と完全に同じ結果になる
    // (地形は POM 用に別の値を送る専用経路なので影響しない)。
    // ★effectValue → shaderParamsB → shaderParams の 3 つは【この順で隙間なく】並んでいることが
    //   CustomParamBase() の前提。間に別のメンバーを挟まないこと(struct 直後の static_assert が番人)。
    DirectX::XMFLOAT3 shaderParamsB{0.0f, 0.0f, 0.0f};

    // カスタムシェーダーへ渡す汎用パラメーター4つ(意味はシェーダー依存。色/速度/しきい値等)。
    // HLSL側は cbuffer PerObjectConstants の effectValue の後ろに float4 shaderParams; を足して読む
    // (docs/AUTHORING.md 参照)。Inspector の Shader セクションで調整、Lua `scene:setMeshParams` でも
    // 書き換え可能(effectValue と同じルート定数経路 = 毎フレーム安価)。既定シェーダーでは未使用。
    DirectX::XMFLOAT4 shaderParams{0.0f, 0.0f, 0.0f, 0.0f};

    // カスタムシェーダー自由枠(cbuffer PerObjectConstants のオフセット 128..159 = float 8 個)の先頭。
    // shaderparams::Param::Index() の添字でそのまま引ける = リフレクションで得た
    // 「名前付きパラメーターがどのスロットか」を、コンポーネント側で場合分けせずに触れる。
    f32*       CustomParamBase()       { return &effectValue; }
    const f32* CustomParamBase() const { return &effectValue; }

    // マテリアルのテクスチャ差し替え（アセットブラウザからテクスチャをドラッグ&ドロップして割当。
    // Unity/Unreal 風）。サブメッシュ単位（meshes[]と同じインデックス）。空文字列 = Material 既定の
    // テクスチャを使う。**Mesh::GetMaterial() は同一モデルパスの全インスタンスで共有される
    // (ResourceManager のモデルキャッシュ由来）ため、ここを直接書き換えると他のインスタンスにも
    // 波及してしまう。代わりにこの override をインスタンス単位で保持し、描画時に専用の SRV ブロックを
    // 合成して差し替える(overrideMetallic/overrideRoughness と同じ「Material に触らず上書き」方針)。
    // インデックスは自動で足りない分を空文字列で埋める(必要時に resize)。
    std::vector<std::string> overrideAlbedoTexture;
    std::vector<std::string> overrideNormalTexture;
    std::vector<std::string> overrideMetalRoughnessTexture;
    std::vector<std::string> overrideEmissiveTexture;   // 自己発光（材質ブロックの 4 枚目 = t24）

    // マテリアルアセット割当(assets/materials/*.dxmat、サブメッシュ単位、Unrealのマテリアルインスタンス
    // 相当)。空文字列 = 未割当。優先度は materialAsset > overrideXxxTexture(上記3ベクタ) > モデル焼き込み
    // Material。実データの解決/SRV構築は Application::m_materialAssetManager(MaterialAssetManager)が行う。
    std::vector<std::string> materialAsset;

    // 材質名による一括差し替え(元の材質名 → .dxmat の assets 相対パス)。Bistro のように 1 エンティティに
    // 数百の材質がまとまっていて、部品番号を外から引けないモデル用。サブメッシュの Mesh::GetMaterialName()
    // (Assimp の材質名)が表にあれば、そのサブメッシュの materialAsset と同じ扱いになる。
    // ★優先度: 個別の materialAsset > materialRemap > overrideXxx > 焼き込み。空ならシリアライズしない
    //   (既存シーンは 1 バイトも変わらない)。解決結果は _remapResolved に持つ(非シリアライズ)。
    std::map<std::string, std::string> materialRemap;
    mutable std::vector<std::string> _remapResolved;   // サブメッシュ番号 → remap で決まった .dxmat(空 = 無し)
    mutable u64 _remapKey = 0;                          // 解決した時の (remap, meshes) の指紋。0 = 要再解決
    // 表とメッシュ列から _remapResolved を作り直す(指紋が同じなら何もしない)。BuildDrawList が毎フレーム呼ぶ。
    void RefreshMaterialRemap() const;
    // 表を書き換えたら呼ぶ(次の RefreshMaterialRemap で必ず再解決する)。
    void InvalidateMaterialRemap() const { _remapKey = 0; }

    // 上記4ベクタの範囲外アクセスを避けるためのヘルパ(未設定インデックスは空文字列扱い)
    static const std::string& SafeGetOverride(const std::vector<std::string>& v, u32 mi)
    {
        static const std::string kEmpty;
        return (mi < v.size()) ? v[mi] : kEmpty;
    }
    static void SetOverride(std::vector<std::string>& v, u32 mi, const std::string& path)
    {
        if (v.size() <= mi) v.resize(mi + 1);
        v[mi] = path;
    }
    bool HasAnyTextureOverride(u32 mi) const
    {
        return !SafeGetOverride(overrideAlbedoTexture, mi).empty()
            || !SafeGetOverride(overrideNormalTexture, mi).empty()
            || !SafeGetOverride(overrideMetalRoughnessTexture, mi).empty()
            || !SafeGetOverride(overrideEmissiveTexture, mi).empty();
    }
    // サブメッシュ mi に効く .dxmat(個別 materialAsset > materialRemap。空 = 無し)。描画側はこれを使う。
    const std::string& MaterialAssetOf(u32 mi) const
    {
        const std::string& a = SafeGetOverride(materialAsset, mi);
        return a.empty() ? SafeGetOverride(_remapResolved, mi) : a;
    }
    // その .dxmat が materialRemap 由来か(個別指定ではない)。remap 由来のときだけ .dxmat の uvTiling を描画時に掛ける。
    bool MaterialIsRemapped(u32 mi) const
    {
        return SafeGetOverride(materialAsset, mi).empty() && !SafeGetOverride(_remapResolved, mi).empty();
    }
    bool HasMaterialAsset(u32 mi) const
    {
        return !MaterialAssetOf(mi).empty();
    }

    // ---- 透明（アルファクリップ / アルファブレンド）のエンティティ単位オーバーライド ----
    // モデル焼き込みの Material::alphaMode を上書きする。既定はどれも「マテリアルに従う」
    // ＝既存シーンを読んでも全部 OPAQUE のまま＝絵は 1 ピクセルも変わらない。
    //   alphaModeOverride  : -1=マテリアルに従う / 0=OPAQUE / 1=MASK / 2=BLEND
    //   alphaCutoffOverride: <0=マテリアルに従う。MASK のしきい値（baseColor.a < cutoff で discard）
    //   opacity            : Material::baseColorAlpha に掛ける係数。BLEND の不透明度
    // ★実効値の合成は必ず ResolveAlphaParams()（renderer/Material.h）に一本化すること。
    //   描画・影パス・深度プリパス・シリアライズが別々の規則を持つと必ず食い違う。
    // シーン JSON は "material": { "alphaMode": "blend", "alphaCutoff": 0.5, "opacity": 0.3 }
    // MCP は dx12_set_pbr の alphaMode / alphaCutoff / opacity。
    int   alphaModeOverride   = -1;
    float alphaCutoffOverride = -1.0f;
    float opacity             = 1.0f;

    // インスタンシング: 共有メッシュを使う発光弾(Pfx)等は色を頂点バッファに焼かず
    // ここに持つ（setColor が書き込む）。instanced=true の間 setColor は VB を再生成しない。
    DirectX::XMFLOAT4 instanceColor = {1.0f, 1.0f, 1.0f, 1.0f};
    bool instanced = false;

    // 一律色ティント(scene:setColor / シーンJSONの "color")。頂点色は共有メッシュに焼かれるため
    // メッシュ側からは「意図した割当」を復元できない(モデル本来の頂点色と区別が付かない)。
    // ここに保持してシリアライズすることで、エディタ保存やPlayスナップショット往復でも
    // モデルへの色指定が消えないようにする(2026-07-17: タイトルロゴの色がSave経由で消えた対策)。
    DirectX::XMFLOAT4 colorTint = {1.0f, 1.0f, 1.0f, 1.0f};
    bool hasColorTint = false;
};

// CustomParamBase() が返す先を float 8 個の連続領域として扱えることの番人。
// ここが落ちたら effectValue / shaderParamsB / shaderParams の宣言順か型が壊れている。
static_assert(offsetof(MeshRenderer, shaderParamsB) == offsetof(MeshRenderer, effectValue) + 4,
              "shaderParamsB must directly follow effectValue (custom shader free slots)");
static_assert(offsetof(MeshRenderer, shaderParams) == offsetof(MeshRenderer, effectValue) + 16,
              "shaderParams must directly follow shaderParamsB (custom shader free slots)");

} // namespace dx12e
