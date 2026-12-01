# Game errata: deliberate fixes of original-game bugs

Each entry is a DELIBERATE DEVIATION from the original game, chosen by the user. They are recorded here and kept apart
from exact-equivalence results: an A/B against the original runs with `SHADOW_ERRATA=0` (which restores the original
behaviour for that comparison only), and any difference an erratum causes is reported as the erratum's, never as
parity. Code: `runtime/include/gekko/game_errata.h`, `runtime/src/gekko/game_errata.cpp`. Test: `game_errata_tests`
(CTest, labels `reference;errata`), on the original DOL words in the reference interpreter.

Earlier data errata live with their data (sound table row 90 SE_Z1090_WARPHOLE: `runtime/include/gekko/native_sound_tables.h`).

## E1 - EnemyBaseAI state-machine lock byte never initialised (user decision 2026-11-02)

**Bug.** `EnemyBaseAI::EnemyBaseAI` (0x8019F1D4) zeroes its state machine at +0x28 (owner +0x28, current state +0x2C,
previous state +0x30) but not its lock byte at +0x34, then calls `StateMachine::Start` (0x8019F528, this + 0x28).
Start makes no transition while the lock byte is nonzero; it then only clears the byte (0x8019F5C8). Heap memory is
not cleared, so the byte is whatever the memory's previous user left (traced: a freed thread stack). With a nonzero
byte the enemy's AI skips its initial state: it starts with no state instead of `EnemyAIState_EnemyBaseAI_None`
(singleton 0x805F03F4; its enter 0x801A0000 records the owner) until its first `ChangeState` (0x8019FD00), which then
runs without a None exit.

**Evidence that it is uninitialised.** Base constructor 0x8019B72C writes +0x0C..+0x18; 0x8019F1D4 writes +0x18,
+0x1C/+0x74 (flagged), +0x28, +0x2C, +0x30, +0x38 block (0x8019FC18), +0x60 block (0x8019F690), +0x6C, +0x70 - never
+0x34; none of the 10 derived constructors (0x80183940, 0x80184378, 0x80186038, 0x80189704, 0x8019A99C, 0x8028F080,
0x80290328, 0x8029F624, 0x802AF4CC, 0x802B4144) stores to +0x34 before calling it. Census at Start (Westopolis replay,
`GEKKO_CALL_CENSUS_ADDRS=8019F528 GEKKO_CALL_CENSUS_R3_WORD=C`, original behaviour): the byte at Start is 0x00 for
13 of the 30 AIs and garbage for 17 (0x21, 0xB9, 0x80, 0xC2, 0x99, 0x56, 0xE5, 0xF8, 0x81, 0x3F, 0xC1, 0xBF, 0x42, 0x7B, 0x81,
0xC5, 0xC5): in the original game most enemies of this replay skip their initial state.

**Evidence that 0 is intended.** The sibling state machine at +0x38 is initialised by 0x8019FC18, which zeroes its own
lock byte; Start leaves the byte 0 on every path; the AIs whose byte happens to be 0 enter None as designed.

**Why it surfaced.** Running CRI's servers without GameCube threads changes what earlier thread stacks leave in heap
memory: the bridge run gave a third AI the byte 0x80 (0x80379494, OSWakeupThread's return address from SelectThread).
Reproducing console stack garbage was rejected (user: no stack-garbage replication).

**Fix.** At the constructor's entry the lock byte is set to 0 (a declining hook at 0x8019F1D4; the constructor's own
body then runs unchanged). When EnemyBaseAI is reconstructed natively, its constructor initialises the byte itself and
the hook goes.

**Regression test.** `game_errata_tests` runs the real constructor up to Start's return with lock bytes 0x00, 0x21,
0xB9, 0x80, 0xFF: without the fix exactly the nonzero bytes skip the initial state (the bug reproduces); with it every
AI enters `EnemyAIState_EnemyBaseAI_None`, the None enter records the owner, the byte is 0. It also checks the hook is
installed and that `SHADOW_ERRATA=0` installs nothing.

