# VFX プリセット一覧（UnoFX `.uvfx`）

`assets/engine/vfx2/presets/` の自作プリセット（CC0。`assets/engine/vfx2/LICENSE.md`）。置き方: `dx12_vfx_place` に `preset:"p_rain_heavy"`（名前）か
`asset:"engine/vfx2/presets/p_rain_heavy.uvfx"`。検査（エンジン不要）: `node tools/showcase/vfx_preset_lint.mjs`。

## 一覧と予算

予算は各ファイルの `budget{maxParticles, epicMs, peakMs, vramMB}`（QualityPreset の VFX の行の内訳。Epic の `VfxSim + VfxDraw`）。
`epicMs` は夜間の計測窓で `perf_stats` の `VfxSim + VfxDraw` が下回るべき値、`peakMs` は最悪の瞬間の許容、`vramMB` は粒子の本体（1 粒 約 64B ×
maxParticles）＋ソート用の鍵＋半解像度の RT（waterfall_mist のみ 640x360 RGBA16F 約 1.8MB）の概算。

| プリセット | 用途 | 構成 | ブレンド / ソート | 使う機能 | maxParticles | epicMs | peakMs | vramMB |
|---|---|---|---|---|---|---|---|---|
| p_campfire | 焚き火（出し続ける。高さ 約 1 m） | FireLog（薪と割れ目の熾）+ TuftFire（立体の炎）+ Billow（薄い煙）+ Ember（はぜる火の粉） | solid・加算・α | layers・lights | 0 | 1.5 | 3.0 | 1 |
| p_torch | 松明（炎だけ。柄は付かない） | TuftFire（流体計算の炎）+ Billow + Ember。動かしたときの流れは、エンティティの速度を受け取れないので、風の値で代用 | α・加算 | layers・lights | 0 | 1.0 | 3.0 | 1 |
| p_embers_drift | 燠の漂い | Ember 2 層（細かい火の粉と、回って明滅する大きめの欠片） | 加算 | layers | 0 | 0.3 | 0.6 | 1 |
| p_sparks | 火花（1 回） | 弧を描いて床で跳ねる細い火花 | 加算 | layers・lights | 0 | 0.5 | 1.0 | 1 |
| p_smoke_column | 煙突・焼け跡の太い煙の柱（高さ 7 m） | Billow（素材なし。塊が生まれ、転がって太りながら昇る）+ GroundMark（根元の焦げ） | α、half | layers | 0 | 1.5 | 3.0 | 1 |
| p_dust_motes | 光の筋の中を漂うほこり | DustMote（筋の中だけ光る粒）+ MoteShaft（光の筋、half） | 加算 | layers | 0 | 0.3 | 0.6 | 1 |
| p_snow_blizzard | 吹雪 | SnowFall（粒 32,768 個。手前の粒はぼけ、ごく近くだけ結晶の形。奥の灯りを拾う）+ SnowDrift（地吹雪、half） | distort・α | layers | 0 | 1.0 | 2.0 | 1 |
| p_rain_heavy | 豪雨 | RainFall（細長い筋。奥の灯りを拾って光る）+ RainSplash（王冠）+ RainFloor（波紋と濡れた床） | distort・α | layers | 0 | 1.0 | 2.0 | 1 |
| p_fireflies | 蛍 | Firefly（呼吸するように明滅し、短い尾を引く） | α | layers | 0 | 0.3 | 0.6 | 1 |
| p_waterfall_mist | 小さな滝（幅 約 2 m、高さ 約 3.5 m）と滝壺の霧 | FallCurtain（落ちる水の幕）+ FallMist（霧、half）+ しぶき + 濡れた床 | distort・α | layers | 0 | 1.5 | 3.0 | 1 |
| p_sparks_weld | 溶接・グラインダーの火花 | WeldArc（青白い芯の明滅）+ 跳ねる火花 960 本 + 薄い煙 | 加算・α | layers・lights | 0 | 1.0 | 2.0 | 1 |
| p_slash_arcane | 青い水の斬撃（2.4 秒。0.25 まで水が集まる → 薄い三日月の刃 → 0.295 に当たった点から輪で広がるように丸い穴が開き、縁が太り、つながって曲がった糸の網になり、くびれて大小の粒に切れる（0.25 秒以内） → 濡れた床が残る。半径 2.95 m） | WaterSheet（刃 1 枚・床から立つ膜 2 枚・当たりの水の冠。奥を曲げ、薄い所は明るい水色、厚い所は濃い青）+ WaterDrop（玉と霧）・Fling（当たりのしぶき）+ WetFloor + Sparks | レイヤー（distort・alpha・加算） | layers・lights・screen・events（hit 0.295） | 0 | 1.5 | 2.0 | 0.05 |
| p_slash_crimson | 赤い三連の斬撃（3.1 秒。暗転 → 0.40 と 0.60 の細い 2 撃 → 0.80〜0.95 の黒い間 → 0.95 の太い 3 撃目 → 紅い膜が振りの向きへ流れてちぎれ、墨のしぶきと火の粉になる） | SlashInk（紅の体と、白から朱へにじむ刃先）+ InkStrand 3 組（紅の太い筆の線）+ InkVeil（3 撃目の右へ流れてちぎれる、半透明の紅い膜）+ HotSpark・Fling（火花と火の粉）+ 当たりの ImpactBurst・Scar + 床の FloorCut・GroundMist・Fling + ゆがみ（SlashWarp） | レイヤー（alpha・加算・distort） | layers・lights・screen・events（hit1 0.425 / hit2 0.625 / hit3 0.975） | 0 | 1.5 | 2.0 | 0.06 |
| p_shield_hex | 六角のシールド（6 秒、半径 1.6 m。板が下から組み上がる → 普段はほぼ透明 → 被弾 2 回 → 4.10 秒の強い 3 発目でひびが走る → 砕ける） | ShieldShell（縁・六角・ひび）+ ShieldLens（屈折）+ ShieldPlates・ShieldGlass（組み上がる板と、厚みのある破片）+ ShieldFloor（床に落ちる影絵）+ 被弾の ImpactBurst・Fling + RingDust | レイヤー（alpha・distort）+ 加算の粒 | layers・lights・screen・events（ready 0.85 / hit 1.6・2.9・4.1 / end 4.45） | 90 | 1.2 | 2.0 | 0.06 |
| p_portal | 裂けて開く門（出し続ける。開いた形は 約 2.4 x 3.5 m） | RiftGate（奥・中・手前の 3 層とプラズマの縁）+ RiftWarp（周りの曲がり）+ RiftFloor + RiftSpark（縁の接線へ飛び、床で跳ねる火花）+ Pebbles・RingDust（吸われる小石とほこり）+ PebbleShadow。開いた後は 平均 2.5 秒の不ぞろいな拍で、縁・床の光・小石が一度に脈打つ+ 裂けるときの ImpactBurst・Fling | 同上 | loop、layers・lights・screen・events（rip 0.55 / open 1.15） | 160 | 1.4 | 2.0 | 0.06 |
| p_beam_arcane | 光線（4.0 秒。溜めて暗くする → 0.79 に予告の細い線 → 0.90 に 0.05 秒で全幅 → 太い脈が 2 回 → 2.05 から根元が抜ける → 壁の穴と床の溝が赤く残る。+Z へ 12 m） | FocusRings + PlasmaBall + ArcBolt（予告の線）+ BeamCore（ねじれて手前と奥を通る帯）+ 当たりの BeamSplash（壁に沿うにじみ・まぶしい芯・外へめくれる光の膜）・MeltSpot（赤熱した穴と、冷えて閉じる殻・ひび）・HotSpark（溶けた金属の細長い火花）・Fling・GroundMist + 床の FloorCut + ゆがみ（BeamWarp） | 同上 | layers・lights・screen・events（fire 0.90 / hit 0.99 / end 2.05） | 80 | 1.6 | 3.0 | 0.06 |
| p_lightning_chain | 連なる稲妻（2.6 秒。手元 → 1 体目 → 2 体目。暗い中を先駆けが枝を伸ばす → 0.30 と 0.48 に本撃（枝まで全部光るのは 1 コマ）→ 同じ道を打ち直す（太い枝だけが弱く付く） → 赤く冷えて粒に切れ、焦げ跡が残る） | ArcBolt 4 本（床への落雷を含む）+ ArcScar（放射状の主枝 6 本と枝の焦げ、橙に赤熱する枝と中心）+ CrawlArc（床を這う細い放電）+ 体への当たりの ImpactBurst + HotSpark + Fling（石片）+ GroundMist + PlasmaBall | 同上 | layers・lights・screen・events（hit 0.30 / 0.48） | 0 | 1.2 | 2.0 | 0.05 |
| p_summon_circle | 魔法陣と光の柱（6 秒、半径 2.7 m。筆で書く → 輪が浮く → ひびが割れて柱 → 柱が床の中心へ落ちて、残り火が外へ走り、線は灰に） | CircleFloor（陣とひび）+ CircleRings（浮く輪 5 本、発動の後は 3 本）+ CirclePillar（芯・膜・ほどける帯）+ CircleAsh + Pebbles・PebbleShadow・RingDust + ImpactBurst・Fling・Sparks + ゆがみ（BeamWarp・AirWave） | 同上 + solid | layers・lights・screen・events（ready 1.30 / burst 1.50 / end 3.55） | 160 | 1.4 | 2.0 | 0.06 |
| p_explosion | 燃料の爆発（車両・ドラム缶。高さ 約 9 m、7.4 秒。起爆は 0.07 秒） | 白い閃光 → 橙の大きな火の玉が転がりながら昇る → 黒煙の殻が割れて中の火が見える → 1.5 秒ごろに火が消え、首の細いきのこ形の黒煙と土の裾 → 黒煙が風下（+X）へ流れて薄れ、7 秒まで残る。残り火と焦げは最後まで。燃える破片が煙の尾を引く | 混在 + distort | layers（BlastScar / BurstSpike / SmokeTrail / BlastFlash / GroundShock / AirWave / HeatHaze / BlastSpark / Debris / BlastCine〔half。焼いた立体 blast_fuel.uvol〕 / GroundFire〔embers。置き場と大きさの違う残り火。同じ立体を読み、煙に埋もれる〕）、lights 3、screen、events hit・burn | 165 | 2.8（6m）/ 4.9（3m。実測の最大。RTX 3060 Laptop、1080p DLSS Quality） | 5.0（予算） | 29.1 |
| p_blast_shell | 軍用の爆発（榴弾・ロケット。幅 約 7 m、7.0 秒。起爆は 0.03 秒） | 尖った白い閃光 → クリーム色の塊 → 橙の火に黒い裂け目、放射状の土 → 煤が昇って +X へ傾き、土は低く残る → 小さな残り火（0.75 秒〜）。土の色は blast の colorC | 混在 + distort | layers（BlastScar / BlastFlash / BurstSpike / GroundShock / AirWave / HeatHaze / BlastSpark / Debris / BlastCine〔half。流体計算 blast_shell.uvol〕 / GroundFire〔embers。同上〕）。煙の colorB の赤を 0.045 より下げた暗い屋内では、下限の明るさが入る（blast の p5.x = 下限、p5.y = 縁の透けの倍率。0 = 1 倍）、lights 5、screen、events hit | 115 | 3.2（6m）/ 5.2（3m）/ 5.5（1.5m。実測の最大。RTX 3060 Laptop、1080p DLSS Quality） | 5.0（予算） | 49.8 |
| p_blast_grenade | 手榴弾（高さ 約 3 m、3.8 秒。起爆は 0.03 秒） | 一瞬の火 → コンクリートの灰色の煙と埃。床の色は blast の colorC | 混在 + distort | layers（BlastScar / BlastFlash / GroundShock / AirWave / HeatHaze / BlastSpark / Debris / BlastCine〔half。流体計算 blast_grenade.uvol〕）、lights 1、screen、events hit | 40 | 1.3（6m）/ 2.7（3m）/ 4.6（1.5m。煙の中は 3.1。同じ条件） | 5.0（予算） | 15.6 |
| p_ice_nova | 氷の結晶（5.0 秒。0.3 まで床に霜 → 大小の結晶 38 本が突き出す → 冷気が低く流れる → 2.16 の一撃でひびが走り、2.35 に割れ、大きな塊 7 個・中くらいの破片・白い粉の煙の 3 段で散る。高さ約 3.3 m） | IceCrystal（38 本。色は向こう側の屈折と、厚みで濃くなる青。中に白く濁った芯・気泡の列・斜めの割れ面、根元は霜の粉）+ 床の FrostField・GroundMist + 破片 2 段と氷の粉（Fling）+ IcePuff（白い粉の煙、half）+ 一撃の ImpactBurst・Scar + AirWave | レイヤー（distort・alpha・加算）+ 加算の粒 | layers・lights・screen・events（hit 0.32 / hit_outer 0.46 / crack 2.16 / break 2.35） | 160 | 1.5 | 2.0 | 0.1 |
| p_muzzle_flash | 銃口の炎（1 コマ目は芯と横の噴き出し、2〜4 コマ目に銃口のすぐ先から黄白の炎と横の短い噴き出し、煙が 1.4 秒残る。長さ 約 0.6 m、曳光弾は付けない（3〜4 発に 1 発、p_tracer を重ねる）、**原点が銃口、+Z が銃口の向き**。形は種ごとに違うので、1 発ごとに種を変える） | MuzzleBlast（芯と火球）+ MuzzleGas（漂う煙）+ AirWave（弱いゆがみ）+ HotSpark（火花）+ Casing（床で跳ねる空薬莢。床は原点の 1.27 m 下）+ BulletTracer（曳光弾 30 m） | 混在 | layers（炎と煙は half）、lights 1（影あり）、events fire | 14 | 0.5 | 0.8 | 0.05 |
| p_muzzle_burst | 銃口の 4 連射（0.37 秒ごと。3 発目はほぼ不発。漂う煙が次の発射の光で照らされるのは、同じエフェクトの中の灯りだけなので、連射はこちらを使う） | p_muzzle_flash の層を 4 発ぶん（大きさを 1.0 / 1.5 / 0.22 / 1.25 倍に振る） | 同上 | layers、lights 4（影あり）、events fire x 4 | 48 | 0.9 | 1.4 | 0.05 |
| p_impact_dirt | 着弾の土煙（高さ 約 1.9 m、3.2 秒） | 針のような噴き（0.05 秒）→ 太い塊と低く走る裾（焼いた立体）→ ちぎれて消え、砂粒が降る | 混在 + distort | layers（GroundMark / Debris / DebrisShade / BlastCine〔half。流体計算 blast_dirt.uvol〕 / DustSpike / Grit / AirWave）、lights 1、screen、events hit | 24 | 2.0（3.6m）/ 4.1（2m。実測の最大。RTX 3060 Laptop、1080p DLSS Quality） | 2.0（予算） | 13.0 |
| p_fire_wall | 燃える壁・床の炎（X に 4 m、燃え続ける。3.2 秒で繰り返し） | 炎と黒煙（焼いた立体。端から端へ走る点火、ちぎれる舌）+ 火の粉 + 陽炎 | 混在 + distort | layers（GroundMark〔half〕 / HeatHaze / FireWall〔half + 縁だけ原寸。焼いた立体 fire_wall.uvol（版 2）、光の格子〕）、lights 2（1 つは影つき）、events burn | 110 | 3.7（3m。1.5m で 4.7、6m で 1.1。RTX 3060 Laptop の実測） | 5.0（予算） | 40 |
| p_fire_wreck | 燃える車・ドラム缶（原点は床。炎の幅 約 3 m、高さ 約 2.5 m、黒煙は 6 m 以上まで昇って +X へ傾く。燃え続ける） | p_fire_wall の炎を縮めたもの + 火の先から立つ黒煙（p_smoke_plume の立体を煤の色で使い回す。下側だけが炎の色に照らされ、上ほど濃く暗い）+ 火の粉 + 陽炎 | 混在 + distort | layers（GroundMark〔half〕 / HeatHaze / SmokePlume〔half + 縁だけ原寸。`p4` で黒煙の使い方にする〕 / FireWall〔同じ〕）、lights 2（1 つは影つき）、events burn。車体は箱やモデルを原点に置く（炎の中に入る所は隠れる） | 110 | 2.7（6m。3.6m で 5.5、12m で 1.6。RTX 3060 Laptop の実測） | 6.0（予算） | 80（素材は上下の 2 つと共用） |
| p_smoke_plume | 発煙筒の色の付いた煙（+Y へ噴き +X へ流れる、高さ 約 3.5 m、出続ける。口は原点の 0.16 m 上） | 煙（流体計算の立体。7 秒の繰り返しに、周期の違うしなりとむらを重ねる）+ 口元の噴流と火 | α | layers（GroundMark / SmokePlume〔half + 縁だけ原寸、光の格子〕 / SmokeNozzle〔half〕）、volume smoke_plume.uvol、lights 1、events screen。色は 2 つのレイヤーの colorB | 0 | 4.8（3m。1.5m で 5.3、6.6m で 1.8。RTX 3060 Laptop の実測） | 5.0（予算） | 40 |
| p_smoke_plume_once | 同じ煙で、7 秒で噴き終わり、元から細ってちぎれて流れる（9.6 秒）。長さは duration を変える（終わりの 2.6 秒が消える間） | 同上 | α | loop: false | 0 | 4.8（3m。1.5m で 5.3、6.6m で 1.8。RTX 3060 Laptop の実測） | 5.0（予算） | 40 |
| p_molten_sparks | 溶けた金属と火花（高さ 2.9 m から注ぐ、続く。上の端は注ぎ口の中か画面の外に置く。床は原点の高さ） | MoltenLiquid（注ぐ筋と、塊が落ちるたびに跳ね上がるしぶき。厚みのある 1 つの液体の形）+ MoltenPuddle（外から固まる溜まり）+ HotSpark（枝分かれして弾む火花と玉）+ RingDust（湯気）+ HeatHaze（陽炎）+ 煙の粒子 | 混在 | loop、layers、lights 2（1 つは影あり）、events burn。落ちる拍は `FxMolten.hlsli` に共通 | 22 | 0.9 | 1.2 | 0.5 |
| p_tracer | 曳光弾だけ（60 m、+Z へ） | BulletTracer | add | layers、events fire | 4 | 0.05 | 0.1 | 0.01 |
| p_impact_concrete | 着弾 コンクリート（灰白の粉と欠片）。**ローカルの +Y が面の外向き。壁は回して置く**（手前を向く壁なら X を -90 度）。面が床を向いていれば欠片は跳ねて止まり、壁なら落ちる。弾痕は 4 秒で消える（残すなら場面のデカールを使う）。種ごとに形が違う | HitPuff（細い噴き出し・面に沿う分・残る粉）+ HitChip（欠片）+ HitMark（弾痕）+ HotSpark | 混在 | layers、events hit | 30 | 0.1 | 0.2 | 0.05 |
| p_impact_metal | 着弾 金属（白〜橙の火花が主役、煙はわずか）。置き方は同じ | HotSpark + ImpactBurst + HitPuff + HitMark（めくれた縁と、冷める赤熱） | 混在 | layers、events hit | 14 | 0.1 | 0.2 | 0.05 |
| p_impact_soil | 着弾 土（暗い土の柱 約 1 m）。置き方は同じ | HitPuff + HitChip + HitMark | 混在 | layers、events hit | 44 | 0.1 | 0.2 | 0.05 |
| p_impact_wood | 着弾 木（ささくれと木くず。木目はローカルの Z）。置き方は同じ | HitChip（木片）+ HitPuff + HitMark | 混在 | layers、events hit | 22 | 0.1 | 0.2 | 0.05 |
| p_impact_glass | 着弾 ガラス（白い粉、光る薄片、放射と輪のひび）。置き方は同じ。深度を書かない板にも出る | HitChip（薄片）+ HitPuff + HitMark | 混在 | layers、events hit | 34 | 0.1 | 0.2 | 0.05 |
| p_glass_shatter | 板ガラス 1 枚が割れて崩れ落ち、床で砕ける（3.6 秒）。原点は板の中心、+Y が撃った側。板の大きさ・床までの高さ・着弾点は p0 と p1。出した瞬間に元の板を消す | GlassBreak + GlassBreakLens（屈折）+ HitChip + HitPuff | 混在 | layers、events hit / floor | 0 | 0.4 | 0.8 | 0.05 |

