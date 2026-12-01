// Far World entity range: world residency vs gameplay activation.
// Contract: include/far_world/entity_range.h; classification and evidence: docs/far-world/ENEMY_SPLIT.md; design
// history and results: docs/far-world/WB_NOTES.md.
//
// Only the classes of far_class() ever get a far life. Every other layout entry - enemies and everything coupled to
// them above all - is spawned, activated and released by the original code path alone: spawn_test() returns the
// original answer and leave_test() declines, so nothing here touches its spawn, its registry id, its lock-on, its
// randomness or its sound. The enemy hold hooks of the W-B design (registry, search cylinder, lock-on hand-over,
// start-up capture, enemy alpha, enemy grounding) are gone with the enemies' far life (ENEMY_SPLIT.md "Removed").

#include "far_world/entity_range.h"

#include <algorithm>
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
constexpr u32 kHolderFadeIn = 0x80160004u;    // (holder, f1 step): the ART GADGET spawn fade-in
// Observed for the trace only (SHADOW_FAR_WORLD_TRACE; read-only, every call declined): the ON / OFF comparison of the
// enemy registry and of the death / group notifications (ENEMY_SPLIT.md "Measurement").
constexpr u32 kRegistryAdd = 0x801A2D6Cu;     // (registry, core) -> id: the enemy registry (only caller 0x8018F80C)
constexpr u32 kRegistryRemove = 0x801A2D24u;  // (registry, id)
constexpr u32 kGroupNotify = 0x801A250Cu;     // (registry, slot, ?, kind): death / group counters and switches
// The four random wrappers (rng_isolation.h), observed for the trace when no isolation hooks them.
constexpr u32 kRandomWrappers[] = {0x8040FAE0u, 0x8040FCD0u, 0x8040FD48u, 0x8040FEE0u};
// The owner rule of the effect draws (B10, ENEMY_SPLIT.md 7): which effect belongs to a far life, and which effect a
// draw of the effect system's random slot is made for.
constexpr u32 kEffectBaseCtor = 0x80426F8Cu;  // (effect, ...): every effect's base constructor (8 subclass ctors)
constexpr u32 kGadgetExec = 0x8015AD28u;  // (dt, gadget): Gadget's exec - its gate (vt+0x1C), then its update (vt+0x10)
constexpr u32 kGadgetExecEnd = 0x8015AD8Cu;  // liveness-roots: value-only
// The per-effect updates (f1 dt, r3 effect): the six effect classes whose update runs the transform step 0x80426C84
// and their emitters (e.g. 0x80427E2C -> 0x80428338, 11 random draws). Each is run here through guest_call with the
// effect as the current one; the link of that run is the entry + 4, never fetched.
constexpr u32 kEffectUpdates[] = {0x804226BCu, 0x8042736Cu, 0x80427E2Cu, 0x80429958u, 0x8042B93Cu, 0x8042C3FCu};

// ---- code extents and return addresses: values only, never entered -----------------------------------------------
constexpr u32 kTrySpawnBegin = 0x800CA8D8u;   // 0x800CA8D8 .. 0x800CA970: the spawn test and the factory's create
constexpr u32 kTrySpawnEnd = 0x800CA970u;
constexpr u32 kReleaseNearReturn = 0x801ED9C8u;  // liveness-roots: value-only
constexpr u32 kEffectRandomReturn = 0x80028764u;  // liveness-roots: value-only

// The link of the fade-in run for a far prop: an address inside 0x80160004, never fetched.
constexpr u32 kHolderFadeLink = 0x80160008u;  // liveness-roots: value-only
constexpr u32 kHolderAlpha = 0x44u;

// ---- data ---------------------------------------------------------------------------------------------------------
constexpr u32 kFrameCounter = 0x8057E7F0u;    // the game's frame counter
constexpr u32 kGuestBase = 0x80000000u;
// The game's MT19937 object (rng_isolation.h): the trace digests it every layout pass (626 words: state and index).
constexpr u32 kRandomGenerator = 0x805E1894u;
constexpr u32 kRandomGeneratorWords = 626u;

