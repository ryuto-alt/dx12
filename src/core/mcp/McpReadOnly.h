#pragma once
// MCP の「シーンのデータを変えない」method の一覧（未保存フラグ / 自動保存の起動判定に使う）。
// Application から切り出したのは、単体テスト（tests/mcp_read_only_test.cpp）が同じ表を直接検査できるようにするため。
#include <string>
#include <unordered_set>

namespace dx12e
{
// シーンのデータを変えない method（未保存フラグ / トランザクション確定待ちの受付判定に使う）。
// ★読み取り専用リストの方を持つ（新しい書き込み系メソッドが増えたときに黙って漏れる側にしない）。
inline bool IsMcpReadOnlyMethod(const std::string& method)
{
    static const std::unordered_set<std::string> kReadOnly = {
        "ping", "get_mode", "get_log", "get_entity", "get_hierarchy", "list_entities",
        "list_scenes", "list_assets", "list_lights", "query_entities", "find_entity",
        "find_asset_users", "list_unused_assets",   // E2: 参照元・未使用アセット（読み取りだけ）
        "verify_scene",                              // V1: 静的な検査（何も変えない）
        "get_bounds", "get_editor_camera", "get_scene_settings", "get_post_process",
        "get_ssao", "get_ssr", "get_ssgi", "get_taa", "get_upscaler", "get_contact_shadow",
        "get_normal_filter", "get_shading", "get_vram_budget", "get_frame_latency", "set_frame_latency", "get_rt_stats", "get_viewport_prefs",
        "get_shadow_pcss", "get_volumetric_fog", "get_dxr", "get_device_caps", "get_physics_state",
        "audio_state",
        "get_shadow_stats",   // W2-C5（C の 1 語。他レーンの行と混ざらないよう別の行にしてある）
        "brain_state",
        // ビルドは出力フォルダへ書くだけでシーンのデータは変えない（未保存扱いにしない）。
        "build_game", "get_build_status", "cancel_build",
        "get_anim_state", "get_lua_component_state", "get_script_errors",
        "get_play_session", "read_lua_component", "read_shader", "describe_components",
        "describe_lua_api", "describe_anim_graph", "describe_mcp_params", "describe_mcp_manifest",
        "asset_info", "perf_stats", "diagnose", "validate_scene", "raycast",
        "raycast_precise", "overlap_box", "overlap_sphere", "pick",
        "project_world_to_screen", "screenshot", "screenshot_final", "image_encode",
        "screenshot_game_view", "read_texture", "preview_model", "ui_tree", "perceive",
        "ui_screenshot", "terrain_sample", "terrain_splat_info", "net_status",
        // トランザクションの開閉と状態はシーンのデータを変えない（rollback と undo/redo は変える）。
        "transaction_status", "transaction_begin", "transaction_commit",
        // play/stop はシーンを汚さない（Stop がスナップショットへ戻す）。
        // undo/redo は状態を変えるので入れない（安全側に倒す）。
        // アセット操作: シーンを汚すのは move_asset が参照を実際に書き換えたときだけで、
        // その場合はハンドラ内で MarkEdited を呼んでいる。ここで一律に汚すと
        // 「参照していないアセットを整理しただけ」で未保存扱いになる。
        "move_asset", "delete_asset", "import_asset",
        "benchmark", "step_frames", "play", "stop", "save_scene", "select_entity",
        "focus_camera", "look_at", "set_editor_camera", "key_down",
        "key_up", "key_press", "mouse_move", "render_debug", "eval_lua",
        // reload_scripts は env を作り直すだけでシーンのデータは変えない。
        // reload_assets も同じ（MeshRenderer の参照先を新しい実体へ差し替えるだけで、
        // シリアライズされる値は 1 つも変わらない＝未保存扱いにしてはいけない）。
        "reload_scripts", "reload_assets",
        // 仮想入力（imgui_*）は UI を触るだけでシーンのデータは変えない（編集は UI 経由で Undo に積まれる）。
        "imgui_virtual_input", "imgui_pointer", "imgui_key", "imgui_find", "imgui_screenshot",
        // M7: エディタ操作。実際の編集は UI と同じ経路（Undo に積まれ、EditSeq が進む）で起きるので、ここで一律に汚さない。
        //     editor_command_run が window.* を開いただけで「未保存」にしない。
        "editor_command_list", "editor_command_run", "editor_command_run_guarded", "editor_state", "editor_notify", "editor_select", "editor_modal",
        // M5: 安全性の method はシーンのメモリを変えない。★journal_restore を入れないと、戻したシーンファイルを
        //     自動保存がメモリ上のシーンで上書きしてしまう（復元が無かったことになる）。
        "guard_token", "journal_list", "journal_restore", "cancel",
        // シーケンサー: 文書(.dxseq)・エディタのスクラブ・Play の再生はシーンの保存されるデータを変えない
        // （スクラブは PreAnimatedState が保存の直前に必ず戻す）。sequence_autoplay だけはシーンを変えるので入れない（ハンドラ内で MarkEdited）。
        "sequence_list", "sequence_load", "sequence_save", "sequence_get", "sequence_eval",
        "sequence_scrub", "sequence_play", "sequence_stop", "sequence_apply_op",
        // DF-W1-R2B-02: 値を返すだけの getter / 統計。これらが表に無いと、呼んだだけで MarkEdited と 2 秒の自動保存が走り、
        // 開いただけのシーンが書き換わる（エディタの Grid が足され、太陽の色が丸め直される）。
        // 新しい get_* / *_stats / *_status / list_* / describe_* を足したらここへも足す（tests/mcp_read_only_test.cpp が漏れを検出する）。
        "vfx_stats", "get_taa_v2", "get_physical_camera", "get_reactive_stats", "get_taau_stats", "vg_stats", "foliage_stats", "reflection_probe_stats", "navmesh_info",
        "get_quality_preset", "get_startup_sound_mode", "get_editor_sfx", "editor_sfx_log", "get_splash_style", "get_gi_mode", "get_render_scale", "get_depth_prepass", "get_occlusion", "get_wind",
        // Git / GitHub（M-1）: シーンのメモリは変えない。作業ツリーが変わる操作は完了後に Git ワーカーがディスクとの差を見て読み直す
        // （ここで「未保存」にすると、自動保存が取り込んだシーンをメモリの古い版で上書きしてしまう）。
        "git_status", "git_branches", "git_checkout", "git_merge", "git_merge_abort", "git_commit", "git_push", "git_pull", "git_fetch",
        "git_log", "git_diff", "git_commit_suggest", "git_conflict_forecast", "git_stage", "git_unstage", "git_discard",
        "git_stash_list", "git_stash_push", "git_stash_apply", "git_stash_drop", "git_revert", "git_restore_file",
        "git_branch_create", "git_branch_delete", "git_scene_conflicts", "git_scene_resolve",
        "git_checkpoint_list", "git_checkpoint_create", "git_checkpoint_restore",
        "git_lfs_status", "git_lfs_track", "git_lfs_locks", "git_lfs_lock", "git_lfs_unlock", "git_op_status", "git_op_cancel",
        "gh_account", "gh_pr_list", "gh_pr_view", "gh_pr_create", "gh_pr_checkout", "gh_pr_merge", "gh_pr_comment",
        "gh_issue_list", "gh_issue_create", "gh_issue_comment", "gh_issue_close", "gh_run_list", "gh_run_log", "gh_run_rerun",
        "gh_release_list", "gh_release_create",
        "hw_status", "hw_flash_status", "material_graph_status", "render_reference_status",
        "list_shader_templates", "describe_shader_contract", "list_particle_layers",
        // プレイ記録（.uno/playlogs）: シーンのデータは変えない。bookmark は記録フォルダへ書くだけ、set_status は meta を書くだけ。
        "playlog_current", "playlog_bookmark", "playlog_list", "playlog_set_status",
        "lua_debug",   // D4: Lua デバッガ（シーンのデータは変えない。ブレークポイント等は .uno/debugger.json）
    };
    return kReadOnly.find(method) != kReadOnly.end();
}
} // namespace dx12e
