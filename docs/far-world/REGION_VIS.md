# Far World region visibility (rules V1-V8c)

Piece `region-vis` of the Far World redesign after round 3 (`distance-streaming-re\REDESIGN_BRIEF.md`; record
`distance-streaming-re\r3-01-madmatrix-live\README.md` sections 2, 6, 8). Branch `rewrite/ds-region-vis` from
ds-integration 90aaeea (step 14). Code: `runtime/src/far_world/region_vis.*` (the rule), `world_cache.*` (the foreign
sets per triangle group), `runtime/scaffold/rw_driver/far_world.cpp` (the draw decision), the landstream owner's
override hook (`runtime/include/gekko/far_world_hook.h`, `runtime/src/gekko/native_landstream.cpp`). Test:
`runtime/tests/far_world_region_tests.cpp`. Results: section 6.

## 1. The five layers and the rule each follows

The redesign keeps five things apart so that extending one cannot alter another. This piece changes only the first.

| Layer | What it decides | Rule (owner) |
|---|---|---|
| Rendering visibility | what is drawn, from where | Landscape: the guest draws its current mask, unchanged. The host draws the other cached blocks under three filters, all read-only: the backdrop rule (V4, `backdrop_class.h`: region skylines only with their block in the current mask), the **region rule** (V1/V2, this document: no triangle of a block inside the region of a block it is never shown with, while that region is the eye's), the BlockChange force-outs (V3), **co-located areas** (V5: no part of a block whose structure holds the eye's area and reaches into it) and **region light** (V6: glare that stands in no region, and blocks that are nothing but glare, only from their own region). Far-class entities: the activation piece |
| Entity initialisation | when an entity is constructed and what it writes | Not changed here (activation piece, `rewrite/ds-activation`) |
| Spatial placement | where things are | Land is drawn at its file coordinates and never moved (r3-01 P1); the region rule removes triangles, it never moves or substitutes anything |
| Collision activation | which collision answers queries | The original's: COLI worlds of blocks in either mask (03 section 6). The host world collision (`world_collision.*`) is published but has no reader since the enemy split (r3-04); no host collision outside the guest masks (step 14). If a host reader is ever added it must filter with the same rule: `foreign_regions()` for a point of block B is the set of eye regions in which B must not exist there (block 55's `_COLI` inside the corridor would otherwise be a wall, r3-01 C1) |
| Gameplay activation | spawn, AI, damage, triggers | The original's; the region rule reads the guest's mask and overrides, never writes guest memory |

## 2. The original's rule (what the host follows)

- **Mask** (VERIFIED, 03 5.1): TBlockManage::BuildMask 0x8003A8D4 (task group 10) tests ONE point against every BDT
  record (PointInBox 0x8003A578, half-open `min <= p < max` per axis): the point is `+0x3C` when set, else player 0's
  position (`0x80010244(0x80009548(), 0)`); then the per-block overrides `+0x2E8` (1 force in, 2 force out, written by
  BlockChange 0x800ED948 in group 11 of the previous frame, zeroed after every build). The result goes to the other
  buffer only when it differs.
- **Draw** (VERIFIED, 04): LandDispManager 0x800471BC draws "slot resident (state 5) AND in the current mask" (IsInMask
  mode 1). Nothing else of the landscape is ever drawn.
