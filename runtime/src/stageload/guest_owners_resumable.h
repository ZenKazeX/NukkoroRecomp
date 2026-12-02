// Included once, by guest_owners.cpp (inside its anonymous namespace), after guest_owners_continuable.h: every other
// installed owner that calls guest code, in the same resumable form (STAGELOAD_CALL at every call, each return site an
// owner entry). A callee may leave to the dispatcher anywhere - a synchronous read yields, the task walker run by a
// Scene reset (0x801EB624) or by a kill can hand the CPU back, a translated callee can miss - and guest_call cannot
// cross that (found live: StageManager::teardown's Scene reset on leaving stage 402, ds-integration step 7). So no
// installed owner makes a nested guest_call any more: each keeps the original's frame and working registers at every
// call and returns when the callee leaves; the dispatcher later returns into the site's entry, which resumes it.
//
// Each function is one `switch` over its resume sites; nothing is held in a C++ local across a call. The frame is r1.

u32 enter_frame(Cpu& c, u32 size) {
    const u32 sp = c.gpr[1], frame = sp - size;
    c.mem_write32(frame, sp);
    c.mem_write32(sp + 4u, c.lr);
    c.gpr[1] = frame;
    return frame;
}
void save_regs(Cpu& c, u32 at, u32 first) {
    for (u32 k = first; k < 32u; ++k) c.mem_write32(at + 4u * (k - first), c.gpr[k]);
}
// lmw / lwz of the saved registers, LR from the caller's frame, r1 back: the original's epilogue.
bool epilogue(Cpu& c, u32 size, u32 first, u32 at) {
    const u32 frame = c.gpr[1];
    for (u32 k = first; k < 32u; ++k) c.gpr[k] = c.mem_read32(frame + at + 4u * (k - first));
    return_from(c, frame, size);
    return true;
}
bool unknown_site(Cpu& c, const char* owner) {
    c.request_stop(gekko::StopReason::ExecutionFault, std::string("stageload: ") + owner + " entered at an unknown site");
    return false;
}

// ---- ResourceManager -------------------------------------------------------------------------------------------------

// 0x8001299C(rm, key, resource): frame 0x30, r31 = rm (+0x2C). 0 when the key is taken, else 1; every add is pending.
bool serve_resource_add(Cpu& c, u32 at) {
    u32* r = c.gpr;
    switch (at) {
    case kResourceKeyAdd:
        enter_frame(c, 0x30u);
        save_regs(c, r[1] + 0x2Cu, 31u);
        r[31] = r[3];
        c.mem_write32(r[1] + 8u, r[4]);
        c.mem_write32(r[1] + 0xCu, r[5]);
        r[4] = r[31];
        r[3] = r[1] + 0x10u;
        STAGELOAD_CALL(0x800129C4u, kMapEnd)
        r[4] = r[31];
        r[3] = r[1] + 0x14u;
        r[5] = r[1] + 8u;
        STAGELOAD_CALL(0x800129D4u, kMapFind)
        if (c.mem_read32(r[1] + 0x14u) != c.mem_read32(r[1] + 0x10u)) {
            r[3] = 0u;
            return epilogue(c, 0x30u, 31u, 0x2Cu);
        }
        c.mem_write32(r[1] + 0x18u, c.mem_read32(r[1] + 8u));  // 0x80012988: the pair {key, resource}
        c.mem_write32(r[1] + 0x1Cu, c.mem_read32(r[1] + 0xCu));
        r[4] = r[31];
        r[3] = r[1] + 0x20u;
        r[5] = r[1] + 0x18u;
        STAGELOAD_CALL(0x80012A0Cu, kMapInsert)
        c.mem_write32(r[31] + 0x10u, c.mem_read32(r[31] + 0x10u) + 1u);
        r[3] = 1u;
        return epilogue(c, 0x30u, 31u, 0x2Cu);
    default:
        return unknown_site(c, "ResourceManager::add");
    }
}

// 0x800128D8(rm, resource): frame 0x40, r28..r31 at +0x30: r28 = rm, r29 = the try, r30 = the base, r31 = the key.
bool serve_resource_add_dynamic(Cpu& c, u32 at) {
    u32* r = c.gpr;
    switch (at) {
    case kResourceKeyDynamic:
        enter_frame(c, 0x40u);
        save_regs(c, r[1] + 0x30u, 28u);
        r[28] = r[3];
        r[29] = 0u;
        c.mem_write32(r[1] + 8u, r[4]);
        r[30] = c.mem_read32(r[3] + 0x14u);
        for (;;) {
            r[4] = r[28];
            r[3] = r[1] + 0x10u;
            STAGELOAD_CALL(0x80012904u, kMapEnd)
            r[31] = r[30] + r[29];
            r[4] = r[28];
            c.mem_write32(r[1] + 0x14u, r[31]);
            r[3] = r[1] + 0x18u;
            r[5] = r[1] + 0x14u;
            STAGELOAD_CALL(0x8001291Cu, kMapFind)
            if (c.mem_read32(r[1] + 0x18u) == c.mem_read32(r[1] + 0x10u)) {
                c.mem_write32(r[1] + 0xCu, r[31]);
                c.mem_write32(r[1] + 0x1Cu, c.mem_read32(r[1] + 0xCu));  // 0x80012988: the pair {key, resource}
                c.mem_write32(r[1] + 0x20u, c.mem_read32(r[1] + 8u));
                r[4] = r[28];
                r[3] = r[1] + 0x24u;
                r[5] = r[1] + 0x1Cu;
                STAGELOAD_CALL(0x80012950u, kMapInsert)
                c.mem_write32(r[28] + 0x10u, c.mem_read32(r[28] + 0x10u) + 1u);
                r[3] = r[31];
                return epilogue(c, 0x40u, 28u, 0x30u);
            }
            r[29] += 1u;
            if (static_cast<s32>(r[29]) >= 100) break;
        }
        r[3] = 0xFFFFFFFFu;
        return epilogue(c, 0x40u, 28u, 0x30u);
    default:
        return unknown_site(c, "ResourceManager::addDynamic");
    }
}

