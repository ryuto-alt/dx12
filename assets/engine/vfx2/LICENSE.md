# assets/engine/vfx2 のライセンス

このフォルダの `presets/*.uvfx` とサムネイル `presets/*.png` は自作です（`assets/engine/vfx/` の自作の焼き込みデータを参照するパラメータ表と、そのエンジン出力のスクリーンショット）。
ライセンス: **CC0 1.0（パブリックドメイン相当）**。外部の素材は含みません。

`volumes/fire_wall.uvol`・`volumes/smoke_plume.uvol` は自作の流体計算の出力です（同じ CC0 1.0）。`tools/vfx_bake/volume/` で焼き直せます:
`python firewall.py --out w4` → `python pack2.py w4 fire_wall.uvol --n 176 160 80 --floor 0.05` → `python firewall.py --period fire_wall.uvol 3.2`
`python flareplume.py --out p1` → `python pack2.py p1 smoke_plume.uvol --n 192 136 112 --floor 0.03` → `python firewall.py --period smoke_plume.uvol 7.0`

`volumes/blast_shell.uvol`・`volumes/blast_fuel.uvol`・`volumes/blast_grenade.uvol`・`volumes/blast_dirt.uvol` も同じ（自作・CC0 1.0。GPU の計算 `blast.py`、書式は版 2）:
`python blast.py --type army --out s --n 256 --until 7.1` → `python pack2.py s blast_shell.uvol --n 208 208 208 --every 0:1,0.3:2,1.2:4 --floor 0.05 --coarse 0:1,1.0:1,1.6:1.35,7:1.45`
`python blast.py --type fuel --out f --n 256 --until 7.4` → `python pack2.py f blast_fuel.uvol --n 192 192 192 --every 0:1,0.3:2,1.0:3,2.0:6,4.0:10 --floor 0.015 --coarse 0:1,0.5:1.18,1.0:1.75,1.8:2.35,7.4:3.2`
`python blast.py --type dirt --out d --n 192 --until 3.3` → `python pack2.py d blast_dirt.uvol --n 128 128 128 --until 2.8 --every 0:1,0.2:2,0.9:5 --floor 0.02 --coarse 0:1,0.5:1,1.4:1.4`
`blast_grenade.uvol` は `--type grenade`（いまの `blast.py` で焼き直すと、乱れの係数を変えた後なので細部の形が変わる）
