// Native owners of the stage-load flow (guest_owners.h). Every function below names its original; the comments give
// the original's order where it is not obvious. "link" values are the original's return addresses (call site + 4):
// values only, never fetched (liveness-roots: value-only).

#include "stageload/guest_owners.h"

#include "gekko/native_guest_call.h"
#include "gekko/recomp.h"
#include "stageload/far_preload.h"
#include "stageload/stage_table.h"

#include <array>
#include <atomic>
#include <bit>
#include <initializer_list>
#include <iterator>
#include <string>
#include <vector>

namespace stageload::guest {

namespace {

using s32 = std::int32_t;
using gekko::u8;
using gekko::u16;
using gekko::u64;

struct Stopped {};

// ---- callees outside this piece (called, never rewritten here) ---------------------------------------------------
constexpr u32 kNew = 0x803A1380u;           // operator new
constexpr u32 kSprintf = 0x803AA248u;       // MSL sprintf
constexpr u32 kOSReport = 0x803AA58Cu;
constexpr u32 kTaskRoot = 0x8001C4F8u, kTaskGroup = 0x801EB614u, kTaskSceneReset = 0x801EB624u;
constexpr u32 kTaskBaseCtor = 0x8004F014u;
constexpr u32 kReadPause = 0x80045320u;     // TBGRead pause byte (area 08)
constexpr u32 kStartData = 0x8007993Cu, kStartPoint = 0x8016F764u, kStartReset = 0x80179008u;
constexpr u32 kBlockSetPoint = 0x8003ACD0u, kBlockForceFlip = 0x8003A554u;  // TBlockManage (area 03)
constexpr u32 kCreatePlayer = 0x800AD680u, kPlacePlayers = 0x80177268u, kFinalBossAttach = 0x800B822Cu;
constexpr u32 kNowLoadingClose = 0x802BF03Cu, kLoadingHolder = 0x800742BCu, kLoadingA = 0x800A9184u, kLoadingB = 0x800A91E4u;
constexpr u32 kMapInsert = 0x80013094u, kMapErase = 0x80012D0Cu;  // MSL map<u32, Resource*> (game code)
constexpr u32 kResourceSingleton = 0x800122D4u;
constexpr u32 kActionController = 0x80074598u, kActionRequest = 0x801762D0u;

// The globals the flow writes or reads.
constexpr u32 kInitDone = kR13 + 0x47C8u;        // 0x805F0CC8: InitAction -> PlayAction
constexpr u32 kDatOne = kR13 + 0x3EC0u;          // 0x805F03C0: the stgNNNN_dat.one ONE object
constexpr u32 kPtpBuffer = kR13 + 0x3EC4u, kPtpObject = kR13 + 0x3ECCu;
constexpr u32 kCurrentManager = kR13 + 0x3EC8u;  // 0x805F03C8
constexpr u32 kFinalBossArg = kR13 + 0x3130u;
constexpr u32 kInitTaskVtable = 0x8052CEF0u, kTaskDefaultName = kR13 - 0x4AD0u;
constexpr u32 kZeroF32 = kR2 - 0x4870u;          // 0.0f, written to G+0x30 / +0x1C / +0x24 when the stage starts
constexpr u32 kKeyNoInputDelay = kR2 - 0x4860u;  // f1 of TStageKeyNoInput's ctor
constexpr u32 kStageFormat = kR2 - 0x4868u;      // "stg%04d"
constexpr u32 kDatStrings = 0x804C6D80u;         // +0xEC "stg%04d/stg%04d_dat.one", +0x104 / +0x118 OSReport formats

bool low_byte(u32 v) { return (v & 0xFFu) != 0u; }

std::atomic<StageLoadSink*> g_sink{nullptr};
s32 current_id(Cpu& c) { return static_cast<s32>(c.mem_read32(kStageRecord)); }

// The original's stack frame and its calls. r1 moves to the frame, the caller's LR save word and the back chain are
// written as stwu / stw do, and each callee runs with r1 at the frame (guest_call_in_frame: no frame of its own, so
// at any 8-byte alignment the callee frames land where the original's callees put theirs).
class Frame {
public:
    // `first_saved` / `save_offset`: the original's stmw rN, off(r1) (or stw r31): the caller's non-volatile registers
    // are stored where the original stores them, so the frame bytes a callee can see are the original's.
    Frame(Cpu& c, u32 size, u32 first_saved = 32u, u32 save_offset = 0u)
        : c_(c), sp0_(c.gpr[1]), lr_(c.lr), sp_(c.gpr[1] - size), first_saved_(first_saved), save_offset_(save_offset) {
        c_.mem_write32(sp_, sp0_);
        c_.mem_write32(sp0_ + 4u, lr_);
        for (u32 k = first_saved; k < 32u; ++k) c_.mem_write32(sp_ + save_offset + 4u * (k - first_saved), c_.gpr[k]);
        c_.gpr[1] = sp_;
    }
    // stfd fN, off(r1)
    void save_double(u32 offset, u32 fpr) {
        const u64 bits = c_.fpr[fpr].bits[0];
        c_.mem_write32(sp_ + offset, static_cast<u32>(bits >> 32));
        c_.mem_write32(sp_ + offset + 4u, static_cast<u32>(bits));
    }
    // psq_st fN, off(r1), 0, 0 with GQR0 = float: both halves as singles
    void save_paired(u32 offset, u32 fpr) {
        for (u32 h = 0; h < 2u; ++h) {
            const float v = static_cast<float>(std::bit_cast<double>(c_.fpr[fpr].bits[h]));
            c_.mem_write32(sp_ + offset + 4u * h, std::bit_cast<u32>(v));
        }
    }
    // lmw rN, off(r1): the registers come back from the frame, as the original's epilogue reloads them (a callee that
    // overruns a frame buffer into the save area changes them in the original too).
    ~Frame() {
        for (u32 k = first_saved_; k < 32u; ++k) c_.gpr[k] = c_.mem_read32(sp_ + save_offset_ + 4u * (k - first_saved_));
        c_.gpr[1] = sp0_;
    }
    Frame(const Frame&) = delete;
    Frame& operator=(const Frame&) = delete;

    u32 at(u32 offset) const { return sp_ + offset; }