// 0x800127F8(rm, key): frame 0x20, r30 = rm, r31 = the node (+0x18). Unload (vf +0x10), delete (vf +8, 1), erase.
bool serve_resource_remove(Cpu& c, u32 at) {
    u32* r = c.gpr;
    switch (at) {
    case kResourceKeyRemove:
        enter_frame(c, 0x20u);
        save_regs(c, r[1] + 0x18u, 30u);
        r[30] = r[3];
        c.mem_write32(r[1] + 8u, r[4]);
        r[3] = r[1] + 0x10u;
        r[4] = r[30];
        r[5] = r[1] + 8u;
        STAGELOAD_CALL(0x80012820u, kMapFind)
        r[31] = c.mem_read32(r[1] + 0x10u);
        r[4] = r[30];
        r[3] = r[1] + 0xCu;
        STAGELOAD_CALL(0x80012830u, kMapEnd)
        if (r[31] != c.mem_read32(r[1] + 0xCu)) {
            r[3] = c.mem_read32(r[31] + 0x10u);
            r[12] = c.mem_read32(c.mem_read32(r[3]) + 0x10u);
            STAGELOAD_CALL(0x80012850u, r[12])  // unload
            r[3] = c.mem_read32(r[31] + 0x10u);
            if (r[3] != 0u) {
                r[12] = c.mem_read32(c.mem_read32(r[3]) + 8u);
                r[4] = 1u;
                STAGELOAD_CALL(0x80012870u, r[12])  // delete
            }
            r[3] = r[30];
            r[4] = r[1] + 8u;
            STAGELOAD_CALL(0x8001287Cu, kMapErase)
        }
        return epilogue(c, 0x20u, 30u, 0x18u);
    default:
        return unknown_site(c, "ResourceManager::remove");
    }
}

// ---- TStageInitalizeTask -------------------------------------------------------------------------------------------

// 0x80177684(task, group, flags): frame 0x10, r30 = task, r31 = flags (+8).
bool serve_init_ctor(Cpu& c, u32 at) {
    u32* r = c.gpr;
    switch (at) {
    case kInitCtor:
        enter_frame(c, 0x10u);
        save_regs(c, r[1] + 8u, 30u);
        r[30] = r[3];
        r[31] = r[5];
        STAGELOAD_CALL(0x801776A0u, kTaskBaseCtor)  // (task, group in r4)
        c.mem_write32(r[30] + 0x18u, kInitTaskVtable);
        c.mem_write32(r[30], c.mem_read32(kTaskDefaultName));
        c.mem_write32(r[30] + kInitFlags, r[31]);
        c.mem_write8(r[30] + kInitPointSet, 0u);
        c.mem_write32(r[30] + kInitSettle, 0u);
        // B49 (SHADOW_SL_READ_PAUSE_COUNTDOWN): 30 unless the switch gives another count.
        c.mem_write32(r[30] + kInitCountdown, static_cast<u32>(sw::is_alt(sw::B49) ? sw::value(sw::B49) : kReadPausePasses));
        record_flag20(c, kStageRecord, 1u);  // 0x80203C80, a leaf
        c.mem_write16(r[30] + 4u, static_cast<u16>(c.mem_read16(r[30] + 4u) | 0x100u));  // runs while paused
        r[3] = r[30];
        return epilogue(c, 0x10u, 30u, 8u);
    default:
        return unknown_site(c, "TStageInitalizeTask::ctor");
    }
}

// 0x801773CC(task, start): frame 0x10, r30 (the second player's character) / r31 = start (+8). See RE 06 2.3.
bool serve_init_blocks_ready(Cpu& c, u32 at) {
    u32* r = c.gpr;
    switch (at) {
    case kInitBlocksReady:
        enter_frame(c, 0x10u);
        save_regs(c, r[1] + 8u, 30u);
        r[31] = r[4];
        r[4] = c.mem_read32(kBlockManage);
        if (r[4] == 0u || c.mem_read8(r[4] + 0x979u) == 0u || c.mem_read8(r[4] + 0x978u) != 0u ||
            c.mem_read32(r[4] + 0x40u) != 0u) {
            r[3] = 0u;
            return epilogue(c, 0x10u, 30u, 8u);
        }
        if (sw::tracing(sw::B55)) sw::trace_line(sw::B55, "blocks ready (start=%u)", r[31] & 0xFFu);
        if ((r[31] & 0xFFu) == 1u) {
            record_singleton(c);
            if ((row_flags(c, find_row(c, static_cast<s32>(c.mem_read32(kStageRecord)))) & kFlagTwoPlayers) == 0u) {
                r[3] = 0xEu;
                r[4] = 0u;
                r[5] = 0u;
                STAGELOAD_CALL(0x80177454u, kCreatePlayer)
            } else {
                r[3] = c.mem_read32(kGame + 0x13Cu);
                r[30] = c.mem_read32(kGame + 0x140u);
                if (static_cast<s32>(r[3]) > 0x13 || static_cast<s32>(r[3]) < 0xE) r[3] = 0xEu;
                if (static_cast<s32>(r[30]) > 0x13 || static_cast<s32>(r[30]) < 0xE) r[30] = 0xEu;
                r[4] = 0u;
                r[5] = 0u;
                STAGELOAD_CALL(0x8017749Cu, kCreatePlayer)
                r[3] = r[30];
                r[4] = 1u;
                r[5] = 1u;
                STAGELOAD_CALL(0x801774ACu, kCreatePlayer)
            }
            r[3] = r[31];
            STAGELOAD_CALL(0x801774B4u, kPlacePlayers)
        }
        record_singleton(c);
        r[3] = find_row(c, -1);
        if (r[3] != 0u && (row_flags(c, r[3]) & kFlagFinalBoss) != 0u) {
            r[3] = c.mem_read32(kFinalBossArg);
            STAGELOAD_CALL(0x801774DCu, kFinalBossAttach)
        }
        r[3] = c.mem_read32(kBlockManage);
        r[4] = 0u;
        STAGELOAD_CALL(0x801774F0u, kBlockSetPoint)
        r[3] = 1u;
        return epilogue(c, 0x10u, 30u, 8u);
    default:
        return unknown_site(c, "TStageInitalizeTask::blocksReady");
    }
}

