#pragma once

#include "renderer/SplitScreenLayout.h"   // 画面分割の要求（軽量ヘッダ）
#include <chrono>
#include <string>
#include <memory>
#include <functional>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "core/Types.h"
#include "core/loading/LoadingConfig.h"   // OptionMap（loadScene 等の第 2 引数 = ロード演出の上書き。標準ライブラリだけに依存）
#include "scripting/ScriptConfig.h"   // scripting.json（hotReload / modulePaths）
#include "ecs/components/Brain.h"
#include "ecs/components/LuaScript.h"
#include "ecs/components/NameTag.h"
#include "ecs/components/Transform.h"
#include "ecs/components/Trigger.h"
#include <entt/entt.hpp>
#include "scene/ShaderParamTween.h"   // Trigger の SetShaderParam / AnimShaderParam
#include "engine/core/EventBus.h"   // C++ 汎用イベントバス（events バインドの実体）

// sol2 forward declaration
struct lua_State;
namespace sol { class state; }

namespace dx12e
{
namespace luasandbox { struct MemoryLimit; class RequireHost; }
struct ScriptVfxApi;      // scripting/ScriptVfxApi.h（fx:spawn の Lua 向け実装）
struct ScriptEntityApi;   // scripting/ScriptEntityApi.h（entityById / getScript / send / 親子 / instantiate の Lua 向け実装）

class ScriptUdpSocket;   // scripting/ScriptUdp.h（net.udpOpen）

class Scene;
class DebugDrawQueue;   // core/DebugDrawQueue.h（D5: Lua debug.*）
class InputSystem;
class Camera;
class AudioSystem;
class PhysicsSystem;
class ParticleSystem;
class GpuParticleSystem;
class NetworkSystem;
class UISystem;
class ActionMap;
namespace ai { class AiSystem; }
namespace hw { class HardwareSystem; }   // hardware/HardwareSystem.h（Lua の hw.*）
class ISequenceLuaApi;   // core/SequenceLuaApi.h（Lua の Sequence.* の窓口。シーケンサーのホストが実装する）

// スクリプトコンポーネントのプロパティ宣言（.lua の properties から解析）。
// 型 / 既定値 / 範囲 / 表示名を持ち、Inspector の自動 UI 生成と Play 時の注入に使う。
struct ScriptPropDef
{
    std::string    name;
    ScriptPropType type = ScriptPropType::Float;
    ScriptProp     def;                 // 既定値
    bool           hasRange = false;
    float          minVal   = 0.0f;
    float          maxVal   = 0.0f;
    std::string    label;               // 表示名（省略時は name）
};

// 同じエラーのログの間引き（同じ文言は sec 秒に 1 回まで）。ShouldLog が true のときだけ出す。
struct LogThrottle
{
    std::string key;
    std::chrono::steady_clock::time_point at{};
    int suppressed = 0;          // 前回出してから省いた回数
    int pendingSuppressed = 0;   // 直前に出したログへ添える「N 回省略」（ThrottleSuffix が取り出す）
};
bool ShouldLog(LogThrottle& t, const std::string& key, double sec);
std::string ThrottleSuffix(LogThrottle& t);   // 直前の ShouldLog(true) が省いた回数（0 なら空）

class ScriptEngine
{
public:
    ScriptEngine();
    ~ScriptEngine();

    ScriptEngine(const ScriptEngine&) = delete;
    ScriptEngine& operator=(const ScriptEngine&) = delete;

    void Initialize(Scene* scene, InputSystem* input, Camera* camera,
                    AudioSystem* audio, PhysicsSystem* physics,
                    const std::string& assetsDir);

    // プロジェクト切替時に assets ベースを再設定（スクリプトの相対パス解決用）。
    // 同じ相対パスが別ファイルを指す可能性があるためスキーマキャッシュも破棄する。
    void SetAssetsDir(const std::string& assetsDir)
    {
        m_assetsDir = assetsDir;
        m_propSchemaCache.clear();
        ReloadScriptingConfig();   // プロジェクトが変わったので assets/scripting.json も読み直す
    }

    // パーティクルシステムを Lua fx API へ公開（Application が一度だけ注入）。
    // ポインタはメンバに保持され、Initialize 再実行（シーン切替）後の fx バインドも参照する。
    void SetParticleSystem(ParticleSystem* p) { m_particleSystem = p; }
    void SetGpuParticleSystem(GpuParticleSystem* p) { m_gpuParticleSystem = p; }

    // マルチプレイシステムを Lua net API へ公開（Application が一度だけ注入。null 許容）。
    void SetNetworkSystem(NetworkSystem* n) { m_network = n; }
    // ゲーム UI が入力を食ったかを Lua から読めるようにするためだけに保持する。null 許容。
    void SetUiSystem(UISystem* u) { m_uiSystem = u; }

    // ゲーム AI（群衆 / Brain）。Application が所有し、ここは借りるだけ（null 許容）。
    // nav.agent* / ai.* / brain の Lua API がこれを叩く。Play 開始・停止で中身を Clear する。
    // ★Brain の行動（Lua 関数）を呼ぶ差し込み口も AiSystem へ渡す（実体は ScriptEngineAi.cpp）
    void SetAiSystem(ai::AiSystem* a);
    ai::AiSystem* GetAiSystem() const { return m_aiSystem; }
    // Lua に渡している時間の倍率（time.setScale）。AI もスクリプトと同じ時間で動かすために読む
    f32 GetTimeScale() const { return m_timeScale; }
    // タイムスケールを C++ から書く（シーケンサーの timeScale トラック用。Lua の time.setScale と同じ効果）。0 未満は 0。
    void SetTimeScale(f32 s) { m_timeScale = (s < 0.0f) ? 0.0f : s; }
    // D5: エディタの時間倍率（GameClock の倍率。Lua の time.scale として読める。time.setScale とは別で、dt には Application 側で掛け済み）
    void SetClockTimeScale(f32 s) { m_clockTimeScale = s; }

