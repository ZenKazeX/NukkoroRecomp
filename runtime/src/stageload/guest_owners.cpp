// Native owners of the stage-load flow (guest_owners.h). Every function below names its original; the comments give
// the original's order where it is not obvious. "link" values are the original's return addresses (call site + 4):
// values only, never fetched (liveness-roots: value-only).

#include "stageload/guest_owners.h"

#include "gekko/native_guest_call.h"
#include "stageload/far_preload.h"
#include "stageload/stage_table.h"

#include <array>
#include <atomic>
#include <bit>
#include <initializer_list>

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
// written as stwu / stw do, and each callee runs with r1 at the frame (guest_call's own 16 bytes start 0x10 above it,
// and its back chain word is put back), so callee frames land where the original's callees put theirs.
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
        c_.gpr[1] = sp_ + 0x10u;
        u32 result = 0;
        const bool ok = gekko::guest_call(c_, target, link, args, result);
        c_.gpr[1] = sp_;
        c_.mem_write32(sp_, sp0_);
        if (!ok) throw Stopped{};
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
    c.mem_write32(record, id);
    record_singleton(c);
    const StageRecord r = stage_record(static_cast<s32>(c.mem_read32(record)));
    c.mem_write32(record + 4u, static_cast<u32>(r.index));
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

// 0x8001299C(rm, key, resource): add under a fixed key; 0 (and the resource is left to its caller, who leaks it) when
// the key is taken. Every add counts as pending.
u32 resource_add(Cpu& c, u32 rm, u32 key, u32 resource) {
    Frame f(c, 0x30u, 31u, 0x2Cu);
    const ResourceMap map{c, rm};
    c.mem_write32(f.at(8), key);
    c.mem_write32(f.at(0xC), resource);
    if (map.find(key) != map.end()) return 0u;
    c.mem_write32(f.at(0x18), key);
    c.mem_write32(f.at(0x1C), resource);
    f.call(kMapInsert, 0x80012A0Cu, {f.at(0x20), rm, f.at(0x18)});
    map.count_pending();
    return 1u;
}

// 0x800128D8(rm, resource): add under the first free key from the dynamic base (+0x14), 100 tries; -1 when full.
u32 resource_add_dynamic(Cpu& c, u32 rm, u32 resource) {
    Frame f(c, 0x40u, 28u, 0x30u);
    const ResourceMap map{c, rm};
    c.mem_write32(f.at(8), resource);
    const u32 base = c.mem_read32(rm + 0x14u);
    for (u32 i = 0; i < 100u; ++i) {
        const u32 key = base + i;
        c.mem_write32(f.at(0x14), key);
        if (map.find(key) != map.end()) continue;
        c.mem_write32(f.at(0xC), key);
        c.mem_write32(f.at(0x1C), key);
        c.mem_write32(f.at(0x20), resource);
        f.call(kMapInsert, 0x80012950u, {f.at(0x24), rm, f.at(0x1C)});
        map.count_pending();
        return key;
    }
    return 0xFFFFFFFFu;
}

// 0x800127F8(rm, key): unload (vf +0x10), delete (vf +8, 1) and erase the key's resource.
void resource_remove(Cpu& c, u32 rm, u32 key) {
    Frame f(c, 0x20u, 30u, 0x18u);
    const ResourceMap map{c, rm};
    c.mem_write32(f.at(8), key);
    const u32 node = map.find(key);
    if (node == map.end()) return;
    f.vcall(c.mem_read32(node + 0x10u), 0x10u, 0x80012850u, {c.mem_read32(node + 0x10u)});
    if (const u32 resource = c.mem_read32(node + 0x10u); resource != 0u)
        f.vcall(resource, 0x8u, 0x80012870u, {resource, 1u});
    f.call(kMapErase, 0x8001287Cu, {rm, f.at(8)});
}

// 0x80012A30(rm): the ResourceManagerTask pass. pending := 0; every resource whose state (vf +0x14) is not 3 (loaded)
// is loaded now (vf +0xC: synchronous at stage start) in ascending key order and counted. A resource that failed
// (state 4) is retried every pass and keeps the count above 0.
void resource_update(Cpu& c, u32 rm) {
    Frame f(c, 0x20u, 31u, 0x1Cu);
    const ResourceMap map{c, rm};
    c.mem_write32(rm + 0x10u, 0u);
    for (u32 node = map.begin(); node != map.end(); node = map.next(node)) {
        if (f.vcall(c.mem_read32(node + 0x10u), 0x14u, 0x80012A7Cu, {c.mem_read32(node + 0x10u)}) == 3u) continue;
        f.vcall(c.mem_read32(node + 0x10u), 0xCu, 0x80012A9Cu, {c.mem_read32(node + 0x10u)});
        map.count_pending();
    }
}

