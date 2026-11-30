// Far World W-B: real far entities with their gameplay gated to the original range.
// Contract: include/far_world/entity_range.h; design, evidence and results: docs/far-world/WB_NOTES.md.

#include "far_world/entity_range.h"

#include <array>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "far_world/far_world.h"
#include "far_world/rng_isolation.h"
#include "gekko/cpu.h"
#include "gekko/game_memory_end.h"
#include "gekko/native_guest_call.h"
#include "gekko/native_object_range.h"
#include "gekko/native_se_manager.h"
#include "gekko/native_s1_core.h"
#include "gekko/native_set_manager.h"

namespace gekko::far_world {

namespace {

// ---- guest functions whose entries are hooked (docs/far-world/WB_NOTES.md, "Hooks") ----------------------------
constexpr u32 kLayoutLoad = 0x800CBC54u;      // (holder, stage number, stage index): a stage's layout is loaded
constexpr u32 kPass1P = 0x800CAC08u;          // (manager, point): the layout manager's per-frame pass
constexpr u32 kPass2P = 0x800CAA2Cu;          // (manager, point 0, point 1): the same with two viewports
constexpr u32 kEnemyCoreCtor = 0x8018F80Cu;   // (core, info): every enemy's core constructor
constexpr u32 kEnemyCoreDtor = 0x8018ED64u;   // (core, flags): its destructor
constexpr u32 kRegistryAdd = 0x801A2D6Cu;     // (registry, core) -> id: the enemy registry
constexpr u32 kRegistryRemove = 0x801A2D24u;  // (registry, id)
constexpr u32 kRegistryNode = 0x801A2F60u;    // (registry, const int* id) -> node (operator[]); observed only
constexpr u32 kEnemyStart = 0x801A9088u;      // (status): lock-on target and damage callbacks (AI start-up 3 -> 4)
constexpr u32 kCylinderTest = 0x801A6C7Cu;    // (volume = core + 0xA8, point) -> 1 inside
constexpr u32 kEnemySetExec = 0x801A6EB8u;    // (set task): fade / leave / component update, every frame
constexpr u32 kEnemyStartup = 0x801A7280u;    // (start-up task): AI start-up, then the per-frame AI update
constexpr u32 kHolderFadeIn = 0x80160004u;    // (holder, f1 step): the ART GADGET spawn fade-in
constexpr u32 kGroupNotify = 0x801A250Cu;     // (registry, slot, ?, kind): death / group counters and switches

// ---- code extents and return addresses: values only, never entered -----------------------------------------------
constexpr u32 kTrySpawnBegin = 0x800CA8D8u;   // 0x800CA8D8 .. 0x800CA970: the spawn test and the factory's create
constexpr u32 kTrySpawnEnd = 0x800CA970u;
constexpr u32 kStartupEnd = 0x801A75C8u;  // liveness-roots: value-only
constexpr u32 kSetExecEnd = 0x801A7034u;  // liveness-roots: value-only
constexpr u32 kReleaseNearReturn = 0x801ED9C8u;  // liveness-roots: value-only
constexpr u32 kEffectRandomReturn = 0x80028764u;  // liveness-roots: value-only
constexpr u32 kShakeReturnA = 0x801A11D0u;  // liveness-roots: value-only
constexpr u32 kShakeReturnB = 0x801A11E8u;  // liveness-roots: value-only
constexpr u32 kRainReturnA = 0x800D547Cu;  // liveness-roots: value-only
constexpr u32 kRainReturnB = 0x800D54B0u;  // liveness-roots: value-only
constexpr u32 kRainReturnC = 0x800D54DCu;  // liveness-roots: value-only
// The link of the registrations made at orig_seen: an address inside the pass, never fetched.
constexpr u32 kPassLink = 0x800CAC0Cu;  // liveness-roots: value-only
// The link of the fade-in run for a far prop: an address inside 0x80160004, never fetched.
constexpr u32 kHolderFadeLink = 0x80160008u;  // liveness-roots: value-only
constexpr u32 kHolderAlpha = 0x44u;

// ---- data ---------------------------------------------------------------------------------------------------------
constexpr u32 kFrameCounter = 0x8057E7F0u;    // the game's frame counter
constexpr u32 kGuestBase = 0x80000000u;
// The landscape blocks (RE area 03, 4.1): TBlockManage* (data word), its BDT (+0x34: count +0x40, 0x20-byte records
// from +0x44 = {s32 block, f32 min[3], f32 max[3], pad}), the slot of each block (+0x588, s32[168] of LandSlot*,
// state word +0: 5 = resident, its collision in the resident list +0x828).
constexpr u32 kBlockManager = 0x8051DFA8u;
constexpr u32 kTbmBdt = 0x34u, kTbmSlots = 0x588u, kBdtCount = 0x40u, kBdtRecords = 0x44u, kBdtRecordSize = 0x20u;
constexpr u32 kBlockCount = 168u, kSlotResident = 5u;

// The layout manager, its slots and entries (docs/DRAW_DISTANCE.md, RE area 01 section 4).
constexpr u32 kManagerFactories = 0x14u;
constexpr u32 kManagerSlots = 0x18u;
constexpr u32 kManagerMode = 0x428u;          // bit 0: restricted (an event runs)
constexpr u32 kSlotCount = 0x800u;
constexpr u32 kSlotSize = 0x20u;
constexpr u32 kSlotFactoryIndex = 0x10u;
constexpr u32 kEntryFlags = 0x18u;
constexpr u32 kEntryRange = 0x23u;
constexpr u32 kEntryMiscSize = 0x24u;
constexpr u32 kEntryMisc = 0x28u;
constexpr u32 kFlagEnabled = 0x1u, kFlagLive = 0x2u, kFlagRunsRestricted = 0x8000u, kFlagHeld = 0x20000u;
constexpr u32 kFlagAlwaysInRange = 0x80800u;
constexpr u32 kFlagNeverOutOfRange = 0x800u;   // out-of-range test 0x800C9D54 answers "in" (gekko/native_object_range.cpp)
constexpr u32 kSdaLeaveMargin = 0x3270u;      // r13 + 0x3270: f32 50, the out-of-range margin (0x800CA324)

// An enemy's core (constructor 0x8018F80C) and its parts.
constexpr u32 kCoreStatus = 0x4u;
constexpr u32 kCoreRegistryId = 0x28u;
constexpr u32 kCoreVolume = 0xA8u;
constexpr u32 kCoreAlpha = 0xECu;
constexpr u32 kStatusHidden = 0x6Du;          // byte, set while an appear gate hides the enemy
constexpr u32 kSetTaskCore = 0x28u;           // -> holder -> core
constexpr u32 kStartupTaskCore = 0x4u;        // -> holder -> core
constexpr u32 kStartupTaskState = 0x8u;       // s32: the start-up state (0x801A729C: 1, 2, 3 appear gate, 4 running)
constexpr u32 kStartupAppearGate = 3u;        // state 3: the appear gate (status vt+0x38) holds the enemy hidden
constexpr u32 kSoldierAppearType = 0x24u;     // misc word 9 (BK_SOLDIER, GUN_SOLDIER)
constexpr u32 kAppearOffsetPos = 4u, kAppearWarp = 5u;
constexpr u32 kHeldRegistryId = 0xFFFFFFFFu;  // the id a held enemy carries until orig_seen (never a real id)
constexpr u32 kArtObjectHolder = 0x38u;       // ART GADGET: its model holder; holder +0x3C bits, +0x44 alpha
// A gadget object's layout slot (the gadget base, e.g. Gadget::IsOutOfRange 0x8015ABFC: lwz r3,0x28(r3)) and a
// slot's live object (RE area 01, 4.3: slot +0x0C, written by Slot_Bind / Slot_Release).
constexpr u32 kGadgetSlot = 0x28u;
constexpr u32 kSlotObject = 0x0Cu;
// The gadget base update (every gadget's update starts with it; gekko/native_attached_effects.h): its extent, values
// only (a return address inside it identifies the caller).
constexpr u32 kGadgetUpdate = 0x800E5280u;  // liveness-roots: value-only
constexpr u32 kGadgetUpdateEnd = 0x800E56ACu;  // liveness-roots: value-only

enum class Family : u8 { Unknown = 0, None, Prop, Enemy };

struct Life {
    u32 life = 0;             // spawns of this slot so far (the stream key's life)
    bool live = false;        // a life is running (as far as this module knows)
    bool far = false;         // it began beyond the original range
    bool orig_seen = false;
    bool in_far_list = false;
    bool reg_deferred = false;
    bool start_deferred = false;
    bool start_made = false;  // this far life's one 0x801A9088 has run (made at orig_seen, or its own 3 -> 4 after it)
    bool fade_done = false;
    bool holder_logged = false;
    u32 enemy = 0, status = 0, registry = 0;
    u32 startup = 0;          // the enemy's start-up task (0x801A7280's r3), once it has run
    u32 spawn_frame = 0, orig_frame = 0;
};

bool g_trace_only = false;  // Far World off, observers for the trace only
Config g_config;
Stats g_stats;
NativeObjectRange* g_range = nullptr;
FILE* g_trace = nullptr;

bool guest_pointer(u32 p) noexcept { return p >= kGuestBase && p < game_memory_end() && (p & 3u) == 0u; }

float word_float(u32 w) noexcept {
    float f;
    std::memcpy(&f, &w, sizeof f);
    return f;
}

void read_vec(Cpu& c, u32 at, float out[3]) {
    out[0] = word_float(c.mem_read32(at));
    out[1] = word_float(c.mem_read32(at + 4u));
    out[2] = word_float(c.mem_read32(at + 8u));
}

void trace(const char* format, ...) {
    if (g_trace == nullptr) return;
    va_list args;
    va_start(args, format);
    std::vfprintf(g_trace, format, args);
    va_end(args);
    std::fputc('\n', g_trace);
}

class EntityRange final : public NativeObjectRange::FarPolicy, public NativeObjectRange::Listener, public setobj::ExtendedRange {
public:
    // ---- NativeObjectRange::FarPolicy -----------------------------------------------------------------------------
    bool spawn_test(Cpu& c, u32 manager, u32 slot, u32 entry, u32 point, bool within) override {
        manager_ = manager;
        const int index = slot_index(c, slot);
        if (index < 0) return within;
        bool spawn = within;
        bool far = false;
        float distance2 = 0.0f;
        if (!within) {
            const Family family = family_of(c, slot, entry);
            if (family == Family::Prop || family == Family::Enemy) {
                float position[3], at[3];
                read_vec(c, entry, position);
                read_vec(c, point, at);
                distance2 = NativeObjectRange::distance_squared(position, at);
                const float radius = far_radius(c, entry, family);
                // An enemy only where the game has its ground (W-A extends the landscape; until then the guest's).
                if (distance2 <= radius * radius && (family != Family::Enemy || grounded(c, position)))
                    spawn = far = true;
            }
        }
        if (spawn) begin_life(c, static_cast<u32>(index), slot, far, distance2);
        return spawn;
    }

