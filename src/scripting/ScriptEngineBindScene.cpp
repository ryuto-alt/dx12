// ScriptEngine::RegisterBindingsScene — ScriptEngine.cpp から移した Lua バインドの一部(中身は元のまま)。共有物は ScriptEngineBindCommon.h。
#include "scripting/ScriptEngineBindCommon.h"
#include "scene/DefaultPrimitiveLook.h"
#include "ecs/components/CameraRenderTarget.h"
#include "ecs/components/Gimmick.h"
#include "ecs/components/Lights.h"
#include "ecs/components/MeshRenderer.h"
#include "ecs/components/NameTag.h"
#include "ecs/components/Sprite2D.h"
#include "ecs/components/Transform.h"
#include "ecs/components/UIAnimator.h"
#include "ecs/components/UICanvas.h"
#include "ecs/components/UIImage.h"
#include "ecs/components/UIRect.h"
#include "ecs/components/UIScrollView.h"
#include "ecs/components/UISlider.h"
#include "ecs/components/UIText.h"
#include "ecs/components/UIToggle.h"
#include "ecs/components/UiTween.h"

namespace dx12e
{

void ScriptEngine::RegisterBindingsScene()
{
    auto& lua = *m_lua;

    // --- Scene ---
    lua.new_usertype<Scene>("Scene",
        // ★★modelPath は【assets 相対】で受ける(2026-08-27)。
        //   Scene::Spawn は受け取った文字列をそのままファイルとして開くので、
        //   audio:playSFX などと違って "models/props/x.glb" では読めず、Lua 側だけが
        //   ASSETS を自分で連結する必要があった。他の API と規約が食い違っていて、
        //   実際 BatteryPickup.lua が【毎回 静かに読み込みに失敗して代用の箱を出していた】。
        //   絶対パス(ドライブレター or 先頭 /)ならそのまま使うので、既存の呼び出しも壊れない。
        "spawn", [this](Scene& s, const std::string& name, const std::string& modelPath,
                     DirectX::XMFLOAT3 pos, DirectX::XMFLOAT3 rot, DirectX::XMFLOAT3 scale) -> Entity {
            return s.Spawn(name, ResolveAssetPath(modelPath), pos, rot, scale);
        },
        "spawnPlane", [](Scene& s, const std::string& name, DirectX::XMFLOAT3 pos,
                         float size, bool grid) -> Entity {
            return s.SpawnPlane(name, pos, size, grid);
        },
        "spawnBox", [](Scene& s, const std::string& name, DirectX::XMFLOAT3 pos,
                       DirectX::XMFLOAT3 rot, DirectX::XMFLOAT3 scale) -> Entity {
            return s.SpawnBox(name, pos, rot, scale);
        },
        "spawnSphere", [](Scene& s, const std::string& name, DirectX::XMFLOAT3 pos,
                          float radius) -> Entity {
            return s.SpawnSphere(name, pos, radius);
        },
        "remove", [](Scene& s, Entity entity) { ScriptEntityApi::RemoveWithDescendants(s, entity); },   // 子孫も一緒に（宙ぶらりんの親参照を作らない）
        "getEntityCount", &Scene::GetEntityCount,
        "findEntity", &Scene::FindEntity,
        // ── 数値 id から Entity・名前/タグの全件・プレハブ生成（E-12 / E-17。実装は ScriptEngineEntityApi.cpp）──
        "entityById", [this](Scene&, sol::this_state ts, std::uint32_t id) -> sol::object {
            return ScriptEntityApi::EntityById(*this, ts, id);
        },
        "findAll", [this](Scene&, sol::this_state ts, const std::string& key) -> sol::table {
            return ScriptEntityApi::FindAll(*this, ts, key);
        },
        "instantiate", [this](Scene&, sol::this_state ts, const std::string& path, sol::variadic_args va) -> std::uint32_t {
            return ScriptEntityApi::Instantiate(*this, ts, path, va);
        },
        "setUVScale", [](Scene& s, Entity& e, float u, float v) {
            auto& reg = s.GetRegistry();
            if (!reg.all_of<MeshRenderer>(e.GetHandle())) return;
            auto& mr = reg.get<MeshRenderer>(e.GetHandle());
            auto* device = s.GetDevice();
            if (!device) return;
            // ★コンポーネントにも記録する。焼き込むだけだとシーン保存に残らず、
            //   開き直すと 1.0 に戻る（すぐ下の setColor が同じ理由で colorTint を書いている）。
            mr.uvScaleU = u;
            mr.uvScaleV = v;
            for (auto* mesh : mr.meshes)
            {
                if (mesh) mesh->ApplyUVScale(*device, u, v);
            }
        },
        // 頂点カラーで色付け（生成時に1度だけ。GPU 同期を伴うため毎フレーム禁止）
        "setColor", [](Scene& s, Entity& e, float r, float g, float b) {
            auto& reg = s.GetRegistry();
            if (!reg.all_of<MeshRenderer>(e.GetHandle())) return;
            auto& mr = reg.get<MeshRenderer>(e.GetHandle());
            mr.colorTint    = {r, g, b, 1.0f};   // シーン保存で色指定が消えないよう記録
            mr.hasColorTint = true;
            // 共有メッシュ(instanced)は VB を焼かず per-instance 色へ。発光弾はこちら＝
            // setColor が VB 再生成しない＝大量の弾でも GPU 同期ゼロ。
            // ★共有 Mesh の頂点バッファは塗らない。Mesh は ResourceManager がモデルパス単位で
            //   キャッシュして共有するので、塗ると**同じモデルを使うエンティティが全部その色**になる。
            //   非インスタンス描画は b2 の packedTint、インスタンス描画は per-instance の
            //   inst.color として掛かる（どちらも colorTint / instanceColor から作る）。
            mr.instanceColor = {r, g, b, 1.0f};
        },
        // メッシュの材質のテクスチャをインスタンス単位で差し替える（Inspector の D&D 割当 / MCP の set_texture と同じ上書き）。
        //   slot = "albedo" | "normal" | "metalRoughness" | "emissive"
        //   path = assets 相対 / "rt:<name>"（カメラのレンダーターゲット。CameraRenderTarget を持つカメラの絵が貼られる）/ ""（上書きを外す）
        //   submesh 省略 = 全サブメッシュ。GPU 同期なし（ディスクリプタを張り替えるだけ）なので、貼り替えは毎フレーム呼んでもよいが
        //   同じ値なら何もしない。★emissive は貼っただけでは光らない（emissiveIntensity も要る）。
        // 戻り値: 反映できたか（MeshRenderer が無い / slot が不正なら false）。
        "setMaterialTexture", [](Scene& s, Entity& e, const std::string& slot, const std::string& path,
                                 sol::optional<double> submesh) -> bool {
            auto& reg = s.GetRegistry();
            if (!e.IsValid() || !reg.all_of<MeshRenderer>(e.GetHandle())) return false;
            auto& mr = reg.get<MeshRenderer>(e.GetHandle());
            std::vector<std::string>* dst = nullptr;
            if      (slot == "albedo")         dst = &mr.overrideAlbedoTexture;
            else if (slot == "normal")         dst = &mr.overrideNormalTexture;
            else if (slot == "metalRoughness") dst = &mr.overrideMetalRoughnessTexture;
            else if (slot == "emissive")       dst = &mr.overrideEmissiveTexture;
            else
            {
                Logger::Warn("setMaterialTexture: slot は albedo / normal / metalRoughness / emissive のどれか（'{}' は不正）", slot);
                return false;
            }
            if (submesh && std::isfinite(*submesh) && *submesh >= 0.0)
            {
                MeshRenderer::SetOverride(*dst, static_cast<u32>((std::min)(*submesh, 255.0)), path);
                ReleaseDefaultPrimitiveTint(mr);
                return true;
            }
            const size_t n = (std::max<size_t>)(1, mr.meshes.size());
            for (size_t i = 0; i < n; ++i)
                if (MeshRenderer::SafeGetOverride(*dst, static_cast<u32>(i)) != path)
                    MeshRenderer::SetOverride(*dst, static_cast<u32>(i), path);
            ReleaseDefaultPrimitiveTint(mr);
            return true;
        },
        // 上書きしているテクスチャのパス（無ければ ""）。submesh 省略 = 0。
        "getMaterialTexture", [](Scene& s, Entity& e, const std::string& slot, sol::optional<double> submesh) -> std::string {
            auto& reg = s.GetRegistry();
            if (!e.IsValid() || !reg.all_of<MeshRenderer>(e.GetHandle())) return {};
            const auto& mr = reg.get<MeshRenderer>(e.GetHandle());
            const u32 si = (submesh && std::isfinite(*submesh) && *submesh >= 0.0) ? static_cast<u32>((std::min)(*submesh, 255.0)) : 0u;
            if (slot == "albedo")         return MeshRenderer::SafeGetOverride(mr.overrideAlbedoTexture, si);
            if (slot == "normal")         return MeshRenderer::SafeGetOverride(mr.overrideNormalTexture, si);
            if (slot == "metalRoughness") return MeshRenderer::SafeGetOverride(mr.overrideMetalRoughnessTexture, si);
            if (slot == "emissive")       return MeshRenderer::SafeGetOverride(mr.overrideEmissiveTexture, si);
            return {};
        },
        // Sprite2D::effectValue を書き換える(カスタムシェーダーへ渡す汎用の進捗/強度値)。
        // 頂点属性として補間されるだけなので毎フレーム呼んでも安価(GPU同期・VB再生成なし)。
        "setSpriteEffect", [](Scene& s, Entity& e, float value) {
            auto& reg = s.GetRegistry();
            if (!reg.all_of<Sprite2D>(e.GetHandle())) return;
            reg.get<Sprite2D>(e.GetHandle()).effectValue = value;
        },
        // Sprite2D::color.w を書き換える(不透明度0..1、半透明演出用)。setSpriteEffect同様、
        // 頂点属性として補間されるだけなので毎フレーム呼んでも安価(GPU同期・VB再生成なし)。
        "setSpriteAlpha", [](Scene& s, Entity& e, float alpha) {
            auto& reg = s.GetRegistry();
            if (!reg.all_of<Sprite2D>(e.GetHandle())) return;
            reg.get<Sprite2D>(e.GetHandle()).color.w = alpha;
        },
        // MeshRenderer::effectValue を書き換える(カスタムシェーダーへ渡す汎用の進捗/強度値、
        // Sprite2D::effectValue のメッシュ版)。ルート定数なので毎フレーム呼んでも安価
        // (GPU同期・VB再生成なし、マテリアル/テクスチャには一切影響しない)。
        "setMeshEffect", [](Scene& s, Entity& e, float value) {
            auto& reg = s.GetRegistry();
            if (!reg.all_of<MeshRenderer>(e.GetHandle())) return;
            reg.get<MeshRenderer>(e.GetHandle()).effectValue = value;
        },
        // MeshRenderer::shaderParams(カスタムシェーダーへ渡す汎用 float4)を書き換える。
        // effectValue と同じルート定数経路なので毎フレーム呼んでも安価。
        "setMeshParams", [](Scene& s, Entity& e, float x, float y, float z, float w) {
            auto& reg = s.GetRegistry();
            if (!reg.all_of<MeshRenderer>(e.GetHandle())) return;
            reg.get<MeshRenderer>(e.GetHandle()).shaderParams = {x, y, z, w};
        },
        // Sprite2D::shaderParams(カスタムシェーダーへ渡す汎用 float4、TEXCOORD2)を書き換える。
        // effectValue と同じ頂点属性経路なので毎フレーム呼んでも安価(GPU同期・VB再生成なし)。
        "setSpriteParams", [](Scene& s, Entity& e, float x, float y, float z, float w) {
            auto& reg = s.GetRegistry();
            if (!reg.all_of<Sprite2D>(e.GetHandle())) return;
            reg.get<Sprite2D>(e.GetHandle()).shaderParams = {x, y, z, w};
        },
        // Sprite2D::uvMin/uvMax を直接指定(アトラス切り出しの実行時切替。フリップブック
        // (animFrames>0)/スクロール中は描画時に上書きされる点に注意)。
        "setSpriteUV", [](Scene& s, Entity& e, float u0, float v0, float u1, float v1) {
            auto& reg = s.GetRegistry();
            if (!reg.all_of<Sprite2D>(e.GetHandle())) return;
            auto& sp = reg.get<Sprite2D>(e.GetHandle());
            sp.uvMin = {u0, v0};
            sp.uvMax = {u1, v1};
        },
        // Sprite2D の UVスクロール速度(単位/秒)を設定(溶岩表面・滝・背景ループ用)。
        // animFrames>0 のときはフリップブック優先で無視される。
        "setSpriteScroll", [](Scene& s, Entity& e, float su, float sv) {
            auto& reg = s.GetRegistry();
            if (!reg.all_of<Sprite2D>(e.GetHandle())) return;
            auto& sp = reg.get<Sprite2D>(e.GetHandle());
            sp.scrollU = su;
            sp.scrollV = sv;
        },
        // Sprite2D のフリップブックアニメを設定(frames=0 で停止し uvMin/uvMax 指定に戻る)。
        // cols=0 は frames と同じ(横1行ストリップ)、row はシート内の行(walk行/jump行等)。
        // 呼ぶたび再生位置が頭に戻る = 攻撃モーション等の切替がこれ1発で書ける。
        "setSpriteAnim", [](Scene& s, Entity& e, int frames, float fps, int cols, int row) {
            auto& reg = s.GetRegistry();
            if (!reg.all_of<Sprite2D>(e.GetHandle())) return;
            auto& sp = reg.get<Sprite2D>(e.GetHandle());
            sp.animFrames = frames;
            sp.animFps    = fps;
            sp.animCols   = cols;
            sp.animRow    = row;
            sp._animT     = 0.0f;
        },
        // Sprite2D の再生モードを設定(0=ループ 1=単発(最終フレームで停止) 2=往復)。
        // 再生位置は頭に戻る。
        "setSpriteAnimMode", [](Scene& s, Entity& e, int mode) {
            auto& reg = s.GetRegistry();
            if (!reg.all_of<Sprite2D>(e.GetHandle())) return;
            auto& sp = reg.get<Sprite2D>(e.GetHandle());
            sp.animMode = mode;
            sp._animT   = 0.0f;
        },
        // Sprite2D の連番アニメを頭から再生し直す(設定は変えない)。
        "restartSpriteAnim", [](Scene& s, Entity& e) {
            auto& reg = s.GetRegistry();
            if (!reg.all_of<Sprite2D>(e.GetHandle())) return;
            reg.get<Sprite2D>(e.GetHandle())._animT = 0.0f;
        },
        // 単発(animMode=1)の再生が終わったか。ループ/往復は常に false。
        // 爆発スプライトを消す/次の行動へ進む判定に使う。
        "isSpriteAnimDone", [](Scene& s, Entity& e) -> bool {
            auto& reg = s.GetRegistry();
            if (!reg.all_of<Sprite2D>(e.GetHandle())) return false;
            const auto& sp = reg.get<Sprite2D>(e.GetHandle());
            return IsFlipbookFinished(sp.animFrames, sp.animFps, sp.animMode, sp._animT);
        },
        // --- メッシュ(3D)の UVスクロール / 連番アニメ ---
        // MeshRenderer の UVスクロール速度(uv/秒)。滝・溶岩・コンベア・流れる雲。
        // 頂点は触らないので毎フレーム呼んでも安価(VB再生成なし)。
        "setMeshUvScroll", [](Scene& s, Entity& e, float su, float sv) {
            auto& reg = s.GetRegistry();
            if (!reg.all_of<MeshRenderer>(e.GetHandle())) return;
            auto& mr = reg.get<MeshRenderer>(e.GetHandle());
            mr.uvScrollU = su;
            mr.uvScrollV = sv;
        },
        // MeshRenderer の連番アニメを設定(frames=0 で停止)。呼ぶたび再生位置が頭に戻る。
        // cols=0 は frames と同じ(横1行ストリップ)、row はシート内の行。
        "setMeshAnim", [](Scene& s, Entity& e, int frames, float fps, int cols, int row) {
            auto& reg = s.GetRegistry();
            if (!reg.all_of<MeshRenderer>(e.GetHandle())) return;
            auto& mr = reg.get<MeshRenderer>(e.GetHandle());
            mr.animFrames = frames;
            mr.animFps    = fps;
            mr.animCols   = cols;
            mr.animRow    = row;
            mr._animT     = 0.0f;
        },
        // MeshRenderer の再生モード(0=ループ 1=単発 2=往復)。再生位置は頭に戻る。
        "setMeshAnimMode", [](Scene& s, Entity& e, int mode) {
            auto& reg = s.GetRegistry();
            if (!reg.all_of<MeshRenderer>(e.GetHandle())) return;
            auto& mr = reg.get<MeshRenderer>(e.GetHandle());
            mr.animMode = mode;
            mr._animT   = 0.0f;
        },
        // MeshRenderer の連番アニメが単発再生を終えたか。
        "isMeshAnimDone", [](Scene& s, Entity& e) -> bool {
            auto& reg = s.GetRegistry();
            if (!reg.all_of<MeshRenderer>(e.GetHandle())) return false;
            const auto& mr = reg.get<MeshRenderer>(e.GetHandle());
            return IsFlipbookFinished(mr.animFrames, mr.animFps, mr.animMode, mr._animT);
        },
        // --- ゲーム内UI（retained-mode）: スコア表示・HPバー等をスクリプトから書き換える ---
        // UIText::text を書き換える(スコア・残機・メッセージ)。UIText が無ければ何もしない。
        // タイプライター(typewriterSpeed>0)は先頭から再生し直す=会話送りがこれ1発で書ける。
        "setUiText", [](Scene& s, Entity& e, const std::string& text) {
            auto& reg = s.GetRegistry();
            if (!reg.all_of<UIText>(e.GetHandle())) return;
            auto& t = reg.get<UIText>(e.GetHandle());
            // ★同じ文字列でも頭出しする。以前は != のときだけ戻していたので、
            //   会話の「……」のように同じ台詞を続けて出すと 2 回目が一瞬で全文表示になった。
            //   このバインドのコメント自身が「set はタイプライターを先頭から再生し直す」と
            //   謳っているので、その約束に合わせる。
            t._twT = 0.0f;
            t.text = text;
        },
        // UIText::text を読む。UIText が無ければ空文字列。
        "getUiText", [](Scene& s, Entity& e) -> std::string {
            auto& reg = s.GetRegistry();
            if (!reg.all_of<UIText>(e.GetHandle())) return std::string();
            return reg.get<UIText>(e.GetHandle()).text;
        },
        // タイプライター速度(文字/秒)を設定して先頭から再生。0=即全表示(スキップに使える)。
        "setUiTypewriter", [](Scene& s, Entity& e, float speed) {
            auto& reg = s.GetRegistry();
            if (!reg.all_of<UIText>(e.GetHandle())) return;
            auto& t = reg.get<UIText>(e.GetHandle());
            t.typewriterSpeed = (std::max)(0.0f, speed);
            t._twT = 0.0f;
        },
        // タイプライターが全文まで到達したか(会話の「クリックで次へ」判定用)。
        // typewriterSpeed=0 や UIText 無しは true。
        "isUiTypewriterDone", [](Scene& s, Entity& e) -> bool {
            auto& reg = s.GetRegistry();
            if (!reg.all_of<UIText>(e.GetHandle())) return true;
            const auto& t = reg.get<UIText>(e.GetHandle());
            if (t.typewriterSpeed <= 0.0f) return true;
            // UTF-8 コードポイント数（描画側と同じ数え方。rich=true はタグ除去後 = タグは0文字）
            std::size_t chars = 0;
            if (t.rich && !t.wrap)
            {
                chars = static_cast<std::size_t>(UiRichStrippedCodepoints(t.text));
            }
            else
            {
                for (std::size_t i = 0; i < t.text.size(); ++chars)
                {
                    const auto c = static_cast<unsigned char>(t.text[i]);
                    i += (c < 0xC0) ? 1 : (c < 0xE0) ? 2 : (c < 0xF0) ? 3 : 4;
                }
            }
            return t._twT * t.typewriterSpeed >= static_cast<float>(chars);
        },
        // 色を書き換える(0..1)。UIImage 優先、無ければ UIText。どちらも無ければ何もしない。
        "setUiColor", [](Scene& s, Entity& e, float r, float g, float b, float a) {
            auto& reg = s.GetRegistry();
            auto h = e.GetHandle();
            if (reg.all_of<UIImage>(h))
                reg.get<UIImage>(h).color = {r, g, b, a};
            else if (reg.all_of<UIText>(h))
                reg.get<UIText>(h).color = {r, g, b, a};
        },
        // 表示/非表示を切り替える。UIRect.visible を優先し(自身と子孫を丸ごと隠す)、
        // UIRect が無く UICanvas のみ持つエンティティ(キャンバス自身)なら UICanvas.visible を切り替える。
        "setUiVisible", [](Scene& s, Entity& e, bool visible) {
            auto& reg = s.GetRegistry();
            auto h = e.GetHandle();
            if (reg.all_of<UIRect>(h))
                reg.get<UIRect>(h).visible = visible;
            else if (reg.all_of<UICanvas>(h))
                reg.get<UICanvas>(h).visible = visible;
        },
        // UIImage::texturePath を差し替える(assets 相対)。UIImage が無ければ何もしない。
        "setUiTexture", [](Scene& s, Entity& e, const std::string& path) {
            auto& reg = s.GetRegistry();
            if (!reg.all_of<UIImage>(e.GetHandle())) return;
            reg.get<UIImage>(e.GetHandle()).texturePath = path;
        },
        // UIImage の UVスクロール速度(uv/秒)。タイル(uvMax>1)と併用で流れるパターンになる。
        // 連番アニメ(animFrames>0)中は無視される。
        "setUiUvScroll", [](Scene& s, Entity& e, float su, float sv) {
            auto& reg = s.GetRegistry();
            if (!reg.all_of<UIImage>(e.GetHandle())) return;
            reg.get<UIImage>(e.GetHandle()).uvScroll = {su, sv};
        },
        // UIImage の連番アニメを設定(frames=0 で停止し uvMin/uvMax 指定に戻る)。
        // 呼ぶたび再生位置が頭に戻る。cols=0 は frames と同じ(横1行ストリップ)。
        "setUiAnim", [](Scene& s, Entity& e, int frames, float fps, int cols, int row) {
            auto& reg = s.GetRegistry();
            if (!reg.all_of<UIImage>(e.GetHandle())) return;
            auto& img = reg.get<UIImage>(e.GetHandle());
            img.animFrames = frames;
            img.animFps    = fps;
            img.animCols   = cols;
            img.animRow    = row;
            img._animT     = 0.0f;
        },
        // UIImage の再生モード(0=ループ 1=単発 2=往復)。再生位置は頭に戻る。
        "setUiAnimMode", [](Scene& s, Entity& e, int mode) {
            auto& reg = s.GetRegistry();
            if (!reg.all_of<UIImage>(e.GetHandle())) return;
            auto& img = reg.get<UIImage>(e.GetHandle());
            img.animMode = mode;
            img._animT   = 0.0f;
        },
        // UIImage の連番アニメを頭から再生し直す(設定は変えない)。
        "restartUiAnim", [](Scene& s, Entity& e) {
            auto& reg = s.GetRegistry();
            if (!reg.all_of<UIImage>(e.GetHandle())) return;
            reg.get<UIImage>(e.GetHandle())._animT = 0.0f;
        },
        // UIImage の連番アニメが単発再生を終えたか(ループ/往復は常に false)。
        "isUiAnimDone", [](Scene& s, Entity& e) -> bool {
            auto& reg = s.GetRegistry();
            if (!reg.all_of<UIImage>(e.GetHandle())) return false;
            const auto& img = reg.get<UIImage>(e.GetHandle());
            return IsFlipbookFinished(img.animFrames, img.animFps, img.animMode, img._animT);
        },
        // UIImage::fillAmount を設定する(0..1 にクランプ。HPバー/ゲージ用)。UIImage が無ければ何もしない。
        "setUiFill", [](Scene& s, Entity& e, float amount) {
            auto& reg = s.GetRegistry();
            if (!reg.all_of<UIImage>(e.GetHandle())) return;
            reg.get<UIImage>(e.GetHandle()).fillAmount = std::clamp(amount, 0.0f, 1.0f);
        },
        // UIImage::fillAmount を読む。UIImage が無ければ 0。
        "getUiFill", [](Scene& s, Entity& e) -> float {
            auto& reg = s.GetRegistry();
            if (!reg.all_of<UIImage>(e.GetHandle())) return 0.0f;
            return reg.get<UIImage>(e.GetHandle()).fillAmount;
        },
        // UIRect::rotation(視覚回転・度)を設定する。UIRect が無ければ何もしない。
        "setUiRotation", [](Scene& s, Entity& e, float deg) {
            auto& reg = s.GetRegistry();
            if (!reg.all_of<UIRect>(e.GetHandle())) return;
            reg.get<UIRect>(e.GetHandle()).rotation = deg;
        },
        // UIRect::rotation を読む。UIRect が無ければ 0。
        "getUiRotation", [](Scene& s, Entity& e) -> float {
            auto& reg = s.GetRegistry();
            if (!reg.all_of<UIRect>(e.GetHandle())) return 0.0f;
            return reg.get<UIRect>(e.GetHandle()).rotation;
        },
        // UISlider の現在値(実値)を読む/書く。書き込みは min..max へクランプ。onChangeEvent は
        // 発火しない(スクリプト起因の変更でハンドラが再帰しないように。UIToggle も同じ)。
        "getUiSlider", [](Scene& s, Entity& e) -> float {
            auto& reg = s.GetRegistry();
            if (!reg.all_of<UISlider>(e.GetHandle())) return 0.0f;
            return reg.get<UISlider>(e.GetHandle()).value;
        },
        "setUiSlider", [](Scene& s, Entity& e, float v) {
            auto& reg = s.GetRegistry();
            if (!reg.all_of<UISlider>(e.GetHandle())) return;
            auto& sld = reg.get<UISlider>(e.GetHandle());
            sld.value = std::clamp(v, std::min(sld.minValue, sld.maxValue),
                                   std::max(sld.minValue, sld.maxValue));
        },
        // UIScrollView のスクロール量(px)を読む/書く。書き込みは翌フレームの描画で
        // 0..(コンテンツ−ビュー) にクランプされる。「一番下へ」は大きい値を入れれば良い。
        "getUiScroll", [](Scene& s, Entity& e) -> std::tuple<float, float> {
            auto& reg = s.GetRegistry();
            if (!reg.all_of<UIScrollView>(e.GetHandle())) return {0.0f, 0.0f};
            const auto& sv = reg.get<UIScrollView>(e.GetHandle());
            return {sv.scrollX, sv.scrollY};
        },
        "setUiScroll", [](Scene& s, Entity& e, float x, float y) {
            auto& reg = s.GetRegistry();
            if (!reg.all_of<UIScrollView>(e.GetHandle())) return;
            auto& sv = reg.get<UIScrollView>(e.GetHandle());
            sv.scrollX = std::max(0.0f, x);
            sv.scrollY = std::max(0.0f, y);
        },
        // UIToggle の状態を読む/書く。
        "getUiToggle", [](Scene& s, Entity& e) -> bool {
            auto& reg = s.GetRegistry();
            if (!reg.all_of<UIToggle>(e.GetHandle())) return false;
            return reg.get<UIToggle>(e.GetHandle()).isOn;
        },
        "setUiToggle", [](Scene& s, Entity& e, bool on) {
            auto& reg = s.GetRegistry();
            if (!reg.all_of<UIToggle>(e.GetHandle())) return;
            reg.get<UIToggle>(e.GetHandle()).isOn = on;
        },
        // --- UI アニメーション / トゥイーン ---
        // 対象は Entity か エンティティID(数値。ボタンクリックの data.source をそのまま渡せる)。
        // params: { dx=, dy=(相対移動px), scale=(視覚拡縮。scaleX=/scaleY= で非等方=
        //           スカッシュ&ストレッチ/フリップ風), alpha=(視覚透明度0..1),
        //           rotate=(視覚回転・度・絶対目標値。UIRect.rotation へ加算合成),
        //           color={r,g,b}(視覚カラー乗数。1超えで白フラッシュ。完了後も持続),
        //           shake=(振動振幅px。duration で 0 へ減衰), shakeFreq=24(Hz),
        //           fill=(UIImage.fillAmount を絶対目標値へ=ゲージのなめらか増減),
        //           countTo=(UIText へ数字ロール。countFrom= 省略時は現在テキストの数値,
        //           countFmt="%d"(printf 書式。"%05d"=ゼロ埋め,"%.1f"=小数)),
        //           onComplete=function()(完了時に 1 回呼ばれる。SE 同期/演出チェーン用),
        //           duration=0.3, delay=0, easing="out" }
        // easing: "linear"/"in"/"out"/"inOut"/"back"(勢い)/"bounce"/"elastic"/"expo"(鋭い減速)/
        //         "inBack"(溜め)/"inOutBack"/"quint"(強い減速)/"sine"(ゆったり)(または 0..11)
        "tweenUi", [](Scene& s, sol::object target, sol::table params) {
            auto& reg = s.GetRegistry();
            entt::entity h = entt::null;
            if (target.is<Entity>()) h = target.as<Entity>().GetHandle();
            else if (target.is<double>())
                h = static_cast<entt::entity>(static_cast<std::uint32_t>(target.as<double>()));
            if (h == entt::null || !reg.valid(h) || !reg.all_of<UIRect>(h)) return;

            UiTween t;
            t.duration = params.get_or("duration", 0.3f);
            t.delay    = params.get_or("delay", 0.0f);
            if (sol::object eo = params["easing"]; eo.valid())
            {
                if (eo.is<std::string>())
                {
                    const std::string es = eo.as<std::string>();
                    if      (es == "linear")                    t.easing = 0;
                    else if (es == "in")                        t.easing = 1;
                    else if (es == "out")                       t.easing = 2;
                    else if (es == "inOut" || es == "inout")    t.easing = 3;
                    else if (es == "back")                      t.easing = 4;
                    else if (es == "bounce")                    t.easing = 5;
                    else if (es == "elastic")                   t.easing = 6;
                    else if (es == "expo")                      t.easing = 7;
                    else if (es == "inBack")                    t.easing = 8;
                    else if (es == "inOutBack")                 t.easing = 9;
                    else if (es == "quint")                     t.easing = 10;
                    else if (es == "sine")                      t.easing = 11;
                    else
                    {
                        // ★以前は未知の名前を黙って無視し、既定の linear で動いていた。
                        //   prelude の Tween が使う名前（outQuad / inCubic 等）とは**別の語彙**で、
                        //   共通なのは "linear" だけなので、取り違えは普通に起きる。
                        Logger::Warn("tweenUi: 未知の easing '{}' です。linear を使います。"
                                     "使えるのは linear/in/out/inOut/back/bounce/elastic/expo/"
                                     "inBack/inOutBack/quint/sine（prelude の Tween の ease とは別語彙）",
                                     es);
                    }
                }
                else if (eo.is<int>())
                {
                    t.easing = std::clamp(eo.as<int>(), 0, 11);
                }
            }
            const float dx = params.get_or("dx", 0.0f);
            const float dy = params.get_or("dy", 0.0f);
            if (dx != 0.0f || dy != 0.0f) { t.hasMove = true; t.moveDelta = {dx, dy}; }
            if (sol::object v = params["scale"]; v.is<float>())
            {
                const float sc = (std::max)(0.0f, v.as<float>());
                t.hasScaleX = t.hasScaleY = true;
                t.scaleXTo = t.scaleYTo = sc;
            }
            if (sol::object v = params["scaleX"]; v.is<float>())
            { t.hasScaleX = true; t.scaleXTo = (std::max)(0.0f, v.as<float>()); }
            if (sol::object v = params["scaleY"]; v.is<float>())
            { t.hasScaleY = true; t.scaleYTo = (std::max)(0.0f, v.as<float>()); }
            if (sol::object v = params["alpha"]; v.is<float>())
            { t.hasAlpha = true; t.alphaTo = std::clamp(v.as<float>(), 0.0f, 1.0f); }
            if (sol::object v = params["rotate"]; v.is<float>())
            { t.hasRotate = true; t.rotTo = v.as<float>(); }
            if (sol::object v = params["color"]; v.is<sol::table>())
            {
                sol::table ct = v.as<sol::table>();
                t.hasColor = true;
                t.colTo = {(std::max)(0.0f, ct.get_or(1, 1.0f)),
                           (std::max)(0.0f, ct.get_or(2, 1.0f)),
                           (std::max)(0.0f, ct.get_or(3, 1.0f))};
            }
            if (sol::object v = params["shake"]; v.is<float>())
            {
                t.hasShake  = true;
                t.shakeAmp  = (std::max)(0.0f, v.as<float>());
                t.shakeFreq = (std::max)(0.1f, params.get_or("shakeFreq", 24.0f));
            }
            if (sol::object v = params["fill"]; v.is<float>())
            { t.hasFill = true; t.fillTo = std::clamp(v.as<float>(), 0.0f, 1.0f); }
            if (sol::object v = params["countTo"]; v.is<double>())
            {
                t.hasCount = true;
                t.countTo  = v.as<double>();
                if (sol::object f = params["countFrom"]; f.is<double>())
                { t.countFromSet = true; t.countFrom = f.as<double>(); }
                // printf 書式は [%][フラグ/幅/.精度][d|f] だけ許可（%s 等の書式事故防止）
                std::string fmt = params.get_or("countFmt", std::string("%d"));
                bool ok = fmt.size() >= 2 && fmt.front() == '%'
                          && (fmt.back() == 'd' || fmt.back() == 'f');
                for (size_t i = 1; ok && i + 1 < fmt.size(); ++i)
                {
                    const char ch = fmt[i];
                    ok = (ch >= '0' && ch <= '9') || ch == '.' || ch == '-' || ch == '+'
                         || ch == ' ' || ch == '#';
                }
                t.countFmt = ok ? fmt : std::string("%d");
            }
            if (sol::object v = params["onComplete"]; v.is<sol::function>())
            {
                // 完了フレームの UI 更新後に 1 回呼ばれる（SE 同期・演出チェーン用）。
                // UITweenState は Stop/ランタイムシーン切替の ResetRuntimeState で
                // Lua ステート破棄より先に消えるため、参照の残留はない
                sol::function fn = v.as<sol::function>();
                t.onComplete = [fn]() {
                    sol::protected_function pf = fn;
                    const std::string budgetLabel = "tweenUi onComplete";
                    scriptbudget::Guard budget(fn.lua_state(), &budgetLabel, "tween");
                    auto r = pf();
                    if (!r.valid())
                    {
                        sol::error err = r;
                        Logger::Warn("tweenUi onComplete エラー: {}", err.what());
                    }
                };
            }
            if (!t.hasMove && !t.hasScaleX && !t.hasScaleY && !t.hasAlpha && !t.hasRotate
                && !t.hasColor && !t.hasShake && !t.hasFill && !t.hasCount)
                return;
            reg.get_or_emplace<UITweenState>(h).tweens.push_back(t);
        },
        // 進行中の tween を全部打ち切る（連打対策。DOTween の Kill 相当）。視覚値は
        // 既定(等倍/不透明)へ戻す。UIAnimator の出現/ループには影響しない
        "stopUiTweens", [](Scene& s, sol::object target) {
            auto& reg = s.GetRegistry();
            entt::entity h = entt::null;
            if (target.is<Entity>()) h = target.as<Entity>().GetHandle();
            else if (target.is<double>())
                h = static_cast<entt::entity>(static_cast<std::uint32_t>(target.as<double>()));
            if (h == entt::null || !reg.valid(h)) return;
            if (auto* tw = reg.try_get<UITweenState>(h))
                *tw = UITweenState{};
        },
        // 表示して出現アニメを最初から再生（UIAnimator 無しなら visible=true だけ）。
        "showUi", [](Scene& s, sol::object target) {
            auto& reg = s.GetRegistry();
            entt::entity h = entt::null;
            if (target.is<Entity>()) h = target.as<Entity>().GetHandle();
            else if (target.is<double>())
                h = static_cast<entt::entity>(static_cast<std::uint32_t>(target.as<double>()));
            if (h == entt::null || !reg.valid(h)) return;
            if (reg.all_of<UIRect>(h))          reg.get<UIRect>(h).visible = true;
            else if (reg.all_of<UICanvas>(h))   reg.get<UICanvas>(h).visible = true;
            if (auto* an = reg.try_get<UIAnimator>(h)) { an->_t = 0.0f; an->_mode = 0; }
            // ★タイプライターも頭出しする。_twT は可視/不可視に関係なく進み続けるので、
            //   hideUi → showUi で開き直した会話ウィンドウは全文表示で出ていた
            //   （エディタで visible=false のまま置いたものは Play 開始からの経過ぶん進む）。
            if (auto* tx = reg.try_get<UIText>(h)) tx->_twT = 0.0f;
            for (auto [ce, ct, ctx2] : reg.view<Transform, UIText>().each())
                if (ct.parent == h) ctx2._twT = 0.0f;   // 直下の子も
        },
        // 出現アニメの逆再生で消す（UIAnimator 無し/出現アニメ無しなら即 visible=false）。
        // 消えた後に戻すのは showUi（setUiVisible では戻らない）。
        "hideUi", [](Scene& s, sol::object target) {
            auto& reg = s.GetRegistry();
            entt::entity h = entt::null;
            if (target.is<Entity>()) h = target.as<Entity>().GetHandle();
            else if (target.is<double>())
                h = static_cast<entt::entity>(static_cast<std::uint32_t>(target.as<double>()));
            if (h == entt::null || !reg.valid(h)) return;
            auto* an = reg.try_get<UIAnimator>(h);
            if (an && an->showAnim != 0)
            {
                if (an->_mode != 4) { an->_t = 0.0f; an->_mode = 3; }
            }
            else if (reg.all_of<UIRect>(h))     reg.get<UIRect>(h).visible = false;
            else if (reg.all_of<UICanvas>(h))   reg.get<UICanvas>(h).visible = false;
        },
        // 配置済み Gimmick コンポーネントを持つ全エンティティを列挙し、
        // パラメータ付きの配列(1始まり)で返す。ゲームスクリプトが動き/当たり判定を駆動する。
        // 各要素: { e=Entity, name=, kind=, period=, phase=, amplitude=, threshold=, solid=, deadly= }
        "gimmicks", [this](Scene& s) -> sol::table {
            auto& reg = s.GetRegistry();
            sol::table arr = m_lua->create_table();
            int idx = 1;
            auto view = reg.view<Gimmick, Transform, NameTag>();
            for (auto e : view)
            {
                const auto& g  = view.get<Gimmick>(e);
                const auto& nm = view.get<NameTag>(e);
                sol::table t = m_lua->create_table();
                t["e"]         = Entity(e, &reg);
                t["name"]      = nm.name;
                t["kind"]      = g.kind;
                t["period"]    = g.period;
                t["phase"]     = g.phase;
                t["amplitude"] = g.amplitude;
                t["threshold"] = g.threshold;
                t["solid"]     = g.solid;
                t["deadly"]    = g.deadly;
                arr[idx++] = t;
            }
            return arr;
        },
        // タグで列挙（filter汎用化・RTS群選択）。エンティティ名(string)の配列(1始まり)を返す。
        // 例: for _, name in ipairs(scene:queryByTag("enemy")) do local a = actor(name) ... end
        "queryByTag", [this](Scene& s, const std::string& tag) -> sol::table {
            auto& reg = s.GetRegistry();
            sol::table arr = m_lua->create_table();
            int idx = 1;
            for (auto e : s.QueryByTag(tag))
                if (reg.all_of<NameTag>(e))
                    arr[idx++] = reg.get<NameTag>(e).name;
            return arr;
        },
        // XZ矩形(+任意タグ)で列挙。エンティティ名(string)の配列を返す。RTS の矩形選択向け。
        // 例: scene:queryInBox(minX,minZ,maxX,maxZ) / scene:queryInBox(...,"unit")
        "queryInBox", [this](Scene& s, float minX, float minZ, float maxX, float maxZ,
                             sol::optional<std::string> tag) -> sol::table {
            auto& reg = s.GetRegistry();
            sol::table arr = m_lua->create_table();
            int idx = 1;
            for (auto e : s.QueryInBox(minX, minZ, maxX, maxZ, tag.value_or(std::string{})))
                if (reg.all_of<NameTag>(e))
                    arr[idx++] = reg.get<NameTag>(e).name;
            return arr;
        },

        // ── シーン照明 ──────────────────────────────────────────────
        // 太陽（最初の DirectionalLight）を Light プロキシで返す。無ければ nil。
        // Lighting.setTimeOfDay 等の時間帯演出はこれを掴んで駆動する。
        "sun", [](Scene& s) -> sol::optional<LuaLight> {
            auto& reg = s.GetRegistry();
            auto view = reg.view<DirectionalLight>();
            for (auto e : view) return LuaLight{&reg, e};
            return sol::nullopt;
        },
        // ライト本数と上限。演出で光を増やしすぎて「無言で消える」のを Lua から
        // 検知できるようにする（描画側と同じ view の数え方）。
        // クラスタードライティング（Forward+）化で点/スポットの個別上限は撤廃され、
        // 今は point + spot の合計 1024 灯（1 クラスタあたりは 128 灯）。
        // 戻り: { point=, spot=, directional=, total=, maxTotal=1024, maxPerCluster=128,
        //         maxPoint=1024, maxSpot=1024 }  ※maxPoint/maxSpot は後方互換の別名
        "lightCount", [this](Scene& s) -> sol::table {
            auto& reg = s.GetRegistry();
            int np = 0, ns = 0, nd = 0;
            for (auto e : reg.view<PointLight, Transform>())       { (void)e; ++np; }
            for (auto e : reg.view<SpotLight, Transform>())        { (void)e; ++ns; }
            for (auto e : reg.view<DirectionalLight>())            { (void)e; ++nd; }
            sol::table t = m_lua->create_table();
            t["point"]       = np;
            t["spot"]        = ns;
            t["directional"] = nd;
            t["total"]         = np + ns;
            t["maxTotal"]      = 1024;  // = ClusterMath.h の kMaxSceneLights
            t["maxPerCluster"] = 128;   // = ClusterMath.h の kMaxLightsPerCluster
            t["maxPoint"]      = 1024;  // 後方互換の別名（個別上限は撤廃済み）
            t["maxSpot"]       = 1024;
            return t;
        },
        // 環境光（影の部分の明るさ）。実体は DirectionalLight.ambient なので
        // 読みは最初の太陽から、書きは全 DirectionalLight へ（シーン単位の値として扱う）。
        "getAmbient", [](Scene& s) -> float {
            auto view = s.GetRegistry().view<const DirectionalLight>();
            for (auto e : view) return view.get<const DirectionalLight>(e).ambient;
            return 0.0f;
        },
        "setAmbient", [](Scene& s, float v) {
            auto view = s.GetRegistry().view<DirectionalLight>();
            for (auto e : view) view.get<DirectionalLight>(e).ambient = v;
        },
        // リアルタイム影(CSM)の ON/OFF。false で影パスを丸ごとスキップ（軽量化/演出）。
        "getShadowsEnabled", [](Scene& s) { return s.GetShadowsEnabled(); },
        "setShadowsEnabled", [](Scene& s, bool v) { s.SetShadowsEnabled(v); },
        // スカイボックス / IBL。get は { envMapPath=, iblIntensity=, skyboxIntensity=, drawSkybox= }。
        // set は渡したキーだけ上書き（envMapPath は差し替えに再ロードが要るので実行時変更は非対応）。
        "getSkybox", [this](Scene& s) -> sol::table {
            const auto& sk = s.GetSkyboxSettings();
            sol::table t = m_lua->create_table();
            t["envMapPath"]      = sk.envMapPath;
            t["iblIntensity"]    = sk.iblIntensity;
            t["skyboxIntensity"] = sk.skyboxIntensity;
            t["drawSkybox"]      = sk.drawSkybox;
            return t;
        },
        "setSkybox", [](Scene& s, sol::table t) {
            auto& sk = s.GetSkyboxSettings();
            if (sol::optional<float> v = t["iblIntensity"])    sk.iblIntensity    = *v;
            if (sol::optional<float> v = t["skyboxIntensity"]) sk.skyboxIntensity = *v;
            if (sol::optional<bool>  v = t["drawSkybox"])      sk.drawSkybox      = *v;
        },
        // ---- 画面分割 ----
        // setSplitScreen(n): 0/1 = 解除、2..4 = 分割（区画 1 はメインカメラ）。
        "setSplitScreen", [this](Scene&, int n, sol::optional<std::string> layout) {
            if (!m_splitReq) return;
            m_splitReq->SetCount(n);
            m_splitReq->SetLayout(layout.value_or("cols"));   // n=2 のみ効く: "cols"=左右(既定) / "rows"=上下
        },
        "getSplitScreen", [this](Scene&) -> int { return m_splitReq ? static_cast<int>(m_splitReq->n) : 0; },
        // setSplitView(i, px,py,pz, tx,ty,tz, [fovDeg=60]): 区画 i（2..4）のカメラ。上は +Y。毎フレーム呼ぶ。
        "setSplitView", [this](Scene&, int i, float px, float py, float pz,
                               float tx, float ty, float tz, sol::optional<float> fov) {
            if (!m_splitReq || i < 2 || i > static_cast<int>(kSplitMaxAreas)) return;
            SplitPose& p = m_splitReq->poses[i - 1];
            p.set = true;
            p.pos[0] = px; p.pos[1] = py; p.pos[2] = pz;
            p.target[0] = tx; p.target[1] = ty; p.target[2] = tz;
            p.fovDeg = std::clamp(fov.value_or(60.0f), 1.0f, 170.0f);
        },
        // getViewSize() -> w, h: ゲーム矩形の全体（物理 px）。ui:text / ui:rect の座標系の大きさ。
        "getViewSize", [this](Scene&) {
            unsigned x = 0, y = 0, w = 1, h = 1;
            if (m_viewRectCb) m_viewRectCb(x, y, w, h);
            return std::make_tuple(static_cast<int>(w), static_cast<int>(h));
        },
        // getSplitRect(i) -> x, y, w, h（i=1..4）: ゲーム矩形の原点から見た区画 i（ui 座標系そのまま・2px の隙間込み）。
        // 分割なし / i が n 超過は i=1 に全体 (0,0,w,h)。
        "getSplitRect", [this](Scene&, int i) {
            unsigned x = 0, y = 0, w = 1, h = 1;
            if (m_viewRectCb) m_viewRectCb(x, y, w, h);
            const u32 n = m_splitReq ? m_splitReq->n : 0;
            SplitRect r{0, 0, w, h};
            if (n >= 2 && i >= 1 && i <= static_cast<int>(n))
                r = ComputeSplitRect(r, n, static_cast<u32>(i - 1), m_splitReq->layout);
            return std::make_tuple(static_cast<int>(r.x), static_cast<int>(r.y),
                                   static_cast<int>(r.w), static_cast<int>(r.h));
        }
    );

}

} // namespace dx12e
