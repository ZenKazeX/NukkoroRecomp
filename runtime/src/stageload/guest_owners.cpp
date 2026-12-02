// Native owners of the stage-load flow (guest_owners.h). Every function below names its original; the comments give
// the original's order where it is not obvious. "link" values are the original's return addresses (call site + 4):
// values only, never fetched (liveness-roots: value-only).

#include "stageload/guest_owners.h"

#include "gekko/recomp.h"
#include "stageload/far_preload.h"
#include "stageload/stage_switches.h"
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
namespace sw = ::stageload::sw;  // the stage-loading debug switches (docs/STAGE_LOADING_SWITCHES.md)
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

// The original's stack frame for an owner that calls no guest code (the record setter): r1 moves to the frame, the
// caller's LR save word, the back chain and the saved registers are written as stwu / stw / stmw do. Every owner that
// calls guest code is resumable (guest_owners_resumable.h): none makes a nested guest call, which cannot cross a
// callee that leaves to the dispatcher.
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

// ---- TStageInitalizeTask (0x48 bytes) ----------------------------------------------------------------------------
// +0x28 flags (1 start: create players, 2 restart / continue), +0x2C settle count, +0x30 read-pause countdown (30),
// +0x34 start point (vec3), +0x40 point-set byte.
constexpr u32 kInitFlags = 0x28u, kInitSettle = 0x2Cu, kInitCountdown = 0x30u, kInitPoint = 0x34u, kInitPointSet = 0x40u;
constexpr s32 kReadPausePasses = 30;   // the countdown: the pause lifts in the 30th update
constexpr s32 kSettleUpdates = 3;      // updates with nothing left to wait for before the task ends

// ---- StageManager (0x2C bytes): +0x8 state, +0xC end requested, +0x14 init done, +0x18 TFogSet holder,
//      +0x20 font holder, +0x28 load PATH.PTP, +0x29 mode (0 play, 1 story event stage) -----------------------------

// The three floats the stage start clears and the camera-side reset that follows (build, retry, restart).
void clear_start_floats(Cpu& c, u32 zero_word, bool with_g1c) {
    const u32 zero = c.mem_read32(zero_word);
    c.mem_write32(kGame + 0x30u, zero);
    if (with_g1c) c.mem_write32(kGame + 0x1Cu, zero);
    c.mem_write32(kGame + 0x24u, zero);
}

// The owners whose callees can leave to the dispatcher (a file read yields): written over the register image.
#include "stageload/guest_owners_continuable.h"
// Every other owner that calls guest code: the same pattern (a callee can leave to the dispatcher anywhere: a sync
// read, the task walker of a Scene reset, a task kill).
#include "stageload/guest_owners_resumable.h"

// ---- the owner table ---------------------------------------------------------------------------------------------
using Body = void (*)(Cpu&);
struct Owner {
    OwnedFunction info;
    Body body;
};

#define STAGELOAD_R(expr) [](Cpu& c) { c.gpr[3] = (expr); }
#define STAGELOAD_V(expr) [](Cpu& c) { expr; }

const Owner kOwners[] = {
    {{kRecordSingleton, "StageRecord singleton"}, STAGELOAD_R(record_singleton(c))},
    {{kMarkUsedTypes, "SetData::markUsedTypes (setid.bin)"},
     STAGELOAD_R(mark_used_types(c, c.gpr[3], c.gpr[4], c.gpr[5]))},
    {{kMission, "StageTable::mission"}, STAGELOAD_R(mission_of(c, c.gpr[4], c.gpr[5]))},
    {{kIndexOf, "StageTable::indexOf"}, STAGELOAD_R(static_cast<u32>(index_of(static_cast<s32>(c.gpr[4]))))},
    {{kFindRow, "StageTable::find"}, STAGELOAD_R(find_row(c, static_cast<s32>(c.gpr[4])))},
    {{kCurrentStageManager, "StageManager::current"}, STAGELOAD_R(c.mem_read32(kCurrentManager))},
    {{kModeSingleton, "StageManager mode singleton"}, STAGELOAD_R(mode_singleton(c))},
    {{kSetTeardown, "StageManager::setTeardown"}, STAGELOAD_V(c.mem_write32(c.gpr[3] + 8u, 3u))},
    {{kRecordSet, "StageRecord::set"}, STAGELOAD_R(record_set(c, c.gpr[3], c.gpr[4]))},
    {{kRecordFlag20, "StageRecord::setFlag20"}, STAGELOAD_R(record_flag20(c, c.gpr[3], c.gpr[4]))},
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

// How often each return-site entry was entered (a callee had left to the dispatcher and came back there): the oracle
// checks that every site of every resumable owner was resumed. Counted only on that path.
constexpr std::size_t kMaxResumeSites = 512;
std::array<std::atomic<u64>, kMaxResumeSites> g_resumes{};

void install_resumable(Cpu& c, u32 address, const char* name, bool (*serve)(Cpu&, u32), std::size_t site_index) {
    c.install_hle(address, [serve, address, site_index](Cpu& cpu) {
        if (site_index < kMaxResumeSites) g_resumes[site_index].fetch_add(1u, std::memory_order_relaxed);
        serve(cpu, address);
        return true;  // an owner never declines
    }, std::string("stageload: ") + name);
}

template <class F>
void for_each_resumable_entry(F&& f) {
    for (const Resumable& owner : kResumable) {
        f(owner.address, owner.name, owner.serve);
        for (std::size_t i = 0; i < owner.count; ++i) f(owner.sites[i], "entry: a call returned", owner.serve);
    }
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
    for (const DeadRow& d : kDeadRows) out.push_back({d.address, "entry: dead code inside an owned extent"});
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
    std::size_t site = 0;
    for (const Resumable& owner : kResumable) {
        install_resumable(c, owner.address, owner.name, owner.serve, kMaxResumeSites);
        for (std::size_t i = 0; i < owner.count; ++i)
            install_resumable(c, owner.sites[i], "entry: a call returned", owner.serve, site++);
    }
    for (const DeadRow& d : kDeadRows) {
        const u32 address = d.address;
        c.install_hle(address, [address](Cpu& cpu) {
            cpu.request_stop(gekko::StopReason::ExecutionFault,
                             "stageload: dead code inside an owned extent entered at " + std::to_string(address));
            return true;
        }, "stageload: dead code inside an owned extent");
    }
}

std::vector<SiteCoverage> site_coverage() {
    std::vector<SiteCoverage> out;
    std::size_t site = 0;
    for (const Resumable& owner : kResumable)
        for (std::size_t i = 0; i < owner.count; ++i, ++site)
            out.push_back({owner.address, owner.sites[i], site < kMaxResumeSites ? g_resumes[site].load() : 0u});
    return out;
}

}  // namespace stageload::guest