    bool leave_test(Cpu& c, u32 slot, u32 entry, bool& out) override {
        if (c.lr == kReleaseNearReturn) return false;  // link release-near: a gameplay rule, the original test
        if (slot_index(c, slot) < 0) return false;
        const Family family = family_of(c, slot, entry);
        if (family != Family::Prop && family != Family::Enemy) return false;
        float position[3];
        read_vec(c, entry, position);
        const float radius = far_radius(c, entry, family) * (1.0f + g_config.leave_margin) + 50.0f;
        std::string error;
        if (!NativeObjectRange::every_player_outside(c, position, radius * radius, out, error)) return false;
        // An enemy whose ground is no longer resident leaves once the original would have let it go (outside the
        // original range + 50): beyond that it would only fall; inside it the original behaviour stands.
        if (!out && family == Family::Enemy && !grounded(c, position)) {
            const float original = 100.0f * static_cast<float>(c.mem_read8(entry + kEntryRange)) + 50.0f;
            bool original_out = false;
            if (NativeObjectRange::every_player_outside(c, position, original * original, original_out, error) &&
                original_out) {
                out = true;
                ++g_stats.ungrounded_leaves;
            }
        }
        if (out) {
            ++g_stats.far_leaves;
            trace("{\"e\":\"leave\",\"f\":%u,\"slot\":%d}", frame(c), slot_index(c, slot));
        }
        return true;
    }