    // シーケンサー（.dxseq）の再生窓口を Lua の Sequence.* へ注入する（Application が一度だけ注入。null 許容）。
    void SetSequenceApi(ISequenceLuaApi* a) { m_sequenceApi = a; }
    // D5: Lua の debug.line / sphere / box / arrow / text / text2d の出力先（無効なら何もしない）。
    void SetDebugDraw(DebugDrawQueue* q) { m_debugDraw = q; }
    // D5 ウォッチ: Play 中の LuaScript の self.<prop> の今の値（数値 / bool。bool は 0/1）。
    // 読めない（スクリプトが無い・未起動・数値でない）ときは false。Lua は走らせない（テーブルの raw 読みだけ）。
    bool ReadScriptSelfNumber(entt::registry& reg, entt::entity e, const std::string& prop, double& out);

    // グローバル関数（"fn" または入れ子 "Mod.fn"）を呼ぶ。シーケンサーのイベント kind:"lua" 用。
    // 引数は number / bool / string。失敗（関数が無い・Lua の実行時エラー）は false で err に理由。
    bool CallGlobalFunction(const std::string& fn, const std::vector<EngineEvent::Value>& args, std::string& err);

    // EventBus 注入（WireScriptCallbacks から Application が呼ぶ）。
    // events:on/emit/clear バインドはこのポインタを実行時に参照する（null 許容）。
    void SetEventBus(EventBus* bus) { m_eventBus = bus; }

    // assets 相対パスを絶対パスへ。既に絶対(ドライブレター or 先頭 /)ならそのまま返す。
    // ★Lua から渡るパスの規約を audio/texture 系と揃えるためのもの。
    std::string ResolveAssetPath(const std::string& path) const;

    void LoadScript(const std::string& filePath);
    void LoadScriptFromString(const std::string& code, const std::string& chunkName);

    // 画面サイズを Lua グローバル SCREEN_W / SCREEN_H に公開（UI レイアウト用）
    void SetScreenSize(int w, int h);

    // ゲームライフサイクル
    void CallOnStart();
    void CallOnUpdate(f32 dt);

    // ── ゲーム状態の永続化とライフサイクル（ScriptGameState.cpp。docs/SCRIPTING.md「game.state」）──
    // OnFixedUpdate(dt): 物理の固定ステップごと・Jolt を進める直前（PhysicsSystem のコールバックから）。
    // game.lua は OnFixedUpdate(dt)、コンポーネントは OnFixedUpdate(self, dt)。持っているスクリプトだけ呼ぶ。
    void CallFixedUpdate(f32 dt);
    // OnLateUpdate(dt): 全エンティティの OnUpdate（と Trigger の前）の後。形は OnUpdate と同じ。
    void CallLateUpdate(f32 dt);
    // 物理が溜めた接触（非トリガー同士）を OnContactEnter / Stay / Exit(self, other, contact) へ配る。
    // UpdateAttachedScripts の頭で自動に呼ぶ（キューにためてメインスレッドで配る）。
    void DispatchContacts();
    // 1 件の接触を self のコンポーネントへ配る（kind: 0=Enter 1=Stay 2=Exit。normal は other → self の向き）。テスト用に公開。
    void DeliverContact(int kind, entt::entity self, entt::entity other,
                        const DirectX::XMFLOAT3& point, const DirectX::XMFLOAT3& normal, f32 impulse);
    // game.state（シーンを切り替えても残る Lua テーブル）。保存先のフォルダ（UTF-8）を返す関数を Application が渡す。
    using GameStateDirCb = std::function<std::string()>;
    void SetGameStateDir(GameStateDirCb cb) { m_gameStateDirCb = std::move(cb); }
    // game.state を JSON（luajson 形式）で取り出す。入れられない値があれば false と名指しのエラー。
    bool GameStateJsonText(std::string& out, std::string& err);
    // game.state を丸ごと差し替える（MCP の game_state set）。object 以外・壊れた JSON は false。
    bool SetGameStateJsonText(const std::string& text, std::string& err);
    std::vector<std::string> ListGameStateSlots();
    // game.state を空にする（Play の開始・Stop で呼ぶ）。
    void ClearGameState();

    // エンティティアタッチ版 API
    void AttachScriptToEntity(entt::entity e, const std::string& scriptPath);
    void DetachScriptFromEntity(entt::entity e);

