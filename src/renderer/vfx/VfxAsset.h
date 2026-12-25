#pragma once
// ===========================================================================
// .uvfx（UnoFX のアセット。JSON）の読み書きと検証、GPU の命令列への変換（W1-BD4）。
//   GPU / D3D に依存しない純ロジック（tests/vfx_asset_test.cpp が直接リンクする）。
//
//   {
//     "uvfx": 1, "name": "...", "duration": 4.0, "loop": true,
//     "emitters": [ {
//        "name": "flame", "maxParticles": 2048,
//        "spawn":  { "rate": 80, "startDelay": 0, "bursts": [ { "t": 0, "count": 30 } ] },
//        "init":   [ { "module": "shape", ... }, { "module": "velocity", ... }, ... ],
//        "update": [ { "module": "gravity", ... }, { "module": "curlNoise", ... }, ... ],
//        "render": { "kind": "sprite", "blend": "additive", "softDistance": 0.5, "intensity": 1, ... }
//     } ]
//   }
//
//   * モジュールは書いた順に GPU が実行する（スタック）。未知のモジュール / 範囲外の値は「エラー」で読み込まない
//     （黙って捨てない）。未知のキーは警告にして残す。
//   * 読み込み → 書き出し → 読み込みで同じ内容になる（既定値を補った正規形で書く）。
// ===========================================================================
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "renderer/vfx/VfxTypes.h"