    // ---- NativeObjectRange::Listener (Far World off, trace only) ---------------------------------------------------
    void spawn_opened(u32 entry, u32 factory) override {
        Cpu& c = *cpu_;
        if (manager_ == 0u) return;
        const u32 base = c.mem_read32(manager_ + kManagerSlots);
        for (u32 i = 0; i < kSlotCount; ++i) {  // the slot whose entry this is (entries are bound one to one)
            if (c.mem_read32(base + i * kSlotSize) != entry) continue;
            Life& l = lives_[i];
            ++l.life;
            l.live = true;
            l.far = false;
            l.orig_seen = true;
            l.spawn_frame = l.orig_frame = frame(c);
            l.enemy = 0;
            cur_spawn_ = static_cast<int>(i);
            trace("{\"e\":\"spawn\",\"f\":%u,\"slot\":%u,\"life\":%u,\"cls\":\"%s\",\"far\":0}", l.spawn_frame, i, l.life,
                  class_name(c, factory).c_str());
            return;
        }
    }
    void range_tested() override {}

    // ---- the native layout pass's extended-range seam (setobj::ExtendedRange, gekko/native_set_manager.h) ----------
    // The pass reports orig_seen at the slot's own position (rule G3 of r2-02), replacing the pre-pass hook on
    // 0x800CAC08 / 0x800CAA2C.
    void pass_starting(u32 manager, std::span<const u32> eyes) override {
        std::vector<u32> points(eyes.begin(), eyes.end());
        on_pass(*cpu_, manager, std::move(points), false);
    }
    bool holds_extended_life(const setobj::SlotView& view) override {
        if (g_trace_only || view.index >= kSlotCount) return false;
        const Life& l = lives_[view.index];
        if (!l.far || l.orig_seen) return false;
        log_holder_once(*cpu_, view.index, view.slot);
        return true;
    }
    void orig_seen(const setobj::SlotView& view) override { activate(*cpu_, view.index); }
    void extended_pass(u32, std::span<const u32>) override {}
    u32 extended_pending() override { return 0u; }

    // ---- the hooks ------------------------------------------------------------------------------------------------
    void install(Cpu& cpu, NativeObjectRange& range, NativeSetManager* set) {
        cpu_ = &cpu;
        const bool on = enabled();
        if (on) {
            range.set_far_policy(this);
            s1_core::set_enabled(false);  // its scan decides spawns with the original range only
        } else {
            range.set_listener(this);
        }
        cpu.install_hle(kLayoutLoad, [this](Cpu& c) {
            reset(c.gpr[4]);
            return false;
        }, "far world: a stage's layout (reset the entity range)");
        if (set != nullptr) {
            set->set_extended_range(this);  // the native pass owns 0x800CAC08 / 0x800CAA2C
        } else {
            cpu.install_hle(kPass1P, [this, on](Cpu& c) {
                on_pass(c, c.gpr[3], {c.gpr[4]});
                return on ? false : s1_core::serve_layout_scan(c);  // off: the scan owner as before (trace only)
            }, "far world: layout pass (orig_seen)");
            cpu.install_hle(kPass2P, [this](Cpu& c) {
                on_pass(c, c.gpr[3], {c.gpr[4], c.gpr[5]});
                return false;
            }, "far world: layout pass, two viewports (orig_seen)");
        }
        cpu.install_hle(kEnemyCoreCtor, [this](Cpu& c) {
            on_core_ctor(c);
            return false;
        }, "far world: enemy core constructor (map the core to its slot)");
        cpu.install_hle(kEnemyCoreDtor, [this](Cpu& c) {
            const u32 core = c.gpr[3];
            if (auto it = enemy_slot_.find(core); it != enemy_slot_.end()) {
                if (lives_[it->second].enemy == core) lives_[it->second].enemy = 0;
                enemy_slot_.erase(it);
            }
            return false;
        }, "far world: enemy core destructor");
        cpu.install_hle(kEnemyStart, [this](Cpu& c) { return on_enemy_start(c); },
                        "far world: enemy lock-on / damage registration (held until orig_seen)");
        cpu.install_hle(kGroupNotify, [this](Cpu& c) {
            on_group_notify(c);
            return false;
        }, "far world: death / group notification (observed)");
        if (!on) return;

        cpu.install_hle(kRegistryAdd, [this](Cpu& c) { return on_registry_add(c); },
                        "far world: enemy registry registration (held until orig_seen)");
        cpu.install_hle(kRegistryRemove, [](Cpu& c) {
            return c.gpr[4] == kHeldRegistryId;  // a held enemy never registered: nothing to remove
        }, "far world: enemy registry removal (held ids)");
        cpu.install_hle(kRegistryNode, [](Cpu& c) {
            if (guest_pointer(c.gpr[4]) && c.mem_read32(c.gpr[4]) == kHeldRegistryId) {
                ++g_stats.unregistered_id_lookups;
                trace("{\"e\":\"held_id_lookup\",\"f\":%u,\"lr\":%u}", c.mem_read32(kFrameCounter), c.lr);
            }
            return false;
        }, "far world: enemy registry lookup (observed)");
        cpu.install_hle(kCylinderTest, [this](Cpu& c) {
            const Life* l = life_of_core(c.gpr[3] - kCoreVolume);
            if (l == nullptr || !l->far || l->orig_seen) return false;
            ++g_stats.cylinder_blocked;
            c.gpr[3] = 0u;  // outside: no detection, no appearance before the original would have spawned it
            return true;
        }, "far world: enemy search cylinder (outside until orig_seen)");
        cpu.install_hle(kEnemySetExec, [this](Cpu& c) {
            on_set_exec(c);
            return false;
        }, "far world: enemy set task (context, no spawn fade)");
        cpu.install_hle(kEnemyStartup, [this](Cpu& c) {
            const u32 holder = c.mem_read32(c.gpr[3] + kStartupTaskCore);
            cur_startup_core_ = guest_pointer(holder) ? c.mem_read32(holder) : 0u;
            if (Life* l = life_of_core(cur_startup_core_); l != nullptr && l->far && !l->orig_seen)
                l->startup = c.gpr[3];  // rule R3 reads its state at orig_seen
            return false;
        }, "far world: enemy start-up / AI update (context)");
        cpu.install_hle(kHolderFadeIn, [this](Cpu& c) {
            if (in_fade_call_ || cur_spawn_ < 0 || !lives_[cur_spawn_].far || !inside(c, kTrySpawnBegin, kTrySpawnEnd))
                return false;
            // The fade-in runs as in the original (it also prepares the holder's materials for the later see-through
            // and leave fades: skipping it left far props opaque where the camera's see-through fade should have
            // shown through them), but it starts at full alpha, so the next holder tick finishes it.
            const u32 holder = c.gpr[3];
            u32 ignored = 0;
            in_fade_call_ = true;
            const bool ran = guest_call(c, kHolderFadeIn, kHolderFadeLink, {holder}, ignored);
            in_fade_call_ = false;
            if (!ran) return true;  // the run is stopped
            const float one = 1.0f;
            u32 bits;
            std::memcpy(&bits, &one, sizeof bits);
            c.mem_write32(holder + kHolderAlpha, bits);
            ++g_stats.fades_skipped;
            return true;
        }, "far world: model holder fade-in (starts opaque for far spawns)");
        rng::install(cpu, &EntityRange::classify_static);
        se_manager::far_request_filter = &EntityRange::sound_held_static;
    }

