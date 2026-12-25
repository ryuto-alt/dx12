"""焼けた車: covered_car（CC0、fetch.py が取ってくる）の布を細かく割って焼け落とし、屋根をへこませ、中に焼けた骨組みを足した assets/set/wreck.gltf を書く。
  build(A) を dawn.py が呼ぶ。乱数は固定なので、いつ作っても同じ形"""
import json, math
import numpy as np

_R = np.random.default_rng(7); _DIR = _R.normal(size=(5, 9, 3)); _PH = _R.uniform(0, 6.283, (5, 9))


def noise(p, freq):
    """-1..1 くらいの、なめらかな立体の模様（向きの違う波の重ね合わせ）"""
    out = np.zeros(len(p)); amp = 1.0
    for o in range(5):
        d = _DIR[o] / np.linalg.norm(_DIR[o], axis=1, keepdims=True)
        out += amp * np.sin(p @ d.T * freq * 2.0 ** o * 6.283 + _PH[o]).mean(1) * 1.7; amp *= 0.6
    return out


def split(pos, uv, tri):
    """三角形を 4 つに割る（同じ辺の中点は共有する）"""
    e = np.sort(np.concatenate([tri[:, [0, 1]], tri[:, [1, 2]], tri[:, [2, 0]]]), 1); u, inv = np.unique(e, axis=0, return_inverse=True); inv = inv.reshape(-1)
    n, m = len(pos), len(tri); a, b, c = tri.T; ab, bc, ca = (n + inv[i * m:(i + 1) * m] for i in range(3))
    mid = lambda v: np.concatenate([v, (v[u[:, 0]] + v[u[:, 1]]) / 2])
    return mid(pos), mid(uv), np.concatenate([np.stack(t, 1) for t in ((a, ab, ca), (ab, b, bc), (ca, bc, c), (ab, bc, ca))])


def normals(pos, tri):
    f = np.cross(pos[tri[:, 1]] - pos[tri[:, 0]], pos[tri[:, 2]] - pos[tri[:, 0]]); n = np.zeros_like(pos)
    for k in range(3): np.add.at(n, tri[:, k], f)
    return n / np.maximum(np.linalg.norm(n, axis=1, keepdims=True), 1e-9)


def bar(a, b, w, h):
    """a から b への角材"""
    a, b = np.array(a, float), np.array(b, float); d = b - a; L = np.linalg.norm(d); d /= L
    s = np.cross([0, 1, 0] if abs(d[1]) < 0.9 else [1, 0, 0], d); s /= np.linalg.norm(s); u = np.cross(d, s); P, U, T = [], [], []
    for n, x, y, lx, ly in ((s, u, d, h, L), (-s, d, u, L, h), (u, d, s, L, w), (-u, s, d, w, L), (d, s, u, w, h), (-d, u, s, h, w)):
        ln = L if abs(n @ d) > 0.9 else w if abs(n @ s) > 0.9 else h; c = (a + b) / 2 + n * ln / 2; k = len(P)
        for sx, sy in ((-1, -1), (1, -1), (1, 1), (-1, 1)): P.append(c + x * sx * lx / 2 + y * sy * ly / 2); U.append((sx * lx, sy * ly))
        T += [(k, k + 1, k + 2), (k, k + 2, k + 3)]
    return np.array(P), np.array(U), np.array(T)