    // スクリプトが公開するプロパティ宣言を取得（.lua の `properties = {...}` を解析）。
    // 結果は scriptPath ごとにキャッシュ。Inspector が自動 UI 生成に使う。
    // 宣言が無い / 解析失敗時は空配列を返す（プロパティ無しコンポーネントとして扱う）。
    const std::vector<ScriptPropDef>& GetPropertySchema(const std::string& scriptPath);
    // ファイルを編集した後などにスキーマ再解析を促す（次回 GetPropertySchema で解析しなおす）。
    void InvalidatePropertySchema(const std::string& scriptPath);
    // Play 開始の順序: Initialize → WireScriptCallbacks → BeginPlay → LoadGameScript(OnStart) → OnPlayStart。
    // BeginPlay は前の Play の持ち越し（time / task / Tween / EventBus / AI / timeScale）を消す。
    // game.lua の OnStart で張ったものを OnPlayStart が消さないよう、OnStart より前に呼ぶ。
    void BeginPlay();
    void OnPlayStart();                   // 全 LuaScript 初期化 + OnStart
    // saveNum/loadNum のストア。シーンをまたぐ受け渡しが目的なので Shutdown では消さず、
    // 「Play を押し直したら初期状態」にするために Play 開始時だけ Application が消す。
    void ClearBlackboard();
    void OnPlayStop();                    // 全 env 破棄、started リセット
    // 全コンポーネントの OnDestroy(self)（1 つの時間予算の中で）→ 所有物の解除 → env / self の破棄。
    // OnPlayStop と、ランタイムのシーン切替（シーンを Clear する前。Clear の最中に Lua を走らせない）が使う。
    void DestroyAllScripts();
    // 「いま走っている Lua の所有者」（テスト用の覗き窓。Lua を呼んでいない間は常に entt::null のはず）
    entt::entity DebugCurrentOwner() const { return m_currentOwner; }
    void UpdateAttachedScripts(f32 dt);   // 毎フレーム OnUpdate
    void UpdateTriggers(f32 dt);          // 毎フレーム Trigger（イベント）評価（Play 中）
    // Inspector Reload ボタン用。旧 self の所有物（購読・タイマー・タスク）を解除し、OnDestroy(self) があれば先に呼ぶ。
    void ReloadScript(entt::entity e);

    // ── 状態を保つホットリロード（E-04）と require（E-06）──────────────────────────
    // assets/scripting.json の hotReload。"preserve" のとき ReloadChangedScripts は ReloadScriptPreserving を使う。
    // 設定が無い（既存プロジェクト）= Restart（従来どおり self ごと捨てて OnStart からやり直す）。
    enum class HotReloadMode { Restart, Preserve };
    HotReloadMode GetHotReloadMode() const { return m_scriptCfg.hotReloadPreserve ? HotReloadMode::Preserve : HotReloadMode::Restart; }
    // テスト・MCP 用の上書き（次の ReloadScriptingConfig / Initialize までの間だけ有効）
    void SetHotReloadMode(HotReloadMode m) { m_scriptCfg.hotReloadPreserve = (m == HotReloadMode::Preserve); }
    // assets/scripting.json を読み直す（Initialize と SetAssetsDir が呼ぶ）。無ければ既定（Restart・追加の探索先なし）。
    void ReloadScriptingConfig();
    const ScriptingConfig& GetScriptingConfig() const { return m_scriptCfg; }
    // e の LuaScript を「self を残したまま」新しいファイルの内容へ差し替える。
    //   - 新しい環境で .lua を再実行 → 構文 / 実行時エラーなら何も変えず（旧版が動き続ける）エラーを記録して true
    //   - 成功: self をそのまま新しい環境へ付け替え、宣言プロパティを差分注入（追加は既定値・削除は除去・型が変われば既定値）、
    //     OnStart は呼ばず、あれば OnReload(self) を呼ぶ。購読・タイマー・タスクの扱いは docs/SCRIPTING.md「ホットリロード」。
    // 戻り値: false = preserve できない状態（まだ初期化前・loadError・無効など）。呼び出し側は ReloadScript（作り直し）へ落とす。
    bool ReloadScriptPreserving(entt::entity e);
    // 直近の preserve リロードの失敗（構文 / 実行時エラー）。成功するまで残る。無ければ空。
    const std::string& GetReloadError(const std::string& scriptPath) const;
    // require で読み込み済みのモジュール（assets 相対）。テスト・診断用。
    std::vector<std::string> LoadedModules() const;

    // ── Lua の scene:instantiate（E-17）──
    // プレハブの生成はモデルの読み込みに現在フレームの cmdList が要るので、Lua からはキューに積むだけ。
    // Application がフレーム境界（m_scene->Initialize で cmdList を渡した後）で呼び、積まれた分を実体化してコールバックを呼ぶ。
    // ヘッドレステストでは Step の後に直接呼ぶ。戻り値: 実体化した数。
    int ProcessPendingInstantiates();
    bool HasPendingInstantiates() const;
    // entity:send のメッセージ配信（UpdateAttachedScripts の最後と OnPlayStart の最後に自動で呼ぶ。テスト用に公開）
    void FlushMessages();

    // 監視中の .lua が書き換わっていたら、それを使う全エンティティを作り直す。
    // Application が 0.5 秒ごとに呼ぶ。Play を止めずにスクリプトを差し替えるための入口。
    // 戻り値: 作り直したエンティティ数（0 なら変更なし）。
    int ReloadChangedScripts();

    // ファイルが書き換わっていなくても作り直す（強制リロード）。
    // 実行時エラーで死んだスクリプトを Play を止めずに復帰させる入口。
    // onlyPath が空でなければ、その scriptPath を使うものだけが対象。
    // 戻り値: 作り直したエンティティ数。
    int ReloadAllScripts(const std::string& onlyPath = {});