// 0x800122A0(task, f1 dt): ResourceManagerTask exec.
void resource_task_exec(Cpu& c) {
    Frame f(c, 0x10u);
    f.save_double(8u, 31u);
    const u32 rm = f.call(kResourceSingleton, 0x800122B8u, {});
    f.call(kResourceUpdate, 0x800122C0u, {rm});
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
    f.call(kTaskBaseCtor, 0x801776A0u, {task, group});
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
    const u32 bm = c.mem_read32(kBlockManage);
    if (bm == 0u || c.mem_read8(bm + 0x979u) == 0u) return 0u;
    if (c.mem_read8(bm + 0x978u) != 0u || c.mem_read32(bm + 0x40u) != 0u) return 0u;
    if ((start & 0xFFu) == 1u) {
        record_singleton(c);
        if ((row_flags(c, find_row(c, static_cast<s32>(c.mem_read32(kStageRecord)))) & kFlagTwoPlayers) == 0u) {
            f.call(kCreatePlayer, 0x80177454u, {0xEu, 0u, 0u});
        } else {
            s32 a = static_cast<s32>(c.mem_read32(kGame + 0x13Cu)), b = static_cast<s32>(c.mem_read32(kGame + 0x140u));
            if (a > 0x13 || a < 0xE) a = 0xE;
            if (b > 0x13 || b < 0xE) b = 0xE;
            f.call(kCreatePlayer, 0x8017749Cu, {static_cast<u32>(a), 0u, 0u});
            f.call(kCreatePlayer, 0x801774ACu, {static_cast<u32>(b), 1u, 1u});
        }
        f.call(kPlacePlayers, 0x801774B4u, {start});
    }
    record_singleton(c);
    if (const u32 row = find_row(c, -1); row != 0u && (row_flags(c, row) & kFlagFinalBoss) != 0u)
        f.call(kFinalBossAttach, 0x801774DCu, {c.mem_read32(kFinalBossArg)});
    f.call(kBlockSetPoint, 0x801774F0u, {c.mem_read32(kBlockManage), 0u});
    return 1u;
}

