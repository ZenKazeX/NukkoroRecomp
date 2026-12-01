# Far World activation: inert far lives (branch `rewrite/ds-activation`)

Brief: `H:\ShadowTheHedgehogDiskGC_Extract\distance-streaming-re\REDESIGN_BRIEF.md` (piece "activation"), with the
round-3 record `r3-02` (R-INIT), `r3-04` (collider registration), `r3-05` (lifecycle E1-E5), `r3-03`, `r3-01` 7-8.
Base: ds-integration 90aaeea (step 14). Markers: **VERIFIED** (code / data cited or measured in the cited run),
**INFERRED** (reasoning given). Scratch: `<worktree>\.build\rd-scratch\`.

## 1. The five layers and the rule each follows

| Layer | Owner | Rule |
|---|---|---|
| Rendering visibility | far lives (this piece) for objects; `world_cache` / `backdrop_class` / `far_render` / `far_edge` for land (piece region-vis) | A far-class entry is drawn from the far range (8x its authored range) by a real object of its class; land per region-vis V1-V4 |
| Entity initialisation | the original game | The object the game plays with is built by the original TrySpawn at `orig_seen`, in slot order inside the layout pass, from the state current then (R-INIT 0-9 hold by construction) |
| Spatial placement | the original game | Pose = entry pose composed with class state, rebuilt every update (r3-03 1); a far life is placed by its own constructor from its entry (every far-class constructor ends with its ApplyMatrix: ART GADGET 0x800E4AD8, ART WORK 0x800E5F00, STICK 0x801223F0, SAVEPOINT 0x80117D18, JUMP_BOARD 0x8010EAD4, VERIFIED in the decompiles) |
| Collision activation | the original game | Colliders exist exactly from the original constructor to the original destructor (r3-04 2). A far life registers none: no CharaColli list, target list or panel map ever holds a far object |
| Gameplay activation | the original game | Update, gate, callbacks, sounds, switch / flag / aux / misc / counter writes only inside the original life. A far life never runs an update |

Far World changes nothing of the original game's objects. It adds, beside them, **far lives**.

## 2. A far life

A far life is a real guest object of a far class, built by the class's own factory create and constructor from its
own layout entry (no substitute, no duplicate: at any moment an entry has either its original object, or its far
life, or nothing). It differs from an original object only in where it lives and what it may touch:

- **Memory: the far arena** (`far_world/far_arena.*`). A guest-addressable region at 0xA0000000 (128 MiB reserved,
  committed on demand), outside the game's heap. Its first 256 KiB are the far lives' private stack. Every
  allocation made while a far life's constructor or destructor runs comes from the arena: MSL malloc (operator new,
  hook on 0x803A3E14 / 0x803A3DA4) and the OS heap (`os_heap::serve_alloc_from_heap` / `serve_free_to_heap`, which
  also serve RenderWare's RwMalloc / RwFree natively). A pointer inside the arena is freed there by whoever frees it.
- **No task tree:** Gadget::Gadget (native) links the task under no parent; Task::Task (0x8004F014) under a live
  parent is made parentless and remembered (an "orphan", destroyed with the life). The scheduler never reaches a far
  object: no gate, no update, no callback, no first-update one-shot, no clock.
- **No slot binding:** Gadget::Gadget sets +0x28 = slot (so the constructor reads its entry) but does not bind the
  slot; Gadget::~Gadget of an arena object releases nothing. The entry's flags stay the original's (no live bit).
- **No collider:** CharaColli registration 0x800C4F74 is not made; removal 0x800C4AC4 of an arena collider is not made
  (it was never registered, and the removal would also erase other colliders' expired entries early).
- **No layout-state write:** inside a far life the native layout manager serves the entry / misc / aux / kill / leave
  writers (Slot_FlagsSet / FlagsClear / WriteMisc / SetAux / Remove* / Kill / SetDataError / MarkKilled /
  DeleteAux / GlobalLeave* / CommitKills / Bind / Release) without writing; Slot_ReadMisc copies without its
  data-error flag writes. SAVEPOINT's constructor write of 0x200 (0x80117DB8 -> 0x800CA298) is therefore made only by
  the original SAVEPOINT at `orig_seen`.
- **No sound:** a PlaySimple / PlayFlags / Play3D inside a far life is not made (native SE manager).
- **No fade:** the holder fade-in 0x80160004 is not run inside a far life (the holder stays opaque; the fade would
  need the holder tick, which only the update runs).
- **Pools of its own:** the game's fixed-block list-node pools (singletons 0x80571D30, 0x18-byte nodes, getter
  0x8005AA44; 0x80571D9C, 0x24-byte nodes, getter 0x800264A8) hand out the nodes of every pooled std::list, a far
  life's holder lists included. Measured (audit, `rec-play1`): without a pool of its own every far constructor took
  game pool nodes (0x80571D34 / 0x80571DA0 advanced), shifting every later original list node. Each far life run
  therefore swaps the 16-byte pool state with a far pool built in the far arena by the pool's own constructor
  (0x80050AD4 / 0x80027284).
- **No shared-registry entry:** the UV-animation registry (map at 0x80580B08, getter 0x8010A840) gets a node on a
  model's first registration (0x801EB970) and loses it on the last release (0x801EB860). Measured: far lives inserted
  nodes (count 3 -> 4, arena node pointers in the map header), so an original's later registration would allocate
  none. Inside a far life both calls are not made (the far model's UV animation is then the shared material's).
- **Its frames synced inside it:** the constructor places the model (RwFrameTransform), which puts the root frame on
  RenderWare's dirty-frame list (engine instance [0x805F265C] + 0xBC). Measured: the game's per-frame sync (0x8048C3A4)
  then tied the far atomics to the layer world's sectors (0x804620B4 -> 0x80461EC4) with ties from the game's heap -
  24-byte allocations outside the far life that shifted every later original allocation. The far frames are synced
  at the end of the far life's construction by the game's per-hierarchy sync 0x8048C258 (ties from the far arena) and
  taken off the list.
- **CPU and globals as before:** every register (GPRs, FPRs, CR, XER, CTR, LR, FPSCR, MSR, GQRs) is restored after a
  far-life run; MSR[EE] is off inside it (no interrupt is taken there); the MT19937 state (0x805E1894, 2,504 bytes)
  and the task counter 0x805EF278 (Task::Task ++ / ~Task --, no other reader) are put back.

Lifecycle (`far_world/entity_range.cpp`):

| Moment | What happens |
|---|---|
| After each layout pass (`extended_pass`) | For every far-class slot of the layout: a far life begins when the entry is enabled, not live, not held, not in data error, not skipped by an event's restriction or the global leave (non-ds1), the original would not spawn it in this pass, and an eye is within the far range; it ends when that no longer holds (eye beyond far range x 1.1 + 50) |
| `orig_seen`: TrySpawn's InRange admits the entry (`NativeObjectRange::FarPolicy::spawn_admitted`) | The far life is destroyed (children first, deleting destructors), then the factory builds the original object - exactly the call it makes without Far World |
| `orig_out`: the original object's Gadget::~Gadget released the slot (`far_life_hook::slot_released`) | The far life is built at once (when the entry may live far and it was not a leave request), so no frame lacks the entity |
| AllLeave, restart, full reset, unload (native layout manager), Scene reset 0x801EB624 | Every far life ends first, while its resources exist; none begins before the next pass |

Per-class re-check (the rules of the brief):

| Class | Result |
|---|---|
| ART WORK, ART WORK ZONE | complies: constructor = entry, misc, model + collider, ApplyMatrix |
| ART GADGET, ART GADGET ZONE | complies, **except entries with a link id**: their model follows a link switch in every update (0x800E5280 -> 0x80162B74 / 0x80162B00), which an inert object cannot follow - those entries keep the original rule (5 retail entries, r3-02 3.2) |
| STICK, JUMP_BOARD, DASHPANEL | comply |
| SAVEPOINT | complies: its 0x200 write is suppressed in the far life and made by the original at `orig_seen`; its "passed" look (first update, 0x400000) appears from `orig_seen` on |

## 3. What was removed

| Removed | Why it is dead |
|---|---|
| `far_world/rng_isolation.*` (B10, B11: keyed random streams, effect owner rule, effect-update wrappers, Gadget exec hook) | A far life runs no update, creates no effect and draws nothing it keeps (the generator is restored after every far-life run); every draw left is the original's |
| The sound hold B13 (`sound_held`, `beyond_original`, `se_manager::far_request_filter`) | A far life never registers an emitter (that is its first update) and is never kept past the original's release; only a request inside a far-life run could exist, and the SE manager refuses that one directly |
| The far leave B2 (`leave_test`, `NativeObjectRange::FarPolicy::leave_test`) | The original object leaves by the original test; a far life is not a slot object |
| `orig_seen` book-keeping in the native pass (`ExtendedRange::holds_extended_life` / `orig_seen` / `extended_pending`) | No slot is ever live by the far range |
| The holder fade start at alpha 1 for far spawns (B6) | The original object fades in as in the original; the far life has no fade |
| The 256 MiB heap for Far World (B8) | Far lives live in the far arena: the game's heap is the console's, as off |
| `far_world_enemy_rule_tests`, `far_world_sound_tests` | Replaced by `far_world_activation_tests` (classification checks kept) |

Results: section 5 (filled from the runs).