    // いま loadError が立っている LuaScript を全部集める（MCP の一括エラー取得用）。
    // ログを漁らずに「どのスクリプトが死んでいるか」を 1 回で答えるためのもの。
    struct ScriptError
    {
        u32         entity;
        std::string name;         // NameTag（無ければ空）
        std::string scriptPath;
        std::string message;      // errorMessage（sol2 の traceback 込み）
        // E-10: message から取り出した位置と traceback（scripterr::Parse）。位置が取れなければ file は空・line は 0
        std::string file;         // "components/Door.lua"（assets 相対 / game.lua はプロジェクト相対）
        int         line = 0;
        std::vector<std::string> stack;   // traceback の各行
        // true = 状態を保つホットリロードの失敗（旧版が動き続けている。loadError ではない）
        bool reloadFailed = false;
    };
    std::vector<ScriptError> CollectScriptErrors();

    // タスク・タイマー・イベントハンドラの中で起きたエラー（コンポーネント自体は止まらないので loadError にならない）。
    // 直近 kMaxAsyncErrors 件を持つ。Play 開始（BeginPlay）で空にする。MCP の get_script_errors が asyncErrors として返す。
    struct AsyncError
    {
        std::string   kind;        // "task" / "timer" / "event"
        std::string   script;      // 所有者のスクリプト（所有者なし = game.lua 由来は空）
        std::uint32_t entity = 0;  // 所有者のエンティティ（無ければ 0）
        std::string   message;     // traceback 込み
    };
    static constexpr std::size_t kMaxAsyncErrors = 20;
    const std::vector<AsyncError>& AsyncErrors() const { return m_asyncErrors; }

    // game.lua の OnUpdate がエラーで止められているか（毎フレーム同じエラーを吐かないため 1 回目で止める。
    // game.lua を保存し直すと Shutdown→Initialize→再読込で復帰する）。止めた理由は GetLastError()。
    bool IsGlobalUpdateStopped() const { return m_globalUpdateStopped; }
    // 止めた理由（止めていなければ空）。GetLastError() は他のエラーで上書きされるので、game.lua の分はこちらを使う。
    const std::string& GlobalUpdateError() const { return m_globalError; }
    // game.lua から来たエラー（読み込み / OnStart / OnUpdate）。無ければ空。コンポーネントのエラーでは上書きされない（MCP の globalError 用）。
    const std::string& GlobalError() const { return m_globalError; }

    // エラーを抱えたコンポーネント Lua が 1 つでもあるか。
    // CollectScriptErrors と違い確保をしないので、毎フレーム描くツールバーから呼んでよい。
    bool HasScriptErrors() const;

    // Lua をコンパイルのみして構文を検証(実行しない・副作用なし)。OK なら true。
    // 失敗時 err にエラー文を入れる。MCP の create で書き込み前チェックに使う。
    bool CheckLuaSyntax(const std::string& code, std::string& err);

    // 任意 Lua コードをその場実行する(MCP eval / デバッグ用)。globals フォールバック環境で
    // 実行するため scene/physics/camera/audio 等の既存グローバルバインディングがそのまま使える
    // (例: `local e = scene:findEntity("Player"); e.transform.position.y = 5`)。
    // 戻り値: 実行成功なら true。code が値を return していれば resultStr に tostring() 文字列。
    // 失敗時は false を返し err にエラー文を入れる(resultStr は空のまま)。
    bool EvalLua(const std::string& code, std::string& resultStr, std::string& err);

    // Lua 入力行の末尾トークンに対する補完候補を返す(コンソールの予測変換用)。
    // グローバル/テーブルは実際の lua state から動的列挙、usertype(scene: 等)は
    // メタテーブルのメソッド名を列挙する。候補はソート済み・重複なし。
    std::vector<std::string> GetCompletions(const std::string& line);

    void Shutdown();

    // Lua のメモリの上限（MB。既定 512）。次の Initialize（Play 開始・シーン切替で作り直される）から効く。
    // 環境変数 DX12_LUA_MEMORY_MB（16〜65536）があればそちらが優先。
    void SetLuaMemoryLimitMB(std::size_t mb) { if (mb >= 16) m_luaMemoryLimitMB = mb; }

    const std::string& GetLastError() const { return m_lastError; }
    void ClearError() { m_lastError.clear(); }

    // ゲーム制御コールバック（Application が注入）。Lua の loadScene/nextScene/quit から呼ばれる。
    using LoadSceneCb = std::function<void(const std::string&)>;
    using VoidCb      = std::function<void()>;
    // ゲーム内 UI 描画コマンド（WP7）: type/x/y/w/h/size/text/r/g/b/a。戻り値はボタン押下判定に使う id。
    using UiTextCb   = std::function<void(float x, float y, const std::string& text, float size, float r, float g, float b, float a)>;
    using UiButtonCb = std::function<bool(float x, float y, float w, float h, const std::string& label)>;
    using UiImageCb  = std::function<void(float x, float y, float w, float h, const std::string& path)>;
    using UiRectCb   = std::function<void(float x, float y, float w, float h, float r, float g, float b, float a, float rounding)>;

    using TransitionCb = std::function<void(const std::string& rel, int type, float dur)>;
    // ゲーム内 UI のフォーカスナビへ初期フォーカスを与える（Lua: setUiFocus(entity)）。id=entt id。
    using UiFocusCb = std::function<void(std::uint32_t id)>;

