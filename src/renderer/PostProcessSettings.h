#pragma once

#include <DirectXMath.h>
#include <string>

namespace dx12e
{
// ポストプロセスのパラメータ。Scene が保持し、シーン JSON に保存される。
// 各エフェクトは「有効/無効の bool」と「パラメータ」を持つ。
// エディタでは ON/OFF（チェックボックス）とパラメータ調整を別ウィンドウに分けている。
// エフェクトはシーンビュー・ゲームビュー両方に同じ設定で適用される。
// 編集中と Play 中で見た目を一致させ、ライティング調整をそのままゲームへ反映するため。
struct PostProcessSettings
{
    bool enabled         = true;   // マスタースイッチ（false なら全エフェクト素通し）
    bool previewInEditor = true;   // 旧設定との互換用。現在は常に Scene/Game へ同じポスト設定を適用する。

    // ── 表示変換（トーンマップ）──
    // マスターOFF でも常に適用される（シーンRT はリニアHDRなので表示変換は必須）。
    // 0=ACES（コントラスト強め・定番） 1=AgX（高輝度・高彩度光源の色割れがない/Blender4採用）
    // 2=なし（ガンマのみ。デバッグ/2D向け）
    // ▼ Q2（UE 同等化の校正）で追加。3〜5 の出力は sRGB の OETF（0〜2 は従来どおり pow(1/2.2)）:
    // 3=UE Filmic（UE 5 の既定の ACES 系。下の film* が UE の Slope/Toe/Shoulder/BlackClip/WhiteClip）
    // 4=線形（トーンマップ無し。1 でクリップするだけ。比較・校正用）
    // 5=Khronos PBR Neutral（glTF の標準ビューア用。色相を保つ）
    int tonemapper = 0;
    // UE Filmic のパラメータ（UE 5 の既定値。tonemapper=3 のときだけ効く）
    float filmSlope = 0.88f, filmToe = 0.55f, filmShoulder = 0.26f;
    float filmBlackClip = 0.0f, filmWhiteClip = 0.04f;

    // ── ライティング単位（Q2。シーン設定。露出と対で使うのでここに置く）──
    // 0=従来（点/スポットの減衰 saturate(1-d/range)^2・強度は任意単位。絵は従来と 1 ビットも変わらない）
    // 1=物理（太陽 = lux / 点・スポット = cd の逆二乗（光源半径 sourceRadius・影響半径 range の窓つき）/ 空・IBL・自己発光 = nit。
    //   シーン RT の 1.0 = 1 nit。表示への変換は下の露出モード(EV100)。詳細は docs/PARITY_HARNESS.md の Q2 節）
    // 切替はフォワード系のピクセルシェーダを別バリアント(*Phys_PS.cso)へ差し替える（GPU 待ちを 1 回挟む）。
    int   lightingUnits = 0;

    // ── 露出モード（Q2）──
    // 0=従来（exposureOn/exposure の乗算と autoExposureOn。絵は従来と 1 ビットも変わらない）
    // 1=手動 EV100: 係数 = 1/(1.2·2^(ev100 − evComp))。ev100=15（晴天。既定）+ 補正 0 が「露出 0」の基準
    // 2=自動（ヒストグラム測光）: 平均輝度を 18% グレー(×2^evComp)へ適応。上下限は aeMin/MaxEv100
    // ★1/2 はマスター(enabled)が OFF でも効く（露出はカメラの性質でエフェクトではないため）。
    //   物理モード（シーン設定「ライティング単位: 物理」）の単位系と組にして使う（docs/PARITY_HARNESS.md Q2 節）。
    int   exposureMode = 0;
    float ev100        = 15.0f;
    float evComp       = 0.0f;     // 露出補正[EV]。手動・自動の両方に効く
    float aeMinEv100   = -10.0f;   // 自動露出の EV100 下限 / 上限（UE の既定と同じ範囲）
    float aeMaxEv100   = 20.0f;
    float aeSpeedUp    = 0.0f;     // 明るくなる方向 / 暗くなる方向の適応速度。exposureMode=2 は UE と同じ[段/秒]、それ以外は[1/秒]。0 = aeSpeed と同じ
    float aeSpeedDown  = 0.0f;
    // 測光に使うヒストグラムの範囲（輝度の低い方から数えた割合）。0..1 = 全画素の対数平均（平均輝度）。
    // 0.8..0.983 = UE のヒストグラム測光の既定（暗部と極端な明部を無視する）。
    float aeLowPercent  = 0.0f;
    float aeHighPercent = 1.0f;