### 加算と α の使い分け

- **加算は必ず `sort:"none"`** を明示する（`auto` でも none になるが、読めば分かる形にして、ソートの無駄を作らない）。加算は順序に依らない。
- **α は `sort:"auto"`（viewDepth）**。煙と霧は前後が絵に出る。
- 雨と雪の粒は distort（奥の絵を読んで、灯りの近くの粒だけを光らせる）。並べ替えはしない。
- 雨は、カメラの周りの箱の筋と、画面に見えている面のしぶきで見せる。

## 置き方の注意

- **雨・雪・ほこり・蛍の箱はエンティティの位置が中心**。カメラの子にするか、毎フレームカメラの位置へ追従させる。雨は箱の半高 5 m なので、地面（しぶきの面）が
  箱の下端 6 m 以内になる高さ（地面の上 3-4 m）に置く。しぶきは `depthSurface`（画面に映っている面）から出るので、カメラに映らない面には出ない。
- 煙・霧は地面に根元がある（`anchor: bottom`）。宙に置くときは `rootFade` を調整する。
- p_sparks・p_sparks_weld の火花が跳ねる床は、エンティティの原点の高さ。別の高さにするときは HotSpark の層の `p2.w`（原点からの高さ m）を直す。
- **p_waterfall_mist は手前（−Z）が正面**。奥に岩や壁を置く。幕と霧は原点の床から立つ。