// 0x80177510(task): TStageInitalizeTask exec. Frame 0x10, r31 = task (+0xC).
bool serve_init_update(Cpu& c, u32 at) {
    u32* r = c.gpr;
    switch (at) {
    case kInitUpdate:
        enter_frame(c, 0x10u);
        save_regs(c, r[1] + 0xCu, 31u);
        r[31] = r[3];
        // The read pause (set by StageManager's ctor) lifts in the 30th update: the countdown is decremented first.
        c.mem_write32(r[31] + kInitCountdown, c.mem_read32(r[31] + kInitCountdown) - 1u);
        if (c.mem_read32(r[31] + kInitCountdown) == 0u) {
            if (sw::tracing(sw::B49)) sw::trace_line(sw::B49, "task=0x%08X read pause lifted", r[31]);
            r[3] = 0u;
            STAGELOAD_CALL(0x80177544u, kReadPause)
        }
        if (c.mem_read8(r[31] + kInitPointSet) == 0u && (c.mem_read32(r[31] + kInitFlags) & 3u) != 0u) {
            if (c.mem_read32(kBlockManage) == 0u) return epilogue(c, 0x10u, 31u, 0xCu);
            STAGELOAD_CALL(0x80177570u, kStartData)
            r[4] = 0u;
            STAGELOAD_CALL(0x80177578u, kStartPoint)
            for (u32 k = 0; k < 12u; k += 4u) c.mem_write32(r[31] + kInitPoint + k, c.mem_read32(r[3] + k));  // 0x800091D0
            r[4] = r[31] + kInitPoint;
            r[3] = c.mem_read32(kBlockManage);
            STAGELOAD_CALL(0x80177598u, kBlockSetPoint)
            r[3] = c.mem_read32(kBlockManage);
            STAGELOAD_CALL(0x801775A8u, kBlockForceFlip)
            c.mem_write8(r[31] + kInitPointSet, 1u);
            if (sw::tracing(sw::B50))
                sw::trace_line(sw::B50, "task=0x%08X start point %08X %08X %08X, flip forced", r[31],
                               c.mem_read32(r[31] + kInitPoint), c.mem_read32(r[31] + kInitPoint + 4u),
                               c.mem_read32(r[31] + kInitPoint + 8u));
        }
        if ((c.mem_read32(r[31] + kInitFlags) & 1u) != 0u) {
            r[3] = r[31];
            r[4] = 1u;
            STAGELOAD_CALL(0x801775D0u, kInitBlocksReady)
            if (low_byte(r[3])) c.mem_write32(r[31] + kInitFlags, c.mem_read32(r[31] + kInitFlags) & ~1u);
        }
        if ((c.mem_read32(r[31] + kInitFlags) & 2u) != 0u) {
            r[3] = r[31];
            r[4] = 0u;
            STAGELOAD_CALL(0x801775FCu, kInitBlocksReady)
            if (low_byte(r[3])) c.mem_write32(r[31] + kInitFlags, c.mem_read32(r[31] + kInitFlags) & ~2u);
        }
        if (c.mem_read32(r[31] + kInitFlags) != 0u) return epilogue(c, 0x10u, 31u, 0xCu);
        c.mem_write32(r[31] + kInitSettle, c.mem_read32(r[31] + kInitSettle) + 1u);
        // B60 (SHADOW_SL_INIT_SETTLE): 3 unless the switch gives another count.
        if (static_cast<s32>(c.mem_read32(r[31] + kInitSettle)) < (sw::is_alt(sw::B60) ? sw::value(sw::B60) : kSettleUpdates))
            return epilogue(c, 0x10u, 31u, 0xCu);
        if (sw::tracing(sw::B60)) sw::trace_line(sw::B60, "task=0x%08X init done (0x805F0CC8 = 1)", r[31]);  // liveness-roots: value-only
        r[3] = c.mem_read32(kCurrentManager);  // 0x801780C8, a leaf
        if (r[3] != 0u) {
            c.mem_write8(r[3] + 0x14u, 1u);  // StageManager "init done"
            STAGELOAD_CALL(0x8017764Cu, kNowLoadingClose)
            STAGELOAD_CALL(0x80177650u, kLoadingHolder)
            STAGELOAD_CALL(0x80177654u, kLoadingA)
            STAGELOAD_CALL(0x80177658u, kLoadingHolder)
            STAGELOAD_CALL(0x8017765Cu, kLoadingB)
        }
        c.mem_write32(kInitDone, 1u);
        c.mem_write16(r[31] + 4u, static_cast<u16>(c.mem_read16(r[31] + 4u) | 1u));  // the task ends
        return epilogue(c, 0x10u, 31u, 0xCu);
    default:
        return unknown_site(c, "TStageInitalizeTask::exec");
    }
}

// ---- StageManager ----------------------------------------------------------------------------------------------------

