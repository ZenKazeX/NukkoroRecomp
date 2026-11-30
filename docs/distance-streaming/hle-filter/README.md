# HLE filter: a call-weighted slot constant (ds-fix-hle, 2026-11-30)

Branch `rewrite/ds-fix-hle`. It started from `rewrite/ds-integration` 2524fdb (image 426a8657). It was then merged
with `rewrite/ds-stageload-exit` 3eb74cf (the stage-exit hook set, integration step 9, image 6bdf7011).

Final change, relative to 3eb74cf:
- **Constant.** One constant changes in `runtime/include/gekko/cpu.h`: `kHleSlotMul` 1214178991 → **926965371**.
  The table layout is the same as before (8192 slots).
- **Test.** A test triple in `gekko_core_tests` and two test-inclusive liveness-roots files.
- **Comment.** A comment in `shadow_main.cpp`.

## 1. The filter and what a shared slot costs

Every generated function entry asks `Cpu::hle_clear(A)` (cpu.h) whether a hook is installed at its address `A`:

1. `index = hle_slot_of(A) = (A * kHleSlotMul) >> 19`. `A` is a literal at every generated entry, so the index is a
   compile-time constant there.
2. One bit of `hle_occupied_` (1 KiB). A clear bit means "no hook here": the body runs. This is the usual case.
3. A set bit loads `hle_slots_[index]`. It holds the one hooked address of that slot, or `kHleSlotAll` when two or
   more hooks map to it (`rebuild_hle_slots`, on every install).
   - The slot names `A`: the hooked call takes its entry from `hle_slot_ptr_[index]`.
   - The slot names another address: the body runs (one extra load).
   - The slot is `kHleSlotAll` (**shared**): every call whose address hashes there, **hooked or not**, takes the
     out-of-line `try_hle_slow`, then `find_hle`'s scan of that slot's list.

The cost of a shared slot is therefore not set by how many slots are shared. It is the number of calls, to any
function, whose address hashes into one. The game prints `HLE filter: N of M hooked slots shared: <pairs>` at exit.

## 2. Measuring the cost: calls per guest function

`hle_call_counts.patch` (this folder) is a profiling-only change; it is not in the branch.
- With `SHADOW_HLE_COUNT_CALLS=1`, every guest entry goes through `try_hle_slow`. That is the exact fill that
  verification and a latched fault already use.
- It counts calls per address and prints `HLECALL 0x… n` lines at exit.
- The runs stay exact: the four profiled tapes end on the reference states (6d9d956eec70, 46e94ea3142c,
  81e84c534c31, 7ff58c2bb33f).

Westopolis makes 577 M guest entry calls and Final Haunt 225 M, about 10,000 distinct functions each. Hooked calls
are 102 M and 43 M of them.

Calls that land in shared slots, on the hook sets this branch saw:

| Hook set | Slot function | Shared slots (Far World OFF) | Calls in shared slots, Westopolis | Calls in shared slots, Final Haunt |
|---|---|---|---|---|
| 426a8657 (1094 hooks) | 8192 slots, 1214178991 | 42 | 1.28 % | 1.20 % |
| 426a8657 | 16384 slots, 85103295 (first attempt) | 6 | 0.07 % | 0.07 % |
| stage-exit, step 9 (1290 hooks, 1308 with Far World) | 8192 slots, 1214178991 | 65 | 2.26 % | 2.02 % |
| stage-exit | **8192 slots, 926965371 (final)** | 76 | 0.154 % | 0.150 % |

`hle_slot_search 13 eval <multiplier> <files>` lists any constant's shared slots with their call counts.

## 3. What was tried and rejected

1. **16384 slots, constant 85103295, side tables on the heap** (`dd4a240`, exe c2752bc9).
   - It got the shared slots from 42 to 6.
   - As members, the side tables made the Cpu 270 KiB and overflowed the 1 MiB stack of five test programs: frames
     reach 732 KiB with a 126 KiB Cpu. That is why they moved to the heap.
   - On the heap, every hooked call loads a base pointer first.
   - Two Westopolis x10 A/Bs: +0.79 % and +0.75 % cycles, B faster in only 2/10 each. Rejected.
2. **16384 slots, side tables packed in the Cpu** (`a3be623`, exe df420e75):
   - a u16 index per slot, plus a dense table of 2048 entry pointers;
   - Cpu 125,768 bytes;
   - gate 3/3, Far World ON equal;
   - Westopolis x10 neutral.

   The integrator then measured it as step 8: Final Haunt x10 +0.50 % cycles, B slower in 9/10, reproducible. It
   was reverted.

   The profile in section 2 shows why it was not collisions: with the new constant only 0.07 % of calls hit a shared
   slot, against 1.2 % before. The cost is the layout:
   - every hooked call (43 M on Final Haunt) reads a u16 index and then the dense pointer, one more dependent load
     than the old direct `hle_slot_ptr_[slot]`;
   - the bitmap and slot table doubled in size.
3. **Ranking by shared slots** was dropped. Counts are not cost: a 13-bit search by count could not go below 28
   slots, and a single hot function in a shared slot costs more than dozens of cold ones.

## 4. The fix

The table layout is 426a8657's, unchanged:
- 8192 slots;
- direct `hle_slot_ptr_[slot]`;
- the same generated code shape and the same `sizeof(Cpu)`.

Only `kHleSlotMul` changes. `hle_slot_search.cpp` (this folder) picks it from the `HLECALL` profiles:
- **Score:** the share of each tape's calls that land in a shared slot, summed over the four tapes (Westopolis and
  Final Haunt, Far World OFF and ON).
- **Constraint (`SEPARATE` lines):** the sixteen real hooks that `gekko_core_tests` installs keep distinct slots, as
  that test requires.