    // ── カラーグレーディング ──
    bool  exposureOn   = false;  float exposure   = 1.0f;   // 露出（乗算）
    bool  contrastOn   = false;  float contrast   = 1.0f;   // コントラスト
    bool  brightnessOn = false;  float brightness = 0.0f;   // 明るさ（加算 -0.5..0.5）
    bool  saturationOn = false;  float saturation = 1.0f;   // 彩度
    bool  warmthOn     = false;  float warmth     = 0.0f;   // 色温度 -1..1
    bool  hueOn        = false;  float hueShift   = 0.0f;   // 色相回転（度 0..360）
    bool  tintOn       = false;  DirectX::XMFLOAT3 tint{1.0f, 1.0f, 1.0f};  // 色味の乗算

    // ── ブルーム / ビネット ──
    // ブルームは CoD:AW 方式のダウンサンプル/アップサンプルチェーン（BloomPass）。
    // bloom=合成強度 / bloomThreshold=抽出しきい値(リニアHDR輝度、1.0=白の輝度)
    // bloomKnee=しきい値のソフト肩 / bloomRadius=アップサンプル合成率(大きいほど広く柔らかい)
    bool  bloomOn      = false;  float bloom = 0.4f;  float bloomThreshold = 1.0f;
    float bloomKnee    = 0.5f;   float bloomRadius = 0.65f;
    // ビネットは「強度 1 個」では絵が作れなかった（半径も柔らかさも固定なので、
    // 濃くすると画面の真ん中まで一様に暗くなるだけ）。形を決める 3 つと色を分けて出す。
    bool  vignetteOn   = false;  float vignette = 0.5f;   // 減光の濃さ 0..1
    float vignetteRadius    = 0.75f;  // 減光が始まる正規化半径（大きいほど四隅だけ）
    float vignetteSoftness  = 0.45f;  // 境界のぼけ幅（小さいほどハッキリした縁）
    float vignetteRoundness = 1.0f;   // 1=真円 / 0=画面のアスペクト比なりの楕円
    DirectX::XMFLOAT3 vignetteColor{0.0f, 0.0f, 0.0f};  // 減光先の色（黒以外にもできる）

    // ── 自動露出（eye adaptation）──
    // compute のヒストグラムで平均輝度を測り、露出を時間適応で追従させる。
    // aeSpeed=適応速度(1/秒) / aeEvComp=EV補正(+で明るく) / aeLogMin..Max=測光レンジ(log2輝度)
    bool  autoExposureOn = false;
    float aeSpeed   = 2.0f;
    float aeEvComp  = 0.0f;
    float aeLogMin  = -8.0f;
    float aeLogMax  = 4.0f;

    // ── ローカル露出（UE5 の Local Exposure 相当。トーンマップ前・露出後のリニア HDR に対して）──
    // 露出後の対数輝度 log2(L) を「バイラテラルグリッド（1/16）」と「ぼかした縮小輝度（1/8）」の 2 つで
    // 画素ごとの base（周囲の明るさ）に分解し、base が中間灰(0.18)より上なら leHighlightContrast、下なら
    // leShadowContrast で (base - 中間灰) を縮め、detail = log2(L) - base に leDetailStrength を掛けて足し戻す。
    // ＝懐中電灯が近くの壁を照らして白飛びする / 暗がりが潰れる、を局所的に抑える。
    // localExposureOn=false（既定）ならパスごと走らない＝絵は 1 ビットも変わらない。
    // 3 つのコントラスト/ディテールがすべて 1.0 でも走らない（恒等変換）。
    bool  localExposureOn     = false;
    float leHighlightContrast = 1.0f;   // 明るい側のコントラスト（1=何もしない / 0.45 で明部を縮める / 0 で明部を中間灰へ潰す）
    float leShadowContrast    = 1.0f;   // 暗い側のコントラスト（1=何もしない / 小さいほど暗部が持ち上がる）
    float leDetailStrength    = 1.0f;   // 細部（base からの差）の強さ。1=そのまま / >1 で細部を強調
    float leBlurredLumBlend   = 0.6f;   // base = lerp(グリッド, ぼかし輝度, この値)。0=グリッドのみ（エッジ保存）/ 1=ぼかしのみ
    float leMiddleGreyBias    = 0.0f;   // 中間灰の位置の補正[EV]。log2(0.18) + この値 が境目