    static rng::Source classify_static(Cpu& c) { return instance().classify(c); }
    static bool sound_held_static(Cpu& c) { return instance().sound_held(c); }
    static EntityRange& instance() {
        static EntityRange range;
        return range;
    }

    void print_summary() const {
        std::fprintf(stderr,
                     "far world: %llu far spawns, %llu near spawns, %llu reached orig_seen, %llu far leaves (%llu ungrounded); registry "
                     "held %llu / made %llu; start held %llu / made %llu / left to the start-up %llu / repeats %llu; "
                     "cylinder blocked %llu; fades skipped %llu; gated events before orig_seen %llu; held-id lookups %llu\n",
                     static_cast<unsigned long long>(g_stats.far_spawns),
                     static_cast<unsigned long long>(g_stats.near_spawns),
                     static_cast<unsigned long long>(g_stats.orig_seen),
                     static_cast<unsigned long long>(g_stats.far_leaves),
                     static_cast<unsigned long long>(g_stats.ungrounded_leaves),
                     static_cast<unsigned long long>(g_stats.registry_deferred),
                     static_cast<unsigned long long>(g_stats.registry_made),
                     static_cast<unsigned long long>(g_stats.start_deferred),
                     static_cast<unsigned long long>(g_stats.start_made),
                     static_cast<unsigned long long>(g_stats.start_left_to_startup),
                     static_cast<unsigned long long>(g_stats.start_repeats),
                     static_cast<unsigned long long>(g_stats.cylinder_blocked),
                     static_cast<unsigned long long>(g_stats.fades_skipped),
                     static_cast<unsigned long long>(g_stats.gated_events_before_orig),
                     static_cast<unsigned long long>(g_stats.unregistered_id_lookups));
        std::fprintf(stderr,
                     "far world sound: %llu requests of far lives before orig_seen held, %llu of lives kept past the "
                     "original's release held\n",
                     static_cast<unsigned long long>(g_stats.sounds_held),
                     static_cast<unsigned long long>(g_stats.sounds_held_beyond));
        const rng::Stats& r = rng::stats();
        std::fprintf(stderr,
                     "far world random: global %llu, effects %llu, shake %llu, rain %llu, entity far %llu, entity near "
                     "%llu\n",
                     static_cast<unsigned long long>(r.global), static_cast<unsigned long long>(r.effect),
                     static_cast<unsigned long long>(r.shake), static_cast<unsigned long long>(r.rain),
                     static_cast<unsigned long long>(r.entity_far), static_cast<unsigned long long>(r.entity_near));
    }

private:
    static u32 frame(Cpu& c) { return c.mem_read32(kFrameCounter); }

    int slot_index(Cpu& c, u32 slot) const {
        if (manager_ == 0u) return -1;
        const u32 base = c.mem_read32(manager_ + kManagerSlots);
        if (slot < base || slot >= base + kSlotCount * kSlotSize || ((slot - base) % kSlotSize) != 0u) return -1;
        return static_cast<int>((slot - base) / kSlotSize);
    }

    static std::string class_name(Cpu& c, u32 factory) {
        std::string name;
        if (!guest_pointer(factory)) return name;
        const u32 text = c.mem_read32(factory);
        if (text < kGuestBase || text >= game_memory_end()) return name;
        for (u32 i = 0; i < 40u; ++i) {
            const u8 ch = c.mem_read8(text + i);
            if (ch == 0u || ch < 0x20u || ch >= 0x7Fu || ch == '"' || ch == '\\') break;
            name.push_back(static_cast<char>(ch));
        }
        return name;
    }

    u32 factory_of(Cpu& c, u32 slot) const {
        const u32 table = c.mem_read32(manager_ + kManagerFactories);
        const s32 index = static_cast<s32>(c.mem_read32(slot + kSlotFactoryIndex));
        if (!guest_pointer(table) || index < 0) return 0u;
        return c.mem_read32(table + static_cast<u32>(index) * 4u);
    }