// 0x80177868(manager, async): frame 0x30, r29 = manager, r30 = async, r31 = 0x804C6D80 (+0x24).
bool serve_dat_request(Cpu& c, u32 at) {
    u32* r = c.gpr;
    switch (at) {
    case kDatRequest:
        enter_frame(c, 0x30u);
        save_regs(c, r[1] + 0x24u, 29u);
        r[5] = c.mem_read32(kStageRecord);
        r[29] = r[3];
        r[31] = kDatStrings;
        r[30] = r[4];
        c.mem_write32(kPtpBuffer, 0u);
        c.mem_write32(kPtpObject, 0u);
        c.mem_write32(kDatOne, 0u);
        r[3] = r[1] + 8u;
        r[4] = r[31] + 0xECu;
        r[6] = r[5];
        c.cr &= ~0x02000000u;
        STAGELOAD_CALL(0x801778B8u, kSprintf)
        r[3] = 0x58u;
        STAGELOAD_CALL(0x801778C0u, kNew)
        if (r[3] != 0u) {
            r[4] = 0u;
            r[5] = 0u;
            STAGELOAD_CALL(0x801778D4u, 0x8004CFD8u)  // the ONE object
        }
        c.mem_write32(kDatOne, r[3]);
        if (r[3] == 0u) return epilogue(c, 0x30u, 29u, 0x24u);
        if (low_byte(r[30])) {
            r[3] = r[31] + 0x104u;
            r[4] = r[1] + 8u;
            c.cr &= ~0x02000000u;
            STAGELOAD_CALL(0x80177904u, kOSReport)
            r[3] = c.mem_read32(kDatOne);
            r[4] = r[1] + 8u;
            r[5] = 0x80177964u;  // the completion callback
            r[6] = r[29];
            r[7] = 0u;
            r[8] = 0u;
            STAGELOAD_CALL(0x80177924u, 0x8004CC94u)  // async open (TBGRead)
            return epilogue(c, 0x30u, 29u, 0x24u);
        }
        r[3] = r[31] + 0x118u;
        r[4] = r[1] + 8u;
        c.cr &= ~0x02000000u;
        STAGELOAD_CALL(0x80177938u, kOSReport)
        r[3] = c.mem_read32(kDatOne);
        r[4] = r[1] + 8u;
        STAGELOAD_CALL(0x80177944u, 0x8004CE1Cu)  // synchronous open (no caller of the game takes this branch)
        r[3] = r[29];
        STAGELOAD_CALL(0x8017794Cu, 0x80177964u)
        r[3] = 1u;
        return epilogue(c, 0x30u, 29u, 0x24u);
    default:
        return unknown_site(c, "StageManager::requestDat");
    }
}

// 0x8017837C(manager): frame 0x10, nothing saved. StageManager state 1.
bool serve_retry_dat(Cpu& c, u32 at) {
    u32* r = c.gpr;
    switch (at) {
    case kRetryDat:
        enter_frame(c, 0x10u);
        r[4] = 1u;
        STAGELOAD_CALL(0x80178390u, kDatRequest)
        if (low_byte(r[3])) {
            clear_start_floats(c, kZeroF32, true);
            r[3] = kGame + 0x88u;
            STAGELOAD_CALL(0x801783B8u, 0x80337DC0u)
            r[3] = 1u;
        } else {
            r[3] = 0u;
        }
        return epilogue(c, 0x10u, 32u, 0u);
    default:
        return unknown_site(c, "StageManager::retryDat");
    }
}

// 0x801781B8(manager): the teardown (StageManager state 3). Frame 0x10, r30 = manager, r31 = the stage id (+8).
bool serve_teardown(Cpu& c, u32 at) {
    u32* r = c.gpr;
    switch (at) {
    case kTeardown:
        enter_frame(c, 0x10u);
        save_regs(c, r[1] + 8u, 30u);
        r[30] = r[3];
        r[31] = c.mem_read32(kStageRecord);
        if (StageLoadSink* sink = g_sink.load(std::memory_order_acquire); sink != nullptr)
            sink->on_teardown(static_cast<s32>(r[31]));
        record_singleton(c);
        r[3] = find_row(c, static_cast<s32>(r[31]));
        if (r[3] != 0u) {
            r[12] = typed_row(r[3])->hooks.teardown;
            if (r[12] != 0u) {
                STAGELOAD_CALL(0x80178200u, r[12])  // the row's teardown hook
            }
        }
        STAGELOAD_CALL(0x80178204u, 0x803451D4u)
        STAGELOAD_CALL(0x80178208u, 0x80117960u)
        STAGELOAD_CALL(0x8017820Cu, 0x80178358u)
        STAGELOAD_CALL(0x80178210u, 0x801178FCu)
        STAGELOAD_CALL(0x80178214u, 0x802E5ED0u)
        STAGELOAD_CALL(0x80178218u, 0x8010A14Cu)
        STAGELOAD_CALL(0x8017821Cu, 0x801FB30Cu)
        STAGELOAD_CALL(0x80178220u, 0x80013BC4u)
        STAGELOAD_CALL(0x80178224u, 0x8004FFDCu)
        STAGELOAD_CALL(0x80178228u, 0x800C0770u)  // TGameInfomation kill
        STAGELOAD_CALL(0x8017822Cu, 0x801727C4u)
        STAGELOAD_CALL(0x80178230u, 0x8017479Cu)
        STAGELOAD_CALL(0x80178234u, 0x8005328Cu)
        r[4] = c.mem_read8(kGame + 0x124u);
        STAGELOAD_CALL(0x80178244u, 0x801D64FCu)  // the sound banks out
        STAGELOAD_CALL(0x80178248u, 0x80206818u)  // ScoreData free
        STAGELOAD_CALL(0x8017824Cu, 0x80099B58u)
        STAGELOAD_CALL(0x80178250u, 0x801DA1A0u)
        STAGELOAD_CALL(0x80178254u, 0x8004604Cu)  // LandDispManager kill
        STAGELOAD_CALL(0x80178258u, kTaskRoot)
        STAGELOAD_CALL(0x8017825Cu, kTaskSceneReset)  // the Scene subtree deleted by the task walker
        STAGELOAD_CALL(0x80178260u, 0x800DE308u)
        STAGELOAD_CALL(0x80178264u, 0x801DD048u)
        r[3] = 0u;
        STAGELOAD_CALL(0x8017826Cu, 0x801D30B4u)  // effect slot 0 back to its boot reference
        r[3] = 3u;
        STAGELOAD_CALL(0x80178274u, 0x801D30B4u)  // effect slot 3 unloads
        STAGELOAD_CALL(0x80178278u, 0x80119560u)
        STAGELOAD_CALL(0x8017827Cu, 0x801A28FCu)
        STAGELOAD_CALL(0x80178280u, 0x800C9F6Cu)
        STAGELOAD_CALL(0x80178284u, 0x800CBC08u)  // set data release (resource keys)
        STAGELOAD_CALL(0x80178288u, 0x80021B08u)
        STAGELOAD_CALL(0x8017828Cu, 0x800C8F68u)
        r[3] = r[30];
        STAGELOAD_CALL(0x80178294u, 0x80177848u)  // PATH.PTP
        r[3] = r[30];
        STAGELOAD_CALL(0x8017829Cu, 0x80177760u)  // light
        STAGELOAD_CALL(0x801782A0u, 0x801782ECu)
        STAGELOAD_CALL(0x801782A4u, 0x8034C1ECu)
        STAGELOAD_CALL(0x801782A8u, 0x80412764u)  // motion-clip purge
        c.mem_write8(r[30] + 0x14u, 0u);
        r[3] = c.mem_read32(kDatOne);
        if (r[3] != 0u) {
            r[4] = 1u;
            STAGELOAD_CALL(0x801782C4u, 0x8004CF90u)  // the dat.one ONE object
            c.mem_write32(kDatOne, 0u);
        }
        STAGELOAD_CALL(0x801782D0u, kActionController)
        STAGELOAD_CALL(0x801782D4u, 0x801748E8u)  // action 1
        r[3] = 1u;
        return epilogue(c, 0x10u, 30u, 8u);
    default:
        return unknown_site(c, "StageManager::teardown");
    }
}