namespace dx12e::vfx
{

struct ModuleDesc
{
    std::string    module;   // "shape" / "velocity" / ...
    nlohmann::json params;   // 既定値を補った正規形（キーは module ごとに固定）
};

struct BurstDesc
{
    float t     = 0.0f;   // 秒（エフェクトの時刻）
    u32   count = 0;
};

struct SpawnDesc
{
    float rate       = 0.0f;   // 個 / 秒
    float startDelay = 0.0f;   // 秒
    std::vector<BurstDesc> bursts;   // t の昇順
};

struct RenderDesc
{
    RenderKind kind  = RenderKind::Sprite;
    Blend      blend = Blend::Additive;
    Fade       fade  = Fade::InOut;
    float softDistance = 0.5f;   // 深度との差でフェードする距離（m）。0 でソフトなし（Sphere は使わない）
    SoftMode softMode = SoftMode::Linear;   // W2-D1: linear（既定。従来の式）/ contrast / sphere
    float softContrast = 2.0f;   // contrast の指数 p（0.1..16）
    float nearFadeStart = 0.1f, nearFadeLen = 0.3f;   // カメラに近い粒子を薄くする: ビュー深度が start で 0、start+len で 1（m。len 0 は段）。正射では効かない
    SortMode sort = SortMode::Auto;   // W2-D2: auto（alpha は viewDepth、additive は none）/ viewDepth / viewDistance / oldestFirst / none
    u32   sortPriority = 8;           // 0..15。大きいほど後に描く（手前に乗る）。深度より優先
    Resolution resolution = Resolution::Full;   // W2-D3: auto / full / half（半解像度の組は低解像度の RT へ描き、深度を見て合成する）。書かない既存アセットは full（O7: 既存シーンの絵を自動では変えない）。auto は明示したときだけ品質の vfx.halfRes に従う
    bool  velocityWrite = false;      // W2-D3: true なら、不透明度が velocityAlphaMin を超える画素だけ速度の RT へ粒子の動きを書く（全解像度の組だけ）
    float velocityAlphaMin = 0.5f;
    float intensity    = 1.0f;   // 色の倍率（HDR）
    float stretch      = 0.0f;   // 速度方向への伸ばし（0 で伸ばさない）
    // フリップブック（BD7）。kind=flipbook のとき使う。texture = 炎族 / RLU / 色のアトラス。
    //   channels: fire（炎族: R 温度 G 不透明度 B 浸食場 A 発光。黒体の色）/ smoke6way（texture = RLU、flipDbf = DBF。6-way のライティング）
    //             / color（straight な RGBA をそのまま）。
    //   anchor: bottom（根元固定。四角形の下端が粒子の位置。炎と煙の枠の規約）/ center。既定は fire・smoke6way = bottom、color = center。ただし stretch > 0（火花）は center（遅くなって伸ばさない経路へ切り替わっても四角形が跳ねない）。
    //   mv: R16G16_SNORM のモーションベクトル（無ければ MV 補間なし）。mvRange: snorm 1.0 が枠 uv の何倍か（NB2 の焼き込みは 0.5）。
    std::string texture;
    u32   flipCols = 1, flipRows = 1;
    u32   flipFrames = 0;          // 0 = cols * rows
    float flipFps  = 0.0f;         // 0 = 寿命に渡って先頭から最後まで 1 回
    std::string flipChannels = "color";   // channels の無い（BD7 以前の）フリップブックは、そのままの色のアトラスとして描く
    std::string flipDbf, flipMv;
    float flipMvRange = 0.5f;
    bool  flipAnchorSet = false;   // false = channels の既定
    bool  flipAnchorBottom = true;
    float flipTempMin = 1000.0f, flipTempMax = 2800.0f, flipEmission = 3.0f;   // 炎族（K, K, 放射の倍率）
    float flipRootFade = 0.0f;     // 根元のフェード（枠の高さに対する割合 0..0.5）。空中で動く煙は 0.1〜0.2 にする（根元の行が硬く切れる）。0 = 無し
    float flipRootFadeLit = -1.0f; // VfxComponent::lights が ON の置き方で rootFade の代わりに使う値（負 = 書いていない = rootFade のまま）。既存のシーンの絵を変えずに、新しく置く炎の根元を直すため
    float flipErodeStart = 0.35f, flipErodeWidth = 0.15f;                      // 浸食（寿命の割合の開始、縁の幅）
    bool  AnchorBottom() const { return flipAnchorSet ? flipAnchorBottom : flipChannels != "color" && stretch <= 0.0f; }
};

struct EmitterDesc
{
    std::string name;
    u32         maxParticles = 1024;
    SpawnDesc   spawn;
    std::vector<ModuleDesc> init;
    std::vector<ModuleDesc> update;
    RenderDesc  render;
};

// ---- 形のあるレイヤー・放つ光・当たりのタイミング（書式は docs/VFX_LAYERS.md）----
struct EnvPoint { float x = 0.0f, y = 0.0f; };   // x は 0..1（昇順）

enum class LayerBlend : u8 { Add, Alpha, Solid, Distort };   // Add と Alpha は同じ premultiplied のブレンド（PSO も同じ）。Solid は不透明で深度を書く。Distort は背景の色をずらして読む（空気のゆがみ）

// 焼いた立体の光の格子（"light"。docs/VFX_LAYERS.md）。res = 0 なら使わない
struct LightGridDesc
{
    u32   res = 0;                       // 一番長い辺の格子の数 32〜128
    float sigma = 12.0f;                 // 濃さ 1 の遮り（1/m）
    float edge[2] = {0.02f, 0.30f};      // 焼いた濃さ → 0..1（smoothstep）
    float fire[2] = {0.20f, 1.0f};       // 焼いた温度 → 火の強さ 0..1
    float margin = 0.0f;                 // 箱を広げる割合（シェーダーが読む場所を曲げる分）
    float fade = 0.0f;                   // 終わりの何秒で濃さを 0 にするか
    float rise = 0.0f;                   // 出始めの何秒で濃さを 0 から上げるか（繰り返す素材で、まだ出ていない煙の影を見せない）
    float shadow = 0.0f;                 // 床や物に落とす影の強さ 0..1（0 = 落とさない）
    float stop[2] = {0.0f, 0.0f};        // 温度の欄が年齢の素材: 終わりの何秒前に噴くのをやめるか、年齢 1.0 が表す秒（0 = 使わない）。まだ出ていない煙と、もう出ない煙を影から除く
};

struct LayerDesc
{
    std::string name, shader;            // shader = "SlashArc" -> FxSlashArc_VS.cso / FxSlashArc_PS.cso
    u32   gridU = 1, gridV = 1, instances = 1;
    LayerBlend blend = LayerBlend::Add;
    float start = 0.0f, duration = 0.0f;   // 秒。duration 0 = エフェクトの最後まで（loop なら常に）
    float offset[3] = {0, 0, 0}, rotate[3] = {0, 0, 0}, scale[3] = {1, 1, 1};
    float intensity = 1.0f;
    std::vector<EnvPoint> envelope;      // 空 = 常に 1
    float softDistance = 0.0f;
    i32   order = 0;                     // 小さいほど先。kLayerOrderFront 以上は粒子の後に描く
    Resolution resolution = Resolution::Full;   // Full / Half
    u32   ownLights = 2;                 // 自分の lights を強い順にいくつ受けるか（2〜4。FxOwnLight / VlOwn）
    float refine = 0.0f;                 // half のとき、縁の画素だけ原寸で描き直す。縁とみなす変化の大きさ（0 = しない。0.3 前後）
    float bounds = 0.0f;                 // 画面外の判定の半径 m（レイヤーのローカル。0 = 判定しない）
    float colorA[4] = {1, 1, 1, 1}, colorB[4] = {1, 1, 1, 1}, colorC[4] = {1, 1, 1, 1};
    float params[8][4] = {};
    LightGridDesc light;
    std::string volume;                  // 焼いた立体 .uvol（assets 相対）。シェーダーは FxVolume で読む。空 = 使わない
};

inline constexpr float kLightSpecularDefault = 0.0f;
struct LightDesc
{
    float offset[3] = {0, 0, 0};
    float color[3] = {1, 1, 1};
    float intensity = 1.0f, range = 5.0f;
    float radius = 0.0f;   // 光源の大きさ m（0 = 点。specular 1 の鏡面と、物理単位の減衰だけが使う）
    float specular = kLightSpecularDefault;   // 鏡面の強さ 0..1（エフェクトの光は球ではないので、既定は映さない）
    float start = 0.0f, duration = 0.0f;
    float rise = 0.0f;     // 置いてから（start から）この秒数でなめらかに点く。loop でも最初の 1 回だけ（0 = すぐ全開）
    std::vector<EnvPoint> envelope;
    float flickerAmount = 0.0f, flickerSpeed = 8.0f;
    bool castShadow = false;   // 物の影を落とす。同時に持てる数は VfxLightShadow.h
};

struct EventDesc
{
    float t = 0.0f;
    std::string name;
    float offset[3] = {0, 0, 0};
    float radius = 0.0f;
};

// 画面の反応（置く側の VfxComponent::screen が true のときだけ効く）。形と強さは VfxScreenMath.h
enum class ScreenType : u8 { Shake, Flash, RadialBlur, Chroma, Darken, TimeScale };
struct ScreenDesc
{
    ScreenType type = ScreenType::Shake;
    float t = 0.0f, duration = 0.2f;   // 秒
    float amount = 1.0f;
    float radius = 0.0f;               // カメラとの距離で弱まり、ここで 0 になる（m）。0 = 距離で弱めない
    std::vector<EnvPoint> envelope;    // 空 = 1 から 0 へなめらかに下がる
    float offset[3] = {0, 0, 0};       // 距離を測る点と radialBlur / chroma の中心（エフェクトの中の位置 m）
    float color[3] = {1, 1, 1};        // flash の色（表示の明るさ 0..1）
    float speed = 22.0f;               // shake の速さ（1 秒に向きが変わる回数）
};

inline constexpr u32 kMaxLayersPerAsset = 24;
inline constexpr u32 kMaxScreenPerAsset = 16;
inline constexpr u32 kMaxLayerInstances = 1024;
inline constexpr u32 kMaxLightsPerAsset = 8;
inline constexpr u32 kMaxEventsPerAsset = 32;
inline constexpr u32 kMaxEnvelopePoints = 16;
inline constexpr u32 kMaxLayerCells     = 1u << 19;   // gridU * gridV * instances の上限
inline constexpr i32 kLayerOrderFront   = 100;        // order がこれ以上のレイヤーは粒子の後（手前）に描く

struct VfxAsset
{
    std::string name;
    float       duration = 0.0f;   // 秒。0 以下は「終わりなし」
    bool        loop     = true;
    std::vector<EmitterDesc> emitters;   // layers か lights か screen があれば空でもよい
    std::vector<LayerDesc>   layers;
    std::vector<LightDesc>   lights;
    std::vector<EventDesc>   events;     // t の昇順
    // 濡れた床への映り込み（"floorMirror"。省けば無し）。高さ height の水平面に、layers の鏡像を重ねる
    float mirrorStrength = 0.0f, mirrorHeight = 0.0f;
    std::vector<ScreenDesc>  screen;
    bool HasExtras() const { return !layers.empty() || !lights.empty() || !events.empty() || !screen.empty(); }
};

struct ParseResult
{
    bool        ok = false;
    std::string error;                  // ok=false のとき（"emitters[0].init[2]: ..." の形で場所つき）
    std::vector<std::string> warnings;
    VfxAsset    asset;
};

// JSON 文字列から読む。失敗したら ok=false（asset は未定義）。
ParseResult ParseUvfx(const std::string& text);
// 終わりの大きさ（init の size モジュールの end の上限）。無ければ 0。W2-D3 の resolution: auto の判定に使う。
float EmitterEndSize(const EmitterDesc& e);
// 正規形で書き出す（インデント 2）。
std::string SerializeUvfx(const VfxAsset&);

// GPU の命令列へ変換。モジュールの検証は ParseUvfx で済んでいる前提（不正なら ok=false）。
struct CompiledEmitter
{
    std::vector<GOp> init;
    std::vector<GOp> update;
    float maxLife = 0.0f;   // 寿命の最大値（init の lifetime から。終了判定に使う）
};
bool CompileEmitter(const EmitterDesc&, CompiledEmitter& out, std::string& error);

// プリセットに使えるモジュール名（ドキュメント / MCP のエラーの案内用）。
const std::vector<std::string>& InitModuleNames();
const std::vector<std::string>& UpdateModuleNames();

} // namespace dx12e::vfx