- **Consequence** (r3-01 section 6, VERIFIED for stg0403): the boxes are an exclusion map. Where two areas share space
  (Mad Matrix: the hub's central tower 55-57 and the corridor arena 62-65, split at y = -100 and z = 12,300), the
  original never draws the other area's land: it is in no mask built from a point of this area.

## 3. The rule (V1, V2)

Definitions (all from the BDT, per stage, `build_region_map`):

- **Region evidence:** every BDT box that is not whole-stage (spans less than 90 % of the stage's BDT extent on x or
  z). A whole-stage box holds every point (stg0403 89: the stage's collision world) and separates nothing.
- **Exclusive blocks:** A and B are exclusive when no box of A meets a box of B (half-open boxes sharing a point). No
  point of the stage has both in its box mask, so the original never shows them together.
- **Foreign set of a triangle** of block B (by its centroid c): empty when c is in one of B's own boxes; otherwise every
  block A, exclusive with B, with a region-evidence box that holds c.
- **The eye region:** the guest's current mask buffer, read at the first layer of each pass (as before), without its
  backdrop-only blocks (rule 1 of `backdrop_class.h`, known from each block's first load). Such a block's boxes say
  where its skyline is shown from, not where land is (r2-06 1.4): Glyphic Canyon's backdrop blocks 60-66 are each
  shown in a few areas and exclusive with the terrain blocks they stand in for. Counting them withheld Glyphic Canyon
  block 4's terrain inside the area of blocks 5 / 6 (327 triangles, foreign to backdrop 63 only), a hole in real land,
  not a second area (INFERRED from the boxes and the layer classes; `region_census.py` with and without the filter:
  stg0201 3.0e7 -> 1.2e7 units^2, Air Fleet 1.7e8 -> 1.1e8, every other stage unchanged).

Draw decision for a cached block B that the guest does not draw: if B is in the current mask (still loading for the
guest), B is drawn whole; otherwise each submesh whose foreign set meets the current mask is withheld (`region_hides`,
one 168-bit AND). Decided every pass from the current mask (V2): blocks 55-57 are drawn whole from the hub (they are in
its mask) and lose their corridor-space triangles exactly while a corridor block is in the mask.

Why "exclusive" and not simply "inside another region's box" (r3-01's census rule): regions nest and overlap. In
Cosmic Fall the towers 15 / 17 / 24 have small own boxes inside the big open region 30; their tops and feet stand in
30's space, and the original shows 30 and the towers together (from inside the towers' boxes both are in the mask).
Those triangles are far scenery, not foreign land. The census rule withholds them (up to 46.6 % of the far land from a
Cosmic Fall eye, `region_census.py` on the disc data); the exclusive rule does not, and still withholds the whole Mad
Matrix slab (section 6). Exclusive pairs are exactly the co-located areas: the designers keep their boxes apart so that
no point sees both.

Granularity: one triangle by its centroid, grouped at load time (on the cache's workers) into submeshes of equal
(foreign set, material). A block without foreign triangles keeps its old submeshes in their old order. Cost: the load
does one own-box test per triangle and, outside the own boxes, one test per evidence box of an exclusive block; the
draw does one AND per submesh of the few split layers.

## 4. BlockChange (V3) and the backdrop rules (V4)

- **V3:** the landstream owner (`native_landstream.cpp`, TBlockManage::Exec) calls `far_world_hook::mask_overrides`
  with the overrides its build is about to consume. A block with override 2 (force out) is not drawn by the host while
  that build's mask is current. Force-in (1) needs nothing: the block is in the current mask (the guest draws it once
  resident, the cache fills in until then). Without the owner (`SHADOW_NATIVE_LANDSTREAM=0`) the overrides are read
  from `+0x2E8` at the first layer of each pass: those were written by BlockChange this frame for the next build, so the
  host follows one frame ahead at the first and last frame of a contact and exactly in between. No shipped stage has a
  route on the gate tapes that touches a BlockChange (stg0201 has BlockChange layouts, r2-03): the path is covered by
  code reading and the hook's unit of work (one array scan), not by a tape (section 7).
- **V4:** unchanged. A backdrop layer (rules 1-3 of `backdrop_class.h`) is drawn only with its block in the current mask,
  and then the region rule does not apply (a block of the current mask is drawn whole). The region rule adds a filter
  for the scene layers (`_OS_`, `_O_`, `_P_`, glare, ...) the backdrop rule never looks at.

## 4a. Co-located areas (V5) and region light (V6), added 2026-12-01

User decision (2026-12-01): hide the far hub glow when viewed from the Mad Matrix corridors, through a general
region-aware rule, keeping the corridor's original colours, the hub's own view of its glow and every legitimate far
view. After V1 the corridors still showed the hub's underside and glow around their tubes (13-34 % of the picture,
rec-play1). Those triangles are not inside the corridor's boxes, so V1 keeps them. Three things in the original's own
data separate them from legitimate far scenery.

**Candidates tested and rejected (all on every stage's disc data, `.build\rd-scratch\ana\`):**

| Candidate | Result |
|---|---|
| (a) Box-graph connectivity (regions joined only through teleporters are separate spaces) | Mad Matrix is ONE component: the shaft 68 joins corridor and hub, and the warp-anchor boxes (70's box around the hub's WARP_HOLE at (-8910, 230, 0), 80's at (8910, 231, 0)) join the side corridors. Separating teleport-joined spaces needs the warp targets, which the BDT does not hold; with them, the south corridor would still be joined by 68 (`components.py`) |
| (b) "Is B ever drawn with the eye region" (exclusivity per block) | Every far block is exclusive with the eye's region by definition; it would remove all far scenery (Westopolis included) |
| Stacked exclusive areas (overlap on x and z, separated in y) | 18 stages have such pairs; hides up to 99.7 % of the far area in The Doom, 45.8 % in Cryptic Castle, 10.9 % in Westopolis (`stacked.py`, `spaces.py`) |
| Intrusion by area (B has >= 1e6 units^2 foreign in C), with or without walking C's neighbours | hides 22-100 % of the far area on 12 stages, Cosmic Fall's tower 29 included (`v5v6.py`, `v5direct.py`) |

**V5, co-located areas (implemented).** B and C are co-located when B has scene geometry foreign to C (V1: exclusive,
inside C's region) AND the bounds of C's scene geometry lie inside the bounds of B's (both without region backdrops and
without glare). C's area is built inside B's structure, and the boxes choose which one exists. While C is an eye region
(and B is not in the current mask), no part of B is drawn. Found on five stages only (`far_world_region_tests` and
`v5v6b.py` agree): Mad Matrix (the hub's outer structure 55-59 around its corridors 63-67, 76, 81-86, 92-94; the north
end 98 around 94-96), Air Fleet (the carrier 1 around the areas 7 / 9 / 11 / 17), Cryptic Castle (the variant 44 around
9 / 10 / 22 / 33, 41 around 22, 6 around 3), The Doom (26 around 7), Lost Impact (29 around 34 / 42 / 46). None in
Westopolis, Final Haunt, Cosmic Fall, Glyphic Canyon, Sky Troops, Lethal Highway, Prison Island.

**V6, region light (implemented).** A glare world (`_G_` / `_GL_`, the bloom sources of the glare pass) is the light of
its block's region. Its triangles that stand in no region box at all (whole-stage boxes do not count), and every layer
of a block that is nothing but glare, are drawn by the host only while the block is in the current mask (like a region
backdrop). Glare inside some region stays far scenery. Light-only blocks: Mad Matrix 54 (the hub's sky glow; its region
is the hub's upper space), 64, 77; Digital Circuit 45-48; Central City 29; stg0510 4; stg0906 4. Placeless glare: Mad
Matrix 54 / 55 / 97 / 98 / 83, Final Haunt 1 / 3 / 20, Black Comet 11 / 20, stg0700 9 / 18 / 20, Prison Island 16,
GUN Fortress 24, Lost Impact 29 / 30 / 32, stg0906 1. Why glare and not all geometry outside the boxes: glare is a
full-strength screen effect (bloom does not fall off with distance) that the original only ever composes for the
current region, while land outside the boxes (terrain edges, Westopolis' far streets, 9.4 % of its land) is real far
scenery.

The corridor start (block 60, before the arena) has no co-located block, so 55-57 are drawn from there when in view;
the glow (V6) is gone everywhere in the corridors. See the results for the pictures.

## 4b. Never nearer than the original (V7), added 2026-12-01

Record: `distance-streaming-re\r4-01-madmatrix-session\README.md` section 2.1 (D1, the red tower entrance of Mad
Matrix, rec-madmatrix1 frames 11,580-12,720). Block 90's `_O_` panel (16 triangles at z -11,565) stands in front of the
warp hole cmn #312. Its boxes (BDT 128-130) give it the hub's southern band but leave out the entrance strip, so from
the strip the original's mask never holds 90 and LandDispManager never draws the panel: it is a facade the hub sees,
removed on approach. V1 / V5 / V6 do not see it (90 meets 79 and 91, so it is not exclusive; nothing is co-located), and
the world cache drew the panel across the doorway (r4-01: SKIP_BLOCKS=90 makes ON = OFF over the whole approach).

**The rule (VERIFIED as the original's consequence, 03 5.1 / 04):** the original draws a triangle of block B only while
the mask point lies in one of B's own boxes. Let d_own(c) be the distance from the triangle's centroid c to the
nearest of B's boxes (0 inside one). From a mask point nearer to c than d_own(c) the original therefore never shows the
triangle. The host follows: **while B is outside the current mask, a triangle is not drawn when |mask point - c| <
d_own(c).** It never removes something the original shows from that distance; it removes only "closer than the
original ever lets you be". The mask point is the one BuildMask tested (TBlockManage +0x3C when set, else player 0),
never the camera (section 5).

**Implementation.**
- Load (`world_cache.cpp merge_world`, on the cache's workers): per triangle d_own from the block's own BDT boxes
  (`own_distance`, closed boxes). Triangles with d_own >= 1 unit (`kOwnDistanceMin`; below that a centroid lies on its
  own box's face, the r4-01 oracle's filter) go into a **near cluster** keyed by the d_own bucket (4 per doubling,
  `kNearBucketsPerOctave`) and a spatial cell of the bucket's scale (a quarter of the bucket's lower d_own, at least 128
  units). A cluster keeps the bounds of its centroids and its largest d_own (`NearLimit`).
- The plain submeshes are the step 16 set, in its order (the layer classes are still decided from them only). A plain
  submesh that holds triangles of a cluster also gets **pieces** after the plain set: its triangles again, one piece per
  cluster (cluster 0: the rest), with their own copy of the indices; its record names its pieces (`piece_first`,
  `pieces`).
- Draw (`far_world.cpp`): for a block outside the current mask (region rule on, `SHADOW_FAR_WORLD_V7` not 0), the
  layer's union of clusters is tested first; only when it passes are the clusters tested (`near_hides`: nearer to the
  mask point than their largest d_own). A plain submesh that holds a withheld cluster is drawn as its other pieces;
  every other submesh as in step 16. Cost: one point-box distance per drawn layer of a non-mask block with clusters,
  one per cluster only near the point, and extra draws only for the submeshes actually cut. (A first version drew the
  whole layer from a fully split set while any cluster was near: +10 % cache draws and +1.4 % game-thread CPU on
  Westopolis Far World ON, outside the spread; replaced, see the results.)
- Draw cost (2026-12-01, second pass; the decisions and draws are unchanged, results 8): the clusters are tested in two
  levels (`near_withheld`): at load they are grouped by d_own bucket and a coarse cell (8 cluster cells per edge,
  `build_near_groups`), a group keeps the union of its clusters' bounds and their largest d_own, and a group the point
  is not nearer to than that d_own is skipped whole (exact: it holds no withheld cluster; the unit case and the route
  oracle compare it with every cluster tested alone). V7's resident data lives apart (`NearLayer`, only for a layer
  with a split set), so the draw's per-submesh record and per-layer record are step 16's again; the per-submesh draw
  is one force-inlined body for both loops (`SubmeshDraw`).
- The mask point comes from the landstream owner's hook `far_world_hook::mask_point`, called after its build with
  `BlockManage::tested_point()` (the build records the point it tested: +0x3C's when set, else player 0's position as
  it fetched it; nothing else changes in the build, no extra call), or, without the owner, from guest memory at the
  first layer of each pass (+0x3C, else the list [r13+0x2B34] -> element 0 -> object + 8, as
  `native_object_range.cpp` reads it).

**Conservative toward withholding, bounded.** A cluster is withheld when the point is nearer to its centroid bounds than
its largest d_own; since |p - c| >= distance(p, bounds), **no triangle the rule withholds is ever drawn**. A triangle
withheld together with it lies within (bucket ratio 1.19) x d_own + the cell diagonal of the point: measured worst
2.28 x d_own over every layout point of every stage (`far_world_region_tests`). Such triangles are also never shown by
the original from that point (their block is not in its mask); V7 only takes back a little more of Far World's addition
near the facade, never content of the original's own view.

**What it leaves alone, by construction:** every block of the current mask (the guest's, or the host's while loading);
every triangle inside its own boxes (d_own 0); far land seen from farther than its d_own (Westopolis' far streets,
Cosmic Fall's towers: nothing withheld from 5,000 units, test); V1-V6 unchanged (V7 is an extra condition on the same
non-mask blocks). Constants are one value for every stage; no stage lists, no per-stage thresholds.

**Tests** (`far_world_region_tests`): unit cases (d_own, buckets, cells, the panel's cluster at #312 and from 565
units, the limit at exactly the largest d_own, the layer union); the **route oracle** (r4-01 `route_oracle.py` ported):
every layout entry of every stage (26,567 points, the four layout files, raised 60 units), the original's mask, the
host's whole draw decision (backdrop layers, V1 foreign sets against the eye regions, V5, V6, V7 with the plain / split
choice), d_own recomputed in double precision: **zero triangles drawn nearer than their d_own on every stage**; Mad
Matrix #312 withholds all 16 triangles of block 90 `_O_`; no hub point farther than 90's largest d_own withholds any of
it; every split set holds the plain set's triangles; every triangle with d_own >= 1 lies in a cluster whose bounds and
d_own cover it. `FAR_WORLD_ORACLE_NO_V7=1` runs the oracle on step 16's drawing (rows within 1,500 units, as the Python
oracle lists them) and `FAR_WORLD_ORACLE_TSV=<file>` writes the rows.

**Open to r4-02:** V7 is one more filter on the same draw decision; an extra condition from the stage-specific
visibility study (`distance-streaming-re\r4-02-stage-specific-visibility\`) goes beside it in `far_world_draw_layer`
(per block or per submesh) without touching V7's data. V7 does not settle D2 (the red tower interior and the hub see
each other) or D3 (the goal-side spiral); see the results.

## 4c. Texture-pattern animation in the world cache (FW-T1), added 2026-12-01

Record: `distance-streaming-re\r4-02-stage-specific-visibility\README.md` E3 / 3.3. Not a visibility rule: the cache
drew far animated land frozen on its load-time frame (the cache material is a texture name fixed at load; the guest's
own sector draws read the material's texture word every draw, `pipelines.cpp` pipeline_sector). Mad Matrix's data
streams (`s0403_knp1..4`, all on `_G_`), Digital Circuit's `s0200_knr`, GUN Fortress' corridor lights and the other
pattern users of r4-02's E3 list stood still beyond the guest's own blocks.

**The original (VERIFIED, decompiles; `far_world/patterns.h`):** the stage's ADB members are swapped and listed by
0x8004FEE0 in the manager 0x80571C00 ({next, ADB*} nodes in load order). When a land layer world loads, 0x8004FC8C walks
its materials in order and, for each with a texture, every ADB in list order: an equal name (strcmp, the ADB's +4) lists
a pair while fewer than 31 are listed (per world). TTextureChange::Init 0x8004F284 makes an entry per pair whose name is
in the current dictionary, with the frame textures "%s.%d" (base +0x24, key frame numbers) and its current frame 0.
Exec 0x8004F3C4 advances the set's clock (+0x34) by 60 dt; ApplyEntry 0x8004F1C4 sets frames[k] when the key index
k = FrameAt 0x8004F0FC (the cutscene clock 0x805E4A60 when >= 0, else the set's clock; local = t - period x
(int)(t / period); the last key whose start <= local) is >= 0 and differs from the entry's current frame.

**The host (`far_world/patterns.*`, `world_cache.*`, `far_world.cpp`):**
- Load (workers): each cached layer keeps its world's material texture names in material order
  (`LayerGeometry::world_textures`) and each submesh its world material (`world_material`).
- Once per pass: the guest's ADB list is read (a few nodes; re-parsed only when it changes) and each ADB's frame
  textures are resolved in the cache's dictionary (an ADB whose name or any frame is missing is not animated).
- Per layer, once per list change: the layer's materials are matched against the list exactly as 0x8004FC8C does (the
  dictionary's own spelling of each name, case-sensitive, at most 31 pairs per world; a material with two pairs takes
  the later, which ApplyEntry applies last).
- Draw: a matched submesh draws the frame `pattern_shown_key` gives for the clock, else its own texture. The clock is
  the cutscene clock when >= 0, else the clock of the oldest live land set (the first TTextureChange of task group 3
  whose handle a loaded TObjLand slot layer holds, found as erratum E3 finds it and revalidated each frame). Erratum E3
  (on in both validation paths) gives every live land set that clock, so the cached block shows the frame the guest
  shows on its own blocks with the same pattern; without E3 it is the phase of a block in place since the stage started
  (a block that never loaded has no clock of its own).
- Shown frame (INFERRED from Init / ApplyEntry; the entry's state is not read): the material keeps its own texture
  until a key other than key 0 has been applied (the entry's current frame starts at 0, so key 0 is never applied
  first): with fewer than two keys, or while the clock is below key 1's start; from then on key k, and before the first
  key of a later cycle the last key the previous cycle reached. A period of 0 follows the
  original's arithmetic: fctiwz saturates, the product is 0, local = t.

Nothing is written to guest memory; Far World OFF never reaches it.

**Tests** (`far_world_pattern_tests`): the key choice with the original's float operations, the shown frame (before
key 1, wrap, before the first key, one key, a key beyond the period, period 0), the matching (order, case, the 31-pair
cap counted in pairs), frame names;
over every stage on the disc: the stage's ADBs against every cached layer, Mad Matrix's matches are the data streams
`s0403_knp*` on glare layers only, and every frame of a matched pattern is in its stage's texCM.

## 4d. MatFX DUAL second pass on cached land (FW-T2), added 2026-12-01

Record: `distance-streaming-re\r4-02-stage-specific-visibility\README.md` E4 / 3.4. The cache drew every submesh with
one texture (`render::Combine::OneStage`, no extra pass); the guest draws a land sector's DUAL materials with a second
textured pass (`pipelines.cpp` pipeline_sector -> matfx_layers, `render::ExtraPass::Kind::Dual`). Far land of Sky Troops
(51 DUAL land materials), Prison Island (38), Glyphic Canyon (20) and 8 more stages lost its second layer.

**The original's condition (VERIFIED in our guest path, which draws the original's sectors):** a mesh gets the dual pass
when its sector runs the MatFX sector pipeline (the sector's MatFX extension 0x120 enabled; pipeline_sector compares the
sector's pipeline with the MatFX one) and its material's MatFX effect is DUAL (4) or DUALUVTRANSFORM (6). The pass takes
the dual slot's texture and its filter / addressing, the slot's blend pair (RW enumeration 1..10), UV set 1 when the
world has two UV sets (flag 0x80), the layer's cut-off when the second texture has alpha. DUALUVTRANSFORM's matrices
are set at run time by UV animations; land has none (r4-02 census: no UV animation on land), so both layers draw with
the identity, as the guest's do.

**The host:**
- Import (`assets/geometry_import.*`): an atomic sector records its MatFX extension (`WorldSector::matfx`).
- Load (`world_cache.cpp` merge_world): a submesh carries the pass (`SubmeshMaterial::dual`, the second texture's name,
  filter and blend pair) exactly when its triangles come from MatFX sectors and its material has the effect. A DUAL
  material that also has triangles in plain sectors is split by that (its MatFX part under its own key); every other
  material keeps its single key, so a layer without such a mix keeps step 16's submesh order. uv1 is already merged.
- Integration: the second texture resolved in the stage's dictionary (`ResidentLayer::duals`, shared by the submeshes
  that draw the same pass; `DrawMaterial::dual` indexes it).
- Draw (`far_world.cpp`): the same `ExtraPass` matfx_layers builds for the guest's own sectors.

**Tests** (`far_world_dual_tests`): every block of every stage on the disc: the land DUAL materials per stage equal the
asset census (r4-02 E4: 0402 51, 0301 38, 0201 20, 0503 17, 0404 16, 0501 15, 0600 15, 0603 10, 0302 9, 0602 3, 0300
2); per layer, the triangles of the submeshes that carry the pass equal an independent recount (the layer's world
imported again: triangles of MatFX sectors with a DUAL / DUALUVTRANSFORM material; 0 differences); the 205 MatFX
sectors of the census; the blend pairs are listed (MEASURED: 5/6 x107, 5/2 x88, 1/2 x6, 1/5 x6 cached submeshes) and
the second textures missing from texCM (one: stg0603 `stg0603tn038`, drawn without its second texture, the cache
having only texCM; INFERRED: the guest finds it in a layer's own `_TEX` set).

## 4e. Black-void zones: the original fog up to the original far plane (V10a), added 2026-12-01

User decision (2026-12-01): in GENUINE black-void regions only, the original GX fog curve up to the original far plane
and nothing drawn beyond it; never disable Far World for a whole stage; no fog to hide geometry or region bugs; no stage
lists; no pop-in. Record and rule: `distance-streaming-re\r4-02-stage-specific-visibility\README.md` E1 / E2 and sections
7.1-7.4. The haze (cap 0.35) showed fogged far land at 65 % or more in Mad Matrix, where the original fades everything
to black at its far plane against a black background; unfogged glare floated beyond it.

**The classifier (`far_world/void_zones.*`; static per .fog entry; data only):** a fog-on entry is a VOID zone when
1. its authored colour (+0x24..+0x26) is (0, 0, 0) (the clear colour is the fog colour in every fog-on zone: TFogSet
   writes the same lanes to 0x8057E760, so the background is black too);
2. no block of its area mask has a backdrop-class `_N_` / `_D_` layer (`backdrop_class.h`; a local detail is not a
   horizon);
3. its far plane hides no authored land: for each eye block of the zone (its BDT boxes that span less than 90 % of the
   stage on x and z), the share of the stage's fogged land area (every layer but `_N_`, `_D_`, `_G_`, `_GL_`; triangle
   centroids) farther than the entry's far plane from the block's boxes; median <= 2 % and max <= 25 % over the zone's
   eye blocks (blocks with only whole-stage boxes: the union of the zone's boxes, 0).

**Deliberate spec change (MEASURED reason; for the user to confirm):** r4-02 7.2 bounds the max at 20 %, just above Mad
Matrix's 19.7 %, which r4-02 measured on land without block 68 (its RW 3.6 world, `.RP2`, is missing from r2-06's
`geo.pkl`: 342 fogged triangles, 0.36e7 units^2). The world cache parses block 68 (as the guest's loader does, r4-02
8.3), and with it Mad Matrix's worst eye block hides 20.6 %: under 20 % Mad Matrix would be a limit zone, against the
user's verdict list. The bound is 25 % here. It decides no other zone: every other black zone without a horizon layer
has a median above 2 % (0200 69 %, 0501 e0 9 %, 0501 e1 48 %, 0601 e0 87 %, 0602 85 / 89 %, 0604 e1 81 %).
Every other fog-on zone is a limit zone (normal Far World). The world cache runs it on a worker at the stage's inventory
(the .fog, then every block's land only when an entry can be void); the game thread waits for it at the stage fog's
first run (as it waits for the collision publication), so the flags never depend on worker speed.

**The weight (`far_world::FogErratum`, include/far_world/haze.h):** per TFogSet run past its gates (the runs E5 already
mirrors), w' = 0.98 w + 0.02 (w + sum over the active fog-on entries of void[e]) / (m + 1), exactly the colour lanes'
rule; the first ready frame (or the first run with fog on, or with the flags) starts at the target; unchanged while
m == 0; frozen with the task. w is 1 inside a void zone and 0 elsewhere, and moves at the original's own easing rate
when the eye's area set changes.

**The draw:**
- Fogged draws (`RwDriver::far_fog`, every guest and cache draw the guest fogs): the factor is w x the original GX
  curve (the camera's fog start to its far plane, as TFogSet eased them; 1 beyond) + (1 - w) x the capped haze, in the
  stage's fog colour (black in a void zone). Carried as `Recipe::void_weight / void_start / void_end` into the mesh,
  immediate and particle shaders (`fogged()`; 0 leaves the factor exactly as before).
- Unfogged additive cache layers (`_G_`, `_K_`: destination factor One, no fog flag) are scaled by 1 - w beyond the
  guest far plane (a black fog that is 0 inside the far plane and w beyond it), so the glare does not float in the void.
  Inside the far plane they are untouched, as the original's.
- Limit zones (w = 0) and every stage without a void zone: Far World exactly as before (haze, V1-V7, FW-T1, FW-T2).
  Far World OFF: nothing of this runs (the guest's own fog).

**Verdict on the disc (`far_world_void_tests`, r4-02 table 7.3 pinned):** void = Mad Matrix 0403 e0, the arenas 0610 /
0611 / 0614 / 0617 / 0618 e0, 2P 0800 / 0802 e0; every other fog-on entry is a limit zone with r4-02's reason (coloured;
an authored horizon: 0201 e1, 0302, 0402 e1, 0601 e1, 0604 e0, 0612, 0613, 0700; the far plane hides land: 0200 Digital
Circuit, 0501 e0 / e1, 0601 e0, 0602, 0604 e1).

**Not concealment:** w comes from fog data only, before any visibility rule, and never depends on what the cache draws.
D1 / D2 still need V7 / V8: in the Mad Matrix interior the hub towers lie within 30,000 and still show, fogged as the
original fogs them. Nothing else changes: no stage list, Far World stays on in every stage, no geometry is removed.

## 4f. Separate spaces (V8b), added 2026-12-02

User decision (2026-12-02): V8b - areas reached only through a warp-hole pair are separate spaces and are never drawn
from each other; no stage-specific exceptions, no fog or concealment, no new pop-in, keep legitimate distant scenery.
Record: `distance-streaming-re\r4-01-madmatrix-session\README.md` 2.2 (D2: the red tower interior, blocks 97 / 98,
and the hub, blocks 1-88, drawn from each other by the cache) and 7.6 of the results (D3: the goal-side spiral and red
glow = tube blocks 95 / 96 land and hub glare 90-94 seen from the interior). Code: `runtime/src/far_world/spaces.*`
(the rule), `world_cache.*` (the Spaces job, each block's nearest own boxes), `scaffold/rw_driver/far_world.cpp` (the
eye and the draw decision). Test: `far_world_region_tests` (unit cases, census over every stage).

### 4f.1 What the original does with the boxes (VERIFIED, 03 5.1 / 04 / r4-02 E12)

- BuildMask 0x8003A8D4 tests ONE point (TBlockManage +0x3C when set, else player 0) against every BDT box with
  PointInBox 0x8003A578 (half-open); LandDispManager 0x800471BC draws resident blocks of that mask. Two blocks are ever
  drawn together only where one point lies in a box of each: their boxes meet.
- While the player walks (or rides), the point moves continuously, so an area is entered from the next one through the
  masks of a chain of meeting boxes.
- A warp hole moves the point without a chain: WarpHole::ManagerTask 0x80129A28 fades to black (state 0), moves the
  player to the partner hole when black (state 1, 0x800B83E8), sets block manager +0x40 = 2 (rebuild around the new
  point, state 2), waits for +0x978 == 0 and +0x40 == 0 (state 3), fades in (r4-02 screen_effect_triggers.md section 2).
  The partner is the other enabled WARP_HOLE layout entry with the same link id (r3-03 row 6). On the disc every warp
  link has exactly two holes (01 `range_census.tsv`: stg0200 links 12 / 20, stg0403 10 / 12 / 18, stg0404 254, stg0503
  170 / 255, stg0601 1 / 2 / 3, stg0700 2; only in the `cmn` files).

### 4f.2 Why the plain box graph is not enough, and which edges are portals

With the whole-stage box (89) left out (it holds every point and joins nothing), Mad Matrix's boxes are ONE connected
component (REGION_VIS 4a candidate (a), confirmed): the hub reaches the red tower interior through 79 / 91 / 92 (the
entrance and puzzle rooms) and the tube 93 -> 94 -> 95 -> 96 -> 97, and block 69 has a box at each end of the warp pair
(the warp-pad piece: box at the hub end x +-2110, z -11800..-9970, and box 103 at terminal 4, x +-200, y >= 800, z
-19300..-18850). The warp is therefore not the only connection in the box graph: the tube is. V8b as literally stated
would separate nothing on Mad Matrix (r4-01 2.2 said so).

What the data says about the tube (VERIFIED from the disc, `far_world_region_tests` with `FAR_WORLD_V8_DIAG=stg0403`,
which prints per BDT record the collision triangles that touch it, by block and facing): its blocks 93-96 have no
`_COLI` member; the only collision that touches the boxes of 94, 95 and 96 is ONE triangle of block 89, a plane at
y = -1,500 under the whole stage (x -16,500..13,500, z -24,500..20,500), active only through 89's whole-stage box; 93's
box holds 92's room floor (34 up-facing triangles). The tube is the circuit ride: ELEC_ENTRANCE ds1 #54 (link 101)
stands at its mouth (0, 500, -13,502), and PATH.PTP's `path701_jn` / `path702_jn` (flags 0x1) run from (0, 504,
-13,503) through the tube to (0, 482, -17,970) in the interior (`docs/re/formats.md` 4 layout, read with
`07-archives-formats-rw-assets\_scratch\onefmt.py`). The player is a ball on that path (Player::Shadow::Electric,
r4-02 E14); collision never holds him there.

The criterion, from the original's own use of the boxes: BuildMask uses the player's point, and the point can REST in
a box only where collision holds him; the original's collision is the `_COLI` worlds of the blocks in the mask (03
section 6), so a block's triangles answer only at points inside its own boxes. A box where no active collision can hold
the point is used by the original only while something carries the point through it (a circuit ride, a fall): it is a
passage, not a place. Collision active through a whole-stage box (Mad Matrix 89's plane) is the same at every point and
tells no place from another, exactly as a whole-stage box separates nothing in the box graph; it does not count. So:
- **Walkable box:** a `_COLI` triangle of some block touches the part of the box that also lies in one of that
  block's own region boxes (closed bounds, exact triangle-box test).
- **Real opening:** an edge between two walkable boxes: the player can stand on both sides
  and walk across, and the original shows the two blocks together there.
- **Portal:** a chain through FREE boxes (no collision): the original's point crosses it only on a transport. It joins
  spaces the way a warp does.
- **Space:** a connected component of the walkable boxes (box graph without free and whole-stage boxes).
- **Separated spaces:** a warp pair whose two holes lie in walkable boxes of different spaces. A pair whose holes lie
  in one space (a shortcut inside an area) separates nothing; a stage without warps is never touched.
- A free box that meets walkable boxes of only one of two separated spaces is that space's (the passage's mouth); one
  that meets both (or neither) is the portal itself and belongs to no space.

No number in this was taken from Mad Matrix: there is no width, distance or count threshold. The same data decides every
stage (4f.5).

Mad Matrix with it (VERIFIED, test output): 139 boxes, 132 walkable in 2 spaces, 6 free (60: the corridor start, where
the entry circuit `path501-503` runs; one box each of 20 and 69 that no collision of their own reaches; 94, 95, 96: the
tube); link 10 (#312 hub / #324 interior) separates the two. Block codes: side a (the hub's hole) = 1-35, 54-73, 75-78,
80-87, 90-94 (the hub, the corridors, the side sections, the entrance and puzzle rooms, the tube's hub-side mouth 94, and
69, whose 66 triangles all stand at #312); side b = 96 (the tube's interior-side mouth), 97, 98; the portal 95 and the
whole-stage 89 are on no side (74 has no archive, 79 / 88 have no display layer). Links 12 and 18 (the side sections'
warps) lie in one space: the sections are joined to the hub by walkable boxes at the hub's edge and separate nothing.

### 4f.3 The rule (host draw only)

- **Eye:** the mask point (the point BuildMask tested: the landstream owner's hook, else +0x3C, else player 0 - V7's
  point), never the camera. For each separating pair the eye is on side a when a box holding the point is on side a and
  none on side b (and the reverse); a point only in portal boxes is on no side.
- **A block's space:** each triangle's nearest own BDT box (closed boxes; ties keep every nearest box) is recorded at
  load (`LayerGeometry::own_used`, the non-backdrop layers), and the block belongs to a side when every recorded box is
  on that side. Block 69 has boxes in both spaces but all its 66 triangles stand at the hub's hole: it is the hub's.
- **Draw:** a cached block outside the current mask whose space is the side opposite the eye's is not drawn (every
  layer). Blocks of the current mask, blocks of no side (the portal 95, blocks with whole-stage boxes, stages without a
  separating pair) and every rule before it (backdrops V4, V1, V3, V5, V6, V7) are unchanged; V8b only withholds.
- **When:** the space map is computed by a worker job at the stage's inventory (the four layout files; only when a link
  has two holes, every block's `_COLI`); the draw path waits for it at the stage's first pass, as for the void zones, so
  it never depends on how fast the workers were. Per pass: one point test over the coded boxes; per block layer one AND.
- **Switch:** `SHADOW_FAR_WORLD_V8=0` turns it off (and the job); `SHADOW_FAR_WORLD_REGION=0` turns every region rule
  off; `=show` draws what V8b withholds in magenta. The far-world line reports `V8 on|off`; the space map is logged as
  `[far-world] V8 <stage>: ...`; the report line counts the withheld block-layer draws.

### 4f.4 The eye at the warp, in the tube, and when camera and player are in different spaces

- **At the warp (#312 <-> #324):** the hole fades to black first; the player is moved only when the screen is fully
  black; the eye follows the point (with the owner's hook at the next mask build, otherwise at the next pass), so the
  space switch happens while the screen is black; the guest then waits for its blocks and fades in. The host shows the
  new space's land from the first visible frame and never the old one: no pop-in beyond the original's.
- **In the tube (ride from the hub, z falling):** down to z -15,700 the point is in boxes of the hub's side (93, 94 -
  the hub's mouth - and above z -15,000 also 54, the hub's sky-glow box), so the interior is withheld; between -15,700
  and -15,710 it is in the portal 95 alone (no side: both drawn); from -15,710 on it is in 96, the interior's mouth, and
  the hub is withheld. The interior therefore appears at z -15,710, before the original's own mask first holds 97 (z
  -16,510, where 95's and 97's boxes overlap): earlier than the original, never later; the hub disappears behind the
  rider at the same point. Both happen inside the tube, 800 units before the original's own switch.
- **Camera and player in different spaces:** the eye is the player's point, as BuildMask's is: if the camera stands in
  a portal or in the other space (a camera lagging at the tube's exit, a cutscene camera), the host shows the player's
  space and withholds the other one, exactly as the original draws the player's mask from any camera. In 2P both
  viewports use player 0's point, as the original does.

### 4f.5 Census over every stage (far_world_region_tests; numbers in REGION_VIS_RESULTS.md section 10)

Stages with warp holes: stg0200, 0403, 0404, 0503, 0601, 0700. Separating pairs: Mad Matrix (link 10) and Black Comet
(links 1, 2, 3: its three areas are separate even in the plain box graph and joined only by warps). Every other warp
pair lies in one space. Westopolis, Final Haunt, Cosmic Fall, Glyphic Canyon and Sky Troops have no warp hole: V8b
withholds nothing there (checked at every layout point).

## 4g. Passage blocks (V8c), added 2026-12-02

User decision (2026-12-02, after V8b): the pink tube spiral drawn at the red tower goal (rec-madmatrix1 frame 24,300) is
rejected. Extended draw distance stays, but what the original's mask sequence never shows from where the player is must
stay out of sight. Far World OFF shows no spiral there.

**Why the original does not show the tube at the goal (VERIFIED):** BuildMask's point at the goal (0, 160, -19,070)
lies in the boxes of 97 and 98 (and the whole-stage 89) only; the tube blocks' boxes (93: z -14,640..-13,460, x +-420;
94-96: z -17,660..-13,660, x +-2,000) do not hold it, so 93-96 are not in the mask and LandDispManager does not draw them.
Mad Matrix has no BlockChange (r4-01 section 1), and the stage load only makes the mask's blocks resident; nothing else
draws land. The original shows the tube's land only while the point is inside the tube's boxes: during the circuit ride
(ELEC_ENTRANCE ds1 #54, `path701/702_jn`) and briefly at its two mouths.

**Why V7 and V8b still drew it:** V7 withholds a triangle only from points nearer than its d_own (distance to its own
boxes); the spiral stands inside 95 / 96's own boxes (d_own 0), so V7 never withholds it. V8b gave the tube's boxes to
no space (95, the portal) or to the interior (96, the mouth that meets 97's box), so from the interior it stayed far
scenery.

**The rule (V8c, universal):** a **passage block** is a block that has region boxes, every one of them free (no block's
`_COLI` acts in it: 4f.2's walkability test), and no whole-stage box. The player's point is in its boxes only while
something carries it through (a ride, a fall); there is no place in it from which the block's land is ever seen except
its own boxes. So the host draws a passage block only while it is in the current mask (the guest's own draw, or the
cache filling in while the guest loads it), never outside it. Only on a stage that has region collision (some walkable
region box): where all collision acts through a whole-stage box (boss arenas, 2P stages: stg0616, 0801, 0902, 0905,
8900), a free region box can still hold the player and says nothing.

Census (`far_world_region_tests`, every stage): passage blocks stg0401 {40}, stg0403 {60, 94, 95, 96}, stg0906 {4},
stg0911 {6}, stg9900 {2, 7-22}. Only Mad Matrix's have drawn geometry that the rule changes from a layout point
(stg0401 40 and stg0911 6 have no display layer; stg0906 4 is glare-only, already V6; stg9900 has no layout points);
the test asserts that no stage other than Mad Matrix and Black Comet loses anything at a layout point. Mad Matrix:
60 is the entry corridor's circuit start, 94-96 the tube. From the goal (nrm #88) and the interior's warp hole (#324)
95 / 96 are withheld; 97 / 98 are not. The V7 oracle stays at 0 rows.

**The ride itself:** while the point is in the tube's boxes the tube blocks are in the mask and drawn exactly as the
original draws them (the guest, or the cache while the guest loads); the spiral stays visible while riding. It appears
and disappears at the original's own mask changes: no pop-in beyond the original's.

**Switch:** part of V8 (`SHADOW_FAR_WORLD_V8=0` turns V8b and V8c off; the withheld draws are counted with V8b's). The
space map (now built on every stage, from every block's `_COLI`) logs `passage blocks {...}`.

## 5. The eye when camera and player are in different regions

The eye region is the original's: player 0's point (or TBlockManage +0x3C), never the camera. When the camera stands
in another region than the player (a cutscene camera in the hub while the player is in the corridor, or a camera behind
a wall of a co-located area), the host shows what the original's mask allows - the player's region's land, and far land
minus what is foreign to the player's region. This is the same choice the original makes for its own drawing (it draws
the player's mask from any camera), so the host never shows the other area's land where the original's own blocks are.
In 2P both viewports use player 0's mask, as the original does (03 "Player 0 only").

No pop-in: foreign triangles appear at the frame the eye's mask stops holding the region they intrude into - the same
frame the original's mask changes - and not earlier; everything else of a far block is drawn as before (from its first
resident frame).

## 6. Results and open items

`docs/far-world/REGION_VIS_RESULTS.md`: gate 12/12 OFF, A/B inside the spread (OFF and ON), Mad Matrix slab gone with
the crystals visible and 398/398 checkpoints, the census classification per stage, Westopolis / Final Haunt ON
unchanged, and what is still open.