- **Search:** 10^9 candidates from a fixed splitmix64 sequence; ties go to fewer hooks in shared slots, then fewer
  shared slots, then the smaller multiplier. The result does not depend on the thread count (checked with 1, 3 and
  8 threads).
- **Result:** **926965371**, weighted cost 0.0047 against 0.107 for the old constant. The hottest remaining shared
  slot (80057850 / 800CA2AC / 803CAAA4) takes 0.05 % of calls.

The shared-slot **count** with Far World OFF goes from 65 to **76**, not down. The slots that remain shared are
ones that are almost never called. This branch therefore does not meet the original target of "at most 22 shared
slots": with 1290 hooks no 8192-slot constant gets near that (the count-only optimum on the earlier, smaller set
was already 28). Getting there needs the larger table, and that measured slower (section 3).

### Test change

The shared-slot cases in `gekko_core_tests` used `0x80100000 / 0x80101000 / 0x80102000` as "one slot". They had not
shared a slot since the previous constant, so that part no longer tested a shared slot.
- They now use `0x80100000 / 0x80108CF0 / 0x801119E0`, which share slot 3318 of the new function.
- A `static_assert` on `Cpu::hle_slot_of` keeps them honest if the slot function changes again.

No expectation changed.

Test literals root guest code, so `extract/liveness-roots.txt` and `liveness-roots-lifted.txt` were regenerated
(−0x80101000, −0x80102000, +0x80108CF0, +0x801119E0). The game image's `liveness-roots-game.txt` leaves out
`runtime/tests/`. It is unchanged and passes its check, so the generated game code is the same.

## 5. Proof

Final image: `5102bc6`, exe md5 **e3f79632** (`.build\fix3`). ctest: 22/22, covering the filter's tests and every
ds piece's set.

**Behaviour:**

| Check | Result |
|---|---|
| Gate, `SHADOW_RETAIL_SHOE_JETS=1` (`gateix3a`) | PASS 12/12, the same hashes as before |
| Far World ON Westopolis | state 81e84c534c31; 10 shots byte-identical to `png-farref` (set 0d1ffa4af812) |
| Far World ON Final Haunt | state 7ff58c2bb33f |
| "HLE filter" line, Westopolis | step 9: 65 of 1222 → this image: 76 of 1210 hooked slots shared |

**Speed:** exclusive A/Bs, ten interleaved rounds each. The deterministic counters (state, ticks, owner hits, native
entries, audio) are equal in every run of both arms.

| A (baseline) | Tape | game-thread CPU | B faster | cycles | B faster |
|---|---|---|---|---|---|
| step 9, 6bdf7011 | Westopolis x10 | −0.30 % | 6/10 | −0.12 % | 9/10 |
| step 9, 6bdf7011 | Final Haunt x10 | −0.30 % | 6/10 | −0.65 % | 9/10 |
| step 7, 7c28bef1 | Westopolis x10 | −0.27 % | 7/10 | −0.21 % | 8/10 |
| step 7, 7c28bef1 | Final Haunt x10 | −0.81 % | 7/10 | −0.14 % | 9/10 |

- All results are "inside the run-to-run spread" by ab_summary's rule, but every one leans faster.
- The step-7 pair answers the step-9 hold: stage-exit plus this filter is not slower than the image before stage-exit.

`hle_filter_bench.cpp` (this folder) is the per-call model used while trying the 16384-slot layouts (section 3). It
replays the filter's statements over the real hook set. It does not decide anything here: the final image keeps
426a8657's layout, so the only per-call difference is which calls land in a shared slot (section 2).

## 6. The one-pixel screenshot difference (first gate of c2752bc9)

The first gate of the first-attempt exe c2752bc9 failed one check: Westopolis screenshots md5 b87df6a6091b.

- **Where.** Only `f-7000.png` differs, by one pixel. Pixel (487, 144) is RGBA (25, 58, **7**, 255) against the
  reference (25, 58, **8**, 255). The shot is kept as `.build\fix-scratch\keep\fix1-f-7000.png`.
- **Guest side identical.** That run's guest state is 6d9d956eec70, the reference.
- **History.** 28 other gate screenshot sets from every ds worktree, including int1..int6, have the reference f-7000
  (1db14336ccd2).
- **Repeats.** c2752bc9 then passed three gates in a row; df420e75 passed all three of its gates.
- **Why the filter cannot cause it.** The filter only decides which host function a guest call runs. Its slot is a
  constexpr function of the guest address, and its tables are filled from the address-sorted hook list.

## 7. Determinism

- **Slot of a hook:** `hle_slot_of(address)`, a constexpr function of the address alone.
- **Table contents:** built in one pass over `hle_`, which `install_hle` keeps sorted by address. The shared lists
  are sorted by (slot, index).
- **Pointers:** the entry pointers are heap addresses, as in 426a8657. They are only called through, never compared
  or hashed.
- **The search:** deterministic (section 4).

## 8. When the hook set grows again

1. Apply `hle_call_counts.patch` and build. Run the four tapes with
   `SHADOW_HLE_DUMP=1 SHADOW_HLE_COUNT_CALLS=1`. Keep the `HLECALL` / `HLEDUMP` lines of each stdout.
2. Run `hle_slot_search 13 1000000000 8 separate.txt west.txt fh.txt westfar.txt fhfar.txt`. `separate.txt` holds the
   `SEPARATE` lines of the sixteen addresses in `test_try_hle_filter_is_exact_for_any_hook_count`. The run takes
   about 20 minutes on 8 threads.
3. Set `kHleSlotMul`, then find a new test triple: `0x80100000` and two addresses `0x80100000 + 4k` in its slot.
   Then regenerate the two test-inclusive liveness-roots files.

Exactness never depends on the constant, only speed does.
