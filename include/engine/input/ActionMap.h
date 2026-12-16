#pragma once
//
// ActionMap — データ駆動の入力アクションマップ（Phase 4 能力カタログ）。
//
// "move" などの抽象アクションに (キー → 寄与ベクトル) を束ねる。リバインド/設定可能入力・
// 機種非依存入力の土台。キー状態の取得は呼び出し側の述語(predicate)へ委ねるので
// InputSystem に非依存で、ヘッドレスにテストできる。ジャンル語彙を含まない中立ヘッダ。
//
#include <algorithm>
#include <cstddef>
#include <functional>
#include <cmath>
#include <iterator>
#include <string>
#include <unordered_map>
#include <vector>

#include <DirectXMath.h>

#include "engine/input/InputBindingNames.h"

namespace dx12e
{

// ハードウェア（Arduino / ESP32）のチャンネルを actions へ割り当てるための擬似キーコードの下限。
// 実キー（0..255）や PAD_*（4096 台）とぶつからない値で、kHwKeyBase + バインド番号 を使う。
// 述語（KeyDownFn）がこの値以上を受けたら InputSystem でなくハードウェアへ回す。
// ★input_bindings.json へは書かない（Application::SaveActionBindings が除く）。
inline constexpr int kHwKeyBase = 0x10000;

class ActionMap
{
public:
    using KeyDownFn = std::function<bool(int)>;
    // パッドの軸の現在値（引数は inputbind::PadAxis の番号。スティックは -1..1、トリガーは 0..1）。
    using AxisFn = std::function<float(int)>;

    struct Binding { int key; DirectX::XMFLOAT3 c; float thr = 0.5f; };   // thr: 軸の方向割り当てが「押された」とみなす値

    // 軸アクション（actions.bindAxis）。neg / pos は押している間 -1 / +1、axis はアナログ（デッドゾーン適用）。
    struct AxisDef
    {
        std::vector<Binding> neg, pos;
        int   axis = -1;          // inputbind::PadAxis。-1 = アナログなし
        float deadzone = 0.2f;
    };

    // action に (key → 寄与ベクトル) を追加。移動なら方向ベクトル、ボタンなら任意。
    void Bind(const std::string& action, int key, const DirectX::XMFLOAT3& contribution, float thr)
    {
        auto& list = m_actions[action];
        for (Binding& b : list)
            if (b.key == key) { b.c = contribution; b.thr = thr; return; }
        list.push_back(Binding{key, contribution, thr});
    }
    void Bind(const std::string& action, int key, const DirectX::XMFLOAT3& contribution)
    {
        // ★同じ (action, key) は積み増さない。
        //   m_actionMap はアプリ寿命なのに、Play / Stop / ランタイムのシーン切替のたびに
        //   スクリプトが読み直されて bind が再実行される。重複を許すと寄与が合算され、
        //   **2 回目の Play で移動速度が 2 倍、3 回目で 3 倍**になる（エラーもログも無し）。
        //   配布ゲームでもタイトル↔ステージを往復するたびに 1 ずつ増えていた。
        auto& list = m_actions[action];
        for (Binding& b : list)
            if (b.key == key) { b.c = contribution; return; }   // 寄与だけ更新
        list.push_back(Binding{key, contribution});
    }

    // その action に 1 つでも割り当てがあるか（「既定値は上書きしない」判定用）。
    bool HasAction(const std::string& action) const
    {
        const auto it = m_actions.find(action);
        return it != m_actions.end() && !it->second.empty();
    }
    // ボタン用（寄与 (1,0,0)）。
    void Bind(const std::string& action, int key)
    {
        Bind(action, key, DirectX::XMFLOAT3{1.0f, 0.0f, 0.0f});
    }

    // key >= minKey の割り当てを全アクションから外す（ハードウェアの擬似キーの付け直し用）。
    // 空になったアクションは消す。
    void RemoveKeysFrom(int minKey)
    {
        for (auto it = m_actions.begin(); it != m_actions.end();)
        {
            auto& list = it->second;
            list.erase(std::remove_if(list.begin(), list.end(),
                                      [minKey](const Binding& b) { return b.key >= minKey; }),
                       list.end());
            it = list.empty() ? m_actions.erase(it) : std::next(it);
        }
    }

    void ClearBindings(const std::string& action) { m_actions.erase(action); }   // 軸の定義は残す
    void ClearAction(const std::string& action) { m_actions.erase(action); m_axes.erase(action); }
    void Clear() { m_actions.clear(); m_axes.clear(); }

    // 1 つの割り当てが今「押されている」か。軸の方向割り当ては analog の値がしきい値以上のとき。
    // prevAnalog を渡すと「このフレームで押された（しきい値を越えた瞬間）」の判定になる（キー・ボタンは down がそのまま edge を返す前提）。
    static bool BindingActive(const Binding& b, const KeyDownFn& down, const AxisFn& analog = {}, const AxisFn& prevAnalog = {})
    {
        if (inputbind::IsPadAxisKey(b.key) && analog)
        {
            const int   a = inputbind::PadAxisOf(b.key);
            const float s = inputbind::PadAxisPositive(b.key) ? 1.0f : -1.0f;
            const bool  now = analog(a) * s >= b.thr;
            if (!prevAnalog) return now;
            return now && !(prevAnalog(a) * s >= b.thr);
        }
        return down(b.key);
    }

