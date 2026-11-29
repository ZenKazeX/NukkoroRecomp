#pragma once

// RenderWare 3.7's world culling as the game runs it, native, on guest memory (distance-streaming-re 04 section 4.5).
//
// One world pass is: RpWorldAddCamera, RwCameraBeginUpdate (the world plugin's begin hook: curWorld, renderFrame++,
// then the original begin, which syncs dirty frames - the camera's sync hook rebuilds the frustum and walks the BSP),
// the layer's render states, RpWorldRender (every listed sector: its static geometry, then each tied atomic once per
// pass if its world bounding sphere passes the frustum), RwCameraEndUpdate, RpWorldRemoveCamera.
//
// Everything here writes guest memory exactly as the originals do - the sector array's heap allocations, the render
// stamps, the sphere caches, renderFrame - because that memory is gameplay-visible (heap layout, collision shares the
// sphere cache; REWRITE SPEC (a) 2-3). Each function is proven against the original instructions by
// runtime/tests/landdisp_tests.cpp; the per-function notes say what the proof covers.
//
// The camera's frustum itself (planes, corners, box: CameraSync 0x804862DC -> 0x80485318 / 0x80485AFC / 0x804844EC) is
// not rebuilt here: rwcore/src/camera.cpp is its proven native port (native layout), and in the running game the
// owner of 0x80485318 is System::native_frustum_build (the displayed picture). These functions consume whatever planes
// the camera holds.

#include "landdisp/guest_layout.h"
#include "landdisp/guest_port.h"

#include <vector>

