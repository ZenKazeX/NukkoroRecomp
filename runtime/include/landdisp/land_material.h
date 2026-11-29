#pragma once

// Landscape materials after load: the env-map scale and the texture flip-books ("ADB" texture-change sets) with their
// land clock (distance-streaming-re 04 section 4.9), native, on guest memory.
//
// Both write guest memory the game keeps (material coefficients, the sets' clocks and current frames, the materials'
// textures), so they are reproduced exactly; erratum E3 (per-block flip-book clocks, runtime/include/gekko/game_errata.h)
// stays where it is: a hook at 0x80038148's entry that makes every live set's clock the oldest one's, behind its switch.
// A host drawing landscape the game has not loaded uses the same rules on its own copies (host_band.h: env_map_scale,
// flipbook_frame) and never these functions.

#include "landdisp/culling.h"
#include "landdisp/guest_layout.h"
#include "landdisp/guest_port.h"

namespace landdisp {

/// The coefficient rule of 0x800390A0: scale x coefficient (fmuls), below 0 -> 0, above 1 -> 1; a NaN passes through
/// unchanged (fcmpo + bge / ble: an unordered compare takes both "keep" branches).
template <Mutation M = Mutation::None>
inline float env_map_clamp(float scaled, float zero, float one) {
    if constexpr (M == Mutation::EnvClampNaNToOne) {
        if (std::isnan(scaled)) return one;
    }
    float v = scaled;
    if (v < zero) v = zero;
    if (v > one) v = one;
    return v;
}

/// MaterialEnvMapScale 0x800390A0 (RpMaterial callback): for an env-map material (MatFX effects == 2) the env-map
/// coefficient becomes clamp(scale x coefficient, 0, 1). The MatFX accessors are guest calls (their native port is
/// the RenderWare work's, rewrite/rw-merged). Returns the material. PROVEN.
template <Mutation M = Mutation::None, class P>
u32 material_env_map_scale(P& p, u32 material) {
    if (p.call(L::fn::kMatFXGetEffects, {material}) != 2u || !p.ok()) return material;
    p.call(L::fn::kMatFXGetEnvCoefficient, {material});
    if (!p.ok()) return material;
    const float scaled = gk_mul(p.rf(L::kEnvMapScale), p.f1());
    p.call_f(L::fn::kMatFXSetEnvCoefficient, {material}, env_map_clamp<M>(scaled, p.rf(L::kFloatZero), p.rf(L::kFloatOne)));
    return material;
}

/// RpWorldForAllMaterials 0x804616BC: count read once (+0x14), the array re-read per entry (+0x10); stops when the
/// callback returns NULL. `callback` is a native callable (P&, material, data) -> u32. Returns the world.
template <class P, class F>
u32 world_for_all_materials(P& p, u32 world, F&& callback, u32 data) {
    const s32 count = static_cast<s32>(p.r32(world + L::world::kNumMaterials));
    for (s32 i = 0; i < count; ++i) {
        if (callback(p, p.r32(p.r32(world + L::world::kMaterials) + 4u * static_cast<u32>(i)), data) == 0 || !p.ok()) break;
    }
    return world;
}

/// LandEnvMapScale 0x80038148 (a land layer world has loaded, 0x80046438): the scale global = 0.45, then every material
/// of the world through 0x800390A0. PROVEN.
template <Mutation M = Mutation::None, class P>
void land_env_map_scale(P& p, u32 world) {
    p.wf(L::kEnvMapScale, p.rf(L::kEnvMapScaleValue));
    if (world == 0) return;
    world_for_all_materials(p, world, [](P& q, u32 m, u32) { return material_env_map_scale<M>(q, m); }, 0u);
}

/// ClumpEnvMapScale 0x80038184 (model, gadget and event loaders): the scale global = 0.45, then RpClumpForAllAtomics
/// (guest) with the atomic callback 0x80039058. PROVEN (call sequence).
template <class P>
void clump_env_map_scale(P& p, u32 clump) {
    p.wf(L::kEnvMapScale, p.rf(L::kEnvMapScaleValue));
    if (clump != 0) p.call(L::fn::kRpClumpForAllAtomics, {clump, L::fn::kAtomicEnvMapScale, 0u});
}

/// AtomicEnvMapScale 0x80039058: the atomic's geometry, when it has one, through RpGeometryForAllMaterials (guest) with
/// 0x800390A0. Returns the atomic. PROVEN (call sequence).
template <class P>
u32 atomic_env_map_scale(P& p, u32 atomic) {
    const u32 geometry = p.r32(atomic + L::atomic::kGeometry);
    if (geometry != 0) p.call(L::fn::kRpGeometryForAllMaterials, {geometry, L::fn::kMaterialEnvMapScale, 0u});
    return atomic;
}

// ---- texture-change sets (TTextureChange, 0x2C8 bytes, vtable 0x8051E78C) ---------------------------------------------------

/// The flip-book time rule of 0x8004F0FC: t - period x (int)(t / period), with the original's operations (fdivs, fctiwz,
/// mullw wrapping, conversions through the 0x43300000 magic, fsubs).
template <Mutation M = Mutation::None>
inline float flipbook_local_time(float t, s32 period) {
    const float period_f = int_to_float(period);
    if constexpr (M == Mutation::FrameAtFmod) return std::fmod(t, period_f);
    const s32 whole = fctiwz(t / period_f);
    return t - int_to_float(static_cast<s32>(static_cast<u32>(period) * static_cast<u32>(whole)));
}

/// The key index for a local time: (number of leading keys whose start <= t) - 1, i.e. -1 when the first key starts
/// later or there are none (0x8004F18C..0x8004F1B8). Host form over an array of key starts.
inline s32 flipbook_key(float local, const s32* starts, s32 count) {
    s32 k = 0;
    for (; k < count; ++k) {
        if (local < int_to_float(starts[k])) break;
    }
    return k - 1;
}

/// TTextureChange::FrameAt 0x8004F0FC(set, entry): the time is the cutscene clock 0x805E4A60 when it is >= 0, else the
/// set's own clock (+0x34); then the ADB's period and keys (read as the loop reaches them). PROVEN.
template <Mutation M = Mutation::None, class P>
s32 texture_change_frame_at(P& p, u32 set, u32 entry) {
    const u32 adb = p.r32(entry + L::texchange::kEntryAdb);
    const float global = p.rf(L::kCutsceneTextureClock);
    const float t = global >= p.rf(L::kTextureClockZero) ? global : p.rf(set + L::texchange::kClock);
    const float local = flipbook_local_time<M>(t, static_cast<s32>(p.r32(adb + L::texchange::kAdbPeriod)));
    const s32 count = static_cast<s32>(p.r32(adb + L::texchange::kAdbKeyCount));
    s32 k = 0;
    for (; k < count; ++k) {
        if (local < int_to_float(static_cast<s32>(p.r32(adb + L::texchange::kAdbKeys + 8u * static_cast<u32>(k))))) break;
    }
    return k - 1;
}

/// TTextureChange::ApplyEntry 0x8004F1C4(set, i): when the frame is >= 0 and differs from the entry's current one,
/// RpMaterialSetTexture(material, frames[frame]) (guest call) and the current frame stored. PROVEN.
template <Mutation M = Mutation::None, class P>
void texture_change_apply(P& p, u32 set, s32 index) {
    const u32 entry = set + L::texchange::kEntries + static_cast<u32>(index) * L::texchange::kEntryStride;
    const s32 frame = texture_change_frame_at<M>(p, set, entry);
    if (frame < 0 || frame == static_cast<s32>(p.r32(entry + L::texchange::kEntryCurrent))) return;
    p.call(L::fn::kRpMaterialSetTexture, {p.r32(entry + L::texchange::kEntryMaterial),
                                          p.r32(p.r32(entry + L::texchange::kEntryFrames) + 4u * static_cast<u32>(frame))});
    if (!p.ok()) return;
    p.w32(entry + L::texchange::kEntryCurrent, static_cast<u32>(frame));
}

/// TTextureChange::Exec 0x8004F3C4(set, dt): clock = 60 x dt + clock (fmadds), then every entry (count re-read per
/// step). `dt` is the f1 the task walk passes (a single value). PROVEN.
template <Mutation M = Mutation::None, class P>
void texture_change_exec(P& p, u32 set, float dt) {
    p.wf(set + L::texchange::kClock, fmadds(p.rf(L::kTextureClockRate), dt, p.rf(set + L::texchange::kClock)));
    for (s32 i = 0; i < static_cast<s32>(p.r32(set + L::texchange::kCount)); ++i) {
        texture_change_apply<M>(p, set, i);
        if (!p.ok()) return;
    }
}

}  // namespace landdisp