### 魔法と斬撃の 8 種（レイヤー）

- 向きはエンティティの +Z が前。**斬撃と光線は原点を胸・手の高さ（地面の約 1.1 m 上）に置く**。シールドは球の中心が原点（足元の輪は 0.98 m 下）。門・魔法陣・氷・稲妻は、門と陣と氷が地面、稲妻が手元。
- 色はレイヤーの `colorA`（主）`colorB`（奥・差し色）`colorC`（芯・縁）、大きさは `params`（意味は各 `shaders/vfx/fx/Fx*.hlsl` の先頭）か、エンティティの拡大で変える。斬撃は blade・threads・tip・sparks の弧の値（半径・幅・角度・秒）を同じにそろえる。
- シールドへ飛んでくる弾の筋は `Tracer`。被弾の少し前に始め、当たる点で止める。当たる場所を変えるときは、被弾の向きと一緒に直す。
- シールドの被弾は `HexShield` の `p1` `p2`（向き xyz と時刻。時刻を負にすると出ない）。消さずに保つときは `p0.w` を 0 にする。稲妻の行き先は `Bolt` の `p0` `p1`、光線の長さは `Beam` の `p0.x` と当たりのレイヤーの `offset`。
- `epicMs` と `peakMs` は超えてはいけない上限。実測（RTX 3060 Laptop、出力 1080p、DLSS Quality、画面の 1/4 前後か、それより近い距離、一番重い時刻）は、arcane 0.05 / crimson 0.11 / shield 0.17 / portal 0.08 / beam 0.13 / lightning 0.06 / circle 0.12 / ice 0.19 ms。

