# setobj: the layout-object manager, native (distance + streaming rewrite, piece "setobj")

Branch `rewrite/ds-setobj` (base `rewrite/far-world` 7fe994a). Brief: `distance-streaming-re\REWRITE_BRIEF.md`. RE record:
`distance-streaming-re\01-set-objects-ranges` (area 01), `02-object-activation-visibility`, `r2-02-object-gating`
(rule G). Every claim below is VERIFIED (an address or a test run named) or INFERRED (reasoning given).

## 1. What the piece is

The game's layout ("set") objects: the per-stage set files `stgNNNN_{cmn,nrm|hrd,ds1}.dat`, the SetManager (0x800 slots,
0x2C-byte entries, a 0x10000-byte misc pool, 256 link lists), the factory table 0x8052C1A0, the per-frame spawn pass
with its whole-pass gates (holder, stage running, pending resources), the respawn rules, the leave decision made by
each object's own gate (base `Gadget::IsFinished`), the link-group API and the manager-wide restart / leave operations.

## 2. Files

| file | what |
|---|---|
| `runtime/include/setobj/set_objects.h`, `runtime/src/setobj/set_objects.cpp` | the pure native model (no guest memory): flags, the range arithmetic in the original operation order, the layout-file and setid.bin parsers, the stage-bit rule, the class registry, the `ExtendedRange` interface |
| `runtime/include/gekko/native_set_manager.h`, `runtime/src/gekko/native_set_manager.cpp` | `NativeSetManager`: the owners of 95 guest functions, bit-exact on the guest's own data, built on the model's arithmetic |
| `runtime/tests/setobj_contract_tests.cpp` | the oracle: every owner (and NativeObjectRange's four) against the ORIGINAL instructions in the reference interpreter, negative controls, the native parser against the original loader on all 130 retail set files, the class registry against the first-match rule |
| `CMakeLists.txt` | the two sources in `shadow_runtime_common` and in `SHADOW_LIFTED_UNCOMPILED_SOURCES` (the game image does not compile them); the test target `setobj_contract_tests` (label `reference;native-contract`) |
| `extract/liveness-roots*.txt` | regenerated: the full list gains the new sources' literals (the tests tree only); the lifted and game lists change only their header (the omitted-source names), so the game's generated code is unchanged |

## 3. What is native

### 3.1 The pure model (`setobj::`)

- **Layout files** (`parse_layout`): the little-endian "sky2" file into native records (`LayoutEntry`, `std::vector`,
  64-bit sizes). The misc words keep the loader's cursor rule (pool + (used / 4) * 4, entry k at cursor_k * 4,
  cursor += size / 4) so a native consumer sees the same misc offsets as the game. Proven equal to what the ORIGINAL
  loader 0x800CB1A4 leaves in guest memory for all 130 retail files (section 4).
- **Range arithmetic** (`spawn_limit`, `spawn_in_range`, `leave_radius`, `leave_limit`, `camera_outside`,
  `radius_plus_100`, `range_distance`, `rotation_radians`, `xz_distance_squared`): the exact single-precision operation
  sequence of 0x800CA970, 0x800C9D54 / 0x80169FC8, 0x800C9D20, 0x800CA200, 0x800CA2BC, 0x801ED970 (fsubs per component,
  three fmuls, two fadds in the original order; fmadds where the product is exact, so one rounding; the
  degrees-to-radians factor `fdivs(pi, 180)` = 0x3C8EFA35, checked). The owners use these functions, so the game and
  the native model have one definition.
- **setid.bin** (`parse_setid`, `stage_bit`, `record_has_stage`): the MSB-first rule of 0x800CA7F0 reproduced with the
  original's integer operations (srawi / addze, rotlwi, slw with a 6-bit shift), including what they do outside 0..63.
