# editor のレーン A 用の追加ソース。
# 自分のレーンのファイルだけを編集する（他レーンのファイルは触らない）。
target_sources(Editor PRIVATE
    EditorChrome.cpp       # W1-A7 計器のクロム（主尺・キャリパー・ロゴの矩形）
    IconTable.cpp          # W1-A6 アイコンの種別表（Graphite 専用の色の取得口。ThemeGraphite.gen.h をここだけが読む）
    undo/GuidIndex.cpp     # W2-A3 guid → entt の索引 / EntityRef の解決
    StatusBar.cpp         # W1-A7 ステータスバー（Graphite。黄の指針 ProgressRole::StatusJob の唯一の呼び出し元）
    panels/inspector/InspectorCommon.cpp       # W2-A8a インスペクターの節の共有部品
    panels/inspector/InspectorSectionTable.cpp # W2-A8a InspectorSections()（InspectorSectionList.inc の表）
    panels/inspector/TransformSection.cpp
    panels/inspector/RenderSection.cpp
    panels/inspector/SpriteSection.cpp
    panels/inspector/UiSection.cpp
    panels/inspector/AnimationSection.cpp
    panels/inspector/AiSection.cpp
    panels/inspector/AudioSection.cpp
    panels/inspector/WorldSection.cpp
    panels/inspector/ParticleSection.cpp
    panels/inspector/NetworkSection.cpp
    panels/inspector/CameraSection.cpp
    panels/inspector/PhysicsSection.cpp
    panels/inspector/ColliderSection.cpp
    panels/inspector/MaterialSection.cpp
    panels/inspector/ScriptSection.cpp
)

# ==== lane-A:av begin ====
# AV（W2 の副レーン）の追加ソースはここへ足す（入れ子にしない）。
target_sources(Editor PRIVATE
    viewport/EditorGridDraw.cpp      # W2-A5 床グリッドの描画の本体（D3D12 だけに依存）
    viewport/EditorGridFeature.cpp   # W2-A5 IRenderFeature（EditorOverlay の帯 300）
    panels/UndoHistoryPanel.cpp      # W2-A4 Undo 履歴の窓（EC-05）
    panels/PlayLogPanel.cpp          # D3 プレイ記録パネル（純ロジックは panels/PlayLogModel.h）
    panels/GitHubPanel.cpp           # Git 強化 段階 3: GitHub 窓（PR / Issue / Actions / リリース / アカウント）
    panels/GitTeamPanel.cpp          # Git 強化 段階 4: Git チーム窓（LFS ロック / 保存点 / 競合の予報）
    viewport/EditorIconsDraw.cpp     # W2-A6 アイコン（SDF）と補助線の描画の本体（D3D12 だけに依存）
    viewport/EditorIconsCollect.cpp  # W2-A6 レジストリと選択からアイコン / 線分を集める（GPU に依存しない）
    viewport/EditorIconsFeature.cpp  # W2-A6 IRenderFeature（EditorOverlay の帯 310。Name = "EditorIcons"）
    viewport/SelectionMarks.cpp      # W2-A7 選択マーク（トンボ・寸法線・札。ImGui の背景 DrawList）
)
# ==== lane-A:av end ====