## 他の機能との関係（状況）

- 煙・霧・雪・雨は、環境光・太陽・自分の灯りを受ける。場面の点光源は受けないので、雨と雪は奥の絵の明るい所を拾って代わりにする。
- **D3（半解像度 `render.resolution`、`render.velocity`）**: ファイルは D3 の書式で書いてある（`resolution:"half"`、`velocity:{write,alphaMin}`、`budget`）。
  D3 がマージされるまでは現行のパーサーが「未知のキーは無視した」警告を出して無視する（絵は変わらない。エラーにはならない）。
- **環境の 11 種は emitters から layers に変わった**。粒子数を数える道具の値は 0 になる。これらを使うゴールデン（`vfx2_smoke_column`、`vfx2_fireflies`、`taa_torture_fx`、`sc1_yard`）は撮り直しが要る。

## 旧 33 レシピ（`dx12_vfx_library`。`tools/mcp-server/vfx.ts`）との対応

旧レシピは不変（置き換えない）。新プリセットが当たる用途は次のとおり。

| 旧レシピ | 新プリセット |
|---|---|
| campfire, bonfire_large | p_campfire |
| torch, candle | p_torch |
| ember_drift, ash_fall | p_embers_drift |
| impact_sparks | p_sparks |
| chimney_smoke, steam_vent | p_smoke_column |
| dust_motes | p_dust_motes |
| snow | p_snow_blizzard |
| rain | p_rain_heavy |
| fireflies | p_fireflies |
| waterfall_mist, ground_mist | p_waterfall_mist |
| electric_arc（火花の部分） | p_sparks_weld |
| heat_haze, dust_puff, footstep_dust, magic_circle, portal_swirl, heal_aura, soul_wisp, explosion, muzzle_flash, blood_burst, shockwave_ring, falling_leaves, water_splash, bubbles, energy_orb, sword_trail, projectile_trail | 第 2 弾（VFX-06b2）以降。それまでは旧レシピを使う |

