#pragma once

#include <entt/entt.hpp>
#include <string>
#include <vector>
#include <utility>   // EditState::othersBefore の std::pair
#include "core/Types.h"
#include "ecs/Components.h"
#include "scene/SceneSerializer.h"   // PrefabOverride（プレハブ差分表示のキャッシュ用）
#include "editor/UndoSystem.h"       // MeshRendererLook（見た目まわりの Undo スナップショット）

namespace dx12e
{

class EditorContext;
class Camera;
class AudioSystem;
class PhysicsDebugRenderer;
class GameClock;
class Scene;
class ScriptEngine;
class AssetBrowserPanel;

class InspectorPanel
{
public:
    // 選択エンティティのコンポーネントを描く（グローバル設定は RenderEngineSettings へ分離）。
    void Render(entt::registry& reg,
                EditorContext& ctx,
                Scene* scene);

    // グローバルなエンジン設定（カメラ速度/シャドウ/オーディオ/VSync/ビルド）を
    // 独立した「エンジン設定」ウィンドウに描く。Inspector からは分離し、下ドックに置く。
    void RenderEngineSettings(EditorContext& ctx,
                              Camera* camera,
                              AudioSystem* audioSystem,
                              PhysicsDebugRenderer* physicsDebugRenderer,
                              bool& physicsDebugDraw,
                              bool& useVsync,
                              i32& shadowQualityIndex,
                              u32& shadowMapSize,
                              bool& shadowMapDirty,
                              f32& cascadeSplitLambda,
                              f32& cascadeBlendBand,
                              bool& showCascadeDebug,
                              GameClock* clock);

    void SetScriptEngine(ScriptEngine* e) { m_scriptEngine = e; }
    void SetAssetsDir(const std::string& d) { m_assetsDir = d; }
    // マテリアルテクスチャスロットのサムネイルプレビュー/選択ダイアログに使う
    void SetAssetBrowser(AssetBrowserPanel* p) { m_assetBrowser = p; }

    // Undo 用: コンポーネント編集の追跡状態
    template<typename T>
    struct EditState
    {
        bool editing = false;
        T    snapshot{};
        // ★複数選択の一括編集用。プライマリを 1 回いじると同じ選択の他のエンティティへも
        //   「変わったフィールドだけ」を写す。その相手の【編集前】をここに溜めておき、
        //   確定時に CompositeCommand で 1 エントリの Undo にまとめる。
        //   （溜めないと、ドラッグ 2 フレーム目以降は相手の現在値が既に写した後の値になり、
        //     Undo で元へ戻せなくなる）
        std::vector<std::pair<entt::entity, T>> othersBefore;
    };

