#pragma once
// UI v2 の起動引数（main.cpp が設定し、Application が読む）。
//   --ui-v2          設定 ui.v2（prefs。既定 OFF）に関わらず、この起動だけ v2 の形の層を有効にする
//   --ui-v2-gallery  v2 を有効にしたうえで、ギャラリー窓（開発用）を開く
// ui.v2 が OFF の起動では、形の層もアイコンのアトラスも作らない（既定の見た目・コストは変わらない）。

namespace dx12e::ui::v2
{

struct CliFlags
{
    bool force = false;
    bool gallery = false;
    bool dense = false;   // --ui-v2-dense: 詰め密度（設定 ui.v2.dense と同じ。R1）
};

inline CliFlags& Cli()
{
    static CliFlags f;
    return f;
}

} // namespace dx12e::ui::v2