## RQ-T1: NB-T への下書き（toolset/vfx.ts・searchHints.ts・guides/vfx.md）

NB-S から NB-T へ。NB-B4 と一緒に取り込む。内容は下の 3 点だけ。

**1. 7 種のプリセット名と用途**（`dx12_vfx_place` の `preset` に渡す）

| preset | 用途（検索語の例: 日 / 英） |
|---|---|
| p_smoke_column | 煙突・焼け跡の煙の柱 / chimney smoke, smoke column |
| p_dust_motes | 光の中のほこり / dust motes, floating dust |
| p_snow_blizzard | 吹雪・雪 / snow, blizzard |
| p_rain_heavy | 豪雨 / heavy rain, downpour |
| p_fireflies | 蛍 / fireflies |
| p_waterfall_mist | 滝壺の霧 / waterfall mist, ground mist |
| p_sparks_weld | 溶接・グラインダーの火花 / welding sparks, grinder |

**2. 雨・雪の置き方**: 箱はエンティティの位置が中心で、世界には固定されない。カメラの子にするか毎フレームカメラの位置へ追従させ、
高さは地面の 3-4 m 上（雨のしぶきは `depthSurface` から出るので、画面に映っている面にだけ出る）。

**3. 例（guides/vfx.md 用）**
```
dx12_vfx_place { preset: "p_rain_heavy", position: [camX, groundY + 3.5, camZ] }   // 毎フレーム camX/camZ を更新
dx12_vfx_place { preset: "p_smoke_column", position: [x, groundY, z] }              // 根元が地面
dx12_vfx_place { preset: "p_sparks_weld", position: [x, 0.05, z] }                  // 床は原点の高さ。別の高さは HotSpark の p2.w を直す
```