    // 非同期シーン先読み（Lua: preloadSceneAsync / scenePreloadProgress / scenePreloadCurrent）。
    // 同期版 preloadScene と違い、Application 側が毎フレーム数 ms ずつしか読まない。
    // 進み具合を Lua から引けるので、ゲーム側のロード画面を実測で動かせる。
    struct ScenePreloadCallbacks
    {
        std::function<void(const std::string&)> begin;      // 先読み開始（フレーム境界まで遅延）
        std::function<float()>                  progress;   // 0..1（未要求/完了は 1）
        std::function<std::string()>            current;    // いま読んでいるファイル（無ければ ""）
        std::function<bool(const std::string&)> isPreloaded;// 先読みが済んだシーンか（Lua: isScenePreloaded）
        std::function<void()>                   cancel;     // 先読みを取り消す（Lua: cancelScenePreload）
    };

    void SetLoadSceneCallback(LoadSceneCb cb) { m_loadSceneCb = std::move(cb); }
    void SetPreloadSceneCallback(LoadSceneCb cb) { m_preloadSceneCb = std::move(cb); }
    void SetScenePreloadCallbacks(ScenePreloadCallbacks cb) { m_scenePreloadCb = std::move(cb); }
    void SetNextSceneCallback(VoidCb cb)      { m_nextSceneCb = std::move(cb); }
    void SetQuitCallback(VoidCb cb)           { m_quitCb = std::move(cb); }
    void SetTransitionCallback(TransitionCb cb) { m_transitionCb = std::move(cb); }
    // loadScene / fadeToScene / sceneTransition / transitionToScene の「オプションの表」（ロード演出の上書き）。
    // 表が渡されたとき、本体のコールバック（LoadSceneCb / TransitionCb）より【前に】1 回呼ぶ。次のロード 1 回だけ有効。
    using LoadOptionsCb = std::function<void(const std::string& rel, const loading::OptionMap& opts)>;
    void SetLoadOptionsCallback(LoadOptionsCb cb) { m_loadOptionsCb = std::move(cb); }
    void SetUiCallbacks(UiTextCb t, UiButtonCb b, UiImageCb i)
    { m_uiTextCb = std::move(t); m_uiButtonCb = std::move(b); m_uiImageCb = std::move(i); }
    void SetUiRectCallback(UiRectCb r) { m_uiRectCb = std::move(r); }
    void SetUiFocusCallback(UiFocusCb cb) { m_uiFocusCb = std::move(cb); }

    // ── アクションマップ（キーリバインドの土台）──
    // Application が所有する。Play/Stop で lua state は作り直されるが、
    // キー割り当ては「設定」なのでアプリ寿命で持つ必要がある（ここで借りるだけ）。
    // null 許容（未設定なら Lua の actions.* は何もしない）。
    void SetActionMap(ActionMap* am) { m_actionMap = am; }
    // actions.save() から呼ばれる。バインドの永続化は Application 側の仕事。
    void SetActionSaveCallback(VoidCb cb) { m_actionSaveCb = std::move(cb); }
    // actions.saveUserBindings() から呼ばれる（%APPDATA% 側のユーザー上書きの保存）。
    void SetActionSaveUserCallback(VoidCb cb) { m_actionSaveUserCb = std::move(cb); }

    // ── 物理ハードウェア（Arduino / ESP32。docs/HARDWARE.md）──
    // Application が所有する。null 許容（未設定なら hw.device は「未接続のデバイス」を返す）。
    // 同時に hardware.json の actions 割当（チャンネル → アクション名）の擬似キー表を取り直す。
    // 設定を作り直したら（Application::ApplyHardwareActionBindings が）もう一度呼ぶ。
    void SetHardware(hw::HardwareSystem* hardware);

    // 映像設定（Application が注入）。Lua の display.* から呼ばれる（'.' 呼び、time と同様）。
    struct DisplayCallbacks
    {
        std::function<void(bool)>                        setVsync;
        std::function<bool()>                            getVsync;
        std::function<void(int)>                         setFpsLimit;      // 0=無制限
        std::function<int()>                             getFpsLimit;
        std::function<void(const std::string&)>          setWindowMode;    // "windowed"|"borderless"|"fullscreen"
        std::function<std::string()>                     getWindowMode;
        std::function<void(int, int)>                    setResolution;
        std::function<void(int&, int&)>                  getResolution;
        std::function<std::vector<std::pair<int, int>>()> getResolutions;
        std::function<void(float)>                       setRenderScale;   // 0.25..1.0。settings.json へは保存しない（ゲーム側が画面ごとに切り替える用）
        std::function<float()>                           getRenderScale;
    };
    void SetDisplayCallbacks(DisplayCallbacks cb) { m_displayCb = std::move(cb); }

    // 画面分割（Lua: scene:setSplitScreen / setSplitView / getSplitScreen / getViewSize / getSplitRect）。
    // req は Application が持つ要求（借りるだけ。Play 停止・シーン切替で Reset する）。
    // viewRect はゲーム矩形（GetDisplayViewport）を返す。軽いので毎フレーム呼んでよい。
    using ViewRectCb = std::function<void(unsigned& x, unsigned& y, unsigned& w, unsigned& h)>;
    void SetSplitScreen(SplitScreenRequest* req, ViewRectCb viewRect)
    { m_splitReq = req; m_viewRectCb = std::move(viewRect); }