// 0x80177510(task): TStageInitalizeTask exec.
void init_update(Cpu& c, u32 task) {
    Frame f(c, 0x10u, 31u, 0xCu);
    // The read pause (set by StageManager's ctor) lifts in the 30th update: the countdown is decremented first.
    c.mem_write32(task + kInitCountdown, c.mem_read32(task + kInitCountdown) - 1u);
    if (c.mem_read32(task + kInitCountdown) == 0u) f.call(kReadPause, 0x80177544u, {0u});
    // Aim the landscape at the start point once TBlockManage exists (the dat.one callback creates it).
    if (c.mem_read8(task + kInitPointSet) == 0u && (c.mem_read32(task + kInitFlags) & 3u) != 0u) {
        if (c.mem_read32(kBlockManage) == 0u) return;
        const u32 start = f.call(kStartData, 0x80177570u, {});
        const u32 point = f.call(kStartPoint, 0x80177578u, {start, 0u});
        for (u32 k = 0; k < 12u; k += 4u) c.mem_write32(task + kInitPoint + k, c.mem_read32(point + k));
        f.call(kBlockSetPoint, 0x80177598u, {c.mem_read32(kBlockManage), task + kInitPoint});
        f.call(kBlockForceFlip, 0x801775A8u, {c.mem_read32(kBlockManage)});
        c.mem_write8(task + kInitPointSet, 1u);
    }
    if ((c.mem_read32(task + kInitFlags) & 1u) != 0u && low_byte(f.call(kInitBlocksReady, 0x801775D0u, {task, 1u})))
        c.mem_write32(task + kInitFlags, c.mem_read32(task + kInitFlags) & ~1u);
    if ((c.mem_read32(task + kInitFlags) & 2u) != 0u && low_byte(f.call(kInitBlocksReady, 0x801775FCu, {task, 0u})))
        c.mem_write32(task + kInitFlags, c.mem_read32(task + kInitFlags) & ~2u);
    if (c.mem_read32(task + kInitFlags) != 0u) return;
    c.mem_write32(task + kInitSettle, c.mem_read32(task + kInitSettle) + 1u);
    if (static_cast<s32>(c.mem_read32(task + kInitSettle)) < kSettleUpdates) return;
    if (const u32 manager = c.mem_read32(kCurrentManager); manager != 0u) {
        c.mem_write8(manager + 0x14u, 1u);  // StageManager "init done"
        f.call(kNowLoadingClose, 0x8017764Cu, {manager});
        f.call(kLoadingA, 0x80177654u, {f.call(kLoadingHolder, 0x80177650u, {})});
        f.call(kLoadingB, 0x8017765Cu, {f.call(kLoadingHolder, 0x80177658u, {})});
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
    const u32 id = c.mem_read32(kStageRecord);
    c.mem_write32(kPtpBuffer, 0u);
    c.mem_write32(kPtpObject, 0u);
    c.mem_write32(kDatOne, 0u);
    f.call(kSprintf, 0x801778B8u, {f.at(8), kDatStrings + 0xECu, id, id});
    u32 one = f.call(kNew, 0x801778C0u, {0x58u});
    if (one != 0u) one = f.call(0x8004CFD8u, 0x801778D4u, {one, 0u, 0u});
    c.mem_write32(kDatOne, one);
    if (one == 0u) return 0u;
    if (low_byte(async)) {
        f.call(kOSReport, 0x80177904u, {kDatStrings + 0x104u, f.at(8)});
        return f.call(0x8004CC94u, 0x80177924u, {c.mem_read32(kDatOne), f.at(8), 0x80177964u, manager, 0u, 0u});
    }
    f.call(kOSReport, 0x80177938u, {kDatStrings + 0x118u, f.at(8)});
    f.call(0x8004CE1Cu, 0x80177944u, {c.mem_read32(kDatOne), f.at(8)});
    f.call(0x80177964u, 0x8017794Cu, {manager});
    return 1u;
}

// 0x8017837C(manager): StageManager state 1, re-request dat.one until the reader accepts it.
u32 retry_dat(Cpu& c, u32 manager) {
    Frame f(c, 0x10u);
    if (!low_byte(f.call(kDatRequest, 0x80178390u, {manager, 1u}))) return 0u;
    clear_start_floats(c, kZeroF32, true);
    f.call(0x80337DC0u, 0x801783B8u, {kGame + 0x88u});
    return 1u;
}

// 0x801783D4(manager): the stage build (StageManager state 0). Every task creation, allocation and loose-file read of
// a stage start, in the original's order (RE 06 section 2.1); the object archives are only queued here and load in
// the next ResourceManagerTask pass.
u32 build(Cpu& c, u32 manager) {
    Frame f(c, 0x70u, 28u, 0x50u);
    f.save_double(0x60u, 31u);
    f.save_paired(0x68u, 31u);
    u32 r = f.call(kStartData, 0x801783F4u, {});
    f.call(kStartReset, 0x801783FCu, {r, 1u});
    // Task groups and the stage's first tasks: SetManagerTask and TStageInitalizeTask under group 6 (Manager).
    const u32 g6 = f.call(kTaskGroup, 0x80178408u, {f.call(kTaskRoot, 0x80178400u, {}), 6u});
    if (const u32 m = f.call(kNew, 0x80178418u, {0x28u}); m != 0u) f.call(0x800CB820u, 0x80178428u, {m, g6});
    if (const u32 m = f.call(kNew, 0x80178430u, {0x48u}); m != 0u) f.call(kInitCtor, 0x80178444u, {m, g6, 1u});
    f.call(0x801D3188u, 0x8017844Cu, {0u});  // effect slot 0: CommonEffect (boot reference + 1)
    f.call(0x801D3188u, 0x80178454u, {3u});  // effect slot 3: the stage's boss effects (queued)
    mode_singleton(c);
    if (low_byte(f.call(0x8025E114u, 0x8017845Cu, {}))) c.mem_write8(kGame + 0xC0u, 1u);
    // ActStageController (BGM name) for a play-mode stage that is not a two-player row.
    if (c.mem_read8(manager + 0x29u) == 0u && c.mem_read8(kGame + 0x126u) == 0u) {
        record_singleton(c);
        if ((row_flags(c, find_row(c, -1)) & kFlagTwoPlayers) == 0u)
            f.call(0x801D3D20u, 0x801784C0u, {g6, c.mem_read32(kStageRecord)});
    }
    const u32 g8 = f.call(kTaskGroup, 0x801784CCu, {f.call(kTaskRoot, 0x801784C4u, {}), 8u});
    f.call(0x801DA1ECu, 0x801784D8u, {f.call(0x80099B58u, 0x801784D4u, {})});
    if (const u32 m = f.call(kNew, 0x801784E0u, {0x28u}); m != 0u) f.call(0x801DA140u, 0x801784F0u, {m, g8});
    const u32 g9 = f.call(kTaskGroup, 0x801784FCu, {f.call(kTaskRoot, 0x801784F4u, {}), 9u});
    if (const u32 m = f.call(kNew, 0x8017850Cu, {0x28u}); m != 0u) f.call(0x800C9518u, 0x8017851Cu, {m, g9});
    // EffectManageTask: its manager takes the 1 MiB effect heap.
    const u32 g16 = f.call(kTaskGroup, 0x80178528u, {f.call(kTaskRoot, 0x80178520u, {}), 0x10u});
    if (const u32 m = f.call(kNew, 0x80178538u, {0x30u}); m != 0u) f.call(0x801D2498u, 0x8017854Cu, {m, g16, 0x100000u});
    // Game modes 4 and 5: TStageKeyNoInput (input blocked for 60 passes).
    if (const u32 mode = c.mem_read32(kGame + 0x38u); mode == 4u || mode == 5u) {
        if (const u32 m = f.call(kNew, 0x80178570u, {0x38u}); m != 0u) {
            const double delay = static_cast<double>(std::bit_cast<float>(c.mem_read32(kKeyNoInputDelay)));
            c.fpr[1].bits[0] = c.fpr[1].bits[1] = std::bit_cast<u64>(delay);
            f.call(0x801771ECu, 0x80178584u, {m, g6});
        }
    }
    f.call(0x80206868u, 0x80178588u, {});  // common/ScoreData.bin
    f.call(0x800460C0u, 0x80178598u, {f.call(kTaskGroup, 0x80178594u, {f.call(kTaskRoot, 0x8017858Cu, {}), 0xAu})});
    // Land +0x180C and G+0x74 := the stage-data table's float for this stage index (copied as stored).
    const u32 index = c.mem_read32(kStageRecord + 4u);
    const u32 table = f.call(0x800CBE8Cu, 0x801785A8u, {});
    const u32 value = c.mem_read32(table + index * 0xC0u + 0xB4u);
    c.mem_write32(kGame + 0x74u, value);
    const u32 land = f.call(0x8003A868u, 0x801785C4u, {});
    c.mem_write32(land + 0x180Cu, value);
    f.call(0x8003A868u, 0x801785CCu, {});
    f.call(0x801D2204u, 0x801785DCu, {c.mem_read32(0x8051E328u + 0x14u)});  // FullScreenShimmerDraw
    const u32 g15 = f.call(kTaskGroup, 0x801785E8u, {f.call(kTaskRoot, 0x801785E0u, {}), 0xFu});
    f.call(0x801E79ACu, 0x801785F0u, {g15});  // TargetManager
    f.call(0x80058B2Cu, 0x801785F8u, {g15});  // BulletManager
    const u32 missions = f.call(0x8006D7D0u, 0x801785FCu, {});
    f.call(0x8016E4ECu, 0x80178608u, {missions, g15, c.mem_read32(kStageRecord + 4u)});
    f.call(0x80297B30u, 0x80178610u, {g15});  // PlayerPostManager
    f.call(kTaskGroup, 0x8017861Cu, {f.call(kTaskRoot, 0x80178614u, {}), 3u});
    c.mem_write8(manager + 0x14u, 0u);
    // Sound: the stage's banks (7 .mlt whole-file reads through the heap to ARAM) and AudioDataStage.
    const u32 id_at_audio = c.mem_read32(kStageRecord);
    f.call(0x801D66E0u, 0x8017864Cu,
           {f.call(0x8005328Cu, 0x80178634u, {}), c.mem_read32(kStageRecord + 4u), id_at_audio, c.mem_read8(kGame + 0x124u)});
    if (c.mem_read8(manager + 0x29u) != 0u || c.mem_read8(kGame + 0x126u) != 0u)
        f.call(0x801D5218u, 0x80178674u, {f.call(0x8005328Cu, 0x80178670u, {})});
    // The stage font, handed to the two text managers.
    f.call(kSprintf, 0x80178688u, {f.at(0x28), kStageFormat, c.mem_read32(kStageRecord)});
    u32 font = f.call(kNew, 0x80178690u, {0x74u});
    if (font != 0u) font = f.call(0x8004ABF8u, 0x801786A4u, {font, f.at(0x28), 1u});
    f.call(0x80177EE0u, 0x801786B0u, {f.at(0x20), font});
    f.call(0x80177EA0u, 0x801786BCu, {manager + 0x20u, f.at(0x20)});
    f.call(0x800BA09Cu, 0x801786C8u, {f.at(0x20), 0xFFFFFFFFu});
    f.call(0x80177E60u, 0x801786D4u, {f.at(0x18), manager + 0x20u});
    f.call(0x801FB3CCu, 0x801786E0u, {f.call(0x8010A14Cu, 0x801786D8u, {}), f.at(0x18)});
    f.call(0x8010A264u, 0x801786ECu, {f.at(0x18), 0xFFFFFFFFu});
    f.call(0x80177E60u, 0x801786F8u, {f.at(0x10), manager + 0x20u});
    f.call(0x802E5EF4u, 0x80178704u, {f.call(0x801178FCu, 0x801786FCu, {}), f.at(0x10)});
    f.call(0x8010A264u, 0x80178710u, {f.at(0x10), 0xFFFFFFFFu});
    // Set data (area 01): setid.bin, the layouts, and the preload pass that queues the object archives.
    const u32 set = f.call(0x800C9F6Cu, 0x80178714u, {});
    f.call(0x800CBC54u, 0x80178720u, {set, c.mem_read32(kStageRecord), c.mem_read32(kStageRecord + 4u)});
    f.call(0x801A2CFCu, 0x80178728u, {f.call(0x80119560u, 0x80178724u, {})});
    f.call(0x801D0CE0u, 0x80178730u, {f.call(0x800D55D4u, 0x8017872Cu, {})});  // camera pre / post tasks
    f.call(0x801CEC6Cu, 0x8017873Cu, {f.call(0x80099D20u, 0x80178734u, {}), c.mem_read32(kStageRecord)});  // cam.dat
    f.call(0x801727C4u, 0x80178740u, {});
    f.call(0x80177798u, 0x80178748u, {manager});  // light.bin
    f.call(0x8034C25Cu, 0x80178750u, {f.call(0x801782ECu, 0x8017874Cu, {})});
    f.call(0x801747A0u, 0x80178758u, {f.call(0x801727C4u, 0x80178754u, {})});  // stage-action task
    f.call(0x800C0794u, 0x8017875Cu, {});  // TGameInfomation (HUD)
    record_singleton(c);
    if (const u32 row = find_row(c, static_cast<s32>(c.mem_read32(kStageRecord))); row != 0u) {
        if (const u32 hook = typed_row(row)->hooks.build; hook != 0u) f.call(hook, 0x80178784u, {row});
    }
    f.call(0x80345228u, 0x80178788u, {});  // per-stage colour words
    // TFogSet: queues the .fog asynchronously (area 05).
    u32 fog = f.call(kNew, 0x80178790u, {0x30u});
    if (fog != 0u) {
        const u32 land_disp = f.call(0x800461A0u, 0x8017879Cu, {});
        fog = f.call(0x8016AD3Cu, 0x801787B0u, {fog, c.mem_read32(land_disp + 8u), 0u});
    }
    f.call(0x801788C4u, 0x801787C0u, {f.at(8), fog});
    f.call(0x80178834u, 0x801787CCu, {manager + 0x18u, f.at(8)});
    f.call(0x80178874u, 0x801787D8u, {f.at(8), 0xFFFFFFFFu});
    // dat.one, asynchronously (it starts once the read pause lifts).
    const bool requested = low_byte(f.call(kDatRequest, 0x801787E4u, {manager, 1u}));
    if (StageLoadSink* sink = g_sink.load(std::memory_order_acquire); sink != nullptr) {
        sink->on_build_end(current_id(c), static_cast<int>(c.mem_read32(kStageRecord + 4u)));
        if (requested) sink->on_dat_requested(current_id(c));
    }
    if (!requested) return 0u;
    clear_start_floats(c, kZeroF32, true);
    f.call(0x80337DC0u, 0x8017880Cu, {kGame + 0x88u});
    return 1u;
}

// 0x801781B8(manager): the teardown (StageManager state 3). Releases in the original's order; the boot-resident
// CommonEffect / shadow.one / sound bank 0 keep their boot references.
u32 teardown(Cpu& c, u32 manager) {
    Frame f(c, 0x10u, 30u, 8u);
    const u32 id = c.mem_read32(kStageRecord);
    if (StageLoadSink* sink = g_sink.load(std::memory_order_acquire); sink != nullptr) sink->on_teardown(static_cast<s32>(id));
    record_singleton(c);
    if (const u32 row = find_row(c, static_cast<s32>(id)); row != 0u) {
        if (const u32 hook = typed_row(row)->hooks.teardown; hook != 0u) f.call(hook, 0x80178200u, {row});
    }
    f.call(0x803451D4u, 0x80178204u, {});
    f.call(0x80178358u, 0x8017820Cu, {f.call(0x80117960u, 0x80178208u, {})});
    f.call(0x802E5ED0u, 0x80178214u, {f.call(0x801178FCu, 0x80178210u, {})});
    f.call(0x801FB30Cu, 0x8017821Cu, {f.call(0x8010A14Cu, 0x80178218u, {})});
    f.call(0x8004FFDCu, 0x80178224u, {f.call(0x80013BC4u, 0x80178220u, {})});
    f.call(0x800C0770u, 0x80178228u, {});  // TGameInfomation kill
    f.call(0x801727C4u, 0x8017822Cu, {});
    f.call(0x8017479Cu, 0x80178230u, {});
    f.call(0x801D64FCu, 0x80178244u, {f.call(0x8005328Cu, 0x80178234u, {}), c.mem_read8(kGame + 0x124u)});  // banks out
    f.call(0x80206818u, 0x80178248u, {});  // ScoreData free
    f.call(0x801DA1A0u, 0x80178250u, {f.call(0x80099B58u, 0x8017824Cu, {})});
    f.call(0x8004604Cu, 0x80178254u, {});  // LandDispManager kill
    f.call(kTaskSceneReset, 0x8017825Cu, {f.call(kTaskRoot, 0x80178258u, {})});
    f.call(0x801DD048u, 0x80178264u, {f.call(0x800DE308u, 0x80178260u, {})});
    f.call(0x801D30B4u, 0x8017826Cu, {0u});  // effect slot 0 back to its boot reference
    f.call(0x801D30B4u, 0x80178274u, {3u});  // effect slot 3 unloads
    f.call(0x801A28FCu, 0x8017827Cu, {f.call(0x80119560u, 0x80178278u, {})});
    f.call(0x800CBC08u, 0x80178284u, {f.call(0x800C9F6Cu, 0x80178280u, {})});  // set data release (resource keys)
    f.call(0x800C8F68u, 0x8017828Cu, {f.call(0x80021B08u, 0x80178288u, {})});
    f.call(0x80177848u, 0x80178294u, {manager});  // PATH.PTP
    f.call(0x80177760u, 0x8017829Cu, {manager});  // light
    f.call(0x8034C1ECu, 0x801782A4u, {f.call(0x801782ECu, 0x801782A0u, {})});
    f.call(0x80412764u, 0x801782A8u, {});  // motion-clip purge
    c.mem_write8(manager + 0x14u, 0u);
    u32 r = c.mem_read32(kDatOne);
    if (r != 0u) {
        r = f.call(0x8004CF90u, 0x801782C4u, {r, 1u});  // the dat.one ONE object
        c.mem_write32(kDatOne, 0u);
    }
    f.call(0x801748E8u, 0x801782D4u, {f.call(kActionController, 0x801782D0u, {r})});
    return 1u;
}

// 0x80178C2C(manager, stage id, mode): StageManager ctor. Sets the TBGRead read pause (lifted by the init task's 30th
// update), the stage record (0x80203BC4) and the current-manager global, and opens the loading screen.
u32 manager_ctor(Cpu& c, u32 manager, u32 id, u32 mode) {
    Frame f(c, 0x20u, 28u, 0x10u);
    f.call(0x802D2AB8u, 0x80178C50u, {manager, 1u});  // phase-object base
    c.mem_write32(manager, 0x8052CF0Cu);
    c.mem_write32(manager + 8u, 0u);
    c.mem_write32(manager + 0x18u, 0u);  // 0x80178D24: the TFogSet holder, empty
    c.mem_write32(manager + 0x1Cu, 0u);
    f.call(0x80177CD0u, 0x80178C74u, {manager + 0x20u});  // the font holder
    c.mem_write8(manager + 0x28u, 1u);
    c.mem_write8(manager + 0x29u, static_cast<u8>(mode));
    f.call(kReadPause, 0x80178C88u, {1u});  // background reads paused from here
    c.mem_write8(manager + 0xCu, 0u);
    f.call(kRecordSet, 0x80178CA8u, {kStageRecord, id});
    c.mem_write8(manager + 0x14u, 0u);
    c.mem_write32(kCurrentManager, manager);
    c.mem_write8(mode_singleton(c), static_cast<u8>(mode));
    if (c.mem_read8(kGame + 0x126u) != 0u || low_byte(mode))
        f.call(0x802BF08Cu, 0x80178CE0u, {0xFFFFFFFFu});  // the loading screen, no stage title
    else
        f.call(0x802BF08Cu, 0x80178CECu, {c.mem_read32(kStageRecord)});
    f.call(0x801762FCu, 0x80178CF4u, {f.call(kActionController, 0x80178CF0u, {})});
    c.mem_write32(manager + 8u, 0u);
    f.call(0x8003AEB8u, 0x80178D00u, {});  // TBlockManage globals reset (area 03)
    const u32 r = f.call(0x8004427Cu, 0x80178D04u, {});
    const double zero = static_cast<double>(std::bit_cast<float>(c.mem_read32(kZeroF32)));
    c.fpr[1].bits[0] = c.fpr[1].bits[1] = std::bit_cast<u64>(zero);
    f.call(0x80044670u, 0x80178D0Cu, {r});
    return manager;
}

// 0x80178B38(manager): StageManager vf +0x10, end requested.
void request_end(Cpu& c, u32 manager) {
    Frame f(c, 0x10u, 30u, 8u);
    c.mem_write32(f.call(kActionController, 0x80178B50u, {}) + 0x10u, 2u);
    const u32 holder = f.call(0x800BB1D0u, 0x80178B5Cu, {});
    f.call(0x801E3238u, 0x80178B64u, {holder});
    f.call(0x801E31ECu, 0x80178B6Cu, {holder});  // tree-pause resume request (applied after the walk, r2-04 1.3)
    c.mem_write32(holder + 0x30u, 0u);
    c.mem_write8(manager + 0xCu, 1u);
}

// The "request InitAction" step after a successful build or retry (0x80178A48).
void request_init_action(Frame& f, Cpu& c, u32 manager, u32 holder_link, u32 controller_link, u32 request_link) {
    c.mem_write32(manager + 8u, 2u);
    const u32 holder = f.call(0x800BB1D0u, holder_link, {});
    c.mem_write32(holder + 0x30u, 1u);
    f.call(kActionRequest, request_link, {f.call(kActionController, controller_link, {holder}), 2u, 0u});
}

// 0x80178A48(manager): StageManager update. 0 build, 1 retry dat.one, 2 run, 3 teardown (returns the exit code).
u32 stage_update(Cpu& c, u32 manager) {
    Frame f(c, 0x10u, 31u, 0xCu);
    switch (static_cast<s32>(c.mem_read32(manager + 8u))) {
    case 0:
        if (low_byte(f.call(kBuild, 0x80178A8Cu, {manager})))
            request_init_action(f, c, manager, 0x80178AA0u, 0x80178AACu, 0x80178AB8u);
        else
            c.mem_write32(manager + 8u, 1u);
        return 1u;
    case 1:
        if (low_byte(f.call(kRetryDat, 0x80178ACCu, {manager})))
            request_init_action(f, c, manager, 0x80178AE0u, 0x80178AECu, 0x80178AF8u);
        return 1u;
    case 2:
        f.call(0x8017813Cu, 0x80178B00u, {manager});
        return 1u;
    case 3: {
        const u32 done = f.call(kTeardown, 0x80178B08u, {manager});
        return c.mem_read32(f.call(kActionController, 0x80178B0Cu, {done}) + 0x10u);
    }
    default:
        return 1u;
    }
}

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
void new_init_task(Frame& f, u32 link_new, u32 link_root, u32 link_group, u32 link_ctor) {
    if (const u32 m = f.call(kNew, link_new, {0x48u}); m != 0u)
        f.call(kInitCtor, link_ctor, {m, f.call(kTaskGroup, link_group, {f.call(kTaskRoot, link_root, {}), 3u}), 2u});
}

void restart_update(Cpu& c, u32 action) {
    Frame f(c, 0x60u, 30u, 0x58u);
    switch (static_cast<s32>(c.mem_read32(action + 4u))) {
    case 0: {
        if (f.call(0x80044E38u, 0x802062ECu, {}) != 1u) return;
        f.call(0x801FAEF4u, 0x802062FCu, {f.call(0x8010A14Cu, 0x802062F8u, {})});
        f.call(0x800CBBC8u, 0x80206304u, {f.call(0x800C9F6Cu, 0x80206300u, {})});
        f.call(0x80074DDCu, 0x8020630Cu, {f.call(0x8006F87Cu, 0x80206308u, {})});
        static constexpr u32 kLinks[] = {0x80206310u, 0x80206314u, 0x80206318u, 0x80206324u, 0x80206358u, 0x80206360u};
        effect_record_step(c, f, kLinks);
        next_state(c, action, 1u);
        return;
    }
    case 1: {
        if (!countdown_expired(c, action)) return;
        f.call(kStartReset, 0x80206394u, {f.call(kStartData, 0x8020638Cu, {}), 0u});
        f.call(kPlacePlayers, 0x8020639Cu, {0u});
        static constexpr u32 kLinks[] = {0x802063A4u, 0x802063B4u, 0x802063C0u, 0x802063CCu, 0x802063D8u, 0x802063E4u,
                                         0x802063F0u, 0x80206408u, 0x80206410u, 0x8020641Cu, 0x80206428u, 0x80206434u};
        rebuild_player_holders(c, f, kLinks, 0x80206534u);
        next_state(c, action, 2u);
        return;
    }
    case 2: {
        if (!countdown_expired(c, action)) return;
        new_init_task(f, 0x8020646Cu, 0x80206478u, 0x80206480u, 0x80206490u);
        f.call(kActionRequest, 0x802064A0u, {f.call(kActionController, 0x80206494u, {}), 2u, 1u});
        f.call(0x800CBB80u, 0x802064A8u, {f.call(0x800C9F6Cu, 0x802064A4u, {})});
        f.call(0x8016E2D8u, 0x802064B0u, {f.call(0x8006D7D0u, 0x802064ACu, {})});
        f.call(0x80166130u, 0x802064B8u, {f.call(0x8012D448u, 0x802064B4u, {})});
        f.call(0x801A28DCu, 0x802064C0u, {f.call(0x80119560u, 0x802064BCu, {})});
        f.call(0x80048544u, 0x802064C8u, {f.call(0x800289B0u, 0x802064C4u, {})});
        f.call(kLoadingB, 0x802064D0u, {f.call(kLoadingHolder, 0x802064CCu, {})});
        record_singleton(c);
        if (const u32 row = find_row(c, static_cast<s32>(c.mem_read32(kStageRecord))); row != 0u) {
            if (const u32 hook = typed_row(row)->hooks.on_restart; hook != 0u) f.call(hook, 0x80206500u, {row});
        }
        clear_start_floats(c, kR2 - 0x2DC0u, true);
        f.call(0x80337DC0u, 0x80206520u, {kGame + 0x88u});
        if (StageLoadSink* sink = g_sink.load(std::memory_order_acquire); sink != nullptr) sink->on_restart(current_id(c));
        return;
    }
    default:
        return;
    }
}

void continue_update(Cpu& c, u32 action) {
    Frame f(c, 0x60u, 30u, 0x58u);
    switch (static_cast<s32>(c.mem_read32(action + 4u))) {
    case 0: {
        if (f.call(0x80044E38u, 0x802046FCu, {}) != 1u) return;
        f.call(0x801FAEF4u, 0x8020470Cu, {f.call(0x8010A14Cu, 0x80204708u, {})});
        static constexpr u32 kLinks[] = {0x80204710u, 0x80204714u, 0x80204718u, 0x80204724u, 0x80204758u, 0x80204760u};
        effect_record_step(c, f, kLinks);
        f.call(0x800CBB40u, 0x80204768u, {f.call(0x800C9F6Cu, 0x80204764u, {})});
        f.call(0x80074D44u, 0x80204770u, {f.call(0x8006F87Cu, 0x8020476Cu, {})});
        f.call(0x80166130u, 0x80204778u, {f.call(0x8012D448u, 0x80204774u, {})});
        next_state(c, action, 1u);
        return;
    }
    case 1: {
        if (!countdown_expired(c, action)) return;
        const u32 point = f.call(0x80178F10u, 0x802047ACu, {f.call(kStartData, 0x802047A4u, {}), 0u});
        if (c.mem_read32(point + 0x20u) == 0u) {
            f.call(0x800CBA3Cu, 0x802047C0u, {f.call(0x800C9F6Cu, 0x802047BCu, {})});
            f.call(kActionRequest, 0x802047D0u, {f.call(kActionController, 0x802047C4u, {}), 0xBu, 1u});
            return;
        }
        f.call(0x80178F34u, 0x802047DCu, {f.call(kStartData, 0x802047D8u, {})});
        f.call(0x80074C8Cu, 0x802047E4u, {f.call(0x8006F87Cu, 0x802047E0u, {})});
        f.call(kPlacePlayers, 0x802047ECu, {1u});
        static constexpr u32 kLinks[] = {0x802047F4u, 0x80204804u, 0x80204810u, 0x8020481Cu, 0x80204828u, 0x80204834u,
                                         0x80204840u, 0x80204858u, 0x80204860u, 0x8020486Cu, 0x80204878u, 0x80204884u};
        rebuild_player_holders(c, f, kLinks, 0x80204968u);
        next_state(c, action, 2u);
        return;
    }
    case 2: {
        if (!countdown_expired(c, action)) return;
        f.call(0x800CBA3Cu, 0x802048BCu, {f.call(0x800C9F6Cu, 0x802048B8u, {})});
        new_init_task(f, 0x802048C4u, 0x802048D0u, 0x802048D8u, 0x802048E8u);
        f.call(kActionRequest, 0x802048F8u, {f.call(kActionController, 0x802048ECu, {}), 2u, 1u});
        f.call(0x801A28A8u, 0x80204900u, {f.call(0x80119560u, 0x802048FCu, {})});
        f.call(0x8016E360u, 0x80204908u, {f.call(0x8006D7D0u, 0x80204904u, {})});
        f.call(0x80048544u, 0x80204910u, {f.call(0x800289B0u, 0x8020490Cu, {})});
        record_singleton(c);
        if (const u32 row = find_row(c, static_cast<s32>(c.mem_read32(kStageRecord))); row != 0u) {
            if (const u32 hook = typed_row(row)->hooks.on_continue; hook != 0u) f.call(hook, 0x80204940u, {row});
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
    {{kResourceTaskExec, "ResourceManagerTask::exec"}, STAGELOAD_V(resource_task_exec(c))},
    {{kResourceKeyRemove, "ResourceManager::remove"}, STAGELOAD_V(resource_remove(c, c.gpr[3], c.gpr[4]))},
    {{kResourceKeyDynamic, "ResourceManager::addDynamic"}, STAGELOAD_R(resource_add_dynamic(c, c.gpr[3], c.gpr[4]))},
    {{kResourceKeyAdd, "ResourceManager::add"}, STAGELOAD_R(resource_add(c, c.gpr[3], c.gpr[4], c.gpr[5]))},
    {{kResourceUpdate, "ResourceManager::update"}, STAGELOAD_V(resource_update(c, c.gpr[3]))},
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
    {{kBuild, "StageManager::build"}, STAGELOAD_R(build(c, c.gpr[3]))},
    {{kModeSingleton, "StageManager mode singleton"}, STAGELOAD_R(mode_singleton(c))},
    {{kStageUpdate, "StageManager::update"}, STAGELOAD_R(stage_update(c, c.gpr[3]))},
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

constexpr std::size_t kOwnerCount = sizeof(kOwners) / sizeof(kOwners[0]);

const std::array<OwnedFunction, kOwnerCount> kInfos = [] {
    std::array<OwnedFunction, kOwnerCount> out{};
    for (std::size_t i = 0; i < kOwnerCount; ++i) out[i] = kOwners[i].info;
    return out;
}();

void install_owner(Cpu& c, const Owner& o) {
    const Body body = o.body;
    c.install_hle(o.info.address, [body](Cpu& cpu) {
        try {
            body(cpu);
        } catch (const Stopped&) {
            // guest_call already requested the stop.
        }
        return true;  // an owner never declines
    }, o.info.name);
}

}  // namespace

std::span<const OwnedFunction> owned_functions() noexcept { return kInfos; }

void set_sink(StageLoadSink* sink) noexcept { g_sink.store(sink, std::memory_order_release); }

void install(Cpu& c) {
    for (const Owner& o : kOwners) install_owner(c, o);
}

bool install_one(Cpu& c, u32 address) {
    for (const Owner& o : kOwners) {
        if (o.info.address == address) {
            install_owner(c, o);
            return true;
        }
    }
    return false;
}

}  // namespace stageload::guest
