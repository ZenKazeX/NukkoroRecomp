// SCAFFOLDING (R2): RwRenderStateSet / Get, the alpha-test entries and the texture LOD entries of the GameCube driver, natively - deleted by R5: the render tree's lift sets draw state on the renderer directly
#include <array>
#include <cstdio>
#include <cstring>

#include "gekko/cpu.h"
#include "gekko/game_memory_end.h"
#include "far_world/world_cache.h"
#include "rw_driver.h"
#include "gekko/native_fog.h"

// Every case transcribes the driver's own code (RwRenderStateSet 0x80498954 with its table 0x8056FAD4,
// RwRenderStateGet 0x804984C4 with 0x8056FA58, alpha-test mode 0x804987C8, full compare 0x80498F74, LOD 0x8049B568 /
// 0x8049B734; disassembly in scratch/lift-20261006/r2/rs_*.dis.txt, semantics in r2/SITES_DEVICE.md 1.2-1.3, 6):
// the stored values, the return values and the writes RenderWare sees. What the driver sent to GX is not sent
// anywhere: the draw records take their recipe from these values (rw_driver.h `recipe`).

namespace gekko::scaffold {

namespace {

enum State : u32 {
    kTextureRaster = 1,
    kTextureAddress = 2,
    kTextureAddressU = 3,
    kTextureAddressV = 4,
    kTexturePerspective = 5,
    kZTestEnable = 6,
    kShadeMode = 7,
    kZWriteEnable = 8,
    kTextureFilter = 9,
    kSrcBlend = 10,
    kDestBlend = 11,
    kFogEnable = 14,
    kFogColour = 15,
    kFogType = 16,
    kCullMode = 20,
    kAlphaTestFunction = 29,
    kAlphaTestFunctionRef = 30,
};

constexpr u32 kAddressBorder = 4;

}  // namespace

u32 RwDriver::render_state_set(Cpu& c, u32 state, u32 value) {
    ++stats_.state_sets;
    switch (state) {
    case kTextureRaster: {
        // TextureSetRaster(imTex, value) 0x8049819C when it changes: the raster, and the GX object marked stale.
        const u32 tex = im_texture(c);
        if (value != c.mem_read32(tex + layout::kTextureRaster)) {
            c.mem_write32(tex + layout::kTextureRaster, value);
            c.mem_write32(texture_ext(c, tex) + layout::kTextureExtState, layout::kTextureStateStale);
        }
        return 1u;
    }
    case kTextureAddress: {
        if (value == kAddressBorder)
            return 0u;
        const u32 at = im_texture(c) + layout::kTextureFilterAddressing;
        const u32 word = c.mem_read32(at);
        c.mem_write32(at, (word & 0xFFFF00FFu) | ((value << 12) & 0xF000u) | ((value << 8) & 0x0F00u));
        return 1u;
    }
    case kTextureAddressU: {
        if (value == kAddressBorder)
            return 0u;
        const u32 at = im_texture(c) + layout::kTextureFilterAddressing;
        c.mem_write32(at, (c.mem_read32(at) & ~0x0F00u) | ((value << 8) & 0x0F00u));
        return 1u;
    }
    case kTextureAddressV: {
        if (value == kAddressBorder)
            return 0u;
        const u32 at = im_texture(c) + layout::kTextureFilterAddressing;
        c.mem_write32(at, (c.mem_read32(at) & ~0xF000u) | ((value << 12) & 0xF000u));
        return 1u;
    }
    case kTexturePerspective:
        return value;
    case kZTestEnable:
        states_.z_test = value != 0u ? 1u : 0u;
        return 1u;
    case kShadeMode:
        return value == 2u ? 1u : 0u;
    case kZWriteEnable:
        states_.z_write = value != 0u ? 1u : 0u;
        return 1u;
    case kTextureFilter: {
        const u32 at = im_texture(c) + layout::kTextureFilterAddressing;
        c.mem_write32(at, (c.mem_read32(at) & 0xFFFFFF00u) | (value & 0xFFu));
        return 1u;
    }
    case kSrcBlend: {
        if (value == states_.src_blend)
            return 1u;
        // ZERO, ONE, SRCALPHA .. INVDESTCOLOR; SRCCOLOR, INVSRCCOLOR, SRCALPHASAT and 0 are refused, not stored.
        const auto signed_value = static_cast<s32>(value);
        if (signed_value < 1 || signed_value == 3 || signed_value == 4 || signed_value >= 11)
            return 0u;
        states_.src_blend = value;
        return 1u;
    }
    case kDestBlend: {
        if (value == states_.dst_blend)
            return 1u;
        const auto signed_value = static_cast<s32>(value);
        if (signed_value < 1 || signed_value >= 9)  // DESTCOLOR, INVDESTCOLOR refused
            return 0u;
        states_.dst_blend = value;
        return 1u;
    }
    case kFogEnable: {
        if (value != 0u) {
            if (states_.fog_enable == 0u) {
                // The planes of RenderWare's current camera, at this moment (RwGlobals->curCamera).
                const u32 camera = c.mem_read32(c.mem_read32(layout::kRwGlobals) + layout::kGlobalsCurrentCamera);
                if (camera != 0u) {
                    states_.fog_end = read_f32(c, camera + layout::kCameraFar);  // fogEndPinned is never set
                    states_.fog_start = read_f32(c, camera + layout::kCameraFogPlane);
                    states_.fog_near = read_f32(c, camera + layout::kCameraNear);
                    states_.fog_far = read_f32(c, camera + layout::kCameraFar);
                }
                states_.gx_fog = true;
                states_.gx_fog_start = states_.fog_start;
                states_.gx_fog_end = states_.fog_end;
                states_.fog_enable = 1u;
            }
        } else if (states_.fog_enable != 0u) {
            states_.gx_fog = false;
            states_.fog_enable = 0u;
        }
        return 1u;
    }
    case kFogColour:
        if (value != states_.fog_colour) {
            // Re-arms GX fog with the current camera's planes even while RenderWare fog is off (the driver
            // dereferences the camera without a test).
            rearm_fog(c);
            states_.fog_colour = value;
        }
        return 1u;
    case kFogType:
        if (static_cast<s32>(value) == static_cast<s32>(states_.fog_type))
            return 1u;
        if (value != 1u)
            return 0u;
        rearm_fog(c);
        states_.fog_type = value;
        return 1u;
    case kCullMode:
        states_.cull = value;
        return 1u;
    case kAlphaTestFunction:
        if (states_.full_compare) {
            states_.cmp0 = value - 1u;
            states_.alpha_op = 0u;
            states_.cmp1 = 7u;
            states_.ref1 = 0u;
        } else if (value - 1u != states_.cmp0) {
            states_.cmp0 = value - 1u;
        }
        return 1u;
    case kAlphaTestFunctionRef:
        if (value != states_.ref0)
            states_.ref0 = static_cast<u8>(value);
        return 1u;
    default:
        // 0, VERTEXALPHAENABLE (12), BORDERCOLOR (13), FOGDENSITY (17), 18, 19, the stencil states, > 30.
        return 0u;
    }
}

u32 RwDriver::render_state_get(Cpu& c, u32 state, u32 out) {
    ++stats_.state_gets;
    const auto put = [&](u32 value) {
        c.mem_write32(out, value);
        return 1u;
    };
    switch (state) {
    case kTextureRaster:
        return put(c.mem_read32(im_texture(c) + layout::kTextureRaster));
    case kTextureAddress: {
        const u32 word = c.mem_read32(im_texture(c) + layout::kTextureFilterAddressing);
        const u32 u = (word >> 8) & 0xFu;
        const u32 v = (word >> 12) & 0xFu;
        return u == v ? put(u) : 0u;  // nothing written when U and V differ
    }
    case kTextureAddressU:
        return put((c.mem_read32(im_texture(c) + layout::kTextureFilterAddressing) >> 8) & 0xFu);
    case kTextureAddressV:
        return put((c.mem_read32(im_texture(c) + layout::kTextureFilterAddressing) >> 12) & 0xFu);
    case kTexturePerspective:
        return put(1u);
    case kZTestEnable:
        return put(states_.z_test);
    case kShadeMode:
        return put(2u);
    case kZWriteEnable:
        return put(states_.z_write);
    case kTextureFilter:
        return put(c.mem_read32(im_texture(c) + layout::kTextureFilterAddressing) & 0xFFu);
    case kSrcBlend:
        return put(states_.src_blend);
    case kDestBlend:
        return put(states_.dst_blend);
    case kFogEnable:
        return put(states_.fog_enable);
    case kFogColour:
        // Its only caller is TFogSet's exec at 0x8016A9B4, after its gates (data ready, no event freeze) and after
        // 0x8016A788 chose the active entries: E5 takes its step here, reading only.
        // With the native fog owner installed (gekko/native_fog.h) the exec reports its runs itself (e5_observe).
        if (e5_on_ && !gekko::fog::exec_owned())
            e5_step(c);
        return put(states_.fog_colour);
    case kFogType:
        return put(states_.fog_type);
    case kCullMode:
        return put(states_.cull);
    case kAlphaTestFunction:
        return put(states_.alpha_op == 0u && states_.cmp1 == 7u ? states_.cmp0 + 1u : 0u);
    case kAlphaTestFunctionRef:
        return put(states_.ref0);
    default:
        // Nothing written: 0, VERTEXALPHAENABLE (12; its 18 readers keep their stack slot), 13, 17-19, 21-28, > 30.
        return 0u;
    }
}

// FINALIZESTART's reset (0x804981E8) has just stored the driver's defaults in its cache: the same defaults here.
void RwDriver::render_state_reset() {
    states_ = RenderStates{};
}

// FOGCOLOR / FOGTYPE program GX fog with the current camera's fog and far planes at this moment, whether RenderWare
// fog is on or not (the cache's FOGENABLE planes are left as they were).
void RwDriver::rearm_fog(Cpu& c) {
    const u32 camera = c.mem_read32(c.mem_read32(layout::kRwGlobals) + layout::kGlobalsCurrentCamera);
    if (camera != 0u) {
        states_.gx_fog_start = read_f32(c, camera + layout::kCameraFogPlane);
        states_.gx_fog_end = read_f32(c, camera + layout::kCameraFar);
    }
    states_.gx_fog = true;
    // Inside a CameraRender level (the light manager's world current): the stage's fog task in level 2 re-arms fog
    // for the level's later draws - the rings - on the frames its colour changes (layer_recipe, kOpaqueLevel).
    const u32 world = c.mem_read32(c.mem_read32(layout::kRwGlobals) + layout::kGlobalsCurrentWorld);
    const u32 manager = c.mem_read32(c.gpr[13] + 0x2C30u);
    if (world != 0u && manager != 0u && world == c.mem_read32(manager + 0x45Cu)) {
        level_fog_frame_ = stats_.frames;
        level_fog_start_ = states_.gx_fog_start;
        level_fog_end_ = states_.gx_fog_end;
    }
}

// 0x804987C8: the compare is only re-programmed on a change of mode; the mode is stored as given.
void RwDriver::alpha_test_mode(u32 off) {
    states_.alpha_test_off = off;
}

// 0x80498F74: the new compare is cached (and becomes GX's at the next mode change: the one-call lag of
// r2/SITES_DEVICE.md 6.2, listed as an intended difference - draws take the cached compare as the level's intent).
void RwDriver::alpha_compare(u32 cmp0, u32 ref0, u32 op, u32 cmp1, u32 ref1) {
    states_.cmp0 = cmp0;
    states_.ref0 = static_cast<u8>(ref0);
    states_.alpha_op = op;
    states_.cmp1 = cmp1;
    states_.ref1 = static_cast<u8>(ref1);
    states_.full_compare = true;
}

// 0x8049B568: the LOD values become the texture's (natively: its sampler), and the texture's state word records the
// filter / address word it was set with, the stale bit cleared.
void RwDriver::texture_set_lod(Cpu& c, u32 texture, u32 bias_clamp, u32 edge_lod, u32 max_aniso, double lod_bias) {
    const u32 ext = texture_ext(c, texture);
    write_f32(c, ext + layout::kTextureExtLodBias, static_cast<float>(lod_bias));
    c.mem_write32(ext + layout::kTextureExtBiasClamp, bias_clamp & 0xFFu);
    c.mem_write32(ext + layout::kTextureExtEdgeLod, edge_lod & 0xFFu);
    c.mem_write32(ext + layout::kTextureExtMaxAniso, max_aniso);
    const u32 state = c.mem_read32(ext + layout::kTextureExtState);
    const u32 filter_addressing = c.mem_read32(texture + layout::kTextureFilterAddressing);
    c.mem_write32(ext + layout::kTextureExtState,
                  ((state & 0xFFFF0000u) | (filter_addressing & 0x0000FFFFu)) & ~layout::kTextureStateStale);
}

// 0x8049B734: the values set, or (0.0, 1, 1, 0) while the texture's object is stale.
void RwDriver::texture_get_lod(Cpu& c, u32 texture, u32 bias, u32 bias_clamp, u32 edge_lod, u32 max_aniso) {
    const u32 ext = texture_ext(c, texture);
    if ((c.mem_read32(ext + layout::kTextureExtState) & layout::kTextureStateStale) != 0u) {
        write_f32(c, bias, 0.0f);
        c.mem_write32(bias_clamp, 1u);
        c.mem_write32(edge_lod, 1u);
        c.mem_write32(max_aniso, 0u);
        return;
    }
    c.mem_write32(bias, c.mem_read32(ext + layout::kTextureExtLodBias));
    c.mem_write32(bias_clamp, c.mem_read32(ext + layout::kTextureExtBiasClamp));
    c.mem_write32(edge_lod, c.mem_read32(ext + layout::kTextureExtEdgeLod));
    c.mem_write32(max_aniso, c.mem_read32(ext + layout::kTextureExtMaxAniso));
}

// ---- what a draw takes from the states ----------------------------------------------------------------------------

shadow::render::Recipe RwDriver::recipe() const {
    shadow::render::Recipe r;
    // RenderWare's blend enumeration (1 ZERO .. 10 INVDESTCOLOR) is the renderer's, shifted by one; the driver's
    // GX mapping kept those meanings (destination colour in the source slot, source colour in the destination one).
    const auto blend = [](u32 rw, shadow::render::Blend fallback) {
        return rw >= 1u && rw <= 10u ? static_cast<shadow::render::Blend>(rw - 1u) : fallback;
    };
    r.src = blend(states_.src_blend, shadow::render::Blend::SrcAlpha);
    r.dst = blend(states_.dst_blend, shadow::render::Blend::InvSrcAlpha);
    // "Test off" is GX compare ALWAYS with writes still governed by ZWRITE.
    r.depth_test = states_.z_test != 0u;
    r.depth_write = states_.z_write != 0u;
    // RenderWare's NONE / BACK / FRONT; the renderer's winding convention was measured on the game's own worlds
    // (R2_DRIVER.md 2.5), so the game's BACK is the renderer's Back.
    r.cull = states_.cull == 3u   ? shadow::render::Cull::Front
             : states_.cull == 2u ? shadow::render::Cull::Back
                                  : shadow::render::Cull::None;
    r.fog = states_.gx_fog;
    r.fog_start = states_.gx_fog_start;
    r.fog_end = states_.gx_fog_end;
    const u32 fog = states_.fog_colour;  // 0xAARRGGBB
    r.fog_colour = shadow::render::Float4{static_cast<float>((fog >> 16) & 0xFFu) / 255.0f,
                                          static_cast<float>((fog >> 8) & 0xFFu) / 255.0f,
                                          static_cast<float>(fog & 0xFFu) / 255.0f,
                                          static_cast<float>(fog >> 24) / 255.0f};
    r.alpha_cutoff = 0.0f;
    if (fog_e5_)
        far_fog(r);
    return r;
}

// ---- Far World / erratum E5: the stage fog as the renderer draws it (far_world/haze.h) -----------------------------

namespace {

// TFogSet (vtable 0x8052C84C, task +0x2C its first-ready flag) and its static fog manager (getter 0x8016A8AC:
// +0 state, +4 the .fog data, 24 entries of 0x28 bytes); the game state's stage id (0x8057E760 + 0xA8).
constexpr u32 kTFogSetVtable =
    0x8052C84Cu;  // liveness-roots: value-only
constexpr u32 kFogManager =
    0x80581230u;  // liveness-roots: value-only
constexpr u32 kTaskVtable = 0x18u, kFogSetFirst = 0x2Cu;
constexpr u32 kFogManagerData = 0x04u, kFogEntrySize = 0x28u;
constexpr u32 kActiveFlagsOnStack = 0x10u;  // 0x8016A96C: addi r4, r1, 0x10 (the flags 0x8016A788 fills)
constexpr u32 kStageId = 0xA8u;             // kSystemObject + 0xA8 (FogMgr_BuildPath 0x8016A5E4)

bool guest_word_address(u32 address) {
    return address >= 0x80000000u && address < gekko::game_memory_end() && (address & 3u) == 0u;
}

}  // namespace

// The original exec's read-back (0x8016A9B4): r23 = the task, sp + 0x10 = the flags 0x8016A788 has just computed.
void RwDriver::e5_step(Cpu& c) {
    const u32 task = c.gpr[23];  // 0x8016A944: mr r23, r3 (the task the walker runs)
    if (!guest_word_address(task) || c.mem_read32(task + kTaskVtable) != kTFogSetVtable)
        return;
    std::uint8_t active[::far_world::kFogEntries];
    const u32 flags = c.gpr[1] + kActiveFlagsOnStack;
    for (u32 i = 0; i < ::far_world::kFogEntries; ++i)
        active[i] = c.mem_read8(flags + i);
    e5_observe(c, task, c.mem_read32(kFogManager + kFogManagerData), active, c.mem_read8(task + kFogSetFirst) != 0u);
}

// The native exec's report (gekko::fog::Run), the same point of the same run.
void RwDriver::e5_run(void* context, Cpu& c, const gekko::fog::Run& run) {
    auto* driver = static_cast<RwDriver*>(context);
    if (driver->e5_on_ && guest_word_address(run.task) && c.mem_read32(run.task + kTaskVtable) == kTFogSetVtable)
        driver->e5_observe(c, run.task, run.data, run.active, run.first_ready);
}

void RwDriver::e5_observe(Cpu& c, u32 task, u32 data, const std::uint8_t* active, bool first) {
    if (!guest_word_address(data))
        return;
    ::far_world::FogEntry entries[::far_world::kFogEntries];
    for (u32 i = 0; i < ::far_world::kFogEntries; ++i) {
        const u32 e = data + i * kFogEntrySize;
        ::far_world::FogEntry& f = entries[i];
        for (u32 k = 0; k < 4u; ++k)
            f.mask[k] = c.mem_read32(e + 4u * k);
        f.near_plane = read_f32(c, e + 0x10u);
        f.far_plane = read_f32(c, e + 0x14u);
        f.on = c.mem_read32(e + 0x18u);
        f.start = read_f32(c, e + 0x1Cu);
        f.end = read_f32(c, e + 0x20u);
        f.b = c.mem_read8(e + 0x24u);
        f.g = c.mem_read8(e + 0x25u);
        f.r = c.mem_read8(e + 0x26u);
    }
    if (task != e5_task_) {
        e5_.reset();  // a new TFogSet: a new stage (or the same one built again)
        e5_task_ = task;
    }
    if (far_world_ && world_cache_ && !e5_.has_void_zones()) {
        // V10a (far_world/void_zones.h): the stage's void flags from the world cache's classifier, before this run's
        // step (the first ready frame starts w at its target). The cache's stage must be this TFogSet's.
        char name[16];
        std::snprintf(name, sizeof(name), "stg%04u", c.mem_read32(layout::kSystemObject + kStageId) % 10000u);
        std::array<std::uint8_t, ::far_world::kFogEntries> flags{};
        if (world_cache_->void_zones(name, &flags)) {
            e5_.set_void_zones(flags.data());
            unsigned voids = 0;
            for (const std::uint8_t f : flags)
                voids += f != 0u ? 1u : 0u;
            std::fprintf(stderr, "[far-world] V10a %s: %u void zone(s) of %u .fog entries (classifier)\n", name, voids,
                         ::far_world::kFogEntries);
        }
    }
    e5_.step(entries, active, first);
    e5_stage_ = c.mem_read32(layout::kSystemObject + kStageId);
    e5_valid_ = true;
    const u32 camera = c.mem_read32(layout::kInStageCameraHolder);
    if (camera != 0u) {
        e5_fog_start_ = read_f32(c, camera + layout::kCameraFogPlane);
        e5_fog_far_ = read_f32(c, camera + layout::kCameraFar);
    }
    if (e5_logged_task_ != task && e5_.has_colour()) {
        e5_logged_task_ = task;
        std::fprintf(stderr,
                     "[far-world] E5 stage %u: fog colour (%.1f, %.1f, %.1f) end %.1f at step %llu (guest word %08X)\n",
                     e5_stage_, static_cast<double>(e5_.red()), static_cast<double>(e5_.green()),
                     static_cast<double>(e5_.blue()), static_cast<double>(e5_.end()),
                     static_cast<unsigned long long>(e5_.steps()), states_.fog_colour);
    }
}

// E5's state belongs to the stage running now only while its TFogSet is alive (the task's vtable word still the
// TFogSet's: the destructor resets it) in the same stage; otherwise the guest's own values are drawn.
void RwDriver::e5_refresh(Cpu& c) {
    if (!e5_on_)
        return;
    e5_valid_ = e5_task_ != 0u && guest_word_address(e5_task_) &&
                c.mem_read32(e5_task_ + kTaskVtable) == kTFogSetVtable &&
                c.mem_read32(layout::kSystemObject + kStageId) == e5_stage_;
}

// A draw the guest fogs (FOGENABLE, the layer flags and the land's +0x1809 decide that, as in the original): E5's
// colour in the authored channel order (D1) without the stall (D2); without Far World its fog end is the eased
// authored end (D3); with Far World the haze: planes from the horizon, the share capped at kHazeCap. Additive draws fog
// toward black (frame_math.h fog_word). Idempotent: every value comes from E5's state, none from `r`'s fog fields.
void RwDriver::far_fog(shadow::render::Recipe& r) const {
    if (!r.fog || (!e5_valid_ && !far_world_))
        return;
    // Without E5's state for this stage (no .fog, or its TFogSet not run yet) the guest's colour stays; with Far World
    // the haze still caps it (nothing is ever concealed).
    if (e5_valid_ && e5_.has_colour())
        r.fog_colour = shadow::render::Float4{e5_.red() / 255.0f, e5_.green() / 255.0f, e5_.blue() / 255.0f, 1.0f};
    else
        r.fog_colour.w = 1.0f;
    r.fog_mode = shadow::render::kFogCapped;
    if (far_world_ && haze_horizon_ > 0.0f) {
        // The haze policy hooks (far_world/haze.h HazePolicy): the cap per colour, the start share limit.
        const ::far_world::FogPlanes planes =
            e5_valid_ && e5_.has_end()
                ? ::far_world::haze_planes(e5_fog_start_, e5_.end(), haze_horizon_, haze_policy_.start_share_max)
                : ::far_world::FogPlanes{0.0f, haze_horizon_};
        r.fog_start = planes.start;
        r.fog_end = planes.end;
        r.fog_colour.w = ::far_world::haze_cap_for(haze_policy_, r.fog_colour.x * 255.0f, r.fog_colour.y * 255.0f,
                                                   r.fog_colour.z * 255.0f);
        // V10a (REGION_VIS.md 4e): in a black-void zone the original GX curve (the camera's fog start to its far plane,
        // as TFogSet eased them; full fog beyond) by the zone weight w, the haze by 1 - w.
        const float w = e5_valid_ ? e5_.void_weight() : 0.0f;
        if (w > 0.0f && e5_fog_far_ > e5_fog_start_) {
            r.void_weight = std::min(w, 1.0f);
            r.void_start = e5_fog_start_;
            r.void_end = e5_fog_far_;
        } else {
            r.void_weight = 0.0f;
        }
    } else if (e5_valid_ && e5_.has_end()) {
        r.fog_end = e5_.end();
    }
}

// The cached compare as a cut-off (a texel at or below it is not drawn): the levels use GREATER 1 (opaque) and
// GREATER 200 (punch-through) or ALWAYS (r2/SITES_DEVICE.md 6.2).
float RwDriver::alpha_cutoff() const {
    if (states_.alpha_op != 0u || states_.cmp1 != 7u)
        return 0.0f;
    switch (states_.cmp0) {
    case 4u:  // GREATER ref
        return static_cast<float>(states_.ref0) / 255.0f;
    case 6u:  // GEQUAL ref
        return states_.ref0 == 0u ? 0.0f : (static_cast<float>(states_.ref0) - 1.0f) / 255.0f;
    default:
        return 0.0f;
    }
}

}  // namespace gekko::scaffold