    // ---- 節の本体（W2-A8a）----
    // 以前は Render の中の [&]{…} だった節を、そのまま member に移したもの（m_*Edit などの状態に触るため member のまま）。
    // 呼ぶのは InspectorSectionList.inc の draw（inspector/*Section.cpp の INSPECTOR_LEGACY_DRAW）だけ。
    void SecTransform(entt::registry& reg, EditorContext& ctx, Scene* scene);   // inspector/TransformSection.cpp
    void SecMeshRenderer(entt::registry& reg, EditorContext& ctx, Scene* scene);   // inspector/RenderSection.cpp
    void SecVirtualGeometry(entt::registry& reg, EditorContext& ctx, Scene* scene);   // inspector/RenderSection.cpp
    void SecDecalComponent(entt::registry& reg, EditorContext& ctx, Scene* scene);   // inspector/RenderSection.cpp
    void SecReflectionProbe(entt::registry& reg, EditorContext& ctx, Scene* scene);   // inspector/RenderSection.cpp
    void SecSprite2D(entt::registry& reg, EditorContext& ctx, Scene* scene);   // inspector/SpriteSection.cpp
    void SecSpriteAnimator(entt::registry& reg, EditorContext& ctx, Scene* scene);   // inspector/SpriteSection.cpp
    void SecUICanvas(entt::registry& reg, EditorContext& ctx, Scene* scene);   // inspector/UiSection.cpp
    void SecUIRect(entt::registry& reg, EditorContext& ctx, Scene* scene);   // inspector/UiSection.cpp
    void SecUIImage(entt::registry& reg, EditorContext& ctx, Scene* scene);   // inspector/UiSection.cpp
    void SecUIText(entt::registry& reg, EditorContext& ctx, Scene* scene);   // inspector/UiSection.cpp
    void SecUIButton(entt::registry& reg, EditorContext& ctx, Scene* scene);   // inspector/UiSection.cpp
    void SecUISlider(entt::registry& reg, EditorContext& ctx, Scene* scene);   // inspector/UiSection.cpp
    void SecUIScrollView(entt::registry& reg, EditorContext& ctx, Scene* scene);   // inspector/UiSection.cpp
    void SecUILayout(entt::registry& reg, EditorContext& ctx, Scene* scene);   // inspector/UiSection.cpp
    void SecUIToggle(entt::registry& reg, EditorContext& ctx, Scene* scene);   // inspector/UiSection.cpp
    void SecUIAnimator(entt::registry& reg, EditorContext& ctx, Scene* scene);   // inspector/UiSection.cpp
    void SecUIAnimPlayer(entt::registry& reg, EditorContext& ctx, Scene* scene);   // inspector/UiSection.cpp
    void SecSkeletalAnimation(entt::registry& reg, EditorContext& ctx, Scene* scene);   // inspector/AnimationSection.cpp
    void SecAnimatorController(entt::registry& reg, EditorContext& ctx, Scene* scene);   // inspector/AnimationSection.cpp
    void SecFootIK(entt::registry& reg, EditorContext& ctx, Scene* scene);   // inspector/AnimationSection.cpp
    void SecNodeAnimationComp(entt::registry& reg, EditorContext& ctx, Scene* scene);   // inspector/AnimationSection.cpp
    void SecBrain(entt::registry& reg, EditorContext& ctx, Scene* scene);   // inspector/AiSection.cpp
    void SecAudioReverbZone(entt::registry& reg, EditorContext& ctx, Scene* scene);   // inspector/AudioSection.cpp
    void SecFoliageLayer(entt::registry& reg, EditorContext& ctx, Scene* scene);   // inspector/WorldSection.cpp
    void SecInstanceGroup(entt::registry& reg, EditorContext& ctx, Scene* scene);   // inspector/WorldSection.cpp
    void SecGridPlane(entt::registry& reg, EditorContext& ctx, Scene* scene);   // inspector/WorldSection.cpp
    void SecGimmick(entt::registry& reg, EditorContext& ctx, Scene* scene);   // inspector/WorldSection.cpp
    void SecTrigger(entt::registry& reg, EditorContext& ctx, Scene* scene);   // inspector/WorldSection.cpp
    void SecParticleEmitter(entt::registry& reg, EditorContext& ctx, Scene* scene);   // inspector/ParticleSection.cpp
    void SecTrailRenderer(entt::registry& reg, EditorContext& ctx, Scene* scene);   // inspector/ParticleSection.cpp
    void SecNetworkIdentity(entt::registry& reg, EditorContext& ctx, Scene* scene);   // inspector/NetworkSection.cpp
    void SecNetworkTransform(entt::registry& reg, EditorContext& ctx, Scene* scene);   // inspector/NetworkSection.cpp
    void SecCameraComponent(entt::registry& reg, EditorContext& ctx, Scene* scene);   // inspector/CameraSection.cpp
    void SecRigidBody(entt::registry& reg, EditorContext& ctx, Scene* scene);   // inspector/PhysicsSection.cpp
    void SecCharacterController(entt::registry& reg, EditorContext& ctx, Scene* scene);   // inspector/PhysicsSection.cpp
    void SecBoxCollider(entt::registry& reg, EditorContext& ctx, Scene* scene);   // inspector/ColliderSection.cpp
    void SecSphereCollider(entt::registry& reg, EditorContext& ctx, Scene* scene);   // inspector/ColliderSection.cpp
    void SecCapsuleCollider(entt::registry& reg, EditorContext& ctx, Scene* scene);   // inspector/ColliderSection.cpp
    void SecMeshCollider(entt::registry& reg, EditorContext& ctx, Scene* scene);   // inspector/ColliderSection.cpp
    void SecConvexHullCollider(entt::registry& reg, EditorContext& ctx, Scene* scene);   // inspector/ColliderSection.cpp
    void SecMaterial(entt::registry& reg, EditorContext& ctx, Scene* scene);   // inspector/MaterialSection.cpp
    void SecLuaScript(entt::registry& reg, EditorContext& ctx, Scene* scene);   // inspector/ScriptSection.cpp

private:
    // Undo 用: ウィジェット操作開始時のスナップショット
    bool      m_transformEditing = false;
    Transform m_transformSnapshot{};
    // 複数選択で Transform を編集している間の「相手の編集前」（確定時に 1 エントリの Undo にまとめる）
    std::vector<std::pair<entt::entity, Transform>> m_transformOthersBefore;