    // ── 3D LUT カラーグレーディング（ストリップ形式 N*N x N、例: 1024x32）──
    // トーンマップ後の LDR に適用。lutPath は assets 基準の相対パス。
    bool        lutOn = false;
    std::string lutPath;
    float       lutAmount = 1.0f;

    // ── スタイライズ（godotshaders.com 由来） ──
    bool  chromaticOn  = false;  float chromatic = 0.5f;   // 色収差（強度）
    int   chromaMode   = 0;      // 0=放射（画面端ほど強い） 1=水平 2=垂直
    bool  pixelizeOn   = false;  float pixelSize = 8.0f;   // ピクセル化（ブロックpx）
    bool  posterizeOn  = false;  int   posterize = 6;      // ポスタライズ階調 2..16
    bool  ditherOn     = false;  int   ditherLevels = 4;   // 順序ディザ階調 2..8
    // CRT は「強度」1 本に走査線の濃さ・本数・画面湾曲が全部ぶら下がっていて調整できなかった。
    bool  scanlineOn   = false;  float scanline = 0.5f;    // 走査線の濃さ 0..1
    float scanCount    = 240.0f; // 走査線の本数（画面の縦に何本引くか）
    float scanCurve    = 0.18f;  // 画面湾曲の量（0 で平面＝湾曲なし）
    bool  sharpenOn    = false;  float sharpen = 0.5f;     // シャープ
    bool  grainOn      = false;  float grain = 0.3f;       // フィルムグレイン
    float grainSize    = 1.0f;   // 粒の大きさ（px。大きいほど粗い）
    bool  grainColored = false;  // true=RGB 独立のカラーノイズ / false=輝度ノイズ

    // ── カラー操作 ──
    bool  invertOn     = false;  float invert = 1.0f;      // 色反転（強度）
    bool  sepiaOn      = false;  float sepia = 1.0f;       // セピア（強度）
    bool  grayscaleOn  = false;  float grayscale = 1.0f;   // グレースケール（強度）

    // ── 歪み ──
    // レンズ歪み / 魚眼。
    // ★旧実装は「d * (1 + k*r^2*1.5)」を【画面比を無視した UV 空間】で掛けていた。
    //   16:9 では横方向だけ強く歪む＝円が楕円に潰れ、魚眼にしようと強くするほど破綻する。
    //   さらに範囲外は端の 1 ピクセルが引き伸ばされるだけで、魚眼の「丸い像」にならなかった。
    //   今は縦横比を補正した座標で歪ませ（lensCircular）、モードで写像式そのものを選ぶ。
    bool  lensOn       = false;  float lens = 0.3f;        // 歪み量（+=樽/魚眼, -=糸巻き）
    int   lensMode     = 0;      // 0=バレル(多項式 k1/k2) 1=魚眼(等距離射影) 2=魚眼(等立体角)
    float lensK2       = 0.0f;   // 2 次の歪み係数（バレルのみ。端だけ余計に曲げる）
    float lensZoom     = 1.0f;   // 拡大補正（魚眼で四隅が空くときに上げる）
    bool  lensCircular = true;   // 縦横比を補正して「円形に」歪ませる（false=旧来の UV 空間）
    int   lensEdge     = 1;      // はみ出した所: 0=端を引き伸ばす 1=黒 2=鏡映
    float lensChroma   = 0.0f;   // 倍率色収差（歪みに比例して RGB がずれる。本物のレンズ味）

    bool  waveOn       = false;  float waveAmp = 0.01f;  float waveFreq = 12.0f;  float waveSpeed = 2.0f;  // 波ゆらぎ

    bool  radialOn     = false;  float radial = 0.3f;      // 放射ブラー（ズーム）
    int   radialSamples = 8;     // タップ数 2..32（多いほど滑らかで重い）
    float radialCenterX = 0.5f;  // 中心（0..1 のビューポート座標）
    float radialCenterY = 0.5f;

    bool  glitchOn     = false;  float glitch = 0.3f;      // デジタルグリッチ（横ずれ量）
    float glitchBlocks = 24.0f;  // 横帯の本数
    float glitchSpeed  = 12.0f;  // 崩れが差し替わる速さ（1/秒）
    float glitchColor  = 0.5f;   // RGB 分離の量（0 で色ずれ無し）

