// MCP method グループの登録表（R4 段 7。docs/REFACTOR_MAP.md の R4 段 7 の節）。
//   新しいグループの足し方: ここへ 1 行 `MCP_REGISTER(Name)` + `core/mcp/ApplicationMcpName.cpp`
//   （`void McpRegistrar::RegisterName(Application& app, McpContext& ctx)` を定義）+ core/CMakeLists.txt。Application.h は触らない。
//   ★並び順 = 登録順。同じ method 名の重複は Logger::Error になるので順序を入れ替えない。
//   展開する側が MCP_REGISTER を #define してから #include する（#undef は展開側が行う）。
//   各レーンは自分のブロックの中にだけ足す。
// ==== r4 begin ====
MCP_REGISTER(Entity)
MCP_REGISTER(Editor)
MCP_REGISTER(Render)
MCP_REGISTER(Tooling)
MCP_REGISTER(Asset)
MCP_REGISTER(Terrain)
MCP_REGISTER(Lighting)
MCP_REGISTER(Nav)
MCP_REGISTER(Git)
MCP_REGISTER(GitOps)             // Git / GitHub の追加（M-1: ステージ・履歴・差分・退避・保存点・LFS・gh_*）
MCP_REGISTER(Validate)
MCP_REGISTER(Perceive)
MCP_REGISTER(Undo)
MCP_REGISTER(Audio)
MCP_REGISTER(Ai)
MCP_REGISTER(PathTracer)
MCP_REGISTER(ReflectionProbe)    // 反射プローブ: reflection_capture / reflection_probe_stats
MCP_REGISTER(Water)              // 水面 W1: water_apply_preset
MCP_REGISTER(Foliage)            // 植生 F1
MCP_REGISTER(InstanceGroup)      // instance_group
MCP_REGISTER(Physics)            // physics_query / physics_layers / set_entity_layer（レーン P）
MCP_REGISTER(SceneBackup)               // scene_backups（list / restore / settings）
MCP_REGISTER(ImGui)              // 仮想入力モード
MCP_REGISTER(Sequence)                  // シーケンサー(.dxseq)
MCP_REGISTER(MatGraph)           // マテリアルグラフ(G2b)
MCP_REGISTER(Hardware)           // 物理ハードウェア
MCP_REGISTER(EditorUi)           // M7: editor_command_list / run / editor_state ほか
MCP_REGISTER(LaneA)              // W05-01b: レーンごとの登録口
MCP_REGISTER(LaneB)
MCP_REGISTER(LaneC)
MCP_REGISTER(LaneD)
MCP_REGISTER(Playlog)                   // [dbg-recorder] playlog_current / bookmark / list / set_status
MCP_REGISTER(PlayKeep)           // E1: play_changes（Play 中の変更を残す）
MCP_REGISTER(AssetUsage)         // E2: find_asset_users / list_unused_assets
MCP_REGISTER(GameState)          // G: game_state（game.state の get / set / list_slots）
MCP_REGISTER(Verify)             // V1: verify_scene（静的な検査）
MCP_REGISTER(InputActions)       // I: input_actions（入力アクションの list / set / remove）
MCP_REGISTER(Manifest)           // describe_mcp_manifest（meta を直接渡す最初の method）
// ==== r4 end ====
// ==== lane-A begin ====
// ==== lane-A end ====
// ==== lane-B begin ====
// ==== lane-B end ====
// ==== lane-C begin ====
// ==== lane-C end ====
// ==== lane-D begin ====
// ==== lane-D end ====
