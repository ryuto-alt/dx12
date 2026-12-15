// インスペクターの節: NetworkIdentity, NetworkTransform（W2-A8a。InspectorPanel.cpp のラムダだった節の本体を、そのまま member 関数へ移したもの）。
// 登録は InspectorSectionList.inc。状態（m_*Edit など）が InspectorPanel の member なので、節は InspectorPanel::Sec<名前> として定義する。
#include "editor/panels/inspector/InspectorCommon.h"
#include "ecs/components/NetworkIdentity.h"
#include "ecs/components/NetworkTransform.h"
#include "ecs/components/Transform.h"

namespace dx12e
{

// NetworkIdentity（マルチプレイ複製対象の印。netId/owner はランタイム表示のみ）
void InspectorPanel::SecNetworkIdentity(entt::registry& reg, EditorContext& ctx, Scene*)
{
    const EditorUiIcons* ic = ctx.icons;
    if (Common<NetworkIdentity>(reg, ctx))
    {
        bool open = IconHeader(ic, ic ? ic->entEmpty : 0, "Network Identity");
        bool removed = ComponentRemoveMenu<NetworkIdentity>(reg, ctx, ctx.selectedEntity, "Network Identity");
        if (open && !removed)
        {
            BeginEdit(reg, ctx.selectedEntity, m_netIdEdit);
            auto& ni = reg.get<NetworkIdentity>(ctx.selectedEntity);
            bool changed = false, active = false;
            if (pg::Begin("NetworkIdentity"))
            {
                changed |= pg::Float("関連半径 InterestRadius", &ni.interestRadius, 0.5f, 0.0f, 1000.0f, "%.1f", &active,
                    "0 = 常に全クライアントへ複製。>0 にすると観測者からこの距離を超えた相手へは"
                    "スナップショットを送らない（★実装済み・稼働中）");
                // ★予約フィールド。src/network/ に読者が 1 箇所も無い（権限判定は
                //   _isLocalOwner + NetworkTransform::syncMode で行っている）。
                //   触れると「設定したのに何も起きない」になるので触らせない。
                ImGui::BeginDisabled(true);
                ui::Checkbox("サーバー権威（予約・未実装）", &ni.serverAuthority);
                ImGui::EndDisabled();
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                    ImGui::SetTooltip("クライアント権威エンティティ用の予約枠。"
                                      "現状どこからも読まれないので、変えても挙動は変わらない");
                pg::Text("netId（実行時割当）", "%d", static_cast<int>(ni._netId));
                pg::Text("owner clientId", "%d", static_cast<int>(ni._owner));
                pg::End();
            }
            EndEdit(reg, ctx, ctx.selectedEntity, m_netIdEdit, changed, active, "Network Identity");
        }
    }
}
INSPECTOR_LEGACY_DRAW(NetworkIdentity)

// NetworkTransform（Transformのスナップショット複製設定。NetworkIdentityと併用）
void InspectorPanel::SecNetworkTransform(entt::registry& reg, EditorContext& ctx, Scene*)
{
    const EditorUiIcons* ic = ctx.icons;
    if (Common<NetworkTransform>(reg, ctx))
    {
        bool open = IconHeader(ic, ic ? ic->entEmpty : 0, "Network Transform");
        bool removed = ComponentRemoveMenu<NetworkTransform>(reg, ctx, ctx.selectedEntity, "Network Transform");
        if (open && !removed)
        {
            BeginEdit(reg, ctx.selectedEntity, m_netTfEdit);
            auto& nt = reg.get<NetworkTransform>(ctx.selectedEntity);
            bool changed = false, active = false;
            const char* modes[] = { "補間 Interpolated", "オーナー予測 Predicted" };
            if (pg::Begin("NetworkTransform"))
            {
                changed |= pg::Combo("同期モード SyncMode", &nt.syncMode, modes, IM_ARRAYSIZE(modes));
                pg::Label("同期する要素");
                changed |= ui::Checkbox("位置", &nt.syncPosition);
                ImGui::SameLine();
                changed |= ui::Checkbox("回転", &nt.syncRotation);
                ImGui::SameLine();
                changed |= ui::Checkbox("拡縮", &nt.syncScale);
                changed |= pg::Float("補間遅延 (ms)", &nt.interpDelayMs, 1.0f, 0.0f, 1000.0f, "%.0f", &active,
                    "受信スナップショットをこの時間だけ遅らせて補間する(ジッター吸収)");
                changed |= pg::Float("テレポート距離", &nt.snapDistance, 0.1f, 0.0f, 100.0f, "%.1f", &active);
                pg::End();
            }
            EndEdit(reg, ctx, ctx.selectedEntity, m_netTfEdit, changed, active, "Network Transform");
        }
    }
}
INSPECTOR_LEGACY_DRAW(NetworkTransform)

} // namespace dx12e
