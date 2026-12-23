#pragma once
//
// 配布ゲームへ出荷する設定の既定値（許可リスト）。正本は docs/perf/SETTINGS_ALLOWLIST.md の「出荷してよい既定値」の表。
// ビルドは開発機の settings.json から「このリストにあるキーだけ」を取り出して pak の kShippedSettingsEntry へ入れる
// （exe の隣へ settings.json をコピーするのはやめた）。リストに無いキー（エディタ専用・Lua の savePersist の名残）は
// 出荷しない。ゲーム側は Application::LoadPersistStore が ReadShippedSettings で既定値を取り込み、
// プレイヤーの保存（exe の隣の settings.json。段 E で %LOCALAPPDATA% の settings.bin へ移る）が上書きする。
//
// video_w / video_h / video_mode は許可リストの表にあるが「プレイヤーの画面ごとに違うので既定は指定なし(0)を出す」
// 方針（メモ 4）なので、0 と同じ=キーを出さないことで表す（読み手の既定値が 0 のため結果は同じ）。
//
// 形式（小さなバイナリ。JSON ではない）:
//   u32 magic 'UNSD' / u32 version(1) / u32 count / count × { u16 keyLen, key, f64 value }
//
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace dx12e::vfs
{

inline constexpr const char* kShippedSettingsEntry = "__settings_defaults__";
inline constexpr const char* kShippedInputEntry    = "__input_bindings_defaults__";

inline constexpr const char* kShippedSettingKeys[] = {
    "video_vsync", "video_fps", "render_scale", "drs_enabled", "drs_target_ms", "drs_min_scale", "drs_max_scale",
    "shadow_quality", "shadow_csm_lambda", "shadow_csm_band", "shadow_depth_bias",
    "texture_compression", "render_instancing", "instance_gpu_threshold", "render_clustered",
    "render_depth_prepass", "render_occlusion_culling",
    "scene_transition_type", "scene_transition_dur",
    "feature_dlss", "feature_ssgi", "feature_raytracing",
};

inline bool IsShippedSettingKey(const std::string& key)
{
    for (const char* k : kShippedSettingKeys)
        if (key == k) return true;
    return false;
}

inline std::vector<uint8_t> PackShippedSettings(const std::map<std::string, double>& m)
{
    std::vector<uint8_t> out;
    auto put = [&](const void* p, std::size_t n) { const auto* b = static_cast<const uint8_t*>(p); out.insert(out.end(), b, b + n); };
    const uint32_t magic = 0x44534E55u /* 'UNSD' */, ver = 1, count = static_cast<uint32_t>(m.size());
    put(&magic, 4); put(&ver, 4); put(&count, 4);
    for (const auto& [k, v] : m)
    {
        const uint16_t kl = static_cast<uint16_t>(k.size());
        put(&kl, 2); put(k.data(), k.size()); put(&v, 8);
    }
    return out;
}

inline bool UnpackShippedSettings(const std::vector<uint8_t>& b, std::map<std::string, double>& out)
{
    std::size_t p = 0;
    auto get = [&](void* dst, std::size_t n) { if (b.size() - p < n) return false; std::memcpy(dst, b.data() + p, n); p += n; return true; };
    uint32_t magic = 0, ver = 0, count = 0;
    if (!get(&magic, 4) || !get(&ver, 4) || !get(&count, 4) || magic != 0x44534E55u || ver != 1) return false;
    for (uint32_t i = 0; i < count; ++i)
    {
        uint16_t kl = 0;
        if (!get(&kl, 2) || b.size() - p < kl) return false;
        std::string k(reinterpret_cast<const char*>(b.data() + p), kl);
        p += kl;
        double v = 0;
        if (!get(&v, 8)) return false;
        out[k] = v;
    }
    return true;
}

} // namespace dx12e::vfs
