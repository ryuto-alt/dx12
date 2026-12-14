#pragma once
// シーンの「準備」の検証部分（純ロジック・ヘッダのみ。GPU / Application 不要）。
//   実体化（S4）より前、旧シーンを壊す S1 より前に「このシーンは解釈できるか」を確かめるのに使う。
//   形式ごとの判定をここ 1 か所にまとめる。L3 の SceneSerializer::BeginLoad / .unoscene が入ったら、
//   ValidateSceneText の中身（と Application 側の PrepareSceneData の読み）だけを置き換える。
#include <nlohmann/json.hpp>

#include <string>

namespace dx12e::loading
{
enum class SceneTextFormat { Json };

// text がシーンとして解釈できるなら true。できなければ理由を err へ（旧シーンへは触れないための門）。
// 解釈できた中身は out へ（呼ぶ側が参照アセットの収集に使い回す。二重に解釈しない）。
inline bool ValidateSceneText(const std::string& text, SceneTextFormat /*fmt*/, nlohmann::json& out, std::string& err)
{
    if (text.empty()) { err = "シーンファイルが空です"; return false; }
    out = nlohmann::json::parse(text, nullptr, /*allow_exceptions=*/false);
    if (out.is_discarded() || !out.is_object())
    {
        out = nlohmann::json();
        err = "シーンの JSON を解釈できません（壊れているか、途中で切れています）";
        return false;
    }
    return true;
}
}   // namespace dx12e::loading