    Family class_family(Cpu& c, u32 factory) {
        if (auto it = families_.find(factory); it != families_.end()) return it->second;
        const std::string name = class_name(c, factory);
        Family family = Family::None;
        static const char* const kProps[] = {"ART GADGET", "ART GADGET ZONE", "ART WORK", "ART WORK ZONE", "STICK",
                                             "JUMP_BOARD", "DASHPANEL", "SPRING", "HINTRING", "SAVEPOINT"};
        for (const char* p : kProps)
            if (name == p) family = Family::Prop;
        if (name == "BK_SOLDIER" || name == "GUN_SOLDIER") family = Family::Enemy;
        families_.emplace(factory, family);
        return family;
    }

    // The entry's family, with the per-entry exclusions (appear-gated soldiers).
    Family family_of(Cpu& c, u32 slot, u32 entry) {
        const u32 factory = factory_of(c, slot);
        if (factory == 0u) return Family::None;
        const Family family = class_family(c, factory);
        if (family != Family::Enemy) return family;
        const u32 misc = c.mem_read32(entry + kEntryMisc);
        if (c.mem_read32(entry + kEntryMiscSize) < kSoldierAppearType + 4u || !guest_pointer(misc)) return Family::None;
        const u32 appear = c.mem_read32(misc + kSoldierAppearType);
        return appear == kAppearOffsetPos || appear == kAppearWarp ? Family::None : Family::Enemy;
    }

    // The ground under a far enemy: true when at least one landscape box contains the point and every block whose
    // box contains it is resident (slot state 5, so its collision is in the game's resident list). The AI start-up
    // only waits for blocks that are LOADING (0x80039F04); a far enemy on a block that is not requested at all would
    // start and fall through (Final Haunt, WB_NOTES "Collision of far entities").
    static bool grounded(Cpu& c, const float p[3]) {
        const u32 tbm = c.mem_read32(kBlockManager);
        if (!guest_pointer(tbm)) return false;
        const u32 bdt = c.mem_read32(tbm + kTbmBdt);
        if (!guest_pointer(bdt)) return false;
        const s32 count = static_cast<s32>(c.mem_read32(bdt + kBdtCount));
        if (count <= 0 || count > 4096) return false;
        bool any = false;
        for (s32 i = 0; i < count; ++i) {
            const u32 record = bdt + kBdtRecords + static_cast<u32>(i) * kBdtRecordSize;
            float lo[3], hi[3];
            read_vec(c, record + 4u, lo);
            read_vec(c, record + 0x10u, hi);
            bool inside = true;
            for (int k = 0; k < 3; ++k) inside = inside && p[k] >= lo[k] && !(p[k] >= hi[k]);  // [min, max), 0x8003A578
            if (!inside) continue;
            any = true;
            const u32 block = c.mem_read32(record);
            if (block >= kBlockCount) return false;
            const u32 slot = c.mem_read32(tbm + kTbmSlots + block * 4u);
            if (!guest_pointer(slot) || c.mem_read32(slot) != kSlotResident) return false;
        }
        return any;
    }

    float far_radius(Cpu& c, u32 entry, Family family) const {
        const float scale = family == Family::Enemy ? g_config.enemies_scale : g_config.props_scale;
        return 100.0f * static_cast<float>(c.mem_read8(entry + kEntryRange)) * scale;
    }

    void begin_life(Cpu& c, u32 index, u32 slot, bool far, float distance2) {
        Life& l = lives_[index];
        ++l.life;
        l.live = true;
        l.far = far;
        l.orig_seen = !far;
        l.reg_deferred = l.start_deferred = l.start_made = l.fade_done = l.holder_logged = false;
        l.enemy = l.status = l.registry = l.startup = 0;
        l.spawn_frame = frame(c);
        l.orig_frame = far ? 0u : l.spawn_frame;
        cur_spawn_ = static_cast<int>(index);
        if (far) {
            ++g_stats.far_spawns;
            if (!l.in_far_list) {
                far_live_.push_back(index);
                l.in_far_list = true;
            }
        } else {
            ++g_stats.near_spawns;
        }
        if (g_trace != nullptr)
            trace("{\"e\":\"spawn\",\"f\":%u,\"slot\":%u,\"life\":%u,\"cls\":\"%s\",\"far\":%d,\"d\":%.1f}", l.spawn_frame,
                  index, l.life, class_name(c, factory_of(c, slot)).c_str(), far ? 1 : 0,
                  static_cast<double>(distance2 > 0.0f ? std::sqrt(distance2) : 0.0f));
    }

    // The original spawn condition of a live far entity (0x800CAC08 / 0x800CAA2C, then 0x800CA8D8 / 0x800CA970,
    // without the live test: the entity is live because the far range spawned it).
    bool original_would_spawn(Cpu& c, u32 slot, u32 entry, u32 flags, bool restricted,
                              const std::vector<u32>& points) {
        if (restricted && (flags & kFlagRunsRestricted) == 0u) return false;
        if ((flags & kFlagEnabled) == 0u || (flags & kFlagHeld) != 0u) return false;
        if (static_cast<s32>(c.mem_read32(slot + kSlotFactoryIndex)) < 0) return false;
        if ((flags & kFlagAlwaysInRange) != 0u) return true;
        float position[3];
        read_vec(c, entry, position);
        const float limit = NativeObjectRange::in_range_limit(c.mem_read8(entry + kEntryRange));
        for (const u32 p : points) {  // two viewports: either (0x800CAA2C tries eye 0, then eye 1)
            float at[3];
            read_vec(c, p, at);
            if (NativeObjectRange::distance_squared(position, at) <= limit) return true;
        }
        return false;
    }