// The layout manager, its slots and entries (docs/DRAW_DISTANCE.md, RE area 01 section 4).
constexpr u32 kManagerFactories = 0x14u;
constexpr u32 kManagerSlots = 0x18u;
constexpr u32 kManagerMode = 0x428u;          // bit 0: restricted (an event runs)
constexpr u32 kSlotCount = 0x800u;
constexpr u32 kSlotSize = 0x20u;
constexpr u32 kSlotFactoryIndex = 0x10u;
constexpr u32 kEntryFlags = 0x18u;
constexpr u32 kEntryRange = 0x23u;
constexpr u32 kFlagEnabled = 0x1u, kFlagLive = 0x2u, kFlagRunsRestricted = 0x8000u, kFlagHeld = 0x20000u;
constexpr u32 kFlagAlwaysInRange = 0x80800u;
constexpr u32 kFlagNeverOutOfRange = 0x800u;   // out-of-range test 0x800C9D54 answers "in" (gekko/native_object_range.cpp)
constexpr u32 kSdaLeaveMargin = 0x3270u;      // r13 + 0x3270: f32 50, the out-of-range margin (0x800CA324)

constexpr u32 kArtObjectHolder = 0x38u;       // ART GADGET: its model holder; holder +0x3C bits, +0x44 alpha
// A gadget object's layout slot (the gadget base, e.g. Gadget::IsOutOfRange 0x8015ABFC: lwz r3,0x28(r3)) and a
// slot's live object (RE area 01, 4.3: slot +0x0C, written by Slot_Bind / Slot_Release).
constexpr u32 kGadgetSlot = 0x28u;
constexpr u32 kSlotObject = 0x0Cu;
// The gadget base update (every gadget's update starts with it; gekko/native_attached_effects.h): its extent, values
// only (a return address inside it identifies the caller).
constexpr u32 kGadgetUpdate = 0x800E5280u;  // liveness-roots: value-only
constexpr u32 kGadgetUpdateEnd = 0x800E56ACu;  // liveness-roots: value-only

// ---- the classification (docs/far-world/ENEMY_SPLIT.md, with the evidence per class) -----------------------------
struct ClassRow {
    std::string_view name;
    Category category;
};
constexpr ClassRow kClasses[] = {
    // (a) world content: render and collision only (a collider, nothing else: r2-02 verdict A).
    {"ART WORK", Category::World},
    {"ART WORK ZONE", Category::World},
    // (b) gadgets, gameplay-neutral far: no target-list entry (0x801E75EC / 0x801E7438), no random draw, no resource
    // request at construction; they act only on contact or when hit.
    {"ART GADGET", Category::Gadget},
    {"ART GADGET ZONE", Category::Gadget},
    {"STICK", Category::Gadget},
    {"JUMP_BOARD", Category::Gadget},
    {"DASHPANEL", Category::Gadget},
    {"SAVEPOINT", Category::Gadget},
    // (c) enemies: the 14 core-based classes (core ctor 0x8018F80C) and the larva nest.
    {"GUN_SOLDIER", Category::EnemyCoupled},
    {"GUN_BEETLE", Category::EnemyCoupled},
    {"GUN_BIGFOOT", Category::EnemyCoupled},
    {"GUN_ROBOT", Category::EnemyCoupled},
    {"BK_GIANT", Category::EnemyCoupled},
    {"BK_SOLDIER", Category::EnemyCoupled},
    {"BK_WINGLARGE", Category::EnemyCoupled},
    {"BK_WINGSMALL", Category::EnemyCoupled},
    {"BK_WORM", Category::EnemyCoupled},
    {"BK_LARVA", Category::EnemyCoupled},
    {"BK_CHAOS", Category::EnemyCoupled},
    {"BK_NINJA", Category::EnemyCoupled},
    {"EGG_PAWN", Category::EnemyCoupled},
    {"EGG_PIERROT", Category::EnemyCoupled},
    {"EGG_SHADOWANDROID", Category::EnemyCoupled},
    // (c) bosses (own start-up, never leave by distance).
    {"BLACK_BULL_0210", Category::EnemyCoupled},
    {"BLACK_BULL_0412", Category::EnemyCoupled},
    {"HEAVY_DOG_0410", Category::EnemyCoupled},
    {"HEAVY_DOG_0510", Category::EnemyCoupled},
    {"BLACK_DOOM", Category::EnemyCoupled},
    {"EGG_MECA_0310", Category::EnemyCoupled},
    {"EGG_MECA_0411", Category::EnemyCoupled},
    {"EGG_MECA_0511", Category::EnemyCoupled},
    {"Diablon", Category::EnemyCoupled},
    {"EGG_LASTMECH", Category::EnemyCoupled},
    {"DEVIL_DOOM", Category::EnemyCoupled},
    // (c) spawners, turrets and armed gadgets, vehicles, combat partners, alarm and combat triggers, doors.
    {"SET GENERATOR", Category::EnemyCoupled},
    {"EggFleet", Category::EnemyCoupled},
    {"BA GUNSHIP", Category::EnemyCoupled},
    {"ARKCANNON", Category::EnemyCoupled},
    {"DEFENSE_SYSTEM", Category::EnemyCoupled},
    {"TANK", Category::EnemyCoupled},
    {"Helicopter", Category::EnemyCoupled},
    {"BK_TANK_COLI", Category::EnemyCoupled},
    {"SET_VEHICLE", Category::EnemyCoupled},
    {"SET_CHARACTOR", Category::EnemyCoupled},
    {"WATCH CAMERA", Category::EnemyCoupled},
    {"Monster", Category::EnemyCoupled},
    {"MonsterControl", Category::EnemyCoupled},
    {"SETCOLLISION", Category::EnemyCoupled},
    {"DOOR", Category::EnemyCoupled},
    {"BASE DOOR", Category::EnemyCoupled},
    {"MORPHDOOR", Category::EnemyCoupled},
    // (d) local effect and trigger volumes: their authored range (PARTICLE 0x258A first).
    {"PARTICLE", Category::LocalVolume},
    {"SET_SE_LOOP", Category::LocalVolume},
    {"SET_SE_ONESHOT", Category::LocalVolume},
    {"LIGHT_COLI", Category::LocalVolume},
    {"HINT COLLISION", Category::LocalVolume},
    {"HINT CONTROLLER", Category::LocalVolume},
    {"BlockChange", Category::LocalVolume},
    {"MissionClearCollision", Category::LocalVolume},
    {"DebugDebugMissionClearCollision", Category::LocalVolume},
    {"DARKSPINENTRANCE", Category::LocalVolume},
    {"E_B_COLI", Category::LocalVolume},
    {"E_P_COLI", Category::LocalVolume},
    {"TORNADO_COLLI", Category::LocalVolume},
    {"ELEC_CIRCUITCOLLI", Category::LocalVolume},
    {"GravityChangeZone", Category::LocalVolume},
    {"GravityChangeCollision", Category::LocalVolume},
    {"RainEffect", Category::LocalVolume},
};

