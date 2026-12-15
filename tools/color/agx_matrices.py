"""AgX 完全版（トーンマッパ ID 6）の inset / outset 行列を導出する。
src/renderer/ColorPipelineMath.h の AgxSrgbToInset / AgxOutsetToSrgb と同じ式（C++ 側は tests/color_pipeline_test.cpp が 1e-9 で突き合わせる）。
第三者の LUT・コードは使っていない。原色ごとの縮小量 s と回転角 θ から導く。

  python tools/color/agx_matrices.py          # 行列を表示
  python tools/color/agx_matrices.py --cpp    # C++ / HLSL に貼れる形式
"""
import sys
import numpy as np

D65 = (0.3127, 0.3290)
P2020 = [(0.708, 0.292), (0.170, 0.797), (0.131, 0.046)]
# ★値は Uno 自作の選び方（第三者の AgX の行列・パラメータは使っていない）。src/renderer/ColorPipelineMath.h の kAgxInset / kAgxOutset と同じにすること。
INSET = dict(scale=[0.12, 0.12, 0.12], rotate=[2.0, -1.0, 3.0])
OUTSET = dict(scale=[0.10, 0.10, 0.10], rotate=[-1.5, 0.8, -2.0])
M709_TO_XYZ = np.array([[0.4124564, 0.3575761, 0.1804375],
                        [0.2126729, 0.7151522, 0.0721750],
                        [0.0193339, 0.1191920, 0.9503041]])


def xy_to_xyz(p):
    return np.array([p[0] / p[1], 1.0, (1 - p[0] - p[1]) / p[1]])


def rgb_to_xyz(prims, white):
    cols = np.array([xy_to_xyz(p) for p in prims]).T
    s = np.linalg.solve(cols, xy_to_xyz(white))
    return cols * s


def scaled(params):
    new = []
    for p, s, th in zip(P2020, params['scale'], params['rotate']):
        dx, dy = (p[0] - D65[0]) * (1 - s), (p[1] - D65[1]) * (1 - s)
        t = np.radians(th)
        new.append((D65[0] + np.cos(t) * dx - np.sin(t) * dy, D65[1] + np.sin(t) * dx + np.cos(t) * dy))
    return rgb_to_xyz(new, D65)


def matrices():
    m2020 = rgb_to_xyz(P2020, D65)
    inv2020 = np.linalg.inv(m2020)
    inset = inv2020 @ scaled(INSET)
    outset = np.linalg.inv(inv2020 @ scaled(OUTSET))
    srgb_to_inset = inset @ inv2020 @ M709_TO_XYZ
    outset_to_srgb = np.linalg.inv(M709_TO_XYZ) @ m2020 @ outset
    return srgb_to_inset, outset_to_srgb


if __name__ == '__main__':
    a, b = matrices()
    cpp = '--cpp' in sys.argv
    for name, m in (('kSrgbToAgxInset', a), ('kAgxOutsetToSrgb', b)):
        if cpp:
            print(name + ' = {')
            for r in m:
                print('    ' + ', '.join('%.12f' % v for v in r) + ',')
            print('};')
        else:
            print(name)
            print(np.array2string(m, precision=12, suppress_small=True))