    // `activate_here`: the pre-pass hook (no native pass) makes the orig_seen activations itself; the native pass
    // reports them in slot order instead (holds_extended_life / orig_seen) and this only keeps the books.
    void on_pass(Cpu& c, u32 manager, std::vector<u32> points, bool activate_here = true) {
        manager_ = manager;
        const u32 now = frame(c);
        if (g_trace != nullptr && !points.empty() && guest_pointer(points[0])) {
            float eye[3];
            read_vec(c, points[0], eye);
            trace("{\"e\":\"eye\",\"f\":%u,\"p\":[%.3f,%.3f,%.3f]}", now, static_cast<double>(eye[0]),
                  static_cast<double>(eye[1]), static_cast<double>(eye[2]));
        }
        if (g_trace_only || c.mem_read32(manager + kManagerFactories) == 0u) return;
        const u32 base = c.mem_read32(manager + kManagerSlots);
        const bool restricted = (c.mem_read32(manager + kManagerMode) & 1u) != 0u;
        for (std::size_t k = 0; k < far_live_.size();) {
            const u32 index = far_live_[k];
            Life& l = lives_[index];
            const u32 slot = base + index * kSlotSize;
            const u32 entry = c.mem_read32(slot);
            const u32 flags = guest_pointer(entry) ? c.mem_read32(entry + kEntryFlags) : 0u;
            if ((flags & kFlagLive) == 0u || l.orig_seen || !l.far) {
                if ((flags & kFlagLive) == 0u) l.live = false;
                l.in_far_list = false;
                far_live_[k] = far_live_.back();
                far_live_.pop_back();
                continue;
            }
            if (activate_here) {
                log_holder_once(c, index, slot);
                if (original_would_spawn(c, slot, entry, flags, restricted, points)) activate(c, index);
            }
            ++k;
        }
    }

    // A far prop's model holder, once per life: evidence that the far spawn starts opaque (no fade-in).
    void log_holder_once(Cpu& c, u32 index, u32 slot) {
        Life& l = lives_[index];
        if (g_trace == nullptr || l.holder_logged) return;
        l.holder_logged = true;
        const u32 object = c.mem_read32(slot + 0xCu);
        if (!guest_pointer(object) || l.enemy != 0u) return;
        const u32 holder = c.mem_read32(object + kArtObjectHolder);
        if (!guest_pointer(holder)) return;
        trace("{\"e\":\"holder\",\"f\":%u,\"slot\":%u,\"bits\":%u,\"alpha\":%.4f}", frame(c), index,
              c.mem_read32(holder + 0x3Cu), static_cast<double>(word_float(c.mem_read32(holder + 0x44u))));
    }

    // The original would spawn the entity now: its held gameplay starts.
    void activate(Cpu& c, u32 index) {
        Life& l = lives_[index];
        l.orig_seen = true;
        l.orig_frame = frame(c);
        ++g_stats.orig_seen;
        trace("{\"e\":\"orig\",\"f\":%u,\"slot\":%u,\"life\":%u,\"spawned\":%u}", l.orig_frame, index, l.life,
              l.spawn_frame);
        // Rule R3 (distance-streaming-re r2-01 1.7): 0x801A9088 is made here only for a start-up whose own call was
        // held (it reached state 4 while far: rule R2). A start-up still in state 3 - its appear gate holding the
        // enemy hidden, because the cylinder answered "outside" - gets nothing here: orig_seen releases the cylinder
        // hold, and the start-up's own 3 -> 4 then makes the single registration at the original's frame (the first
        // frame the target is inside). Calling it here as well would register lock-on, body collision and damage
        // twice. W-B extends no appear-gated entry today, so this is a guard for any extension.
        const bool gated = l.startup != 0u && guest_pointer(l.startup) &&
                           c.mem_read32(l.startup + kStartupTaskState) == kStartupAppearGate;
        if (gated) {
            ++g_stats.start_left_to_startup;
            trace("{\"e\":\"start_gated\",\"f\":%u,\"slot\":%u}", l.orig_frame, index);
        }
        if (!l.reg_deferred && (!l.start_deferred || gated)) return;
        u32 saved[13];
        for (u32 r = 0; r < 13u; ++r) saved[r] = c.gpr[r];
        activating_ = true;
        if (l.reg_deferred && l.enemy != 0u) {
            u32 id = 0;
            if (!guest_call(c, kRegistryAdd, kPassLink, {l.registry, l.enemy}, id)) {
                activating_ = false;
                return;  // the run is stopped
            }
            c.mem_write32(l.enemy + kCoreRegistryId, id);
            l.reg_deferred = false;
            ++g_stats.registry_made;
            trace("{\"e\":\"reg\",\"f\":%u,\"slot\":%u,\"id\":%u,\"held\":1}", l.orig_frame, index, id);
        }
        if (l.start_deferred && l.status != 0u && !gated) {
            u32 ignored = 0;
            if (!guest_call(c, kEnemyStart, kPassLink, {l.status}, ignored)) {
                activating_ = false;
                return;
            }
            l.start_deferred = false;
            ++g_stats.start_made;
            trace("{\"e\":\"start\",\"f\":%u,\"slot\":%u,\"held\":1}", l.orig_frame, index);
        }
        activating_ = false;
        for (u32 r = 0; r < 13u; ++r) c.gpr[r] = saved[r];
    }

    // The innermost frame of the guest call chain whose return address lies in [begin, end): the caller's LR, then
    // each frame's saved LR (the word at back chain + 4; the current frame's own slot is not yet written).
    static bool inside(Cpu& c, u32 begin, u32 end) {
        u32 at = c.lr;
        if (at >= begin && at < end) return true;
        u32 sp = c.gpr[1];
        for (int depth = 0; depth < 64; ++depth) {
            if (!guest_pointer(sp)) return false;
            const u32 next = c.mem_read32(sp);
            if (next <= sp || !guest_pointer(next)) return false;
            at = c.mem_read32(next + 4u);
            if (at >= begin && at < end) return true;
            sp = next;
        }
        return false;
    }

    // Which of the three entity extents a call is inside (innermost first), 0 none, 1 spawn, 2 start-up, 3 set task.
    static int entity_extent(Cpu& c) {
        const auto which = [](u32 at) {
            if (at >= kTrySpawnBegin && at < kTrySpawnEnd) return 1;
            if (at >= kEnemyStartup && at < kStartupEnd) return 2;
            if (at >= kEnemySetExec && at < kSetExecEnd) return 3;
            return 0;
        };
        if (const int w = which(c.lr); w != 0) return w;
        u32 sp = c.gpr[1];
        for (int depth = 0; depth < 64; ++depth) {
            if (!guest_pointer(sp)) return 0;
            const u32 next = c.mem_read32(sp);
            if (next <= sp || !guest_pointer(next)) return 0;
            if (const int w = which(c.mem_read32(next + 4u)); w != 0) return w;
            sp = next;
        }
        return 0;
    }