- **Class registry** (`ClassRegistry`): data driven - any number of classes, an id -> first-index hash map (the
  original's first match: EnemyEntryStart / EnemyEntryEnd share 0x258E), used bits from setid records. Built from the
  game's table or from native data; proven against a linear first-match scan (section 4).
- **Extended range** (`ExtendedRange`): see section 6.

### 3.2 The guest owners (`gekko::NativeSetManager`)

Every function of the area that has gameplay-visible behaviour (inventory: `INVENTORY.md`):

- the whole slot API (flags, misc read / write with the size check and flag 0x20000000, position, rotation, link id,
  class id, misc pointer, aux pointer, bind / release / remove / kill / respawnable, reset, leave request);
- the per-frame path: `SetManagerTask::Exec` 0x800CB794 -> `SpawnGate` 0x800CB97C (holder, stage running, pending
  resources, one or two camera eyes) -> `SpawnPass` 0x800CAC08 / `SpawnPass2P` 0x800CAA2C -> `TrySpawn` 0x800CA8D8 with
  the factory create called synchronously in slot order, the restricted (event) skip, the live count, the three
  restore rules with their exact masks and the relink after each restore;
- the leave side: `Gadget::IsFinished` 0x8015AC7C, `Gadget::Update` 0x8015AD28 (f1 kept across the gate call, as the
  original keeps it in f31), the other base Gadget slot methods, ctor and dtor, and the camera leave core 0x80169FC8;
- the link lists (`LinkList_Rebuild` 0x800CAE24 and `LinkList_Unlink` 0x800CADB0, whose tail quirk is kept: removing the
  tail leaves the head's prev pointing at the removed slot), `LinkHead`, `ForEachSaved` 0x800CA350, the link-group API
  0x801ED720 / 0x801ED7C0 / 0x801ED8B8 with its three callbacks and context objects;
- the manager-wide operations: restricted mode, global leave, commit kills, checkpoint restart, full reset, both
  all-leave copies, the holder wrappers, the link-switch table getter;
- loading: `Holder_LoadLayout` 0x800CBC54 (setid, mark used, cmn, nrm or hrd by byte 0x8057E885, ds1, preload in
  table order, the table, factory indices), `Layout_LoadFile` / `LoadLayer` (header and entry swap formats, the
  layer stamps, the misc cursor, the relink), `SetId_Load`, `SetManager_Clear`, `Holder_Unload`, the path formatters
  and swap helpers.

Calls that leave the area are made through `guest_call` with the original's return address as the link, so other
owners and hooks see what they see today: InRange 0x800CA970 (link 0x800CA914: NativeObjectRange's spawn bookkeeping
and Far World's `FarPolicy::spawn_test` key on it), the leave test 0x800C9D54 (link 0x801ED9C8 from release-near: Far
World keeps the original test for that caller by this LR), RebuildAll 0x800CAEAC (NativeLinkGroups), factory
creates / preloads / releases, aux destructors, heap free / alloc, file reads, weak_ptr reset, the task tree.

### 3.3 Contracts that differ on purpose (none observable)

| what | original | native | why it is not observable |
|---|---|---|---|
| factory lookup in AssignFactoryIndices / MarkUsed | 0x800 x up to 286 table scans, the table re-read per slot | one id -> first-index map per call | the table and the factory structs are not written by these functions except the used byte (+0x1B), which the lookup does not read (INFERRED from the instruction lists; the test's worlds keep the structs disjoint, as the game's .data does) |
| layout file / misc pool bounds | none (a file past 0x800 entries or past the pool overruns the heap block) | the owner stops the run with a named error | retail data never reaches them (area 01 6.3: the largest stage has 1,404 entries and 25,516 misc bytes); the test's domain stays inside |
| the swap-format statics r13+0x3288 / +0x3290 | the swaps read the format through these lazily set pointers | the fixed formats "ffffffiisccii" / "ccccii" (the guards and pointers are still written as the original writes them) | the only stores to them are the constants (VERIFIED: 0x800CB250..0x800CB258, 0x800CB768..0x800CB774); the test world holds those values |
| memcpy / memset / sprintf / strncmp / the byte-swap helpers 0x80043C80 / 0x80043D34 | MSL / game code | native loops writing the same bytes | same bytes at the same addresses (proven by the loader, setid and path cases) |
| camera-list eye | 0x80009548 + 0x80010244 (a shared_ptr copy and release of the element) | read directly when the list exists and holds the element; the original getters otherwise | the copy / release is net zero on the use count (VERIFIED: 0x8000D130 / 0x800093B8; the test's element has no counter, the original's net effect equal by construction) |
| stack below r1, r0, r4..r12, CTR, XER, CR, volatile FPRs, FPSCR | the original's frames and scratch | not reproduced | dead by the ABI; the same contract as the NativeObjectRange owners already in the gated image |

## 4. What is proven (setobj_contract_tests)

Results: section 8.

The test (`runtime/tests/setobj_contract_tests.cpp`, header comment for the full method):
- two machines with the same DOL (identity hash checked); the original runs the game's words; the native machine has
  `NativeSetManager` and `NativeObjectRange` installed; both have the same logging stubs for everything outside the
  area (factory create binds its slot and sometimes holds the next entry, so a create's side effect reaches later
  slots of the same pass);
- per case, fresh random worlds in the game's own state (entries bound to slots, link lists rebuilt from the entries),
  with far / near / boundary / always-in-range entries, every flag bit the code tests, one or two eyes, restricted mode,
  pending resources, a lazily created holder, unknown and duplicate class ids, odd misc sizes, missing and bad-magic
  files, retail and synthetic set files, the retail setid.bin;
- compared: the 1 MiB world arena, r13 +- 0x8000, the stage struct, the factory table, the ordered stub call log with
  arguments, r1, r2, r13, r14..r31, LR, and r3 / f1 where returned;
- input domain: section "Input domain" of the test's header;
- negative controls: 10 single-instruction patches of the ORIGINAL (TrySpawn mask, pass relink, rebuild tail update,
  release-near y, leave-core branch, stage bit, loader flags copy, IsFinished done bit, gate pending test, ForEachSaved
  link compare); each must produce mismatches in the same comparison;
- the native parser on the 130 retail set files against the original loader's guest result; the range arithmetic for
  all 256 range bytes; the stage bit for 0..63; the class registry against a linear first-match scan.

## 5. What is installed

Nothing. The game image does not compile the module (`SHADOW_LIFTED_UNCOMPILED_SOURCES`); with Far World off the
image is the base's, bit for bit (its generated code is unchanged: the lifted and game liveness lists differ only in
their header comment).

Why not installed (brief rule 4 needs the tape gate 12/12 AND "not slower"):
- **Speed (INFERRED, with measured precedent).** The per-frame owner would replace translated code that already runs
  natively with native code plus `guest_call`s at every boundary. The precedent on this exact pass: the s1/core native
  owner of 0x800CAC08 measured no gain (docs/agents/s1-core.md: "No measurable change: the owner is withdrawn"), and the
  hal-alloc task force found that fast bodies behind hooks do not pay (boundary cost). `Gadget::Update` is the exec of
  158 vtables: owning it puts two `guest_call`s on every gadget's every frame, a likely slowdown. A timing A/B was not
  run (section 7).
- **Far World's seams.** Far World W-B hooks this area today through NativeObjectRange's `FarPolicy` and a pre-hook on
  0x800CAC08 / 0x800CAA2C (WB_NOTES). Installing these owners means one owner per address: the pre-hook must move to
  `NativeSetManager::set_extended_range` (section 6) in the same change, and Far World's ON runs (rule check,
  determinism) must be re-run. That is an integration step for W-D, not this piece.
