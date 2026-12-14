#pragma once

// 部品ヘッダ共通の前置き(旧 ecs/Components.h の先頭の include と前方宣言を逐語で移したもの)。
// docs/REFACTOR_MAP.md 参照。

#include <string>
#include <vector>
#include <unordered_map>
#include <map>
#include <unordered_set>
#include <memory>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <DirectXMath.h>
#include "core/Types.h"

namespace dx12e
{

class Mesh;
class HeightField;   // terrain/HeightField.h（Terrain コンポーネントが shared_ptr で持つ）
class TerrainSplatMap;  // terrain/TerrainSplatMap.h（同上。4 レイヤーのスプラット重み）
struct Material;
class Skeleton;
class AnimationClip;
class Animator;
class SkinningBuffer;
class NodeGraph;
class NodeAnimationClip;
class NodeAnimator;
struct AnimGraphRuntimeState;   // animation/AnimGraphRuntime.h（AnimatorController が持つ）

} // namespace dx12e
