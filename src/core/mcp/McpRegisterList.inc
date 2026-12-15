// MCP method グループの登録表（R4 段 7。docs/REFACTOR_MAP.md の R4 段 7 の節）。
//   新しいグループの足し方: ここへ 1 行 `MCP_REGISTER(Name)` + `core/mcp/ApplicationMcpName.cpp`
//   （`void McpRegistrar::RegisterName(Application& app, McpContext& ctx)` を定義）+ core/CMakeLists.txt。Application.h は触らない。
//   ★並び順 = 登録順。同じ method 名の重複は Logger::Error になるので順序を入れ替えない。
//   移行中だけ `MCP_REGISTER_MEMBER(Name)` がある: まだ Application のメンバ `RegisterMcpNameMethods()` のグループ。
//   全部移したらこのマクロごと消す。
//   展開する側が MCP_REGISTER / MCP_REGISTER_MEMBER を #define してから #include する（#undef は展開側が行う）。
//   各レーンは自分のブロックの中にだけ足す。
// ==== r4 begin ====
MCP_REGISTER_MEMBER(Entity)
MCP_REGISTER_MEMBER(Editor)
MCP_REGISTER_MEMBER(Render)
MCP_REGISTER_MEMBER(Tooling)
MCP_REGISTER_MEMBER(Asset)
MCP_REGISTER_MEMBER(Terrain)
MCP_REGISTER_MEMBER(Lighting)
MCP_REGISTER_MEMBER(Nav)
MCP_REGISTER_MEMBER(Git)
MCP_REGISTER_MEMBER(GitOps)             // Git / GitHub の追加（M-1: ステージ・履歴・差分・退避・保存点・LFS・gh_*）
MCP_REGISTER_MEMBER(Validate)
MCP_REGISTER_MEMBER(Perceive)
MCP_REGISTER_MEMBER(Undo)
MCP_REGISTER(Audio)
MCP_REGISTER(Ai)
MCP_REGISTER_MEMBER(PathTracer)
MCP_REGISTER_MEMBER(ReflectionProbe)    // 反射プローブ: reflection_capture / reflection_probe_stats
MCP_REGISTER_MEMBER(Water)              // 水面 W1: water_apply_preset
MCP_REGISTER_MEMBER(Foliage)            // 植生 F1
MCP_REGISTER_MEMBER(InstanceGroup)      // instance_group
MCP_REGISTER(SceneBackup)               // scene_backups（list / restore / settings）
MCP_REGISTER_MEMBER(ImGui)              // 仮想入力モード
MCP_REGISTER(Sequence)                  // シーケンサー(.dxseq)
MCP_REGISTER_MEMBER(MatGraph)           // マテリアルグラフ(G2b)
MCP_REGISTER_MEMBER(Hardware)           // 物理ハードウェア
MCP_REGISTER_MEMBER(EditorUi)           // M7: editor_command_list / run / editor_state ほか
MCP_REGISTER_MEMBER(LaneA)              // W05-01b: レーンごとの登録口
MCP_REGISTER_MEMBER(LaneB)
MCP_REGISTER_MEMBER(LaneC)
MCP_REGISTER_MEMBER(LaneD)
MCP_REGISTER(Playlog)                   // [dbg-recorder] playlog_current / bookmark / list / set_status
MCP_REGISTER_MEMBER(Manifest)           // describe_mcp_manifest（meta を直接渡す最初の method）
// ==== r4 end ====
// ==== lane-A begin ====
// ==== lane-A end ====
// ==== lane-B begin ====
// ==== lane-B end ====
// ==== lane-C begin ====
// ==== lane-C end ====
// ==== lane-D begin ====
// ==== lane-D end ====
