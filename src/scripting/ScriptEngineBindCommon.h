#pragma once
// ScriptEngine.cpp と ScriptEngineBind*.cpp が共有する include と、バインド用の小さな補助(元は ScriptEngine.cpp の無名名前空間)。
// ScriptEngine.cpp(120 秒)を並列にコンパイルできるよう、RegisterBindings の本体をテーマ別の TU へ移したときに切り出した。中身は移しただけ(挙動は同じ)。
// 補助関数は TU ごとに使う物が違うので inline にしてある(未使用の無名名前空間関数の C4505 を避ける)。
#include "scripting/ScriptEngine.h"
#include "scripting/ScriptUdp.h"
#include "scripting/LuaBindingRegistry.h"   // post.* などの束縛（W05-15）

#include "ui/UISystem.h"   // input:isUiCapturing* が WantsMouse/WantsNav を読む
#include "core/Logger.h"
#include "core/vfs/Vfs.h"
#include "core/PathResolver.h"   // game.lua のチャンク名（プロジェクトルートからの相対パス）
#include "core/LoadProfile.h"    // シーン切替の計測: Lua の compile / スクリプト読み込み時間

#include <set>

#pragma warning(push)
#pragma warning(disable: 4100 4189 4244 4267 4996)
#define SOL_ALL_SAFETIES_ON 1
#include <sol/sol.hpp>
#pragma warning(pop)
static_assert(SOL_IS_ON(SOL_SAFE_FUNCTION_CALLS), "sol2 の安全チェックが ON であること（LuaBindingRegistry.h などが sol を先に読むと OFF になる）");

#include "scene/Scene.h"
#include "scene/Entity.h"
#include "ecs/components/AnimatorController.h"
#include "ecs/components/EditorMarkers.h"
#include "ecs/components/Lights.h"
#include "ecs/components/NameTag.h"
#include "ecs/components/Trigger.h"
#include <entt/entt.hpp>
#include "scripting/ScriptPayload.h"     // events:emit の Entity / 浅いテーブル（E-12）。sol の後
#include "scripting/ScriptEntityApi.h"   // entityById / getScript / send / 親子 / instantiate（sol の後）
#include "ecs/EditorFlags.h"   // EntityDisabled（無効なエンティティは OnUpdate を回さない）
#include "ui/UiRichText.h"   // isUiTypewriterDone: rich=true のタグ除去後文字数
#include "renderer/Mesh.h"
#include "renderer/TransitionPresets.h"   // transitionToScene がプリセット ID を受ける
#include "renderer/SpriteAnim.h"   // isSpriteAnimDone/isUiAnimDone: 連番の単発終了判定
#include "renderer/ParticleSystem.h"
#include "renderer/GpuParticleSystem.h"
#include "input/InputSystem.h"
#include "engine/input/ActionMap.h"
#include "hardware/HardwareSystem.h"   // Lua の hw.*
#include "renderer/Camera.h"
#include "audio/AudioSystem.h"
#include "scripting/ScriptAudioBindings.h"
#include "scripting/ScriptSaveBindings.h"
#include "scripting/ScriptBudget.h"    // Lua の実行時間の上限
#include "scripting/ScriptCallbacks.h" // OnFixedUpdate / OnLateUpdate / OnContact* を持つかのマスク
#include "scripting/ScriptProfile.h"   // スクリプト別の処理時間（E-08）
#include "scripting/ScriptErrorInfo.h" // エラー文から file / line / stack（E-10）
#include "scripting/ScriptSandbox.h"   // io 等を使えなくする + 代わりの fs.*
#include "scripting/ScriptRequire.h"   // require（E-06）。RequireHost の完全型が unique_ptr の破棄に要る
#include "scripting/ScriptCallStyle.h" // mod.f / mod:f の両対応（bind/CallStyle.cpp）
#include "core/AssetRelPath.h"     // AttachScriptToEntity のパス検査
#include "core/SequenceLuaApi.h"   // Lua の Sequence.*（シーケンサー S1b）
#include "core/save/SaveService.h"
#include "physics/PhysicsSystem.h"
#include "physics/ColliderShape.h"   // Trigger の内外判定（collider::TriggerBoxContains / TriggerSphereContains）
#include "ai/AiSystem.h"
#include "network/NetworkSystem.h"
#include "animation/Skeleton.h"
#include "animation/Animator.h"
#include "animation/AnimationClip.h"
#include "animation/SkinningBuffer.h"
#include "animation/NodeAnimationClip.h"
#include "animation/NodeAnimator.h"
#include "animation/NodeGraph.h"
#include "animation/AnimGraphRuntime.h"

