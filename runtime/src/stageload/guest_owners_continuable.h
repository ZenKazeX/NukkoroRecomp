// Included once, by guest_owners.cpp (inside its anonymous namespace): the owners whose callees can leave to the
// dispatcher. A synchronous file read yields per chunk (RtGCNFS), so the build, the StageManager update that runs it,
// the ResourceManager pass (each queued archive loads synchronously through its vtable) and the task that runs the
// pass cannot use guest_call (native_guest_call.h LIMIT). They follow the io-callers continuation pattern
// (H:\NukkoroGit-io-callers runtime/src/gekko/io_callers.cpp): each one keeps the ORIGINAL's register image (r28..r31,
// f31, its frame at r1) at every call, makes the call with the original's return site as LR, and when the callee
// leaves to the dispatcher (a yield) it returns at once; the dispatcher later returns into the return site, which is
// an owner entry of its own (extract/native-owners.txt "entry:" rows) and resumes the function from the registers and
// the frame. In the reference interpreter every such call leaves (there is no translated code to call), so the oracle
// runs every resume point.
//
// Each function is one `switch` over its resume sites (0 = the entry): the body never holds a C++ local across a call;
// everything it needs after a call is in the guest registers or the frame, exactly where the original keeps it.

enum class Flow { Returned, Left, Stopped };

// A call whose callee may hand the CPU to another guest thread. Returned: the callee is back at `site` (r1 as before);
// Left: it left to the dispatcher, which runs it and later enters the owner entry at `site`; Stopped.
Flow call_continuable(Cpu& c, u32 site, u32 function) {
    const u32 sp = c.gpr[1];
    gekko::recomp::call_indirect(c, function, site);
    if (c.exiting()) c.finish_transfers();
    if (c.stopped()) return Flow::Stopped;
    if (!c.exiting() && c.pc == site && c.gpr[1] == sp) return Flow::Returned;
    if (c.exiting()) return Flow::Left;
    c.request_stop(gekko::StopReason::ExecutionFault, "stageload: a guest call returned elsewhere than its site");
    return Flow::Stopped;
}

// The call statement of a resumable owner: on Left the owner returns (its entry at `site` resumes it), on Stopped it
// fails; on Returned it falls through to the resume label, where the entry also lands.
#define STAGELOAD_CALL(site, function)                                    \
    do {                                                                  \
        const Flow flow_ = call_continuable(c, (site), (function));      \
        if (flow_ == Flow::Left) return true;                             \
        if (flow_ == Flow::Stopped) return false;                         \
    } while (0);                                                          \
    [[fallthrough]];                                                      \
    case (site):;

// PowerPC single <-> double as lfs / stfs convert (a NaN keeps its payload; finite values are exact both ways for
// singles, and stfs rounds to nearest for doubles - the default FPSCR[RN]).
u64 single_to_double(u32 w) {
    if ((w & 0x7F800000u) == 0x7F800000u && (w & 0x7FFFFFu) != 0u)
        return (u64(w & 0x80000000u) << 32) | (u64(0x7FFu) << 52) | (u64(w & 0x7FFFFFu) << 29);
    return std::bit_cast<u64>(static_cast<double>(std::bit_cast<float>(w)));
}
u32 double_to_single(u64 d) {
    if ((d & 0x7FF0000000000000ull) == 0x7FF0000000000000ull && (d & 0xFFFFFFFFFFFFFull) != 0u)
        return static_cast<u32>((d >> 32) & 0x80000000u) | 0x7F800000u | static_cast<u32>((d >> 29) & 0x7FFFFFu);
    return std::bit_cast<u32>(static_cast<float>(std::bit_cast<double>(d)));
}
void load_single(Cpu& c, u32 fpr, u32 address) {  // lfs: ps0 = ps1 = the single
    c.fpr[fpr].bits[0] = c.fpr[fpr].bits[1] = single_to_double(c.mem_read32(address));
}

// The epilogue a resumed owner ends with: LR from the caller's frame, r1 back.
void return_from(Cpu& c, u32 frame, u32 size) {
    c.gpr[0] = c.mem_read32(frame + size + 4u);
    c.lr = c.gpr[0];
    c.gpr[1] = frame + size;
}

