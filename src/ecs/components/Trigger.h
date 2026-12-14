#pragma once

// 旧 ecs/Components.h の 1811-1893 行を逐語で移したもの(docs/REFACTOR_MAP.md)。
#include "ecs/components/ComponentCommon.h"

namespace dx12e
{

// --- Trigger（イベント）: 範囲に入った/出た/居る ときに宣言的なアクションを実行する部品 ---
// エディタで箱/球を置き、Inspector でアクション列を組むだけで「X したら Y する」を配線できる。
// データのみ（評価は ScriptEngine::UpdateTriggers が Play 中に駆動）。JSON 保存なので Claude も書ける。
enum class TriggerShape : uint8_t { Box = 0, Sphere = 1 };
enum class TriggerWhen  : uint8_t { Enter = 0, Exit = 1, Stay = 2 };

// アクションの種類。target= 対象エンティティ名、str= シーンパス/プロパティ名/イベント名、num= 数値、vec= 移動量。
enum class TriggerActionType : uint8_t
{
    Enable      = 0,  // target の LuaScript を有効化
    Disable     = 1,  // target の LuaScript を無効化
    Destroy     = 2,  // target を削除
    Move        = 3,  // target の位置を vec だけ動かす（相対）
    PlayEffect  = 4,  // target の ParticleEmitter を放出開始
    StopEffect  = 5,  // target の ParticleEmitter を停止
    PlaySound   = 6,  // target の AudioSource を再生
    LoadScene   = 7,  // str のシーンへ即切替
    FadeToScene = 8,  // str のシーンへフェード切替（num=秒）
    SetProperty = 9,  // target の実行中スクリプトの self[str] = num
    EmitEvent   = 10, // Lua イベントバスへ events:emit(str, {value=num, target=...})
    // ★11/12 は target のカスタムシェーダーの【名前付きパラメーター】(resource/ShaderParams.h)を
    //   str の名前で引いて動かす。MeshRenderer::shaderPath と
    //   CameraComponent::screenShaderPath の両方を対象にできる（実体は scene/ShaderParamTween.h）。
    //   ベクトル型のパラメーターは先頭成分(.x)が対象。
    SetShaderParam  = 11, // str のパラメーターへ num を即代入
    AnimShaderParam = 12, // str のパラメーターを num → vec.x へ vec.y 秒かけて動かす
                           // (vec.z = ShaderTweenEase。0=等速 1=減速 2=加速 3=両端ゆるめ)
};

struct TriggerAction
{
    int  when = 0;            // TriggerWhen（Enter/Exit/Stay）
    int  type = 0;            // TriggerActionType
    std::string target;       // 対象エンティティ名（空=なし）
    // ★参照の正は guid。target(名前) は人間と git diff のための派生値で、
    //   保存時に guid から引き直すので両者はドリフトしない。0 = 未設定（名前だけの旧データ）。
    //   詳細は Trigger::filterGuid のコメント。
    uint64_t targetGuid = 0;
    std::string str;          // シーンパス / プロパティ名 / イベント名
    double num = 0.0;         // 数値パラメータ
    DirectX::XMFLOAT3 vec{0.0f, 0.0f, 0.0f}; // Move 用の移動量

    // ★Inspector の Undo 判定用。std::string / std::vector を含むので memcmp が使えない。
    //   XMFLOAT3 に operator== が無いので手書きする（= default だと使えない）。
    bool operator==(const TriggerAction& o) const
    {
        return when == o.when && type == o.type && target == o.target
            && targetGuid == o.targetGuid && str == o.str && num == o.num
            && vec.x == o.vec.x && vec.y == o.vec.y && vec.z == o.vec.z;
    }
};

struct Trigger
{
    int  shape = 0;                          // TriggerShape（0=Box,1=Sphere）
    DirectX::XMFLOAT3 halfExtents{1.0f, 1.0f, 1.0f}; // Box 用（Transform.scale 乗算）
    f32  radius = 1.0f;                       // Sphere 用（Transform.scale 最大成分 乗算）
    DirectX::XMFLOAT3 offset{0.0f, 0.0f, 0.0f}; // 判定中心のローカルオフセット
    std::string filter;                        // 反応する対象エンティティ名（空=Player）
    // ★参照の正は guid（[[EntityGuid]]）。名前は配列位置に依存しない代わりに
    //   「リネームで切れる」「同名で曖昧になる」の 2 つが避けられない。
    //   解決順は guid → 名前 → （filter のみ）暗黙の "Player"。
    //   保存時に guid から名前を引き直すので、両者が食い違ったまま残ることはない。
    //   読み込み時に「名前 → guid」へメモリ上だけ昇格させるので、旧シーンも
    //   一度開いて保存すれば自動で移行する。0 = 未設定。
    uint64_t filterGuid = 0;
    bool once = false;                          // 一度 Enter 発火したら無効化
    std::vector<TriggerAction> actions;

    // ランタイム専有（非シリアライズ）
    bool _wasInside = false;
    bool _firedOnce = false;

    // ★Inspector の Undo 判定用（ランタイム専有フィールドは比較しない）。
    bool operator==(const Trigger& o) const
    {
        return shape == o.shape && radius == o.radius && filter == o.filter
            && filterGuid == o.filterGuid && once == o.once && actions == o.actions
            && halfExtents.x == o.halfExtents.x && halfExtents.y == o.halfExtents.y
            && halfExtents.z == o.halfExtents.z
            && offset.x == o.offset.x && offset.y == o.offset.y && offset.z == o.offset.z;
    }
};

} // namespace dx12e