#include <DirectXMath.h>
#include <algorithm>
#include <cctype>
#include <tuple>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace dx12e
{

#pragma warning(push)
#pragma warning(disable: 4505)   // TU ごとに使う補助が違う(未使用の無名名前空間関数)
namespace {

// 「いま走っている Lua の所有者」（ScriptEngine::m_currentOwner）を、スコープの間だけ差し替える（E-03）。
struct OwnerScope
{
    entt::entity& ref;
    entt::entity  prev;
    OwnerScope(entt::entity& r, entt::entity next) : ref(r), prev(r) { ref = next; }
    ~OwnerScope() { ref = prev; }
    OwnerScope(const OwnerScope&) = delete;
    OwnerScope& operator=(const OwnerScope&) = delete;
};

// ディスクのファイルを丸ごと読む（safe_script_file はチャンク名が絶対パスになるので、中身を読んで名前を付けて渡す）。
// 開けなければ false（呼び出し側は safe_script_file へ落として、標準のエラー文を出す）。
bool ReadWholeFile(const std::string& path, std::string& out)
{
    std::ifstream f(std::filesystem::path(path), std::ios::binary);
    if (!f) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
}

// game.lua のチャンク名（"@scripts/game.lua" / "@game.lua" 等）。絶対パスの先頭がプロジェクトのルート
// （PathResolver::BaseDir）なら外し、外せなければファイル名だけにする。PC のユーザー名などをエラー文へ出さない。
std::string GameScriptChunkName(const std::string& filePath)
{
    std::string p = filePath;
    for (char& c : p) if (c == '\\') c = '/';
    std::string base = PathResolver::BaseDir();
    for (char& c : base) if (c == '\\') c = '/';
    auto lower = [](std::string s) { for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c))); return s; };
    if (!base.empty() && p.size() > base.size() && lower(p.substr(0, base.size())) == lower(base))
        return "@" + p.substr(base.size());
    const std::size_t slash = p.find_last_of('/');
    return "@" + (slash == std::string::npos ? p : p.substr(slash + 1));
}

// AnimatorController の実行状態を取り出す（未ロード / 無効なら nullptr）。
// アニメ FSM の Lua API は全部これを通す。無ければ黙って no-op / 既定値を返すのが
// 既存の playAnim 等と揃った流儀（エラーは上げない）。
AnimGraphRuntimeState* AnimStateOf(Entity& e)
{
    if (!e.HasComponent<AnimatorController>()) return nullptr;
    AnimatorController& ctrl = e.GetComponent<AnimatorController>();
    if (!ctrl._state || !ctrl._state->valid) return nullptr;
    return ctrl._state.get();
}

// 名前からエンティティを引く（NameTag 一致。先頭一致を返す）。見つからなければ entt::null。
entt::entity FindEntityByName(entt::registry& reg, const std::string& name)
{
    if (name.empty()) return entt::null;
    auto view = reg.view<NameTag>();
    for (auto e : view)
        if (view.get<NameTag>(e).name == name) return e;
    return entt::null;
}

// Lua から来た値を XMFLOAT3 へ読む。Vec3 usertype でも {r,g,b} / {x=,y=,z=} テーブルでも可。
// 読めなかったら false（呼び出し側は「未指定」として無視する）。
bool ReadVec3(const sol::object& v, DirectX::XMFLOAT3& dst)
{
    if (v.is<DirectX::XMFLOAT3>()) { dst = v.as<DirectX::XMFLOAT3>(); return true; }
    if (!v.is<sol::table>()) return false;
    sol::table t = v.as<sol::table>();
    sol::optional<float> nx = t["x"], ny = t["y"], nz = t["z"];   // {x=,y=,z=} / Vec3 風
    sol::optional<float> i1 = t[1],   i2 = t[2],   i3 = t[3];     // {r,g,b} の配列書き
    dst.x = nx ? *nx : (i1 ? *i1 : dst.x);
    dst.y = ny ? *ny : (i2 ? *i2 : dst.y);
    dst.z = nz ? *nz : (i3 ? *i3 : dst.z);
    return true;
}

// ── ライトのプロキシ（Lua: entity:light() / entity:addLight(kind) / scene:sun()）──
// PointLight / DirectionalLight / SpotLight を 1 個の usertype にまとめる。
// 型ごとに 3 つ生やすと演出側（Tween / Flicker）が型分岐だらけになるので、
// 「持っている型に書く・無い項目は読むと既定値／書くと無視」の薄いプロキシへ寄せた。
// color / direction は必ず**値コピー**で返す。参照を返すと Lua が掴んだ「開始値」が
// 補間中に一緒に動いてしまい、Tween の from が壊れる。
struct LuaLight
{
    entt::registry* reg = nullptr;
    entt::entity    e   = entt::null;