// 0x80178C2C(manager, stage id, mode): frame 0x20, r28 = manager, r29 = id, r30 = mode, r31 = G+0xA8 (+0x10).
bool serve_manager_ctor(Cpu& c, u32 at) {
    u32* r = c.gpr;
    switch (at) {
    case kManagerCtor:
        enter_frame(c, 0x20u);
        save_regs(c, r[1] + 0x10u, 28u);
        r[29] = r[4];
        r[28] = r[3];
        r[30] = r[5];
        r[4] = 1u;
        STAGELOAD_CALL(0x80178C50u, 0x802D2AB8u)  // phase-object base
        c.mem_write32(r[28], 0x8052CF0Cu);
        c.mem_write32(r[28] + 8u, 0u);
        c.mem_write32(r[28] + 0x18u, 0u);  // 0x80178D24: the TFogSet holder, empty
        c.mem_write32(r[28] + 0x1Cu, 0u);
        r[3] = r[28] + 0x20u;
        STAGELOAD_CALL(0x80178C74u, 0x80177CD0u)  // the font holder
        c.mem_write8(r[28] + 0x28u, 1u);
        c.mem_write8(r[28] + 0x29u, static_cast<u8>(r[30]));
        r[3] = 1u;
        STAGELOAD_CALL(0x80178C88u, kReadPause)  // background reads paused from here
        c.mem_write8(r[28] + 0xCu, 0u);
        r[31] = kStageRecord;
        r[4] = r[29];
        r[3] = r[31];
        STAGELOAD_CALL(0x80178CA8u, kRecordSet)
        c.mem_write8(r[28] + 0x14u, 0u);
        c.mem_write32(kCurrentManager, r[28]);
        c.mem_write8(mode_singleton(c), static_cast<u8>(r[30]));
        if (c.mem_read8(kGame + 0x126u) != 0u || low_byte(r[30])) {
            r[3] = 0xFFFFFFFFu;
            STAGELOAD_CALL(0x80178CE0u, 0x802BF08Cu)  // the loading screen, no stage title
        } else {
            r[3] = c.mem_read32(r[31]);
            STAGELOAD_CALL(0x80178CECu, 0x802BF08Cu)
        }
        STAGELOAD_CALL(0x80178CF0u, kActionController)
        STAGELOAD_CALL(0x80178CF4u, 0x801762FCu)
        c.mem_write32(r[28] + 8u, 0u);
        STAGELOAD_CALL(0x80178D00u, 0x8003AEB8u)  // TBlockManage globals reset (area 03)
        STAGELOAD_CALL(0x80178D04u, 0x8004427Cu)
        load_single(c, 1u, kZeroF32);
        STAGELOAD_CALL(0x80178D0Cu, 0x80044670u)
        r[3] = r[28];
        return epilogue(c, 0x20u, 28u, 0x10u);
    default:
        return unknown_site(c, "StageManager::ctor");
    }
}

// 0x80178B38(manager): StageManager vf +0x10, end requested. Frame 0x10, r30 = manager, r31 = the holder (+8).
bool serve_request_end(Cpu& c, u32 at) {
    u32* r = c.gpr;
    switch (at) {
    case kRequestEnd:
        enter_frame(c, 0x10u);
        save_regs(c, r[1] + 8u, 30u);
        r[30] = r[3];
        STAGELOAD_CALL(0x80178B50u, kActionController)
        c.mem_write32(r[3] + 0x10u, 2u);
        STAGELOAD_CALL(0x80178B5Cu, 0x800BB1D0u)
        r[31] = r[3];
        STAGELOAD_CALL(0x80178B64u, 0x801E3238u)
        r[3] = r[31];
        STAGELOAD_CALL(0x80178B6Cu, 0x801E31ECu)  // tree-pause resume request (applied after the walk)
        c.mem_write32(r[31] + 0x30u, 0u);
        c.mem_write8(r[30] + 0xCu, 1u);
        return epilogue(c, 0x10u, 30u, 8u);
    default:
        return unknown_site(c, "StageManager::requestEnd");
    }
}