// ---- 0x801783D4 StageManager::build -------------------------------------------------------------------------------
// The original's registers: r30 the manager; r31 the Manager group (6) until 0x8017859C, then G; r28 the current
// group / the stage id at the audio step / the TFogSet; r29 the stage index from 0x801785A0, then G from 0x80178628;
// f31 the stage-data float from 0x801785B8. Frame 0x70: holders at +0x08 / +0x10 / +0x18 / +0x20, the "stgNNNN"
// buffer at +0x28, r28..r31 at +0x50, f31 at +0x60 (stfd) and +0x68 (psq_st, two singles).
bool serve_build(Cpu& c, u32 at) {
    u32* r = c.gpr;
    switch (at) {
    case kBuild: {
        const u32 sp = r[1], frame = sp - 0x70u;
        c.mem_write32(frame, sp);
        c.mem_write32(sp + 4u, c.lr);
        r[1] = frame;
        const u64 f31 = c.fpr[31].bits[0];
        c.mem_write32(frame + 0x60u, static_cast<u32>(f31 >> 32));
        c.mem_write32(frame + 0x64u, static_cast<u32>(f31));
        c.mem_write32(frame + 0x68u, double_to_single(c.fpr[31].bits[0]));
        c.mem_write32(frame + 0x6Cu, double_to_single(c.fpr[31].bits[1]));
        for (u32 k = 28; k < 32u; ++k) c.mem_write32(frame + 0x50u + 4u * (k - 28u), r[k]);
        r[30] = r[3];
    }
        STAGELOAD_CALL(0x801783F4u, kStartData)
        r[4] = 1u;
        STAGELOAD_CALL(0x801783FCu, kStartReset)
        STAGELOAD_CALL(0x80178400u, kTaskRoot)
        r[4] = 6u;
        STAGELOAD_CALL(0x80178408u, kTaskGroup)
        r[31] = r[3];  // the Manager group
        r[3] = 0x28u;
        STAGELOAD_CALL(0x80178418u, kNew)
        if (r[3] != 0u) {
            r[4] = r[31];
            STAGELOAD_CALL(0x80178428u, 0x800CB820u)  // SetManagerTask
        }
        r[3] = 0x48u;
        STAGELOAD_CALL(0x80178430u, kNew)
        if (r[3] != 0u) {
            r[4] = r[31];
            r[5] = 1u;
            STAGELOAD_CALL(0x80178444u, kInitCtor)  // TStageInitalizeTask(flags 1)
        }
        r[3] = 0u;
        STAGELOAD_CALL(0x8017844Cu, 0x801D3188u)  // effect slot 0
        r[3] = 3u;
        STAGELOAD_CALL(0x80178454u, 0x801D3188u)  // effect slot 3
        r[3] = mode_singleton(c);
        STAGELOAD_CALL(0x8017845Cu, 0x8025E114u)
        if (low_byte(r[3])) c.mem_write8(kGame + 0xC0u, 1u);
        if (c.mem_read8(r[30] + 0x29u) == 0u && c.mem_read8(kGame + 0x126u) == 0u) {
            record_singleton(c);
            if ((row_flags(c, find_row(c, -1)) & kFlagTwoPlayers) == 0u) {
                r[3] = r[31];
                r[4] = c.mem_read32(kStageRecord);
                STAGELOAD_CALL(0x801784C0u, 0x801D3D20u)  // ActStageController (BGM name)
            }
        }
        STAGELOAD_CALL(0x801784C4u, kTaskRoot)
        r[4] = 8u;
        STAGELOAD_CALL(0x801784CCu, kTaskGroup)
        r[28] = r[3];
        STAGELOAD_CALL(0x801784D4u, 0x80099B58u)
        STAGELOAD_CALL(0x801784D8u, 0x801DA1ECu)
        r[3] = 0x28u;
        STAGELOAD_CALL(0x801784E0u, kNew)
        if (r[3] != 0u) {
            r[4] = r[28];
            STAGELOAD_CALL(0x801784F0u, 0x801DA140u)
        }
        STAGELOAD_CALL(0x801784F4u, kTaskRoot)
        r[4] = 9u;
        STAGELOAD_CALL(0x801784FCu, kTaskGroup)
        r[28] = r[3];
        r[3] = 0x28u;
        STAGELOAD_CALL(0x8017850Cu, kNew)
        if (r[3] != 0u) {
            r[4] = r[28];
            STAGELOAD_CALL(0x8017851Cu, 0x800C9518u)
        }
        STAGELOAD_CALL(0x80178520u, kTaskRoot)
        r[4] = 0x10u;
        STAGELOAD_CALL(0x80178528u, kTaskGroup)
        r[28] = r[3];
        r[3] = 0x30u;
        STAGELOAD_CALL(0x80178538u, kNew)
        if (r[3] != 0u) {
            r[4] = r[28];
            r[5] = 0x100000u;
            STAGELOAD_CALL(0x8017854Cu, 0x801D2498u)  // EffectManageTask: the 1 MiB effect heap
        }
        r[3] = kGame;
        if (c.mem_read32(kGame + 0x38u) == 4u || c.mem_read32(kGame + 0x38u) == 5u) {
            r[3] = 0x38u;
            STAGELOAD_CALL(0x80178570u, kNew)
            if (r[3] != 0u) {
                load_single(c, 1u, kKeyNoInputDelay);
                r[4] = r[31];
                STAGELOAD_CALL(0x80178584u, 0x801771ECu)  // TStageKeyNoInput
            }
        }
        STAGELOAD_CALL(0x80178588u, 0x80206868u)  // ScoreData (sync read)
        STAGELOAD_CALL(0x8017858Cu, kTaskRoot)
        r[4] = 0xAu;
        STAGELOAD_CALL(0x80178594u, kTaskGroup)
        STAGELOAD_CALL(0x80178598u, 0x800460C0u)  // LandDispManager
        r[31] = kGame;
        r[29] = c.mem_read32(kGame + 0xACu);
        STAGELOAD_CALL(0x801785A8u, 0x800CBE8Cu)
        load_single(c, 31u, r[3] + r[29] * 0xC0u + 0xB4u);
        c.mem_write32(kGame + 0x74u, double_to_single(c.fpr[31].bits[0]));
        STAGELOAD_CALL(0x801785C4u, 0x8003A868u)
        c.mem_write32(r[3] + 0x180Cu, double_to_single(c.fpr[31].bits[0]));
        STAGELOAD_CALL(0x801785CCu, 0x8003A868u)
        r[3] = c.mem_read32(0x8051E328u + 0x14u);
        STAGELOAD_CALL(0x801785DCu, 0x801D2204u)  // FullScreenShimmerDraw
        STAGELOAD_CALL(0x801785E0u, kTaskRoot)
        r[4] = 0xFu;
        STAGELOAD_CALL(0x801785E8u, kTaskGroup)
        r[28] = r[3];
        STAGELOAD_CALL(0x801785F0u, 0x801E79ACu)  // TargetManager
        r[3] = r[28];
        STAGELOAD_CALL(0x801785F8u, 0x80058B2Cu)  // BulletManager
        STAGELOAD_CALL(0x801785FCu, 0x8006D7D0u)
        r[5] = c.mem_read32(r[31] + 0xACu);
        r[4] = r[28];
        STAGELOAD_CALL(0x80178608u, 0x8016E4ECu)  // MissionManager
        r[3] = r[28];
        STAGELOAD_CALL(0x80178610u, 0x80297B30u)  // PlayerPostManager
        STAGELOAD_CALL(0x80178614u, kTaskRoot)
        r[4] = 3u;
        STAGELOAD_CALL(0x8017861Cu, kTaskGroup)
        c.mem_write8(r[30] + 0x14u, 0u);
        r[29] = kGame;
        r[28] = c.mem_read32(kGame + 0xA8u);
        STAGELOAD_CALL(0x80178634u, 0x8005328Cu)
        r[4] = c.mem_read32(r[31] + 0xACu);
        r[5] = r[28];
        r[6] = c.mem_read8(kGame + 0x124u);
        STAGELOAD_CALL(0x8017864Cu, 0x801D66E0u)  // the sound banks (sync reads through the heap to ARAM)
        if (c.mem_read8(r[30] + 0x29u) != 0u || c.mem_read8(kGame + 0x126u) != 0u) {
            STAGELOAD_CALL(0x80178670u, 0x8005328Cu)
            STAGELOAD_CALL(0x80178674u, 0x801D5218u)
        }
        r[5] = c.mem_read32(r[29] + 0xA8u);
        r[3] = r[1] + 0x28u;
        r[4] = kStageFormat;
        c.cr &= ~0x02000000u;  // crclr cr1eq: no float arguments
        STAGELOAD_CALL(0x80178688u, kSprintf)
        r[3] = 0x74u;
        STAGELOAD_CALL(0x80178690u, kNew)
        r[4] = r[3];
        if (r[3] != 0u) {
            r[4] = r[1] + 0x28u;
            r[5] = 1u;
            STAGELOAD_CALL(0x801786A4u, 0x8004ABF8u)  // the stage font (sync reads)
            r[4] = r[3];
        }
        r[3] = r[1] + 0x20u;
        STAGELOAD_CALL(0x801786B0u, 0x80177EE0u)
        r[3] = r[30] + 0x20u;
        r[4] = r[1] + 0x20u;
        STAGELOAD_CALL(0x801786BCu, 0x80177EA0u)
        r[3] = r[1] + 0x20u;
        r[4] = 0xFFFFFFFFu;
        STAGELOAD_CALL(0x801786C8u, 0x800BA09Cu)
        r[3] = r[1] + 0x18u;
        r[4] = r[30] + 0x20u;
        STAGELOAD_CALL(0x801786D4u, 0x80177E60u)
        STAGELOAD_CALL(0x801786D8u, 0x8010A14Cu)
        r[4] = r[1] + 0x18u;
        STAGELOAD_CALL(0x801786E0u, 0x801FB3CCu)
        r[3] = r[1] + 0x18u;
        r[4] = 0xFFFFFFFFu;
        STAGELOAD_CALL(0x801786ECu, 0x8010A264u)
        r[3] = r[1] + 0x10u;
        r[4] = r[30] + 0x20u;
        STAGELOAD_CALL(0x801786F8u, 0x80177E60u)
        STAGELOAD_CALL(0x801786FCu, 0x801178FCu)
        r[4] = r[1] + 0x10u;
        STAGELOAD_CALL(0x80178704u, 0x802E5EF4u)
        r[3] = r[1] + 0x10u;
        r[4] = 0xFFFFFFFFu;
        STAGELOAD_CALL(0x80178710u, 0x8010A264u)
        STAGELOAD_CALL(0x80178714u, 0x800C9F6Cu)
        r[4] = c.mem_read32(r[29] + 0xA8u);
        r[5] = c.mem_read32(r[31] + 0xACu);
        STAGELOAD_CALL(0x80178720u, 0x800CBC54u)  // set data: setid.bin, layouts, the archive preload (sync reads)
        STAGELOAD_CALL(0x80178724u, 0x80119560u)
        STAGELOAD_CALL(0x80178728u, 0x801A2CFCu)
        STAGELOAD_CALL(0x8017872Cu, 0x800D55D4u)
        STAGELOAD_CALL(0x80178730u, 0x801D0CE0u)
        STAGELOAD_CALL(0x80178734u, 0x80099D20u)
        r[4] = c.mem_read32(r[29] + 0xA8u);
        STAGELOAD_CALL(0x8017873Cu, 0x801CEC6Cu)  // cameras, cam.dat
        STAGELOAD_CALL(0x80178740u, 0x801727C4u)
        r[3] = r[30];
        STAGELOAD_CALL(0x80178748u, 0x80177798u)  // light.bin
        STAGELOAD_CALL(0x8017874Cu, 0x801782ECu)
        STAGELOAD_CALL(0x80178750u, 0x8034C25Cu)
        STAGELOAD_CALL(0x80178754u, 0x801727C4u)
        STAGELOAD_CALL(0x80178758u, 0x801747A0u)  // stage-action task
        STAGELOAD_CALL(0x8017875Cu, 0x800C0794u)  // TGameInfomation (HUD files)
        record_singleton(c);
        r[4] = c.mem_read32(r[29] + 0xA8u);
        r[3] = find_row(c, static_cast<s32>(r[4]));
        if (r[3] != 0u) {
            r[12] = typed_row(r[3])->hooks.build;
            if (r[12] != 0u) {
                STAGELOAD_CALL(0x80178784u, r[12])  // the row's build hook
            }
        }
        STAGELOAD_CALL(0x80178788u, 0x80345228u)
        r[3] = 0x30u;
        STAGELOAD_CALL(0x80178790u, kNew)
        r[28] = r[3];
        if (r[3] != 0u) {
            STAGELOAD_CALL(0x8017879Cu, 0x800461A0u)
            r[4] = c.mem_read32(r[3] + 8u);
            r[3] = r[28];
            r[5] = 0u;
            STAGELOAD_CALL(0x801787B0u, 0x8016AD3Cu)  // TFogSet (the .fog, async)
            r[28] = r[3];
        }
        r[4] = r[28];
        r[3] = r[1] + 8u;
        STAGELOAD_CALL(0x801787C0u, 0x801788C4u)
        r[3] = r[30] + 0x18u;
        r[4] = r[1] + 8u;
        STAGELOAD_CALL(0x801787CCu, 0x80178834u)
        r[3] = r[1] + 8u;
        r[4] = 0xFFFFFFFFu;
        STAGELOAD_CALL(0x801787D8u, 0x80178874u)
        r[3] = r[30];
        r[4] = 1u;
        STAGELOAD_CALL(0x801787E4u, kDatRequest)  // dat.one, async
        if (StageLoadSink* sink = g_sink.load(std::memory_order_acquire); sink != nullptr) {
            sink->on_build_end(current_id(c), static_cast<int>(c.mem_read32(kStageRecord + 4u)));
            if (low_byte(r[3])) sink->on_dat_requested(current_id(c));
        }
        if (low_byte(r[3])) {
            clear_start_floats(c, kZeroF32, true);
            r[3] = kGame + 0x88u;
            STAGELOAD_CALL(0x8017880Cu, 0x80337DC0u)
            r[3] = 1u;
        } else {
            r[3] = 0u;
        }
        {
            const u32 frame = r[1];
            c.fpr[31].bits[1] = single_to_double(c.mem_read32(frame + 0x6Cu));  // psq_l f31 (ps1 survives lfd)
            c.fpr[31].bits[0] = (u64(c.mem_read32(frame + 0x60u)) << 32) | c.mem_read32(frame + 0x64u);  // lfd f31
            for (u32 k = 28; k < 32u; ++k) r[k] = c.mem_read32(frame + 0x50u + 4u * (k - 28u));
            return_from(c, frame, 0x70u);
        }
        return true;
    default:
        c.request_stop(gekko::StopReason::ExecutionFault, "stageload: build entered at an unknown site");
        return false;
    }
}