    rng::Source entity_source(int index) const {
        rng::Source s;
        if (index < 0) return s;
        const Life& l = lives_[index];
        s.kind = (l.far && !l.orig_seen) ? rng::Kind::EntityFar : rng::Kind::EntityNear;
        s.slot = static_cast<u32>(index);
        s.life = l.life;
        return s;
    }

    rng::Source classify(Cpu& c) {
        rng::Source s;
        const u32 lr = c.lr;
        if (lr == kEffectRandomReturn) {
            s.kind = rng::Kind::Effect;
            return s;
        }
        if (lr == kShakeReturnA || lr == kShakeReturnB) {
            s.kind = rng::Kind::Shake;
            return s;
        }
        if (lr == kRainReturnA || lr == kRainReturnB || lr == kRainReturnC) {
            s.kind = rng::Kind::Rain;
            return s;
        }
        switch (entity_extent(c)) {
            case 1: return entity_source(cur_spawn_);
            case 2: return entity_source(slot_of_core(cur_startup_core_));
            case 3: return entity_source(slot_of_core(cur_exec_core_));
            default: return s;
        }
    }

    // A sound-effect request (PlaySimple / PlayFlags / Play3D, r6 = the owner word) of a far life before orig_seen:
    // the original game has not spawned the entity, so the request does not exist (docs/distance-streaming/
    // sound-fix/README.md). Most come from the per-frame flush 0x801D4650 of the looping emitters the objects
    // register (0x801D3FD8 / 0x801D4168 / 0x801D41F8 / 0x801D4290, owner = the registering object), so the owner word
    // decides first: a gadget object (bound to its slot) or an enemy core. A request without such an owner is
    // attributed by the enemy extents of the call chain, as the randomness classifier does.
    bool sound_held(Cpu& c) {
        if (manager_ == 0u) return false;
        // The gadget base update's motion-event sounds (PlayFlags at 0x800E5504 / 0x800E5600, owner 0) are asked
        // with the object in r31 (0x800E5298 mr r31,r3).
        const bool base_update = c.lr >= kGadgetUpdate && c.lr < kGadgetUpdateEnd;
        const u32 owner = c.gpr[6] != 0u ? c.gpr[6] : (base_update ? c.gpr[31] : 0u);
        int index = -1;
        if (guest_pointer(owner) && guest_pointer(owner + kGadgetSlot)) {
            index = slot_of_core(owner);
            if (index < 0) {
                const u32 slot = c.mem_read32(owner + kGadgetSlot);
                const int s = slot_index(c, slot);
                if (s >= 0 && c.mem_read32(slot + kSlotObject) == owner) index = s;
            }
        }
        if (index < 0) {
            switch (entity_extent(c)) {
                case 1: index = cur_spawn_; break;
                case 2: index = slot_of_core(cur_startup_core_); break;
                case 3: index = slot_of_core(cur_exec_core_); break;
                default: break;
            }
        }
        if (index < 0) return false;
        const Life& l = lives_[index];
        if (!l.live) return false;
        if (l.far && !l.orig_seen) {
            ++g_stats.sounds_held;
            return true;
        }
        if (beyond_original(c, index)) {
            ++g_stats.sounds_held_beyond;
            return true;
        }
        return false;
    }

    // An entity Far World keeps alive past the original's release: an eligible entry (the far leave test replaces
    // the original's, near and far spawns alike) whose original out-of-range test 0x800C9D54 would answer "out" now
    // (no player within 100 x range + the 50 margin; never for an entry flagged never-out-of-range). The original has
    // released it, so it makes no request either. Without this, the looping emitters (priority 2) of the props kept
    // alive behind the player pile up - in Sky Troops the ART GADGET / STICK 0x1024 and ART WORK 0x733D loops, a burst
    // of them from Eggman's arrival on - until the 32 normal channels are all held by loops and every priority-1
    // one-shot finds no channel (the allocator 0x801D5A18 steals only lower or equal priority).
    bool beyond_original(Cpu& c, int index) {
        const u32 slot = c.mem_read32(manager_ + kManagerSlots) + static_cast<u32>(index) * kSlotSize;
        const u32 entry = c.mem_read32(slot);
        if (!guest_pointer(entry)) return false;
        if ((c.mem_read32(entry + kEntryFlags) & kFlagNeverOutOfRange) != 0u) return false;
        const Family family = family_of(c, slot, entry);
        if (family != Family::Prop && family != Family::Enemy) return false;
        float position[3];
        read_vec(c, entry, position);
        const float margin = word_float(c.mem_read32(c.gpr[13] + kSdaLeaveMargin));
        const float radius = NativeObjectRange::out_of_range_radius(c.mem_read8(entry + kEntryRange), margin);
        bool out = false;
        std::string error;
        return NativeObjectRange::every_player_outside(c, position, radius * radius, out, error) && out;
    }

    int slot_of_core(u32 core) const {
        const auto it = enemy_slot_.find(core);
        return it == enemy_slot_.end() ? -1 : static_cast<int>(it->second);
    }
    const Life* life_of_core(u32 core) const {
        const int index = slot_of_core(core);
        return index < 0 ? nullptr : &lives_[index];
    }
    Life* life_of_core(u32 core) {
        const int index = slot_of_core(core);
        return index < 0 ? nullptr : &lives_[index];
    }

    void on_core_ctor(Cpu& c) {
        const u32 core = c.gpr[3];
        if (cur_spawn_ >= 0 && inside(c, kTrySpawnBegin, kTrySpawnEnd)) {
            enemy_slot_[core] = static_cast<u32>(cur_spawn_);
            lives_[cur_spawn_].enemy = core;
        } else {
            enemy_slot_.erase(core);  // made outside the layout's spawn (a generator): not a layout entity
        }
    }

