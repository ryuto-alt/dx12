// ScriptEngine::RegisterBindingsFx — ScriptEngine.cpp から移した Lua バインドの一部(中身は元のまま)。共有物は ScriptEngineBindCommon.h。
#include "scripting/ScriptEngineBindCommon.h"
#include "scripting/ScriptVfxApi.h"
#include "ecs/components/MeshRenderer.h"
#include "ecs/components/ParticleEmitter.h"
#include "ecs/components/Trigger.h"
#include "renderer/vfx/VfxRuntime.h"

namespace dx12e
{

void ScriptEngine::RegisterBindingsFx()
{
    auto& lua = *m_lua;

    // --- パーティクル / VFX（fx テーブル）---
    // fx:burst{...} 飛散, fx:ring{...} 衝撃波リング, fx:pulse(amt) 画面パルス, fx:clear()
    // テーブルのキー: x,y,z,count,spread,speed,speedVar,size,sizeEnd,life,lifeVar,
    //                r,g,b, rEnd,gEnd,bEnd, intensity,gravity,drag,up,dx,dy,dz
    {
        auto buildParams = [](sol::table t) -> ParticleSystem::EmitParams {
            ParticleSystem::EmitParams p;
            p.pos      = { t.get_or("x", 0.0f), t.get_or("y", 0.6f), t.get_or("z", 0.0f) };
            p.count    = t.get_or("count", 16);
            p.dir      = { t.get_or("dx", 0.0f), t.get_or("dy", 1.0f), t.get_or("dz", 0.0f) };
            p.spread   = t.get_or("spread", 1.0f);
            p.speed    = t.get_or("speed", 6.0f);
            p.speedVar = t.get_or("speedVar", 0.5f);
            p.size     = t.get_or("size", 0.4f);
            p.sizeEnd  = t.get_or("sizeEnd", 0.0f);
            p.life     = t.get_or("life", 0.6f);
            p.lifeVar  = t.get_or("lifeVar", 0.3f);
            p.color    = { t.get_or("r", 1.0f), t.get_or("g", 1.0f), t.get_or("b", 1.0f) };
            sol::optional<float> re = t["rEnd"], ge = t["gEnd"], be = t["bEnd"];
            if (re || ge || be) {
                p.hasColorEnd = true;
                p.colorEnd = { re.value_or(p.color.x), ge.value_or(p.color.y), be.value_or(p.color.z) };
            }
            p.intensity = t.get_or("intensity", 3.0f);
            p.gravity   = t.get_or("gravity", 0.0f);
            p.drag      = t.get_or("drag", 1.0f);
            p.up        = t.get_or("up", 0.0f);
            p.stretch      = t.get_or("stretch", 0.0f);       // 速度方向ストレッチ（火花/筋）
            p.turbStrength = t.get_or("turbStrength", 0.0f);  // カールノイズ乱流（煙/炎の有機的揺らぎ）
            p.turbFreq     = t.get_or("turbFreq", 1.0f);

            // 粒子の向き（任意・後方互換）: 数値 or 文字列 billboard(0)/horizontal(1)/vertical(2)
            {
                sol::object oo = t["orient"];
                if (oo.valid())
                {
                    if (oo.is<std::string>())
                    {
                        std::string s = oo.as<std::string>();
                        if      (s == "billboard")  p.orient = 0;
                        else if (s == "horizontal" || s == "ground") p.orient = 1;
                        else if (s == "vertical")   p.orient = 2;
                    }
                    else if (oo.is<double>())
                        p.orient = static_cast<int>(oo.as<double>());
                }
            }

            // --- プロシージャル質感(kind) / ブレンド / 3キー色 / 明滅（全て任意・後方互換）---
            //  kind は数値 or 文字列: glow/fire/smoke/spark/magic/electric(lightning)/ring(shockwave)/star(flare)
            int kind = 0;
            sol::object ko = t["kind"];
            if (ko.valid())
            {
                if (ko.is<std::string>())
                {
                    std::string s = ko.as<std::string>();
                    if      (s == "glow")     kind = 0;
                    else if (s == "fire")     kind = 1;
                    else if (s == "smoke")    kind = 2;
                    else if (s == "spark")    kind = 3;
                    else if (s == "magic")    kind = 4;
                    else if (s == "electric" || s == "lightning") kind = 5;
                    else if (s == "ring"     || s == "shockwave") kind = 6;
                    else if (s == "star"     || s == "flare")     kind = 7;
                }
                else if (ko.is<double>())
                {
                    kind = static_cast<int>(ko.as<double>());
                }
            }
            p.kind  = kind;
            p.blend = t.get_or("blend", kind == 2 ? 1 : 0);   // 煙は既定で α 前乗算（遮蔽）、他は加算
            sol::optional<float> rm = t["rMid"], gm = t["gMid"], bm = t["bMid"];
            if (rm || gm || bm)
            {
                p.hasColorMid = true;
                p.colorMid = { rm.value_or(p.color.x), gm.value_or(p.color.y), bm.value_or(p.color.z) };
            }
            p.flicker     = t.get_or("flicker", 0.0f);
            p.flickerFreq = t.get_or("flickerFreq", 18.0f);
            p.sizeMid     = t.get_or("sizeMid", -1.0f);     // >=0 で3キーサイズ（start→mid→end）
            p.distort     = t.get_or("distort", 0.0f);      // >0 で歪みパーティクル（熱ゆらぎ/衝撃波）
            p.light       = t.get_or("light", false);       // 明るい粒子上位をポイントライト化
            p.lightRange  = t.get_or("lightRange", 3.0f);
            // ★texture: パーティクルエディタも ParticleEmitter も texturePath を効かせるのに、
            //   fx:burst だけ読む口が無かった。エディタの「Lua コードをコピー」で貼っても
            //   画像が出ず、手で texture= を書き足しても無視される、という詰み方をしていた。
            p.texturePath = t.get_or("texture", std::string{});
            return p;
        };

        // onDeath = {…} で粒子の死亡位置に子バースト（サブエミッタ・1段のみ）。
        // 例: fx:burst{count=1, life=1.2, gravity=-9, onDeath={kind="spark", count=24, speed=5}}
        // gpu = true で GPUパーティクル（compute シム・最大 131072・加算専用）へルーティング。
        // 例: fx:burst{gpu=true, count=20000, kind="spark", speed=12, gravity=-9}
        auto emitWithChild = [this, buildParams](sol::table t, bool ring) {
            if (t.get_or("gpu", false) && m_gpuParticleSystem)
            {
                auto p = buildParams(t);
                GpuParticleSystem::EmitRequest r;
                r.pos    = p.pos;
                r.count  = static_cast<u32>((std::max)(p.count, 0));
                r.dir    = p.dir;
                r.spread = p.spread;
                r.col0   = { p.color.x * p.intensity, p.color.y * p.intensity, p.color.z * p.intensity };
                r.speed  = p.speed;
                const auto& ce = p.hasColorEnd ? p.colorEnd : p.color;
                r.col1   = { ce.x * p.intensity, ce.y * p.intensity, ce.z * p.intensity };
                r.speedVar = p.speedVar;
                r.size0 = p.size;    r.size1 = p.sizeEnd;
                r.life  = p.life;    r.lifeVar = p.lifeVar;
                r.gravity = p.gravity; r.drag = p.drag; r.up = p.up;
                r.turb  = p.turbStrength;
                r.kind  = p.kind;
                r.stretch = p.stretch;
                r.ring  = ring;   // ★これが無いと fx:ring{gpu=true} が球状バーストになる
                // GPU 経路は入れ子放出を持たない。黙って無視すると
                // 「gpu を外すと連鎖するのに付けると連鎖しない」になるので名指しで警告する。
                if (t["onDeath"].valid())
                {
                    static bool warned = false;
                    if (!warned) { warned = true;
                        Logger::Warn("fx: gpu=true では onDeath(入れ子放出)は使えません。無視します"
                                     "（gpu を外すか、死亡時に Lua 側で fx:burst してください）"); }
                }
                m_gpuParticleSystem->Emit(r);
                return;
            }
            if (!m_particleSystem) return;
            auto p = buildParams(t);
            p.ring = ring;
            sol::optional<sol::table> od = t["onDeath"];
            if (od)
            {
                auto child = buildParams(*od);
                child.ring = od->get_or("ring", false);
                m_particleSystem->Emit(p, &child);
            }
            else
            {
                m_particleSystem->Emit(p);
            }
        };

        auto fx = lua.create_named_table("fx");
        fx.set_function("burst", [emitWithChild](sol::object, sol::table t) {
            emitWithChild(t, false);
        });
        fx.set_function("ring", [emitWithChild](sol::object, sol::table t) {
            emitWithChild(t, true);
        });
        fx.set_function("pulse", [this](sol::object, sol::optional<float> amt) {
            if (m_particleSystem) m_particleSystem->AddPulse(amt.value_or(0.5f));
        });
        fx.set_function("clear", [this](sol::object) {
            if (m_particleSystem) m_particleSystem->Clear();
        });
        // fx:beam{ x0,y0,z0, x1,y1,z1, width, r,g,b, intensity, life, kind } 連続ビーム/火柱/稲妻
        fx.set_function("beam", [this](sol::object, sol::table t) {
            if (!m_particleSystem) return;
            ParticleSystem::BeamParams b;
            b.p0 = { t.get_or("x0", 0.0f), t.get_or("y0", 0.0f), t.get_or("z0", 0.0f) };
            b.p1 = { t.get_or("x1", 0.0f), t.get_or("y1", 1.0f), t.get_or("z1", 0.0f) };
            b.width     = t.get_or("width", 0.3f);
            b.color     = { t.get_or("r", 1.0f), t.get_or("g", 1.0f), t.get_or("b", 1.0f) };
            b.intensity = t.get_or("intensity", 6.0f);
            b.life      = t.get_or("life", 0.06f);
            int kind = 0;
            sol::object ko = t["kind"];
            if (ko.valid())
            {
                if (ko.is<std::string>())
                {
                    std::string s = ko.as<std::string>();
                    if      (s == "electric" || s == "lightning") kind = 1;
                    else if (s == "fire")                          kind = 2;
                    else                                           kind = 0;  // energy
                }
                else if (ko.is<double>()) kind = static_cast<int>(ko.as<double>());
            }
            b.kind = kind;
            m_particleSystem->EmitBeam(b);
        });

        // ★シーンに【置いてある】放出器(ParticleEmitter)を鳴らす / 止める。
        //
        //   これが無いと、Inspector で組んだ多層エフェクト(炎+煙+火の粉)を Lua から
        //   一切起動できなかった。ワンショット(looping=false)は playOnStart か Trigger の
        //   PlayEffect でしか鳴らせず、「爆発をスクリプトの好きな瞬間に出す」が書けない
        //   ＝カットシーンや必殺技の演出が Trigger の範囲に閉じ込められていた。
        //   fx:burst は「その場で撒く」別経路なので、置いた放出器の設定は使えない。
        //
        //   使い方:  fx:play("Explosion")            -- 全レイヤー
        //            fx:play(entity, "Sparks")       -- レイヤー名を指定
        //            fx:stop("Rain")                 -- 止める(生きている粒は寿命で消える)
        //   対象は エンティティ名(string) か Entity。見つからなければ false を返して警告する。
        auto resolveEmitterTarget = [this](const sol::object& target) -> entt::entity {
            if (!m_scene) return entt::null;
            auto& reg = m_scene->GetRegistry();
            if (target.is<std::string>())
                return FindEntityByName(reg, target.as<std::string>());
            if (target.is<Entity>())
            {
                Entity e = target.as<Entity>();
                return e.IsValid() ? e.GetHandle() : entt::null;
            }
            return entt::null;
        };
        auto emitterOp = [this, resolveEmitterTarget](const sol::object& target,
                                                      const sol::optional<std::string>& layer,
                                                      bool play, const char* who) -> bool
        {
            const entt::entity e = resolveEmitterTarget(target);
            if (e == entt::null)
            {
                Logger::Warn("{}: 対象のエンティティが見つかりません（名前か Entity を渡すこと）", who);
                return false;
            }
            auto& reg = m_scene->GetRegistry();
            auto* em = reg.try_get<ParticleEmitter>(e);
            if (!em)
            {
                Logger::Warn("{}: そのエンティティに ParticleEmitter がありません", who);
                return false;
            }
            // Trigger の PlayEffect とまったく同じ操作にする（人が組んだ配線と結果が一致する）。
            auto fire = [play](ParticleLayer& l) {
                if (play) { l._active = true; l._age = 0.0f; l._emitAccum = 0.0f; }
                else      { l._active = false; }
            };
            const std::string name = layer.value_or(std::string{});
            if (name.empty()) { for (auto& l : em->layers) fire(l); return true; }
            if (ParticleLayer* l = em->FindLayer(name)) { fire(*l); return true; }
            Logger::Warn("{}: レイヤー '{}' が見つかりません（fx:layers(対象) で一覧できます）", who, name);
            return false;
        };
        fx.set_function("play", [emitterOp](sol::object, sol::object target,
                                            sol::optional<std::string> layer) {
            return emitterOp(target, layer, true, "fx:play");
        });
        fx.set_function("stop", [emitterOp](sol::object, sol::object target,
                                            sol::optional<std::string> layer) {
            return emitterOp(target, layer, false, "fx:stop");
        });
        // .uvfx を 1 回再生して、終わったら消す。当たりの時刻（events）に onEvent(ev) を呼ぶ。Play 中だけ（ScriptVfxApi.cpp）
        fx.set_function("spawn", [this](sol::object, sol::object opts, sol::this_state ts) -> sol::object {
            return ScriptVfxApi::Spawn(*this, ts, opts);
        });
        // 再生中の .uvfx の速さを変える（当たりの瞬間だけ遅くする、など）。Vfx を持たなければ false
        fx.set_function("setTimeScale", [this](sol::object, const Entity& e, float s) -> bool {
            return ScriptVfxApi::SetTimeScale(*this, e, s);
        });
        // 使う前に用意しておく（PSO と焼いた立体を裏で作る。止まらない）。受け付けた数を返す。isReady = 全部終わったか
        fx.set_function("preload", [](sol::object, sol::object list) { return ScriptVfxApi::Preload(list); });
        fx.set_function("isReady", [](sol::object) { return !vfx::Runtime::Get().PreloadBusy(); });
        // 画面の反応（揺れ・閃光など）の全体の強さ 0..1。酔いやすい人のための設定用。Play を始めるたびに 1 へ戻る
        fx.set_function("setScreenAmount", [](sol::object, float amount) { vfx::Runtime::Get().SetScreenAmount(amount); });
        fx.set_function("getScreenAmount", [](sol::object) { return vfx::Runtime::Get().ScreenAmount(); });
        // 名前が分からないと play/stop を書けないので、レイヤー名を引く口も出す。
        fx.set_function("layers", [this, resolveEmitterTarget](sol::object, sol::object target,
                                                               sol::this_state ts) -> sol::table {
            sol::state_view sv(ts);
            sol::table out = sv.create_table();
            const entt::entity e = resolveEmitterTarget(target);
            if (e == entt::null || !m_scene) return out;
            auto& reg = m_scene->GetRegistry();
            auto* em = reg.try_get<ParticleEmitter>(e);
            if (!em) return out;
            int i = 1;
            for (size_t n = 0; n < em->layers.size(); ++n)
            {
                const auto& l = em->layers[n];
                out[i++] = l.name.empty() ? ("Layer " + std::to_string(n + 1)) : l.name;
            }
            return out;
        });
    }

    // --- time: 時間 API（'.' で呼ぶ）---
    // now/dt はタイムスケール適用済み。setScale(0)=ポーズ、0.5=スローモ、2=早送り。
    // スケールは OnUpdate に渡る dt 自体に掛かるので、既存スクリプトは無改修で追従する。
    // after/every/cancel タイマーは prelude(純Lua)側で time テーブルに追加される。
    {
        sol::table tm = lua.create_named_table("time");
        tm.set_function("now",      [this] { return m_timeElapsed; });
        tm.set_function("realtime", [this] { return m_timeUnscaled; });
        tm.set_function("dt",       [this] { return m_timeDt; });
        tm.set_function("realDt",   [this] { return m_timeUnscaledDt; });
        tm.set_function("frame",    [this] { return m_timeFrame; });
        tm.set_function("getScale", [this] { return m_timeScale; });
        tm.set_function("setScale", [this](float s) { m_timeScale = (s < 0.0f) ? 0.0f : s; });
    }

    // --- Sequence: シーケンサー(.dxseq)の再生 API（'.' で呼ぶ。Play 中のゲームから）---
    // assets/sequences/<name>.dxseq を読んで再生する。既定の時計は【実時間】（time.setScale の影響を受けない）。
    // 実体は core/SequencerHost（Application が SetSequenceApi で注入）。注入が無ければ何もしない。
    //   Sequence.play(name, {rate, loop, from, clock, restoreOnEnd, delay}) -> id | nil, エラー文
    //   Sequence.stop(name|"*") / pause(name) / resume(name) / seek(name, 秒) / isPlaying(name) / duration(name) / time(name)
    {
        sol::table sq = lua.create_named_table("Sequence");
        sq.set_function("play", [this](sol::this_state ts, const std::string& name, sol::optional<sol::table> opts) -> sol::variadic_results {
            sol::state_view sv(ts);
            sol::variadic_results r;
            if (!m_sequenceApi)
            {
                r.push_back(sol::make_object(sv, sol::lua_nil));
                r.push_back(sol::make_object(sv, std::string("シーケンサーが使えない")));
                return r;
            }
            SequencePlayOptions o;
            if (opts)
            {
                sol::table t = *opts;
                o.rate         = t.get_or("rate", 1.0);
                o.from         = t.get_or("from", 0.0);
                o.startDelay   = t.get_or("delay", 0.0);
                o.restoreOnEnd = t.get_or("restoreOnEnd", true);
                const std::string clock = t.get_or("clock", std::string("real"));
                o.clockGame = (clock == "game");
                sol::object lp = t["loop"];
                if (lp.is<bool>()) o.loop = lp.as<bool>() ? 1 : 0;
                else if (lp.is<std::string>())
                {
                    const std::string m = lp.as<std::string>();
                    o.loop = (m == "pingpong") ? 2 : (m == "loop" ? 1 : 0);
                }
            }
            std::string err;
            const int id = m_sequenceApi->LuaPlay(name, o, err);
            if (id <= 0)
            {
                Logger::Warn("Sequence.play(\"{}\"): {}", name, err);
                r.push_back(sol::make_object(sv, sol::lua_nil));
                r.push_back(sol::make_object(sv, err));
                return r;
            }
            r.push_back(sol::make_object(sv, id));
            return r;
        });
        sq.set_function("stop",      [this](sol::optional<std::string> name) { return m_sequenceApi && m_sequenceApi->LuaStop(name ? *name : std::string("*")); });
        sq.set_function("pause",     [this](const std::string& name) { return m_sequenceApi && m_sequenceApi->LuaPause(name, true); });
        sq.set_function("resume",    [this](const std::string& name) { return m_sequenceApi && m_sequenceApi->LuaPause(name, false); });
        sq.set_function("seek",      [this](const std::string& name, double sec) { return m_sequenceApi && m_sequenceApi->LuaSeek(name, sec); });
        sq.set_function("isPlaying", [this](const std::string& name) { return m_sequenceApi && m_sequenceApi->LuaIsPlaying(name); });
        sq.set_function("duration",  [this](sol::this_state ts, const std::string& name) -> sol::object {
            sol::state_view sv(ts);
            const double d = m_sequenceApi ? m_sequenceApi->LuaDuration(name) : -1.0;
            return d < 0.0 ? sol::make_object(sv, sol::lua_nil) : sol::make_object(sv, d);
        });
        sq.set_function("time",      [this](sol::this_state ts, const std::string& name) -> sol::object {
            sol::state_view sv(ts);
            const double d = m_sequenceApi ? m_sequenceApi->LuaTime(name) : -1.0;
            return d < 0.0 ? sol::make_object(sv, sol::lua_nil) : sol::make_object(sv, d);
        });
    }

    // --- post / ssao: scripting/bind/Post.cpp（LuaBindList.inc 経由。W05-15）---
    {
        ScriptContext bindCtx;
        bindCtx.scene = &m_scene;
        RunAllLuaBindings(*m_lua, bindCtx);
    }

    // --- shader: カスタムシェーダーの自由枠を読み書きする（'.' で呼ぶ）---
    //
    // ★これが無いと、カスタムシェーダーは【貼れるが動かせない】。b0 の自由枠
    //   (effectValue / shaderParamsB / shaderParams) は割り当て直後すべて 0 なので、
    //   波の高さ 0・流速 0 の水面のように「貼ったのに何も起きない」状態になる。
    //   MCP の set_mesh_shader_params と同じ値を Lua からも触れるようにして、
    //   「溶ける」「凍る」「水位が上がる」を演出やゲームロジックから動かせるようにする。
    //
    //   shader.get(target)                      -> { path, effect, p1..p4, b1..b3 } / 無ければ nil
    //   shader.set(target, { effect = 0.4 })    -- 渡した項目だけ書く（部分更新）
    //   shader.set(target, { p1 = 0.6, b2 = 2 })
    //   対象は エンティティ名(string) か Entity。意味は各シェーダーのヘッダコメント参照。
    //   ルート定数なので毎フレーム呼んでも安い（Tween や演出から叩く前提）。
    {
        auto resolveMesh = [this](const sol::object& target) -> MeshRenderer* {
            if (!m_scene) return nullptr;
            auto& reg = m_scene->GetRegistry();
            entt::entity e = entt::null;
            if (target.is<std::string>())     e = FindEntityByName(reg, target.as<std::string>());
            else if (target.is<Entity>())     { Entity en = target.as<Entity>(); if (en.IsValid()) e = en.GetHandle(); }
            if (e == entt::null) return nullptr;
            return reg.try_get<MeshRenderer>(e);
        };

        sol::table sh = lua.create_named_table("shader");
        sh.set_function("get", [resolveMesh](sol::object target, sol::this_state ts) -> sol::object {
            sol::state_view sv(ts);
            MeshRenderer* mr = resolveMesh(target);
            if (!mr) return sol::make_object(sv, sol::lua_nil);
            sol::table t = sv.create_table();
            t["path"]   = mr->shaderPath;
            t["effect"] = mr->effectValue;
            t["p1"] = mr->shaderParams.x;  t["p2"] = mr->shaderParams.y;
            t["p3"] = mr->shaderParams.z;  t["p4"] = mr->shaderParams.w;
            t["b1"] = mr->shaderParamsB.x; t["b2"] = mr->shaderParamsB.y; t["b3"] = mr->shaderParamsB.z;
            return t;
        });
        sh.set_function("set", [resolveMesh](sol::object target, sol::table t) -> bool {
            MeshRenderer* mr = resolveMesh(target);
            if (!mr)
            {
                Logger::Warn("shader.set: 対象に MeshRenderer がありません（名前か Entity を渡すこと）");
                return false;
            }
            // ★渡された項目だけ書く（未指定は現状維持）。まとめて渡す params/paramsB も受ける。
            if (sol::optional<float> v = t["effect"]) mr->effectValue = *v;
            if (sol::optional<float> v = t["p1"]) mr->shaderParams.x = *v;
            if (sol::optional<float> v = t["p2"]) mr->shaderParams.y = *v;
            if (sol::optional<float> v = t["p3"]) mr->shaderParams.z = *v;
            if (sol::optional<float> v = t["p4"]) mr->shaderParams.w = *v;
            if (sol::optional<float> v = t["b1"]) mr->shaderParamsB.x = *v;
            if (sol::optional<float> v = t["b2"]) mr->shaderParamsB.y = *v;
            if (sol::optional<float> v = t["b3"]) mr->shaderParamsB.z = *v;
            if (sol::optional<sol::table> arr = t["params"])
            {
                float* dst = &mr->shaderParams.x;
                for (int i = 0; i < 4; ++i)
                    if (sol::optional<float> v = (*arr)[i + 1]) dst[i] = *v;
            }
            if (sol::optional<sol::table> arr = t["paramsB"])
            {
                float* dst = &mr->shaderParamsB.x;
                for (int i = 0; i < 3; ++i)
                    if (sol::optional<float> v = (*arr)[i + 1]) dst[i] = *v;
            }
            if (mr->shaderPath.empty())
            {
                // 値は入るが読む人が居ない。黙って成功にすると「効かない」で溶かすので言う。
                static bool warned = false;
                if (!warned)
                {
                    warned = true;
                    Logger::Warn("shader.set: カスタムシェーダーが割り当てられていません"
                                 "（値は保存されますが既定シェーダーは読みません）。先に Inspector か "
                                 "dx12_set_mesh_shader で .hlsl を割り当ててください");
                }
            }
            return true;
        });
    }

}

} // namespace dx12e
