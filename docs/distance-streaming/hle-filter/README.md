# HLE filter: shared slots back below the baseline (ds-fix-hle, 2026-11-30)

Branch `rewrite/ds-fix-hle`, from `rewrite/ds-integration` 2524fdb (image md5 426a8657).

## 1. The filter and what a shared slot costs

Every generated function entry asks `Cpu::hle_clear(A)` (cpu.h) whether a hook is installed at its address `A`:

1. `index = hle_slot_of(A) = (A * kHleSlotMul) >> (32 - kHleSlotBits)`. `A` is a literal at every generated
   entry, so the index is a compile-time constant there.
2. One bit of `hle_occupied_`. A clear bit means "no hook here": the body runs. This is the usual case.
3. A set bit loads `hle_slots_[index]`. It holds the one hooked address of that slot, or `kHleSlotAll` (3) when two
   or more hooks map to it (`rebuild_hle_slots`, cpu.cpp, on every install).
   - The slot names `A`: the inline arm (`hle_entry_slow` / `serve_native_owner`) calls the handler through
     `hle_slot_ptr_[index]`.
   - The slot names another address: the body runs (one extra load).
   - The slot is `kHleSlotAll` (**shared**): every call whose address hashes there, hooked or not, takes the
     out-of-line `try_hle_slow`, then `find_hle`'s scan of that slot's list (`hle_slot_entry_` / `hle_shared_`).

So a shared slot costs every function that hashes into it a function call and a short scan per call, hooked or not.
The game prints the count at exit: `HLE filter: N of M hooked slots shared: <pairs>`.

## 2. The colliding pairs in 426a8657

Before this change: 13 bits (8192 slots), `kHleSlotMul = 1214178991`.

| Run | Hooks | Shared slots |
|---|---|---|
| ds-asyncio (baseline) | 836 | 22 |
| 426a8657, Westopolis / Final Haunt | 1094 | 42 |
| 426a8657, `--far-world` | 1112 | 45 |

The 42 shared slots of the default run, from `ab/int6-x10/r1-B/stdout.log`:

```
8039A55C 8049C850 | 80380138 8038A2BC | 800C31EC 80412978 | 800CA238 803CCC5C | 800122A0 8037D4E8 |
803CF408 804679F0 | 8004506C 80421774 | 800CA480 8038A2C0 803CB9BC | 80043FF0 800BF634 | 800C9A78 803CC49C |
800CA350 80493C38 | 80178740 803716BC | 80396E54 8047C1A4 | 800CA10C 80494EDC | 802BE860 80390D90 |
801784FC 80378C2C | 801E2A28 80384AB8 | 80178610 80466D2C | 803C5454 804121BC | 8039822C 80413870 |
80046A60 80394D04 | 80178670 8047B094 | 80049BB8 8037221C | 80178690 80498058 | 80052D7C 80497CA8 |
801D56A0 801E84C0 | 80178B00 80425B20 | 8039A49C 80491124 | 803721A8 8041342C | 80416EF4 8049C6BC |
80378D10 80465814 | 800C51C8 8041346C | 8037B294 8047C0A0 | 801D7F80 8047AE1C | 803821EC 80424958 |
8006D83C 801787CC | 800CA640 801FB210 | 800CB97C 801D690C | 803CAAA4 8049A604 | 800CA0E0 8035A15C |
800521EC 803849D4 | 800CB794 80395758
```

`--far-world` adds `801A2F60 8037DA50 | 800CA8D8 8040FEE0 | 801A2D24 8037ECFC`.

The hooked calls that went through the shared path: 7.0 M of 102.5 M hook hits in the Westopolis run (SHADOW_HLE_DUMP).

The four io-callers / landstream pairs named in the brief are in this list. The other new ones come from:
- the DVD SDK refusing owners `800C9A78..800CBC08`;
- stageload's return-site continuations `80178xxx`;
- setobj.

## 3. The fix

Two changes, both in `cpu.h` / `cpu.cpp`:

1. **Slot function.** `kHleSlotBits` 13 → **14** (16384 slots), `kHleSlotMul` 1214178991 → **85103295**.
2. **Side tables packed** so the Cpu does not grow (see "Cost" below).

The slot function is still a constexpr multiply-and-shift:
- each generated entry still compiles to a constant index;
- the run-time paths (dispatcher, `try_hle`) pay the same two instructions.

Unchanged:
- the filter tests (`hle_clear`, `hle_vacant`, `hle_named`);
- `try_hle_slow`, apart from where it reads the entry;
- every piece's owner set and every installed hook.

### Why not a run-time perfect hash

A perfect hash built at install time would need a run-time parameter (a displacement table or a seed), and that is a
load on every generated entry. Today the index is a compile-time constant. Collision-free placement has the same
problem.

### Why not 13 bits with a better constant

`hle_slot_search.cpp` (this folder) tried 10^9 odd multipliers on the 1112-hook union. The best 13-bit constant
still has 28 shared slots (56 hooks), above the baseline's 22.

At 14 bits the best of the same 10^9 candidates gives:

| Hook set | Hooks | Shared slots before | Shared slots after |
|---|---|---|---|
| Westopolis, Final Haunt | 1094 | 42 | **6** |
| `--far-world` | 1112 | 45 | **7** |

The new collisions (union):

```
80043E10 8047C43C | 800CAE24 801A2F60 | 800CBAB8 8049AC88 | 80178408 80461BF4 |
8019F1D4 8037FE68 | 8038C384 80494EDC | 803CB85C 804960F0
```

`801A2F60` is a Far World ON hook, so with Far World OFF there are 6 pairs. Hook hits in shared slots, Westopolis: 7.0 M
→ 0.41 M (mostly `80461BF4`).

### How the constant was chosen

The search is deterministic:
- a fixed splitmix64 sequence of candidates;
- ranking by fewest hooks in shared slots, then fewest shared slots, then fewest hook hits, then the smaller
  multiplier;
- the result is the same for any thread count.

Ranking by shared slots alone is wrong: `0x3FFFFFFF` "wins" with 10 shared slots because it puts all 1112 hooks
into ten slots.

Reproduce:

```
cl /O2 /EHsc /std:c++20 hle_slot_search.cpp
hle_slot_search 14 1000000000 8 west.txt westfar.txt fh.txt fhfar.txt
```

The lists are `HLEDUMP` lines of runs with `SHADOW_HLE_DUMP=1`. About 18 minutes on 8 threads for both widths.

### Cost of the larger table

- **Bitmap and slot table.** These are what every call reads, and they stay `Cpu` members:
  - the occupancy bitmap grows from 1 KiB to 2 KiB, still L1-resident;
  - `hle_slots_` grows from 32 to 64 KiB.
- **Side tables packed, still members.** A hooked call reads, after the slot test, the entry of the hook its slot
  names.
  - Before, that was `hle_slot_ptr_[slot]` (8 bytes per slot), plus `hle_slot_entry_[slot]` (4 bytes) for a shared
    slot's list. At 16384 slots that is 192 KiB and a 270 KiB Cpu.
  - Now:
    - `hle_slot_entry_` is a **u16** per slot (32 KiB). For a single-hook slot it holds the hook's `hle_` index; for
      a shared slot it holds the index of its group in `hle_shared_groups_`.
    - `hle_dense_[index]` holds the entry pointers of the first 2048 hooks, packed in hook order (16 KiB).
  - A hook past 2048 makes its slot `kHleSlotAll`: the exact path, which costs speed but never correctness. Today
    there are 1112 hooks.
  - `sizeof(Cpu)`: 141,104 bytes before, **125,768** after.
- **Fewer bits are set.** An unhooked address now finds an occupied slot 6.5 % of the time instead of 12.3 %, so
  the extra slot load is needed half as often.

#### What was tried first

Commit `dd4a240` (exe c2752bc9) used the 16384-slot function too, with different side tables.

1. **Side tables as members:** the Cpu grew to 270 KiB. In the first build this overflowed the 1 MiB stack of
   five test programs that build a Cpu as a local (SEGFAULT): gekko_core_tests, io_callers_tests,
   native_rtgcnfs_tests, native_file_api_reference_tests and setobj_contract_tests.
2. **Side tables on the heap** (`std::vector`): every hooked call then loads a base pointer first.
   - Two Westopolis x10 A/Bs against 426a8657: +0.79 % and +0.75 % game-thread cycles, B lower in 2/10 rounds
     each time.
   - Final Haunt x5: +0.61 %, B lower in 1/5.
   - All of these are "inside the spread", but they all lean slower, so this layout was rejected.

The packed in-Cpu layout (`a3be623`, exe df420e75) removed the lean; see section 4.

### Test change

The shared-slot cases in `gekko_core_tests` (`test_try_hle_filter_is_exact_for_any_hook_count`,
`test_hle_invoker_kinds_hits_and_chaining`) used `0x80100000 / 0x80101000 / 0x80102000` as "one slot". They had not
shared a slot since the 8192-slot multiplier, so that part no longer tested a shared slot.

- They now use `0x80100000 / 0x8010D8A8 / 0x8011B150`, which do share a slot.
- A `static_assert` on `Cpu::hle_slot_of` keeps them honest if the slot function changes again.

No expectation changed.

Test literals root guest code, so `extract/liveness-roots.txt` and `liveness-roots-lifted.txt` were regenerated with
`liveness_roots.py` (−0x80101000, −0x80102000, +0x8010D8A8, +0x8011B150). The game image's
`liveness-roots-game.txt` leaves out `runtime/tests/`. It is unchanged and still passes its check, so the generated
game code is the same.

## 4. Proof

Final image: `a3be623`, exe md5 **df420e75** (`.build\fix2`). The baseline is 426a8657 (`ds-int\.build\step6`).