    // down(key) が真のキーの寄与を合算して返す（移動ベクトル等）。
    DirectX::XMFLOAT3 Evaluate(const std::string& action, const KeyDownFn& down, const AxisFn& analog = {}) const
    {
        DirectX::XMFLOAT3 r{0.0f, 0.0f, 0.0f};
        auto it = m_actions.find(action);
        if (it == m_actions.end()) return r;
        for (const auto& b : it->second)
            if (BindingActive(b, down, analog)) { r.x += b.c.x; r.y += b.c.y; r.z += b.c.z; }
        return r;
    }

    // いずれかのキーが押されているか（ボタン/トリガ判定）。
    bool Active(const std::string& action, const KeyDownFn& down, const AxisFn& analog = {}, const AxisFn& prevAnalog = {}) const
    {
        auto it = m_actions.find(action);
        if (it == m_actions.end()) return false;
        for (const auto& b : it->second)
            if (BindingActive(b, down, analog, prevAnalog)) return true;
        return false;
    }

    std::size_t BindingCount(const std::string& action) const
    {
        auto it = m_actions.find(action);
        return it == m_actions.end() ? 0 : it->second.size();
    }

    // index 番目の割り当てのキーを差し替える（実行中のリバインド）。範囲外は false。
    bool Rebind(const std::string& action, std::size_t index, int key, float thr = 0.5f)
    {
        auto it = m_actions.find(action);
        if (it == m_actions.end() || index >= it->second.size()) return false;
        it->second[index].key = key;
        it->second[index].thr = thr;
        return true;
    }
    // index 番目の割り当てを外す。空になったアクションは消す。範囲外は false。
    bool RemoveAt(const std::string& action, std::size_t index)
    {
        auto it = m_actions.find(action);
        if (it == m_actions.end() || index >= it->second.size()) return false;
        it->second.erase(it->second.begin() + static_cast<std::ptrdiff_t>(index));
        if (it->second.empty()) m_actions.erase(it);
        return true;
    }

    // ---- 軸アクション ----
    void SetAxis(const std::string& action, AxisDef def) { m_axes[action] = std::move(def); }
    bool HasAxis(const std::string& action) const { return m_axes.find(action) != m_axes.end(); }
    void ClearAxis(const std::string& action) { m_axes.erase(action); }
    const std::unordered_map<std::string, AxisDef>& Axes() const { return m_axes; }

    // -1..1。pos / neg の押下（+1 / -1）とアナログ軸（デッドゾーン適用）のうち、絶対値が大きい方を採る。
    float AxisValue(const std::string& action, const KeyDownFn& down, const AxisFn& analog = {}) const
    {
        auto it = m_axes.find(action);
        if (it == m_axes.end()) return 0.0f;
        const AxisDef& d = it->second;
        float digital = 0.0f;
        for (const auto& b : d.pos) if (BindingActive(b, down, analog)) { digital += 1.0f; break; }
        for (const auto& b : d.neg) if (BindingActive(b, down, analog)) { digital -= 1.0f; break; }
        float a = 0.0f;
        if (d.axis >= 0 && analog) a = inputbind::ApplyDeadzone(analog(d.axis), d.deadzone);
        float v = std::fabs(digital) >= std::fabs(a) ? digital : a;
        return std::max(-1.0f, std::min(1.0f, v));
    }

    // 2D の入力（左スティック＋WASD のような合成）。action の割り当ての寄与 (x, y) に、
    // 軸アクション "<action>.x" / "<action>.y" の値を足し、長さが 1 を超えたら 1 に丸める（斜めが速くならない）。
    DirectX::XMFLOAT2 Vector(const std::string& action, const KeyDownFn& down, const AxisFn& analog = {}) const
    {
        const DirectX::XMFLOAT3 e = Evaluate(action, down, analog);
        float x = e.x + AxisValue(action + ".x", down, analog);
        float y = e.y + AxisValue(action + ".y", down, analog);
        const float len = std::sqrt(x * x + y * y);
        if (len > 1.0f) { x /= len; y /= len; }
        return {x, y};
    }

    // 全バインドの読み取り。保存（設定ファイルへの書き出し）と設定画面の一覧表示用。
    // ここも「入力の実体を知らない」まま済ませたいので、シリアライズ自体は呼び出し側の仕事。
    const std::unordered_map<std::string, std::vector<Binding>>& Bindings() const { return m_actions; }

private:
    std::unordered_map<std::string, std::vector<Binding>> m_actions;
    std::unordered_map<std::string, AxisDef> m_axes;
};

} // namespace dx12e
