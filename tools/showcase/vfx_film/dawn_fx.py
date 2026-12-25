"""前半と後半の境目で使う、火の粉だけのエフェクト（色を変えて同じ動き）"""


def embers(name, col):
    """黒い中を昇る火の粉（素の粒だけ）。前半の終わりは橙、後半の頭は青"""
    def em(n, count, size, i): return {"name": n, "maxParticles": count, "spawn": {"rate": count / 5.0}, "init": [{"module": "shape", "kind": "box", "size": [2.6, 2.4, 2.0]}, {"module": "velocity", "mode": "direction", "direction": [0.12, 1, 0.05], "speed": [0.35, 1.3], "spread": 24}, {"module": "lifetime", "range": [2.5, 5.0]},
        {"module": "size", "start": size, "end": [size[0] * 0.5, size[1] * 0.4]}, {"module": "color", "start": [*col, 1], "end": [col[0] * 0.12, col[1] * 0.06, col[2] * 0.12, 0], "variation": 0.5}], "update": [{"module": "curlNoise", "strength": 0.9, "scale": 0.9, "speed": 0.4}, {"module": "drag", "coefficient": 0.4}],
        "render": {"kind": "sprite", "blend": "additive", "fade": "quad", "softDistance": 0.0, "sort": "none", "intensity": i, "stretch": 1.6}}
    return {"uvfx": 1, "name": name, "duration": 0, "loop": True, "emitters": [em("fine", 420, [0.003, 0.009], 1.0), em("big", 44, [0.010, 0.022], 0.8)], "layers": [], "lights": [], "events": []}


NIGHT_FX = ("molten", "portal", "slash", "shield", "crimson", "beam", "bolt", "ice", "circle", "sparks_b", "slash2")      # 後半で使うエフェクト（night.py が同じかを確かめる）