bool g_trace_only = false;  // Far World off, observers for the trace only
Config g_config;
Stats g_stats;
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

// FNV-1a over the generator object: equal digests in two runs at the same pass mean the same global random sequence.
u64 random_digest(Cpu& c) {
    u64 h = 0xCBF29CE484222325ull;
    for (u32 i = 0; i < kRandomGeneratorWords; ++i) {
        h ^= c.mem_read32(kRandomGenerator + i * 4u);
        h *= 0x100000001B3ull;
    }
    return h;
}

class EntityRange final : public NativeObjectRange::FarPolicy, public NativeObjectRange::Listener, public setobj::ExtendedRange {
public:
    // ---- NativeObjectRange::FarPolicy -----------------------------------------------------------------------------
    // Only a far class can get a far life; every other entry takes the original answer and is not recorded beyond
    // its life count (the trace).
    bool spawn_test(Cpu& c, u32 manager, u32 slot, u32 entry, u32 point, bool within) override {
        manager_ = manager;
        const int index = slot_index(c, slot);
        if (index < 0) return within;
        bool spawn = within;
        bool far = false;
        float distance2 = 0.0f;
        if (!within && far_slot(c, slot)) {
            float position[3], at[3];
            read_vec(c, entry, position);
            read_vec(c, point, at);
            distance2 = NativeObjectRange::distance_squared(position, at);
            const float radius = far_radius(c, entry);
            if (distance2 <= radius * radius) spawn = far = true;
        }
        if (spawn) begin_life(c, static_cast<u32>(index), slot, far, distance2);
        return spawn;
    }

