# renderer のレーン B 用の追加ソース。
# 自分のレーンのファイルだけを編集する（他レーンのファイルは触らない）。
target_sources(Renderer PRIVATE
    vfx/VfxAsset.cpp      # W1-BD4: .uvfx の読み書き・検証・命令列への変換
    vfx/VfxCurl.cpp       # W1-BD4: 64^3 カール場の生成と CPU 参照
    vfx/VfxRuntime.cpp    # W1-BD4: ホストとの口・MCP からの要求
    vfx/VfxSystem.cpp     # W1-BD4: GPU リソースとシミュレーション・描画の記録
    vfx/VfxFlipbook.cpp   # W1-BD7: フリップブックの算術（CPU 参照）と DDS の読み込み
    vfx/VfxFeature.cpp    # W1-BD4: IRenderFeature（UnoFX）
    vfx/VfxSort.cpp       # W2-D2: ソートのキー・計画・CPU 参照
    vfx/VfxCoverage.cpp   # W2-BD-B0: 反応マスクへの被覆の口（W2-D3: 本体は VfxSystem::DrawCoverage）
    vfx/VfxLowRes.cpp     # W2-D3: 半解像度の RT・深度の縮小・nearest-depth の合成
    ReactiveMaskFeature.cpp   # W2-BD-B2: TAA v2 / TAAU / DLSS のリアクティブマスク
    RcasFeature.cpp           # W2-BD-B7: TAAU の後の RCAS（AfterUpscale）
    PhysicalCameraApply.cpp   # W3-B0 / B6: 物理カメラの描画用の写しへの反映
    CombineLutPass.cpp        # W3-B4: Combine-LUT（32^3。ポストが所有）
    UnoDrt.cpp                # W3-B5: Uno DRT（トーンマッパ 7。CPU の純関数）
)
