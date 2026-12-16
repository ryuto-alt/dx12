#pragma once
//
// ActionMap の保存形式（input_bindings.json）の読み書き。純関数なのでヘッドレスにテストできる。
//
// 形式（従来の形の上位互換）:
//   { "<action>": [ {"key": <符号化済みの int>, "bind": "PAD_A", "c": [x,y,z], "thr": 0.5}, ... ],
//     "$axes": { "<action>": {"neg": [..], "pos": [..], "axis": "PAD_LX", "deadzone": 0.2} } }
//   - "key" が正（従来どおり。旧版・input.bin のバイナリ形式もこれだけを見る）。"bind" は人が読む名前で、"key" が無いときだけ使う。
//   - "$axes" は配列でないので旧版は読み飛ばす。input.bin（配布ゲームのプレイヤー保存）は軸と thr を持たない。
//
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "engine/input/ActionMap.h"

namespace dx12e::actionio
{

inline constexpr const char* kAxesKey = "$axes";

inline nlohmann::json BindingToJson(const ActionMap::Binding& b)
{
    nlohmann::json j = {{"key", b.key}, {"c", nlohmann::json::array({b.c.x, b.c.y, b.c.z})}};
    const std::string name = inputbind::FormatBinding(b.key);
    if (!name.empty()) j["bind"] = name;
    if (inputbind::IsPadAxisKey(b.key) && b.thr != 0.5f) j["thr"] = b.thr;
    return j;
}

// 読めなければ false（err に理由）。
inline bool BindingFromJson(const nlohmann::json& bj, ActionMap::Binding& out, std::string* err = nullptr)
{
    auto fail = [&](const std::string& m) { if (err) *err = m; return false; };
    if (!bj.is_object()) return fail("割り当てがオブジェクトではありません");
    int key = -1;
    if (bj.contains("key") && bj["key"].is_number_integer()) key = bj["key"].get<int>();
    else if (bj.contains("bind") && bj["bind"].is_string())
    {
        const auto k = inputbind::ParseBinding(bj["bind"].get<std::string>());
        if (!k) return fail("未知の割り当て名: " + bj["bind"].get<std::string>());
        key = *k;
    }
    else return fail("key も bind もありません");
    if (!inputbind::IsValidEncodedKey(key)) return fail("範囲外の key=" + std::to_string(key));
    DirectX::XMFLOAT3 c{1.0f, 0.0f, 0.0f};
    if (bj.contains("c") && bj["c"].is_array() && bj["c"].size() == 3)
        c = {bj["c"][0].get<float>(), bj["c"][1].get<float>(), bj["c"][2].get<float>()};
    float thr = 0.5f;
    if (bj.contains("thr") && bj["thr"].is_number()) thr = bj["thr"].get<float>();
    out = ActionMap::Binding{key, c, thr};
    return true;
}

inline nlohmann::json AxisToJson(const ActionMap::AxisDef& d)
{
    nlohmann::json j = nlohmann::json::object();
    nlohmann::json neg = nlohmann::json::array(), pos = nlohmann::json::array();
    for (const auto& b : d.neg) if (b.key < kHwKeyBase) neg.push_back(BindingToJson(b));
    for (const auto& b : d.pos) if (b.key < kHwKeyBase) pos.push_back(BindingToJson(b));
    j["neg"] = std::move(neg);
    j["pos"] = std::move(pos);
    if (d.axis >= 0 && d.axis < inputbind::kAxisCount) j["axis"] = inputbind::kAxisIds[d.axis];
    j["deadzone"] = d.deadzone;
    return j;
}

inline bool AxisFromJson(const nlohmann::json& j, ActionMap::AxisDef& out, std::string* err = nullptr)
{
    if (!j.is_object()) { if (err) *err = "軸アクションがオブジェクトではありません"; return false; }
    ActionMap::AxisDef d;
    for (const char* side : {"neg", "pos"})
    {
        if (!j.contains(side) || !j[side].is_array()) continue;
        for (const auto& bj : j[side])
        {
            ActionMap::Binding b{};
            if (!BindingFromJson(bj, b, err)) return false;
            (std::string(side) == "neg" ? d.neg : d.pos).push_back(b);
        }
    }
    if (j.contains("axis") && j["axis"].is_string())
    {
        const auto k = inputbind::ParseBinding(j["axis"].get<std::string>());
        if (!k || !inputbind::IsPadAxisKey(*k)) { if (err) *err = "未知の軸: " + j["axis"].get<std::string>(); return false; }
        d.axis = inputbind::PadAxisOf(*k);
    }
    if (j.contains("deadzone") && j["deadzone"].is_number()) d.deadzone = j["deadzone"].get<float>();
    out = std::move(d);
    return true;
}

// ハードウェアの擬似キー（kHwKeyBase 以上）は hardware.json が正なので書かない。
inline nlohmann::json ToJson(const ActionMap& map, bool includeAxes = true)
{
    nlohmann::json root = nlohmann::json::object();
    for (const auto& [action, list] : map.Bindings())
    {
        nlohmann::json arr = nlohmann::json::array();
        for (const auto& b : list)
        {
            if (b.key >= kHwKeyBase) continue;
            arr.push_back(BindingToJson(b));
        }
        if (arr.empty() && !list.empty()) continue;   // ハードウェアの割当しか無いアクションは書かない
        root[action] = std::move(arr);
    }
    if (includeAxes && !map.Axes().empty())
    {
        nlohmann::json axes = nlohmann::json::object();
        for (const auto& [name, d] : map.Axes()) axes[name] = AxisToJson(d);
        root[kAxesKey] = std::move(axes);
    }
    return root;
}

// 読んで map へ足す（既存は消さない。呼ぶ側が先に Clear する）。読めなかった項目の説明を warnings へ。
inline void FromJson(ActionMap& map, const nlohmann::json& root, std::vector<std::string>* warnings = nullptr)
{
    if (!root.is_object()) return;
    for (auto it = root.begin(); it != root.end(); ++it)
    {
        if (it.key() == kAxesKey)
        {
            if (!it.value().is_object()) continue;
            for (auto ax = it.value().begin(); ax != it.value().end(); ++ax)
            {
                ActionMap::AxisDef d; std::string err;
                if (AxisFromJson(ax.value(), d, &err)) map.SetAxis(ax.key(), std::move(d));
                else if (warnings) warnings->push_back("軸 " + ax.key() + ": " + err);
            }
            continue;
        }
        if (!it.value().is_array()) continue;
        for (const auto& bj : it.value())
        {
            ActionMap::Binding b{}; std::string err;
            if (BindingFromJson(bj, b, &err)) map.Bind(it.key(), b.key, b.c, b.thr);
            else if (warnings) warnings->push_back("アクション " + it.key() + ": " + err);
        }
    }
}

} // namespace dx12e::actionio
