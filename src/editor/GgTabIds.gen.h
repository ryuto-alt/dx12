// ★自動生成: tools/theme/gen_gg_tokens.py（入力 assets/editor/theme/gg/tokens.json の tabIds）。手で直さない。
// SHA を載せない（ToolWindows.h が読むので、tabIds が変わらない限り中身を変えず、再生成で再コンパイルを起こさない）。
// Graphite Gauge のタブ番号（tokens.tabIds）。番号は『パネルの種類に固定の ID』で、閉じても再利用しない。
// 同じ id が 2 行あるとき（material / lighting = コア番号と補助窓）は先に出た行が正。
#pragma once

#include <cstddef>

namespace dx12e::theme::gg
{

struct GgTabId
{
    const char*   id;      // ToolWindows の Desc::id / tokens.tabIds の id
    unsigned char no;      // 1〜99
    const char*   title;   // 日本語の表題（UTF-8）
};

inline constexpr GgTabId kTabIds[] = {
    {"hierarchy", 1, "ヒエラルキー"},
    {"layers", 2, "レイヤー"},
    {"scene", 3, "シーン"},
    {"game", 4, "ゲーム"},
    {"material", 5, "マテリアル"},
    {"inspector", 6, "インスペクター"},
    {"lighting", 7, "ライティング"},
    {"content", 8, "コンテンツブラウザ"},
    {"animation", 9, "アニメーション"},
    {"profiler", 10, "プロファイラ"},
    {"console", 11, "コンソール"},
    {"outputLog", 12, "出力ログ"},
    {"postProcess", 13, "Post Process"},
    {"postParams", 14, "Post Process パラメータ"},
    {"skybox", 15, "Skybox / IBL"},
    {"ssao", 16, "SSAO"},
    {"ssr", 17, "SSR / SSGI"},
    {"fog", 18, "Volumetric Fog"},
    {"lighting", 7, "ライティング"},
    {"engineSettings", 19, "エンジン設定"},
    {"buildSettings", 20, "ビルド設定"},
    {"sceneFlow", 21, "Scene Flow"},
    {"project", 22, "Project"},
    {"git", 23, "Git 変更"},
    {"terrain", 24, "地形ツール"},
    {"foliage", 25, "植生ツール"},
    {"sculpt", 26, "スカルプト"},
    {"navmesh", 27, "ナビメッシュ"},
    {"pathTracer", 28, "リファレンスレンダー"},
    {"particle", 29, "パーティクルエディタ"},
    {"uiEditor", 30, "UIエディタ"},
    {"uiAnim", 31, "UIアニメーション"},
    {"spriteSheet", 32, "スプライトシート"},
    {"transition", 33, "トランジション"},
    {"material", 5, "マテリアルエディタ"},
    {"materialLib", 34, "マテリアルライブラリ (Poly Haven)"},
    {"materialGraph", 35, "マテリアルグラフ"},
    {"nodeGraphSandbox", 36, "ノードグラフ サンドボックス"},
    {"audioMixer", 37, "オーディオミキサー"},
    {"mcp", 38, "MCP / AI Bridge"},
    {"network", 39, "Network"},
    {"networkSettings", 40, "Network 設定"},
    {"hardware", 41, "ハードウェア"},
    {"diagnostics", 42, "エンジン診断 (UI 自動テスト)"},
    {"undoHistory", 43, "Undo 履歴"},
};
inline constexpr size_t kTabIdCount = sizeof(kTabIds) / sizeof(kTabIds[0]);

// id の番号。無ければ 0。
constexpr unsigned char TabNoOf(const char* id)
{
    for (const GgTabId& t : kTabIds)
    {
        const char* a = t.id; const char* b = id;
        while (*a && *a == *b) { ++a; ++b; }
        if (*a == *b) return t.no;
    }
    return 0;
}

} // namespace dx12e::theme::gg
