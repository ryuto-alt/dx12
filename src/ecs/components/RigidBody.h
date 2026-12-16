#pragma once

// 旧 ecs/Components.h の 1461-1505 行を逐語で移したもの(docs/REFACTOR_MAP.md)。
#include "ecs/components/ComponentCommon.h"

namespace dx12e
{

// --- Physics Components ---

static constexpr uint32_t kInvalidBodyId = 0xFFFFFFFF;

enum class MotionType : uint8_t
{
    Static    = 0,
    Kinematic = 1,
    Dynamic   = 2,
};

struct RigidBody
{
    MotionType motionType    = MotionType::Dynamic;
    f32        mass          = 1.0f;
    f32        restitution   = 0.4f;   // 適度に弾む
    f32        friction      = 0.3f;   // 低め → 滑りやすく不安定に
    f32        linearDamping  = 0.02f;  // 移動減衰を弱く
    f32        angularDamping = 0.01f;  // 回転減衰を弱く → 倒れやすい
    bool       useGravity    = true;
    // 連続衝突判定(CCD)。既定 false = Jolt の Discrete。
    // Discrete は「1 ステップぶん移動した後の位置」でしか当たりを見ないので、
    // 1 フレームで自分の厚みより長く動く物（弾丸・投擲物・高速の乗り物）は
    // 薄い壁をすり抜ける。true にすると LinearCast（移動線分で判定）になる。
    // 常時 true にはしない: LinearCast は明確にコストが高く、普通の箱や瓦礫には不要。
    bool       continuousCollision = false;
    // 物理のレイヤー 0..31（既定 0 = "Default"）。どのレイヤーと衝突するかはプロジェクトの衝突行列
    // （physics/PhysicsLayers.h・assets/physics_layers.json）で決まる。
    // ★ComponentMeta には登録しない: 0 のときは JSON に書かない（既存シーンを読んで保存してバイト一致にするため。
    //   読み書きは SceneSerializer.cpp の RigidBody 登録だけが行う）。
    uint8_t    layer = 0;

    // PhysicsSystem が管理（ユーザーは触らない）
    uint32_t   bodyId = kInvalidBodyId;
};

// ★新規に RigidBody を足す経路（エディタの Add Component / Physics・MCP の set_component（無いものを作る時）・
//   Lua の addRigidBody）用の既定。RigidBody{} の既定値（上）は**変えない**: シーン JSON が省略したキーの意味が
//   変わり、既存シーンの挙動が変わってしまうため（v1 の読み込みは従来どおり RigidBody{}・v2 の凍結表も不変）。
//   新規作成だけ「落ち着く」値にする:
//     摩擦 0.6 / 反発 0.1 … 既定の 0.3 / 0.4 では 10 段の塔が 15 秒経っても寝ない（実測）。0.6 / 0.1 は落ち着く
//     CCD ON … 動的な箱 / 球は 20〜45 m/s で厚さ 0.2m の壁も抜ける（実測）。ON は全条件で阻止
inline RigidBody NewRigidBody()
{
    RigidBody rb;
    rb.friction            = 0.6f;
    rb.restitution         = 0.1f;
    rb.continuousCollision = true;
    return rb;
}

} // namespace dx12e