    u32 call(u32 target, u32 link, std::initializer_list<u32> args) {
        c_.gpr[1] = sp_;
        u32 result = 0;
        if (!gekko::guest_call_in_frame(c_, target, link, args, result)) throw Stopped{};
        return result;
    }
    // A virtual call: r12 / ctr = the function read from the object's vtable at `slot`.
    u32 vcall(u32 object, u32 slot, u32 link, std::initializer_list<u32> args) {
        return call(c_.mem_read32(c_.mem_read32(object) + slot), link, args);
    }

private:
    Cpu& c_;
    u32 sp0_, lr_, sp_;
    u32 first_saved_, save_offset_;
};

// ---- the stage table and record (stage_table.h) -----------------------------------------------------------------

// 0x800B789C / 0x80178A2C: lazily initialised singletons in the small-data area.
u32 lazy_singleton(Cpu& c, u32 slot, u32 object) {
    if (c.mem_read32(slot) == 0u) c.mem_write32(slot, object);
    return c.mem_read32(slot);
}
u32 record_singleton(Cpu& c) { return lazy_singleton(c, kR13 + 0x2BBCu, kR13 + 0x31A0u); }
u32 mode_singleton(Cpu& c) { return lazy_singleton(c, kR13 + 0x3EB8u, kR13 + 0x3ED0u); }

// 0x80177020: the guest row of id (-1 = the current stage, G+0xA8), 0 when absent. Served from the typed table.
u32 find_row(Cpu& c, s32 id) {
    if (id == -1) id = static_cast<s32>(c.mem_read32(kStageRecord));
    const StageRow* row = find(id);
    return row == nullptr ? 0u : row->guest_row;
}
const StageRow* typed_row(u32 guest_row) {
    if (guest_row == 0u) return nullptr;
    return &stage_rows()[(guest_row - kStageTableAddress) / kStageRowSize];
}
// The row's flag word as the original's `lwz r0, 8(row)` reads it: a missing row reads guest address 8.
u32 row_flags(Cpu& c, u32 guest_row) {
    const StageRow* row = typed_row(guest_row);
    return row != nullptr ? row->flags : c.mem_read32(guest_row + 8u);
}

// 0x80203C80(record, set): the record's +0x20 byte, set or cleared; 1 when it changed.
u32 record_flag20(Cpu& c, u32 record, u32 set) {
    const u32 at = record + 0x20u;
    if (low_byte(set) && c.mem_read8(at) == 0u) {
        c.mem_write8(at, 1u);
        return 1u;
    }
    if (!low_byte(set) && c.mem_read8(at) != 0u) {
        c.mem_write8(at, 0u);
        return 1u;
    }
    return 0u;
}

// 0x80203BC4(record, id): StageRecord::set.
u32 record_set(Cpu& c, u32 record, u32 id) {
    Frame f(c, 0x10u, 30u, 8u);
    c.gpr[30] = record;
    c.mem_write32(record, id);
    record_singleton(c);
    const StageRecord r = stage_record(static_cast<s32>(c.mem_read32(record)));
    c.mem_write32(record + 4u, static_cast<u32>(r.index));
    c.gpr[31] = static_cast<u32>(r.index);
    record_singleton(c);
    c.mem_write8(record + 0x9u, r.boss);
    c.mem_write8(record + 0xAu, r.two_players);
    c.mem_write8(record + 0xBu, r.final_boss);
    c.mem_write8(record + 0xCu, r.event);
    c.mem_write8(record + 0x8u, r.boss8);
    for (const u32 cleared : {0x21u, 0x23u, 0x0Du, 0x18u, 0x19u}) c.mem_write8(record + cleared, 0u);
    return 1u;
}

// 0x80176FC8(_, index, path): the route's mission id. Out of the table the original reads whatever lies there.
u32 mission_of(Cpu& c, u32 index, u32 path) {
    const s32 i = static_cast<s32>(index), p = static_cast<s32>(path);
    if (i >= 0 && i < kStageCount && p >= 0 && p < 3) return static_cast<u32>(mission(i, p));
    return c.mem_read32(kStageTableAddress + index * kStageRowSize + path * 0xCu + 0x20u);
}

// ---- setid: 0x800CA7F0(holder, descriptor list, stage index) ----------------------------------------------------
// Clears bit 0 of byte +0x1B of every descriptor in the NULL-terminated list, then marks the descriptor (first with
// u16 +0x18 == the record's type) of every record whose bit for the stage index is set. 0 when the holder has no
// records (+0x10 == 0), else 1. Indexing exactly as the original (word = index / 32 truncated, bit 31 - index % 32
// through slw), reading guest memory for any index.
u32 mark_used_types(Cpu& c, u32 holder, u32 list, u32 index) {
    if (c.mem_read32(holder + 0x10u) == 0u) return 0u;
    for (u32 k = 0;; k += 4u) {
        const u32 d = c.mem_read32(list + k);
        if (d == 0u) break;
        c.mem_write8(d + 0x1Bu, static_cast<u8>(c.mem_read8(d + 0x1Bu) & 0xFEu));
    }
    const s32 i = static_cast<s32>(index);
    const u32 shift = static_cast<u32>(31 - i % 32) & 63u;
    const u32 mask = shift > 31u ? 0u : 1u << shift;
    const u32 word_offset = static_cast<u32>(i / 32) * 4u;
    for (s32 n = 0; n < static_cast<s32>(c.mem_read32(holder + 0xCu)); ++n) {
        const u32 record = c.mem_read32(holder + 0x10u) + static_cast<u32>(n) * 0xCu;
        if ((c.mem_read32(record + 4u + word_offset) & mask) == 0u) continue;
        const u32 type = c.mem_read32(record);
        for (u32 k = 0;; k += 4u) {
            const u32 d = c.mem_read32(list + k);
            if (d == 0u) break;
            if (type == c.mem_read16(d + 0x18u)) {
                c.mem_write8(d + 0x1Bu, static_cast<u8>(c.mem_read8(d + 0x1Bu) | 1u));
                break;
            }
        }
    }
    return 1u;
}

// ---- the resource manager (singleton [0x805EF07C]) -------------------------------------------------------------
// rm+0x00 MSL map<u32 key, Resource*> (header node at rm+4: +0 root, +8 leftmost), +0x10 pending count, +0x14 first
// dynamic key. Node: +0 left, +4 right, +8 parent | colour, +0xC key, +0x10 resource.
struct ResourceMap {
    Cpu& c;
    u32 rm;
    u32 end() const { return rm + 4u; }
    u32 begin() const { return c.mem_read32(rm + 0xCu); }
    // The map's comparator (0x80012E48 / 0x80012E68), as its instructions compute it: unsigned a < b.
    static bool less(u32 a, u32 b) {
        const u32 d = a ^ b;
        const u32 t = static_cast<u32>(static_cast<s32>(d) >> 1);
        return ((t - (d & b)) >> 31) != 0u;
    }
    // find (0x800124E4 -> 0x80012D88): lower bound, then the equality test.
    u32 find(u32 key) const {
        u32 y = end();
        for (u32 x = c.mem_read32(end()); x != 0u;) {
            if (!less(c.mem_read32(x + 0xCu), key)) {
                y = x;
                x = c.mem_read32(x);
            } else {
                x = c.mem_read32(x + 4u);
            }
        }
        if (y != end() && less(key, c.mem_read32(y + 0xCu))) return end();
        return y;
    }
    // ++iterator (0x80012E90).
    u32 next(u32 node) const {
        if (u32 r = c.mem_read32(node + 4u); r != 0u) {
            while (c.mem_read32(r) != 0u) r = c.mem_read32(r);
            return r;
        }
        for (u32 cur = node;;) {
            const u32 parent = c.mem_read32(cur + 8u) & ~1u;
            if (cur == c.mem_read32(parent)) return parent;
            cur = parent;
        }
    }
    void count_pending() const { c.mem_write32(rm + 0x10u, c.mem_read32(rm + 0x10u) + 1u); }
};

// The map's own end() / find() (MSL, framed functions) are called as the originals call them: their frames, and the
// registers they save, are stack bytes the game later copies into heap records (seen in the tape gate's memory digest).
constexpr u32 kMapEnd = 0x8001247Cu, kMapFind = 0x800124E4u, kMapBegin = 0x80012AECu;

// 0x8001299C(rm, key, resource): add under a fixed key; 0 (and the resource is left to its caller, who leaks it) when
// the key is taken. Every add counts as pending. r31 = rm.
u32 resource_add(Cpu& c, u32 rm, u32 key, u32 resource) {
    Frame f(c, 0x30u, 31u, 0x2Cu);
    c.gpr[31] = rm;
    c.mem_write32(f.at(8), key);
    c.mem_write32(f.at(0xC), resource);
    f.call(kMapEnd, kResourceKeyAdd + 0x28u, {f.at(0x10), rm});
    f.call(kMapFind, kResourceKeyAdd + 0x38u, {f.at(0x14), rm, f.at(8)});
    if (c.mem_read32(f.at(0x14)) != c.mem_read32(f.at(0x10))) return 0u;
    c.mem_write32(f.at(0x18), c.mem_read32(f.at(8)));  // 0x80012988: the pair {key, resource}
    c.mem_write32(f.at(0x1C), c.mem_read32(f.at(0xC)));
    f.call(kMapInsert, kResourceKeyAdd + 0x70u, {f.at(0x20), rm, f.at(0x18)});
    ResourceMap{c, rm}.count_pending();
    return 1u;
}

// 0x800128D8(rm, resource): add under the first free key from the dynamic base (+0x14), 100 tries; -1 when full.
// r28 = rm, r29 = the try, r30 = the base, r31 = the key.
u32 resource_add_dynamic(Cpu& c, u32 rm, u32 resource) {
    Frame f(c, 0x40u, 28u, 0x30u);
    u32* r = c.gpr;
    r[28] = rm;
    r[29] = 0u;
    c.mem_write32(f.at(8), resource);
    r[30] = c.mem_read32(rm + 0x14u);
    for (; static_cast<s32>(r[29]) < 100; ++r[29]) {
        f.call(kMapEnd, kResourceKeyDynamic + 0x2Cu, {f.at(0x10), rm});
        r[31] = r[30] + r[29];
        c.mem_write32(f.at(0x14), r[31]);
        f.call(kMapFind, kResourceKeyDynamic + 0x44u, {f.at(0x18), rm, f.at(0x14)});
        if (c.mem_read32(f.at(0x18)) != c.mem_read32(f.at(0x10))) continue;
        c.mem_write32(f.at(0xC), r[31]);
        c.mem_write32(f.at(0x1C), c.mem_read32(f.at(0xC)));  // 0x80012988: the pair {key, resource}
        c.mem_write32(f.at(0x20), c.mem_read32(f.at(8)));
        f.call(kMapInsert, kResourceKeyDynamic + 0x78u, {f.at(0x24), rm, f.at(0x1C)});
        ResourceMap{c, rm}.count_pending();
        return r[31];
    }
    return 0xFFFFFFFFu;
}

// 0x800127F8(rm, key): unload (vf +0x10), delete (vf +8, 1) and erase the key's resource. r30 = rm, r31 = the node.
void resource_remove(Cpu& c, u32 rm, u32 key) {
    Frame f(c, 0x20u, 30u, 0x18u);
    c.gpr[30] = rm;
    c.mem_write32(f.at(8), key);
    f.call(kMapFind, kResourceKeyRemove + 0x28u, {f.at(0x10), rm, f.at(8)});
    c.gpr[31] = c.mem_read32(f.at(0x10));
    f.call(kMapEnd, kResourceKeyRemove + 0x38u, {f.at(0xC), rm});
    const u32 node = c.gpr[31];
    if (node == c.mem_read32(f.at(0xC))) return;
    f.vcall(c.mem_read32(node + 0x10u), 0x10u, kResourceKeyRemove + 0x58u, {c.mem_read32(node + 0x10u)});
    if (const u32 resource = c.mem_read32(node + 0x10u); resource != 0u)
        f.vcall(resource, 0x8u, kResourceKeyRemove + 0x78u, {resource, 1u});
    f.call(kMapErase, kResourceKeyRemove + 0x84u, {rm, f.at(8)});
}

// ---- TStageInitalizeTask (0x48 bytes) ----------------------------------------------------------------------------
// +0x28 flags (1 start: create players, 2 restart / continue), +0x2C settle count, +0x30 read-pause countdown (30),
// +0x34 start point (vec3), +0x40 point-set byte.
constexpr u32 kInitFlags = 0x28u, kInitSettle = 0x2Cu, kInitCountdown = 0x30u, kInitPoint = 0x34u, kInitPointSet = 0x40u;
constexpr s32 kReadPausePasses = 30;   // the countdown: the pause lifts in the 30th update
constexpr s32 kSettleUpdates = 3;      // updates with nothing left to wait for before the task ends

// 0x80177684(task, group, flags).
u32 init_ctor(Cpu& c, u32 task, u32 group, u32 flags) {
    Frame f(c, 0x10u, 30u, 8u);
    c.gpr[30] = task;
    c.gpr[31] = flags;
    f.call(kTaskBaseCtor, kInitCtor + 0x1Cu, {task, group});
    c.mem_write32(task + 0x18u, kInitTaskVtable);
    c.mem_write32(task, c.mem_read32(kTaskDefaultName));
    c.mem_write32(task + kInitFlags, flags);
    c.mem_write8(task + kInitPointSet, 0u);
    c.mem_write32(task + kInitSettle, 0u);
    c.mem_write32(task + kInitCountdown, static_cast<u32>(kReadPausePasses));
    record_flag20(c, kStageRecord, 1u);
    c.mem_write16(task + 4u, static_cast<u16>(c.mem_read16(task + 4u) | 0x100u));  // runs while the tree is paused
    return task;
}

// 0x801773CC(task, start): the landscape is ready (TBlockManage +0x979 set, +0x978 and +0x40 clear: area 03's
// predicate, including its "a refused block counts as ready" bug). With start = 1 the players are created and placed
// (1P: character 0xE; two-player rows: G+0x13C / G+0x140 clamped to 14..19). Then the final-boss attachment (row flag
// 0x8) and the block point is cleared. 1 when ready, else 0.
u32 init_blocks_ready(Cpu& c, u32 start) {
    Frame f(c, 0x10u, 30u, 8u);
    c.gpr[31] = start;
    const u32 bm = c.mem_read32(kBlockManage);
    if (bm == 0u || c.mem_read8(bm + 0x979u) == 0u) return 0u;
    if (c.mem_read8(bm + 0x978u) != 0u || c.mem_read32(bm + 0x40u) != 0u) return 0u;
    if ((start & 0xFFu) == 1u) {
        record_singleton(c);
        if ((row_flags(c, find_row(c, static_cast<s32>(c.mem_read32(kStageRecord)))) & kFlagTwoPlayers) == 0u) {
            f.call(kCreatePlayer, kInitBlocksReady + 0x88u, {0xEu, 0u, 0u});
        } else {
            s32 a = static_cast<s32>(c.mem_read32(kGame + 0x13Cu)), b = static_cast<s32>(c.mem_read32(kGame + 0x140u));
            if (a > 0x13 || a < 0xE) a = 0xE;
            if (b > 0x13 || b < 0xE) b = 0xE;
            c.gpr[30] = static_cast<u32>(b);
            f.call(kCreatePlayer, kInitBlocksReady + 0xD0u, {static_cast<u32>(a), 0u, 0u});
            f.call(kCreatePlayer, kInitBlocksReady + 0xE0u, {static_cast<u32>(b), 1u, 1u});
        }
        f.call(kPlacePlayers, kInitBlocksReady + 0xE8u, {start});
    }
    record_singleton(c);
    if (const u32 row = find_row(c, -1); row != 0u && (row_flags(c, row) & kFlagFinalBoss) != 0u)
        f.call(kFinalBossAttach, kInitBlocksReady + 0x110u, {c.mem_read32(kFinalBossArg)});
    f.call(kBlockSetPoint, kInitBlocksReady + 0x124u, {c.mem_read32(kBlockManage), 0u});
    return 1u;
}

// 0x80177510(task): TStageInitalizeTask exec.
void init_update(Cpu& c, u32 task) {
    Frame f(c, 0x10u, 31u, 0xCu);
    c.gpr[31] = task;
    // The read pause (set by StageManager's ctor) lifts in the 30th update: the countdown is decremented first.
    c.mem_write32(task + kInitCountdown, c.mem_read32(task + kInitCountdown) - 1u);
    if (c.mem_read32(task + kInitCountdown) == 0u) f.call(kReadPause, kInitUpdate + 0x34u, {0u});
    // Aim the landscape at the start point once TBlockManage exists (the dat.one callback creates it).
    if (c.mem_read8(task + kInitPointSet) == 0u && (c.mem_read32(task + kInitFlags) & 3u) != 0u) {
        if (c.mem_read32(kBlockManage) == 0u) return;
        const u32 start = f.call(kStartData, kInitUpdate + 0x60u, {});
        const u32 point = f.call(kStartPoint, kInitUpdate + 0x68u, {start, 0u});
        for (u32 k = 0; k < 12u; k += 4u) c.mem_write32(task + kInitPoint + k, c.mem_read32(point + k));
        f.call(kBlockSetPoint, kInitUpdate + 0x88u, {c.mem_read32(kBlockManage), task + kInitPoint});
        f.call(kBlockForceFlip, kInitUpdate + 0x98u, {c.mem_read32(kBlockManage)});
        c.mem_write8(task + kInitPointSet, 1u);
    }
    if ((c.mem_read32(task + kInitFlags) & 1u) != 0u && low_byte(f.call(kInitBlocksReady, kInitUpdate + 0xC0u, {task, 1u})))
        c.mem_write32(task + kInitFlags, c.mem_read32(task + kInitFlags) & ~1u);
    if ((c.mem_read32(task + kInitFlags) & 2u) != 0u && low_byte(f.call(kInitBlocksReady, kInitUpdate + 0xECu, {task, 0u})))
        c.mem_write32(task + kInitFlags, c.mem_read32(task + kInitFlags) & ~2u);
    if (c.mem_read32(task + kInitFlags) != 0u) return;
    c.mem_write32(task + kInitSettle, c.mem_read32(task + kInitSettle) + 1u);
    if (static_cast<s32>(c.mem_read32(task + kInitSettle)) < kSettleUpdates) return;
    if (const u32 manager = c.mem_read32(kCurrentManager); manager != 0u) {
        c.mem_write8(manager + 0x14u, 1u);  // StageManager "init done"
        f.call(kNowLoadingClose, kInitUpdate + 0x13Cu, {manager});
        f.call(kLoadingA, kInitUpdate + 0x144u, {f.call(kLoadingHolder, kInitUpdate + 0x140u, {})});
        f.call(kLoadingB, kInitUpdate + 0x14Cu, {f.call(kLoadingHolder, kInitUpdate + 0x148u, {})});
    }
    c.mem_write32(kInitDone, 1u);
    c.mem_write16(task + 4u, static_cast<u16>(c.mem_read16(task + 4u) | 1u));  // the task ends
}

// ---- StageManager (0x2C bytes): +0x8 state, +0xC end requested, +0x14 init done, +0x18 TFogSet holder,
//      +0x20 font holder, +0x28 load PATH.PTP, +0x29 mode (0 play, 1 story event stage) -----------------------------

// The three floats the stage start clears and the camera-side reset that follows (build, retry, restart).
void clear_start_floats(Cpu& c, u32 zero_word, bool with_g1c) {
    const u32 zero = c.mem_read32(zero_word);
    c.mem_write32(kGame + 0x30u, zero);
    if (with_g1c) c.mem_write32(kGame + 0x1Cu, zero);
    c.mem_write32(kGame + 0x24u, zero);
}

// 0x80177868(manager, async): open stg%04d/stg%04d_dat.one; async through TBGRead with callback 0x80177964.
u32 dat_request(Cpu& c, u32 manager, u32 async) {
    Frame f(c, 0x30u, 29u, 0x24u);
    c.gpr[29] = manager;
    c.gpr[30] = async;
    c.gpr[31] = kDatStrings;
    const u32 id = c.mem_read32(kStageRecord);
    c.mem_write32(kPtpBuffer, 0u);
    c.mem_write32(kPtpObject, 0u);
    c.mem_write32(kDatOne, 0u);
    f.call(kSprintf, kDatRequest + 0x50u, {f.at(8), kDatStrings + 0xECu, id, id});
    u32 one = f.call(kNew, kDatRequest + 0x58u, {0x58u});
    if (one != 0u) one = f.call(0x8004CFD8u, kDatRequest + 0x6Cu, {one, 0u, 0u});
    c.mem_write32(kDatOne, one);
    if (one == 0u) return 0u;
    if (low_byte(async)) {
        f.call(kOSReport, kDatRequest + 0x9Cu, {kDatStrings + 0x104u, f.at(8)});
        return f.call(0x8004CC94u, kDatRequest + 0xBCu, {c.mem_read32(kDatOne), f.at(8), 0x80177964u, manager, 0u, 0u});
    }
    f.call(kOSReport, kDatRequest + 0xD0u, {kDatStrings + 0x118u, f.at(8)});
    f.call(0x8004CE1Cu, kDatRequest + 0xDCu, {c.mem_read32(kDatOne), f.at(8)});
    f.call(0x80177964u, kDatRequest + 0xE4u, {manager});
    return 1u;
}

// 0x8017837C(manager): StageManager state 1, re-request dat.one until the reader accepts it.
u32 retry_dat(Cpu& c, u32 manager) {
    Frame f(c, 0x10u);
    if (!low_byte(f.call(kDatRequest, kRetryDat + 0x14u, {manager, 1u}))) return 0u;
    clear_start_floats(c, kZeroF32, true);
    f.call(0x80337DC0u, kRetryDat + 0x3Cu, {kGame + 0x88u});
    return 1u;
}

// 0x801781B8(manager): the teardown (StageManager state 3). Releases in the original's order; the boot-resident
// CommonEffect / shadow.one / sound bank 0 keep their boot references.
u32 teardown(Cpu& c, u32 manager) {
    Frame f(c, 0x10u, 30u, 8u);
    const u32 id = c.mem_read32(kStageRecord);
    c.gpr[30] = manager;
    c.gpr[31] = id;
    if (StageLoadSink* sink = g_sink.load(std::memory_order_acquire); sink != nullptr) sink->on_teardown(static_cast<s32>(id));
    record_singleton(c);
    if (const u32 row = find_row(c, static_cast<s32>(id)); row != 0u) {
        if (const u32 hook = typed_row(row)->hooks.teardown; hook != 0u) f.call(hook, kTeardown + 0x48u, {row});
    }
    f.call(0x803451D4u, kTeardown + 0x4Cu, {});
    f.call(0x80178358u, kTeardown + 0x54u, {f.call(0x80117960u, kTeardown + 0x50u, {})});
    f.call(0x802E5ED0u, kTeardown + 0x5Cu, {f.call(0x801178FCu, kTeardown + 0x58u, {})});
    f.call(0x801FB30Cu, kTeardown + 0x64u, {f.call(0x8010A14Cu, kTeardown + 0x60u, {})});
    f.call(0x8004FFDCu, kTeardown + 0x6Cu, {f.call(0x80013BC4u, kTeardown + 0x68u, {})});
    f.call(0x800C0770u, kTeardown + 0x70u, {});  // TGameInfomation kill
    f.call(0x801727C4u, kTeardown + 0x74u, {});
    f.call(0x8017479Cu, kTeardown + 0x78u, {});
    f.call(0x801D64FCu, kTeardown + 0x8Cu, {f.call(0x8005328Cu, kTeardown + 0x7Cu, {}), c.mem_read8(kGame + 0x124u)});  // banks out
    f.call(0x80206818u, kTeardown + 0x90u, {});  // ScoreData free
    f.call(0x801DA1A0u, kTeardown + 0x98u, {f.call(0x80099B58u, kTeardown + 0x94u, {})});
    f.call(0x8004604Cu, kTeardown + 0x9Cu, {});  // LandDispManager kill
    f.call(kTaskSceneReset, kTeardown + 0xA4u, {f.call(kTaskRoot, kTeardown + 0xA0u, {})});
    f.call(0x801DD048u, kTeardown + 0xACu, {f.call(0x800DE308u, kTeardown + 0xA8u, {})});
    f.call(0x801D30B4u, kTeardown + 0xB4u, {0u});  // effect slot 0 back to its boot reference
    f.call(0x801D30B4u, kTeardown + 0xBCu, {3u});  // effect slot 3 unloads
    f.call(0x801A28FCu, kTeardown + 0xC4u, {f.call(0x80119560u, kTeardown + 0xC0u, {})});
    f.call(0x800CBC08u, kTeardown + 0xCCu, {f.call(0x800C9F6Cu, kTeardown + 0xC8u, {})});  // set data release (resource keys)
    f.call(0x800C8F68u, kTeardown + 0xD4u, {f.call(0x80021B08u, kTeardown + 0xD0u, {})});
    f.call(0x80177848u, kTeardown + 0xDCu, {manager});  // PATH.PTP
    f.call(0x80177760u, kTeardown + 0xE4u, {manager});  // light
    f.call(0x8034C1ECu, kTeardown + 0xECu, {f.call(0x801782ECu, kTeardown + 0xE8u, {})});
    f.call(0x80412764u, kTeardown + 0xF0u, {});  // motion-clip purge
    c.mem_write8(manager + 0x14u, 0u);
    u32 r = c.mem_read32(kDatOne);
    if (r != 0u) {
        r = f.call(0x8004CF90u, kTeardown + 0x10Cu, {r, 1u});  // the dat.one ONE object
        c.mem_write32(kDatOne, 0u);
    }
    f.call(0x801748E8u, kTeardown + 0x11Cu, {f.call(kActionController, kTeardown + 0x118u, {r})});
    return 1u;
}

// 0x80178C2C(manager, stage id, mode): StageManager ctor. Sets the TBGRead read pause (lifted by the init task's 30th
// update), the stage record (0x80203BC4) and the current-manager global, and opens the loading screen.
u32 manager_ctor(Cpu& c, u32 manager, u32 id, u32 mode) {
    Frame f(c, 0x20u, 28u, 0x10u);
    c.gpr[29] = id;
    c.gpr[28] = manager;
    c.gpr[30] = mode;
    f.call(0x802D2AB8u, kManagerCtor + 0x24u, {manager, 1u});  // phase-object base
    c.mem_write32(manager, 0x8052CF0Cu);
    c.mem_write32(manager + 8u, 0u);
    c.mem_write32(manager + 0x18u, 0u);  // 0x80178D24: the TFogSet holder, empty
    c.mem_write32(manager + 0x1Cu, 0u);
    f.call(0x80177CD0u, kManagerCtor + 0x48u, {manager + 0x20u});  // the font holder
    c.mem_write8(manager + 0x28u, 1u);
    c.mem_write8(manager + 0x29u, static_cast<u8>(mode));
    f.call(kReadPause, kManagerCtor + 0x5Cu, {1u});  // background reads paused from here
    c.mem_write8(manager + 0xCu, 0u);
    c.gpr[31] = kStageRecord;
    f.call(kRecordSet, kManagerCtor + 0x7Cu, {kStageRecord, id});
    c.mem_write8(manager + 0x14u, 0u);
    c.mem_write32(kCurrentManager, manager);
    c.mem_write8(mode_singleton(c), static_cast<u8>(mode));
    if (c.mem_read8(kGame + 0x126u) != 0u || low_byte(mode))
        f.call(0x802BF08Cu, kManagerCtor + 0xB4u, {0xFFFFFFFFu});  // the loading screen, no stage title
    else
        f.call(0x802BF08Cu, kManagerCtor + 0xC0u, {c.mem_read32(kStageRecord)});
    f.call(0x801762FCu, kManagerCtor + 0xC8u, {f.call(kActionController, kManagerCtor + 0xC4u, {})});
    c.mem_write32(manager + 8u, 0u);
    f.call(0x8003AEB8u, kManagerCtor + 0xD4u, {});  // TBlockManage globals reset (area 03)
    const u32 r = f.call(0x8004427Cu, kManagerCtor + 0xD8u, {});
    const double zero = static_cast<double>(std::bit_cast<float>(c.mem_read32(kZeroF32)));
    c.fpr[1].bits[0] = c.fpr[1].bits[1] = std::bit_cast<u64>(zero);
    f.call(0x80044670u, kManagerCtor + 0xE0u, {r});
    return manager;
}

// 0x80178B38(manager): StageManager vf +0x10, end requested.
void request_end(Cpu& c, u32 manager) {
    Frame f(c, 0x10u, 30u, 8u);
    c.gpr[30] = manager;
    c.mem_write32(f.call(kActionController, kRequestEnd + 0x18u, {}) + 0x10u, 2u);
    const u32 holder = f.call(0x800BB1D0u, kRequestEnd + 0x24u, {});
    c.gpr[31] = holder;
    f.call(0x801E3238u, kRequestEnd + 0x2Cu, {holder});
    f.call(0x801E31ECu, kRequestEnd + 0x34u, {holder});  // tree-pause resume request (applied after the walk, r2-04 1.3)
    c.mem_write32(holder + 0x30u, 0u);
    c.mem_write8(manager + 0xCu, 1u);
}

// The owners whose callees can leave to the dispatcher (a file read yields): written over the register image.
#include "stageload/guest_owners_continuable.h"

// ---- RestartAction 0x802062AC / ContinueAction 0x802046BC ----------------------------------------------------------
// action +4 state, +8 countdown. State 0 waits for 0x80044E38 == 1, resets the stage objects; state 1 (after the
// countdown) places the players and rebuilds their two holders; state 2 (after the countdown) creates a new
// TStageInitalizeTask(flags 2) under group 3 (Scene) - no file is read - and runs the row's restart / continue hook.
// The copy the actions make of the 0x10-byte record 0x8042F084 filled at sp+0x30, into sp+0x40, with byte +0 cleared.
void copy_effect_record(Cpu& c, const Frame& f) {
    const u32 b0 = c.mem_read8(f.at(0x30)), b1 = c.mem_read8(f.at(0x31));
    c.mem_write8(f.at(0x40), static_cast<u8>(b0));
    const u32 w34 = c.mem_read32(f.at(0x34)), w38 = c.mem_read32(f.at(0x38)), w3c = c.mem_read32(f.at(0x3C));
    c.mem_write8(f.at(0x41), static_cast<u8>(b1));
    c.mem_write32(f.at(0x44), w34);
    c.mem_write32(f.at(0x48), w38);
    c.mem_write32(f.at(0x4C), w3c);
    c.mem_write8(f.at(0x40), 0u);
}

// The per-player holder rebuild of state 1 (i = 0, 1), shared by both actions; `l` holds the 13 links, `attach` the
// action's own attach function (0x80206534 restart, 0x80204968 continue).
void rebuild_player_holders(Cpu& c, Frame& f, const u32* l, u32 attach) {
    for (u32 i = 0; i < 2u; ++i) {
        c.gpr[30] = i;  // the original's loop counter
        const u32 holder = f.call(kLoadingHolder, l[0], {});
        f.call(0x800A8F5Cu, l[1], {f.at(0x18), holder, i});
        f.call(0x800520B0u, l[2], {f.at(0x28), f.at(0x18)});
        f.call(0x80051CFCu, l[3], {f.at(0x18), 0xFFFFFFFFu});
        f.call(0x8005223Cu, l[4], {f.at(0x10), f.at(0x28)});
        f.call(0x800521ACu, l[5], {f.at(0x20), f.at(0x10)});
        f.call(0x800521ECu, l[6], {f.at(0x10), 0xFFFFFFFFu});
        if (c.mem_read32(f.at(0x20)) != 0u) {
            f.call(attach, l[7], {f.at(8), f.at(0x20)});
            f.call(0x800B82E0u, l[8], {f.at(8)});
            f.call(0x80051CFCu, l[9], {f.at(8), 0xFFFFFFFFu});
        }
        f.call(0x800521ECu, l[10], {f.at(0x20), 0xFFFFFFFFu});
        f.call(0x80051CFCu, l[11], {f.at(0x28), 0xFFFFFFFFu});
    }
    c.gpr[30] = 2u;
}

// state 0's effect-record step (both actions): 0x800A35D8 / 0x8042659C / 0x8042F084 / copy / 0x8042F0E8.
void effect_record_step(Cpu& c, Frame& f, const u32* l) {
    f.call(0x8042659Cu, l[1], {f.call(0x800A35D8u, l[0], {})});
    f.call(0x8042F084u, l[3], {f.at(0x30), f.call(0x800A35D8u, l[2], {})});
    copy_effect_record(c, f);
    f.call(0x8042F0E8u, l[5], {f.call(0x800A35D8u, l[4], {}), f.at(0x40)});
}

// Counts down +8; true when the countdown was already below 0 (the state's work runs).
bool countdown_expired(Cpu& c, u32 action) {
    const s32 before = static_cast<s32>(c.mem_read32(action + 8u));
    c.mem_write32(action + 8u, static_cast<u32>(before - 1));
    return before < 0;
}

void next_state(Cpu& c, u32 action, u32 state) {
    c.mem_write32(action + 8u, 2u);
    c.mem_write32(action + 4u, state);
}

// A new TStageInitalizeTask(flags 2) under group 3 (Scene: after all 13 subgroups in the walk, RE r2-04 1.1).
void new_init_task(Cpu& c, Frame& f, u32 link_new, u32 link_root, u32 link_group, u32 link_ctor) {
    const u32 m = f.call(kNew, link_new, {0x48u});
    c.gpr[31] = m;  // or. r31, r3, r3: the action pointer is not needed again
    if (m != 0u)
        f.call(kInitCtor, link_ctor, {m, f.call(kTaskGroup, link_group, {f.call(kTaskRoot, link_root, {}), 3u}), 2u});
}

void restart_update(Cpu& c, u32 action) {
    Frame f(c, 0x60u, 30u, 0x58u);
    c.gpr[31] = action;
    switch (static_cast<s32>(c.mem_read32(action + 4u))) {
    case 0: {
        if (f.call(0x80044E38u, kRestartUpdate + 0x40u, {}) != 1u) return;
        f.call(0x801FAEF4u, kRestartUpdate + 0x50u, {f.call(0x8010A14Cu, kRestartUpdate + 0x4Cu, {})});
        f.call(0x800CBBC8u, kRestartUpdate + 0x58u, {f.call(0x800C9F6Cu, kRestartUpdate + 0x54u, {})});
        f.call(0x80074DDCu, kRestartUpdate + 0x60u, {f.call(0x8006F87Cu, kRestartUpdate + 0x5Cu, {})});
        static constexpr u32 kLinks[] = {kRestartUpdate + 0x64u, kRestartUpdate + 0x68u, kRestartUpdate + 0x6Cu, kRestartUpdate + 0x78u, kRestartUpdate + 0xACu, kRestartUpdate + 0xB4u};
        effect_record_step(c, f, kLinks);
        next_state(c, action, 1u);
        return;
    }
    case 1: {
        if (!countdown_expired(c, action)) return;
        f.call(kStartReset, kRestartUpdate + 0xE8u, {f.call(kStartData, kRestartUpdate + 0xE0u, {}), 0u});
        f.call(kPlacePlayers, kRestartUpdate + 0xF0u, {0u});
        static constexpr u32 kLinks[] = {kRestartUpdate + 0xF8u, kRestartUpdate + 0x108u, kRestartUpdate + 0x114u, kRestartUpdate + 0x120u, kRestartUpdate + 0x12Cu, kRestartUpdate + 0x138u,
                                         kRestartUpdate + 0x144u, kRestartUpdate + 0x15Cu, kRestartUpdate + 0x164u, kRestartUpdate + 0x170u, kRestartUpdate + 0x17Cu, kRestartUpdate + 0x188u};
        rebuild_player_holders(c, f, kLinks, 0x80206534u);
        next_state(c, action, 2u);
        return;
    }
    case 2: {
        if (!countdown_expired(c, action)) return;
        new_init_task(c, f, kRestartUpdate + 0x1C0u, kRestartUpdate + 0x1CCu, kRestartUpdate + 0x1D4u, kRestartUpdate + 0x1E4u);
        f.call(kActionRequest, kRestartUpdate + 0x1F4u, {f.call(kActionController, kRestartUpdate + 0x1E8u, {}), 2u, 1u});
        f.call(0x800CBB80u, kRestartUpdate + 0x1FCu, {f.call(0x800C9F6Cu, kRestartUpdate + 0x1F8u, {})});
        f.call(0x8016E2D8u, kRestartUpdate + 0x204u, {f.call(0x8006D7D0u, kRestartUpdate + 0x200u, {})});
        f.call(0x80166130u, kRestartUpdate + 0x20Cu, {f.call(0x8012D448u, kRestartUpdate + 0x208u, {})});
        f.call(0x801A28DCu, kRestartUpdate + 0x214u, {f.call(0x80119560u, kRestartUpdate + 0x210u, {})});
        f.call(0x80048544u, kRestartUpdate + 0x21Cu, {f.call(0x800289B0u, kRestartUpdate + 0x218u, {})});
        f.call(kLoadingB, kRestartUpdate + 0x224u, {f.call(kLoadingHolder, kRestartUpdate + 0x220u, {})});
        record_singleton(c);
        if (const u32 row = find_row(c, static_cast<s32>(c.mem_read32(kStageRecord))); row != 0u) {
            if (const u32 hook = typed_row(row)->hooks.on_restart; hook != 0u) f.call(hook, kRestartUpdate + 0x254u, {row});
        }
        clear_start_floats(c, kR2 - 0x2DC0u, true);
        f.call(0x80337DC0u, kRestartUpdate + 0x274u, {kGame + 0x88u});
        if (StageLoadSink* sink = g_sink.load(std::memory_order_acquire); sink != nullptr) sink->on_restart(current_id(c));
        return;
    }
    default:
        return;
    }
}

void continue_update(Cpu& c, u32 action) {
    Frame f(c, 0x60u, 30u, 0x58u);
    c.gpr[31] = action;
    switch (static_cast<s32>(c.mem_read32(action + 4u))) {
    case 0: {
        if (f.call(0x80044E38u, kContinueUpdate + 0x40u, {}) != 1u) return;
        f.call(0x801FAEF4u, kContinueUpdate + 0x50u, {f.call(0x8010A14Cu, kContinueUpdate + 0x4Cu, {})});
        static constexpr u32 kLinks[] = {kContinueUpdate + 0x54u, kContinueUpdate + 0x58u, kContinueUpdate + 0x5Cu, kContinueUpdate + 0x68u, kContinueUpdate + 0x9Cu, kContinueUpdate + 0xA4u};
        effect_record_step(c, f, kLinks);
        f.call(0x800CBB40u, kContinueUpdate + 0xACu, {f.call(0x800C9F6Cu, kContinueUpdate + 0xA8u, {})});
        f.call(0x80074D44u, kContinueUpdate + 0xB4u, {f.call(0x8006F87Cu, kContinueUpdate + 0xB0u, {})});
        f.call(0x80166130u, kContinueUpdate + 0xBCu, {f.call(0x8012D448u, kContinueUpdate + 0xB8u, {})});
        next_state(c, action, 1u);
        return;
    }
    case 1: {
        if (!countdown_expired(c, action)) return;
        const u32 point = f.call(0x80178F10u, kContinueUpdate + 0xF0u, {f.call(kStartData, kContinueUpdate + 0xE8u, {}), 0u});
        if (c.mem_read32(point + 0x20u) == 0u) {
            f.call(0x800CBA3Cu, kContinueUpdate + 0x104u, {f.call(0x800C9F6Cu, kContinueUpdate + 0x100u, {})});
            f.call(kActionRequest, kContinueUpdate + 0x114u, {f.call(kActionController, kContinueUpdate + 0x108u, {}), 0xBu, 1u});
            return;
        }
        f.call(0x80178F34u, kContinueUpdate + 0x120u, {f.call(kStartData, kContinueUpdate + 0x11Cu, {})});
        f.call(0x80074C8Cu, kContinueUpdate + 0x128u, {f.call(0x8006F87Cu, kContinueUpdate + 0x124u, {})});
        f.call(kPlacePlayers, kContinueUpdate + 0x130u, {1u});
        static constexpr u32 kLinks[] = {kContinueUpdate + 0x138u, kContinueUpdate + 0x148u, kContinueUpdate + 0x154u, kContinueUpdate + 0x160u, kContinueUpdate + 0x16Cu, kContinueUpdate + 0x178u,
                                         kContinueUpdate + 0x184u, kContinueUpdate + 0x19Cu, kContinueUpdate + 0x1A4u, kContinueUpdate + 0x1B0u, kContinueUpdate + 0x1BCu, kContinueUpdate + 0x1C8u};
        rebuild_player_holders(c, f, kLinks, 0x80204968u);
        next_state(c, action, 2u);
        return;
    }
    case 2: {
        if (!countdown_expired(c, action)) return;
        f.call(0x800CBA3Cu, kContinueUpdate + 0x200u, {f.call(0x800C9F6Cu, kContinueUpdate + 0x1FCu, {})});
        new_init_task(c, f, kContinueUpdate + 0x208u, kContinueUpdate + 0x214u, kContinueUpdate + 0x21Cu, kContinueUpdate + 0x22Cu);
        f.call(kActionRequest, kContinueUpdate + 0x23Cu, {f.call(kActionController, kContinueUpdate + 0x230u, {}), 2u, 1u});
        f.call(0x801A28A8u, kContinueUpdate + 0x244u, {f.call(0x80119560u, kContinueUpdate + 0x240u, {})});
        f.call(0x8016E360u, kContinueUpdate + 0x24Cu, {f.call(0x8006D7D0u, kContinueUpdate + 0x248u, {})});
        f.call(0x80048544u, kContinueUpdate + 0x254u, {f.call(0x800289B0u, kContinueUpdate + 0x250u, {})});
        record_singleton(c);
        if (const u32 row = find_row(c, static_cast<s32>(c.mem_read32(kStageRecord))); row != 0u) {
            if (const u32 hook = typed_row(row)->hooks.on_continue; hook != 0u) f.call(hook, kContinueUpdate + 0x284u, {row});
        }
        clear_start_floats(c, kR2 - 0x2E10u, false);
        if (StageLoadSink* sink = g_sink.load(std::memory_order_acquire); sink != nullptr) sink->on_continue(current_id(c));
        return;
    }
    default:
        return;
    }
}

// ---- the owner table ---------------------------------------------------------------------------------------------
using Body = void (*)(Cpu&);
struct Owner {
    OwnedFunction info;
    Body body;
};

#define STAGELOAD_R(expr) [](Cpu& c) { c.gpr[3] = (expr); }
#define STAGELOAD_V(expr) [](Cpu& c) { expr; }

const Owner kOwners[] = {
    {{kResourceKeyRemove, "ResourceManager::remove"}, STAGELOAD_V(resource_remove(c, c.gpr[3], c.gpr[4]))},
    {{kResourceKeyDynamic, "ResourceManager::addDynamic"}, STAGELOAD_R(resource_add_dynamic(c, c.gpr[3], c.gpr[4]))},
    {{kResourceKeyAdd, "ResourceManager::add"}, STAGELOAD_R(resource_add(c, c.gpr[3], c.gpr[4], c.gpr[5]))},
    {{kRecordSingleton, "StageRecord singleton"}, STAGELOAD_R(record_singleton(c))},
    {{kMarkUsedTypes, "SetData::markUsedTypes (setid.bin)"},
     STAGELOAD_R(mark_used_types(c, c.gpr[3], c.gpr[4], c.gpr[5]))},
    {{kMission, "StageTable::mission"}, STAGELOAD_R(mission_of(c, c.gpr[4], c.gpr[5]))},
    {{kIndexOf, "StageTable::indexOf"}, STAGELOAD_R(static_cast<u32>(index_of(static_cast<s32>(c.gpr[4]))))},
    {{kFindRow, "StageTable::find"}, STAGELOAD_R(find_row(c, static_cast<s32>(c.gpr[4])))},
    {{kInitBlocksReady, "TStageInitalizeTask::blocksReady"}, STAGELOAD_R(init_blocks_ready(c, c.gpr[4]))},
    {{kInitUpdate, "TStageInitalizeTask::exec"}, STAGELOAD_V(init_update(c, c.gpr[3]))},
    {{kInitCtor, "TStageInitalizeTask::ctor"}, STAGELOAD_R(init_ctor(c, c.gpr[3], c.gpr[4], c.gpr[5]))},
    {{kDatRequest, "StageManager::requestDat"}, STAGELOAD_R(dat_request(c, c.gpr[3], c.gpr[4]))},
    {{kCurrentStageManager, "StageManager::current"}, STAGELOAD_R(c.mem_read32(kCurrentManager))},
    {{kTeardown, "StageManager::teardown"}, STAGELOAD_R(teardown(c, c.gpr[3]))},
    {{kRetryDat, "StageManager::retryDat"}, STAGELOAD_R(retry_dat(c, c.gpr[3]))},
    {{kModeSingleton, "StageManager mode singleton"}, STAGELOAD_R(mode_singleton(c))},
    {{kSetTeardown, "StageManager::setTeardown"}, STAGELOAD_V(c.mem_write32(c.gpr[3] + 8u, 3u))},
    {{kRequestEnd, "StageManager::requestEnd"}, STAGELOAD_V(request_end(c, c.gpr[3]))},
    {{kManagerCtor, "StageManager::ctor"}, STAGELOAD_R(manager_ctor(c, c.gpr[3], c.gpr[4], c.gpr[5]))},
    {{kRecordSet, "StageRecord::set"}, STAGELOAD_R(record_set(c, c.gpr[3], c.gpr[4]))},
    {{kRecordFlag20, "StageRecord::setFlag20"}, STAGELOAD_R(record_flag20(c, c.gpr[3], c.gpr[4]))},
    {{kContinueUpdate, "StageAction::ContinueAction::update"}, STAGELOAD_V(continue_update(c, c.gpr[3]))},
    {{kRestartUpdate, "StageAction::RestartAction::update"}, STAGELOAD_V(restart_update(c, c.gpr[3]))},
};

#undef STAGELOAD_R
#undef STAGELOAD_V

void install_owner(Cpu& c, const Owner& o) {
    const Body body = o.body;
    c.install_hle(o.info.address, [body](Cpu& cpu) {
        try {
            body(cpu);
        } catch (const Stopped&) {
            // guest_call already requested the stop.
        }
        return true;  // an owner never declines
    }, std::string("stageload: ") + o.info.name);
}

void install_resumable(Cpu& c, u32 address, const char* name, bool (*serve)(Cpu&, u32)) {
    c.install_hle(address, [serve, address](Cpu& cpu) {
        serve(cpu, address);
        return true;  // an owner never declines
    }, std::string("stageload: ") + name);
}

template <class F>
void for_each_resumable_entry(F&& f) {
    const auto sites = [&](const Resumable& owner, const u32* list, std::size_t n) {
        f(owner.address, owner.name, owner.serve);
        for (std::size_t i = 0; i < n; ++i) f(list[i], "entry: a call returned", owner.serve);
    };
    sites(kResumable[0], kBuildSites, std::size(kBuildSites));
    sites(kResumable[1], kStageUpdateSites, std::size(kStageUpdateSites));
    sites(kResumable[2], kResourceUpdateSites, std::size(kResourceUpdateSites));
    sites(kResumable[3], kResourceTaskSites, std::size(kResourceTaskSites));
}

std::vector<OwnedFunction> make_proven() {
    std::vector<OwnedFunction> out;
    for (const Owner& o : kOwners) out.push_back(o.info);
    for (const Resumable& r : kResumable) out.push_back({r.address, r.name});
    return out;
}
// Proven but left to the game: the setid marks (the setobj piece may own them; the integrator keeps one owner), and the
// stage-table / record leaves and singletons. Those are a few instructions each, called from dozens of places every
// frame; served through an owner entry they cost more than they do (A/B Westopolis: +1.7 % game-thread CPU with them
// installed). The owners above compute them inline, so nothing of the piece depends on them being owned.
bool installed_in_game(u32 address) {
    switch (address) {
    case kMarkUsedTypes:
    case kIndexOf:
    case kFindRow:
    case kMission:
    case kRecordFlag20:
    case kRecordSingleton:
    case kModeSingleton:
    case kCurrentStageManager:
    case kSetTeardown:
        return false;
    default:
        return true;
    }
}

std::vector<OwnedFunction> make_installed() {
    std::vector<OwnedFunction> out;
    for (const Owner& o : kOwners)
        if (installed_in_game(o.info.address)) out.push_back(o.info);
    for_each_resumable_entry([&](u32 a, const char* name, bool (*)(Cpu&, u32)) { out.push_back({a, name}); });
    return out;
}
const std::vector<OwnedFunction>& proven() {
    static const std::vector<OwnedFunction> v = make_proven();
    return v;
}
const std::vector<OwnedFunction>& installed() {
    static const std::vector<OwnedFunction> v = make_installed();
    return v;
}

}  // namespace

std::span<const OwnedFunction> owned_functions() noexcept { return proven(); }
std::span<const OwnedFunction> installed_owners() noexcept { return installed(); }

void set_sink(StageLoadSink* sink) noexcept { g_sink.store(sink, std::memory_order_release); }

void install(Cpu& c, bool everything_proven) {
    for (const Owner& o : kOwners)
        if (everything_proven || installed_in_game(o.info.address)) install_owner(c, o);
    for_each_resumable_entry([&](u32 a, const char* name, bool (*serve)(Cpu&, u32)) { install_resumable(c, a, name, serve); });
}

}  // namespace stageload::guest