- What installation would take: `system.cpp` constructs `NativeSetManager` after `NativeObjectRange` and calls
  `install()`; the two sources leave `SHADOW_LIFTED_UNCOMPILED_SOURCES`; liveness lists regenerated; the owned
  addresses that are never entered from translated code any more go to `extract/native-owners.txt` (so the generator
  prunes their bodies); the tape gate with `-Env SHADOW_RETAIL_SHOE_JETS=1`; ABBA timing (`ab_tape.ps1`, exclusive).
  A partial install that pays is plausible only for the load path (once per stage, no per-frame boundary) and for the
  Far World pass seam; neither is a speed win to claim without the A/B.

## 6. The Far World interface (REWRITE SPEC area 01 (d), rule G of r2-02)

`setobj::ExtendedRange`, set with `NativeSetManager::set_extended_range` (unset = the original passes, bit for bit;
the test runs with it unset):

| hook | when | rule |
|---|---|---|
| `holds_extended_life(slot)` | for each LIVE slot, in slot order, inside the pass | the policy says the life began beyond the original range and has not reached orig_seen |
| `orig_seen(slot)` | at that slot's position in the pass, when `NativeSetManager::original_would_spawn` holds (enabled, not held, a class, not skipped by the restricted mode, InRange on eye 0 or eye 0 / 1) | G3: replay held registrations after the creates of slots < i and before those of slots > i (WB_NOTES' pre-pass hook reorders them against same-pass original creates: r2-02 1.3 G3) |
| `extended_pass(manager, eyes)` | once, after the original pass, never interleaved with original creates | (d) 6: render-only spawns |
| `extended_pending()` | in the spawn gate | (d) 4: pending requests issued by extended-only lives are subtracted, so a far constructor cannot freeze original spawning |
| `NativeSetManager::original_out_of_range(slot)` | any time | orig_out: the original leave test without any policy (0x800C9D54's arithmetic), for G4 resets and the rules that depend on it (0x10000 arming, release-near, the enemy fade gate) |

Spawn and leave are decoupled from orig_seen / orig_out: the policy decides existence by its render range; the
original moments are delivered to it, and every original rule keeps using the original tests (the pass's own InRange
and the 0x800C9D54 calls go through their addresses, where Far World's current `FarPolicy` still sits).

No fixed slot limit where it is not observable: the native model (`LayoutFile`, `ClassRegistry`) has none. The guest
arrays keep 0x800 slots / 0x2C entries / 0x10000 misc bytes because class code (162 classes, 180+ call sites) reads
them at fixed strides and the heap layout is gameplay-visible (INDEX finding 8); an extended range that needs more
entities than layout entries keeps them in its own native store, never in these arrays.

## 7. Open items

- Installation and timing (section 5).
- Far World W-B's pre-hook and core -> entry mapping (it walks the guest back chain for a return address inside
  0x800CA8D8..0x800CA970): with the native TrySpawn the create's LR save word is still 0x800CA950 (guest_call's frame),
  so the walk finds it (INFERRED from guest_call's frame layout; not run with Far World on).
- 0x800C9B24 / 0x800C9BE0 / 0x800C9C04 (weak-handle plumbing), the constructors / destructors / static initialiser and
  the resource manager internals are not native (INVENTORY.md gives each reason).

## 8. Results

`setobj_contract_tests` (Release, tests tree of this branch at the commit that adds this section; MSVC 19.52; run through
the machine coordinator, session ds-setobj; log `.build\ds-scratch\test_run.log`):

```
owners: 100, cases: 104
<104 cases: every one "equal">   (300-400 worlds for the slot API, 100-150 for the passes and the gate, 6-40 for
                                  the load / clear / restart paths whose original walks all 256 link lists)
native stats: passes 345, creates 79351, restores 31679, arms 4188, gates closed 138
native model: 130 retail layout files parsed equal to the original loader; arithmetic and stage bits PASS
class registry: first match and used bits PASS
control TrySpawn keeps 0x40 (mask -0x41 -> -1)               caught 16
control pass restore without relink (bl 0x800CAE24 -> nop)   caught 116
control rebuild without the head's tail update               caught 166
control release-near in 3D (y kept)                          caught 1
control leave core bge -> blt                                caught 65
control stage bit off by one                                 caught 184
control loader keeps the disc flags word                     caught 20
control IsFinished without the done bit                      caught 52
control gate passes with one resource pending                caught 77
control ForEachSaved ignores the link (cmplw -> cmplw r0,r0) caught 90
PASS setobj contract: 100 owners, 22430 calls compared, 10 of 10 negative controls caught
```

The first two runs failed on the test's own world, not on the owners: the swap-format statics held random values while
their guards said "set" (outside the game's states; fixed in the world), and the load path's name buffers were on a
different stack address than the original's frame (the file-system getter receives their address: the owner now
builds the original's 0xA0-byte frame and puts the buffers at r1 + 8 / 0x28 / 0x48 / 0x68). The release-near control
is caught rarely (1 of 300): its effect needs an entry inside the XZ radius but outside it in 3D, kept by the leave
test, not live, and with a flag the release changes.

## 9. Findings for the RE record

- `LinkList_Unlink` 0x800CADB0: removing the TAIL of a list does not update the head's prev (the tail pointer), which
  keeps pointing at the removed slot until the next rebuild; a later append through `LinkList_Rebuild` rebuilds the
  whole list, so the game never appends through the stale tail (INFERRED: no other appender found in this unit). Kept.
- `Factories_MarkUsed` 0x800CA7F0 compares the record's whole 32-bit class word with the factory's halfword id: a
  record id above 0xFFFF matches nothing (area 01 says "u16 id").
- `SetId_Load` 0x800CB044 does not check the file read's result: a missing setid.bin makes it read through address 0
  (a latent original bug, like 06's whole-file reader; kept, retail always has the file).
- `cb_ReleaseNear` 0x801ED970 skips an entry only when `d2 > r2`: a NaN distance is treated as inside.
- `OutsideAllCameras` 0x80169FC8 compares the single-precision distance with f1 as a double: a caller passing a value
  that is not a single gets the double comparison (the owner keeps it).
- The two swap formats are read through lazily set statics (r13+0x3288 / +0x3290) whose only values are constants.
- `Gadget::Update` passes its f1 (frame time) to the class update after the gate call, through f31.
