#pragma once

// フレーム描画リストの 1 要素。Application::BuildDrawList() が毎フレーム 1 回だけ構築し、
// メイン / 深度プリパス / CSM 各カスケード / スポット影 / ポイント影 の全パスで共有する。
//
// エディタの精密ピッキング（editor/ScenePick）もこれをブロードフェーズの候補列として
// 読む＝ワールド行列（親階層合成済み）とバウンディング球が計算済みなので、クリック 1 回で
// 10 万体ぶんの ComputeWorldMatrix を回し直す必要がなくなる。
// Application の入れ子 struct のままだとエディタ側から型が見えないため独立ヘッダに置く。

#include <entt/entt.hpp>
#include <DirectXMath.h>
#include "core/Types.h"

namespace dx12e
{

struct MeshRenderer;
class SkinningBuffer;

inline constexpr u32 kNoInstance = 0xFFFFFFFFu;   // DrawItem::instanceIndex の「群ではない」

struct DrawItem
{
    entt::entity        e;
    const MeshRenderer* renderer;
    DirectX::XMFLOAT4X4 world;        // 親階層合成済みワールド行列
    // 前フレームのワールド行列（速度バッファ生成用）。TAA 無効時は world と同値のまま
    // （＝速度 0）。新規スポーンしたエンティティも world と同値にして初回のゴーストを防ぐ。
    DirectX::XMFLOAT4X4 prevWorld;
    SkinningBuffer*     skin;         // スキンドなら該当バッファ / 静的は nullptr
    // 保守的バウンディング球。中心は「メッシュAABBの中心をワールドへ移した点」で、
    // エンティティ原点ではない（原点からジオメトリがズレたモデルの誤カリング防止）。
    DirectX::XMFLOAT3   center;
    f32                 radius;       // 半径（ワールドスケール込み）
    // 保守的ワールド AABB。オクルージョンカリングのスクリーン矩形投影に使う。
    // ★球（center/radius）ではなくこちらを使うのは、球には max(1.0f, ...) の下限と
    //   1.25/2.0 倍のバイアスが積み重なっていて、屋内の小物ではスクリーン矩形が
    //   実体の何倍にも膨らむため。矩形が大きいほど遮蔽と判定されにくくなる＝
    //   安全側ではあるが、ほとんど何もカリングできなくなる。
    //   こちらは下限を継承しない。ただしスキンド/ノードアニメの変形ぶんの余裕は残す。
    DirectX::XMFLOAT3   aabbMin;
    DirectX::XMFLOAT3   aabbMax;
    u32                 lod;          // メインカメラ基準の選択LOD（Mesh 側でクランプされる）
    bool                hasNodeAnim;
    u32                 sortKey;      // 0=既定static / 1=カスタム不透明 / 2=skinned / 3=半透明(最後)
    // 透明の分類（エンティティ単位。サブメッシュの最大値）。0=OPAQUE 1=MASK 2=BLEND。
    // ★BLEND は sortKey=3 に落として「不透明の後に、カメラから遠い順」で描く。
    //   MASK は不透明パスのまま（深度を書くのでソート不要＝Hi-Z とも喧嘩しない）。
    u8                  alphaClass;
    // バウンディング球中心までのカメラ距離。半透明の後→前ソートに使う（LOD 選択で計算済み）。
    f32                 camDist;
    // 自動インスタンシングのバッチ鍵。0 = インスタンシング不可（従来の per-object 描画）。
    // 同一キー同士は「同じメッシュ・同じLOD・同じマテリアル/PBR値」＝1ドローに畳んで良い。
    // ★Mesh* のポインタ値を混ぜてある＝「同じ実体か」の判定専用。並べ替えには使わない
    //   （番地は起動ごとに違うので、並べると描画順が起動ごとに変わる）。
    u64                 batchKey;
    // ---- 並べ替え専用の安定キー（起動をまたいで同じ値）----
    // meshKey    … meshes[0] の Mesh::GetStableKey()（モデル = パス+サブメッシュ番号 / 0 = 鍵なし）
    // batchOrder … batchKey と同じ材料をポインタ抜き（meshKey で代用）で潰したもの。0 = 不可
    // guid       … EntityGuid（0 = 未付与。そのときは entt の番号で並ぶ）
    // 並べ替えは (sortKey, camDist, shader, meshKey, lod, batchOrder, guid, entity) の全順序なので、
    // 入力順（entt の格納順）にも std::sort の不安定さにも依存しない。
    u64                 meshKey;
    u64                 batchOrder;
    u64                 guid;
    // 仮想ジオメトリ（P3）: この物は VG 本体が可視性バッファへ描く（このフレーム VG のラスタが有効で、アセットが準備済み）。
    //   ★主ビューの深度プリパス / フォワードだけが skip する（Sub<VgState>().skipProxies（Application）が true の間）。影 / TLAS / ピッキング / 物理は
    //     このフラグを見ずプロキシをそのまま扱う。立てた物は batchKey = 0（自動インスタンシングに混ぜない＝バッチ単位の skip が要らない）。
    bool                vg;
    // マテリアルグラフ（G2b）: サブメッシュ 0 のグラフ材質が使う HLSL ハッシュ（GraphMaterialSystem::PeekShaderHash。
    // グラフ材質でない / まだビルドされていない = 0）。並べ替えの鍵に入れて、同じシェーダーの物を連続させる（PSO 切替の最小化）。
    // ★内容（HLSL 本文）のハッシュなので起動をまたいで同じ値。グラフ材質を使わないシーンは全部 0 = 従来の並びのまま。
    u64                 graphHash = 0;
    // インスタンス群（InstanceGroup）の何番目か。kNoInstance = 普通のエンティティ。
    // ★群の全インスタンスは同じ e（群のエンティティ）・同じ renderer を指す。e だけで引く物（材質 SRV のキャッシュ等）は群で共通でよいが、
    //   「1 つの e = 1 つの姿勢」を前提にする処理（PrevWorldMatrix・entity 単位のキー）は instanceIndex も見ること。
    // 並べ替えの最後の決め手は guid → instanceIndex → entity（決定論）。
    u32                 instanceIndex = 0xFFFFFFFFu;
    // TLAS の動的側（スキンド / ノードアニメ / このフレームでワールド行列が変わった物）。BuildDrawList が立てる。
    // 静的キャッシュ（RaytracingScene）には入れず、毎フレーム流し込む。
    bool                rtDynamic = false;
};

// 自動インスタンシングで 1 ドローに畳まれる連続区間（ソート済み描画リスト上の [first, first+count)）。
// 区間の切れ目は batchKey だけで決まる＝視錐台カリングより前に確定できるので、
// 描画を記録し始める前に「バッチ全体が隠れているか」を GPU へ問い合わせられる。
//
// ★aabb は区間内**全インスタンス**の合成 AABB。視錐台で落ちるぶんも含んだ上位集合なので、
//   これが隠れていれば実際に描く 1 体 1 体も必ず隠れている（保守的）。
//   バッチは 1 ドローコールなので、述語もバッチ単位でしか張れない。
struct DrawBatch
{
    u32               first;
    u32               count;
    DirectX::XMFLOAT3 aabbMin;
    DirectX::XMFLOAT3 aabbMax;
};

// オクルージョン判定へ出す 1 件ぶんのワールド AABB。
// アイテム単体のものとバッチの合成のものが同じ配列に混ざる（判定側は区別しない）。
struct OcclusionBounds
{
    DirectX::XMFLOAT3 aabbMin;
    DirectX::XMFLOAT3 aabbMax;
};

// この DrawItem が DXR の TLAS に入るか（＝RT 影 / RT-AO が担当する範囲か）。
//
// ★CSM 側で「RT が担当するぶんを除外する」ときも必ずこの関数を使うこと。
//   判定が 2 箇所に分かれると、影が二重に出るか、どこにも出なくなる。
//   RT 影が有効なとき、CSM と RT は**担当が排他**になり、フォワード PS の
//     shadow = min(csmShadow, contactShadowTex)
//   が過不足なく合成する。CSM を全部描いたままにすると min() は暗い方を採るので
//   CSM のアクネ（本来明るいのに縞状に暗い）とカスケード境界の段差が残ってしまう。
//
//  - skin != nullptr … スキンド。変形後の頂点が GPU に要るので compute スキニング
//                      （計画09 Step 4 / SkinningCompute）が動いているフレームだけ TLAS に入る。
//                      それを表すのが引数 skinnedInTlas。**必ず両方の呼び出し側へ同じ値を渡すこと**
//                      （CSM 側だけ true にすると影が消え、TLAS 側だけ true にすると二重に出る）。
//  - sortKey == 3    … 半透明。TLAS に入れると any-hit が必要になり 2〜10 倍遅くなる。
//  - alphaClass == 1 … アルファテスト(MASK。葉・柵・金網・草)。★RT2 以降は TLAS に入れる。
//    旧版は除外していた（BLAS が全部 OPAQUE で、入れると葉の影が矩形の板になるため）。
//    いまは MASK 材質のジオメトリだけ OPAQUE を外した BLAS で建て（RaytracingScene）、RayQuery の
//    候補ループが baseColor の α を見て抜く（shaders/raytracing/RtBindless.hlsli）。
//    ★エンティティ内に MASK と不透明のサブメッシュが混ざっていても、フラグはサブメッシュ（=Mesh）単位。
//      不透明のサブメッシュは従来どおり OPAQUE の BLAS で、候補ループを通らない。
//    ★CSM 側もこの関数を見るので、RT 影が有効なフレームは MASK も CSM から外れる（排他は崩れない）。
//      α の閾値はどちらも同じ ShadowMask 規約（a >= cutoff で残る。cutoff は 8bit 量子化）。
inline bool IsRaytracedItem(const DrawItem& it, bool skinnedInTlas)
{
    if (it.renderer == nullptr || it.sortKey == 3u) return false;
    return it.skin == nullptr || skinnedInTlas;
}

} // namespace dx12e