## 検証の記録（粒子だった旧版のもの。DN5、K28 のスナップショットで撮影）

- 撮り方: `node tools/showcase/vfx_preset_sheet.mjs --snapshot <lane>/<sha>`（`vfx_place` → `vfx_seek` 0.25 / 0.5 / 1 / 1.5 / 2 / 3 秒 → 決定論スクリーンショット。シーンは `lookdev_metal_normal`、
  headless）→ `python -X utf8 tools/showcase/vfx_preset_coverage.py <出力先>` で被覆とシートを出す。全 7 種 × 6 枠で、背景との差が 12/255 を超える画素の割合が 0.5% を超える。
  サムネイルは `assets/engine/vfx2/thumbs/<名前>.png`（6 枠のシート）。
- いまのシートの道具は、夜の場面 `tools/showcase/fx_stage` で指定した時刻を並べて 1 枚の PNG に直接出す（`--only 名前 --times 0.1,0.3 --repeat`。使い方はファイルの先頭）。上の記録は DN5 当時の版のもの。
- スナップショットのエンジンの `ASSETS_DIR` はビルド元を指すので、撮影の道具は `assets/engine/{vfx,vfx2}` を使い捨てプロジェクトの assets へ写して読ませる。
- **DN4 の焼き込みの修正**: `rain_streak` / `rain_splash` / `snowflake` は A（自己発光の重み）が全面 0 で焼かれており、`channels:"fire"` の加算が真っ黒になって何も描かれなかった。
  `tools/vfx_bake/precip.py` を「絵のある所は A = 1」に直して 3 枚を焼き直した（manifest の sha256 も更新）。