// ---- 0x80178A48 StageManager::update: r31 the manager, frame 0x10 (r31 at +0xC) ------------------------------------
bool serve_stage_update(Cpu& c, u32 at) {
    u32* r = c.gpr;
    switch (at) {
    case kStageUpdate: {
        const u32 sp = r[1], frame = sp - 0x10u;
        c.mem_write32(frame, sp);
        c.mem_write32(sp + 4u, c.lr);
        r[1] = frame;
        c.mem_write32(frame + 0xCu, r[31]);
        r[31] = r[3];
        const s32 state = static_cast<s32>(c.mem_read32(r[3] + 8u));
        if (state == 1) goto state1;
        if (state == 2) goto state2;
        if (state == 3) goto state3;
        if (state != 0) goto done1;
    }
        STAGELOAD_CALL(0x80178A8Cu, kBuild)
        if (!low_byte(r[3])) {
            c.mem_write32(r[31] + 8u, 1u);
            goto done1;
        }
        c.mem_write32(r[31] + 8u, 2u);
        STAGELOAD_CALL(0x80178AA0u, 0x800BB1D0u)
        c.mem_write32(r[3] + 0x30u, 1u);
        STAGELOAD_CALL(0x80178AACu, kActionController)
        r[4] = 2u;
        r[5] = 0u;
        STAGELOAD_CALL(0x80178AB8u, kActionRequest)  // InitAction
        goto done1;
    state1:
        STAGELOAD_CALL(0x80178ACCu, kRetryDat)
        if (!low_byte(r[3])) goto done1;
        c.mem_write32(r[31] + 8u, 2u);
        STAGELOAD_CALL(0x80178AE0u, 0x800BB1D0u)
        c.mem_write32(r[3] + 0x30u, 1u);
        STAGELOAD_CALL(0x80178AECu, kActionController)
        r[4] = 2u;
        r[5] = 0u;
        STAGELOAD_CALL(0x80178AF8u, kActionRequest)
        goto done1;
    state2:
        STAGELOAD_CALL(0x80178B00u, 0x8017813Cu)  // the stage-action controller
        goto done1;
    state3:
        STAGELOAD_CALL(0x80178B08u, kTeardown)
        STAGELOAD_CALL(0x80178B0Cu, kActionController)
        r[3] = c.mem_read32(r[3] + 0x10u);
        goto done;
    done1:
        r[3] = 1u;
    done: {
        const u32 frame = r[1];
        r[31] = c.mem_read32(frame + 0xCu);
        return_from(c, frame, 0x10u);
        return true;
    }
    default:
        c.request_stop(gekko::StopReason::ExecutionFault, "stageload: StageManager::update entered at an unknown site");
        return false;
    }
}