// ---- RestartAction 0x802062AC / ContinueAction 0x802046BC ------------------------------------------------------------
// action +4 state, +8 countdown; frame 0x60, r30 (the player loop) / r31 (the action; in state 2 the new init task) at
// +0x58. State 0 waits for 0x80044E38 == 1, resets the stage objects; state 1 (after the countdown) places the players
// and rebuilds their two holders; state 2 (after the countdown) creates a new TStageInitalizeTask(flags 2) under group 3
// (Scene) - no file is read - and runs the row's restart (+0x14) / continue (+0x10) hook.

// The copy the actions make of the 0x10-byte record 0x8042F084 filled at sp+0x30, into sp+0x40, with byte +0 cleared.
void copy_effect_record(Cpu& c) {
    const u32 sp = c.gpr[1];
    const u32 b0 = c.mem_read8(sp + 0x30u), b1 = c.mem_read8(sp + 0x31u);
    c.mem_write8(sp + 0x40u, static_cast<u8>(b0));
    const u32 w34 = c.mem_read32(sp + 0x34u), w38 = c.mem_read32(sp + 0x38u), w3c = c.mem_read32(sp + 0x3Cu);
    c.mem_write8(sp + 0x41u, static_cast<u8>(b1));
    c.mem_write32(sp + 0x44u, w34);
    c.mem_write32(sp + 0x48u, w38);
    c.mem_write32(sp + 0x4Cu, w3c);
    c.mem_write8(sp + 0x40u, 0u);
    c.gpr[3] = w3c;
}
// The countdown of states 1 and 2: +8 decremented; the state's work runs when it was already below 0.
bool countdown_expired(Cpu& c, u32 action) {
    const s32 before = static_cast<s32>(c.mem_read32(action + 8u));
    c.mem_write32(action + 8u, static_cast<u32>(before - 1));
    return before < 0;
}

