// Original-game bugs fixed on purpose. Contract and evidence: include/gekko/game_errata.h, docs/GAME_ERRATA.md.

#include "gekko/game_errata.h"
#include "gekko/game_memory_end.h"

#include <cstdio>
#include <cstdlib>

#include "gekko/cpu.h"
#include "gekko/native_fog.h"

namespace gekko::errata {

bool enemy_base_ai_constructor_entry(Cpu& c, Stats& stats) {
    const u32 lock = c.gpr[3] + kEnemyBaseAiLockOffset;
    ++stats.ai_constructed;
    if (c.mem_read8(lock) != 0u) {
        ++stats.ai_lock_cleared;
        c.mem_write8(lock, 0u);
    }
    return false;
}

bool player_motion_constructor_entry(Cpu& c, Stats& stats) {
    const u32 counter = c.gpr[3] + kPlayerMotionToggleOffset;
    ++stats.motion_constructed;
    if (c.mem_read32(counter) != 0u) {
        ++stats.motion_counter_cleared;
        c.mem_write32(counter, 0u);
    }
    return false;
}

namespace {

bool guest_object(u32 address) noexcept {
    return address >= 0x80000000u && address < gekko::game_memory_end() && (address & 3u) == 0u;
}

}  // namespace

bool land_layer_ready_entry(Cpu& c, Stats& stats) {
    ++stats.land_layers_ready;
    // The handles the loaded blocks' layers hold (0 = no world, {0, -1} = 0x0000FFFF = no set: 0x8004F988).
    u32 handles[kObjLandSlots * kObjLandLayers];
    u32 count = 0;
    for (u32 slot = 0; slot < kObjLandSlots; ++slot) {
        const u32 base = kObjLand + slot * kObjLandSlotSize;
        if (c.mem_read32(base) == 0u) continue;  // free
        for (u32 layer = 0; layer < kObjLandLayers; ++layer) {
            const u32 handle = c.mem_read32(base + kObjLandLayerHandle + layer * kObjLandLayerStride);
            if (handle != 0u && handle != 0x0000FFFFu) handles[count++] = handle;
        }
    }
    const u32 group = c.mem_read32(kTaskGroups + 4u + 4u * kPatternGroup);
    if (count == 0u || !guest_object(group)) return false;
    // Group 3's children in creation order; the first land set is the oldest.
    u32 clock = 0;
    bool first = true;
    u32 task = c.mem_read32(group + kTaskFirstChild);
    for (u32 guard = 0; guest_object(task) && guard < 0x10000u; ++guard, task = c.mem_read32(task + kTaskNext)) {
        if (c.mem_read32(task + kTaskVtable) != kTextureChangeVtable) continue;
        const u32 handle = c.mem_read32(task + kTextureChangeHandle);
        bool land = false;
        for (u32 i = 0; i < count && !land; ++i) land = handles[i] == handle;
        if (!land) continue;
        ++stats.land_pattern_sets;
        if (first) {
            clock = c.mem_read32(task + kTextureChangeClock);
            first = false;
        } else if (c.mem_read32(task + kTextureChangeClock) != clock) {
            c.mem_write32(task + kTextureChangeClock, clock);
            ++stats.land_clocks_aligned;
        }
    }
    return false;
}

namespace {

u32 byte_reversed(u32 v) noexcept {
    return (v >> 24) | ((v >> 8) & 0x0000FF00u) | ((v << 8) & 0x00FF0000u) | (v << 24);
}

}  // namespace

bool event_script_loaded_entry(Cpu& c, Stats& stats) {
    ++stats.event_scripts;
    const u32 buffer = c.mem_read32(c.gpr[3] + kEventRequestBuffer);
    if (!guest_object(buffer)) return false;
    const u32 count = byte_reversed(c.mem_read32(buffer + kEventScriptCount));  // not swapped yet
    if (count > kEventScriptMaxCommands) return false;
    for (u32 i = 0; i < count; ++i) {
        const u32 field = buffer + kEventScriptCommands + i * kEventCommandStride + kEventCommandFar;
        if (field + 4u > gekko::game_memory_end()) break;
        const auto authored = static_cast<s32>(byte_reversed(c.mem_read32(field)));
        if (authored < kEventFarPlausible) continue;
        c.mem_write32(field, static_cast<u32>(authored));
        ++stats.event_far_fixed;
        std::fprintf(stderr, "[errata] E6 event script command %u: far plane %d (the original read %d)\n", i,
                     authored, static_cast<s32>(byte_reversed(static_cast<u32>(authored))));
    }
    return false;
}

bool e6_requested(bool far_world) noexcept {
    const char* env = std::getenv("SHADOW_ERRATA");
    if (env != nullptr && env[0] == '0') return false;
    const char* e6 = std::getenv("SHADOW_ERRATA_E6");
    if (e6 != nullptr && e6[0] == '0') return false;
    if (e6 != nullptr && e6[0] == '1') return true;
    return far_world;  // W-C: on with --far-world
}

bool install_event_far_erratum(Cpu& cpu, Stats& stats, bool far_world) {
    if (!e6_requested(far_world)) return false;
    // The native fog owner serves 0x8017438C itself and applies E6 inside it (gekko/native_fog.h).
    if (fog::exec_owned()) {
        fog::set_e6(true);
        return true;
    }
    cpu.install_hle(
        kEventScriptLoaded, [&stats](Cpu& c) { return event_script_loaded_entry(c, stats); },
        "errata E6: event script far planes stored in the order the tick reads (declines)");
    return true;
}

bool bk_soldier_constructor_entry(Cpu& c, Stats& stats) {
    const u32 flag = c.gpr[3] + kBkSoldierLookOffset;
    ++stats.soldiers_constructed;
    if (c.mem_read8(flag) != 0u) {
        ++stats.soldier_look_cleared;
        c.mem_write8(flag, 0u);
    }
    return false;
}

bool install_soldier_look_erratum(Cpu& cpu, Stats& stats, bool far_world) {
    const char* env = std::getenv("SHADOW_ERRATA");
    if (env != nullptr && env[0] == '0') return false;
    const char* e7 = std::getenv("SHADOW_ERRATA_E7");
    const bool on = e7 != nullptr && (e7[0] == '0' || e7[0] == '1') ? e7[0] == '1' : far_world;
    if (!on || cpu.has_hle(kBkSoldierConstructor)) return false;
    cpu.install_hle(
        kBkSoldierConstructor, [&stats](Cpu& c) { return bk_soldier_constructor_entry(c, stats); },
        "errata E7: BK_SOLDIER look-at flag +0x359 initialised to 0 (declines)");
    return true;
}

bool install(Cpu& cpu, Stats& stats) {
    const char* env = std::getenv("SHADOW_ERRATA");
    if (env != nullptr && env[0] == '0') return false;
    // SHADOW_ERRATA_E3=0 leaves E3 out (an A/B of E3 alone).
    const char* e3 = std::getenv("SHADOW_ERRATA_E3");
    if (e3 == nullptr || e3[0] != '0')
        cpu.install_hle(
            kLandLayerReady, [&stats](Cpu& c) { return land_layer_ready_entry(c, stats); },
            "errata E3: land pattern sets take the oldest land set's clock (declines)");
    cpu.install_hle(
        kEnemyBaseAiConstructor, [&stats](Cpu& c) { return enemy_base_ai_constructor_entry(c, stats); },
        "errata E1: EnemyBaseAI state-machine lock byte initialised to 0 (declines)");
    cpu.install_hle(
        kPlayerMotionConstructor, [&stats](Cpu& c) { return player_motion_constructor_entry(c, stats); },
        "errata E2: PlayerMotion toggle counter +0x3EC initialised to 0 (declines)");
    return true;
}

}  // namespace gekko::errata