    // ディスク永続の数値ストア（settings.json）。Lua: savePersist(key,v) / loadPersist(key,def)。
    using PersistSaveCb = std::function<void(const std::string&, double)>;
    using PersistLoadCb = std::function<double(const std::string&, double)>;
    void SetPersistCallbacks(PersistSaveCb s, PersistLoadCb l)
    { m_persistSaveCb = std::move(s); m_persistLoadCb = std::move(l); }

private:
    // ── game.state / ライフサイクル（ScriptGameState.cpp）──
    void RegisterGameStateBindings();   // Lua の game テーブル（state / saveState / loadState / hasState / deleteState）
    bool CaptureGameState(std::string& err);   // Lua の game.state → m_gameStateText（入れられない値は名指しで失敗）
    std::string GameStateDirPath() const;
    void NoteCallbackMask(std::uint8_t mask);   // 任意コールバックを持つスクリプトが出たことを覚える（物理の接触キューを開ける）
    void CallComponentCallback(std::uint8_t bit, const char* fname, f32 dt);
    std::string  m_gameStateText;   // game.state の JSON。Lua の state を作り直しても（シーン切替）ここから戻す
    GameStateDirCb m_gameStateDirCb;
    bool m_cbAnyFixed = false;      // OnFixedUpdate / OnLateUpdate を持つコンポーネントが 1 つでもある（無ければ巡回しない）
    bool m_cbAnyLate  = false;
    bool m_cbAnyStay  = false;

    void RegisterBindings();
    // RegisterBindings の本体(並列コンパイルのため ScriptEngineBind*.cpp へ分けた。呼ぶ順序は元のまま)
    void RegisterBindingsCore();    // Vec3 / Transform / Light / Entity
    void RegisterBindingsScene();   // Scene
    void RegisterBindingsGame();    // Input / Camera / 定数 / ゲーム制御 / ゲーム内 UI
    void RegisterBindingsFx();      // fx / time / Sequence / post / shader
    void RegisterBindingsDebugDraw();   // D5: debug.line / sphere / box / arrow / text / text2d（ScriptEngineBindDebugDraw.cpp）
    // fs.* の読み取り用: assets 相対の rel が、シンボリックリンク等で assets の外へ出ないか
    //（配布ゲームは pak の中なので常に true）。
    bool AssetPathStaysInside(const std::string& rel) const;
    // assets のルート（末尾 '/' つきとは限らない）。vfs（PathResolver::AssetsDir）と同じ場所を指す。未設定なら m_assetsDir。
    // ReadAsset / Exists / AssetPathStaysInside / 更新検知の stat を全部これに揃える（別の場所を見て食い違わない）
    std::string AssetsRoot() const;
    // 更新検知（デバウンスつき）。baseline と比べて mtime が違うものが、続けて 2 回のポーリングで mtime・サイズとも同じなら true。
    // 0 バイト / stat できないものは「読めない」として false（旧版のまま）。初見は基準を作るだけ。
    struct FileStamp { int64_t mtime = 0; int64_t size = 0; bool operator==(const FileStamp& o) const { return mtime == o.mtime && size == o.size; } };
    bool PollFileChange(std::unordered_map<std::string, int64_t>& baseline, std::unordered_map<std::string, FileStamp>& pending,
                        const std::string& key, const std::string& rel);
    void RegisterHardwareBindings();   // hw グローバル（hw.device / hw.list）
    // actions の述語: 実キーは InputSystem、擬似キー（kHwKeyBase 以上）はハードウェアへ回す
    bool ActionKeyDown(int key) const;
    bool ActionKeyPressed(int key) const;
    float ActionAxis(int axis) const;       // パッドの軸の現在値（inputbind::PadAxis）
    float ActionAxisPrev(int axis) const;   // 1 フレーム前
    // 毎フレーム（CallOnUpdate の頭）: マウスボタンの前フレーム値を更新し、最後に使ったデバイスが変わっていれば通知する
    void PollActionInput();
    bool m_deviceChangedThisFrame = false;
    bool m_mouseDownNow[3]  = {};   // 左 / 右 / 中
    bool m_mouseDownPrev[3] = {};
    // 高レベルヘルパー(actor/keyDown/cameraFollow 等)をグローバルへ定義する
    // Lua prelude を実行する。全アタッチスクリプトから参照可能になる。
    void LoadPrelude();
    void RegisterPhysicsBindings();
    // events グローバルを C++ EventBus への薄いバインドとして登録する。
    void RegisterEventsBinding();
    // net グローバルを NetworkSystem への薄いバインドとして登録する。
    void RegisterNetworkBindings();
    // nav グローバル（ナビメッシュの経路探索）を登録する。
    void RegisterNavBindings();
    // ai グローバルと Brain のハンドル（AiBrain）を登録する（ScriptEngineAi.cpp）。
    void RegisterAiBindings();
    // Brain の行動（enter/update/exit）を呼ぶ。戻り値: 0=続ける / 1=done / -1=エラー / -2=関数なし
    int  InvokeAiAction(entt::entity e, int actionIndex, int phase, float dt);
    // Brain の Lua 関数の置き場を捨てる（lua_State を壊す前に必ず呼ぶ）
    void ClearAiLua();
    // .lua の properties テーブルを解析して out へ詰める（失敗時は out 空のまま）。
    void ParsePropertySchema(const std::string& scriptPath, std::vector<ScriptPropDef>& out);