bool serve_restart(Cpu& c, u32 at) {
    u32* r = c.gpr;
    switch (at) {
    case kRestartUpdate:
        enter_frame(c, 0x60u);
        save_regs(c, r[1] + 0x58u, 30u);
        r[31] = r[3];
        switch (static_cast<s32>(c.mem_read32(r[3] + 4u))) {
        case 0: break;
        case 1: goto state1;
        case 2: goto state2;
        default: goto done;
        }
        STAGELOAD_CALL(0x802062ECu, 0x80044E38u)
        if (r[3] != 1u) goto done;
        STAGELOAD_CALL(0x802062F8u, 0x8010A14Cu)
        STAGELOAD_CALL(0x802062FCu, 0x801FAEF4u)
        STAGELOAD_CALL(0x80206300u, 0x800C9F6Cu)
        STAGELOAD_CALL(0x80206304u, 0x800CBBC8u)
        STAGELOAD_CALL(0x80206308u, 0x8006F87Cu)
        STAGELOAD_CALL(0x8020630Cu, 0x80074DDCu)
        STAGELOAD_CALL(0x80206310u, 0x800A35D8u)
        STAGELOAD_CALL(0x80206314u, 0x8042659Cu)
        STAGELOAD_CALL(0x80206318u, 0x800A35D8u)
        r[4] = r[3];
        r[3] = r[1] + 0x30u;
        STAGELOAD_CALL(0x80206324u, 0x8042F084u)
        copy_effect_record(c);
        STAGELOAD_CALL(0x80206358u, 0x800A35D8u)
        r[4] = r[1] + 0x40u;
        STAGELOAD_CALL(0x80206360u, 0x8042F0E8u)
        c.mem_write32(r[31] + 8u, 2u);
        c.mem_write32(r[31] + 4u, 1u);
        goto done;
    state1:
        if (!countdown_expired(c, r[31])) goto done;
        STAGELOAD_CALL(0x8020638Cu, kStartData)
        r[4] = 0u;
        STAGELOAD_CALL(0x80206394u, kStartReset)
        r[3] = 0u;
        STAGELOAD_CALL(0x8020639Cu, kPlacePlayers)
        r[30] = 0u;
        for (;;) {
            STAGELOAD_CALL(0x802063A4u, kLoadingHolder)
            r[4] = r[3];
            r[5] = r[30];
            r[3] = r[1] + 0x18u;
            STAGELOAD_CALL(0x802063B4u, 0x800A8F5Cu)
            r[3] = r[1] + 0x28u;
            r[4] = r[1] + 0x18u;
            STAGELOAD_CALL(0x802063C0u, 0x800520B0u)
            r[3] = r[1] + 0x18u;
            r[4] = 0xFFFFFFFFu;
            STAGELOAD_CALL(0x802063CCu, 0x80051CFCu)
            r[3] = r[1] + 0x10u;
            r[4] = r[1] + 0x28u;
            STAGELOAD_CALL(0x802063D8u, 0x8005223Cu)
            r[3] = r[1] + 0x20u;
            r[4] = r[1] + 0x10u;
            STAGELOAD_CALL(0x802063E4u, 0x800521ACu)
            r[3] = r[1] + 0x10u;
            r[4] = 0xFFFFFFFFu;
            STAGELOAD_CALL(0x802063F0u, 0x800521ECu)
            if (c.mem_read32(r[1] + 0x20u) != 0u) {
                r[3] = r[1] + 8u;
                r[4] = r[1] + 0x20u;
                STAGELOAD_CALL(0x80206408u, 0x80206534u)
                r[3] = r[1] + 8u;
                STAGELOAD_CALL(0x80206410u, 0x800B82E0u)
                r[3] = r[1] + 8u;
                r[4] = 0xFFFFFFFFu;
                STAGELOAD_CALL(0x8020641Cu, 0x80051CFCu)
            }
            r[3] = r[1] + 0x20u;
            r[4] = 0xFFFFFFFFu;
            STAGELOAD_CALL(0x80206428u, 0x800521ECu)
            r[3] = r[1] + 0x28u;
            r[4] = 0xFFFFFFFFu;
            STAGELOAD_CALL(0x80206434u, 0x80051CFCu)
            r[30] += 1u;
            if (static_cast<s32>(r[30]) >= 2) break;
        }
        c.mem_write32(r[31] + 8u, 2u);
        c.mem_write32(r[31] + 4u, 2u);
        goto done;
    state2:
        if (!countdown_expired(c, r[31])) goto done;
        r[3] = 0x48u;
        STAGELOAD_CALL(0x8020646Cu, kNew)
        r[31] = r[3];  // or. r31, r3, r3: the action pointer is not needed again
        if (r[3] != 0u) {
            STAGELOAD_CALL(0x80206478u, kTaskRoot)
            r[4] = 3u;  // Scene: after all 13 subgroups in the walk (RE r2-04 1.1)
            STAGELOAD_CALL(0x80206480u, kTaskGroup)
            r[4] = r[3];
            r[3] = r[31];
            r[5] = 2u;
            STAGELOAD_CALL(0x80206490u, kInitCtor)
        }
        STAGELOAD_CALL(0x80206494u, kActionController)
        r[4] = 2u;
        r[5] = 1u;
        STAGELOAD_CALL(0x802064A0u, kActionRequest)
        STAGELOAD_CALL(0x802064A4u, 0x800C9F6Cu)
        STAGELOAD_CALL(0x802064A8u, 0x800CBB80u)
        STAGELOAD_CALL(0x802064ACu, 0x8006D7D0u)
        STAGELOAD_CALL(0x802064B0u, 0x8016E2D8u)
        STAGELOAD_CALL(0x802064B4u, 0x8012D448u)
        STAGELOAD_CALL(0x802064B8u, 0x80166130u)
        STAGELOAD_CALL(0x802064BCu, 0x80119560u)
        STAGELOAD_CALL(0x802064C0u, 0x801A28DCu)
        STAGELOAD_CALL(0x802064C4u, 0x800289B0u)
        STAGELOAD_CALL(0x802064C8u, 0x80048544u)
        STAGELOAD_CALL(0x802064CCu, kLoadingHolder)
        STAGELOAD_CALL(0x802064D0u, kLoadingB)
        record_singleton(c);
        r[3] = find_row(c, static_cast<s32>(c.mem_read32(kStageRecord)));
        if (r[3] != 0u) {
            r[12] = typed_row(r[3])->hooks.on_restart;
            if (r[12] != 0u) {
                STAGELOAD_CALL(0x80206500u, r[12])
            }
        }
        clear_start_floats(c, kR2 - 0x2DC0u, true);
        r[3] = kGame + 0x88u;
        STAGELOAD_CALL(0x80206520u, 0x80337DC0u)
        if (StageLoadSink* sink = g_sink.load(std::memory_order_acquire); sink != nullptr) sink->on_restart(current_id(c));
    done:
        return epilogue(c, 0x60u, 30u, 0x58u);
    default:
        return unknown_site(c, "RestartAction::update");
    }
}