    // ---- フェーズ 1b: 上部ヘッダ / 固定 / 検索 / Add Component ----
    entt::entity m_pinned = entt::null;      // 固定（ロック）中のエンティティ。null = 選択に追従
    entt::entity m_lastSelected = entt::null;   // 選択の変化検知（検索の一致記録を捨てる）
    entt::entity m_nameEntity = entt::null;  // 名前欄の編集バッファがどのエンティティのものか
    char         m_nameBuf[128] = {};
    char         m_filterBuf[64] = {};       // インスペクタ内のプロパティ検索
    char         m_tagBuf[64]    = {};       // タグの追加入力
    bool         m_focusFilter = false;      // Ctrl+F で検索欄へ
    // Add Component
    char         m_addQuery[64] = {};
    int          m_addSel = 0;               // 候補の選択位置（↑↓ Enter）
    bool         m_addFocus = false;         // 開いた最初のフレームだけ検索欄へフォーカス
    std::vector<std::string> m_addRecent;    // 最近使った（先頭が新しい。prefs "insp.recentComponents"）
    bool         m_prefsLoaded = false;
    void RenderHeader(entt::registry& reg, EditorContext& ctx);
    void RenderAddComponent(entt::registry& reg, EditorContext& ctx);
    void RenderTags(entt::registry& reg, EditorContext& ctx, entt::entity e);

    // 見た目まわり（UV & Anim / シェーダー節）の Undo 用スナップショット。
    // ★以前は毎フレーム取り直すローカル変数だった。ドラッグ中は IsAnyItemActive で
    //   push を抑止し、離したフレームは値が変わらない（＝差分ゼロ）ので、
    //   **ドラッグ編集が一度も Undo に積まれなかった**。積まれない＝editSeq も動かないので
    //   タイトルの `*` も保存確認も出ず、閉じると変更が消えていた。
    //   選択が変わったときだけ取り直し、push したらそこを新しい基準にする。
    entt::entity     m_lookEntity = entt::null;
    MeshRendererLook m_lookSnapshot{};

    // マテリアル節（metallic / roughness / 透明の上書き）の Undo スナップショット。
    // ★透明を別スナップショットに分けると「2 本動かしたら Undo が 2 回要る」うえに
    //   片方だけ戻せてしまうので、上書き一式をまとめて 1 コマンドにする。
    bool         m_pbrEditing = false;
    PbrOverrides m_pbrSnapshot{};