namespace landdisp {

namespace L = layout;

template <class P>
u32 rw_globals(P& p) {
    return p.r32(L::kRwEngineInstance);
}

template <class P>
u32 camera_ext(P& p, u32 camera) {
    return camera + p.r32(L::kCameraWorldExtOffset);
}

/// RwFrameGetLTM 0x804882E8: syncs the hierarchy when its root is dirty (guest call 0x8048C628 with the root), then
/// returns frame + 0x50.
template <class P>
u32 frame_get_ltm(P& p, u32 frame) {
    const u32 root = p.r32(frame + L::frame::kRoot);
    if (p.r8(root + L::frame::kPrivate) & 1u) p.call(L::fn::kFrameSyncHierarchyLTM, {root});
    return frame + L::frame::kLtm;
}

/// RwFrameUpdateObjects 0x8048827C: links the hierarchy's root into the dirty-frame list (unless already dirty) and marks
/// root and frame dirty. Loads and stores in the original's order (each pointer re-read where it re-reads it).
template <class P>
u32 frame_update_objects(P& p, u32 frame) {
    const u32 root = p.r32(frame + L::frame::kRoot);
    const u8 priv = p.r8(root + 3u);
    if ((priv & 3u) == 0) {
        p.w32(root + 8u, p.r32(rw_globals(p) + L::globals::kDirtyFrameList));
        p.w32(p.r32(frame + L::frame::kRoot) + 0xCu, rw_globals(p) + L::globals::kDirtyFrameList);
        {
            const u32 r = p.r32(frame + L::frame::kRoot);
            p.w32(p.r32(rw_globals(p) + L::globals::kDirtyFrameList) + 4u, r + 8u);
        }
        {
            const u32 r = p.r32(frame + L::frame::kRoot);
            p.w32(rw_globals(p) + L::globals::kDirtyFrameList, r + 8u);
        }
    }
    p.w8(p.r32(frame + L::frame::kRoot) + 3u, static_cast<u8>(priv | 3u));
    p.w8(frame + 3u, static_cast<u8>(p.r8(frame + 3u) | 0xCu));
    return frame;
}

/// RwCameraFrustumTestSphere 0x80486718: 0 outside, 1 boundary, 2 inside, over the camera's six planes in order.
/// Plane distance z*nz + (x*nx + y*ny) fused, minus d; outside when it exceeds the radius, boundary when it exceeds
/// -radius. NaN compares are false (the sphere is kept). PROVEN: every result, random and special values.
template <Mutation M = Mutation::None, class P>
u32 frustum_test_sphere(P& p, u32 camera, u32 sphere) {
    const float x = p.rf(sphere + 0u), y = p.rf(sphere + 4u), z = p.rf(sphere + 8u), r = p.rf(sphere + 12u);
    const float minus_r = -r;
    u32 result = 2u;
    for (u32 i = 0; i < 6u; ++i) {
        const u32 plane = camera + L::camera::kPlanes + i * L::camera::kPlaneStride;
        const float nx = p.rf(plane + 0u), ny = p.rf(plane + 4u), nz = p.rf(plane + 8u), d = p.rf(plane + 12u);
        float dist;
        if constexpr (M == Mutation::TestSphereUnfused) {
            dist = z * nz + (x * nx + y * ny) - d;
        } else {
            dist = plane_dot(x, y, z, nx, ny, nz) - d;
        }
        if constexpr (M == Mutation::TestSphereOutsideInclusive) {
            if (dist >= r) return 0u;
        } else {
            if (dist > r) return 0u;
        }
        if (dist > minus_r) result = 1u;
    }
    return result;
}

/// The guest frustum as the sector walk reads it (copied at the walk's start, as 0x804626A8 copies it to its stack).
struct WalkFrustum {
    float sup[3], inf[3], eye[3];
};

/// WorldSyncCamera 0x804626A8: walks the camera's world's BSP (root of the camera extension's world) against the
/// frustum box and the six planes and fills the extension's sector array in visiting order.
///
/// - Plane sector (type = axis byte offset 0/4/8): a = inf[axis] - leftValue, b = rightValue - sup[axis]; both sign
///   bits set: both children, the one on the camera's side first (front to back), reversed when the world's render
///   order is 2; only a: left; else right.
/// - Atomic sector: rejected when any plane's distance of the box corner its closest bytes select has its bits > 0 as a
///   signed word (+0 / -0 / negatives keep; +inf and positive NaN reject). Kept sectors are appended; when the count
///   reaches the capacity the array grows by 50 entries: RwRealloc (RwGlobals +0x110) or, with no array yet, RwMalloc
///   (+0x108), hint 0x1030507; failure raises E_RW_NOMEM (0x80000013, size) and ends the walk with the count so far.
/// - The count is stored at the end; the array pointer and capacity as they change.
///
/// Native contract: the original's traversal stack has 76 entries and no overflow check (a BSP deeper than 75 pending
/// branches overwrites its saved registers); this one grows. Plane-sector types other than 0/4/8 read the original's
/// stack garbage; the domain here is the RW stream's (0/4/8, which RpWorldStreamRead enforces in rwcore).
/// PROVEN: array contents, count, capacity, every malloc / realloc (size, hint, order) and error, random BSPs, both
/// orders, existing / empty / full arrays, failing allocations, NaN / +-0 / inf plane distances.
template <Mutation M = Mutation::None, class P>
u32 world_sync_camera(P& p, u32 world, u32 camera) {
    const u32 ext = camera_ext(p, camera);
    const u32 ltm = frame_get_ltm(p, p.r32(camera + L::camera::kFrame));
    if (!p.ok()) return 0;
    bool back_to_front = p.r32(world + L::world::kRenderOrder) == 2u;
    if constexpr (M == Mutation::WalkOrderInverted) back_to_front = !back_to_front;
    WalkFrustum f{};
    for (u32 a = 0; a < 3u; ++a) {
        f.eye[a] = p.rf(ltm + 0x30u + 4u * a);
        f.inf[a] = p.rf(camera + L::camera::kBBoxInf + 4u * a);
        f.sup[a] = p.rf(camera + L::camera::kBBoxSup + 4u * a);
    }
    u32 s = p.r32(p.r32(ext + L::camext::kWorld) + L::world::kRootSector);

    std::vector<u32> stack(1, 0u);   // [0] is the original's sentinel slot (popped with index 0 ends the walk)
    s32 top = 0;
    s32 count = 0;
    u32 offset = 0;   // byte offset of the next entry
    const u32 planes = camera + L::camera::kPlanes;
    for (;;) {
        const s32 type = static_cast<s32>(p.r32(s + L::sector::kType));
        bool pop = false;
        if (type < 0) {
            bool rejected = false;
            const u32 box = s + L::sector::kBBox;
            for (u32 i = 0; i < 6u && !rejected; ++i) {
                const u32 pl = planes + i * L::camera::kPlaneStride;
                const u32 cx = p.r8(pl + 0x10u), cy = p.r8(pl + 0x11u), cz = p.r8(pl + 0x12u);
                const float bx = p.rf(box + cx * 12u + 0u), by = p.rf(box + cy * 12u + 4u), bz = p.rf(box + cz * 12u + 8u);
                const float d = plane_dot(bx, by, bz, p.rf(pl + 0u), p.rf(pl + 4u), p.rf(pl + 8u)) - p.rf(pl + 12u);
                if constexpr (M == Mutation::WalkFloatCompare) {
                    rejected = d > 0.0f;
                } else {
                    rejected = float_word(d) > 0;
                }
            }
            if (!rejected) {
                bool room = count < static_cast<s32>(p.r32(ext + L::camext::kCapacity));
                if (!room) {
                    const u32 capacity = p.r32(ext + L::camext::kCapacity);
                    const u32 step = M == Mutation::WalkGrowBy49 ? 49u : L::camext::kGrowStep;
                    const u32 bytes = (capacity + step) * 4u;
                    const u32 array = p.r32(ext + L::camext::kSectors);
                    const u32 g = rw_globals(p);
                    const u32 fresh = array != 0 ? p.call(p.r32(g + L::globals::kRealloc), {array, bytes, L::camext::kAllocHint})
                                                 : p.call(p.r32(g + L::globals::kMalloc), {bytes, L::camext::kAllocHint});
                    if (!p.ok()) return 0;
                    if (fresh != 0) {
                        p.w32(ext + L::camext::kSectors, fresh);
                        p.w32(ext + L::camext::kCapacity, p.r32(ext + L::camext::kCapacity) + step);
                        room = true;
                    } else {
                        const u32 error = p.temp(8u);
                        p.w32(error + 0u, 2u);
                        const u32 code = p.call(L::fn::kRwError, {0x80000013u, bytes});
                        if (!p.ok()) return 0;
                        p.w32(error + 4u, code);
                        p.call(L::fn::kRwErrorSet, {error});
                        if (!p.ok()) return 0;
                    }
                }
                if (!room) {
                    p.w32(ext + L::camext::kCount, static_cast<u32>(count));
                    return world;
                }
                p.w32(p.r32(ext + L::camext::kSectors) + offset, s);
                ++count;
                offset += 4u;
            }
            pop = true;
        } else {
            const u32 axis = static_cast<u32>(type) / 4u;   // byte offset 0 / 4 / 8
            const float a = f.inf[axis] - p.rf(s + L::sector::kLeftValue);
            const float b = p.rf(s + L::sector::kRightValue) - f.sup[axis];
            if (float_word(a) < 0) {
                if (float_word(b) < 0) {
                    const bool gt = f.eye[axis] > p.rf(s + L::sector::kValue);
                    const bool right_first_pushed = (back_to_front && gt) || (!back_to_front && !gt);
                    ++top;
                    if (static_cast<std::size_t>(top) >= stack.size()) stack.resize(stack.size() + 64u);
                    if (right_first_pushed) {
                        stack[top] = p.r32(s + L::sector::kRight);
                        s = p.r32(s + L::sector::kLeft);
                    } else {
                        stack[top] = p.r32(s + L::sector::kLeft);
                        s = p.r32(s + L::sector::kRight);
                    }
                } else {
                    s = p.r32(s + L::sector::kLeft);
                }
            } else {
                s = p.r32(s + L::sector::kRight);
            }
        }
        if (pop) {
            s = stack[top];
            --top;
        }
        if (top < 0) break;
    }
    p.w32(ext + L::camext::kCount, static_cast<u32>(count));
    return world;
}

/// RwSqrt's table lookup 0x80483390 (_rwSqrt): the table pointer from the vector module's globals.
template <class P>
float rw_sqrt(P& p, float x) {
    u32 u = std::bit_cast<u32>(x);
    if (u == 0) return x;
    u += 0x800u;
    const u32 table = p.r32(rw_globals(p) + p.r32(L::kVectorModuleOffset));
    const u32 exponent = (u >> 1) & 0x3FC00000u;
    return std::bit_cast<float>(exponent + p.r32(table + ((u >> 10) & 0x3FFCu)));
}

/// RpAtomicGetWorldBoundingSphere 0x80457720: returns atomic + 0x2C, refreshing the cache on the way.
/// - Interpolator sphere dirty (flags +0x4C bit 2) with a geometry: local sphere from the morph targets - blended
///   (end - start) * (recipTime * position) + start (centre: plain multiply then add; radius fused) when start != end
///   and both are below the target count, start's when both are valid (start == end), else target 0's; then the bit
///   is cleared and the atomic's private world-bound bit set.
/// - Frame hierarchy dirty (root private & 3) or private bit 0: world centre = LTM x local centre (RwV3dTransformPoint,
///   fused), radius = local radius when the LTM type & 3 == 3, else local radius x _rwSqrt(largest squared axis length);
///   private bit 0 cleared.
/// The frame is not checked for NULL (the original dereferences it). PROVEN: every byte of the atomic, random morph
/// states, LTMs (orthonormal and scaled), dirty / clean frames.
template <Mutation M = Mutation::None, class P>
u32 atomic_world_sphere(P& p, u32 atomic) {
    namespace A = L::atomic;
    const u32 frame = p.r32(atomic + A::kFrame);
    const u32 geometry = p.r32(atomic + A::kGeometry);
    if ((p.r32(atomic + A::kInterpFlags) & 2u) && geometry != 0) {
        const s32 start = static_cast<s16>(p.r16(atomic + A::kStartMorph));
        const s32 end = static_cast<s16>(p.r16(atomic + A::kEndMorph));
        const s32 targets = static_cast<s32>(p.r32(geometry + L::geometry::kNumMorphTargets));
        const u32 base = p.r32(geometry + L::geometry::kMorphTargets);
        const auto sphere_of = [&](s32 i) { return base + static_cast<u32>(i) * L::geometry::kMorphStride + 4u; };
        if (start != end && start < targets && end < targets) {
            const float t = p.rf(atomic + A::kRecipTime) * p.rf(atomic + A::kPosition);
            const u32 s0 = sphere_of(start), s1 = sphere_of(end);
            const float r0 = p.rf(s0 + 12u);
            if constexpr (M == Mutation::SphereBlendUnfused)
                p.wf(atomic + A::kLocalSphere + 12u, t * (p.rf(s1 + 12u) - r0) + r0);
            else
                p.wf(atomic + A::kLocalSphere + 12u, fmadds(t, p.rf(s1 + 12u) - r0, r0));
            for (u32 a = 0; a < 3u; ++a) p.wf(atomic + A::kLocalSphere + 4u * a, p.rf(s1 + 4u * a) - p.rf(s0 + 4u * a));
            for (u32 a = 0; a < 3u; ++a) p.wf(atomic + A::kLocalSphere + 4u * a, p.rf(atomic + A::kLocalSphere + 4u * a) * t);
            for (u32 a = 0; a < 3u; ++a)
                p.wf(atomic + A::kLocalSphere + 4u * a, p.rf(atomic + A::kLocalSphere + 4u * a) + p.rf(s0 + 4u * a));
        } else {
            const u32 src = (start < targets && end < targets) ? sphere_of(start) : sphere_of(0);
            for (u32 w = 0; w < 4u; ++w) p.w32(atomic + A::kLocalSphere + 4u * w, p.r32(src + 4u * w));
        }
        p.w32(atomic + A::kInterpFlags, p.r32(atomic + A::kInterpFlags) & ~2u);
        p.w8(atomic + A::kPrivate, static_cast<u8>(p.r8(atomic + A::kPrivate) | 1u));
    }
    const u32 root = p.r32(frame + L::frame::kRoot);
    if ((p.r8(root + L::frame::kPrivate) & 3u) != 0 || (p.r8(atomic + A::kPrivate) & 1u)) {
        const u32 m = frame_get_ltm(p, frame);
        if (!p.ok()) return 0;
        const float lx = p.rf(atomic + A::kLocalSphere + 0u), ly = p.rf(atomic + A::kLocalSphere + 4u),
                    lz = p.rf(atomic + A::kLocalSphere + 8u);
        for (u32 a = 0; a < 3u; ++a) {
            const float v = fmadds(lz, p.rf(m + 0x20u + 4u * a),
                                   fmadds(ly, p.rf(m + 0x10u + 4u * a), fmadds(lx, p.rf(m + 4u * a), p.rf(m + 0x30u + 4u * a))));
            p.wf(atomic + A::kWorldSphere + 4u * a, v);
        }
        const bool orthonormal = (p.r32(m + 0xCu) & 3u) == 3u && M != Mutation::SphereIgnoreOrthonormal;
        if (orthonormal) {
            p.wf(atomic + A::kWorldSphere + 12u, p.rf(atomic + A::kLocalSphere + 12u));
        } else {
            const auto len2 = [&](u32 row) {
                const float xx = p.rf(m + row) * p.rf(m + row);
                const float yy = p.rf(m + row + 4u) * p.rf(m + row + 4u);
                const float zz = p.rf(m + row + 8u) * p.rf(m + row + 8u);
                return zz + (xx + yy);
            };
            const float right = len2(0x00u), up = len2(0x10u), at = len2(0x20u);
            const float up_or_at = up >= at ? up : at;
            const float largest = right >= up_or_at ? right : up_or_at;
            p.wf(atomic + A::kWorldSphere + 12u, p.rf(atomic + A::kLocalSphere + 12u) * rw_sqrt(p, largest));
        }
        p.w8(atomic + A::kPrivate, static_cast<u8>(p.r8(atomic + A::kPrivate) & 0xFEu));
    }
    return atomic + A::kWorldSphere;
}

/// RpWorldSectorRender 0x80460318: curWorld->sectorRenderCallBack(sector, curWorld) - the sector's static geometry
/// (GameCube default 0x80460B60, the renderer's in the port). Returns the callback's result.
template <class P>
u32 sector_render(P& p, u32 sector) {
    const u32 world = p.r32(rw_globals(p) + L::globals::kCurWorld);
    return p.call(p.r32(world + L::world::kSectorRenderCallBack), {sector, world});
}

/// How a native sector loop asks for the sphere test: by default natively (frustum_test_sphere, proven); a port may
/// route it through the guest entry instead (so that an installed owner of 0x80486718 - System's native visibility -
/// still decides).
struct NativeSphereTest {
    template <Mutation M, class P>
    u32 operator()(P& p, u32 camera, u32 sphere) const {
        return frustum_test_sphere<M>(p, camera, sphere);
    }
};

/// The world-sector render callback 0x804603E0 (RpWorldRender's per-sector step): the sector's geometry, then - unless
/// that returned NULL - every atomic tied to it (ties at +0x38, in list order) with rpATOMICRENDER set and a stamp
/// (+0x60) different from renderFrame: world sphere (0x80457720), frustum test against curCamera, its render callback
/// (+0x48) when not outside, and the stamp set to renderFrame whether drawn or not. Always returns the sector.
/// PROVEN: stamps, sphere caches, callback order and arguments, renderFrame wrap.
template <Mutation M = Mutation::None, class P, class Test = NativeSphereTest>
u32 sector_render_atomics(P& p, u32 sector, Test test = {}) {
    if (sector_render(p, sector) == 0 || !p.ok()) return sector;
    const u32 head = sector + L::sector::kAtomicTies;
    for (u32 t = p.r32(head); t != head; t = p.r32(t + L::tie::kNext)) {
        const u32 atomic = p.r32(t + L::tie::kAtomic);
        if (!(p.r8(atomic + L::atomic::kFlags) & 4u)) continue;
        if (p.r16(atomic + L::atomic::kRenderStamp) == p.r16(rw_globals(p) + L::globals::kRenderFrame)) continue;
        const u32 sphere = atomic_world_sphere<M>(p, atomic);
        if (!p.ok()) return sector;
        // A port of the running game routes the test through the installed owner of 0x80486718 (System's native
        // visibility: the displayed frustum, ElecCoreWall's logic aspect, W-E's forwarding of rejections), with the
        // registers that owner reads (lr = the sector loop's return 0x80460454, r31 = the atomic).
        u32 verdict;
        if constexpr (requires { p.test_sphere(0u, 0u, 0u); })
            verdict = p.test_sphere(p.r32(rw_globals(p) + L::globals::kCurCamera), sphere, atomic);
        else
            verdict = test.template operator()<M>(p, p.r32(rw_globals(p) + L::globals::kCurCamera), sphere);
        if (!p.ok()) return sector;
        if (verdict != 0) {
            p.call(p.r32(atomic + L::atomic::kRenderCallBack), {atomic});
            if (!p.ok()) return sector;
        }
        if (M != Mutation::LoopStampVisibleOnly || verdict != 0)
            p.w16(atomic + L::atomic::kRenderStamp, p.r16(rw_globals(p) + L::globals::kRenderFrame));
    }
    return sector;
}

/// RwCameraForAllSectorsInFrustum 0x80463538: the extension's array and count read once; callback(sector, data) in
/// array order until one returns NULL. Returns the camera. `callback` is a native callable (P&, sector, data) -> u32.
template <class P, class F>
u32 for_all_sectors_in_frustum(P& p, u32 camera, F&& callback, u32 data) {
    const u32 ext = camera_ext(p, camera);
    u32 entry = p.r32(ext + L::camext::kSectors);
    for (s32 n = static_cast<s32>(p.r32(ext + L::camext::kCount)); n != 0; --n, entry += 4u) {
        if (callback(p, p.r32(entry), data) == 0 || !p.ok()) break;
    }
    return camera;
}

/// The same with a guest callback address: 0x804603E0 runs natively, anything else as a guest call.
template <Mutation M = Mutation::None, class P>
u32 for_all_sectors_in_frustum_guest(P& p, u32 camera, u32 callback, u32 data) {
    if (callback == L::fn::kSectorRenderAtomics)
        return for_all_sectors_in_frustum(p, camera, [](P& q, u32 s, u32) { return sector_render_atomics<M>(q, s); }, data);
    return for_all_sectors_in_frustum(p, camera, [callback](P& q, u32 s, u32 d) { return q.call(callback, {s, d}); }, data);
}

/// RpWorldRender 0x80460FAC: every sector the current camera listed, through 0x804603E0. Returns the world.
template <Mutation M = Mutation::None, class P>
u32 world_render(P& p, u32 world) {
    for_all_sectors_in_frustum(p, p.r32(rw_globals(p) + L::globals::kCurCamera),
                               [](P& q, u32 s, u32) { return sector_render_atomics<M>(q, s); }, world);
    return world;
}

/// RpWorldAddCamera 0x80463180: marks the camera's frame for an update (so the next begin re-syncs the frustum) and
/// attaches the world to the camera's extension. Returns the world.
template <class P>
u32 world_add_camera(P& p, u32 world, u32 camera) {
    const u32 frame = p.r32(camera + L::camera::kFrame);
    const u32 ext = camera_ext(p, camera);
    if (frame != 0) frame_update_objects(p, frame);
    p.w32(ext + L::camext::kWorld, world);
    return world;
}

/// RpWorldRemoveCamera 0x804631D4: detaches the world and empties the sector list (count 0; the array is kept).
/// Returns the world, or NULL when the camera had none.
template <Mutation M = Mutation::None, class P>
u32 world_remove_camera(P& p, u32 world, u32 camera) {
    const u32 ext = camera_ext(p, camera);
    if (p.r32(ext + L::camext::kWorld) == 0) return 0;
    p.w32(ext + L::camext::kWorld, 0);
    if constexpr (M != Mutation::RemoveKeepsCount) p.w32(ext + L::camext::kCount, 0);
    return world;
}

/// The world plugin's camera begin hook 0x80461B6C: curWorld = the extension's world, renderFrame + 1 (u16, once per
/// world pass), then the camera's original begin (extension +0x10). Returns its result.
template <Mutation M = Mutation::None, class P>
u32 world_camera_begin(P& p, u32 camera) {
    const u32 ext = camera_ext(p, camera);
    p.w32(rw_globals(p) + L::globals::kCurWorld, p.r32(ext + L::camext::kWorld));
    const u32 g = rw_globals(p);
    if constexpr (M != Mutation::BeginNoRenderFrame)
        p.w16(g + L::globals::kRenderFrame, static_cast<u16>(p.r16(g + L::globals::kRenderFrame) + 1u));
    return p.call(p.r32(ext + L::camext::kOrigBegin), {camera});
}

/// The end hook 0x80461BB8: curWorld = NULL, then the original end (extension +0x14).
template <class P>
u32 world_camera_end(P& p, u32 camera) {
    const u32 ext = camera_ext(p, camera);
    p.w32(rw_globals(p) + L::globals::kCurWorld, 0);
    return p.call(p.r32(ext + L::camext::kOrigEnd), {camera});
}

/// The sync hook 0x80461BF4: the camera's original sync (the frustum); then, with a world attached, the sector walk and
/// the device's render-order hint (RwGlobals +0xA0)(0, 0, world render order == 1). Returns the camera, or NULL when the
/// original sync failed.
template <Mutation M = Mutation::None, class P>
u32 world_camera_sync(P& p, u32 camera) {
    const u32 ext = camera_ext(p, camera);
    if (p.call(p.r32(ext + L::camext::kOrigSync), {camera}) == 0 || !p.ok()) return 0;
    const u32 world = p.r32(ext + L::camext::kWorld);
    if (world != 0) {
        const u32 hint = p.r32(rw_globals(p) + L::globals::kDeviceHint);
        world_sync_camera<M>(p, world, camera);
        if (!p.ok()) return 0;
        p.call(hint, {0u, 0u, p.r32(world + L::world::kRenderOrder) == 1u ? 1u : 0u});
    }
    return camera;
}

// ---- the camera's clip-plane writers (guest layout) ---------------------------------------------------------------------

/// CameraUpdateZShiftScale as RwCameraSetFar / SetNear inline it: with projection 2 (parallel) far / near themselves,
/// else their reciprocals; zn / zf moved 1e-4 of the device range inwards; zScale = (zf - zn) / (rf - rn),
/// zShift = 0.5 * (zf + zn - zScale * (rf + rn)) (fnmsubs).
template <Mutation M = Mutation::None, class P>
void camera_update_z(P& p, u32 camera) {
    const u32 g = rw_globals(p);
    float z_near = p.rf(g + L::globals::kZBufferNear), z_far = p.rf(g + L::globals::kZBufferFar);
    float f, n;
    if (static_cast<s32>(p.r32(camera + L::camera::kProjection)) == 2) {
        f = p.rf(camera + L::camera::kFar);
        n = p.rf(camera + L::camera::kNear);
    } else {
        const float one = p.rf(L::kCameraOne);
        f = gk_div(one, p.rf(camera + L::camera::kFar));
        n = gk_div(one, p.rf(camera + L::camera::kNear));
    }
    // generated NaNs (0 / 0, inf - inf from zero or infinite planes) take the Gekko's default NaN
    const float range = gk_sub(z_far, z_near);
    const float diff = gk_sub(f, n);
    const float sum = gk_add(f, n);
    const float eps = gk_mul(p.rf(L::kCameraZEpsilon), range);
    z_far = gk_sub(z_far, eps);
    z_near = gk_add(z_near, eps);
    const float span = gk_sub(z_far, z_near);
    const float total = gk_add(z_far, z_near);
    const float scale = gk_div(span, diff);
    const float shift_twice = M == Mutation::SetterZShiftSign ? std::fmaf(-scale, sum, total) : fnmsubs(scale, sum, total);
    p.wf(camera + L::camera::kZScale, scale);
    p.wf(camera + L::camera::kZShift, gk_mul(p.rf(L::kCameraHalf), shift_twice));
}

/// RwCameraSetFarClipPlane 0x8048665C. The guest far plane: written ONLY by the game (camera manager, TFogSet, events -
/// areas 05 / 06); the host's render distance never comes through here (host_band.h).
template <Mutation M = Mutation::None, class P>
u32 camera_set_far(P& p, u32 camera, float far_clip) {
    p.wf(camera + L::camera::kFar, far_clip);
    camera_update_z<M>(p, camera);
    const u32 frame = p.r32(camera + L::camera::kFrame);
    if (frame != 0) frame_update_objects(p, frame);
    return camera;
}

/// RwCameraSetNearClipPlane 0x804865A0 (the same with +0x80).
template <Mutation M = Mutation::None, class P>
u32 camera_set_near(P& p, u32 camera, float near_clip) {
    p.wf(camera + L::camera::kNear, near_clip);
    camera_update_z<M>(p, camera);
    const u32 frame = p.r32(camera + L::camera::kFrame);
    if (frame != 0) frame_update_objects(p, frame);
    return camera;
}

/// RwCameraSetViewWindow 0x804869A0: the window's words copied, their reciprocals (1 / x, fdivs) stored, frame dirtied.
template <class P>
u32 camera_set_view_window(P& p, u32 camera, u32 window) {
    p.w32(camera + L::camera::kViewWindow + 0u, p.r32(window + 0u));
    p.w32(camera + L::camera::kViewWindow + 4u, p.r32(window + 4u));
    const float one = p.rf(L::kCameraOne);
    p.wf(camera + L::camera::kRecipViewWindow + 0u, gk_div(one, p.rf(camera + L::camera::kViewWindow + 0u)));
    p.wf(camera + L::camera::kRecipViewWindow + 4u, gk_div(one, p.rf(camera + L::camera::kViewWindow + 4u)));
    const u32 frame = p.r32(camera + L::camera::kFrame);
    if (frame != 0) frame_update_objects(p, frame);
    return camera;
}

}  // namespace landdisp