    bool Valid() const { return reg != nullptr && reg->valid(e); }
    PointLight*       P() const { return Valid() ? reg->try_get<PointLight>(e) : nullptr; }
    DirectionalLight* D() const { return Valid() ? reg->try_get<DirectionalLight>(e) : nullptr; }
    SpotLight*        S() const { return Valid() ? reg->try_get<SpotLight>(e) : nullptr; }
    bool Any() const { return P() != nullptr || D() != nullptr || S() != nullptr; }
};

std::string LightTypeName(const LuaLight& l)
{
    if (l.P()) return "point";
    if (l.D()) return "directional";
    if (l.S()) return "spot";
    return "none";
}

float LightGetIntensity(const LuaLight& l)
{
    if (auto* p = l.P()) return p->intensity;
    if (auto* d = l.D()) return d->intensity;
    if (auto* s = l.S()) return s->intensity;
    return 0.0f;
}
void LightSetIntensity(LuaLight& l, float v)
{
    if (auto* p = l.P()) p->intensity = v;
    if (auto* d = l.D()) d->intensity = v;
    if (auto* s = l.S()) s->intensity = v;
}

DirectX::XMFLOAT3 LightGetColor(const LuaLight& l)
{
    if (auto* p = l.P()) return p->color;
    if (auto* d = l.D()) return d->color;
    if (auto* s = l.S()) return s->color;
    return DirectX::XMFLOAT3{0.0f, 0.0f, 0.0f};
}
void LightSetColor(LuaLight& l, const sol::object& v)
{
    DirectX::XMFLOAT3 c = LightGetColor(l);
    if (!ReadVec3(v, c)) return;
    if (auto* p = l.P()) p->color = c;
    if (auto* d = l.D()) d->color = c;
    if (auto* s = l.S()) s->color = c;
}

DirectX::XMFLOAT3 LightGetDirection(const LuaLight& l)
{
    if (auto* d = l.D()) return d->direction;
    if (auto* s = l.S()) return s->direction;
    return DirectX::XMFLOAT3{0.0f, -1.0f, 0.0f};   // PointLight は無指向
}
void LightSetDirection(LuaLight& l, const sol::object& v)
{
    DirectX::XMFLOAT3 dir = LightGetDirection(l);
    if (!ReadVec3(v, dir)) return;
    // 正規化しておく（Lua 側で任意ベクトルを投げても破綻しないように）
    const float len = std::sqrt(dir.x * dir.x + dir.y * dir.y + dir.z * dir.z);
    if (len > 1e-6f) { dir.x /= len; dir.y /= len; dir.z /= len; }
    if (auto* d = l.D()) d->direction = dir;
    if (auto* s = l.S()) s->direction = dir;
}

float LightGetRange(const LuaLight& l)
{
    if (auto* p = l.P()) return p->range;
    if (auto* s = l.S()) return s->range;
    return 0.0f;   // DirectionalLight は無限遠
}
void LightSetRange(LuaLight& l, float v)
{
    if (auto* p = l.P()) p->range = v;
    if (auto* s = l.S()) s->range = v;
}

// ── 型固有（持っていない型では読むと既定値・書くと無視）──
float LightGetAmbient(const LuaLight& l) { auto* d = l.D(); return d ? d->ambient : 0.0f; }
void  LightSetAmbient(LuaLight& l, float v) { if (auto* d = l.D()) d->ambient = v; }

float LightGetInner(const LuaLight& l) { auto* s = l.S(); return s ? s->innerConeDeg : 0.0f; }
void  LightSetInner(LuaLight& l, float v) { if (auto* s = l.S()) s->innerConeDeg = v; }
float LightGetOuter(const LuaLight& l) { auto* s = l.S(); return s ? s->outerConeDeg : 0.0f; }
void  LightSetOuter(LuaLight& l, float v) { if (auto* s = l.S()) s->outerConeDeg = v; }

bool LightGetShadows(const LuaLight& l)
{
    if (auto* p = l.P()) return p->castShadows;
    if (auto* s = l.S()) return s->castShadows;
    return l.D() != nullptr;   // 平行光源は CSM が常時担当
}
void LightSetShadows(LuaLight& l, bool v)
{
    if (auto* p = l.P()) p->castShadows = v;
    if (auto* s = l.S()) s->castShadows = v;
}

} // namespace
#pragma warning(pop)

} // namespace dx12e
