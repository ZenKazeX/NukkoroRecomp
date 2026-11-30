# landstream: guest function inventory

Every guest function of RE area 03 (`distance-streaming-re\03-land-blocks-streaming\functions.tsv`, 75 functions,
fragments of the loader's exec counted separately as there) plus the collision facades' block selection (r2-03 1.1)
and the baked file table lookup (03 8). Status:

- **PROVEN**: the native function equals the original instructions on the stated input domain in
  `runtime/tests/landstream_reference_tests.cpp` (reference interpreter, PAL main.dol), with a negative control.
- **NATIVE-UNPROVEN**: native code exists and follows the original, not compared instruction for instruction (reason
  given).
- **REPLACED-BY-DESIGN**: the guest mechanism is not reproduced because it is not observable (reason given).
- **NOT DONE**: not in this piece (owner given) or not implemented.

Native names are in `runtime/src/landstream/`. Section numbers refer to the area 03 README.

## TBlockManage and its API

| address | original | native | status | notes |
|---|---|---|---|---|
| 0x8003AAE8 | TBlockManage::Exec | `BlockManage::exec` | PROVEN | Exec form of the frame sequences (BuildMask, Stream, grace decrement incl. negative grace) |
| 0x8003A8D4 | BuildMask | `BlockManage::build_mask` | PROVEN | records in file order, overrides -1..3, publish-on-change, force flip, overrides cleared; no BDT = nothing |
| 0x8003A6DC | Stream | `BlockManage::stream` | PROVEN | requests / unloads / resident list in ascending order, +0x978 with the refused-block bug, +0x979 latch; negative control = the readiness erratum |
| 0x8003A578 | PointInBox | `BlockManage::point_in_box` | PROVEN | half-open per axis with fcmpo semantics: NaN passes both tests; null point = player 0 (0x80009548 / 0x80010244) |
| 0x8003AA58 | IsInMask | `BlockManage::is_in_mask` | PROVEN | modes -1..3 (only 0 and 1 answer) |
| 0x8003AAD8 | SetOverride | `BlockManage::set_override` | PROVEN | inside the frame sequences |
| 0x8003A554 | ForceFlip | `BlockManage::force_flip` | PROVEN | inside the frame sequences (+0x38 = 1, +0x979 = 0) |
| 0x8003ACD0 | SetPoint | `BlockManage::set_point` | PROVEN | inside the frame sequences |
| 0x8003A568 | GetSlot | `BlockManage::slot` | PROVEN | slot pointer <-> land slot index |
| 0x8003A4E8 | IsLoading | `BlockManage::is_loading` | PROVEN | states 0..6 |
| 0x8003A524 | IsResident | `BlockManage::is_resident` | PROVEN | |
| 0x8003A3A8 | BlocksAtPoint | `BlockManage::blocks_at_point` | PROVEN | count, ascending ids, the heap-2 allocation of count*2 bytes (natively a vector) |
| 0x8003A17C | MakeBlockListAt | `make_block_list_at` | PROVEN | list contents and the empty cases; the 0x34-byte object that the original leaks when no block holds the point is not reproduced (REPLACED: heap plumbing) |
| 0x80039F04 | AnyLoading | `BlockManage::any_loading` | PROVEN | weak list lock (expired = 0), no TBlockManage = 0 |
| 0x8003AB30 | Reset | `BlockManage::reset` | PROVEN | random objects: +0x34, +0x44..+0x977 and +0x979 cleared, +0x978 / grace / force flip / point kept, BDT freed, land unload-all |
| 0x8003AB90 | SetBDT | `parse_bdt` + `BlockManage::set_bdt` + `texcm_path` | PROVEN | little-endian file -> swapped words, count clamped after the swap loop, texCM name through the original sprintf; negative control = no clamp |
| 0x8003AC74 | Init | `Streamer::create_block_manage` | NATIVE-UNPROVEN | composition of Reset + (name 0) SetBDT; its sync-load branch is dead (only caller passes 0, r2-04 2k) |
| 0x8003ADB4 | TBlockManage ctor | `BlockManage::BlockManage` + `Streamer::create_block_manage` | NATIVE-UNPROVEN | field initialisation (grace 0, overrides 0, force flip 0, no BDT, index 0, registry[0]); the task / HandleUser plumbing is REPLACED; +0x978 is not written by the original (stale heap byte, unobservable: see README "Contracts") |
| 0x8003ACD8 | TBlockManage dtor | `Streamer::teardown` | NATIVE-UNPROVEN | Reset + registry cleared; the handle copy 0x80572544 not cleared (no native handle) |
| 0x8003B05C | dtor thunk (HandleUser this-0x28) | - | REPLACED-BY-DESIGN | C++ multiple-inheritance thunk |
| 0x80039EFC | HandleUser::GetHandle | - | REPLACED-BY-DESIGN | handle system: native code holds the BlockManage pointer |
| 0x8003AE98 | HandleUser ctor | - | REPLACED-BY-DESIGN | same |
| 0x8003AD6C | HandleUser dtor | - | REPLACED-BY-DESIGN | same |
| 0x8003AEB8 | ClearHandles | - | REPLACED-BY-DESIGN | writes {0,0}; whether {0,0} could resolve to a live object between the clear and the next ctor is the handle system's (area 07/08) - INFERRED never (open item) |
| 0x8003AFB8 | static init of 0x80572544 | - | REPLACED-BY-DESIGN | handle array |
| 0x8003B010 | static dtor of 0x80572544 | - | REPLACED-BY-DESIGN | handle array |
| 0x8003B048 | Handle ctor {0,-1} | - | REPLACED-BY-DESIGN | handle array |
| 0x8003A868 | GetLandManager | `Streamer::land` | REPLACED-BY-DESIGN | lazy static -> owned member |
| 0x80039FD0, 0x8003A010, 0x8003A060, 0x8003A0FC, 0x8003A140, 0x8003A150, 0x8003A258, 0x8003A2B4, 0x8003A350, 0x8003A374, 0x8003AEE8, 0x8003AF44, 0x8003AF6C | block-list shared_ptr plumbing (13) | `std::shared_ptr<BlockList>` | REPLACED-BY-DESIGN | boost-style counted pointer; only the list contents and expiry are observable (proven through MakeBlockListAt / AnyLoading) |

## Land manager

| address | original | native | status | notes |
|---|---|---|---|---|
| 0x800462EC | Request | `LandManager::request` | PROVEN | first slot with state 0, freeze refusal, full refusal, memset, loader ctor arguments; negative control = last free slot. A failed `new(0xD8)` (returns the slot at state 0) cannot happen natively |
| 0x800473A8 | UnloadSlot | `LandManager::unload` | PROVEN | state 5 only; per layer: animation handle resolve / unregister, world destroy (line 0x12C), tex-set reference (line 0x323), then COLI (line 0x139); +0xBC / tex set / handle not cleared. Domain: tex set 0..9 |
| 0x80047338 | UnloadAll | `LandManager::unload_all` | PROVEN | all 32 slots, texCM destroy (line 0x311); in-flight slots kept (erratum switch releases them) |
| 0x80046BB4 | LoadTexCM | `LandManager::load_texcm` | PROVEN | old texCM destroyed, sync open, named member or first `.TXD` of 2..14 (stop at a missing name), allocation failure, filter mode 6 also on 0 |
| 0x80047618 | LandManager ctor | `LandManager::LandManager` | NATIVE-UNPROVEN | field values (slots zero incl. animation handles {0,0}, -7.0, pause mirror 1); CreateLayerWorlds is area 04's |
| 0x800474DC | LandManager dtor | `LandManager` destructor / `Streamer` | REPLACED-BY-DESIGN | process-exit object; the layer-table world destroys are area 04's |
| 0x800476B0 / 0x80047580 | LandSlot ctor / dtor | `LandSlot` | REPLACED-BY-DESIGN | array construction; the ctor's {0,-1} handles are overwritten by the memsets (see LayerRec) |
| 0x800476FC / 0x800475DC | LayerRec ctor / dtor | `LayerRec` | REPLACED-BY-DESIGN | same |
| 0x80046CEC | CreateLayerWorlds | - | NOT DONE | area 04 (landdisp) owns the layer table's object worlds |
| 0x800460C0 | LandStageInit | `LandManager::stage_init` | NATIVE-UNPROVEN | this area's three bytes; the 15 LandDispManager tasks are area 04's |

## LandALoadMananger

| address | original | native | status | notes |
|---|---|---|---|---|
| 0x80046AF0 | ctor | `LandLoader::LandLoader` | PROVEN | path through the original sprintf, stage copy, slot state 1, busy registry add (args) |
| 0x80046A60 | dtor | `LandLoader::~LandLoader` | PROVEN | block then TEX archive destroyed, busy registry remove |
| 0x800466B4 | Exec (dispatch) | `LandLoader::exec` | PROVEN | 1500 blocks ctor..dtor, every reachable state |
| 0x800466EC | state 1 | `exec` case 1 | PROVEN | writes 6, runs 6 in the same exec |
| 0x800466F4 | state 6 | `exec` case 6 | PROVEN | slot 2, ONE alloc (failure: slot stuck at 2), async open; refused = empty resident block |
| 0x80046780 | state 7 | `exec` case 7 | PROVEN | |
| 0x8004679C | state 2 | `exec` case 2 | PROVEN | `_TEX` digits unchecked; table count 0 -> TEX archive + open (the original's sprintf argument bug: see README), else ++count. Domain: n in 0..9 |
| 0x80046910 | state 3 | `exec` case 3 | PROVEN | dict present -> no callback (stuck in 4: original bug kept) |
| 0x80046980 | state 5 | `exec` case 5 | PROVEN | |
| 0x800469A0 | state 8 | `exec` case 8 | PROVEN | |
| 0x800469D0 | state 0xA | `exec` case 0xA | PROVEN | |
| 0x80046A38 | state 0xC | `exec` case 0xC | PROVEN | state 0 + kill bit |
| 0x80046A4C | states 0/4/9/0xB | `exec` default | PROVEN | |
| 0x8004652C | StartLayers | `LandLoader::start_layers` | PROVEN | through state 8: per layer the first member with the tag, `_TEX` digits -> current dict (texCM / set / none), pending flags, block id; the layer tags read from the DOL equal `kLayerTags` |
| 0x80046438 | LayerLoaded | `LandLoader::on_layer_loaded` | PROVEN | world 0 included; animation registration with the block path; last layer -> slot 4, loader 0xA |
| 0x80046418 | ColiLoaded | `LandLoader::on_coli_loaded` | PROVEN | |
| 0x800463A8 | TexDictLoaded | `LandLoader::on_dict_loaded` | PROVEN | domain n 0..9 |

## Callers in other areas (this piece's part)

| address | original | native | status | notes |
|---|---|---|---|---|
| 0x80177964 | dat.one member callback (06) | `Streamer::create_block_manage` | NATIVE-UNPROVEN | the BDT part only: new TBlockManage (Reset -> unload all), SetBDT, texCM sync. PATH.PTP / ADB members are area 06's; a second BDT member is NOT DONE (the original keeps two live tasks; no shipped stage has two) |
| 0x800ED948 | BlockChange::ProcessHits | `apply_block_change` | NATIVE-UNPROVEN | the override rule per player contact; the contact walk and `__dynamic_cast` belong to the CharaColli / set-object pieces |
| 0x800ED828, 0x800EDC48, 0x800EDBB0 | BlockChange Update / ctor / dtor | - | NOT DONE | set-object lifecycle (setobj piece); parameters documented in README |
| 0x80021934 | SweepSphere block loop | `collision_worlds_live` | PROVEN | flags 1, landscape primitive stubbed: COLI worlds walked in order |
| 0x80021CA4 | OverlapSphere block loop | `collision_worlds_live` | PROVEN | same |
| 0x80021E24 | RayNearest list walk | `collision_worlds_listed` | PROVEN | same (segment shortening is the facade's, not selection) |
| 0x80021FE4 | RayAll list walk | `collision_worlds_listed` | PROVEN | same |
| 0x801E2A28 | file exists (baked table) | `FileTable::exists` | PROVEN | every table name, lower case, backslash, one-bit change, prefix, suffix; domain: first byte not 0x5B..0x7F, < 128 bytes |
| 0x801E2B88 | per-letter index build | `FileTable::FileTable` | PROVEN | all 27 index words |

## Counts

| status | count (rows above, plumbing groups expanded) |
|---|---|
| PROVEN | 43 (16 TBlockManage, 4 land manager, 17 loader incl. its 10 state fragments, 4 facade selections, 2 file table) |
| NATIVE-UNPROVEN | 7 (TBlockManage Init / ctor / dtor, land ctor, LandStageInit, dat.one BDT part, BlockChange rule) |
| REPLACED-BY-DESIGN | 27 (13 shared_ptr plumbing, 8 handle / thunk / static, getter, land dtor, 2 slot and 2 LayerRec ctor/dtor) |
| NOT DONE | 4 (CreateLayerWorlds -> landdisp; BlockChange Update / ctor / dtor -> setobj); plus the second-BDT case (not a function) |

## Installed (2026-11-30)

Owned in the running game (`gekko/native_landstream.cpp`, `extract/native-owners.txt`): 0x8003AAE8 TBlockManage::Exec,
0x800466B4 LandALoadMananger::Exec, 0x80046438 LayerLoaded, 0x80046418 ColiLoaded, 0x800463A8 TexDictLoaded,
0x80046A60 the loader dtor; through them BuildMask, Stream, Request, the loader ctor, UnloadSlot (from Stream) and
StartLayers run natively. Proven owner-vs-original by `landstream_owner_contract_tests`; tape gate 12/12; A/B not
slower (README "What is installed").
