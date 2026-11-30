#pragma once

// The host side of land display and culling, modernized: everything a host renderer needs to draw MORE than the game's
// far plane allows, without changing one byte of guest state (distance-streaming-re 04 REWRITE SPEC (d), Far World
// ARCHITECTURE 2.4 / WE_NOTES).
//
// Rules this header is built on (each is checked by runtime/tests/landdisp_tests.cpp):
//   1. The guest camera's near / far / fog plane (+0x80 / +0x84 / +0x88), its frustum, the sector arrays and their heap,
//      the render stamps and the sphere caches are the game's. The host READS them: every function here takes a reader
//      that has no write operation (ReadOnly<Port>), so a write does not compile.
//   2. The render distance is a host value: render_far = max(guest far, feature far). It only ever feeds the host's
//      projection (reverse-Z) and the host band below.
//   3. The host band of a world pass = the sectors the host frustum (the guest's planes, with the far plane and the box
//      pushed out to render_far) keeps MINUS those the guest listed; plus the rpATOMICRENDER atomics tied to band sectors
//      that no listed sector carries and whose (host-computed) world sphere the host frustum keeps. With render_far <=
//      the guest far the band is empty, and the host walk with the guest frustum reproduces the guest's list exactly
//      (same traversal and leaf test as 0x804626A8) - the alignment proof.
//   4. Per pass, so per viewport: 2P runs every pass once per viewport with that viewport's camera frame (r2-04 3c).
//   5. Draw band geometry with the layer's own recipe (recipe_for(table flags)) inside the same frame step
//      (frame_step_of_layer), before the guest's draws of that pass so farther translucent content comes first.
//
// The guest planes are whatever the camera holds: RenderWare's own build (rwcore's proven port) on the legacy renderer,
// System::native_frustum_build (the displayed picture) on the native one. The band follows them either way.

#include "landdisp/culling.h"
#include "landdisp/guest_layout.h"
#include "landdisp/guest_port.h"
#include "landdisp/land_display.h"
#include "landdisp/land_material.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <unordered_set>
#include <vector>