| Check | Result |
|---|---|
| ctest (filter and every ds piece: gekko_core, os_font_contract, io_callers, cri_io, native_cri_*, landstream_*, native_file_api(_reference), ds_asyncio, native_rtgcnfs, native_liveness_roots(_lifted/_game), fog_contract, game_errata, landdisp, stageload_native, nio, setobj_contract) | 22/22 |
| Gate, `SHADOW_RETAIL_SHOE_JETS=1`, three runs (fix2a/b/c) | PASS 12/12 each, the same hashes as 426a8657 |
| Far World ON Westopolis | state 81e84c534c31; 10 shots byte-identical to `png-int6` / `png-farref` |
| Far World ON Final Haunt | state 7ff58c2bb33f |
| "HLE filter" line, Westopolis | 42 of 1051 → **6 of 1088** hooked slots shared |
| A/B Westopolis x10 | CPU −0.11 %, cycles +0.05 %, B lower in 6/10 |
| A/B Final Haunt x5 | CPU −0.60 %, cycles +0.45 %, B lower in 2/5 |
| A/B Final Haunt x10 | CPU +0.30 %, cycles +0.25 %, B lower in 3/10 (CPU), 4/10 (cycles) |

- **A/B verdicts.** Every A/B is "inside the run-to-run spread", and the deterministic counters are equal in every
  run of both arms: state, ticks, owner hits, native entries and audio. Final Haunt keeps a small lean (+0.25 %
  cycles over 10 rounds) that this branch neither explains nor removes.
- **Micro-benchmark.** `hle_filter_bench.cpp` replays the filter's statements over the real hook set (one core,
  ns per call, three repetitions; read it as a model, not the game).

  | Class | Before | After |
  |---|---|---|
  | hooked, own slot | ≈1.5–1.65 | ≈1.5–1.6 (dense layout); the heap layout was ≈1.8 |
  | hooked, shared slot | ≈3.6–4.3 | ≈3.1–3.6 |
  | unhooked, empty slot | ≈1.40 | ≈1.40 |
  | unhooked, occupied slot | ≈1.39 | ≈1.34 |
  | unhooked, shared slot | ≈2.6 | ≈2.3 |

  - A game-like stream (half hooked calls drawn by real hits, half unhooked words): about 2.3–2.5 ns/call before,
    1.8 after.
  - The model's gain is mostly the 7.0 M → 0.41 M hooked calls (Westopolis) and the 0.51 % → 0.04 % of code words
    that took the shared path.
  - Caveat: the bench command used `start /b`, so the benchmark could outlive its 5-second coordinator reservation
    and overlap other jobs. Read its numbers as rough; the A/Bs are the evidence.

### The one-pixel screenshot difference (first gate of c2752bc9)

The first gate of the heap-layout exe c2752bc9 (`gate\fix1`) failed one check: Westopolis screenshots md5
b87df6a6091b.

- **Where.** Only `f-7000.png` differs, by one pixel. Pixel (487, 144), in the tree's leaves, is RGBA
  (25, 58, **7**, 255) against the reference (25, 58, **8**, 255). The shot is kept as
  `.build\fix-scratch\keep\fix1-f-7000.png`.
- **Guest side identical.** That same screenshot run's guest state is 6d9d956eec70, the reference. State,
  behaviour and audio of the other runs were equal as well.
- **History.**
  - 28 other gate screenshot sets, from every ds worktree including ds-int int1..int6 (426a8657 and its
    predecessors), all have the reference f-7000 (1db14336ccd2).
  - Every Far World ON shot set is equal (0d1ffa4af812).
  - So 426a8657 has no recorded instance of this flake.
- **Repeats.** c2752bc9 then passed three gates in a row (fix1b, fix1c, fix1d). The final exe df420e75 passed all
  three of its gates (fix2a/b/c).
- **Why the filter cannot cause it.** The filter decides only which host function a guest call runs. Its tables are
  indexed by the compile-time hash of the guest address and filled from `hle_`, which `install_hle` keeps sorted by
  address. Neither the slot of any hook nor any handler's result can depend on where the tables live.

### Determinism

- **Slot of a hook:** `hle_slot_of(address)`, a constexpr function of the address alone.
- **Table contents:** built from the sorted `hle_` in one pass:
  - the shared lists are sorted by (slot, hle_ index);
  - the dense row of a hook is its sorted index;
  - the 2048 cap is applied in that order.
- **Pointers:** the entry pointers are heap addresses, as before this change. They are only called through, never
  compared or hashed.
- **In the final layout:** every table is a Cpu member except the shared lists' two small vectors. No decision reads
  an address, ASLR or thread timing.
- **The search:** a fixed candidate sequence and a total order (ties go to the smaller multiplier). The best of each
  thread's stride is merged by the same order, so the result does not depend on the thread count or timing. Checked
  with 1, 3 and 8 threads.

## 5. When the hook set grows again

The constant fits today's set. New hooks can land on taken slots.

1. Run the game with `SHADOW_HLE_DUMP=1`, Far World OFF and ON.
2. Re-run `hle_slot_search` on the dumps.
3. Change `kHleSlotMul`, then fix the `static_assert`ed test addresses: three addresses of one slot, found by trying
   `0x80100000 + 4k`. Then regenerate `extract/liveness-roots.txt` and `liveness-roots-lifted.txt`.
4. Past 2048 hooks, raise `kHleDenseCount` (`cpu.h`). Until then the extra hooks take the exact shared path.

Exactness never depends on the constant, only speed does.