**In-game result (Westopolis tape, 90 s, exe .build/watch 15:57, runs .build/ab-jobs/o0, e0, e1).**

| run | E1 | CRI bridge | AIs constructed | garbage cleared | None enters (0x801A0000) | PCM sha256 | frames |
|---|---|---|---|---|---|---|---|
| o0 | off (SHADOW_ERRATA=0) | off | 30 | - | 26 (13 AIs) | 015445f2... | 5,360 |
| e0 | on | off | 30 | 17 | 60 (all 30) | 015445f2... | 5,360 |
| e1 | on | on | 30 | 17 | 60 (all 30) | 015445f2... | 5,360 |

o0 is byte-identical in PCM to the pre-erratum baseline (full0). The erratum changes no audio in this replay; its effect
is the AI state sequence above. With E1 on, the bridge no longer changes any AI start (the stack-garbage dependence is
gone), which removed the only gameplay difference the CRI bridge had shown: the e0 / e1 censuses (Start and the None
enter: address, tick, r3, r4, LR) are identical; the recorded word differs only in its three bytes after the lock byte
(+0x35..+0x37, padding before the +0x38 state machine; Start / ChangeState read the lock with lbz only).

## E2 - Player::PlayerMotion's toggle counter +0x3EC never initialised (user decision 2026-11-03)

**Bug.**
- **The reader:** `Player::Shadow::ShadowMotion::update` sub0 (0x800B4B3C). Whenever bit 0x18 of the motion core's
  flag set is set (motion +0x58 → +0xA8, tested by fn_8006CEA0), it increments the counter at +0x3EC:
  `lwz r3,0x3ec(r30); addi r3,r3,1; clrlwi. r0,r3,31; stw r3,0x3ec(r30)`.
- **The choice:** the new value's parity selects ShadowMotion vf13 (0x800B54C8) when even or vf14 (0x800B541C) when
  odd.
- **What they do:** a matched pair. vf13 sets flag 3 (fn_800613A4) and runs `RpClumpForAllAtomics` with callback
  0x80039298; vf14 clears it (fn_80014E1C) with callback 0x800393A8. It toggles the player model's atomics (a visual
  toggle; what raises bit 0x18 is not traced).
- **The leftover:** the motion object (0x868 bytes, `new` at 0x800B14D0) is allocated over a freed loader thread's
  stack, so the counter starts from that stack's leftover bytes.

**Evidence that it is uninitialised.**
- The base constructor `Player::PlayerMotion` (0x800AAE18) memsets +0xD0..+0x3DF and stores +0x3E0, +0x3E8 and +0x3F0,
  but not +0x3E4 or +0x3EC.
- `ShadowMotion`'s constructor (0x800B5844) writes +0x18, +0x458..+0x474, +0x47C.., +0x490.. and +0x7E0..+0x7EC.., but
  not +0x3EC.
- The only store to +0x3EC in the program is the increment (0x800B4B98).

**How it was found** (`docs/NATIVE_WORKERS.md` 5a, W0b):
1. Poisoning the freed loader stacks with 0xA5 and with 0x5A changes about 906 KB of later heap and image state
   (Westopolis tape, 85 s). The control: two unpoisoned runs are byte-identical.
2. The first flow is in frame 1615.
3. A guest watch on the 5,117 stale bytes left at frame 1614 shows one read: this increment. On Westopolis the object
   is 0x80F121E8 and the counter starts as 0x810132E0 (even), a leftover pointer.

**Why it surfaced.** The native background read (`GEKKO_NATIVE_BG_READ=1`) changes which leftover bytes the object
lands on. The counter starts with the opposite parity on 9 of 40 stages (stg0201, 0300, 0302, 0400, 0404, 0501, 0503,
0604, 0615). A native loader cannot reproduce the original's leftovers.

