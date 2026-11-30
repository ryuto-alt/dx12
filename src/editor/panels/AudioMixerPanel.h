#pragma once

// ===== オーディオ・ミキサー窓 =====
// 鳴っている音を「見て」調整するための独立フローティング窓（メニュー「ツール > オーディオミキサー」）。
//   ・バスごとのストリップ: メーター（RMS の帯 + ピークの線、dBFS）/ フェーダー / ミュート / ローパス
//   ・スナップショット: 定義済みの一覧から選んで秒数を決めて切り替え（遷移の進み具合も出す）
//   ・リバーブ: 今効いているゾーン・響きの量・残響時間
//   ・ボイス一覧: 音名 / バス / 優先度 / 聞こえ具合(dB) / 距離 / 遮蔽 / 実 or 仮想（理由）/ 位置
// 値は AudioSystem から毎フレーム読むだけで、エディタ側に状態を持たない（MCP audio_state と同じ出所）。
// フェーダー等の操作は AudioSystem のバス設定を直接変える＝ Play 中の Lua の setBusVolume と同じ値。
// フェーダーの値は EditorPrefs（"audio.bus.<名前>.volume"）へ保存し、窓を開き直したとき・エディタを起動し直したときに同じ値へ戻す（BUG-40）。
// シーンのファイルには入れない（SceneSerializer は W2 で凍結）。ミックスの正はゲームのスクリプトかオプション画面。

#include <cmath>
#include <string>

namespace dx12e
{

class AudioSystem;
class EditorContext;

// ---- BUG-40（W2-A9）: フェーダーの位置と表示の dB を同じ値から出す純関数（tests/audio_mixer_fader_test.cpp が検証）----
// 表示の dB は「実効ゲイン（音量 × スナップショット × ミュート）」。つまみもこの値で置く（以前は音量そのままで、
// reverb が −99.9 dB 表示なのにつまみが 0 dB の位置にあった）。−99.9 dB（実効 0）ならつまみは最小（左端 / 下端）。
inline constexpr float kFaderMinDb = -99.9f;
inline constexpr float kFaderMax   = 2.0f;   // 線形 0..2（+6 dB）
inline float FaderDisplayDb(float effectiveGain)
{
    if (!(effectiveGain > 0.0f)) return kFaderMinDb;
    float db = 20.0f * std::log10(effectiveGain);
    return db < kFaderMinDb ? kFaderMinDb : db;
}
inline float FaderPosition(float effectiveGain)   // つまみの値（線形 0..kFaderMax）。表示の dB と同じ出どころ
{
    if (!(effectiveGain > 0.0f)) return 0.0f;
    return effectiveGain > kFaderMax ? kFaderMax : effectiveGain;
}
// つまみを動かした値（実効ゲイン）から、保存・設定する音量（ユーザー設定）へ戻す。スナップショット補正が 0 に近いときは補正を掛けない。
// 結果は従来の音量の範囲（0..kFaderMax）に収める（スナップショット補正が小さいと割り算で範囲外の大きな値になるため）。
inline constexpr float kFaderSnapshotEps = 1e-4f;
inline float FaderToVolume(float faderValue, float snapshotGain)
{
    const float v = snapshotGain > kFaderSnapshotEps ? faderValue / snapshotGain : faderValue;
    return v < 0.0f ? 0.0f : (v > kFaderMax ? kFaderMax : v);
}
// つまみで音量を変えられる状態か。ミュート中・スナップショット補正が 0 のときは、つまみの位置（実効ゲイン）が 0 に張り付き、
// 動かしても聞こえる音が変わらないので操作させない（見えない所で保存値が変わるのを防ぐ）。
inline bool FaderEditable(bool muted, float snapshotGain) { return !muted && snapshotGain > kFaderSnapshotEps; }
// 保存先（EditorPrefs。シーンのファイルの形は W2 で誰も変えないので、シーンを開き直しても同じ値へ戻すための置き場）
inline std::string FaderPrefKey(const std::string& bus) { return "audio.bus." + bus + ".volume"; }

// ctx.showAudioMixer が false なら何もしない。EditorLayer が毎フレーム 1 回呼ぶ。
void RenderAudioMixerPanel(AudioSystem* audio, EditorContext& ctx);

} // namespace dx12e