    EditState<PointLight>       m_plEdit;
    EditState<DirectionalLight> m_dlEdit;
    EditState<SpotLight>        m_slEdit;
    EditState<AudioSource>      m_audioEdit;
    EditState<CameraComponent>  m_camEdit;
    EditState<Gimmick>          m_gimmickEdit;
    // ★Trigger は std::string / std::vector を含むので memcmp が使えず、
    //   長らく EditState が無かった＝フィールド編集もアクションの追加/削除も
    //   Undo に積まれていなかった（コンポーネントの追加/削除だけは積まれるので
    //   「中身だけ戻らない」という気づきにくい形だった）。operator== を足して対応。
    EditState<Trigger>          m_triggerEdit;
    EditState<ParticleEmitter>  m_emitterEdit;
    EditState<Sprite2D>        m_spriteEdit;
    EditState<TrailRenderer>    m_trailEdit;
    EditState<DecalComponent>   m_decalEdit;
    EditState<ReflectionProbe>  m_reflProbeEdit;
    EditState<RigidBody>        m_rbEdit;
    EditState<BoxCollider>      m_boxColEdit;
    EditState<SphereCollider>   m_sphereColEdit;
    EditState<CapsuleCollider>  m_capsuleColEdit;
    EditState<CharacterController> m_ccEdit;
    EditState<NetworkIdentity>  m_netIdEdit;
    EditState<NetworkTransform> m_netTfEdit;
    EditState<UICanvas>         m_uiCanvasEdit;
    EditState<UIRect>           m_uiRectEdit;
    EditState<UIImage>          m_uiImageEdit;
    EditState<UIText>           m_uiTextEdit;
    EditState<UIButton>         m_uiButtonEdit;
    EditState<UISlider>         m_uiSliderEdit;
    EditState<UIToggle>         m_uiToggleEdit;
    EditState<UIScrollView>     m_uiScrollEdit;
    EditState<UILayout>         m_uiLayoutEdit;
    EditState<UIAnimator>       m_uiAnimatorEdit;
    EditState<UIAnimPlayer>     m_uiAnimPlayerEdit;
    EditState<SpriteAnimator>   m_spriteAnimatorEdit;
    EditState<AnimatorController> m_animatorControllerEdit;
    EditState<FootIK>           m_footIkEdit;
    EditState<Brain>            m_brainEdit;
    EditState<AudioReverbZone>  m_reverbZoneEdit;
    EditState<VirtualGeometry>  m_virtualGeometryEdit;
    EditState<FoliageLayer>     m_foliageLayerEdit;

    // プレハブ差分のキャッシュ。差分計算はサブツリー全体を JSON 化するので、
    // 毎フレームやると要素の多い UI プレハブで無駄が大きい。選択が変わった時と
    // 一定間隔でだけ取り直す（表示専用の情報なので少し遅れても困らない）。
    entt::entity m_prefabDiffEntity = entt::null;
    f32          m_prefabDiffTimer  = 0.0f;
    bool         m_prefabDiffOk     = false;
    std::vector<SceneSerializer::PrefabOverride> m_prefabDiff;

    // 種別専用インスペクター（ライト/オーディオは専用UIを最前面に出す。共通部品はこの下に並ぶ）。
    void RenderLightHero(entt::registry& reg, EditorContext& ctx, entt::entity e);
    // プレハブインスタンスのヘッダー（リンク先 / 変更点 / 適用・元に戻す）。
    // Revert はエンティティを作り直すので、実行はフレーム境界（ctx.pending*）へ回す。
    void RenderPrefabHeader(entt::registry& reg, EditorContext& ctx, Scene& scene, entt::entity e);
    void RenderAudioHero(entt::registry& reg, EditorContext& ctx, entt::entity e);

    // コンソールのシェーダーエラー行から飛んできたときだけ入る正規化キー
    // （EditorContext::revealShaderIssue を Render の頭で受け取り、そのフレームの
    //   終わりに捨てる）。該当セクションを強制的に開いて、そこまでスクロールする。
    std::string m_revealShaderKey;
    // shaderPath がジャンプ対象と同じか。空文字・キー未設定なら常に false。
    bool RevealMatches(const std::string& shaderPath) const;

    ScriptEngine* m_scriptEngine = nullptr;
    std::string   m_assetsDir;
    AssetBrowserPanel* m_assetBrowser = nullptr;
};

} // namespace dx12e