def build(A):
    d = A / "ph/covered_car"; g = json.loads((d / "covered_car.gltf").read_text(encoding="utf-8")); raw = (d / g["buffers"][0]["uri"]).read_bytes()
    def acc(i):
        a = g["accessors"][i]; v = g["bufferViews"][a["bufferView"]]; n = {"SCALAR": 1, "VEC2": 2, "VEC3": 3}[a["type"]]; ty = {5123: "<u2", 5125: "<u4", 5126: "<f4"}[a["componentType"]]
        return np.frombuffer(raw, ty, a["count"] * n, v.get("byteOffset", 0) + a.get("byteOffset", 0)).reshape(-1, n)
    parts = []
    for nd in g["nodes"]:
        pr = g["meshes"][nd["mesh"]]["primitives"][0]; at = pr["attributes"]
        pos, uv, tri = acc(at["POSITION"]).astype(float) + nd.get("translation", [0, 0, 0]), acc(at["TEXCOORD_0"]).astype(float), acc(pr["indices"]).reshape(-1, 3).astype(int)
        if nd["name"] != "covered_car":
            pos[:, 1] = np.maximum(pos[:, 1] - 0.10, 0.0); parts.append((pos, uv, tri)); continue        # タイヤは溶けて、つぶれている
        for _ in range(2): pos, uv, tri = split(pos, uv, tri)
        c = pos[tri].mean(1); up = np.clip((c[:, 1] - 0.35) / 0.9, 0, 1)
        tri = tri[noise(c * [1, 0.7, 1], 0.55) < 0.42 - 0.62 * up]                                       # 上ほど大きく焼け落ちる
        cave = np.clip((pos[:, 1] - 0.70) / 0.5, 0, 1); pos[:, 1] -= cave * (0.16 + 0.10 * noise(pos * [1, 0, 1], 0.5)); pos += normals(pos, tri) * (0.018 * noise(pos, 2.2))[:, None]
        parts.append((pos, uv, tri))
    for a, b, w, h in [((0, 0.30, -1.95), (0, 0.30, 1.95), 1.45, 0.07), ((0, 0.52, 1.35), (0, 0.52, 1.85), 0.75, 0.42), ((-0.40, 0.52, -0.25), (-0.40, 0.52, 0.20), 0.46, 0.14), ((0.40, 0.52, -0.25), (0.40, 0.52, 0.20), 0.46, 0.14),
                       ((-0.40, 0.55, -0.28), (-0.40, 1.02, -0.42), 0.44, 0.09), ((0.40, 0.55, -0.28), (0.40, 0.98, -0.45), 0.44, 0.09), ((0, 0.72, 0.72), (0, 0.72, 0.86), 1.35, 0.20)] + [
                       q for s in (-1, 1) for q in (((s * 0.72, 0.70, 0.95), (s * 0.58, 1.17, 0.35), 0.06, 0.05), ((s * 0.58, 1.17, 0.35), (s * 0.57, 1.14, -0.75), 0.05, 0.05), ((s * 0.72, 0.34, -0.15), (s * 0.58, 1.15, -0.18), 0.08, 0.05),
                       ((s * 0.57, 1.14, -0.75), (s * 0.70, 0.72, -1.45), 0.07, 0.05), ((s * 0.74, 0.68, -1.95), (s * 0.74, 0.66, 1.95), 0.05, 0.09), ((s * 0.74, 0.34, -1.2), (s * 0.74, 0.34, 1.2), 0.06, 0.12))] + [
                       ((-0.58, 1.17, 0.35), (0.58, 1.15, 0.35), 0.05, 0.05), ((-0.57, 1.14, -0.75), (0.57, 1.12, -0.75), 0.05, 0.05), ((-0.74, 0.55, 1.98), (0.74, 0.50, 2.0), 0.10, 0.16), ((-0.74, 0.55, -2.0), (0.74, 0.55, -2.0), 0.10, 0.16)]:
        parts.append(bar(a, b, w, h))
    return write(A / "set/wreck.gltf", [("burnt", parts)])