**Fix.** At the base constructor's entry +0x3EC is set to 0, by a declining hook at 0x800AAE18; the constructor's own
body then runs unchanged.
- The first toggle then always takes vf14, on every stage, whatever was loaded before.
- This equals Westopolis's original phase (even), and differs from the original where the leftover was odd.
- +0x3E4, also skipped by that constructor, is read at 0x800B2BD8..0x800B2D84. It is not proven to be read
  uninitialised, so it is not touched.

**Regression test.** `game_errata_tests` runs the real reader 0x800B4B3C on its original words, with a motion whose
core answers 0 and has bit 0x18 set, and stand-ins for vf13 / vf14. The inputs are the start values 0, 0x810132E0
(Westopolis), 0xFDC301FF / 0x00800000 (stg0201 original / native read), 0x57533577 and 0xA5A5A5A5.
- **Without the fix:** the branch follows the parity (the bug reproduces: stg0201's two values take different
  branches).
- **With the fix:** every value starts from 0 and the first toggle takes vf14.
- It also checks that neither constructor's words store to +0x3EC, and that the hook is installed.

**In-game result** (`.build/loadfix`, E2 on; `.build/stage_loading/abE2`). Original read vs native read on stg0201,
stg0604 (both flip stages without E2) and Westopolis:
- +0x3EC starts at 0 in both modes on all three;
- the semantic readout at 16 frame pairs is identical, apart from the player's heap address (`STAGE_LOADING.md` 9e).

The exit report counts it ("E2 PlayerMotion constructed 1, counter garbage cleared 1").

## E3 - the landscape's texture-pattern animations run one clock per streamed block (user decision 2026-11-05)

User request: GUN Fortress's red corridor lights should all follow one blink pattern.

**Bug.** The lights are texture pattern `s0600_zn055` (period 64 frames, keys 1..8..1 every 4 frames, frame 1 black;
`RENDER_FLICKER.md` "Second bug") on quads of the blocks' layer worlds. A pattern's phase comes from the clock of
the TTextureChange set that animates its material, and every block layer gets its own set:
- **Made per block layer.** When a block layer's world has streamed in, the RG1 callback 0x80046438 calls 0x8004FBD0
  (`spec_TBlockManage` 3.4 / 3.5). That makes a TTextureChange (0x8004F6D0 -> constructor 0x8004F4A8 -> init
  0x8004F284) as a child of task group 3, holding every pattern material of that world, and stores the set's handle
  {u16, s16} in the TObjLand slot layer (+0x0C + 12 k).
- **Its own clock.** The init stores the clock +0x34 = 0 (`stfs f0,0x34(r26)`); the update 0x8004F3C4 adds 60 dt
  every frame; the frame choice 0x8004F0FC wraps that clock by the period. A global clock (0x805E4A60) overrides it
  only while a cutscene sets it >= 0 (0x80171544; reset to -1 by 0x80050074).
- **Result.** Each block's lights are phased by the moment that block finished loading. Blocks stream in as the
  player moves (TBlockManage), so neighbouring corridors - and any surface split across a block border - blink out
  of step. The original game does the same; how far apart depends on load timing, which the port's faster native
  loading changes but cannot remove. Streaming is a console memory mechanism, not authored intent: a pattern is one
  animation of the landscape.

**Fix.** At the entry of 0x80038148 - called only by that callback, right after the layer's set was made and its handle
stored (a declining hook) - every live land set takes the clock of the oldest one:
- **Land sets** are the TTextureChange children of group 3 (vtable 0x8051E78C) whose handle (+0x2C) a loaded TObjLand
  slot (0x80572560, 32 x 0xC0, state != 0) holds in a layer.
- **The oldest** is the first of them in group 3's child list; the task constructor 0x8004F014 appends at the tail, so
  list order is creation order. The blocks loaded with the stage keep their own clock; every later block joins it.
- **Untouched:** objects' pattern sets (0x8004FA40: bosses, stage objects, events), the cutscene clock, the pattern
  data and the update. Everything is read from guest memory, so savestates need nothing extra.
