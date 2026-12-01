# Far World region visibility (rules V1-V6)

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