    // ── 所有者つき購読・タイマー・タスク（E-03）──
    // コンポーネントの Lua（OnStart / OnUpdate / その中で張った events:on・time.after・task.spawn の
    // コールバック）が走っている間、m_currentOwner がそのエンティティを指す。events:on / time.after /
    // time.every / task.spawn はこれを「所有者」として記録し、LuaScript の削除・リロード・Play 停止で自動解除する。
    // game.lua（所有者なし）と opts.global=true は従来どおり解除されない。
    // 購読 id は ECS（LuaScript）ではなくここで持つ（シーン保存・lua_State の破棄順に触れないため）。
    entt::entity m_currentOwner = entt::null;
    bool         m_ownerUsed    = false;   // 所有者つきの何かを作った（Lua 側の解除を呼ぶ必要がある）。BeginPlay で戻す
    // 所有者(entt の整数) → EventBus の購読 id。env は購読を張ったときの LuaScript::env（Play 中の Undo 等で
    // LuaScript が丸ごと差し替わったとき、旧 env の購読を見分けて解除するため。null = まだ env が確定していない）。
    struct OwnedSubs
    {
        const void*                env = nullptr;
        std::vector<std::uint32_t> ids;
    };
    std::unordered_map<std::uint32_t, OwnedSubs> m_ownedSubs;
    std::vector<entt::entity> m_destroyStack;   // OnDestroy の再入防止（OnDestroy の中で自分を scene:remove しても 1 回だけ）
    entt::registry* m_connectedReg   = nullptr;   // on_destroy / on_update<LuaScript> を接続した registry
    Scene*          m_connectedScene = nullptr;   // OnBeforeRemove フックを張った Scene
    void ConnectRegistrySignals();
    void DisconnectRegistrySignals();
    // on_destroy<LuaScript>: 所有物の解除だけ。★ユーザーの Lua（OnDestroy）はここでは走らせない（破棄の途中で再入するため）
    void OnLuaScriptDestroyed(entt::registry& reg, entt::entity e);
    // on_update<LuaScript>: LuaScript が丸ごと差し替わって env が変わっていたら、旧 env の所有物を解除する（OnDestroy は呼ばない）
    void OnLuaScriptReplaced(entt::registry& reg, entt::entity e);
    // Scene::Remove の destroy 直前。ここで OnDestroy(self) を呼ぶ。
    void OnBeforeRemove(entt::entity e);
    // e の OnDestroy(self) を呼ぶ（env / self を持つスクリプトだけ。再入は 1 回に抑える。エラーはログのみ）
    void CallOnDestroy(entt::entity e);
    // e の所有物（購読・タイマー・タスク）を解除する。ユーザーの Lua は走らない。
    void ReleaseOwned(entt::entity e);
    // 所有者 owner の記録（無ければ作る。env を控える）
    OwnedSubs& OwnedFor(entt::entity owner);
    // 初期化が済んだ e の所有物へ env を記録する（OnStart 中に張った分は env 未確定で積まれるため）
    void StampOwnerEnv(entt::entity e);

    friend struct ScriptEntityApi;
    friend struct ScriptVfxApi;

    // ── スクリプト設定・require・メッセージ（ScriptEngineModules.cpp / ScriptEngineEntityApi.cpp）──
    ScriptingConfig m_scriptCfg;   // assets/scripting.json（ReloadScriptingConfig）
    std::unordered_map<std::string, std::string> m_reloadErrors;   // scriptPath → 直近の preserve リロードの失敗
    // require のモジュール → それを（直接）require したコンポーネントの scriptPath / 別のモジュール。モジュール更新で依存を作り直す
    std::unordered_map<std::string, std::unordered_set<std::string>> m_moduleUsers;
    std::unordered_map<std::string, std::unordered_set<std::string>> m_moduleDeps;   // key を require しているモジュール
    std::unordered_map<std::string, int64_t> m_moduleMtimes;   // モジュール → 最後に見た mtime（ReloadChangedScripts の差分検出）
    void RegisterRequireBinding();   // require の登録（Initialize から）
    void OnModuleRequired(const std::string& moduleRel, const std::string& requirerModule);
    // 更新されたモジュールのキャッシュを捨て、それを使うコンポーネントの scriptPath を changed へ true で足す。
    void CollectChangedModules(std::unordered_map<std::string, bool>& changed);
    std::shared_ptr<void> m_msgQueue;    // entity:send の配信待ち（実体は ScriptEngineEntityApi.cpp）
    std::shared_ptr<void> m_instQueue;   // scene:instantiate の待ち（同上）