- `SHADOW_ERRATA_E3=0` leaves E3 out (A/B of this erratum alone); `SHADOW_ERRATA=0` leaves out all errata.

**Regression test.** `game_errata_tests` runs the real set init 0x8004F284, update 0x8004F3C4 and frame choice
0x8004F0FC on an old land set, an object's set and a land set made 37 frames later, as children of group 3 with
TObjLand holding the two land handles (and a free slot holding a stale one):
- **Without the fix:** the later set's clock stays 37 frames behind and it chooses a different key of a period-64
  pattern on 200 of 200 frames (the bug).
- **With the fix:** both clocks are bit-identical on all 200 frames and choose the same keys; the object's set keeps
  its clock; the stats count 2 land sets, 1 aligned.
- **Words:** 0x80038148's only `bl` site is inside 0x80046438; the init and the update store the clock; the hook is
  installed, and `SHADOW_ERRATA_E3=0` leaves it out.

The exit report counts it ("E3 land layers loaded N, land pattern sets seen N, clocks aligned N").

**In-game result** (`.build/corridor-lights`, exe .build/watch 2026-11-05, stg0600 boot, 30 s headless, material probe
`GEKKO_TEXANIM_TRACE=s0600_zn055`, analysed by `clocks.py`):
- the cutscene clock 0x805E4A60 reads -1 on every traced frame of play, so the sets' own clocks decide;
- `SHADOW_ERRATA_E3=0` (orig-idle): two zn055 sets (two blocks, the second loaded 0.45 s later), the second 117 frames
  (53 mod 64) behind; their chosen keys differ on 1657 of 1657 shared frames;
- E3 on (e3-idle): 6 land layers, 1 clock aligned; the clocks are equal on all 1657 frames, the keys differ only on the
  new set's first traced frame (before its first apply).
Not yet done: a before/after picture sequence of several corridor lights (the tape to the first corridor).

## E4 - a dialogue line's subtitle window is shorter than its English voice (user decision 2026-11-10, redesigned the same day)

The first design (held requests, a pinned timer) is retired; see `docs/voice_subtitle_timing/09_fix_implementation.md` for why it was tried and what it found. The user's rule: interruptions are original game logic and stay; no held requests, no artificial delays, no timer pinning.

**Bug.** `MessageTask::update` (0x801FB5AC) closes a line's window at `record+0xC frames / 60` and never looks at the voice. The tables fit the Japanese clips (4,084 of 9,138 voiced records are shorter than the English clip). Expiry alone never stops the voice, but the next queued part with a voice stops it the moment it opens (0x801FB8E8), and the subtitle disappears with the voice still talking.