    // ── 輪郭 ──
    bool  outlineOn    = false;  float outline = 1.0f;  DirectX::XMFLOAT3 outlineColor{0.0f, 0.0f, 0.0f};  // 輪郭線
    float outlineThickness = 1.0f;   // Sobel のタップ間隔（px）＝線の太さ
    float outlineThreshold = 0.02f;  // これ未満の勾配は線にしない（暗部のノイズ止め）
    bool  outlineOnly      = false;  // true=絵を捨てて線画だけ描く（下地は outlineBg）
    DirectX::XMFLOAT3 outlineBg{1.0f, 1.0f, 1.0f};  // outlineOnly のときの下地色

    // ── ゴッドレイ（スクリーンスペース光条。平行光源(太陽)が画面内/近くにある時のみ）──
    bool  godraysOn   = false;
    float grIntensity = 0.6f;   // 光条の強さ
    float grDensity   = 0.9f;   // 行進距離（大きいほど長い光条）
    float grDecay     = 0.96f;  // タップ毎の減衰（1に近いほど遠くまで伸びる）

    // ── レンズフレア（疑似・ブルームチェーン入力。ブルームと併用推奨）──
    bool  lensflareOn  = false;
    float lfIntensity  = 0.5f;   // 強度
    int   lfGhosts     = 4;      // ゴースト数 1..8
    float lfDispersal  = 0.35f;  // ゴースト間隔
    float lfHalo       = 0.45f;  // ハロー半径
    float lfChroma     = 0.01f;  // 色収差量

    // ── 被写界深度 DoF（gather ボケ。透視カメラのみ）──
    bool  dofOn        = false;
    float dofFocusDist = 8.0f;   // フォーカス距離（カメラからのビュー距離, m）
    float dofFocusRange = 5.0f;  // ★レガシーモード専用（dofAperture<=0 のとき）。シャープな範囲の広さ
    float dofBlurSize  = 12.0f;  // ボケ半径の上限（px。物理モードでは「絞りを開けても暴れない」ための上限）
    // ▼ 合焦をエンティティに任せる。空でなければ毎フレームその名前のエンティティまでの
    //   ビュー距離を dofFocusDist の代わりに使う（見つからなければ dofFocusDist）。
    //   ＝「被写体に合焦したまま寄る / 回る」が Lua を書かずに作れる。
    std::string dofFocusName;
    // ▼ 絞り基準の錯乱円（既定＝物理モード）。0 以下にすると旧 dofFocusRange 方式へ戻る。
    //   CoC(mm) = |z-zf|/z * f^2 / (N * (zf-f))  を 35mm 判センサ(高さ 24mm)で px 化する。
    //   ＝画面解像度に依存する dofBlurSize を「上限」へ追いやり、絵作りは F 値だけで決まる。
    float dofAperture    = 2.8f;  // F 値（小さいほど浅い）
    float dofFocalLength = 0.0f;  // 焦点距離(mm)。0 ならカメラの FOV から導出（画角と一致する）

    // ── カメラモーションブラー（深度再構成方式・velocity buffer 不要）──
    bool  motionBlurOn = false;
    float mbStrength   = 0.5f;   // シャッター係数（速度に乗算）
    int   mbSamples    = 10;     // タップ数 4..16

    // ── アンチエイリアス ──
    bool  fxaaOn       = false;  // 簡易 FXAA

    // ── 仕上げ ──
    // TPDF(三角分布)ノイズ ±0.5/255 のディザで 8bit 出力のバンディングを除去。
    // 既定 ON（見た目の副作用なし・空やビネットの縞が消える）
    bool  debandOn     = true;

