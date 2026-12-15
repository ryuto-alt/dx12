#pragma once

// 旧 ecs/Components.h の 1507-1541 行を逐語で移したもの(docs/REFACTOR_MAP.md)。
#include "ecs/components/ComponentCommon.h"

namespace dx12e
{

struct BoxCollider
{
    DirectX::XMFLOAT3 halfExtents = {0.5f, 0.5f, 0.5f};
    DirectX::XMFLOAT3 offset      = {0.0f, 0.0f, 0.0f};
};

struct SphereCollider
{
    f32               radius = 0.5f;
    DirectX::XMFLOAT3 offset = {0.0f, 0.0f, 0.0f};
};

struct CapsuleCollider
{
    f32               radius     = 0.5f;
    f32               halfHeight = 1.0f;
    DirectX::XMFLOAT3 offset     = {0.0f, 0.0f, 0.0f};
};

struct ConvexHullCollider
{
    std::vector<DirectX::XMFLOAT3> points; // スケール適用済みワールド頂点
    DirectX::XMFLOAT3 offset = {0.0f, 0.0f, 0.0f};
};

// --- Mesh Collider（MeshRenderer のメッシュそのままの三角形コライダー）---
// 凸包では表現できない「中が空洞の形」（部屋の殻・廊下・階段・アーチ）をそのまま当たり判定にする。
// Jolt の MeshShape は静的専用なので motionType が Static のときだけ三角形メッシュになり、
// 動かす剛体では凸包へフォールバックする（SculptMesh と同じ規約）。
// 形状は (modelPath, scale) でキャッシュして共有するので、同じモデルを何千個置いても
// BVH の構築は 1 回で済む。
struct MeshCollider
{
    DirectX::XMFLOAT3 offset = {0.0f, 0.0f, 0.0f};
};

} // namespace dx12e
