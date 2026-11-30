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
| `runtime/include/gekko/native_set_manager.h`, `runtime/src/gekko/native_set_manager.cpp` | `NativeSetManager`: 100 owners of guest functions, bit-exact on the guest's own data and stack; 90 are installed in the game |
| `runtime/include/gekko/native_guest_call.h`, `runtime/src/gekko/native_guest_call.cpp` | `guest_call_in_frame`: guest_call without its extra frame, for owners that build the original's frame themselves |
| `runtime/include/gekko/native_object_range.h` | `serve_in_range` / `serve_out_of_range` / `observed()`: NativeObjectRange's handlers callable from the native pass |
| `runtime/src/gekko/system.cpp`, `runtime/include/gekko/system.h` | `NativeSetManager` made after NativeObjectRange, installed after s1_core (it replaces the s1/core scan hook on 0x800CAC08), handed to Far World |
| `runtime/src/far_world/entity_range.cpp`, `runtime/include/far_world/entity_range.h` | Far World's orig_seen through `setobj::ExtendedRange` instead of the pre-hooks on 0x800CAC08 / 0x800CAA2C |
| `runtime/tests/setobj_contract_tests.cpp` | the oracle: every owner against the ORIGINAL instructions in the reference interpreter (memory, stack, call-site registers), negative controls, the native parser against the original loader on all 130 retail set files, the class registry |
| `extract/native-owners.txt` | the 90 installed owners (their bodies are not generated any more) |
| `extract/liveness-roots*.txt` | regenerated (every guest_call return address is a `value-only` constant) |
| `CMakeLists.txt` | the two sources in `shadow_runtime_common`; the test target `setobj_contract_tests` |

## 3. What is native

### 3.1 The pure model (`setobj::`)

- **Layout files** (`parse_layout`): the little-endian "sky2" file into native records (`LayoutEntry`, `std::vector`,
  64-bit sizes). The misc words keep the loader's cursor rule (pool + (used / 4) * 4, entry k at cursor_k * 4,
  cursor += size / 4), so a native consumer sees the same misc offsets as the game. Proven equal to what the ORIGINAL
  loader 0x800CB1A4 leaves in guest memory for all 130 retail files (section 4).
- **Range arithmetic** (`spawn_limit`, `spawn_in_range`, `leave_radius`, `leave_limit`, `camera_outside`,
  `radius_plus_100`, `range_distance`, `rotation_radians`, `xz_distance_squared`): the exact single-precision operation
  sequence of 0x800CA970, 0x800C9D54 / 0x80169FC8, 0x800C9D20, 0x800CA200, 0x800CA2BC and 0x801ED970. The owners use
  these functions, so the game and the native model share one definition.
- **setid.bin** (`parse_setid`, `stage_bit`, `record_has_stage`): the MSB-first rule of 0x800CA7F0 with the original's
  integer operations, including what they do outside 0..63.