    bool on_registry_add(Cpu& c) {
        const u32 core = c.gpr[4];
        const int index = slot_of_core(core);
        Life* l = index < 0 ? nullptr : &lives_[index];
        if (l != nullptr && l->far && !l->orig_seen) {
            l->reg_deferred = true;
            l->registry = c.gpr[3];
            ++g_stats.registry_deferred;
            c.gpr[3] = kHeldRegistryId;
            return true;
        }
        if (!activating_) trace("{\"e\":\"reg\",\"f\":%u,\"slot\":%d,\"held\":0}", frame(c), index);
        return false;
    }

    bool on_enemy_start(Cpu& c) {
        const u32 status = c.gpr[3];
        const u32 holder = guest_pointer(status) ? c.mem_read32(status + 4u) : 0u;
        const u32 core = guest_pointer(holder) ? c.mem_read32(holder) : 0u;
        const int index = slot_of_core(core);
        Life* l = index < 0 ? nullptr : &lives_[index];
        if (!g_trace_only && l != nullptr && l->far && !l->orig_seen) {
            l->start_deferred = true;
            l->status = status;
            ++g_stats.start_deferred;
            return true;
        }
        if (!g_trace_only && l != nullptr && l->far) {
            // R3 guard: one 0x801A9088 per life, as in the original (the start-up makes it once, at 3 -> 4). A second
            // one for a far life means the orig_seen hand-over and the start-up both made it: a rule violation,
            // counted and not run twice.
            if (l->start_made) {
                ++g_stats.start_repeats;
                trace("{\"e\":\"start_repeat\",\"f\":%u,\"slot\":%d}", frame(c), index);
                return true;
            }
            l->start_made = true;
        }
        if (!activating_) trace("{\"e\":\"start\",\"f\":%u,\"slot\":%d,\"held\":0}", frame(c), index);
        return false;
    }

    void on_group_notify(Cpu& c) {
        const u32 slot = c.gpr[4];
        const u32 kind = c.gpr[6];
        if (kind == 0u || slot == 0u) return;
        const int index = slot_index(c, slot);
        bool before = false;
        if (index >= 0) {
            const Life& l = lives_[index];
            before = l.live && l.far && !l.orig_seen;
        }
        if (before) ++g_stats.gated_events_before_orig;
        trace("{\"e\":\"group\",\"f\":%u,\"slot\":%d,\"kind\":%u,\"before_orig\":%d}", frame(c), index, kind,
              before ? 1 : 0);
    }

    void on_set_exec(Cpu& c) {
        const u32 holder = c.mem_read32(c.gpr[3] + kSetTaskCore);
        const u32 core = guest_pointer(holder) ? c.mem_read32(holder) : 0u;
        cur_exec_core_ = core;
        Life* l = life_of_core(core);
        if (l == nullptr || !l->far || l->fade_done) return;
        const u32 status = c.mem_read32(core + kCoreStatus);
        if (guest_pointer(status) && c.mem_read8(status + kStatusHidden) != 0u) return;
        // No spawn fade for a far spawn: the exec's own min(alpha + 2 dt, 1) then keeps it at 1.
        const float one = 1.0f;
        u32 bits;
        std::memcpy(&bits, &one, sizeof bits);
        c.mem_write32(core + kCoreAlpha, bits);
        l->fade_done = true;
        ++g_stats.fades_skipped;
    }

    void reset(u32 stage) {
        for (Life& l : lives_) l = Life{};
        far_live_.clear();
        enemy_slot_.clear();
        cur_spawn_ = -1;
        cur_startup_core_ = cur_exec_core_ = 0u;
        manager_ = 0u;
        rng::reset(stage);
        trace("{\"e\":\"stage\",\"stage\":%u}", stage);
    }

    Cpu* cpu_ = nullptr;
    u32 manager_ = 0;
    std::array<Life, kSlotCount> lives_{};
    std::vector<u32> far_live_;
    std::unordered_map<u32, u32> enemy_slot_;
    std::unordered_map<u32, Family> families_;
    int cur_spawn_ = -1;
    bool activating_ = false;
    bool in_fade_call_ = false;  // the held registrations are being made (activate)
    u32 cur_startup_core_ = 0, cur_exec_core_ = 0;
};

void at_exit() {
    if (enabled()) EntityRange::instance().print_summary();
    if (g_trace != nullptr) {
        std::fclose(g_trace);
        g_trace = nullptr;
    }
}

}  // namespace

void set_config(const Config& config) noexcept { g_config = config; }
const Config& config() noexcept { return g_config; }
const Stats& stats() noexcept { return g_stats; }

void install(Cpu& cpu, NativeObjectRange& range, NativeSetManager* set) {
    const char* trace_path = std::getenv("SHADOW_FAR_WORLD_TRACE");
    const bool want_trace = trace_path != nullptr && trace_path[0] != '\0';
    se_manager::far_request_filter = nullptr;  // set again by the entity range when Far World is on
    if (!enabled() && !want_trace) return;  // off: nothing installed, the original game
    g_range = &range;
    g_trace_only = !enabled();
    // Tuning (measurements): SHADOW_FAR_WORLD_RANGE=<props scale>,<enemies scale>, each 1..64.
    if (const char* r = std::getenv("SHADOW_FAR_WORLD_RANGE"); r != nullptr && enabled()) {
        float props = 0.0f, enemies = 0.0f;
        if (std::sscanf(r, "%f,%f", &props, &enemies) == 2 && props >= 1.0f && props <= 64.0f && enemies >= 1.0f &&
            enemies <= 64.0f) {
            g_config.props_scale = props;
            g_config.enemies_scale = enemies;
        }
    }
    if (want_trace) {
        g_trace = std::fopen(trace_path, "wb");
        if (g_trace != nullptr) std::setvbuf(g_trace, nullptr, _IOFBF, 1u << 20);
    }
    std::atexit(at_exit);
    EntityRange::instance().install(cpu, range, set);
}

}  // namespace gekko::far_world
