#pragma once
// ===========================================================================
// ビューポートのアイコン / 補助線の「このフレーム描くか・何を元にするか」（W2-A6）。AppAccess::EditorIconsFrame が Application の状態から詰め、
// EditorIconsFeature が読む。依存はレジストリと EditorContext の前方宣言だけ（AppAccess.h から前方宣言して使う）。
// ===========================================================================
#include <entt/entt.hpp>

namespace dx12e
{
class EditorContext;
}

namespace dx12e::editoricons
{

struct IconsFrameInputs
{
    bool  draw = false;                       // このフレーム、アイコンと補助線を描くか
    entt::registry*      reg = nullptr;
    const EditorContext* ctx = nullptr;
    entt::entity viewThroughCamera = entt::null;   // いまビューがその視点のままのカメラ（一時停止した直後）。そのカメラの枠とアイコンは描かない
    float groundY = 0.0f;                     // 範囲の円を投影する地面の高さ（GridPlane があればその高さ）
    bool  hasMouse = false;                   // マウスがビューポートの上にある（ホバーを出してよい）
    float mouseX = 0.0f, mouseY = 0.0f;
};

// 直近のフレームに集めた数（UI テスト / MCP の読み取り用）。描かないフレームは 0。
struct IconsLastStats
{
    int cameraIcons = 0;
    int frustums = 0;
    int icons = 0;
    int lineSegments = 0;
};

} // namespace dx12e::editoricons
