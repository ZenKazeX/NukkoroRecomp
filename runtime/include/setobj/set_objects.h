#pragma once

// Set objects: the native model of the game's layout (set) objects - the layout files, the per-entry flags, the
// spawn / leave range arithmetic, the class registry and the "extended range" interface for Far World.
//
// Shadow the Hedgehog (GameCube PAL GUPP8P, main.dol). Evidence: the reverse-engineering record
// H:\ShadowTheHedgehogDiskGC_Extract\distance-streaming-re (area 01 "set objects", area 02, round-2 r2-02) and the
// original instructions cited below. Contract, proofs and status: docs/distance-streaming/setobj/README.md.
//
// This header is PURE C++20: no guest memory, no CPU, no GameCube limit that the game cannot observe. The guest owners
// that keep the running game bit-exact (gekko/native_set_manager.h) use the arithmetic below, so the game and the
// native model share one definition of every rule.
//
// What is native and modern here:
//  - layout files are parsed into native records (64-bit sizes, std::vector storage, no 0x800-entry or 0x10000-byte
//    misc-pool limit; the limits are checked by the guest owner, where the guest heap block makes them observable);
//  - the class registry is data driven (any number of classes, an id -> class hash map with the original's
//    "first match wins" rule), built from the game's factory table or from native data;
//  - the extended range (Far World) is a separate interface: the original spawn / leave decisions stay exactly the
//    original's, the render range is a second, independent question (REWRITE SPEC area 01 (d), rule G of r2-02).

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace setobj {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using s32 = std::int32_t;
using u64 = std::uint64_t;

// ---- entry flags (layout entry +0x18 runtime flags, +0x1C the authored "saved" copy). Area 01 section 4.2. --------
namespace flag {
constexpr u32 kEnabled = 0x1u;               // may exist (spawn candidate)
constexpr u32 kLive = 0x2u;                  // an object is bound to the slot (Slot_Bind 0x800CA0B8)
constexpr u32 kLeaveRequest = 0x4u;          // asked to leave (AllLeave, link hold of a live entry)
constexpr u32 kKilled = 0x8u;                // killed in this life (CommitKills promotes it to 0x200)
constexpr u32 kRespawnArmed = 0x40u;         // restore at the next pass (0x10000 rule, SET GENERATOR)
constexpr u32 kEdited = 0x100u;              // editor "changed" bit (no setter in retail)
constexpr u32 kKilledForGood = 0x200u;       // past a checkpoint
constexpr u32 kStaysOffAfterRestart = 0x400u;  // saved flag: off after a checkpoint restart
constexpr u32 kAlwaysInRange = 0x800u;       // spawn always in range, never out of range
constexpr u32 kLayerCmn = 0x1000u;           // file layers (only 0x8000 is ever read)
constexpr u32 kLayerNrm = 0x2000u;
constexpr u32 kLayerHrd = 0x4000u;
constexpr u32 kLayerDs1 = 0x8000u;           // processed while restricted; ignores the global leave flag
constexpr u32 kRespawnWhenOut = 0x10000u;    // respawn after the camera left and came back
constexpr u32 kHeld = 0x20000u;              // may not spawn (link hold)
constexpr u32 kGeneratorTarget = 0x40000u;
constexpr u32 kForcedInRangeOnce = 0x80000u;  // read by InRange, cleared by TrySpawn; no setter in retail
constexpr u32 kOwnedMisc = 0x200000u;        // saved flag: misc block owned on the heap (dead in retail data)
constexpr u32 kClassState = 0x400000u;
constexpr u32 kResurrect = 0x800000u;        // link release of a disabled entry
constexpr u32 kSurvivesRestart = 0x2000000u;
constexpr u32 kDataError = 0x20000000u;      // misc size mismatch
constexpr u32 kDetach = 0x40000000u;         // free aux + owned misc on release (no setter in retail)
// Masks the original uses as immediates.
constexpr u32 kInRangeOverride = kAlwaysInRange | kForcedInRangeOnce;   // 0x80800 (0x800CA98C)
constexpr u32 kTrySpawnClear = ~(kForcedInRangeOnce | kRespawnArmed);    // 0xFFF7FFBF (0x800CA91C)
constexpr u32 kResurrectClear = ~(kHeld | kRespawnArmed);                // 0xFFFDFFBF (0x800CAD10)
constexpr u32 kRestoreCarry = kKilled | kKilledForGood;                  // 0x208 (0x800CACAC)
}  // namespace flag

// ---- the range arithmetic, in the original's single-precision operation order ---------------------------------------
// Every function here is the exact operation sequence of the cited instructions (no contraction: the build uses
// /fp:precise and -ffp-contract=off). Positions are 3 floats (x, y, z).
struct Vec3 {
    float x = 0.0f, y = 0.0f, z = 0.0f;
};

// 0x8040DE54 / 0x8040DDC4 (a - b per component, fsubs), then 0x8040DF7C: dz*dz + (dx*dx + dy*dy) with three fmuls
// and two fadds in that order.
inline float distance_squared(const Vec3& a, const Vec3& b) noexcept {
    const float dx = a.x - b.x;
    const float dy = a.y - b.y;
    const float dz = a.z - b.z;
    const float xx = dx * dx;
    const float yy = dy * dy;
    const float zz = dz * dz;
    const float xy = xx + yy;
    return zz + xy;
}

// 0x800CA970: fmuls(10000.0f, single((s32)(range * range))) - mullw, the 0x4330 magic, fsubs, fmuls.
inline float spawn_limit(u8 range) noexcept {
    const s32 square = static_cast<s32>(static_cast<u32>(range) * static_cast<u32>(range));
    const float single = static_cast<float>(static_cast<double>(square));
    return 10000.0f * single;
}

// 0x800CA970's comparison: fcmpu then cror eq <- lt | eq: within or on the boundary; NaN is outside.
inline bool spawn_in_range(u32 flags, const Vec3& position, const Vec3& point, u8 range) noexcept {
    if ((flags & flag::kInRangeOverride) != 0u) return true;
    return distance_squared(position, point) <= spawn_limit(range);
}

// 0x800C9D54: R = fmadds(100.0f, single(range), margin); R2 = fmuls(R, R). The product 100 * range is exact in single
// precision for a byte, so the fused multiply-add rounds once, exactly as the separate add does.
inline float leave_radius(u8 range, float margin) noexcept { return 100.0f * static_cast<float>(range) + margin; }
inline float leave_limit(u8 range, float margin) noexcept {
    const float r = leave_radius(range, margin);
    return r * r;
}

// 0x80169FC8 for one camera: the camera keeps the object iff |eye - pos|^2 < R2 (fcmpu; bge skips the clear, so NaN
// counts as outside).
inline bool camera_outside(const Vec3& eye, const Vec3& position, float limit) noexcept {
    return !(distance_squared(eye, position) < limit);
}

// 0x800C9D20: fmadds(100.0f, single(range), 100.0f).
inline float radius_plus_100(u8 range) noexcept { return 100.0f * static_cast<float>(range) + 100.0f; }
// 0x800CA200: fmuls(100.0f, single(range)).
inline float range_distance(u8 range) noexcept { return 100.0f * static_cast<float>(range); }

// 0x800CA2BC: k = fdivs(pi [0x805FBDB0], 180.0f [0x805F4158]), then one fmuls per axis (not deg * pi / 180).
inline float degrees_to_radians_factor() noexcept {
    const float pi = 3.14159274f;  // 0x40490FDB
    const float half_turn = 180.0f;
    return pi / half_turn;
}
inline Vec3 rotation_radians(const Vec3& degrees) noexcept {
    const float k = degrees_to_radians_factor();
    return {degrees.x * k, degrees.y * k, degrees.z * k};
}

// 0x801ED970 (link release near): XZ distance - the difference's y is replaced by 0.0f [0x805F71D0] before the
// length, so the sum is dz*dz + (dx*dx + 0*0).
inline float xz_distance_squared(const Vec3& position, const Vec3& point) noexcept {
    Vec3 d{position.x - point.x, 0.0f, position.z - point.z};
    return distance_squared(d, Vec3{});
}

// ---- layout files (stgNNNN_{cmn,nrm,hrd,ds1}.dat, "sky2", little-endian). Area 01 section 7.1. ------------------
struct LayoutEntry {
    Vec3 position;          // +0x00
    Vec3 rotation_degrees;  // +0x0C
    u32 flags = 0;          // +0x18: on disc always saved | 0x80000000 (dead: the loader overwrites it with +0x1C)
    u32 saved = 0;          // +0x1C: the authored flags
    u16 class_id = 0;       // +0x20
    u8 link = 0;            // +0x22: link group 0..255
    u8 range = 0;           // +0x23: units of 100 world units
    u32 misc_size = 0;      // +0x24: bytes of misc parameters
    u32 misc_pointer = 0;   // +0x28: 0 on disc
    std::size_t misc_offset = 0;  // native: offset of this entry's misc words in LayoutFile::misc (cursor rule below)
};

enum class LayerKind { Cmn, Nrm, Hrd, Ds1 };

struct LayoutFile {
    std::vector<LayoutEntry> entries;
    std::vector<u32> misc;  // the file's misc words, swapped to host order (the original swaps them as u32 words)
    std::size_t misc_bytes = 0;  // M of the header (the original copies M bytes; words are rounded up)
};

constexpr std::size_t kLayoutHeaderBytes = 0xC;
constexpr std::size_t kLayoutEntryBytes = 0x2C;

// Parses a layout file. Fails (returns false with `error`) where the original adds nothing (bad magic, read failed:
// empty input) and where the original would read past the file (sizes inconsistent with the bytes: the original does
// not check; retail data is consistent - area 01 section 7.1, census problems = []).
bool parse_layout(std::span<const u8> bytes, LayoutFile& out, std::string& error);

// The layer stamp of 0x800CBC54 / 0x800CB0EC: flags and saved = (x | set) & ~mask on the entries the file added.
struct LayerStamp {
    u32 set = 0;
    u32 mask = 0;
};
LayerStamp layer_stamp(LayerKind kind) noexcept;  // cmn: none (authored bits); nrm 0x2000/0xD000; hrd 0x4000/0xB000;
                                                  // ds1 0x8000/0x7000
inline u32 stamp(u32 value, const LayerStamp& s) noexcept { return (value | s.set) & ~s.mask; }

// The four set-file names of a stage (format strings 0x804B77C0 / 0x804B77A8 / 0x804B7790 / 0x804B7778).
std::string layout_path(LayerKind kind, int stage_number);

// The misc cursor rule of 0x800CB1A4: the file's misc bytes are copied to pool + (used / 4) * 4 (used = bytes used so
// far, signed division toward zero); entry k's misc pointer is pool + cursor_k * 4 where cursor advances by
// misc_size / 4 per entry (signed division toward zero), while `used` advances by misc_size bytes. For misc sizes that
// are multiples of 4 (all retail data) the two agree.
struct MiscCursor {
    s32 used_bytes = 0;  // SetManager +0x424
    s32 word_cursor = 0;
};

// ---- setid.bin (class id -> 64-bit stage mask). Area 01 section 7.2. ------------------------------------------------
struct SetIdRecord {
    u32 class_id = 0;
    u32 mask_hi = 0;  // w0: stage indices 0..31, MSB first
    u32 mask_lo = 0;  // w1: stage indices 32..63
};
bool parse_setid(std::span<const u8> bytes, std::vector<SetIdRecord>& out, std::string& error);

// The bit rule of 0x800CA7F0 (MSB first over w0:w1), reproduced with the original's integer operations, including what
// they do for indices outside 0..63 (the word offset and the shift are formed the original's way; a shift of 32 or
// more gives no bit, as slw does).
struct StageBit {
    s32 word_offset = 0;  // bytes from record +4
    u32 mask = 0;
};
StageBit stage_bit(s32 stage_index) noexcept;
bool record_has_stage(const SetIdRecord& record, s32 stage_index) noexcept;

// ---- the class registry (factory table 0x8052C1A0, 286 classes + null terminator). Area 01 section 4.5. ------------
struct ClassInfo {
    u32 factory = 0;   // the factory struct's guest address (0 for a native-only class)
    u16 id = 0;        // factory +0x18
    u8 kind = 0;       // +0x1A (1 / 2 / 4)
    u8 default_range = 0;  // +0x1C (editor default; the game never reads it)
    u32 default_flags = 0;  // +0x14 (editor default; never read)
    u32 preload = 0, release = 0, create = 0;  // +0x4 / +0x8 / +0xC (guest functions; 0 = none)
    u32 params = 0;    // +0x20 misc descriptor table (0 = none)
    std::string name;  // +0x0 (empty for the 60 factories whose name a static initialiser stores)
    bool used = false;  // +0x1B bit 0: used on this stage (from setid.bin)
};

class ClassRegistry {
public:
    // Appends a class; registration order is the table order (preload / release run in it). An id that is already
    // registered keeps its first class for lookups (the original's first match: 0x258E EnemyEntryStart / EnemyEntryEnd).
    std::size_t add(ClassInfo info);
    std::optional<std::size_t> index_of(u16 id) const noexcept;  // the original's AssignFactoryIndices answer
    const ClassInfo* find(u16 id) const noexcept;
    const ClassInfo& at(std::size_t index) const { return classes_.at(index); }
    std::size_t size() const noexcept { return classes_.size(); }
    // Factories_MarkUsed (0x800CA7F0): clear every used bit, then mark the first class of each record whose stage bit
    // is set. Returns false (and changes nothing) when there are no records, as the original's null check.
    bool mark_used(std::span<const SetIdRecord> records, s32 stage_index);
    void clear();

private:
    std::vector<ClassInfo> classes_;
    std::unordered_map<u16, std::size_t> first_;  // id -> first index
};

// ---- the extended range (Far World): the interface the native layout pass offers ---------------------------------
// The original rules stay the original's (spawn test, leave test, respawn arming, link release near, the pending gate).
// A policy adds a second, render-only existence decision and is told the ORIGINAL moments:
//  - orig_seen: the first layout pass in which the original TrySpawn of the entry would have spawned it. The native
//    pass reports it at the entry's own slot position inside the pass (rule G3 of r2-02: after the creates of slots < i,
//    before those of slots > i), so a policy that replays held registrations there keeps the original order.
//  - orig_out: the original leave test (0x800C9D54's arithmetic), available to the policy at any time.
// With no policy installed the pass is the original, bit for bit.
struct SlotView {
    u32 slot = 0;        // the slot's guest address
    u32 entry = 0;       // its entry's guest address
    u32 index = 0;       // slot index 0..0x7FF
    u32 flags = 0;       // entry flags at the moment of the call
};

class ExtendedRange {
public:
    virtual ~ExtendedRange() = default;
    // True when the policy owns this live slot's life (it began beyond the original range) and the life has not yet
    // reached orig_seen. Asked only for live slots, in slot order.
    virtual bool holds_extended_life(const SlotView& slot) = 0;
    // The original TrySpawn would have spawned this entry in this pass (enabled, not held, a class, InRange on eye 0,
    // or eye 0 / eye 1 with two viewports). Called at the slot's position inside the pass.
    virtual void orig_seen(const SlotView& slot) = 0;
    // Called once after the original pass of the frame (never interleaved with original creates): the render-only
    // spawns of the extended range.
    virtual void extended_pass(u32 manager, std::span<const u32> eyes) = 0;
    // Pending resource requests that extended-only lives issued (the spawn gate subtracts them, so a far constructor
    // cannot freeze the original spawning; REWRITE SPEC area 01 (d) 4). 0 when the policy issues none.
    virtual u32 extended_pending() = 0;
    // Called at the start of every pass call (before its table check), with the eyes the pass measures against.
    virtual void pass_starting(u32 manager, std::span<const u32> eyes) {
        (void)manager;
        (void)eyes;
    }
};

}  // namespace setobj