- **Class registry** (`ClassRegistry`): data driven. Any number of classes, an id -> first-index hash map (the
  original's first match), used bits from the setid records. The installed owners of AssignFactoryIndices /
  Factories_MarkUsed build the same first-match map from the game's table.
- **Extended range** (`ExtendedRange`): section 6.

### 3.2 The guest owners (`gekko::NativeSetManager`)

**Installed in the game (90):**
- the slot API: flags, misc read / write with the size check, position, rotation, link id, class id, misc pointer,
  aux pointer, bind / release / remove / kill / respawnable, reset;
- the per-frame path: `SetManagerTask::Exec` 0x800CB794 -> `SpawnGate` 0x800CB97C (holder, stage running, pending
  resources, camera eyes) -> `SpawnPass` 0x800CAC08 / `SpawnPass2P` 0x800CAA2C -> `TrySpawn` 0x800CA8D8. Factory
  creates are synchronous and in slot order; the restricted skip, the live count, the three restore rules and the
  relink are the original's;
- the link lists, `LinkHead`, `ForEachSaved`, and the link-group API with its callbacks and contexts;
- restart, full reset, both all-leave copies, commit kills, restricted mode, global leave, and their holder wrappers;
- the load path's parts (mark used, preload, factory indices, the path formatters, the swap helpers) and the unload
  path (release, clear, setid free);
- the Gadget constructor, destructor, Kill, Remove, RemoveRespawnable and SetDataError;
- the camera leave core 0x80169FC8.

**Kept as game code (10 owners; each exists and is proven, none is installed):**
- `Gadget::Update` 0x8015AD28: the exec of 158 vtables (the coordinator's instruction).
- The per-object leave gate: `Gadget::IsFinished`, `IsOutOfRange`, `LeaveRequested`, `Slot_LeaveRequested`,
  `LinkSwitchTable_Get`. They run about 1.1 M times per Westopolis tape, a few loads each, and owning them cost more
  than their translated bodies (measured, section 8).
- The file-reading load functions: `Holder_LoadLayout`, `Layout_LoadFile`, `Layout_LoadLayer`, `SetId_Load`. The
  whole-file reader 0x800450C4 yields the guest thread whenever another thread of its priority is ready (NativeOne
  declines then), and a native owner's guest call cannot cross a yield. Everything they call in this area is owned.

**The stack is observable, so every owner reproduces it.**
- fn_8006BEF0 copies uninitialised stack bytes into heap records (docs/MEMORY_ALLOCATORS.md).
- The first installed build failed the gate's two state checks for exactly that reason. In it, every owner called
  through `guest_call` with its own frame. The differing heap words were stack addresses 0x8060C3xx shifted by 8, and
  stack-held values such as 0x8052C1A0.
- Since then, every non-leaf owner builds the original's frame: the back chain, the LR slot, the stmw / stw / stfd
  saves, and the stack temporaries (the release-near difference vector, the leave core's eye - pos vectors).
- It makes its calls from that frame, with the original's non-volatile registers and return sites
  (`guest_call_in_frame`).
- The contract test compares the stack and the call-site registers of every stub call.

**Calls to NativeObjectRange** (InRange 0x800CA970, the leave test 0x800C9D54):
- They go to its handlers directly, with the original's return address in LR, as the game's thunk would. Its spawn
  bookkeeping and Far World's `FarPolicy` key on that address.
- When nothing observes the range tests (no listener, no far policy: Far World off), the pass decides inline, with
  the same arithmetic, the TrySpawn calls that cannot spawn. It writes their frame words once, for the last such call.
- This is the method of the s1/core scan, which this pass replaces.

### 3.3 Contracts that differ on purpose (none observable)

| what | original | native | why it is not observable |
|---|---|---|---|
| factory lookup in AssignFactoryIndices / MarkUsed | 0x800 x up to 286 table scans | one id -> first-index map per call | the functions write only slot +0x10 / factory +0x1B, which the lookup does not read |
| layout file / misc pool bounds | none (an overrun of the heap block) | the owner stops with a named error | retail data never reaches them (area 01 6.3) |
| the swap-format statics r13+0x3288 / +0x3290 | read through the lazily set pointers | the fixed formats (pointers and guards written as the original writes them) | their only stores are the constants (0x800CB250..0x800CB258, 0x800CB768..0x800CB774) |
| memcpy / the byte-swap helpers 0x80043C80 / 0x80043D34 | leaves | native loops writing the same bytes | leaves leave no stack; same bytes at the same addresses |
| non-spawning TrySpawn calls (Far World off) | each writes its 0x20 frame and calls InRange | decided inline; the last one's five frame words written once | every call writes the same five words; InRange's owner writes none; the next guest call that could see them is a create, which runs the full TrySpawn |
| the pass's live count / mode bit | stored / re-read per slot | kept in host registers, stored before every call and at the end | +8 is write-only (r2-02 2.2); the mode bit can change only inside a call |
| r0, r4..r12, CTR, XER, CR, volatile FPRs, FPSCR | the original's scratch | not reproduced | dead by the ABI; never stored by a callee's prologue |

## 4. What is proven (setobj_contract_tests)

Results: section 8. Method (`runtime/tests/setobj_contract_tests.cpp`, header comment):
- **Machines.** Two machines load the same DOL (its identity hash is checked), with NativeObjectRange on both, as in
  the game. One runs the original words, the other has every NativeSetManager owner. Both get the same logging stubs
  for everything outside the area (a factory create binds its slot, and sometimes holds the next entry).
- **Worlds.** Each case gets fresh random worlds in the game's own state. They cover:
  - far, near, boundary and always-in-range entries, and every flag bit the code tests;
  - one or two eyes, restricted mode, pending resources, a lazily created holder;
  - unknown and duplicate class ids, odd misc sizes;
  - missing and bad-magic files, retail and synthetic set files, the retail setid.bin.
- **Compared:**
  - the 1 MiB world arena, r13 +- 0x8000, the stage struct and the factory table;
  - the ordered stub call log, with arguments;
  - r1, r2, r13, r14..r31, LR, and r3 / f1 where the function returns one;
  - for the installed owners: the 0x3000 bytes of stack below r1 (seeded identically), and r1 / LR / r26..r31 at
    every stub call.
- **Negative controls:** 11 single-instruction patches of the original; one of them is visible only in the stack.
- **The native model:** the parser on the 130 retail set files against the original loader, the range arithmetic
  for all 256 range bytes, the stage bit, and the class registry against a linear first-match scan.

## 5. What is installed

90 owners (section 3.2), in every build.
- `System` installs them, and `extract/native-owners.txt` lists them, so their bodies are no longer generated.
- Acceptance (section 8):
  - tape gate 12/12 with `SHADOW_RETAIL_SHOE_JETS=1`;
  - ABBA timing against the base image inside the run-to-run spread on both tapes, with B's game-thread CPU lower in
    7 of 7 (Westopolis) and 5 of 7 (Final Haunt) rounds;
  - Far World ON deterministic, and equal to W-B's recorded ON states.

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

- The four file-reading load functions stay game code until the whole-file reader has a native, yield-free path for
  owners (NativeOne's sync read declines while another thread of the same priority is ready).
- The per-object leave gate stays game code. Owning it pays only if the generator can call such owners without the
  dispatch (an inline owner form), which is outside this piece.
- 0x800C9B24 / 0x800C9BE0 / 0x800C9C04 (weak-handle plumbing), the constructors / destructors / static initialiser and
  the resource manager internals are not native (INVENTORY.md gives each reason).
- Far World's W-B rule check (`tools/far_world/rule_check.py`) was not re-run on the new ON traces. The ON states equal
  W-B's recorded ones (section 8), so the activations happen in the same passes.

## 8. Results

All heavy runs went through the machine coordinator, session ds-setobj. Logs and run folders are under
`H:\NukkoroGit-ds-setobj\.build\` (ds-scratch, gate, ab, runs).

### 8.1 Contract test (`setobj_contract_tests`, tests tree, MSVC 19.52)

```
retail set files: 130 (setid.bin 3632 bytes)
owners: 100, cases: 100            every case "equal" (memory, call log, registers, and for installed owners the
                                   stack and the call-site r1 / LR / r26..r31)
native model: 130 retail layout files parsed equal to the original loader; arithmetic and stage bits PASS
class registry: first match and used bits PASS
11 negative controls, every one caught (the stack-only control: 234 of 300 worlds)
PASS setobj contract: 100 owners, 21330 calls compared, 11 of 11 negative controls caught
```

### 8.2 Installation, step by step (release preset, MSVC 19.52; base = `rewrite/far-world` 7fe994a, the
`NukkoroGit-far` exeI1 image)

| image | change | gate (12 checks) | Westopolis game-thread CPU / cycles vs base (ABBA x5..7) | Final Haunt |
|---|---|---|---|---|
| S1 | all owners via `guest_call` (an extra frame per call) | 10/12: both state hashes differ (heap words = stack residue, section 3.2) | not timed | - |
| S2 | the original frames, calls from them | **12/12** | +4.13 % / +3.51 % (outside the spread) | +2.87 % / +2.50 % |
| S3 | NativeObjectRange's handlers called directly (19 M guest calls fewer) | - | +1.40 % / +1.29 % | - |
| S4 | frames restore only the saved registers; non-spawning TrySpawn inline, its frame words once | - | +1.09 % / +0.99 % (inside, B lower 1/5) | - |
| S5 | the pass keeps live count / mode / r29..r31 in host registers between calls | - | +0.16 % / +0.58 % (inside, B lower 0-1/5) | - |
| **S6** | the per-object leave gate (5 functions) back to game code | **12/12** | **-0.85 % / +0.20 %** (inside; B lower 7/7 / 5/7) | **-0.82 % / -0.00 %** (inside; 5/7 / 4/7) |

The base already had the s1/core quiet-frame scan on 0x800CAC08 (native, served 18,405 of 18,920 passes; the
"-1.5 %" owner). The comparison is therefore against a natively served pass, not against translated code.

S6 gate (`.build\gate\s6\result.json`): Westopolis state 6d9d956eec70, audio c64ee7883f980f73, behaviour
1c58e3df08dd plus behaviour_diff --exact PASS, 10 screenshots 5ff173d70e8e; Final Haunt state 46e94ea3142c, audio
fa2abc800651039e. Every A/B run of S2..S6 also ended with the reference state hash of its tape.

### 8.3 Far World ON (S6, `--far-world`, two identical runs per tape, traces on)

| tape | run a | run b | traces | W-B's recorded ON state |
|---|---|---|---|---|
| Westopolis | 81e84c534c31 | 81e84c534c31 | byte-identical (md5 8fe54928) | 81e84c534c31 |
| Final Haunt | 7ff58c2bb33f | 7ff58c2bb33f | byte-identical (md5 c4978410) | 7ff58c2bb33f |

Westopolis counters: 530 far spawns, 272 near spawns, 201 reached orig_seen, registry held 16 / made 14, lock-on held
16 / made 14, gated events before orig_seen 0, held-id lookups 0. Final Haunt: 982 far spawns, 93 orig_seen, 62
ungrounded leaves, gated events 0. These are W-B's numbers: orig_seen reported in slot order by the native pass gives
the same state as W-B's pre-pass hook on these tapes.

Earlier failures of the contract test were in the test's own world, not in the owners: the swap-format statics held
random values while their guards said "set" (fixed in the world), and the load path's name buffers sat on another
stack address than the original's frame (the file-system getter receives their address). A stfs of a non-single f1
truncates (it does not round); the release-near owner now does the same.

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
- The stack below r1 is gameplay-visible state for this area too: an owner that left other dead-stack bytes changed
  heap words (stack addresses and stack-held values copied into records) and the gate's state hashes.
- `Gadget::Update` passes its f1 (frame time) to the class update after the gate call, through f31.