bool serve_continue(Cpu& c, u32 at) {
    u32* r = c.gpr;
    switch (at) {
    case kContinueUpdate:
        enter_frame(c, 0x60u);
        save_regs(c, r[1] + 0x58u, 30u);
        r[31] = r[3];
        switch (static_cast<s32>(c.mem_read32(r[3] + 4u))) {
        case 0: break;
        case 1: goto state1;
        case 2: goto state2;
        default: goto done;
        }
        STAGELOAD_CALL(0x802046FCu, 0x80044E38u)
        if (r[3] != 1u) goto done;
        STAGELOAD_CALL(0x80204708u, 0x8010A14Cu)
        STAGELOAD_CALL(0x8020470Cu, 0x801FAEF4u)
        STAGELOAD_CALL(0x80204710u, 0x800A35D8u)
        STAGELOAD_CALL(0x80204714u, 0x8042659Cu)
        STAGELOAD_CALL(0x80204718u, 0x800A35D8u)
        r[4] = r[3];
        r[3] = r[1] + 0x30u;
        STAGELOAD_CALL(0x80204724u, 0x8042F084u)
        copy_effect_record(c);
        STAGELOAD_CALL(0x80204758u, 0x800A35D8u)
        r[4] = r[1] + 0x40u;
        STAGELOAD_CALL(0x80204760u, 0x8042F0E8u)
        STAGELOAD_CALL(0x80204764u, 0x800C9F6Cu)
        STAGELOAD_CALL(0x80204768u, 0x800CBB40u)
        STAGELOAD_CALL(0x8020476Cu, 0x8006F87Cu)
        STAGELOAD_CALL(0x80204770u, 0x80074D44u)
        STAGELOAD_CALL(0x80204774u, 0x8012D448u)
        STAGELOAD_CALL(0x80204778u, 0x80166130u)
        c.mem_write32(r[31] + 8u, 2u);
        c.mem_write32(r[31] + 4u, 1u);
        goto done;
    state1:
        if (!countdown_expired(c, r[31])) goto done;
        STAGELOAD_CALL(0x802047A4u, kStartData)
        r[4] = 0u;
        STAGELOAD_CALL(0x802047ACu, 0x80178F10u)
        if (c.mem_read32(r[3] + 0x20u) == 0u) {
            if (sw::tracing(sw::B76)) sw::trace_line(sw::B76, "no checkpoint data: RestartFromCheckpoint + TryAgainAction (0xB)");
            STAGELOAD_CALL(0x802047BCu, 0x800C9F6Cu)
            STAGELOAD_CALL(0x802047C0u, 0x800CBA3Cu)
            STAGELOAD_CALL(0x802047C4u, kActionController)
            r[4] = 0xBu;
            r[5] = 1u;
            STAGELOAD_CALL(0x802047D0u, kActionRequest)
            goto done;
        }
        STAGELOAD_CALL(0x802047D8u, kStartData)
        STAGELOAD_CALL(0x802047DCu, 0x80178F34u)
        STAGELOAD_CALL(0x802047E0u, 0x8006F87Cu)
        STAGELOAD_CALL(0x802047E4u, 0x80074C8Cu)
        r[3] = 1u;
        STAGELOAD_CALL(0x802047ECu, kPlacePlayers)
        r[30] = 0u;
        for (;;) {
            STAGELOAD_CALL(0x802047F4u, kLoadingHolder)
            r[4] = r[3];
            r[5] = r[30];
            r[3] = r[1] + 0x18u;
            STAGELOAD_CALL(0x80204804u, 0x800A8F5Cu)
            r[3] = r[1] + 0x28u;
            r[4] = r[1] + 0x18u;
            STAGELOAD_CALL(0x80204810u, 0x800520B0u)
            r[3] = r[1] + 0x18u;
            r[4] = 0xFFFFFFFFu;
            STAGELOAD_CALL(0x8020481Cu, 0x80051CFCu)
            r[3] = r[1] + 0x10u;
            r[4] = r[1] + 0x28u;
            STAGELOAD_CALL(0x80204828u, 0x8005223Cu)
            r[3] = r[1] + 0x20u;
            r[4] = r[1] + 0x10u;
            STAGELOAD_CALL(0x80204834u, 0x800521ACu)
            r[3] = r[1] + 0x10u;
            r[4] = 0xFFFFFFFFu;
            STAGELOAD_CALL(0x80204840u, 0x800521ECu)
            if (c.mem_read32(r[1] + 0x20u) != 0u) {
                r[3] = r[1] + 8u;
                r[4] = r[1] + 0x20u;
                STAGELOAD_CALL(0x80204858u, 0x80204968u)
                r[3] = r[1] + 8u;
                STAGELOAD_CALL(0x80204860u, 0x800B82E0u)
                r[3] = r[1] + 8u;
                r[4] = 0xFFFFFFFFu;
                STAGELOAD_CALL(0x8020486Cu, 0x80051CFCu)
            }
            r[3] = r[1] + 0x20u;
            r[4] = 0xFFFFFFFFu;
            STAGELOAD_CALL(0x80204878u, 0x800521ECu)
            r[3] = r[1] + 0x28u;
            r[4] = 0xFFFFFFFFu;
            STAGELOAD_CALL(0x80204884u, 0x80051CFCu)
            r[30] += 1u;
            if (static_cast<s32>(r[30]) >= 2) break;
        }
        c.mem_write32(r[31] + 8u, 2u);
        c.mem_write32(r[31] + 4u, 2u);
        goto done;
    state2:
        if (!countdown_expired(c, r[31])) goto done;
        STAGELOAD_CALL(0x802048B8u, 0x800C9F6Cu)
        STAGELOAD_CALL(0x802048BCu, 0x800CBA3Cu)
        r[3] = 0x48u;
        STAGELOAD_CALL(0x802048C4u, kNew)
        r[31] = r[3];
        if (r[3] != 0u) {
            STAGELOAD_CALL(0x802048D0u, kTaskRoot)
            r[4] = 3u;
            STAGELOAD_CALL(0x802048D8u, kTaskGroup)
            r[4] = r[3];
            r[3] = r[31];
            r[5] = 2u;
            STAGELOAD_CALL(0x802048E8u, kInitCtor)
        }
        STAGELOAD_CALL(0x802048ECu, kActionController)
        r[4] = 2u;
        r[5] = 1u;
        STAGELOAD_CALL(0x802048F8u, kActionRequest)
        STAGELOAD_CALL(0x802048FCu, 0x80119560u)
        STAGELOAD_CALL(0x80204900u, 0x801A28A8u)
        STAGELOAD_CALL(0x80204904u, 0x8006D7D0u)
        STAGELOAD_CALL(0x80204908u, 0x8016E360u)
        STAGELOAD_CALL(0x8020490Cu, 0x800289B0u)
        STAGELOAD_CALL(0x80204910u, 0x80048544u)
        record_singleton(c);
        r[3] = find_row(c, static_cast<s32>(c.mem_read32(kStageRecord)));
        if (r[3] != 0u) {
            r[12] = typed_row(r[3])->hooks.on_continue;
            if (r[12] != 0u) {
                STAGELOAD_CALL(0x80204940u, r[12])
            }
        }
        clear_start_floats(c, kR2 - 0x2E10u, false);
        if (StageLoadSink* sink = g_sink.load(std::memory_order_acquire); sink != nullptr) sink->on_continue(current_id(c));
    done:
        return epilogue(c, 0x60u, 30u, 0x58u);
    default:
        return unknown_site(c, "ContinueAction::update");
    }
}

#undef STAGELOAD_CALL

// ---- every resumable owner and its return-site entries (generated from the STAGELOAD_CALL sites above and in
//      guest_owners_continuable.h by tools/stageload/gen_resumable_sites.py; native-owners.txt lists the same) ------
#include "stageload/guest_owners_sites.h"