// ---- 0x80012A30 ResourceManager::update: r31 the manager, frame 0x20 (+0x8 end, +0xC begin, +0x10 the iterator,
//      r31 at +0x1C). pending := 0; each resource whose state (vf +0x14) is not 3 is loaded (vf +0xC) in ascending key
//      order and counted; a failed one (state 4) is retried every pass. ---------------------------------------------
bool serve_resource_update(Cpu& c, u32 at) {
    u32* r = c.gpr;
    switch (at) {
    case kResourceUpdate: {
        const u32 sp = r[1], frame = sp - 0x20u;
        c.mem_write32(frame, sp);
        c.mem_write32(sp + 4u, c.lr);
        r[1] = frame;
        c.mem_write32(frame + 0x1Cu, r[31]);
        r[31] = r[3];
        c.mem_write32(r[3] + 0x10u, 0u);
        r[4] = r[31];
        r[3] = frame + 0xCu;
    }
        STAGELOAD_CALL(0x80012A58u, kMapBegin)
        c.mem_write32(r[1] + 0x10u, c.mem_read32(r[1] + 0xCu));  // 0x80012AE0: the iterator
        for (;;) {
            r[4] = r[31];
            r[3] = r[1] + 8u;
            STAGELOAD_CALL(0x80012ABCu, kMapEnd)
            if (c.mem_read32(r[1] + 0x10u) == c.mem_read32(r[1] + 8u)) break;
            r[3] = c.mem_read32(c.mem_read32(r[1] + 0x10u) + 0x10u);
            r[12] = c.mem_read32(c.mem_read32(r[3]) + 0x14u);
            STAGELOAD_CALL(0x80012A7Cu, r[12])  // state
            if (r[3] != 3u) {
                r[3] = c.mem_read32(c.mem_read32(r[1] + 0x10u) + 0x10u);
                r[12] = c.mem_read32(c.mem_read32(r[3]) + 0xCu);
                STAGELOAD_CALL(0x80012A9Cu, r[12])  // load (synchronous at stage start)
                c.mem_write32(r[31] + 0x10u, c.mem_read32(r[31] + 0x10u) + 1u);
            }
            c.mem_write32(r[1] + 0x10u, ResourceMap{c, r[31]}.next(c.mem_read32(r[1] + 0x10u)));  // 0x80012E90 (a leaf)
        }
        {
            const u32 frame = r[1];
            r[31] = c.mem_read32(frame + 0x1Cu);
            return_from(c, frame, 0x20u);
        }
        return true;
    default:
        c.request_stop(gekko::StopReason::ExecutionFault, "stageload: ResourceManager::update entered at an unknown site");
        return false;
    }
}

