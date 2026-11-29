#pragma once

// The seam between the native land display / culling code and the game it runs in.
//
// Every native function of this piece is a template over a PORT: the guest memory it reads and writes (big-endian,
// guest addresses) and the guest functions it calls (the seams to other pieces, RenderWare functions owned elsewhere,
// and indirect callbacks the game installed). Two ports exist:
//
//   - CpuPort (landdisp/cpu_port.h): the running game. Memory through Cpu::mem_*, calls through gekko::guest_call (the
//     recompiled table in production, the nested interpreter in the reference build).
//   - the oracle's port (runtime/tests/landdisp_tests.cpp): a second copy of the game in the reference interpreter, so
//     the native function and the ORIGINAL instructions run on identical memory and their effects are compared bit for
//     bit, guest call by guest call.
//
// A port provides:
//   u8  r8(u32)  u16 r16(u32)  u32 r32(u32)  float rf(u32)      reads
//   void w8(u32, u8) w16(u32, u16) w32(u32, u32) wf(u32, float)   writes
//   u32 call(u32 fn, std::initializer_list<u32> args)          a guest call (r3.. = args), returns r3
//   u32 call_f(u32 fn, std::initializer_list<u32> args, float f1)  the same with f1 set
//   float f1()                                                 f1 after the last call (a float result)
//   u32 temp(u32 bytes)                                        guest scratch that survives guest calls
//   bool ok()                                                  false once a guest call failed (the run is stopping);
//                                                              the native functions then return at once
//
// Arithmetic helpers below reproduce the Gekko's single-precision operations the originals use (rwcore/README.md
// "Floating point": fmadds / fmsubs / fnmsubs round once, the plain ones are single operations; no contraction).

#include "gekko/types.h"

#include <bit>
#include <cmath>
#include <cstdint>
#include <initializer_list>

namespace landdisp {
using gekko::s16;
using gekko::s32;
using gekko::u16;
using gekko::u32;
using gekko::u8;

/// The Gekko's default NaN: an operation whose inputs are not NaN but whose result is (0 / 0, inf - inf, inf x 0)
/// gives 0x7FC00000 on the Gekko and 0xFFC00000 on x86. A NaN INPUT propagates alike on both (the first NaN operand,
/// quieted). gk() applies the Gekko's rule to a result whose inputs were all numbers.
inline float gekko_default_nan(float r) { return std::isnan(r) ? std::bit_cast<float>(0x7FC00000u) : r; }
inline float gk_sub(float a, float b) { const float r = a - b; return std::isnan(a) || std::isnan(b) ? r : gekko_default_nan(r); }
inline float gk_add(float a, float b) { const float r = a + b; return std::isnan(a) || std::isnan(b) ? r : gekko_default_nan(r); }
inline float gk_mul(float a, float b) { const float r = a * b; return std::isnan(a) || std::isnan(b) ? r : gekko_default_nan(r); }
inline float gk_div(float a, float b) { const float r = a / b; return std::isnan(a) || std::isnan(b) ? r : gekko_default_nan(r); }

/// fmadds a * c + b, one rounding.
inline float fmadds(float a, float c, float b) { return std::fmaf(a, c, b); }
/// fnmsubs -(a * c - b), one rounding; the negation keeps the zero sign the Gekko gives (-(+0) = -0).
inline float fnmsubs(float a, float c, float b) {
    // PowerPC: the negation does not touch NaNs: a NaN operand propagates as is (frA, frB, frC priority, quieted),
    // a generated NaN is the positive default
    for (const float v : {a, b, c})
        if (std::isnan(v)) return std::bit_cast<float>(std::bit_cast<u32>(v) | 0x00400000u);
    const float r = std::fmaf(a, c, -b);
    return std::isnan(r) ? std::bit_cast<float>(0x7FC00000u) : -r;
}
/// RenderWare's plane dot as the originals form it: z * n.z + (x * n.x + y * n.y), fused (0x80486718, 0x804626A8).
inline float plane_dot(float x, float y, float z, float nx, float ny, float nz) {
    return fmadds(z, nz, fmadds(x, nx, y * ny));
}
/// The float's bits read as a signed word (the originals' stfs / lwz sign tests).
inline s32 float_word(float v) { return static_cast<s32>(std::bit_cast<u32>(v)); }
/// fctiwz: round toward zero to a signed word; NaN and below range give 0x80000000, above range 0x7FFFFFFF.
inline s32 fctiwz(double v) {
    if (std::isnan(v)) return INT32_MIN;
    if (v >= 2147483648.0) return INT32_MAX;
    if (v <= -2147483649.0) return INT32_MIN;
    return static_cast<s32>(std::trunc(v));
}
/// The originals' int -> float conversion (the 0x43300000 magic double minus 0x4330000080000000, then fsubs: the
/// exact integer rounded once to single).
inline float int_to_float(s32 v) { return static_cast<float>(static_cast<double>(v)); }

/// Negative controls (runtime/tests/landdisp_tests.cpp): every native function takes a Mutation; production code always
/// instantiates Mutation::None, so the checks fold away. The oracle instantiates each mutation and requires that it is
/// detected (each one is a plausible wrong reading of the original).
enum class Mutation : int {
    None = 0,
    TestSphereOutsideInclusive,   // 0x80486718: d >= r rejects (original: d > r)
    TestSphereUnfused,            // 0x80486718: dot product rounded per operation
    WalkFloatCompare,             // 0x804626A8: reject on d > 0.0f (original: the bits as int32 > 0)
    WalkGrowBy49,                 // 0x804626A8: sector array grows by 49
    WalkOrderInverted,            // 0x804626A8: front-to-back / back-to-front swapped
    SphereBlendUnfused,           // 0x80457720: the morph radius blend rounded per operation (original: fmadds)
    SphereIgnoreOrthonormal,      // 0x80457720: radius scaled even when the LTM type is orthonormal
    LoopStampVisibleOnly,         // 0x804603E0: only accepted atomics are stamped
    BeginNoRenderFrame,           // 0x80461B6C: renderFrame not incremented
    RecipeZOrderSwapped,          // 0x80046D80: punch layer sets Z test before Z write
    LayerMaskModeZero,            // 0x800471BC: block-in-mask queried with mode 0 (either buffer)
    EnvClampNaNToOne,             // 0x800390A0: NaN clamps to 1
    FrameAtFmod,                  // 0x8004F0FC: t mod period by fmod (exact) instead of t - period x trunc(t / period)
    SetterZShiftSign,             // 0x8048665C: fnmsubs as fma(-a, c, b) (zero sign)
    RemoveKeepsCount,             // 0x804631D4: the sector count is not cleared
    Count
};

}  // namespace landdisp
