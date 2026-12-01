// Original-game bugs fixed on purpose. Contract and evidence: include/gekko/game_errata.h, docs/GAME_ERRATA.md.

#include "gekko/game_errata.h"
#include "gekko/game_memory_end.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "gekko/cpu.h"
#include "gekko/native_fog.h"
#include "gekko/native_guest_call.h"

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

// ---- E8: GUN Fortress's plasma lamps ------------------------------------------------------------------------------

namespace {

bool guest_string_is(Cpu& c, u32 address, const char* text) noexcept {
    for (u32 i = 0;; ++i) {
        const u8 expected = static_cast<u8>(text[i]);
        if (c.mem_read8(address + i) != expected) return false;
        if (expected == 0u) return true;
    }
}

struct TorchScale {
    u32 num = kTorchScaleNum, den = kTorchScaleDen;
};

TorchScale torch_scale() noexcept {
    TorchScale scale;
#if !defined(GEKKO_SHIPPING)
    // Diagnostics: SHADOW_ERRATA_E8_SCALE=<num>/<den> replaces the scale (measurements only).
    if (const char* env = std::getenv("SHADOW_ERRATA_E8_SCALE"); env != nullptr && env[0] != '\0') {
        char* end = nullptr;
        const unsigned long num = std::strtoul(env, &end, 10);
        if (end != nullptr && *end == '/') {
            const unsigned long den = std::strtoul(end + 1, nullptr, 10);
            if (den != 0u && num <= 4u * den) scale = {static_cast<u32>(num), static_cast<u32>(den)};
        }
    }
#endif
    return scale;
}

#if !defined(GEKKO_SHIPPING)
// Diagnostics: SHADOW_E8_TRACE=<file> logs every Particle3D draw (the element's identity, its particle and quad record
// 0) and every effect launch, whether E8 is on or not. The hooks decline when E8 is off: an observation only.
std::FILE* trace_file() {
    static std::FILE* file = [] {
        const char* path = std::getenv("SHADOW_E8_TRACE");
        std::FILE* out = path != nullptr && path[0] != '\0' ? std::fopen(path, "w") : nullptr;
        if (out != nullptr)
            std::fputs("kind,tick,element,torch,vtable,tpl_id,tpl_name,archive,flags,bucket,cap,count,head,unit_age,"
                       "size_x,size_y,size_z,u0,v0,u1,v1,unit_rgba,emit_x,emit_y,emit_z,"
                       "q0x,q0y,q0z,q0rgba,q0u,q0v,q1x,q1y,q1z,q1rgba,q1u,q1v,q2x,q2y,q2z,q2rgba,q2u,q2v,"
                       "q3x,q3y,q3z,q3rgba,q3u,q3v\n",
                       out);
        return out;
    }();
    return file;
}

float as_float(u32 bits) noexcept {
    float value;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

void trace_draw(Cpu& c, u32 element, bool torch) {
    std::FILE* out = trace_file();
    if (out == nullptr) return;
    const u32 common = c.mem_read32(element + kElementCommon);
    const u32 tpl = guest_object(common) ? common - kTemplateFromCommon : 0u;
    char name[33] = {}, archive[33] = {};
    u32 id = 0;
    if (tpl != 0u) {
        for (u32 i = 0; i < 32u; ++i) name[i] = static_cast<char>(c.mem_read8(tpl + i));
        id = c.mem_read32(tpl + kTemplateId);
        const u32 texture = c.mem_read32(tpl + kTemplateTexture);
        if (guest_object(texture))
            for (u32 i = 0; i < 32u; ++i) archive[i] = static_cast<char>(c.mem_read8(texture + 0x20u + i));
    }
    const u32 head = c.mem_read32(element + kElementListHead);
    std::fprintf(out, "draw,%llu,%08X,%d,%08X,%u,%s,%s,%08X,%u,%d,%u,%08X,",
                 static_cast<unsigned long long>(c.game_clock().now()), element, torch ? 1 : 0, c.mem_read32(element),
                 id, name, archive, c.mem_read32(element + kElementFlags), c.mem_read32(element + 0x30u),
                 static_cast<s32>(c.mem_read32(element + kElementCapacity)), c.mem_read32(element + kElementCount), head);
    if (guest_object(head)) {
        std::fprintf(out, "%g,%g,%g,%g,%g,%g,%g,%g,%02X%02X%02X%02X,", as_float(c.mem_read32(head + 0x50u)),
                     as_float(c.mem_read32(head + 0x28u)), as_float(c.mem_read32(head + 0x2Cu)),
                     as_float(c.mem_read32(head + 0x30u)), as_float(c.mem_read32(head + 0x34u)),
                     as_float(c.mem_read32(head + 0x38u)), as_float(c.mem_read32(head + 0x40u)),
                     as_float(c.mem_read32(head + 0x44u)), c.mem_read32(head + 0x54u) >> 22,
                     c.mem_read32(head + 0x58u) >> 22, c.mem_read32(head + 0x5Cu) >> 22, c.mem_read32(head + 0x60u) >> 22);
    } else {
        std::fputs(",,,,,,,,,", out);
    }
    std::fprintf(out, "%g,%g,%g", as_float(c.mem_read32(element + 0x84u)), as_float(c.mem_read32(element + 0x88u)),
                 as_float(c.mem_read32(element + 0x8Cu)));
    const u32 records = c.mem_read32(element + kElementRecords);
    for (u32 v = 0; v < 4u; ++v) {
        const u32 at = records + v * kQuadVertexStride;
        if (!guest_object(records)) {
            std::fputs(",,,,,,", out);
            continue;
        }
        std::fprintf(out, ",%g,%g,%g,%08X,%g,%g", as_float(c.mem_read32(at)), as_float(c.mem_read32(at + 4u)),
                     as_float(c.mem_read32(at + 8u)), c.mem_read32(at + kQuadVertexColour),
                     as_float(c.mem_read32(at + 0x1Cu)), as_float(c.mem_read32(at + 0x20u)));
    }
    std::fputc('\n', out);
}

void trace_launch(Cpu& c) {
    std::FILE* out = trace_file();
    if (out == nullptr) return;
    // r3 manager, r4 the resource holder (+4 the EFD), r5 the template id; the back chain's saved return addresses.
    u32 chain[4] = {};
    u32 frame = c.gpr[1];
    for (u32 i = 0; i < 4u && guest_object(frame); ++i) {
        frame = c.mem_read32(frame);
        if (!guest_object(frame)) break;
        chain[i] = c.mem_read32(frame + 4u);
    }
    std::fprintf(out, "launch,%llu,%08X,%08X,%u,%08X,%08X,%08X,%08X,%08X,%08X,%08X\n",
                 static_cast<unsigned long long>(c.game_clock().now()), c.gpr[3], c.gpr[4], c.gpr[5], c.gpr[6], c.gpr[7],
                 c.lr, chain[0], chain[1], chain[2], chain[3]);
}
#endif

}  // namespace

bool torch_element(Cpu& c, u32 element) noexcept {
    const u32 common = c.mem_read32(element + kElementCommon);
    if (!guest_object(common) || common < 0x80000000u + kTemplateFromCommon) return false;
    const u32 tpl = common - kTemplateFromCommon;
    if (c.mem_read32(tpl + kTemplateId) != kTorchTemplateId) return false;  // the cheap test first
    if ((c.mem_read32(tpl + kTemplateType) >> 16) != 5u) return false;
    if (!guest_string_is(c, tpl, kTorchTemplateName)) return false;
    const u32 texture = c.mem_read32(tpl + kTemplateTexture);
    if (!guest_object(texture) || !guest_string_is(c, texture, kTorchTexture) ||
        !guest_string_is(c, texture + 0x20u, kTorchArchive))
        return false;
    const u32 block = c.mem_read32(element + kElementBlock);
    if (block != tpl + 0x60u) return false;
    // The parameters the flicker comes from (a changed template is not the lamp this fix was made for).
    return c.mem_read32(common + 0x0Cu) == kTorchParticleLife && (c.mem_read32(block + 4u) >> 16) == 1u &&
           c.mem_read32(block + 0x10u) == kTorchRate;
}

bool particle3d_draw_entry(Cpu& c, Stats& stats) {
    static bool nested = false;  // the original draw, entered from here
    if (nested) return false;
    const u32 element = c.gpr[3];
    const bool torch = torch_element(c, element);
#if !defined(GEKKO_SHIPPING)
    trace_draw(c, element, torch);
#endif
    if (!torch) return false;
    const u32 flags = c.mem_read32(element + kElementFlags);
    if ((flags & 1u) == 0u || (flags & 8u) != 0u || c.mem_read32(element + kElementAtomicMode) != 0u) return false;
    const u32 records = c.mem_read32(element + kElementRecords);
    if (!guest_object(records)) return false;
    const u32 count = c.mem_read32(element + kElementCount);
    const u32 head = c.mem_read32(element + kElementListHead);
    bool hold = false;
    if (count == 0u && head == 0u) {
        // The dark frame: the particle reached age 5 and was removed in this frame's update. Record 0 still holds the
        // age-4 quad the update wrote on the previous frame (the update writes records only for live particles); a
        // record never written (alpha 0) is not drawn.
        if (c.mem_read8(records + kQuadVertexColour + 3u) == 0u) return false;
        hold = true;
    } else if (count != 1u || head == 0u) {
        return false;
    }
    // Scale the quad's vertex colours (R, G, B of the 4 vertices), keeping the original bytes to restore.
    const TorchScale scale = torch_scale();
    u8 saved[4][3];
    for (u32 v = 0; v < 4u; ++v)
        for (u32 k = 0; k < 3u; ++k) {
            const u32 at = records + v * kQuadVertexStride + kQuadVertexColour + k;
            saved[v][k] = c.mem_read8(at);
            c.mem_write8(at, static_cast<u8>(std::min<u32>(255u, (saved[v][k] * scale.num + scale.den / 2u) / scale.den)));
        }
    // The draw walks the particle list only as a counter (record i for the i-th unit, i < max particles = 1): on the
    // dark frame a non-zero head makes it draw record 0 once.
    if (hold) c.mem_write32(element + kElementListHead, element);
    nested = true;
    u32 result = 0;
    const bool drawn = guest_call_in_frame(c, kParticle3DDraw, c.lr, {element}, result);
    nested = false;
    if (hold) c.mem_write32(element + kElementListHead, 0u);
    for (u32 v = 0; v < 4u; ++v)
        for (u32 k = 0; k < 3u; ++k) c.mem_write8(records + v * kQuadVertexStride + kQuadVertexColour + k, saved[v][k]);
    if (!drawn) return true;  // the run is stopped (guest_call reported it)
    ++stats.torch_draws;
    if (hold) ++stats.torch_dark_filled;
    return true;
}

bool e8_requested() noexcept {
    const char* env = std::getenv("SHADOW_ERRATA");
    if (env != nullptr && env[0] == '0') return false;
    const char* e8 = std::getenv("SHADOW_ERRATA_E8");
    return e8 == nullptr || e8[0] != '0';
}

bool install(Cpu& cpu, Stats& stats) {
#if !defined(GEKKO_SHIPPING)
    // The E8 trace observes with E8 on or off (the hook then only declines).
    if (trace_file() != nullptr) {
        const bool on = e8_requested();
        cpu.install_hle(
            kParticle3DDraw,
            [&stats, on](Cpu& c) {
                if (on) return particle3d_draw_entry(c, stats);
                trace_draw(c, c.gpr[3], torch_element(c, c.gpr[3]));
                return false;
            },
            on ? "errata E8: GUN Fortress plasma lamps held through the dark frame (traced)"
               : "E8 trace: Particle3D draws (declines)");
        cpu.install_hle(
            kEffectLaunch,
            [](Cpu& c) {
                trace_launch(c);
                return false;
            },
            "E8 trace: effect launches (declines)");
    }
#endif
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
    // SHADOW_ERRATA_E7=0 leaves E7 out (the original's stale byte).
    const char* e7 = std::getenv("SHADOW_ERRATA_E7");
    if (e7 == nullptr || e7[0] != '0')
        cpu.install_hle(
            kBkSoldierConstructor, [&stats](Cpu& c) { return bk_soldier_constructor_entry(c, stats); },
            "errata E7: BK_SOLDIER look-at flag +0x359 initialised to 0 (declines)");
    // SHADOW_ERRATA_E8=0 leaves E8 out (the lamps' original dark frame).
    if (e8_requested() && !cpu.has_hle(kParticle3DDraw))
        cpu.install_hle(
            kParticle3DDraw, [&stats](Cpu& c) { return particle3d_draw_entry(c, stats); },
            "errata E8: GUN Fortress plasma lamps held through the dark frame, colour scaled 4/5 (serves lamps only)");
    return true;
}

}  // namespace gekko::errata