// ---- 0x800122A0 ResourceManagerTask::exec(task, f1 dt): frame 0x10, f31 at +8 ----------------------------------------
bool serve_resource_task_exec(Cpu& c, u32 at) {
    u32* r = c.gpr;
    switch (at) {
    case kResourceTaskExec: {
        const u32 sp = r[1], frame = sp - 0x10u;
        c.mem_write32(frame, sp);
        c.mem_write32(sp + 4u, c.lr);
        r[1] = frame;
        const u64 f31 = c.fpr[31].bits[0];
        c.mem_write32(frame + 8u, static_cast<u32>(f31 >> 32));
        c.mem_write32(frame + 0xCu, static_cast<u32>(f31));
        c.fpr[31] = c.fpr[1];  // fmr f31, f1
    }
        STAGELOAD_CALL(0x800122B8u, kResourceSingleton)
        c.fpr[1].bits[0] = c.fpr[31].bits[0];  // fmr f1, f31
        STAGELOAD_CALL(0x800122C0u, kResourceUpdate)
        {
            const u32 frame = r[1];
            c.fpr[31].bits[0] = (u64(c.mem_read32(frame + 8u)) << 32) | c.mem_read32(frame + 0xCu);  // lfd f31
            return_from(c, frame, 0x10u);
        }
        return true;
    default:
        c.request_stop(gekko::StopReason::ExecutionFault, "stageload: ResourceManagerTask::exec entered at an unknown site");
        return false;
    }
}

