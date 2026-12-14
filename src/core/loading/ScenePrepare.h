#pragma once
// シーンの「準備」の検証部分（純ロジック・ヘッダのみ。GPU / Application 不要）。
//   実体化（S4）より前、旧シーンを壊す S1 より前に「このシーンは解釈できるか」を確かめるのに使う。
//   形式ごとの判定をここ 1 か所にまとめる。形式は先頭の magic で自動判別する（論理パスは scenes/x.json のまま、
//   中身が JSON か クック済み .unoscene（UNOS）かは中身で決まる）。
//   UNOS の復号（cook::DecodeUnoscene）は Scene ライブラリ側にあるので、呼ぶ側が関数ポインタで渡す
//   （このヘッダを使うテストが Scene へリンクしなくて済む）。
#include <nlohmann/json.hpp>

#include <cstring>
#include <string>

namespace dx12e::loading
{
enum class SceneTextFormat { Json, Unoscene };

// 先頭の magic で形式を決める（.unoscene は "UNOS" + 32 バイト以上のヘッダ。cook::IsUnoscene と同じ判定）。
inline SceneTextFormat DetectSceneFormat(const std::string& text)
{
    return (text.size() >= 32 && std::memcmp(text.data(), "UNOS", 4) == 0) ? SceneTextFormat::Unoscene
                                                                          : SceneTextFormat::Json;
}

// .unoscene のバイト列 → シーンの JSON の木（失敗したら false と理由）。cook::DecodeUnoscene の薄い包みを渡す。
using UnosDecodeFn = bool (*)(const std::string& bytes, nlohmann::json& root, std::string& err);

// text がシーンとして解釈できるなら true。できなければ理由を err へ（旧シーンへは触れないための門）。
// 解釈できた中身（JSON の木。UNOS は復号した木）は out へ（呼ぶ側が参照アセットの収集に使い回す。二重に解釈しない）。
// fmt が Unoscene なのに unosDecode が無いときは、形式を読めないものとして断る。
inline bool ValidateSceneText(const std::string& text, SceneTextFormat fmt, nlohmann::json& out, std::string& err,
                              UnosDecodeFn unosDecode = nullptr)
{
    if (text.empty()) { err = "シーンファイルが空です"; return false; }
    if (fmt == SceneTextFormat::Unoscene)
    {
        out = nlohmann::json();
        if (!unosDecode) { err = "クック済みシーン（.unoscene）を読む機能がありません"; return false; }
        if (!unosDecode(text, out, err) || !out.is_object())
        {
            out = nlohmann::json();
            if (err.empty()) err = "クック済みシーンを解釈できません（壊れているか、途中で切れています）";
            return false;
        }
        return true;
    }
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