    bool leave_test(Cpu& c, u32 slot, u32 entry, bool& out) override {
        if (c.lr == kReleaseNearReturn) return false;  // link release-near: a gameplay rule, the original test
        if (slot_index(c, slot) < 0 || !far_slot(c, slot)) return false;  // every other class: the original test
        float position[3];
        read_vec(c, entry, position);
        const float radius = far_radius(c, entry) * (1.0f + g_config.leave_margin) + 50.0f;
        std::string error;
        if (!NativeObjectRange::every_player_outside(c, position, radius * radius, out, error)) return false;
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
    void install(Cpu& cpu, NativeObjectRange& range, NativeSetManager* set, bool isolate_randomness) {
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
        if (g_trace != nullptr) install_trace_observers(cpu, !(on && isolate_randomness));
        if (!on) return;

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
        if (isolate_randomness) {
            rng::install(cpu, &EntityRange::classify_static);
            install_effect_owner_rule(cpu);
        }
        se_manager::far_request_filter = &EntityRange::sound_held_static;
    }

    static rng::Source classify_static(Cpu& c) {
        const rng::Source s = instance().classify(c);
        if (g_trace != nullptr && s.kind == rng::Kind::Global) instance().log_draw(c);
        return s;
    }
    static bool sound_held_static(Cpu& c) { return instance().sound_held(c); }
    static EntityRange& instance() {
        static EntityRange range;
        return range;
    }

    void print_summary() const {
        std::fprintf(stderr,
                     "far world: %llu far spawns, %llu near spawns, %llu reached orig_seen, %llu far leaves; fades "
                     "skipped %llu\n",
                     static_cast<unsigned long long>(g_stats.far_spawns),
                     static_cast<unsigned long long>(g_stats.near_spawns),
                     static_cast<unsigned long long>(g_stats.orig_seen),
                     static_cast<unsigned long long>(g_stats.far_leaves),
                     static_cast<unsigned long long>(g_stats.fades_skipped));
        std::fprintf(stderr,
                     "far world sound: %llu requests of far lives before orig_seen held, %llu of lives kept past the "
                     "original's release held\n",
                     static_cast<unsigned long long>(g_stats.sounds_held),
                     static_cast<unsigned long long>(g_stats.sounds_held_beyond));
        std::fprintf(stderr,
                     "far world random owner rule: %llu effects of far-class objects, %llu of their draws isolated, %llu "
                     "effect draws outside an effect update\n",
                     static_cast<unsigned long long>(g_stats.effects_owned),
                     static_cast<unsigned long long>(g_stats.effect_draws_far),
                     static_cast<unsigned long long>(g_stats.effect_draws_outside_update));
        const rng::Stats& r = rng::stats();
        std::fprintf(stderr,
                     "far world random: global %llu, effects %llu, shake %llu, rain %llu, entity far %llu\n",
                     static_cast<unsigned long long>(r.global), static_cast<unsigned long long>(r.effect),
                     static_cast<unsigned long long>(r.shake), static_cast<unsigned long long>(r.rain),
                     static_cast<unsigned long long>(r.entity_far));
    }

private:
    struct Life {
        u32 life = 0;             // spawns of this slot so far (the stream key's life)
        bool live = false;        // a life is running (as far as this module knows)
        bool far = false;         // it began beyond the original range
        bool orig_seen = false;
        bool in_far_list = false;
        bool holder_logged = false;
        bool beyond = false, beyond_valid = false;  // beyond_original, cached for the frame beyond_frame
        u32 beyond_frame = 0;
        u32 spawn_frame = 0, orig_frame = 0;
    };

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

    // Whether the slot's class may live far (far_class), cached per factory row.
    bool far_slot(Cpu& c, u32 slot) {
        const u32 factory = factory_of(c, slot);
        if (factory == 0u) return false;
        if (auto it = far_classes_.find(factory); it != far_classes_.end()) return it->second;
        const bool far = far_class(class_name(c, factory));
        far_classes_.emplace(factory, far);
        return far;
    }

    static float far_radius(Cpu& c, u32 entry) {
        return 100.0f * static_cast<float>(c.mem_read8(entry + kEntryRange)) * g_config.props_scale;
    }

    void begin_life(Cpu& c, u32 index, u32 slot, bool far, float distance2) {
        Life& l = lives_[index];
        ++l.life;
        l.live = true;
        l.far = far;
        l.orig_seen = !far;
        l.holder_logged = false;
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
    static bool original_would_spawn(Cpu& c, u32 slot, u32 entry, u32 flags, bool restricted,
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
            flush_draw_log();  // the draws since the previous pass, before this pass's eye
            float eye[3];
            read_vec(c, points[0], eye);
            trace("{\"e\":\"eye\",\"f\":%u,\"p\":[%.3f,%.3f,%.3f],\"mt\":\"%016llx\"}", now, static_cast<double>(eye[0]),
                  static_cast<double>(eye[1]), static_cast<double>(eye[2]),
                  static_cast<unsigned long long>(random_digest(c)));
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
        const u32 object = c.mem_read32(slot + kSlotObject);
        if (!guest_pointer(object)) return;
        const u32 holder = c.mem_read32(object + kArtObjectHolder);
        if (!guest_pointer(holder)) return;
        trace("{\"e\":\"holder\",\"f\":%u,\"slot\":%u,\"bits\":%u,\"alpha\":%.4f}", frame(c), index,
              c.mem_read32(holder + 0x3Cu), static_cast<double>(word_float(c.mem_read32(holder + 0x44u))));
    }

    // The original would spawn the object now: from here on it is the original's object (its sound requests pass).
    void activate(Cpu& c, u32 index) {
        Life& l = lives_[index];
        l.orig_seen = true;
        l.orig_frame = frame(c);
        ++g_stats.orig_seen;
        trace("{\"e\":\"orig\",\"f\":%u,\"slot\":%u,\"life\":%u,\"spawned\":%u}", l.orig_frame, index, l.life,
              l.spawn_frame);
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

    // A far life's spawn in progress (its constructor runs under 0x800CA8D8): the slot, else -1.
    int far_spawn_in_progress(Cpu& c) const {
        if (cur_spawn_ < 0) return -1;
        const Life& l = lives_[cur_spawn_];
        if (!l.far || l.orig_seen || !inside(c, kTrySpawnBegin, kTrySpawnEnd)) return -1;
        return cur_spawn_;
    }

    // The randomness rule (B10 / B11 since the owner rule, ENEMY_SPLIT.md 7): a draw comes from a keyed stream only
    // when the original game would not make it at all -
    //  * a draw inside a FAR life's spawn (its constructor, the effects it creates there included): that life's stream;
    //  * a draw of the effect system's random slot (0x80028754, LR 0x80028764) made while an effect is updated
    //    (kEffectUpdates) whose owner is a far-class object the original does not have now (before orig_seen, past
    //    the original's release, or a life that has ended): the effect stream.
    // Everything else - every enemy, the damage shake, the rain, every effect of the original's own content -
    // draws from the global generator exactly as in the original.
    rng::Source classify(Cpu& c) {
        rng::Source s;
        if (const int index = far_spawn_in_progress(c); index >= 0) {
            s.kind = rng::Kind::EntityFar;
            s.slot = static_cast<u32>(index);
            s.life = lives_[index].life;
            return s;
        }
        if (c.lr == kEffectRandomReturn) {
            if (cur_effect_ == 0u) {
                ++g_stats.effect_draws_outside_update;
                return s;
            }
            const auto it = effect_owner_.find(cur_effect_);
            if (it != effect_owner_.end() && absent_in_original(c, it->second)) {
                ++g_stats.effect_draws_far;
                s.kind = rng::Kind::Effect;
            }
        }
        return s;
    }

    struct EffectOwner {
        u32 slot = 0;
        u32 life = 0;
    };

    // The owner object of an effect is absent from the original game now: its life is far and before orig_seen, it is
    // kept past the original's release (beyond_original, cached per frame), or the life the effect was made for has
    // ended (Far World released it later than the original would have).
    bool absent_in_original(Cpu& c, const EffectOwner& o) {
        Life& l = lives_[o.slot];
        if (!l.live || l.life != o.life) return true;
        if (l.far && !l.orig_seen) return true;
        const u32 now = frame(c);
        if (l.beyond_frame != now || !l.beyond_valid) {
            l.beyond = beyond_original(c, static_cast<int>(o.slot));
            l.beyond_frame = now;
            l.beyond_valid = true;
        }
        return l.beyond;
    }

    // An effect is being constructed (0x80426F8C, r3 = the effect): its owner, when it is made inside the spawn of a
    // far-class object (its constructor, near or far spawn). Effects such an object makes later in its update are not
    // attributed (ENEMY_SPLIT.md 7: measured by the random digest).
    void on_effect_ctor(Cpu& c) {
        const u32 effect = c.gpr[3];
        if (g_trace != nullptr) {  // the creation chain (return addresses, innermost first), for the owner rule's RE
            std::string chain;
            char item[16];
            std::snprintf(item, sizeof item, "%u", c.lr);
            chain += item;
            u32 sp = c.gpr[1];
            for (int depth = 0; depth < 10 && guest_pointer(sp); ++depth) {
                const u32 next = c.mem_read32(sp);
                if (next <= sp || !guest_pointer(next)) break;
                std::snprintf(item, sizeof item, ",%u", c.mem_read32(next + 4u));
                chain += item;
                sp = next;
            }
            trace("{\"e\":\"fx\",\"f\":%u,\"effect\":%u,\"spawn\":%d,\"chain\":[%s]}", frame(c), effect,
                  cur_spawn_ >= 0 && inside(c, kTrySpawnBegin, kTrySpawnEnd) ? cur_spawn_ : -1, chain.c_str());
        }
        // The owner, innermost context first (the creation chains measured on Westopolis, ENEMY_SPLIT.md 7):
        //  * an effect made by an effect's update (a child effect, 0x8042736C's 0x80427A90 -> 0x80423ADC path) belongs
        //    to the parent's owner;
        //  * one made inside a layout spawn belongs to the spawned far-class object;
        //  * one made inside a gadget's update (under Gadget's exec 0x8015AD28: the base step's attach 0x8016749C, or a
        //    class's own, e.g. STICK's 0x80122A38 -> 0x8016760C) belongs to that gadget (execs do not nest; the object
        //    is the one of the last entry).
        EffectOwner owner{};
        bool owned = false;
        if (cur_effect_ != 0u) {
            if (const auto parent = effect_owner_.find(cur_effect_); parent != effect_owner_.end()) {
                owner = parent->second;
                owned = true;
            }
        } else if (cur_spawn_ >= 0 && inside(c, kTrySpawnBegin, kTrySpawnEnd)) {
            const u32 slot = c.mem_read32(manager_ + kManagerSlots) + static_cast<u32>(cur_spawn_) * kSlotSize;
            if (far_slot(c, slot)) {
                owner = EffectOwner{static_cast<u32>(cur_spawn_), lives_[cur_spawn_].life};
                owned = true;
            }
        } else if (gadget_object_ != 0u && inside(c, kGadgetExec, kGadgetExecEnd)) {
            const u32 slot = c.mem_read32(gadget_object_ + kGadgetSlot);
            const int s = slot_index(c, slot);
            if (s >= 0 && c.mem_read32(slot + kSlotObject) == gadget_object_ && far_slot(c, slot)) {
                owner = EffectOwner{static_cast<u32>(s), lives_[s].life};
                owned = true;
            }
        }
        if (!owned) {
            effect_owner_.erase(effect);  // a recycled address: no longer a far-class object's effect
            return;
        }
        effect_owner_[effect] = owner;
        ++g_stats.effects_owned;
    }

    // The owner rule's hooks (Far World on, isolation on).
    void install_effect_owner_rule(Cpu& cpu) {
        cpu.install_hle(kEffectBaseCtor, [this](Cpu& c) {
            if (manager_ != 0u) on_effect_ctor(c);
            return false;
        }, "far world: effect base constructor (owner of the effect)");
        cpu.install_hle(kGadgetExec, [this](Cpu& c) {
            gadget_object_ = c.gpr[3];  // (f1 dt, r3 gadget)
            return false;
        }, "far world: gadget exec (the object whose update runs)");
        for (const u32 address : kEffectUpdates) {
            cpu.install_hle(address, [this, address](Cpu& c) {
                if (effect_passthrough_ == address) {
                    effect_passthrough_ = 0u;
                    return false;  // the run below: the original body
                }
                const u32 saved = cur_effect_;
                cur_effect_ = c.gpr[3];
                effect_passthrough_ = address;
                u32 ignored = 0;
                (void)guest_call(c, address, address + 4u, {c.gpr[3]}, ignored);
                effect_passthrough_ = 0u;
                cur_effect_ = saved;
                return true;  // run (or the run is stopped)
            }, "far world: effect update (the effect whose draws follow)");
        }
    }
    // A sound-effect request (PlaySimple / PlayFlags / Play3D, r6 = the owner word) of a far life before orig_seen:
    // the original game has not spawned the entity, so the request does not exist (docs/distance-streaming/
    // sound-fix/README.md). Most come from the per-frame flush 0x801D4650 of the looping emitters the objects
    // register (0x801D3FD8 / 0x801D4168 / 0x801D41F8 / 0x801D4290, owner = the registering object), so the owner word
    // decides first: a gadget object bound to its slot. A request without such an owner is attributed to the far life
    // whose spawn is in progress. (Enemies have no far life: their requests are never held.)
    bool sound_held(Cpu& c) {
        if (manager_ == 0u) return false;
        // The gadget base update's motion-event sounds (PlayFlags at 0x800E5504 / 0x800E5600, owner 0) are asked
        // with the object in r31 (0x800E5298 mr r31,r3).
        const bool base_update = c.lr >= kGadgetUpdate && c.lr < kGadgetUpdateEnd;
        const u32 owner = c.gpr[6] != 0u ? c.gpr[6] : (base_update ? c.gpr[31] : 0u);
        int index = -1;
        if (guest_pointer(owner) && guest_pointer(owner + kGadgetSlot)) {
            const u32 slot = c.mem_read32(owner + kGadgetSlot);
            const int s = slot_index(c, slot);
            if (s >= 0 && c.mem_read32(slot + kSlotObject) == owner) index = s;
        }
        if (index < 0) index = far_spawn_in_progress(c);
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

    // An object Far World keeps alive past the original's release: a far-class entry (the far leave test replaces the
    // original's, near and far spawns alike) whose original out-of-range test 0x800C9D54 would answer "out" now (no
    // player within 100 x range + the 50 margin; never for an entry flagged never-out-of-range). The original has
    // released it, so it makes no request either. Without this, the looping emitters (priority 2) of the props kept
    // alive behind the player pile up - in Sky Troops the ART GADGET / STICK 0x1024 and ART WORK 0x733D loops, a burst
    // of them from Eggman's arrival on - until the 32 normal channels are all held by loops and every priority-1
    // one-shot finds no channel (the allocator 0x801D5A18 steals only lower or equal priority). Enemies are never
    // such an object since the enemy split: their leave is the original's.
    bool beyond_original(Cpu& c, int index) {
        const u32 slot = c.mem_read32(manager_ + kManagerSlots) + static_cast<u32>(index) * kSlotSize;
        const u32 entry = c.mem_read32(slot);
        if (!guest_pointer(entry)) return false;
        if ((c.mem_read32(entry + kEntryFlags) & kFlagNeverOutOfRange) != 0u) return false;
        if (!far_slot(c, slot)) return false;
        float position[3];
        read_vec(c, entry, position);
        const float margin = word_float(c.mem_read32(c.gpr[13] + kSdaLeaveMargin));
        const float radius = NativeObjectRange::out_of_range_radius(c.mem_read8(entry + kEntryRange), margin);
        bool out = false;
        std::string error;
        return NativeObjectRange::every_player_outside(c, position, radius * radius, out, error) && out;
    }

    // Read-only observers for the trace (both modes): what the ON / OFF comparison of the enemy registry and the
    // death / group notifications reads. Every call is declined.
    // A draw from the global generator, for the trace: keyed by the wrapper's return address and the one above it.
    void log_draw(Cpu& c) {
        u32 caller = 0;
        const u32 back = c.mem_read32(c.gpr[1]);
        if (guest_pointer(c.gpr[1]) && guest_pointer(back)) caller = c.mem_read32(back + 4u);
        ++draw_log_[(static_cast<u64>(c.lr) << 32) | caller];
    }

    void flush_draw_log() {
        if (draw_log_.empty()) return;
        std::vector<std::pair<u64, u32>> rows(draw_log_.begin(), draw_log_.end());
        std::sort(rows.begin(), rows.end());
        std::string line = "{\"e\":\"rnd\",\"c\":[";
        char item[48];
        for (std::size_t i = 0; i < rows.size(); ++i) {
            std::snprintf(item, sizeof item, "%s[%u,%u,%u]", i == 0 ? "" : ",", static_cast<u32>(rows[i].first >> 32),
                          static_cast<u32>(rows[i].first), rows[i].second);
            line += item;
        }
        line += "]}";
        trace("%s", line.c_str());
        draw_log_.clear();
    }

    void install_trace_observers(Cpu& cpu, bool observe_random) {
        // The global generator's callers per layout pass (rnd events): with isolation on, classify() logs the draws
        // it leaves to the generator; otherwise these observers log every draw.
        if (observe_random)
            for (const u32 wrapper : kRandomWrappers)
                cpu.install_hle(wrapper, [this](Cpu& c) {
                    log_draw(c);
                    return false;
                }, "far world trace: random wrapper (observed)");
        cpu.install_hle(kRegistryAdd, [this](Cpu& c) {
            const int slot = cur_spawn_ >= 0 && inside(c, kTrySpawnBegin, kTrySpawnEnd) ? cur_spawn_ : -1;
            trace("{\"e\":\"reg\",\"f\":%u,\"slot\":%d}", frame(c), slot);
            return false;
        }, "far world trace: enemy registry registration (observed)");
        cpu.install_hle(kRegistryRemove, [](Cpu& c) {
            trace("{\"e\":\"unreg\",\"f\":%u,\"id\":%u}", frame(c), c.gpr[4]);
            return false;
        }, "far world trace: enemy registry removal (observed)");
        cpu.install_hle(kGroupNotify, [this](Cpu& c) {
            const u32 slot = c.gpr[4];
            const u32 kind = c.gpr[6];
            if (kind != 0u && slot != 0u)
                trace("{\"e\":\"group\",\"f\":%u,\"slot\":%d,\"kind\":%u}", frame(c), slot_index(c, slot), kind);
            return false;
        }, "far world trace: death / group notification (observed)");
    }

    void reset(u32 stage) {
        for (Life& l : lives_) l = Life{};
        far_live_.clear();
        effect_owner_.clear();
        cur_effect_ = effect_passthrough_ = gadget_object_ = 0u;
        cur_spawn_ = -1;
        manager_ = 0u;
        rng::reset(stage);
        trace("{\"e\":\"stage\",\"stage\":%u}", stage);
    }

    Cpu* cpu_ = nullptr;
    u32 manager_ = 0;
    std::array<Life, kSlotCount> lives_{};
    std::vector<u32> far_live_;
    std::unordered_map<u32, bool> far_classes_;
    int cur_spawn_ = -1;
    bool in_fade_call_ = false;  // the fade-in run of a far prop is in progress
    std::unordered_map<u64, u32> draw_log_;  // trace: (wrapper LR, its caller's LR) -> global draws since the last pass
    std::unordered_map<u32, EffectOwner> effect_owner_;  // effect -> the far-class object it was made for
    u32 cur_effect_ = 0;          // the effect whose update runs (kEffectUpdates), 0 outside
    u32 effect_passthrough_ = 0;  // the effect update entry the wrapper is running right now
    u32 gadget_object_ = 0;       // the gadget whose exec started last
};

void at_exit() {
    if (enabled()) EntityRange::instance().print_summary();
    if (g_trace != nullptr) {
        std::fclose(g_trace);
        g_trace = nullptr;
    }
}

}  // namespace

Category class_category(std::string_view name) noexcept {
    for (const ClassRow& row : kClasses)
        if (row.name == name) return row.category;
    return Category::Original;
}

bool far_class(std::string_view name) noexcept {
    const Category category = class_category(name);
    return category == Category::World || category == Category::Gadget;
}

void set_config(const Config& config) noexcept { g_config = config; }
const Config& config() noexcept { return g_config; }
const Stats& stats() noexcept { return g_stats; }

void install(Cpu& cpu, NativeObjectRange& range, NativeSetManager* set) {
    const char* trace_path = std::getenv("SHADOW_FAR_WORLD_TRACE");
    const bool want_trace = trace_path != nullptr && trace_path[0] != '\0';
    se_manager::far_request_filter = nullptr;  // set again by the entity range when Far World is on
    if (!enabled() && !want_trace) return;  // off: nothing installed, the original game
    g_trace_only = !enabled();
    // Measurement aids (Far World on only; WB_NOTES "How to enable"):
    //  SHADOW_FAR_WORLD_RANGE=<props scale> (1..64; an old "<props>,<enemies>" pair is accepted, enemies have no far
    //  range any more);
    //  SHADOW_FAR_WORLD_RNG=global: no randomness isolation at all (every draw from the global generator).
    if (const char* r = std::getenv("SHADOW_FAR_WORLD_RANGE"); r != nullptr && enabled()) {
        float props = 0.0f;
        if (std::sscanf(r, "%f", &props) == 1 && props >= 1.0f && props <= 64.0f) g_config.props_scale = props;
    }
    bool isolate = true;
    if (const char* g = std::getenv("SHADOW_FAR_WORLD_RNG"); g != nullptr && std::strcmp(g, "global") == 0)
        isolate = false;
    if (want_trace) {
        g_trace = std::fopen(trace_path, "wb");
        if (g_trace != nullptr) std::setvbuf(g_trace, nullptr, _IOFBF, 1u << 20);
    }
    std::atexit(at_exit);
    EntityRange::instance().install(cpu, range, set, isolate);
}

}  // namespace gekko::far_world