#undef STAGELOAD_CALL

// Every entry of the resumable owners: the function entry, then each return site.
struct Resumable {
    u32 address;
    const char* name;
    bool (*serve)(Cpu&, u32);
};
const Resumable kResumable[] = {
    {kBuild, "StageManager::build", serve_build},
    {kStageUpdate, "StageManager::update", serve_stage_update},
    {kResourceUpdate, "ResourceManager::update", serve_resource_update},
    {kResourceTaskExec, "ResourceManagerTask::exec", serve_resource_task_exec},
};
// The return sites (owner entries) of each resumable function, as its `case` labels list them.
const u32 kBuildSites[] = {
    0x801783F4u, 0x801783FCu, 0x80178400u, 0x80178408u, 0x80178418u, 0x80178428u, 0x80178430u, 0x80178444u, 0x8017844Cu,
    0x80178454u, 0x8017845Cu, 0x801784C0u, 0x801784C4u, 0x801784CCu, 0x801784D4u, 0x801784D8u, 0x801784E0u, 0x801784F0u,
    0x801784F4u, 0x801784FCu, 0x8017850Cu, 0x8017851Cu, 0x80178520u, 0x80178528u, 0x80178538u, 0x8017854Cu, 0x80178570u,
    0x80178584u, 0x80178588u, 0x8017858Cu, 0x80178594u, 0x80178598u, 0x801785A8u, 0x801785C4u, 0x801785CCu, 0x801785DCu,
    0x801785E0u, 0x801785E8u, 0x801785F0u, 0x801785F8u, 0x801785FCu, 0x80178608u, 0x80178610u, 0x80178614u, 0x8017861Cu,
    0x80178634u, 0x8017864Cu, 0x80178670u, 0x80178674u, 0x80178688u, 0x80178690u, 0x801786A4u, 0x801786B0u, 0x801786BCu,
    0x801786C8u, 0x801786D4u, 0x801786D8u, 0x801786E0u, 0x801786ECu, 0x801786F8u, 0x801786FCu, 0x80178704u, 0x80178710u,
    0x80178714u, 0x80178720u, 0x80178724u, 0x80178728u, 0x8017872Cu, 0x80178730u, 0x80178734u, 0x8017873Cu, 0x80178740u,
    0x80178748u, 0x8017874Cu, 0x80178750u, 0x80178754u, 0x80178758u, 0x8017875Cu, 0x80178784u, 0x80178788u, 0x80178790u,
    0x8017879Cu, 0x801787B0u, 0x801787C0u, 0x801787CCu, 0x801787D8u, 0x801787E4u, 0x8017880Cu};
const u32 kStageUpdateSites[] = {0x80178A8Cu, 0x80178AA0u, 0x80178AACu, 0x80178AB8u, 0x80178ACCu, 0x80178AE0u,
                                 0x80178AECu, 0x80178AF8u, 0x80178B00u, 0x80178B08u, 0x80178B0Cu};
const u32 kResourceUpdateSites[] = {0x80012A58u, 0x80012ABCu, 0x80012A7Cu, 0x80012A9Cu};
const u32 kResourceTaskSites[] = {0x800122B8u, 0x800122C0u};