namespace landdisp::host {

namespace L = layout;

/// A port seen read-only: only the reads exist.
template <class P>
class ReadOnly {
public:
    explicit ReadOnly(P& p) : p_(p) {}
    u8 r8(u32 a) { return p_.r8(a); }
    u16 r16(u32 a) { return p_.r16(a); }
    u32 r32(u32 a) { return p_.r32(a); }
    float rf(u32 a) { return p_.rf(a); }

private:
    P& p_;
};

/// The host render distance (rule 2). A feature far that is not a positive number leaves the guest's.
inline float render_far(float guest_far, float feature_far) {
    if (!(feature_far > 0.0f)) return guest_far;
    if (!(guest_far > 0.0f)) return feature_far;
    return std::max(guest_far, feature_far);
}

/// What the host reads of the guest camera for its own projection (no sync, no write).
struct GuestView {
    float near_clip = 0, far_clip = 0, fog_plane = 0;
    float window[2] = {0, 0}, offset[2] = {0, 0};
    u32 projection = 0;
    float ltm[16] = {};   // right, flags, up, pad, at, pad, pos, pad (the frame's LTM words as floats)
};

template <class R>
GuestView read_guest_view(R& r, u32 camera) {
    GuestView v;
    v.near_clip = r.rf(camera + L::camera::kNear);
    v.far_clip = r.rf(camera + L::camera::kFar);
    v.fog_plane = r.rf(camera + L::camera::kFogPlane);
    v.window[0] = r.rf(camera + L::camera::kViewWindow);
    v.window[1] = r.rf(camera + L::camera::kViewWindow + 4u);
    v.offset[0] = r.rf(camera + L::camera::kViewOffset);
    v.offset[1] = r.rf(camera + L::camera::kViewOffset + 4u);
    v.projection = r.r32(camera + L::camera::kProjection);
    const u32 frame = r.r32(camera + L::camera::kFrame);
    if (frame != 0)
        for (u32 i = 0; i < 16u; ++i) v.ltm[i] = r.rf(frame + L::frame::kLtm + 4u * i);
    return v;
}

/// A frustum in the guest's form (planes as the sector walk and the sphere test read them, the corners' box, the eye).
struct Frustum {
    float n[6][3]{}, d[6]{};
    u8 closest[6][3]{};
    float sup[3]{}, inf[3]{}, eye[3]{};
};

/// The guest camera's own frustum, read as the walk reads it (planes +0x94, box +0x10C / +0x118, eye = LTM position).
template <class R>
Frustum guest_frustum(R& r, u32 camera) {
    Frustum f;
    for (u32 i = 0; i < 6u; ++i) {
        const u32 pl = camera + L::camera::kPlanes + i * L::camera::kPlaneStride;
        for (u32 a = 0; a < 3u; ++a) {
            f.n[i][a] = r.rf(pl + 4u * a);
            f.closest[i][a] = r.r8(pl + 0x10u + a);
        }
        f.d[i] = r.rf(pl + 12u);
    }
    const u32 ltm = r.r32(camera + L::camera::kFrame) + L::frame::kLtm;
    for (u32 a = 0; a < 3u; ++a) {
        f.sup[a] = r.rf(camera + L::camera::kBBoxSup + 4u * a);
        f.inf[a] = r.rf(camera + L::camera::kBBoxInf + 4u * a);
        f.eye[a] = r.rf(ltm + 0x30u + 4u * a);
    }
    return f;
}

/// The host frustum for a render distance: the guest's side and near planes unchanged; the far corners moved along
/// their rays from the eye to render_far (scale render_far / guest far), the far plane through the farthest of them,
/// the box re-taken over the near corners and the moved far corners. render_far <= the guest far (or a camera whose far
/// is not positive) returns the guest frustum itself.
template <class R>
Frustum host_frustum(R& r, u32 camera, float render_distance) {
    Frustum f = guest_frustum(r, camera);
    const float guest_far = r.rf(camera + L::camera::kFar);
    if (!(render_distance > guest_far) || !(guest_far > 0.0f)) return f;
    const double k = static_cast<double>(render_distance) / static_cast<double>(guest_far);
    double lo[3], hi[3];
    for (u32 a = 0; a < 3u; ++a) lo[a] = hi[a] = f.eye[a];
    const auto take = [&](const double c[3]) {
        for (u32 a = 0; a < 3u; ++a) {
            lo[a] = std::min(lo[a], c[a]);
            hi[a] = std::max(hi[a], c[a]);
        }
    };
    double far_d = -INFINITY;
    for (u32 i = 0; i < 4u; ++i) {
        double nc[3], fc[3];
        for (u32 a = 0; a < 3u; ++a) {
            nc[a] = r.rf(camera + L::camera::kCorners + 12u * i + 4u * a);
            const double e = f.eye[a];
            fc[a] = e + (static_cast<double>(r.rf(camera + L::camera::kFarCorners + 12u * i + 4u * a)) - e) * k;
        }
        take(nc);
        take(fc);
        far_d = std::max(far_d, fc[0] * f.n[0][0] + fc[1] * f.n[0][1] + fc[2] * f.n[0][2]);
    }
    f.d[0] = static_cast<float>(far_d);
    for (u32 a = 0; a < 3u; ++a) {
        f.inf[a] = std::nextafter(static_cast<float>(lo[a]), -INFINITY);   // never narrower than the exact box
        f.sup[a] = std::nextafter(static_cast<float>(hi[a]), INFINITY);
    }
    return f;
}

/// The sector walk of 0x804626A8, read-only: the same traversal order and the same leaf test, over any frustum; calls
/// visit(sector) for every kept atomic sector in visiting order. No heap, no extension, no limit on depth.
template <class R, class Visit>
void walk(R& r, u32 world, const Frustum& f, Visit&& visit) {
    const bool back_to_front = r.r32(world + L::world::kRenderOrder) == 2u;
    std::vector<u32> pending;
    u32 s = r.r32(world + L::world::kRootSector);
    for (;;) {
        const s32 type = static_cast<s32>(r.r32(s + L::sector::kType));
        if (type < 0) {
            bool rejected = false;
            const u32 box = s + L::sector::kBBox;
            for (u32 i = 0; i < 6u && !rejected; ++i) {
                const float bx = r.rf(box + f.closest[i][0] * 12u + 0u), by = r.rf(box + f.closest[i][1] * 12u + 4u),
                            bz = r.rf(box + f.closest[i][2] * 12u + 8u);
                rejected = float_word(plane_dot(bx, by, bz, f.n[i][0], f.n[i][1], f.n[i][2]) - f.d[i]) > 0;
            }
            if (!rejected) visit(s);
            if (pending.empty()) return;
            s = pending.back();
            pending.pop_back();
            continue;
        }
        const u32 axis = static_cast<u32>(type) / 4u;
        if (axis > 2u) return;   // not a RenderWare plane type (the stream reader refuses them)
        const float a = f.inf[axis] - r.rf(s + L::sector::kLeftValue);
        const float b = r.rf(s + L::sector::kRightValue) - f.sup[axis];
        if (float_word(a) < 0 && float_word(b) < 0) {
            const bool gt = f.eye[axis] > r.rf(s + L::sector::kValue);
            if ((back_to_front && gt) || (!back_to_front && !gt)) {
                pending.push_back(r.r32(s + L::sector::kRight));
                s = r.r32(s + L::sector::kLeft);
            } else {
                pending.push_back(r.r32(s + L::sector::kLeft));
                s = r.r32(s + L::sector::kRight);
            }
        } else {
            s = float_word(a) < 0 ? r.r32(s + L::sector::kLeft) : r.r32(s + L::sector::kRight);
        }
    }
}

/// The sectors the guest walk listed for this camera (extension array, count) - read-only.
template <class R>
std::vector<u32> guest_listed(R& r, u32 camera) {
    const u32 ext = camera + r.r32(L::kCameraWorldExtOffset);
    const u32 array = r.r32(ext + L::camext::kSectors);
    const s32 count = static_cast<s32>(r.r32(ext + L::camext::kCount));
    std::vector<u32> out;
    for (s32 i = 0; i < count; ++i) out.push_back(r.r32(array + 4u * static_cast<u32>(i)));
    return out;
}

/// 0x80486718's verdict over a host frustum (0 outside, 1 boundary, 2 inside).
inline u32 test_sphere(const Frustum& f, const std::array<float, 4>& s) {
    u32 result = 2u;
    for (u32 i = 0; i < 6u; ++i) {
        const float dist = plane_dot(s[0], s[1], s[2], f.n[i][0], f.n[i][1], f.n[i][2]) - f.d[i];
        if (dist > s[3]) return 0u;
        if (dist > -s[3]) result = 1u;
    }
    return result;
}

/// An atomic's world sphere as 0x80457720 would return it now, computed without writing anything: the cached sphere
/// when neither the interpolator, the atomic's private bit nor the frame hierarchy is dirty; else the same arithmetic
/// on the local (or re-blended) sphere and the frame's LTM as stored (a hierarchy whose root still awaits its sync has
/// a stale LTM: the guest would sync it first - the host cannot without writing, so it uses the stored one).
template <class R>
std::array<float, 4> world_sphere(R& r, u32 atomic) {
    namespace A = L::atomic;
    std::array<float, 4> local{r.rf(atomic + A::kLocalSphere), r.rf(atomic + A::kLocalSphere + 4u),
                               r.rf(atomic + A::kLocalSphere + 8u), r.rf(atomic + A::kLocalSphere + 12u)};
    bool priv = (r.r8(atomic + A::kPrivate) & 1u) != 0;
    const u32 geometry = r.r32(atomic + A::kGeometry);
    if ((r.r32(atomic + A::kInterpFlags) & 2u) && geometry != 0) {
        const s32 start = static_cast<s16>(r.r16(atomic + A::kStartMorph));
        const s32 end = static_cast<s16>(r.r16(atomic + A::kEndMorph));
        const s32 targets = static_cast<s32>(r.r32(geometry + L::geometry::kNumMorphTargets));
        const u32 base = r.r32(geometry + L::geometry::kMorphTargets);
        const auto sphere_of = [&](s32 i) { return base + static_cast<u32>(i) * L::geometry::kMorphStride + 4u; };
        if (start != end && start < targets && end < targets) {
            const float t = r.rf(atomic + A::kRecipTime) * r.rf(atomic + A::kPosition);
            const u32 s0 = sphere_of(start), s1 = sphere_of(end);
            const float r0 = r.rf(s0 + 12u);
            local[3] = fmadds(t, r.rf(s1 + 12u) - r0, r0);
            for (u32 a = 0; a < 3u; ++a) local[a] = (r.rf(s1 + 4u * a) - r.rf(s0 + 4u * a)) * t + r.rf(s0 + 4u * a);
        } else {
            const u32 src = (start < targets && end < targets) ? sphere_of(start) : sphere_of(0);
            for (u32 w = 0; w < 4u; ++w) local[w] = r.rf(src + 4u * w);
        }
        priv = true;
    }
    const u32 frame = r.r32(atomic + A::kFrame);
    const u32 root = r.r32(frame + L::frame::kRoot);
    if ((r.r8(root + L::frame::kPrivate) & 3u) == 0 && !priv)
        return {r.rf(atomic + A::kWorldSphere), r.rf(atomic + A::kWorldSphere + 4u), r.rf(atomic + A::kWorldSphere + 8u),
                r.rf(atomic + A::kWorldSphere + 12u)};
    const u32 m = frame + L::frame::kLtm;
    std::array<float, 4> out{};
    for (u32 a = 0; a < 3u; ++a)
        out[a] = fmadds(local[2], r.rf(m + 0x20u + 4u * a),
                        fmadds(local[1], r.rf(m + 0x10u + 4u * a), fmadds(local[0], r.rf(m + 4u * a), r.rf(m + 0x30u + 4u * a))));
    if ((r.r32(m + 0xCu) & 3u) == 3u) {
        out[3] = local[3];
    } else {
        const auto len2 = [&](u32 row) {
            const float xx = r.rf(m + row) * r.rf(m + row);
            const float yy = r.rf(m + row + 4u) * r.rf(m + row + 4u);
            const float zz = r.rf(m + row + 8u) * r.rf(m + row + 8u);
            return zz + (xx + yy);
        };
        const float right = len2(0x00u), up = len2(0x10u), at = len2(0x20u);
        const float up_or_at = up >= at ? up : at;
        out[3] = local[3] * rw_sqrt(r, right >= up_or_at ? right : up_or_at);
    }
    return out;
}

/// What the host draws beyond the guest's culling for one world pass (rule 3).
struct Band {
    std::vector<u32> sectors;   // kept by the host frustum, not listed by the guest, in walk order
    std::vector<u32> atomics;   // tied to band sectors only, rpATOMICRENDER, sphere kept by the host frustum
};

/// The band of a world pass: `camera` is the pass's camera with the world attached and synced (after its BeginUpdate),
/// `render_distance` the host render far.
template <class R>
Band band(R& r, u32 world, u32 camera, float render_distance) {
    Band out;
    const float guest_far = r.rf(camera + L::camera::kFar);
    if (!(render_distance > guest_far)) return out;
    const Frustum f = host_frustum(r, camera, render_distance);
    const std::vector<u32> listed = guest_listed(r, camera);
    const std::unordered_set<u32> listed_set(listed.begin(), listed.end());
    walk(r, world, f, [&](u32 s) {
        if (!listed_set.count(s)) out.sectors.push_back(s);
    });
    if (out.sectors.empty()) return out;
    std::unordered_set<u32> guest_atomics;
    for (u32 s : listed) {
        const u32 head = s + L::sector::kAtomicTies;
        for (u32 t = r.r32(head); t != head; t = r.r32(t + L::tie::kNext)) guest_atomics.insert(r.r32(t + L::tie::kAtomic));
    }
    std::unordered_set<u32> seen;
    for (u32 s : out.sectors) {
        const u32 head = s + L::sector::kAtomicTies;
        for (u32 t = r.r32(head); t != head; t = r.r32(t + L::tie::kNext)) {
            const u32 atomic = r.r32(t + L::tie::kAtomic);
            if (guest_atomics.count(atomic) || !seen.insert(atomic).second) continue;
            if (!(r.r8(atomic + L::atomic::kFlags) & 4u)) continue;
            if (test_sphere(f, world_sphere(r, atomic)) != 0) out.atomics.push_back(atomic);
        }
    }
    return out;
}

/// The layer recipe of a land layer as the game's table holds it now (table +8), for the host's band draws.
template <class R>
LayerRecipe layer_recipe(R& r, u32 layer) {
    return recipe_for(r.r32(L::kLayerTable + layer * L::layer_record::kStride + L::layer_record::kFlags));
}

/// The env-map coefficient a host-loaded landscape material gets (0x80038148 / 0x800390A0's rule, scale 0.45).
inline float env_map_coefficient(float coefficient) { return env_map_clamp(0.45f * coefficient, 0.0f, 1.0f); }

/// The flip-book frame index for a host-loaded material: `clock` is the shared land clock (erratum E3's rule: the
/// oldest live set's clock; the cutscene clock when it is >= 0), keys as in the ADB.
inline s32 flipbook_frame(float clock, s32 period, const s32* starts, s32 count) {
    return flipbook_key(flipbook_local_time(clock, period), starts, count);
}

}  // namespace landdisp::host