    // ===== W3 の V2 の欄（DX12E_POST_FIELDS_V2 に対応。既定値のまま = 保存も指紋も出ない。W3-B0）=====
    // ── B4: Combine-LUT / ACEScg グレーディング / 色温度 ──
    // cgV2On=true か tonemapper>=6 のとき、トーンマップとグレーディングを 32^3 の Combine-LUT 1 回の引きで済ませる。
    bool  cgV2On   = false;
    int   wbMode   = 0;        // 0=白の補正（White Balance。UE の既定）/ 1=色温度（Color Temperature）
    float wbTempK  = 6500.0f;  // 6500K / wbTint=0 が恒等
    float wbTint   = 0.0f;     // -1..1（正 = マゼンタ寄り）
    // UE の ColorCorrect と同じ 5 つ × 4 領域。RGB の乗数（UE の Vector4 の W は UI が RGB に掛けて持つ）。
    DirectX::XMFLOAT3 ccGlobalSaturation{1.0f, 1.0f, 1.0f}, ccGlobalContrast{1.0f, 1.0f, 1.0f}, ccGlobalGamma{1.0f, 1.0f, 1.0f},
                      ccGlobalGain{1.0f, 1.0f, 1.0f}, ccGlobalOffset{0.0f, 0.0f, 0.0f};
    DirectX::XMFLOAT3 ccShadowsSaturation{1.0f, 1.0f, 1.0f}, ccShadowsContrast{1.0f, 1.0f, 1.0f}, ccShadowsGamma{1.0f, 1.0f, 1.0f},
                      ccShadowsGain{1.0f, 1.0f, 1.0f}, ccShadowsOffset{0.0f, 0.0f, 0.0f};
    DirectX::XMFLOAT3 ccMidtonesSaturation{1.0f, 1.0f, 1.0f}, ccMidtonesContrast{1.0f, 1.0f, 1.0f}, ccMidtonesGamma{1.0f, 1.0f, 1.0f},
                      ccMidtonesGain{1.0f, 1.0f, 1.0f}, ccMidtonesOffset{0.0f, 0.0f, 0.0f};
    DirectX::XMFLOAT3 ccHighlightsSaturation{1.0f, 1.0f, 1.0f}, ccHighlightsContrast{1.0f, 1.0f, 1.0f}, ccHighlightsGamma{1.0f, 1.0f, 1.0f},
                      ccHighlightsGain{1.0f, 1.0f, 1.0f}, ccHighlightsOffset{0.0f, 0.0f, 0.0f};
    float ccShadowsMax    = 0.09f;   // 影の重みが 0 になる輝度（AP1 の輝度）
    float ccHighlightsMin = 0.5f;    // ハイライトの重みが立ち上がる輝度
    float ccHighlightsMax = 1.0f;
    // ── B5: AgX 完全版（tonemapper=6）と Uno DRT（tonemapper=7）──
    int   agxLook      = 0;      // 0=Base / 1=Punchy / 2=Golden（tonemapper=6 のとき）
    float drtPeakNits  = 100.0f; // Uno DRT の表示ピーク輝度 [nit]（tonemapper=7 のとき）
    // ── B6: 物理カメラのセンサの高さ [mm]（DoF の錯乱円の計算。0 以下は 24 として扱う）──
    float dofSensorHeightMm = 24.0f;
};

// 「名前 → PostProcessSettings のフィールド」対応表（X マクロ）。
// Lua の post.get/post.set/post.setMany が文字列キーでアクセスするための唯一の名前表。
// 個別バインドを 90 本生やす代わりにここ 1 箇所を回して get/set/names を生成する
// ＝フィールドを足すときの修正はこの表だけで済む（MCP の set_post_process も
// 同じ名前を使うので、将来あちらもこの表から生成できる）。
// 引数は種別ごとのマクロ: B=bool / F=float / I=int / V=XMFLOAT3 / S=std::string
#define DX12E_POST_FIELDS(B, F, I, V, S)                                          \
    B(enabled) I(tonemapper)                                                      \
    F(filmSlope) F(filmToe) F(filmShoulder) F(filmBlackClip) F(filmWhiteClip)     \
    I(exposureMode) F(ev100) F(evComp) F(aeMinEv100) F(aeMaxEv100)                \
    I(lightingUnits)                                                              \
    F(aeSpeedUp) F(aeSpeedDown) F(aeLowPercent) F(aeHighPercent)                  \
    B(exposureOn)   F(exposure)                                                   \
    B(contrastOn)   F(contrast)                                                   \
    B(brightnessOn) F(brightness)                                                 \
    B(saturationOn) F(saturation)                                                 \
    B(warmthOn)     F(warmth)                                                     \
    B(hueOn)        F(hueShift)                                                   \
    B(tintOn)       V(tint)                                                       \
    B(bloomOn)      F(bloom) F(bloomThreshold) F(bloomKnee) F(bloomRadius)        \
    B(vignetteOn)   F(vignette) F(vignetteRadius) F(vignetteSoftness)             \
    F(vignetteRoundness) V(vignetteColor)                                         \
    B(autoExposureOn) F(aeSpeed) F(aeEvComp) F(aeLogMin) F(aeLogMax)              \
    B(localExposureOn) F(leHighlightContrast) F(leShadowContrast)                 \
    F(leDetailStrength) F(leBlurredLumBlend) F(leMiddleGreyBias)                  \
    B(lutOn)        S(lutPath) F(lutAmount)                                       \
    B(chromaticOn)  F(chromatic) I(chromaMode)                                    \
    B(pixelizeOn)   F(pixelSize)                                                  \
    B(posterizeOn)  I(posterize)                                                  \
    B(ditherOn)     I(ditherLevels)                                               \
    B(scanlineOn)   F(scanline) F(scanCount) F(scanCurve)                         \
    B(sharpenOn)    F(sharpen)                                                    \
    B(grainOn)      F(grain) F(grainSize) B(grainColored)                         \
    B(invertOn)     F(invert)                                                     \
    B(sepiaOn)      F(sepia)                                                      \
    B(grayscaleOn)  F(grayscale)                                                  \
    B(lensOn)       F(lens) I(lensMode) F(lensK2) F(lensZoom)                     \
    B(lensCircular) I(lensEdge) F(lensChroma)                                     \
    B(waveOn)       F(waveAmp) F(waveFreq) F(waveSpeed)                           \
    B(radialOn)     F(radial) I(radialSamples) F(radialCenterX) F(radialCenterY)  \
    B(glitchOn)     F(glitch) F(glitchBlocks) F(glitchSpeed) F(glitchColor)       \
    B(outlineOn)    F(outline) V(outlineColor)                                    \
    F(outlineThickness) F(outlineThreshold) B(outlineOnly) V(outlineBg)           \
    B(godraysOn)    F(grIntensity) F(grDensity) F(grDecay)                        \
    B(lensflareOn)  F(lfIntensity) I(lfGhosts) F(lfDispersal) F(lfHalo) F(lfChroma) \
    B(dofOn)        F(dofFocusDist) F(dofFocusRange) F(dofBlurSize)               \
    S(dofFocusName) F(dofAperture)   F(dofFocalLength)                            \
    B(motionBlurOn) F(mbStrength) I(mbSamples)                                    \
    B(fxaaOn) B(debandOn)

// W2 以降に増えるポストのフィールドは、すべてこちら（V2）に入れる（W05-15 / R-00b）。
// 引数は DX12E_POST_FIELDS と同じ（B / F / I / V / S）。W3-B0 で B4（Combine-LUT / グレーディング / Kelvin）・B5（AgX / DRT）・B6（センサの高さ）の欄を入れた。
// ★V2 のフィールドは「値が既定と同じなら、シーン JSON にも SceneSettingsFingerprint にも出さない」
//   （scene/PostV2Fields.h の UNO_POST_V2_SAVE / UNO_POST_V2_HASH が担当）。既存シーンのバイト列と指紋を変えないため。
// 展開する場所（6 か所）: シーンの保存と読み込み / 指紋 / Lua（ScriptEngine の post）/ MCP（ApplicationInternal.h、
//   ApplicationMcpRender.cpp）/ SequencerApply.cpp。
#define DX12E_POST_FIELDS_V2(B, F, I, V, S)                                       \
    B(cgV2On) I(wbMode) F(wbTempK) F(wbTint)                                      \
    V(ccGlobalSaturation) V(ccGlobalContrast) V(ccGlobalGamma) V(ccGlobalGain) V(ccGlobalOffset)             \
    V(ccShadowsSaturation) V(ccShadowsContrast) V(ccShadowsGamma) V(ccShadowsGain) V(ccShadowsOffset)         \
    V(ccMidtonesSaturation) V(ccMidtonesContrast) V(ccMidtonesGamma) V(ccMidtonesGain) V(ccMidtonesOffset)   \
    V(ccHighlightsSaturation) V(ccHighlightsContrast) V(ccHighlightsGamma) V(ccHighlightsGain) V(ccHighlightsOffset) \
    F(ccShadowsMax) F(ccHighlightsMin) F(ccHighlightsMax)                         \
    I(agxLook) F(drtPeakNits) F(dofSensorHeightMm)

// SSAOSettings 版（同じ流儀。実体は renderer/SSAOSettings.h）
#define DX12E_SSAO_FIELDS(B, F, I)                                                \
    B(enabled) F(radius) F(bias) F(intensity) F(power) I(sampleCount) B(blur) B(multiBounce)
}