    // ★m_lua より前に宣言する（lua_State の破棄は、解放を数えるアロケーターより先に済ませる）
    std::unique_ptr<luasandbox::MemoryLimit> m_luaMem;
    std::size_t m_luaMemoryLimitMB = 512;
    bool m_budgetOn = false;   // scriptbudget::Install 済み（Uninstall と対）
    std::unique_ptr<sol::state> m_lua;
    // ★m_lua より後（Lua の関数を持つので lua_State より先に壊す）。Play の間だけある
    std::shared_ptr<void> m_vfxShots;    // fx:spawn の再生中の一覧（実体は ScriptVfxApi.cpp）
    // ★m_lua より後に宣言する（lua_State より先に壊す。キャッシュの値は lua_State の中にある）
    std::unique_ptr<luasandbox::RequireHost> m_require;
    void CloseAllUdpSockets();   // net.udpOpen で開いた全ソケットを閉じる（Play 停止 / Shutdown）
    std::vector<std::weak_ptr<ScriptUdpSocket>> m_udpSockets;   // net.udpOpen で開いたもの。Shutdown で全部閉じる
    Scene*         m_scene   = nullptr;
    InputSystem*   m_input   = nullptr;
    Camera*        m_camera  = nullptr;
    AudioSystem*   m_audio   = nullptr;
    PhysicsSystem* m_physics = nullptr;
    ParticleSystem* m_particleSystem = nullptr;
    GpuParticleSystem* m_gpuParticleSystem = nullptr;   // 大量粒子用（fx の gpu=true で使用）
    NetworkSystem* m_network = nullptr;   // マルチプレイ（net:host/join等）。null 許容
    UISystem*      m_uiSystem = nullptr;  // input:isUiCapturing* 用。null 許容
    ai::AiSystem*  m_aiSystem = nullptr;  // ゲーム AI。null 許容
    // Brain の行動の Lua 関数（sol::protected_function）の置き場。中身の型は ScriptEngineAi.cpp。
    // ★sol の参照を持つので lua_State より先に捨てる（Shutdown / OnPlayStop が ClearAiLua を呼ぶ）
    std::shared_ptr<void> m_aiLua;
    EventBus*    m_eventBus = nullptr;   // Application が所有、null 許容（エディタ中は非使用）
    ISequenceLuaApi* m_sequenceApi = nullptr;   // Application が所有、null 許容（Lua の Sequence.*）
    ActionMap*   m_actionMap = nullptr;  // Application が所有、null 許容
    SplitScreenRequest* m_splitReq = nullptr;   // Application が所有、null 許容（画面分割の要求）
    ViewRectCb          m_viewRectCb;
    hw::HardwareSystem* m_hardware = nullptr;   // Application が所有、null 許容
    // 擬似キー（kHwKeyBase + 添字）→ {デバイス名, チャンネル名}。Application が ActionMap へ付けたバインドと同じ順
    std::vector<std::pair<std::string, std::string>> m_hwKeys;
    // Trigger の SetShaderParam / AnimShaderParam の実体。Play 停止で捨てる
    // （進行中の値を残したままシーンを作り直すと、止めた瞬間の絵が焼き付く）。
    ShaderParamTweens m_shaderTweens;
    std::string  m_assetsDir;
    std::string  m_lastError;
    std::string  m_globalError;           // game.lua から来た最後のエラー（読み込み / OnStart / OnUpdate。コンポーネントのエラーでは上書きしない）
    bool         m_globalUpdateStopped = false;   // game.lua の OnUpdate をエラーで止めている（E-10。エディタ / Play 中のみ。配布ゲームでは止めない）。Shutdown / BeginPlay で戻す
    LogThrottle m_globalUpdateLog;   // 配布ゲームの OnUpdate エラー用
    LogThrottle m_asyncLog;          // task / timer / event のエラー用
    std::vector<AsyncError> m_asyncErrors;
    // task / time / events のコールバックで起きたエラーを、所有者のスクリプト名つきでログし m_asyncErrors に残す（E-10）。
    // owner = 所有者のエンティティ（entt::null なら所有者なし）。
    void ReportAsyncError(const char* kind, entt::entity owner, const std::string& message);
    std::string  m_globalScriptPath;   // LoadScript で読んだ game.lua のパス（実行時間の上限で止めたときの表示用）

    // time API の状態（Lua グローバル time.*）。Play 開始でリセット。
    // m_timeScale はスクリプトに渡る dt 自体を倍率する(0=ポーズ、0.5=スローモ)。
    // 物理/パーティクルは対象外(スクリプト駆動のゲームロジックだけがスケールされる)。
    double m_timeElapsed    = 0.0;   // スケール適用済み経過秒
    double m_timeUnscaled   = 0.0;   // 実時間経過秒
    float  m_timeScale      = 1.0f;
    float  m_clockTimeScale = 1.0f;   // D5: GameClock の時間倍率（読み取り用）
    DebugDrawQueue* m_debugDraw = nullptr;   // D5: debug.* の出力先（Application が持つ）
    float  m_timeDt         = 0.0f;  // 今フレームのスケール済み dt
    float  m_timeUnscaledDt = 0.0f;
    u64    m_timeFrame      = 0;

    // シーン切替（Shutdown→Initialize で lua state は作り直される）をまたいで
    // 残す数値ストレージ。Lua: saveNum(key,val) / loadNum(key,default)。
    // 例: ゲームシーンでスコアを保存 → リザルトシーンで読み出す。
    std::unordered_map<std::string, double> m_blackboard;

    // scriptPath → プロパティ宣言スキーマのキャッシュ。
    std::unordered_map<std::string, std::vector<ScriptPropDef>> m_propSchemaCache;

    // scriptPath → 最後に見た mtime（file_time_type の生カウント）。ホットリロードの差分検出用。
    // ヘッダに <filesystem> を持ち込まないため int64_t で持つ。
    std::unordered_map<std::string, int64_t> m_scriptMtimes;
    std::unordered_map<std::string, FileStamp> m_scriptPending;   // 変わったのを 1 回見たもの（次も同じなら適用）
    std::unordered_map<std::string, FileStamp> m_modulePending;

    LoadSceneCb  m_loadSceneCb;
    LoadSceneCb  m_preloadSceneCb;
    ScenePreloadCallbacks m_scenePreloadCb;
    VoidCb       m_nextSceneCb;
    VoidCb       m_quitCb;
    VoidCb       m_actionSaveCb;
    VoidCb       m_actionSaveUserCb;
    TransitionCb m_transitionCb;
    LoadOptionsCb m_loadOptionsCb;
    UiTextCb    m_uiTextCb;
    UiButtonCb  m_uiButtonCb;
    UiImageCb   m_uiImageCb;
    UiRectCb    m_uiRectCb;
    UiFocusCb   m_uiFocusCb;
    DisplayCallbacks m_displayCb;
    PersistSaveCb    m_persistSaveCb;
    PersistLoadCb    m_persistLoadCb;
};

} // namespace dx12e
