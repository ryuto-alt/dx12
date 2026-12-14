// ScriptEngine::RegisterBindingsCore — ScriptEngine.cpp から移した Lua バインドの一部(中身は元のまま)。共有物は ScriptEngineBindCommon.h。
#include "scripting/ScriptEngineBindCommon.h"
#include "ecs/components/AnimatorController.h"
#include "ecs/components/AudioSource.h"
#include "ecs/components/Brain.h"
#include "ecs/components/CameraComponent.h"
#include "ecs/components/CameraRenderTarget.h"
#include "ecs/components/CharacterController.h"
#include "ecs/components/Colliders.h"
#include "ecs/components/DataComponent.h"
#include "ecs/components/DecalComponent.h"
#include "ecs/components/FootIK.h"
#include "ecs/components/Gimmick.h"
#include "ecs/components/GridPlane.h"
#include "ecs/components/Lights.h"
#include "ecs/components/LuaScript.h"
#include "ecs/components/MeshRenderer.h"
#include "ecs/components/NameTag.h"
#include "ecs/components/NodeAnimationComp.h"
#include "ecs/components/ParticleEmitter.h"
#include "ecs/components/ReflectionProbe.h"
#include "ecs/components/RigidBody.h"
#include "ecs/components/SkeletalAnimation.h"
#include "ecs/components/Sprite2D.h"
#include "ecs/components/SpriteAnimator.h"
#include "ecs/components/Tag.h"
#include "ecs/components/TrailRenderer.h"
#include "ecs/components/Transform.h"
#include "ecs/components/Trigger.h"
#include "ecs/components/UIAnimPlayer.h"
#include "ecs/components/UIAnimator.h"
#include "ecs/components/UIButton.h"
#include "ecs/components/UICanvas.h"
#include "ecs/components/UIImage.h"
#include "ecs/components/UILayout.h"
#include "ecs/components/UIRect.h"
#include "ecs/components/UIScrollView.h"
#include "ecs/components/UISlider.h"
#include "ecs/components/UIText.h"
#include "ecs/components/UIToggle.h"