**Fix (voice language English, `G+0x5C == 1`).** Native code in `message_system::task_update` (`runtime/src/gekko/native_message_system.cpp`), active only when the native message system owns the update (`SHADOW_NATIVE_MESSAGE`, default owner), with `SHADOW_ERRATA_E4=0` as the switch (the old `SHADOW_ERRATA=0` too):
- Expiry is unchanged: `mgr+0x14 = -1` at the table limit, so the idle state, the enqueue's admission test and `IsFinished` see the original words.
- **Linger** (display only, native state `WindowLifetime`, no guest word): when a window expires while its voice is really playing (a TObjSERIF slot in state 1 with that id and ADXT status 1..4), the same line is drawn again each update while that voice keeps playing. Nothing is written to the task's record or timer or the manager; the font scale is saved and restored around the draw. It ends the update the voice stops, on any manager reset (pause, Continue/Restart, an accepted enqueue, stage change), and when a window opens.
- **Next-part gate**: with `current == -1` and a head part that has its own voice while the manager's voice is still really playing, the part waits (not opened, not erased). `mgr+0x28` is set to the part's priority, the word the original would have presented had it opened, so new requests are judged the same. The gated part keeps the original timeline: while it waits its timer runs from the update the original would have opened it, it opens with that value and expires on the original frame, and if it reached its own limit while waiting the word goes idle and the finished poll no longer counts it, as in the original; its voice still plays when the gate ends and linger shows the text. A part without a voice opens at once. A higher-priority part, or an equal-priority part of another group, is only ever considered while a window is showing: that is an interruption and is untouched. The lower-priority drop is unreachable when `current == -1`.
- **Held requests in a voice's overrun** (user decision 2026-11-10, after listening: "Finish, then Eggman"): during a voice's overrun (linger or gate, voice really playing), a request the original would accept, of priority not strictly above the line owning the voice, waits instead of cutting it (one held; a newer request of priority >= the held one replaces it, a lower one returns -1). It is released in the update where the voice is seen to have ended, before the open decision, with the lock treated as free for the call and the priority word idle (the result is checked and counted separately); a strictly higher request, any other reset (pause, restart, task create or destroy) drops it at once. `IsFinished` answers unfinished for a held key. Only `enqueue` (fn_801FB210), not the random enqueue. Japanese, the switch off and verify mode: no holds.
- **Deferred lines** (user 2026-11-14: Tails' "Go for it, Shadow!" must play). A held request starts late, off the game's script, which
  issues its lines on timers. On Devil Doom, line 414 (Eggman 3283, then Tails 3284) started 108 frames late. Line 415 then arrived on
  its scripted frame while 414's second part was still showing, and replaced it, so 3284 never played. A line released from a hold is
  therefore *deferred*: until its last part has finished, a request of priority not strictly above it waits the same way (one held,
  the same replace/refuse rules). "Finished" means it is no longer the current window, no queued entry of it has a record, and its last
  voice is not lingering. A request of lower priority, which the original refuses while a higher line shows, is judged against the
  original's timeline: once the deferred line's own table windows, counted from the tick its request arrived, have run out, the
  original was idle and accepted it, so it waits too; before that it is refused as in the original. A strictly higher request and
  any reset end the state at once. The delay only moves later lines; it never cuts a deferred line's later parts. Counters:
  "deferred lines N (holds N, admitted after the original end N)".
  Devil Doom, the user's tape: 3260, 3283 and 3284 all end naturally. 415 starts at frame 1396 instead of 1253, and the next story
  line, 416 (frame 2455), is on its original frame. Dialogue voices started 36 (original 39, previous E4 35). Voices cut 4, all
  combat barks of equal priority interrupting each other as in the original (original 17, previous E4 6). Checkpoints 259/259.
- Failsafe: nothing is held beyond the ADX header length / 24 kHz + 0.5 s (120 s if unreadable); counted. A stuck stream cannot hold the queue or a linger.
- Japanese voice language, switch off, `SHADOW_NATIVE_MESSAGE=off` and verify mode: no effect (the off and verify runs run the original / the faithful code).
- Code: `gekko/native_message_system.h` `WindowLifetime`, `native_message_system.cpp`; test `native_message_voice_tests`; trace events `linger_start/end`, `gate_start/end`, `hold_failsafe`.

## E5 - the stage fog's colour, stall and end (Far World, 2026-11-29; renderer only)

The three GameCube-port defects of the stage fog task TFogSet (exec 0x8016A904; evidence
`distance-streaming-re\05-fog\README.md` sections 5, 12 and `fog-colour-intel\NOTES.md`): D1 the FOGCOLOR word is
packed for a little-endian reader (GX gets file G, R, 0), D2 the colour lanes are truncated every frame (a rising lane
stalls ~50 (m + 1) / m below its target and carries over between stages, the clear colour too), D3 entry +0x20, the
authored fog end, is never read. Fix: the renderer evaluates the active entries itself at the FOGCOLOR read-back
0x8016A9B4 (once per TFogSet run past its gates, twice per frame in split screen), in floats with the guest's own
0.98 / 0.02 rule; the guest's word, easing, planes, +0x1809 and clear-colour bytes stay bit for bit. Additive draws
(destination factor One) fog toward black (the lamp squares, fog-colour-intel round 8). On with `--far-world`;
`SHADOW_ERRATA_E5=0` / `SHADOW_ERRATA=0` off; `SHADOW_ERRATA_E5=1` on without Far World. With the native fog owner
(`SHADOW_NATIVE_FOG=1`) E5 steps from the owner's run observer (same point, the flags the owner computed, proven equal
to the original's by `fog_contract_tests`) instead of the read-back. Code:
`runtime/include/far_world/haze.h`, `runtime/scaffold/rw_driver/render_states.cpp`. Details:
`docs/far-world/WC_NOTES.md`.

## E6 - an event script's far plane is read byte-reversed (2026-11-29; guest state, on with --far-world)

The `.scr` completion 0x8017438C swaps every used command field but +0x44, which EventScr_Tick 0x801740B8 reads
big-endian (D4): event8001 sets far 1.3549568e9 instead of 50000, event8004 never applies 15000. Fix at the
completion's entry: commands whose authored (little-endian) +0x44 is a far plane (>= 1000) get it stored in the order
the tick reads; event1001's 1 / 48 / 516 / 0xDBDBCC are not far planes and stay as the original reads them.

Switch: on with `--far-world` (W-C's behaviour; ds-fog briefly made it off by default and restored it,
2026-11-30), off otherwise. `SHADOW_ERRATA_E6=0` turns it off with Far World, `SHADOW_ERRATA_E6=1` turns it on without
it, `SHADOW_ERRATA=0` keeps every erratum off. It changes guest state (the camera's far plane in those scenes: frustum
and on-screen tests), so it is never on in the default, non-Far-World game. With the native fog owner (`SHADOW_NATIVE_FOG=1`, `gekko/native_fog.h`)
the owner of 0x8017438C applies it before its swaps; otherwise the declining hook does. The tick's far rule as the
original reads the word is `fog::event_far_of`, proven against EventScr_Tick 0x801740B8 (`fog_contract_tests`).
Code: `game_errata.h` / `game_errata.cpp`, `native_fog.cpp`.

## E7 - BK_SOLDIER's look-at flag +0x359 never initialised (user decision 2026-12-01: both modes)

BK_SOLDIER's constructors (create 0x8018CAD0 -> 0x8018CCEC -> base 0x8018CDB0) never write the byte at +0x359. Its AI
states store 0 or 1 there (0x8017F5EC, 0x8017FA80 and siblings, through the AI's owner); its head-bone callback
0x8018F9E4 (registered on node 0x15 by 0x8018E3BC) reads it every frame and, when nonzero and the target is in sight
(0x8018D4D4), turns the head toward the target. Until the first state stores it the byte is whatever the 0x438-byte
block's earlier user left: the soldier's aim, and what its shots do, depends on the game heap's history.

How it was found: the user's Westopolis recording `rec-west1` diverged with Far World on from 178 s (player, camera).
Bisecting a zero fill of the game heap (`SHADOW_HEAP_FILL_RANGE`, then `SHADOW_HEAP_FILL_BYTES`) gave one allocation
(992900, BK_SOLDIER's create at frame 10459) and one byte, +0x359 (docs/far-world/ACTIVATION.md section 9).

Why both modes (the user's decision, 2026-12-01): the original's result there is not decided by the game's inputs.
On `rec-west1` the shoe-jet count alone changes it - with 4 jets the original's stale byte makes no difference, with
the retail 3 jets (`SHADOW_RETAIL_SHOE_JETS=1`) it makes that soldier aim and the run differs from 178 s - and Far
World's own allocations change it again. A fix with Far World only could equal the original in one configuration and
not the other (measured on the step-15 exe: E7 with Far World only matched with 4 jets and not with 3; without E7
the reverse). With E7 in both modes Far World on equals off in both.

Fix at the base constructor's entry: the byte is 0 (the value the states store when the soldier does not aim; no
constructor in the chain writes it). Installed with E1 / E2 by `errata::install` in every mode; `SHADOW_ERRATA_E7=0`
leaves it out (the original's stale byte), `SHADOW_ERRATA=0` keeps every erratum off. Counted in the errata line
(`E7 BK_SOLDIER constructed`, `look-at garbage cleared`; `rec-west1`: 20 constructed, 7 cleared with Far World off and
4 jets, 11 with 3 jets).

Measured (exe act30, md5 d915e381, commit 0f4a527): gate with `SHADOW_RETAIL_SHOE_JETS=1` 10 / 12 against the
references: the two state.json memory digests change (Westopolis 3180204493e7 instead of 6d9d956eec70, two 64-KiB
memory blocks; Final Haunt 4700079a19a9 instead of 46e94ea3142c) because E7 clears the byte of 3 of Westopolis's 6
soldiers and 5 of Final Haunt's 8; behaviour (`behaviour_diff --exact`), audio and screenshots stay equal. With
`SHADOW_ERRATA_E7=0` the same exe passes 12 / 12, so E7 is the only change. The gate references are not updated here
(an intended change of the default game's memory; whoever owns the references decides). `rec-west1` Far World ON =
OFF 239 / 239 with 3 jets and with 4 jets; Westopolis, Final Haunt and `rec-play1` checkpoints identical to the
E7-with-Far-World-only build. With 3 jets and Far World off the
run now differs from the original from 178 s (the soldier no longer aims from the stale byte) - the intended change.
Code: `game_errata.h` / `game_errata.cpp`; tests: `game_errata_tests` (E7 checks).

## E8 - GUN Fortress's torches (plasma lamps) dark one frame in five (user request 2026-12-01; draw only, guest state unchanged)

**Bug.** The torches' glow is the Particle3D template `plasmalight` (id 72) of `stg0600_fx`: max particles 1, rate
1.0, particle life 4.0. The base element update 0x80427E2C emits (0x80428338) before it steps (0x80428044), so on the
frame the particle reaches age 5 nothing is emitted and the particle is removed: the draw 0x80433DA8 finds an empty
list. 4 lit frames, 1 dark, at 60 Hz (a 12 Hz flicker). Measured: 18 elements (6 torch instances x 3 quads), each dark
on 1 frame in 5; the glow region's luma 40-41 lit, 25 dark. The console does the same (INFERRED: the order and the
data are the original's).

**Fix.** At the draw's entry, for exactly that template (name, type, id, texture `bs0000spark01` of archive
`stg0600_fx`, life 4, max 1, rate 1; the copies in stg0501, stg0610, stg0611, stg0800, stg0801 name another archive and
are not touched): on the dark frame quad record 0 (the age-4 quad the update wrote on the previous frame) is drawn
once; on every frame the quad's R, G, B are scaled 4/5, so the light averaged over the 5-frame cycle stays the
original's. The original draw runs nested in the caller's own frame; the list head and the colour bytes are restored
after it, so guest memory after the draw is the original's, and the emission (which draws the gameplay random
generator) keeps its frames. `SHADOW_ERRATA_E8=0` leaves it out, `SHADOW_ERRATA=0` too. Counted in the errata line
(`E8 on, plasma-lamp draws N, dark frames held N`).

**Regression test.** `game_errata_tests` runs the real draw on its DOL words: the bug reproduces without E8 (the dark
frame draws nothing); with E8 both frames draw the quad scaled; the element, record and stack bytes after the draw
equal the original's; look-alikes (the stg0501_fx copy, energywall, another name or id) are drawn exactly as the
original draws them.

**In-game result** (1080p, 80 consecutive frames, the user's savestate): only the torch's glow pixels differ (41,060
of 2,073,600); glow mean luma 37.43 before, 37.48 after (+0.14 %); per frame 25.4-41.5 before, 36.95-38.15 after.
Details and pictures: `docs/GUN_FORTRESS_TORCHES.md`. Code: `game_errata.h` / `game_errata.cpp`.