def write(path, groups):
    """[(材質の名前, [(位置, UV, 三角形), …]), …] を gltf と bin に書く"""
    out = {"asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": [0]}], "nodes": [{"mesh": 0, "name": path.stem}], "meshes": [{"name": path.stem, "primitives": []}], "materials": [], "accessors": [], "bufferViews": []}; blob, total = b"", 0
    for name, parts in groups:
        P, N, U, T, k = [], [], [], [], 0
        for pos, uv, tri in parts:
            use, inv = np.unique(tri, return_inverse=True); tri = inv.reshape(-1, 3); pos, uv = pos[use], uv[use]
            P.append(pos); N.append(normals(pos, tri)); U.append(uv); T.append(tri + k); k += len(pos)
        P, N, U, T = (np.concatenate(x) for x in (P, N, U, T)); b = len(out["accessors"]); total += len(T)
        for x, ty, kind, ct in ((P, "<f4", "VEC3", 5126), (N, "<f4", "VEC3", 5126), (U, "<f4", "VEC2", 5126), (T.reshape(-1), "<u4", "SCALAR", 5125)):
            raw = x.astype(ty).tobytes(); out["accessors"].append({"bufferView": len(out["bufferViews"]), "componentType": ct, "count": len(x), "type": kind}); out["bufferViews"].append({"buffer": 0, "byteOffset": len(blob), "byteLength": len(raw)}); blob += raw
        out["accessors"][b].update(min=P.min(0).tolist(), max=P.max(0).tolist())
        out["meshes"][0]["primitives"].append({"attributes": {"POSITION": b, "NORMAL": b + 1, "TEXCOORD_0": b + 2}, "indices": b + 3, "material": len(out["materials"])})
        glass = name == "glass"      # ガラスは半透明にして、奥の工場を見せる
        out["materials"].append({"name": name, "doubleSided": True, "alphaMode": "BLEND" if glass else "OPAQUE", "pbrMetallicRoughness": {"baseColorFactor": [0.05, 0.075, 0.075, 0.05] if glass else [0.02, 0.018, 0.016, 1], "metallicFactor": 0.0, "roughnessFactor": 0.06 if glass else 0.95}})
    out["buffers"] = [{"uri": path.stem + ".bin", "byteLength": len(blob)}]
    path.parent.mkdir(exist_ok=True); path.with_suffix(".bin").write_bytes(blob); path.write_text(json.dumps(out), encoding="utf-8")
    return total


def pane(A):
    """透けるガラスの板と、その鉄の枠と、奥に立てる鉄の衝立（中心が原点、-Z が手前）。割れたらガラスだけを消す"""
    z = 0.0
    write(A / "set/pane.gltf", [("glass", [bar((-0.98, 0, z), (0.98, 0, z), 0.016, 1.36)])])
    write(A / "set/pane_frame.gltf", [("frame", [bar((-1.02, s * 0.70, z), (1.02, s * 0.70, z), 0.06, 0.06) for s in (-1, 1)] + [bar((s * 1.0, -0.70, z), (s * 1.0, 0.70, z), 0.06, 0.06) for s in (-1, 1)])])
    write(A / "set/screen.gltf", [("burnt", [bar((-3.2, 0, 0), (3.2, 0, 0), 0.03, 3.4)] + [bar((x, -1.7, -0.05), (x, 1.7, -0.05), 0.08, 0.10) for x in (-3.2, -1.9, -0.6, 0.7, 2.0, 3.2)] + [bar((-3.2, y, -0.05), (3.2, y, -0.05), 0.09, 0.09) for y in (-1.65, -0.2, 1.65)])])


def mirrored(A, name):
    """エンジンは glTF を左右逆に読むので、文字のある素材は、先に左右を返した写しを作る"""
    d = A / "ph" / name; g = json.loads((d / f"{name}.gltf").read_text(encoding="utf-8")); raw = bytearray((d / g["buffers"][0]["uri"]).read_bytes())
    for m in g["meshes"]:
        for pr in m["primitives"]:
            for key in ("POSITION", "NORMAL"):
                a = g["accessors"][pr["attributes"][key]]; v = g["bufferViews"][a["bufferView"]]; o = v.get("byteOffset", 0) + a.get("byteOffset", 0)
                x = np.frombuffer(bytes(raw[o:o + a["count"] * 12]), "<f4").reshape(-1, 3).copy(); x[:, 0] *= -1; raw[o:o + a["count"] * 12] = x.tobytes()
                if key == "POSITION": a["min"], a["max"] = x.min(0).tolist(), x.max(0).tolist()
            a = g["accessors"][pr["indices"]]; v = g["bufferViews"][a["bufferView"]]; o = v.get("byteOffset", 0) + a.get("byteOffset", 0)
            assert a["componentType"] == 5123 and "byteStride" not in v
            t = np.frombuffer(bytes(raw[o:o + a["count"] * 2]), "<u2").reshape(-1, 3)[:, ::-1]; raw[o:o + a["count"] * 2] = t.tobytes()
    for n in g["nodes"]:
        if "translation" in n: n["translation"][0] *= -1
    g["buffers"][0]["uri"] = f"{name}_m.bin"; (d / f"{name}_m.bin").write_bytes(raw); (d / f"{name}_m.gltf").write_text(json.dumps(g), encoding="utf-8")
    return f"ph/{name}/{name}_m.gltf"