namespace dx12e
{

void ScriptEngine::RegisterBindingsCore()
{
    auto& lua = *m_lua;

    // --- Vec3 (XMFLOAT3 wrapper) ---
    lua.new_usertype<DirectX::XMFLOAT3>("Vec3",
        sol::constructors<DirectX::XMFLOAT3(), DirectX::XMFLOAT3(float, float, float)>(),
        "x", &DirectX::XMFLOAT3::x,
        "y", &DirectX::XMFLOAT3::y,
        "z", &DirectX::XMFLOAT3::z
    );

    // --- Transform ---
    lua.new_usertype<Transform>("Transform",
        "position", &Transform::position,
        "rotation", &Transform::rotation,
        "scale",    &Transform::scale
    );

    // --- Light（PointLight / DirectionalLight / SpotLight の統一プロキシ）---
    // entity:light() / entity:addLight(kind) / scene:sun() が返す。
    // プロパティは素直に読み書きする（Unity/Godot と同じ流儀）。時間変化は
    // prelude の Tween / Flicker が同じプロパティを叩くだけ＝専用 API を増やさない。
    lua.new_usertype<LuaLight>("Light",
        "isValid",   [](const LuaLight& l) { return l.Any(); },
        "id",        sol::property([](const LuaLight& l) { return static_cast<u32>(l.e); }),
        "type",      sol::property(&LightTypeName),
        "intensity", sol::property(&LightGetIntensity, &LightSetIntensity),
        "color",     sol::property(&LightGetColor,     &LightSetColor),
        "direction", sol::property(&LightGetDirection, &LightSetDirection),
        "range",     sol::property(&LightGetRange,     &LightSetRange),
        "ambient",   sol::property(&LightGetAmbient,   &LightSetAmbient),
        "innerAngle", sol::property(&LightGetInner,    &LightSetInner),
        "outerAngle", sol::property(&LightGetOuter,    &LightSetOuter),
        "castShadows", sol::property(&LightGetShadows, &LightSetShadows),
        // 色を 3 数値で書く近道（Tween/Flicker から Vec3 を作らずに済む）
        "setColor", [](LuaLight& l, float r, float g, float b) {
            DirectX::XMFLOAT3 c{r, g, b};
            if (auto* p = l.P()) p->color = c;
            if (auto* d = l.D()) d->color = c;
            if (auto* s = l.S()) s->color = c;
        },
        "setDirection", [](LuaLight& l, float x, float y, float z) {
            DirectX::XMFLOAT3 dir{x, y, z};
            const float len = std::sqrt(x * x + y * y + z * z);
            if (len > 1e-6f) { dir.x /= len; dir.y /= len; dir.z /= len; }
            if (auto* d = l.D()) d->direction = dir;
            if (auto* s = l.S()) s->direction = dir;
        }
    );

    // --- Entity ---
    lua.new_usertype<Entity>("Entity",
        "isValid", &Entity::IsValid,

        // ── コンポーネント間メッセージ・親子・破棄（E-12 / E-17。実装は ScriptEngineEntityApi.cpp）──
        "getScript", [this](Entity& e, sol::this_state ts, sol::optional<std::string> name) -> sol::object {
            return ScriptEntityApi::GetScript(*this, ts, e, name);
        },
        "send", [this](Entity& e, const std::string& name, sol::variadic_args va) -> bool {
            return ScriptEntityApi::Send(*this, e, name, va);
        },
        "setParent", [this](Entity& e, sol::object parent, sol::optional<bool> keepWorld) -> bool {
            return ScriptEntityApi::SetParent(*this, e, parent, keepWorld);
        },
        "getParent", [this](Entity& e, sol::this_state ts) -> sol::object {
            return ScriptEntityApi::GetParent(*this, ts, e);
        },
        "children", [this](Entity& e, sol::this_state ts) -> sol::table {
            return ScriptEntityApi::Children(*this, ts, e);
        },
        "destroy", [this](Entity& e, const sol::object& delay) {
            ScriptEntityApi::Destroy(*this, e, delay);
        },

        // 数値 id（events の data.source / data.other と同じ値。比べて「誰の出来事か」を判定する）
        "id", sol::property(
            [](const Entity& e) -> std::uint32_t { return static_cast<std::uint32_t>(entt::to_integral(e.GetHandle())); }
        ),

        // Name access
        "name", sol::property(
            [](const Entity& e) -> std::string {
                return e.HasComponent<NameTag>() ? e.GetComponent<NameTag>().name : "";
            }
        ),

        // Transform access
        "transform", sol::property(
            [](Entity& e) -> Transform& { return e.GetComponent<Transform>(); }
        ),

        // Component query（全コンポーネント型を網羅。未知の型名は黙って false にせず警告を出す）
        "hasComponent", [](const Entity& e, const std::string& type) -> bool {
            if (type == "Transform")          return e.HasComponent<Transform>();
            if (type == "NameTag")            return e.HasComponent<NameTag>();
            if (type == "Tag")                return e.HasComponent<Tag>();
            if (type == "DataComponent")      return e.HasComponent<DataComponent>();
            if (type == "MeshRenderer")       return e.HasComponent<MeshRenderer>();
            if (type == "SkeletalAnimation")  return e.HasComponent<SkeletalAnimation>();
            if (type == "NodeAnimation")      return e.HasComponent<NodeAnimationComp>();
            if (type == "GridPlane")          return e.HasComponent<GridPlane>();
            if (type == "PointLight")         return e.HasComponent<PointLight>();
            if (type == "DirectionalLight")   return e.HasComponent<DirectionalLight>();
            if (type == "SpotLight")          return e.HasComponent<SpotLight>();
            if (type == "Camera")             return e.HasComponent<CameraComponent>();
            if (type == "Sprite2D")           return e.HasComponent<Sprite2D>();
            if (type == "AudioSource")        return e.HasComponent<AudioSource>();
            if (type == "Gimmick")            return e.HasComponent<Gimmick>();
            if (type == "RigidBody")          return e.HasComponent<RigidBody>();
            if (type == "BoxCollider")        return e.HasComponent<BoxCollider>();
            if (type == "SphereCollider")     return e.HasComponent<SphereCollider>();
            if (type == "CapsuleCollider")    return e.HasComponent<CapsuleCollider>();
            if (type == "ConvexHullCollider") return e.HasComponent<ConvexHullCollider>();
            if (type == "CharacterController") return e.HasComponent<CharacterController>();
            if (type == "LuaScript")          return e.HasComponent<LuaScript>();
            if (type == "ParticleEmitter")    return e.HasComponent<ParticleEmitter>();
            if (type == "TrailRenderer")      return e.HasComponent<TrailRenderer>();
            if (type == "DecalComponent")     return e.HasComponent<DecalComponent>();
            if (type == "ReflectionProbe")    return e.HasComponent<ReflectionProbe>();
            if (type == "Trigger")            return e.HasComponent<Trigger>();
            if (type == "UICanvas")           return e.HasComponent<UICanvas>();
            if (type == "UIRect")             return e.HasComponent<UIRect>();
            if (type == "UIImage")            return e.HasComponent<UIImage>();
            if (type == "UIText")             return e.HasComponent<UIText>();
            if (type == "UIButton")           return e.HasComponent<UIButton>();
            if (type == "UISlider")           return e.HasComponent<UISlider>();
            if (type == "UIToggle")           return e.HasComponent<UIToggle>();
            if (type == "UIScrollView")       return e.HasComponent<UIScrollView>();
            if (type == "UILayout")           return e.HasComponent<UILayout>();
            if (type == "UIAnimator")         return e.HasComponent<UIAnimator>();
            if (type == "AnimatorController") return e.HasComponent<AnimatorController>();
            if (type == "FootIK")             return e.HasComponent<FootIK>();
            if (type == "Brain")              return e.HasComponent<Brain>();
            // タイプミスや未対応型を「持ってない」と誤認させない（デバッグ困難の元）。
            // 毎フレーム呼ばれてもスパムしないよう型名ごとに1回だけ警告する。
            {
                static std::set<std::string> warned;
                if (warned.insert(type).second)
                    Logger::Warn("hasComponent: 不明なコンポーネント型 \"{}\"", type);
            }
            return false;
        },

        // Skeletal animation playback (backward compatible)
        "playAnim", [](Entity& e, int clipIndex, float blendDuration) {
            if (!e.HasComponent<SkeletalAnimation>()) return;
            auto& skelAnim = e.GetComponent<SkeletalAnimation>();
            if (clipIndex >= 0 && clipIndex < static_cast<int>(skelAnim.clips.size()))
            {
                skelAnim.animator->CrossFadeTo(skelAnim.clips[clipIndex].get(), blendDuration);
            }
        },

        "playAnimByName", [](Entity& e, const std::string& name, float blendDuration) {
            if (!e.HasComponent<SkeletalAnimation>()) return;
            auto& skelAnim = e.GetComponent<SkeletalAnimation>();
            for (const auto& clip : skelAnim.clips)
            {
                if (clip->GetName() == name)
                {
                    skelAnim.animator->CrossFadeTo(clip.get(), blendDuration);
                    return;
                }
            }
        },

        "setLooping", [](Entity& e, bool loop) {
            if (!e.HasComponent<SkeletalAnimation>()) return;
            e.GetComponent<SkeletalAnimation>().animator->SetLooping(loop);
        },

        "setAnimSpeed", [](Entity& e, float speed) {
            if (!e.HasComponent<SkeletalAnimation>()) return;
            e.GetComponent<SkeletalAnimation>().animator->SetSpeed(speed);
        },

        // --- アニメーションステートマシン(.animfsm / AnimatorController) ---
        // FSM の「構造」はアセット側にあり、Lua が触るのは**パラメータだけ**。
        // AnimatorController が無いときは黙って no-op / 既定値（既存 API と同じ流儀）。
        "setAnimFloat", [](Entity& e, const std::string& name, float value) {
            AnimGraphRuntimeState* st = AnimStateOf(e);
            if (!st) return;
            auto it = st->params.find(name);
            if (it == st->params.end()) return;
            it->second.f = value;
        },

        "setAnimBool", [](Entity& e, const std::string& name, bool value) {
            AnimGraphRuntimeState* st = AnimStateOf(e);
            if (!st) return;
            auto it = st->params.find(name);
            if (it == st->params.end()) return;
            it->second.b = value;
        },

        "setAnimTrigger", [](Entity& e, const std::string& name) {
            AnimGraphRuntimeState* st = AnimStateOf(e);
            if (!st) return;
            auto it = st->params.find(name);
            if (it == st->params.end()) return;
            it->second.b = true;   // 次に条件を満たした遷移が消費する
        },

        "getAnimFloat", [](Entity& e, const std::string& name) -> float {
            AnimGraphRuntimeState* st = AnimStateOf(e);
            if (!st) return 0.0f;
            auto it = st->params.find(name);
            return (it == st->params.end()) ? 0.0f : it->second.f;
        },

        "getAnimBool", [](Entity& e, const std::string& name) -> bool {
            AnimGraphRuntimeState* st = AnimStateOf(e);
            if (!st) return false;
            auto it = st->params.find(name);
            return (it == st->params.end()) ? false : it->second.b;
        },

        "getAnimStateName", [](Entity& e, sol::optional<int> layer) -> std::string {
            AnimGraphRuntimeState* st = AnimStateOf(e);
            const u32 li = static_cast<u32>((std::max)(0, layer.value_or(0)));
            if (!st || li >= st->layers.size()) return std::string();
            const i32 s = st->layers[li].curState;
            const auto& states = st->asset.layers[li].states;
            if (s < 0 || s >= static_cast<i32>(states.size())) return std::string();
            return states[static_cast<size_t>(s)].name;
        },

        "getAnimNormalizedTime", [](Entity& e, sol::optional<int> layer) -> float {
            AnimGraphRuntimeState* st = AnimStateOf(e);
            if (!st || !e.HasComponent<SkeletalAnimation>()) return 0.0f;
            const u32 li = static_cast<u32>((std::max)(0, layer.value_or(0)));
            return anim_graph::NormalizedTime(*st, li, e.GetComponent<SkeletalAnimation>().clips);
        },

        "playAnimState", [](Entity& e, const std::string& stateName, sol::optional<float> blend) {
            AnimGraphRuntimeState* st = AnimStateOf(e);
            if (!st) return;
            anim_graph::PlayState(*st, 0, stateName, blend.value_or(0.2f));
        },

        "setAnimLayerWeight", [](Entity& e, int layer, float w) {
            AnimGraphRuntimeState* st = AnimStateOf(e);
            if (!st) return;
            const u32 li = static_cast<u32>((std::max)(0, layer));
            if (li >= st->layers.size()) return;
            st->layers[li].weight = std::clamp(w, 0.0f, 1.0f);
        },

        "getAnimLayerWeight", [](Entity& e, int layer) -> float {
            AnimGraphRuntimeState* st = AnimStateOf(e);
            const u32 li = static_cast<u32>((std::max)(0, layer));
            if (!st || li >= st->layers.size()) return 0.0f;
            return st->layers[li].weight;
        },

        // --- フット IK（接地補正）---
        "setFootIKWeight", [](Entity& e, float w) {
            if (!e.HasComponent<FootIK>()) return;
            e.GetComponent<FootIK>().weight = std::clamp(w, 0.0f, 1.0f);
        },

        "getFootIKWeight", [](Entity& e) -> float {
            if (!e.HasComponent<FootIK>()) return 0.0f;
            return e.GetComponent<FootIK>().weight;
        },

        "isFootGrounded", [](Entity& e, sol::optional<bool> rightFoot) -> bool {
            if (!e.HasComponent<FootIK>()) return false;
            const FootIK& ik = e.GetComponent<FootIK>();
            return rightFoot.value_or(false) ? ik._rContact : ik._lContact;
        },

        // --- タイムライン製 UI アニメ(.uianim) ---
        // 実体の評価は UiAnimRuntime（Application::Update）が行う。ここは再生状態を
        // 立てるだけなので、UiAnimRuntime への参照を ScriptEngine に持たせる必要がない。
        // clipPath 省略時は現在割り当てられているクリップを頭から再生する。
        "playUiAnim", [](Entity& e, sol::optional<std::string> clipPath) {
            auto& pl = e.GetOrAddComponent<UIAnimPlayer>();
            if (clipPath && !clipPath->empty()) pl.clipPath = *clipPath;
            if (pl.clipPath.empty()) return;
            pl._time = pl._prevTime = 0.0f;
            pl._finished = false;
            pl._playing  = true;
        },

        "stopUiAnim", [](Entity& e) {
            if (!e.HasComponent<UIAnimPlayer>()) return;
            e.GetComponent<UIAnimPlayer>()._playing = false;
        },

        // 任意時刻へシーク（0..duration）。再生中かどうかは変えない = 一時停止したまま
        // スクラブしてポーズ絵を作る、といった使い方ができる。
        "setUiAnimTime", [](Entity& e, float t) {
            if (!e.HasComponent<UIAnimPlayer>()) return;
            auto& pl = e.GetComponent<UIAnimPlayer>();
            pl._time = pl._prevTime = (t > 0.0f) ? t : 0.0f;
            pl._finished = false;
        },

        "setUiAnimSpeed", [](Entity& e, float speed) {
            if (!e.HasComponent<UIAnimPlayer>()) return;
            e.GetComponent<UIAnimPlayer>().speed = speed;
        },

        // --- スプライトシート連番アニメ(.spranim) ---
        // 同じシーケンスを再指定しても頭から再生し直す（被弾モーションの連打など、
        // 「もう一度頭から」が欲しい場面の方が多い）。
        "playSprite", [](Entity& e, const std::string& seqName) {
            auto& sa = e.GetOrAddComponent<SpriteAnimator>();
            sa.currentSeq = seqName;
            sa._time = 0.0f;
            sa._finished = false;
            sa._playing  = true;
        },

        "stopSprite", [](Entity& e) {
            if (!e.HasComponent<SpriteAnimator>()) return;
            e.GetComponent<SpriteAnimator>()._playing = false;
        },

        "setSpriteSheet", [](Entity& e, const std::string& sheetPath) {
            auto& sa = e.GetOrAddComponent<SpriteAnimator>();
            sa.sheetPath = sheetPath;
            sa._time = 0.0f;
            sa._finished = false;
        },

        "getAnimCount", [](const Entity& e) -> int {
            if (!e.HasComponent<SkeletalAnimation>()) return 0;
            return static_cast<int>(e.GetComponent<SkeletalAnimation>().clips.size());
        },

        "getAnimName", [](const Entity& e, int index) -> std::string {
            if (!e.HasComponent<SkeletalAnimation>()) return "";
            const auto& clips = e.GetComponent<SkeletalAnimation>().clips;
            if (index >= 0 && index < static_cast<int>(clips.size()))
                return clips[index]->GetName();
            return "";
        },

        // --- ライト（統一プロキシ Light を返す）---
        // ライトを持っていなければ nil。 例: local l = e:light(); if l then l.intensity = 3 end
        "light", [this](Entity& e) -> sol::optional<LuaLight> {
            if (!e.IsValid() || !m_scene) return sol::nullopt;
            LuaLight l{&m_scene->GetRegistry(), e.GetHandle()};
            if (!l.Any()) return sol::nullopt;
            return l;
        },
        // ライトを後付けする。kind: "point"(既定) / "directional"("dir"/"sun") / "spot"
        // 既にその型があればそれを返す（重ね掛けしない）。戻り値は Light プロキシ。
        "addLight", [this](Entity& e, sol::optional<std::string> kind) -> sol::optional<LuaLight> {
            if (!e.IsValid() || !m_scene) return sol::nullopt;
            const std::string k = kind.value_or(std::string("point"));
            if (k == "directional" || k == "dir" || k == "sun") e.GetOrAddComponent<DirectionalLight>();
            else if (k == "spot")                               e.GetOrAddComponent<SpotLight>();
            else                                                e.GetOrAddComponent<PointLight>();
            return LuaLight{&m_scene->GetRegistry(), e.GetHandle()};
        },
        // 付いているライト成分を全部外す（消灯ではなく削除。CB 枠を空けたいとき用）
        "removeLight", [](Entity& e) {
            e.RemoveComponent<PointLight>();
            e.RemoveComponent<DirectionalLight>();
            e.RemoveComponent<SpotLight>();
        },

        // --- カメラの垂直 FOV（度）---
        // ★レンダラの Camera ではなく CameraComponent 側を書く。描画は毎フレーム
        //   CameraComponent.fovDegrees から射影行列を作り直す（ApplicationScene.cpp）ので、
        //   renderer::Camera へ直接書いても次のフレームで黙って戻る。
        //   ズーム（構え/スコープ）は毎フレームここへ絶対値で書き込むこと。
        "getFov", [](Entity& e) -> float {
            if (!e.IsValid() || !e.HasComponent<CameraComponent>()) return 0.0f;
            return e.GetComponent<CameraComponent>().fovDegrees;
        },
        "setFov", [](Entity& e, float deg) {
            if (!e.IsValid() || !e.HasComponent<CameraComponent>()) return;
            if (!std::isfinite(deg)) return;
            e.GetComponent<CameraComponent>().fovDegrees = (std::min)(150.0f, (std::max)(5.0f, deg));
        },

        // --- カメラの出力先（レンダーターゲット。材質のテクスチャ "rt:<name>" で貼る）---
        // 描画は主ビューの後に毎フレーム（everyNFrames ごと）。シーン JSON の "cameraRenderTarget" と同じもの。
        // setRenderTarget(name [, width=512 [, height=384 [, everyNFrames=1]]])  Camera が無ければ警告して何もしない。
        // 同じ name を別のカメラに付けると先に見つかった 1 台だけが描く。大きさは 8..2048 に丸める。
        "setRenderTarget", [](Entity& e, const std::string& name, sol::optional<double> w,
                              sol::optional<double> h, sol::optional<double> every) {
            if (!e.IsValid()) return;
            if (!e.HasComponent<CameraComponent>())
            {
                Logger::Warn("setRenderTarget: Camera コンポーネントが無いエンティティです（rt:{}）", name);
                return;
            }
            auto& rt = e.GetOrAddComponent<CameraRenderTarget>();
            rt.name = name;
            auto toU32 = [](double v, u32 lo, u32 hi) -> u32 {
                if (!std::isfinite(v)) return lo;
                return static_cast<u32>((std::min)(static_cast<double>(hi), (std::max)(static_cast<double>(lo), v)));
            };
            if (w)     rt.width        = toU32(*w, 8, 2048);
            if (h)     rt.height       = toU32(*h, 8, 2048);
            if (every) rt.everyNFrames = toU32(*every, 1, 3600);
        },
        // 描画の停止 / 再開（止めても RT は残り、最後の絵がそのまま貼られ続ける）。
        "setRenderTargetEnabled", [](Entity& e, bool enabled) {
            if (!e.IsValid() || !e.HasComponent<CameraRenderTarget>()) return;
            e.GetComponent<CameraRenderTarget>().enabled = enabled;
        },
        // N フレームに 1 回だけ描く（1 = 毎フレーム）。重いシーンの間引き用。
        "setRenderTargetEvery", [](Entity& e, double n) {
            if (!e.IsValid() || !e.HasComponent<CameraRenderTarget>() || !std::isfinite(n)) return;
            e.GetComponent<CameraRenderTarget>().everyNFrames =
                static_cast<u32>((std::min)(3600.0, (std::max)(1.0, n)));
        },
        // 出力先を外す（RT を解放する。材質の rt:<name> は黒になる）。
        "clearRenderTarget", [](Entity& e) {
            if (e.IsValid()) e.RemoveComponent<CameraRenderTarget>();
        },
        // 設定と実行状態を表で返す。無ければ nil。
        // { name=, width=, height=, enabled=, every=, rendered=（これまでに描いた回数）, ready=（RT が確保できている）}
        "getRenderTarget", [](Entity& e, sol::this_state ts) -> sol::object {
            sol::state_view lv(ts);
            if (!e.IsValid() || !e.HasComponent<CameraRenderTarget>()) return sol::make_object(lv, sol::lua_nil);
            const auto& rt = e.GetComponent<CameraRenderTarget>();
            sol::table t = lv.create_table();
            t["name"] = rt.name;
            t["width"] = rt.width;
            t["height"] = rt.height;
            t["enabled"] = rt.enabled;
            t["every"] = rt.everyNFrames;
            t["rendered"] = static_cast<double>(rt._renderedCount);
            t["ready"] = rt._ready;
            return sol::make_object(lv, t);
        }
    );

}

} // namespace dx12e