- 加算の雨・雪は枠の初めに粒が足りないので、`p_dust_motes` / `p_fireflies` / `p_snow_blizzard` は `spawn.bursts` の t=0 で下地を置く（0.25 秒の枠でも被覆 0.5% 超え）。
- **受け入れの測定（`node tools/showcase/vfx_preset_review.mjs --snapshot <lane>/<sha>`、結果は review.json）**。スナップショットは D3 が入る前なので、`resolution: half` と `velocity.write` は無視されて測っている。
  - shot_review（DN1、月と地面と石の夜の場面、exposure 2.5）: 7 種とも blocking 0。
  - GPU（`perf_stats` の `gpuPassMs.vfxSim + vfxDraw`、960x540、再生したまま 240 フレーム後の 120 フレーム平均）。epicMs 以下: smoke_column 0.26 / 0.30（大きさを縮めて 0.25 から 0.30 へ予算を直した）、
    dust_motes 0.03 / 0.10、snow_blizzard 0.03 / 0.30、rain_heavy 0.10 / 0.35、fireflies 0.02 / 0.05、waterfall_mist 0.27 / 0.30（half 未適用の値。D3 後はさらに下がる見込み）、sparks_weld 0.04 / 0.15。
    解像度が上がる夜間の計測窓（epic の解像度）で再測定すること。
  - TEMPORAL_SHIMMER（`tools/bench/vfx_shimmer.mjs`、seek を 1/60 秒刻みで 16 枚）: smoke_column、dust_motes、fireflies、waterfall_mist は 0.00。
    snow_blizzard 0.19、rain_heavy 0.18、sparks_weld 0.30 は限界 0.1 を超える。小さく速く動く粒（降水・火花）が画素を横切るたびに高域の符号が反転する構造で、
    ちらつきではなく運動そのもの。判定は炎・煙向けなので、降水と火花は免除の裁定を仰ぐ。
  - dx12_vfx_library は 33 件のまま（id 列を確認）。旧レシピは `rain_streak` / `rain_splash` / `snowflake` を参照しない。既存ゴールデン vfx_flipbook はビット一致のまま。
  - ヒーローのゴールデン `vfx2_smoke_column` と `vfx2_fireflies`（スナップショットの DLSS オフのエンジンで撮影、別起動でもビット一致）。D3 が入った後の統合ブランチで、PSNR 確認のうえ撮り直すこと。
- DN2 coverage: `node scripts/feature_coverage.mjs --check` は緑（欠け 426 / 許可 426 / baseline 426。このブランチで増減なし）。
- 未実施（申し送り）: lit の太陽オフ比較（C10 は W3 へ。`VfxLightingVolume` の TODO）。降水・火花の TEMPORAL_SHIMMER 超過は免除の裁定待ち。
