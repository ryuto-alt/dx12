#!/bin/sh
# W2-A8a: InspectorPanel.cpp の分割が「移動」だけであることの確認（PR に出力を添付する）。--old-ref は分割前のコミット。
OLD=${1:-HEAD}
D=src/editor/panels
python -X utf8 tools/dev/verify_move.py --old-ref "$OLD" --sections $D/InspectorPanel.cpp --files $D/inspector/*Section.cpp || exit 1
python -X utf8 tools/dev/verify_move.py --old-ref "$OLD" --replace "zzz=yyy" \
  --allow-decl "shaderparams=>inspcommon" \
  --allow-body "DrawNamedShaderParams=既定の引数（= nullptr）を宣言側（InspectorCommon.h）へ" \
  --allow-body "IconHeader=既定の引数（= 0）を宣言側（InspectorCommon.h）へ" \
  --allow-body "FlushLuaPropDragIfStale=無名名前空間の本体を inspcommon から呼ぶ入口を足した（ScriptSection.cpp）" \
  --allow-body "ScriptPicker=同上（Add Component から呼ぶ入口）" \
  --allow-body "InspectorPanel::Render=節のラムダ 42 個 + LuaScript を InspectorSections() の走査へ置き換え（本体は --sections で別に比較）" \
  --allow-body "InspectorSections=表の組み立てを InspectorSectionTable.cpp へ（本体は同じ）" \
  --allow-body "ComponentRemoveMenu=W2-A3: ComponentEditCommand を MakeEditCommand（UndoComponentTraits 経由）へ" \
  --allow-body "EndEdit=W2-A3: 同上" \
  --allow-body "SetComponentOnSelection=W2-A3: 同上" \
  --allow-body "TagPresenceCommand::Apply=W2-A3: エンティティを EntityRef（guid）で持つ" \
  --allow-body "InspectorPanel::RenderEngineSettings=W2-A10: 窓名を表示名###旧ID にし旧設定を移行" \
  --allow-body "RunInspectorBlocks=並びの計算を insp::EffectiveOrder（InspectorLogic.h。テスト可能にした）へ。比較の規則は同じ" \
  --files $D/InspectorPanel.cpp $D/InspectorPanel.h $D/inspector/InspectorCommon.h $D/inspector/InspectorCommon.cpp $D/inspector/InspectorEditOps.h $D/inspector/ScriptSection.cpp $D/inspector/InspectorSectionTable.cpp src/editor/InspectorLogic.h
