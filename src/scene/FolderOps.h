#pragma once

// ===== フォルダ（EditorFolder）の純ロジック（registry だけ。GPU / ImGui 不要）=====
// フォルダは整理専用のエンティティで、Transform は常に単位（原点・無回転・スケール 1）。
//   BakeFolderTransforms … 単位でないフォルダ（旧データ・手書き JSON・MCP の書き込み）を 1 回だけ直す。
//                          フォルダのローカル変換を直下の子へ焼き込み、フォルダ自身は単位にする（子のワールドは変わらない）。
//   IsIdentityTransform  … 単位かどうか。
// ★読み込みの最後（SceneSerializer の ApplyJobStep）から呼ぶ。警告ログは呼び出し側が出す（戻り値 = 直したフォルダの数）。

#include <algorithm>
#include <cmath>
#include <vector>

#include <DirectXMath.h>
#include <entt/entt.hpp>

#include "ecs/components/EditorMarkers.h"
#include "ecs/components/Transform.h"
#include "ecs/EditorFlags.h"
#include "editor/TransformMath.h"

namespace dx12e::fops
{

inline bool IsIdentityTransform(const Transform& t, float eps = 1e-5f)
{
    auto z = [eps](float v) { return std::fabs(v) <= eps; };
    auto one = [eps](float v) { return std::fabs(v - 1.0f) <= eps; };
    if (!z(t.position.x) || !z(t.position.y) || !z(t.position.z)) return false;
    if (!one(t.scale.x) || !one(t.scale.y) || !one(t.scale.z)) return false;
    if (t.useQuaternion)
        return z(t.quaternion.x) && z(t.quaternion.y) && z(t.quaternion.z) && one(std::fabs(t.quaternion.w));
    return z(t.rotation.x) && z(t.rotation.y) && z(t.rotation.z);
}

inline void ResetToIdentity(Transform& t)
{
    t.position = {0.0f, 0.0f, 0.0f};
    t.rotation = {0.0f, 0.0f, 0.0f};
    t.scale    = {1.0f, 1.0f, 1.0f};
    t.quaternion = {0.0f, 0.0f, 0.0f, 1.0f};
    t.useQuaternion = false;
}

inline int BakeFolderTransformsOnce(entt::registry& reg);

// 単位でないフォルダを直す。親（外側）のフォルダから先に直す＝入れ子でも、焼き込んだ結果が内側へ正しく伝わる。
// 戻り値: 直したフォルダの数。
inline int BakeFolderTransforms(entt::registry& reg)
{
    if (!eflags::AnyOf<EditorFolder>(reg)) return 0;
    int total = 0;
    // 焼き込むと、直下の子フォルダのローカルが単位でなくなることがある → 単位でないものが無くなるまで繰り返す
    for (int pass = 0; pass < 64; ++pass)
    {
        const int n = BakeFolderTransformsOnce(reg);
        if (n == 0) break;
        total += n;
    }
    return total;
}

inline int BakeFolderTransformsOnce(entt::registry& reg)
{
    // 単位でないフォルダを集める
    std::vector<entt::entity> bad;
    for (entt::entity f : reg.view<EditorFolder>())
    {
        const Transform* t = reg.try_get<Transform>(f);
        if (t && !IsIdentityTransform(*t)) bad.push_back(f);
    }
    if (bad.empty()) return 0;
    // 浅い（祖先の少ない）フォルダから。深さで安定ソート
    auto depthOf = [&](entt::entity e) {
        int d = 0;
        for (entt::entity c = reg.get<Transform>(e).parent; c != entt::null && reg.valid(c) && d < 4096; ++d)
        {
            const Transform* pt = reg.try_get<Transform>(c);
            c = pt ? pt->parent : entt::null;
        }
        return d;
    };
    std::stable_sort(bad.begin(), bad.end(), [&](entt::entity a, entt::entity b) { return depthOf(a) < depthOf(b); });

    int fixed = 0;
    for (entt::entity f : bad)
    {
        Transform& ft = reg.get<Transform>(f);
        if (IsIdentityTransform(ft)) { ResetToIdentity(ft); continue; }
        const DirectX::XMMATRIX fl = ft.GetWorldMatrix();   // フォルダのローカル行列
        for (auto [c, ct] : reg.view<Transform>().each())
        {
            if (ct.parent != f) continue;
            const DirectX::XMMATRIX local = ct.GetWorldMatrix() * fl;   // 行ベクトル規約: 子のワールド = 子ローカル * 親ローカル * …
            if (ct.useQuaternion) xform::ApplyMatrixToQuaternionTransform(ct, local);
            else                  xform::ApplyMatrixToTransform(ct, local);
        }
        ResetToIdentity(ft);
        ++fixed;
    }
    return fixed;
}

} // namespace dx12e::fops
