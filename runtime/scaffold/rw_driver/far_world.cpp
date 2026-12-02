// SCAFFOLDING (R2): the Far World world cache's guest reads and its draws in the land layers' frame slots - deleted by R5: the land display's lift draws the cache's blocks itself
//
// Far World W-A (docs/far-world/ARCHITECTURE.md 2.1, 2.6; design as built: docs/far-world/WA_NOTES.md).
//
// The world cache (runtime/src/far_world/world_cache.h) is host-only. This file is its link to the running game:
//   * once per frame (submit_frame) it READS the guest's land state - TBlockManage's BDT, its two mask buffers and
//     readiness latch, the land manager's 32 slots - and hands the cache those values with the frame's cameras;
//   * after each LandDispManager execute (gekko/far_world_hook.h) it draws the cache's blocks of that display layer
//     into the in-stage camera's pass with the layer's own render states (0x80046D80's rules, as layer_recipe), so
//     the cached blocks take the same slot of the frame as the guest's own blocks of that layer (opaque before
//     translucent, the glare layers inside the glare window).
// Which blocks: every resident cached block the guest does not draw itself (resident AND in its current mask,
// 0x800471BC's rule); a block's region-backdrop layers (far_world/backdrop_class.h, by geometry, not by tag: every
// layer of a backdrop block, the _N_ / _D_ worlds that stand away from their own BDT region, and their far glow) only
// while the block is in the guest's current mask - they are the designers' region skylines, which the original never
// shows two of at once (distance-streaming-re/04 12(d)4; 03 15(d); r2-06 1.4-1.5). Local _N_ / _D_ details (GUN
// Fortress lamps and panels, Death Ruins ledges) are real scenery and draw like any other layer.
// On top of that, the region rule (far_world/region_vis.h, docs/far-world/REGION_VIS.md): the BDT boxes are also an
// exclusion map. A block outside the guest's current mask (the eye region: player 0's point and the BlockChange
// overrides, the original's own input) draws none of its triangles that lie in the region of a block it is never shown
// together with, when that block is in the current mask (V1, V2: Mad Matrix's hub tower inside the corridor arena); a
// block BlockChange forces out of the mask is not drawn by the host either (V3). Nothing here writes guest memory.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "assets/texture_dictionary.h"
#include "far_world/world_cache.h"
#include "gekko/cpu.h"
#include "gekko/far_world_hook.h"
#include "gekko/game_errata.h"
#include "gekko/texture_overrides.h"
#include "gekko/texture_packs.h"
#include "rw_driver.h"

namespace gekko::scaffold {

namespace render = shadow::render;
namespace assets = shadow::assets;

namespace {

// The guest's land state (distance-streaming-re/03 sections 4, 8; values only).
constexpr u32 kBlockManageRegistry = 0x8051DFA8u;  // TBlockManage* [4], only [0] set
constexpr u32 kTbmBdt = 0x34u;                     // BDT*
constexpr u32 kTbmCurrentBuffer = 0x44u;           // s32 0 / 1
constexpr u32 kTbmMasks = 0x48u;                   // s16[168] x 2
constexpr u32 kTbmMaskBytes = 0x150u;
constexpr u32 kTbmReadyLatch = 0x979u;             // u8: the current mask was fully resident once
constexpr u32 kBdtName = 0x00u;                    // char[0x40]
constexpr u32 kBdtNameBytes = 0x40u;
constexpr u32 kBdtCount = 0x40u;
constexpr u32 kBdtRecords = 0x44u;
constexpr u32 kBdtRecordStride = 0x20u;            // {block, min[3], max[3], unused}
constexpr u32 kLandManager = 0x80572560u;
constexpr u32 kLandSlots = 32u;
constexpr u32 kLandSlotStride = 0xC0u;
constexpr u32 kLandSlotBlock = 0xBCu;
constexpr u32 kLandSlotResident = 5u;
constexpr u32 kLandFogEnable = 0x1809u;
constexpr u32 kLayerTable = 0x8051E328u;           // 15 x 0x18
constexpr u32 kLayerStride = 0x18u;
constexpr u32 kLayerFlags = 0x08u;
constexpr u32 kLandTaskLayer = 0x30u;              // LandDispManager +0x30: its layer (ctor 0x800462D4)
constexpr int kGlareLayerFirst = 13;               // _G_, _GL_: GlareWorld, drawn inside the glare window

bool g_far_world_tint = false;  // SHADOW_FAR_WORLD_TINT=1 (diagnostics)
// SHADOW_FAR_WORLD_ALL=1 (diagnostics): the guest's own blocks too (double-drawn; with the tint, a check that the
// cache's blocks lie exactly on the guest's).
bool g_far_world_all = false;
// SHADOW_FAR_WORLD_XRAY=1 (diagnostics): the cache's draws without the depth test - where its blocks are on the
// screen, whatever stands in front of them.
bool g_far_world_xray = false;
// SHADOW_FAR_WORLD_SKIP_BLOCKS=a,b,.. / SHADOW_FAR_WORLD_SKIP_LAYERS=<15-bit mask> (diagnostics): the cache does not draw
// these blocks / layers - to find which far content a picture shows.
std::bitset<168> g_skip_blocks;
u32 g_skip_layers = 0;
// SHADOW_FAR_WORLD_REGION (docs/far-world/REGION_VIS.md): 1 (default) the region rule; 0 off (step 14's drawing, for
// comparisons); "show" (diagnostics) the triangles the rule withholds are drawn anyway, in magenta, without depth test.
enum class RegionMode { Off, On, Show };
RegionMode g_region_mode = RegionMode::On;
// SHADOW_FAR_WORLD_V7=0 (comparisons): without rule V7 "never nearer than the original" (REGION_VIS.md 4b); it is on
// whenever the region rule is (SHADOW_FAR_WORLD_REGION=0 turns every rule off).
bool g_near_rule = true;
// SHADOW_FAR_WORLD_V8=0 (comparisons): without rule V8b "separate spaces" (REGION_VIS.md 4f, far_world/spaces.h); it is on
// whenever the region rule is (the stage's space map is then not computed either).
bool g_space_rule = true;
constexpr u32 kTbmOverride = 0x2E8u;  // s32[168]: 1 force in, 2 force out (BlockChange, consumed per build)
// BuildMask's point (0x8003A8D4): TBlockManage +0x3C (f32[3]*) when set, else player 0's position, 0x80010244(
// 0x80009548(), 0): the list [r13+0x2B34], its element vector at +0xC (8-byte elements, object at +0), the position at
// object +8 (as gekko/native_object_range.cpp reads the same list).
constexpr u32 kTbmPoint = 0x3Cu;
constexpr u32 kSdaPlayerList = 0x2B34u, kPlayerListData = 0xCu, kPlayerListCount = 0x8u, kObjectPosition = 0x8u;
bool guest_pointer(u32 a) { return a >= 0x80000000u && a < 0x81800000u; }
// FW-T1 (far_world/patterns.h): the ADB manager (TextureChangeMgr_Get 0x80013BC4: +0 the first {next, ADB*} node,
// appended by 0x8004FEE0) and an ADB's fields after its swap (04 section 8); the cutscene texture clock (0x8004F0FC).
constexpr u32 kAdbManager = 0x80571C00u;
constexpr u32 kAdbPeriod = 0x00u, kAdbName = 0x04u, kAdbBase = 0x24u, kAdbNameBytes = 0x20u, kAdbKeyCount = 0x48u,
              kAdbKeys = 0x4Cu;
constexpr u32 kAdbMaxNodes = 1024u, kAdbMaxKeys = 4096u;  // sanity bounds (the disc's ADBs have at most 1,020 keys)
constexpr u32 kCutsceneTextureClock = 0x805E4A60u;
std::string guest_name(Cpu& c, u32 at, u32 bytes) {
    std::string out;
    for (u32 i = 0; i < bytes; ++i) {
        const char ch = static_cast<char>(c.mem_read8(at + i));
        if (ch == '\0')
            break;
        out.push_back(ch);
    }
    return out;
}

void land_layer_trampoline(Cpu& c, u32 task, bool before) {
    if (RwDriver* d = RwDriver::installed())
        d->far_world_layer_drawn(c, task, before);
}

void mask_overrides_trampoline(const s32* overrides, u32 count) {
    if (RwDriver* d = RwDriver::installed())
        d->far_world_mask_overrides(overrides, count);
}

void mask_point_trampoline(const float* point) {
    if (RwDriver* d = RwDriver::installed())
        d->far_world_mask_point(point);
}

bool point_land_shown_trampoline(const float* point) {
    if (RwDriver* d = RwDriver::installed())
        return d->far_world_point_land_shown(point);
    return true;
}

::far_world::Camera far_camera(const render::Camera& rc, float aspect, float height_px) {
    ::far_world::Camera f;
    for (int k = 0; k < 3; ++k) {
        f.right[k] = rc.frame.m[k][0];
        f.up[k] = rc.frame.m[k][1];
        f.forward[k] = rc.frame.m[k][2];
        f.position[k] = rc.frame.m[k][3];
    }
    f.window_y = rc.view_window_y > 0.0f ? rc.view_window_y : 0.75f;
    // The displayed picture's width follows its height (R2_DRIVER.md 4.12): the horizontal window is the wider one.
    f.window_x = std::max(rc.view_window_x, f.window_y * aspect);
    f.near_plane = rc.near_plane;
    f.pixel_focal = 0.5f * height_px / f.window_y;
    return f;
}

}  // namespace

void RwDriver::set_far_world_cache(const FarWorldConfig& config, std::function<bool(const std::string&)> exists,
                             std::function<bool(const std::string&, ::far_world::ArchiveBytes*)> read) {
    if (!config.enabled || world_cache_)
        return;
    if (const char* v8 = std::getenv("SHADOW_FAR_WORLD_V8"))
        g_space_rule = v8[0] != '0';
    if (const char* region = std::getenv("SHADOW_FAR_WORLD_REGION"))
        if (region[0] == '0')
            g_space_rule = false;  // every region rule off: no space map either
    ::far_world::Options options;
    options.enabled = true;
    options.spaces = g_space_rule;
    options.geometry_budget = config.geometry_budget;
    options.workers = config.workers;
    ::far_world::Sources sources;
    sources.exists = std::move(exists);
    sources.read = std::move(read);
    ::far_world::GpuSink sink;
    sink.mesh = [this](assets::MeshData&& mesh) -> std::uint32_t {
        std::string error;
        return renderer_.request_mesh(render::Scope::Session, std::move(mesh), &error).value;
    };
    sink.texture = [this](const assets::TextureRecord& record) -> std::uint32_t {
        const std::size_t level0 = assets::level_bytes(record.encoding, record.width, record.height);
        if (level0 == 0u || record.texels.data == nullptr || record.texels.size < level0)
            return 0u;
        render::Renderer::TextureSource source;
        source.record = record;
        // A user's texture pack replaces the landscape textures the cache draws exactly as it replaces the guest's
        // (textures.cpp build_texture): by the base level's Dolphin hash and the palette it uses.
        std::shared_ptr<const texture_overrides::Override> replacement;
        if (texture_packs::texture_packs_enabled()) {
            std::vector<u8> palette;
            if (assets::is_indexed(record.encoding)) {
                palette.resize(record.palette.size() * 2u);
                for (std::size_t i = 0; i < record.palette.size(); ++i) {
                    palette[i * 2u] = static_cast<u8>(record.palette[i] >> 8);
                    palette[i * 2u + 1u] = static_cast<u8>(record.palette[i] & 0xFFu);
                }
            }
            replacement = texture_packs::find_replacement(
                static_cast<u32>(record.encoding), record.width, record.height, record.texels.data, level0,
                palette.empty() ? nullptr : palette.data(), palette.size(), (record.filter_address & 0xFFu) >= 3u);
        }
        if (replacement) {
            source.record.encoding = assets::TexelEncoding::RGBA8;
            source.record.width = static_cast<std::uint16_t>(replacement->width);
            source.record.height = static_cast<std::uint16_t>(replacement->height);
            source.record.depth = 32u;
            source.record.palette.clear();
            source.texels = replacement->gx_rgba8;
        } else {
            source.texels.assign(record.texels.data, record.texels.data + level0);
        }
        source.options.generate_mips = true;
        std::string error;
        return renderer_.request_texture(render::Scope::Session, std::move(source), &error).value;
    };
    sink.release_mesh = [this](std::uint32_t mesh) { renderer_.release(render::MeshHandle{mesh}, stats_.frames); };
    sink.release_texture = [this](std::uint32_t texture) {
        renderer_.release(render::TextureHandle{texture}, stats_.frames);
    };
    world_cache_ = std::make_unique<::far_world::WorldCache>(options, std::move(sources), std::move(sink));
    gekko::far_world_hook::land_layer_drawn = &land_layer_trampoline;
    gekko::far_world_hook::mask_overrides = &mask_overrides_trampoline;
    gekko::far_world_hook::mask_point = &mask_point_trampoline;
    gekko::far_world_hook::point_land_shown = &point_land_shown_trampoline;
    if (const char* v7 = std::getenv("SHADOW_FAR_WORLD_V7"))
        g_near_rule = v7[0] != '0';
    if (const char* region = std::getenv("SHADOW_FAR_WORLD_REGION")) {
        if (region[0] == '0')
            g_region_mode = RegionMode::Off;
        else if (std::strcmp(region, "show") == 0)
            g_region_mode = RegionMode::Show;
    }
    if (const char* tint = std::getenv("SHADOW_FAR_WORLD_TINT"))
        g_far_world_tint = tint[0] == '1';
    if (const char* all = std::getenv("SHADOW_FAR_WORLD_ALL"))
        g_far_world_all = all[0] == '1';
    if (const char* xray = std::getenv("SHADOW_FAR_WORLD_XRAY"))
        g_far_world_xray = xray[0] == '1';
    if (const char* skip = std::getenv("SHADOW_FAR_WORLD_SKIP_BLOCKS")) {
        for (const char* p = skip; *p != '\0';) {
            char* end = nullptr;
            const long id = std::strtol(p, &end, 10);
            if (end == p)
                break;
            if (id >= 0 && id < 168)
                g_skip_blocks.set(static_cast<std::size_t>(id));
            p = *end == ',' ? end + 1 : end;
        }
    }
    if (const char* layers = std::getenv("SHADOW_FAR_WORLD_SKIP_LAYERS"))
        g_skip_layers = static_cast<u32>(std::strtoul(layers, nullptr, 0));
    std::fprintf(stderr, "[far-world] on: world cache, geometry budget %.0f MiB, %u loader thread(s), region rule %s, "
                         "V7 %s, V8 %s\n",
                 static_cast<double>(config.geometry_budget) / 1048576.0, std::max(1u, config.workers),
                 g_region_mode == RegionMode::Off ? "off" : g_region_mode == RegionMode::Show ? "show" : "on",
                 g_region_mode != RegionMode::Off && g_near_rule ? "on" : "off",
                 g_region_mode != RegionMode::Off && g_space_rule ? "on" : "off");
}

// The guest's masks and resident slots, once per pass over the layers (the guest's land draw reads them the same way
// at its draw: 0x800471BC, 0x8003AA58 mode 1).
void RwDriver::far_world_read_guest(Cpu& c) {
    fw_.masks_read = true;
    fw_.region_gate_ready = true;
    fw_.current_mask.reset();
    fw_.either_mask.reset();
    fw_.guest_drawn.reset();
    const u32 tbm = c.mem_read32(kBlockManageRegistry);
    if (tbm == 0u)
        return;
    const u32 current = c.mem_read32(tbm + kTbmCurrentBuffer) != 0u ? 1u : 0u;
    for (u32 b = 0; b < ::far_world::kMaxBlocks; ++b) {
        const bool in0 = c.mem_read16(tbm + kTbmMasks + 2u * b) != 0u;
        const bool in1 = c.mem_read16(tbm + kTbmMasks + kTbmMaskBytes + 2u * b) != 0u;
        if (current == 0u ? in0 : in1)
            fw_.current_mask.set(b);
        if (in0 || in1)
            fw_.either_mask.set(b);
    }
    for (u32 s = 0; s < kLandSlots; ++s) {
        const u32 slot = kLandManager + kLandSlotStride * s;
        if (c.mem_read32(slot) != kLandSlotResident)
            continue;
        const u32 block = c.mem_read32(slot + kLandSlotBlock);
        if (block < ::far_world::kMaxBlocks && fw_.current_mask.test(block))
            fw_.guest_drawn.set(block);
    }
    if (!fw_.override_tap && g_region_mode != RegionMode::Off) {
        // Without the landstream owner (SHADOW_NATIVE_LANDSTREAM off) the overrides BlockChange wrote this frame, for
        // the next build: one frame ahead of the mask at a contact's first and last frame, the same in between.
        fw_.forced_out.reset();
        for (u32 b = 0; b < ::far_world::kMaxBlocks; ++b)
            if (c.mem_read32(tbm + kTbmOverride + 4u * b) == 2u)
                fw_.forced_out.set(b);
    }
    if (!fw_.point_tap) {
        // V7 without the landstream owner: BuildMask's point read the same way, at the first layer of each pass.
        fw_.has_mask_point = false;
        const u32 point = c.mem_read32(tbm + kTbmPoint);
        u32 at = 0u;
        if (point != 0u) {
            at = point;
        } else {
            const u32 list = c.mem_read32(c.gpr[13] + kSdaPlayerList);
            if (guest_pointer(list) && c.mem_read32(list + kPlayerListCount) != 0u) {
                const u32 data = c.mem_read32(list + kPlayerListData);
                const u32 object = guest_pointer(data) ? c.mem_read32(data) : 0u;
                if (guest_pointer(object))
                    at = object + kObjectPosition;
            }
        }
        if (guest_pointer(at)) {
            for (u32 k = 0; k < 3u; ++k)
                fw_.mask_point[k] = read_f32(c, at + 4u * k);
            fw_.has_mask_point = true;
        }
    }
    far_world_read_patterns(c);
    // V8b (far_world/spaces.h): the stage's space map (waited for once, at the stage's first pass), the space bits the
    // mask point withholds, and each loaded block's space code (from its geometry's nearest own boxes).
    fw_.space_withhold = 0u;
    fw_.passage.reset();
    if (world_cache_ && world_cache_->has_stage() && g_space_rule && g_region_mode != RegionMode::Off) {
        const ::far_world::SpaceMap* spaces = world_cache_->spaces(world_cache_->stage());
        fw_.passage = spaces != nullptr ? spaces->passage : std::bitset<168>{};
        if (spaces != nullptr && spaces->active) {
            if (fw_.has_mask_point)
                fw_.space_withhold = ::far_world::eye_withholds(*spaces, fw_.mask_point);
            for (::far_world::BlockInfo& b : world_cache_->blocks())
                if (!b.space_coded && b.own_used != 0u) {
                    b.space_code = ::far_world::block_space_code(*spaces, b.id, b.own_used);
                    b.space_coded = true;
                }
        }
    }
    // The eye's regions: the current mask without its backdrop-only blocks (a backdrop block's boxes say where its
    // skyline is shown from, not where land is: far_world/region_vis.h "eye_regions").
    fw_.eye_regions = fw_.current_mask;
    if (world_cache_)
        for (const ::far_world::BlockInfo& b : world_cache_->blocks())
            if (b.classified && b.backdrop_only && b.id >= 0 && b.id < ::far_world::kMaxBlocks)
                fw_.eye_regions.reset(static_cast<std::size_t>(b.id));
    // V5: the blocks co-located with an eye region (far_world/region_vis.h): B reaches into the eye region C, and C's
    // scene lies inside B's. Both are known from their first load (C, in the current mask, loads first).
    fw_.colocated.reset();
    if (world_cache_ && g_region_mode != RegionMode::Off && fw_.eye_regions.any()) {
        std::array<const ::far_world::BlockInfo*, ::far_world::kMaxBlocks> by_id{};
        for (const ::far_world::BlockInfo& b : world_cache_->blocks())
            if (b.id >= 0 && b.id < ::far_world::kMaxBlocks)
                by_id[static_cast<std::size_t>(b.id)] = &b;
        for (const ::far_world::BlockInfo& b : world_cache_->blocks()) {
            if (!b.has_scene_bounds || b.id < 0 || b.id >= ::far_world::kMaxBlocks ||
                fw_.current_mask.test(static_cast<std::size_t>(b.id)))
                continue;
            const std::bitset<168> candidates = b.scene_foreign & fw_.eye_regions;
            if (candidates.none())
                continue;
            for (std::size_t c = 0; c < candidates.size(); ++c) {
                if (!candidates.test(c) || by_id[c] == nullptr || !by_id[c]->has_scene_bounds)
                    continue;
                if (::far_world::colocated(b.scene_bounds, b.scene_foreign, static_cast<int>(c), by_id[c]->scene_bounds)) {
                    fw_.colocated.set(static_cast<std::size_t>(b.id));
                    break;
                }
            }
        }
    }
}

void RwDriver::far_world_read_patterns(Cpu& c) {
    // The list as the guest holds it now (it grows when the stage's and the gadgets' ADBs load; nothing in it moves).
    std::vector<u32>& nodes = fw_.adb_scratch;
    nodes.clear();
    u32 node = c.mem_read32(kAdbManager);
    for (u32 guard = 0; guest_pointer(node) && guard < kAdbMaxNodes; ++guard) {
        const u32 adb = c.mem_read32(node + 4u);
        if (guest_pointer(adb))
            nodes.push_back(adb);
        node = c.mem_read32(node);
    }
    const std::uint64_t textures = world_cache_ ? world_cache_->telemetry().textures : 0u;
    if (nodes == fw_.adb_nodes && textures == fw_.adb_textures)
        return;
    if (nodes != fw_.adb_nodes) {
        fw_.adb_nodes = nodes;
        fw_.adbs.clear();
        for (const u32 adb : nodes) {
            ::far_world::PatternAdb a;
            a.period = static_cast<std::int32_t>(c.mem_read32(adb + kAdbPeriod));
            a.name = guest_name(c, adb + kAdbName, kAdbNameBytes);
            a.base = guest_name(c, adb + kAdbBase, kAdbNameBytes);
            const u32 keys = std::min(c.mem_read32(adb + kAdbKeyCount), kAdbMaxKeys);
            for (u32 k = 0; k < keys; ++k) {
                a.starts.push_back(static_cast<std::int32_t>(c.mem_read32(adb + kAdbKeys + 8u * k)));
                a.frames.push_back(static_cast<std::int32_t>(c.mem_read32(adb + kAdbKeys + 8u * k + 4u)));
            }
            fw_.adbs.push_back(std::move(a));
        }
    }
    // The frame textures from the cache's dictionary (TTextureChange::Init 0x8004F284 looks them up by "%s.%d"; an
    // entry whose own +4 name is not found is not made, and its material keeps its texture).
    fw_.adb_textures = textures;
    fw_.adb_frames.assign(fw_.adbs.size(), {});
    for (std::size_t i = 0; i < fw_.adbs.size(); ++i) {
        const ::far_world::PatternAdb& a = fw_.adbs[i];
        FarWorldFrame::AdbFrames& f = fw_.adb_frames[i];
        std::uint32_t handle = 0u;
        bool alpha = false;
        f.usable = world_cache_ && !a.frames.empty() && world_cache_->find_texture(a.name, &handle, &alpha);
        for (std::size_t k = 0; k < a.frames.size() && f.usable; ++k) {
            f.usable = world_cache_->find_texture(::far_world::pattern_frame_name(a, static_cast<std::int32_t>(k)),
                                                  &handle, &alpha);
            f.handles.push_back(handle);
            f.alpha.push_back(alpha ? 1u : 0u);
        }
    }
    ++fw_.adb_epoch;
}

std::uint32_t RwDriver::far_world_pattern_texture(Cpu& c, int adb, bool* has_alpha) {
    if (adb < 0 || static_cast<std::size_t>(adb) >= fw_.adb_frames.size())
        return 0u;
    FarWorldFrame::AdbFrames& f = fw_.adb_frames[static_cast<std::size_t>(adb)];
    if (!f.usable)
        return 0u;
    if (fw_.clock_frame != stats_.frames) {
        // The clock FrameAt 0x8004F0FC reads: the cutscene clock when >= 0, else a land set's own (+0x34). Every live
        // land set holds the oldest one's (erratum E3, on in both validation paths); without E3 the oldest set's clock
        // is the phase of a block in place since the stage started. Found as E3 finds it (group 3's children in
        // creation order, the first whose handle a loaded TObjLand slot layer holds) and revalidated each frame by its
        // vtable, its handle and the slot word that held it.
        fw_.clock_frame = stats_.frames;
        const float cut = read_f32(c, kCutsceneTextureClock);
        fw_.has_clock = false;
        if (cut >= 0.0f) {
            fw_.clock = cut;
            fw_.has_clock = true;
        } else {
            namespace er = gekko::errata;
            const bool valid = fw_.clock_task != 0u &&
                               c.mem_read32(fw_.clock_task + er::kTaskVtable) == er::kTextureChangeVtable &&
                               c.mem_read32(fw_.clock_task + er::kTextureChangeHandle) == fw_.clock_handle &&
                               c.mem_read32(fw_.clock_slot_word) == fw_.clock_handle;
            if (!valid) {
                fw_.clock_task = 0u;
                const u32 group = c.mem_read32(er::kTaskGroups + 4u + 4u * er::kPatternGroup);
                u32 task = guest_pointer(group) ? c.mem_read32(group + er::kTaskFirstChild) : 0u;
                for (u32 guard = 0; guest_pointer(task) && guard < 0x10000u && fw_.clock_task == 0u;
                     ++guard, task = c.mem_read32(task + er::kTaskNext)) {
                    if (c.mem_read32(task + er::kTaskVtable) != er::kTextureChangeVtable)
                        continue;
                    const u32 handle = c.mem_read32(task + er::kTextureChangeHandle);
                    if (handle == 0u || handle == 0x0000FFFFu)
                        continue;
                    for (u32 slot = 0; slot < er::kObjLandSlots && fw_.clock_task == 0u; ++slot) {
                        const u32 base = er::kObjLand + slot * er::kObjLandSlotSize;
                        if (c.mem_read32(base) == 0u)
                            continue;  // free
                        for (u32 l = 0; l < er::kObjLandLayers; ++l) {
                            const u32 word = base + er::kObjLandLayerHandle + l * er::kObjLandLayerStride;
                            if (c.mem_read32(word) == handle) {
                                fw_.clock_task = task;
                                fw_.clock_handle = handle;
                                fw_.clock_slot_word = word;
                                break;
                            }
                        }
                    }
                }
            }
            if (fw_.clock_task != 0u) {
                fw_.clock = read_f32(c, fw_.clock_task + er::kTextureChangeClock);
                fw_.has_clock = true;
            }
        }
    }
    if (!fw_.has_clock)
        return 0u;
    if (f.frame != stats_.frames) {
        f.frame = stats_.frames;
        f.shown = ::far_world::pattern_shown_key(fw_.adbs[static_cast<std::size_t>(adb)], fw_.clock);
    }
    if (f.shown < 0 || static_cast<std::size_t>(f.shown) >= f.handles.size())
        return 0u;
    *has_alpha = f.alpha[static_cast<std::size_t>(f.shown)] != 0u;
    return f.handles[static_cast<std::size_t>(f.shown)];
}

void RwDriver::far_world_mask_overrides(const s32* overrides, u32 count) {
    // TBlockManage::BuildMask 0x8003A8D4: override 2 writes 0 for every record of the block, 1 writes 1, anything else
    // leaves the box test; the build zeroes them afterwards. Game thread (group 10), before this frame's draw.
    fw_.override_tap = true;
    fw_.forced_out.reset();
    for (u32 b = 0; b < count && b < ::far_world::kMaxBlocks; ++b)
        if (overrides[b] == 2)
            fw_.forced_out.set(b);
}

void RwDriver::far_world_mask_point(const float* point) {
    // Right after the owner's mask build (group 10), before this frame's draw: the point the current mask came from.
    fw_.point_tap = true;
    fw_.has_mask_point = point != nullptr;
    if (point != nullptr)
        for (int k = 0; k < 3; ++k)
            fw_.mask_point[k] = point[k];
}

bool RwDriver::far_world_point_land_shown(const float* point) const {
    // Far-class range R3 (gekko/far_world_hook.h point_land_shown), from the last pass's masks (far_world_read_guest).
    if (!world_cache_ || !fw_.region_gate_ready || g_region_mode == RegionMode::Off)
        return true;
    bool boxed = false;
    for (const ::far_world::BlockInfo& b : world_cache_->blocks()) {
        if (b.id < 0 || b.id >= ::far_world::kMaxBlocks || b.stage_wide || (b.classified && b.backdrop_only))
            continue;
        bool holds = false;
        for (const ::far_world::Box& box : b.boxes)
            if (::far_world::point_in_box(box, point)) {
                holds = true;
                break;
            }
        if (!holds)
            continue;
        boxed = true;
        const auto id = static_cast<std::size_t>(b.id);
        if (fw_.current_mask.test(id) || (!fw_.forced_out.test(id) && !fw_.colocated.test(id)))
            return true;
    }
    return !boxed;
}

void RwDriver::far_world_layer_drawn(Cpu& c, u32 task, bool before) {
    if (!world_cache_ || !world_cache_->has_stage())
        return;
    const u32 layer_word = c.mem_read32(task + kLandTaskLayer);
    if (layer_word >= static_cast<u32>(::far_world::kLayerCount))
        return;
    const int layer = static_cast<int>(layer_word);
    ++fw_.hooks;
    if (layer < fw_.last_layer) {
        // A new pass over the layers: the next frame (far_world_frame resets last_layer), or the second viewport of a
        // split screen.
        fw_.pending = 0u;
        fw_.done = 0u;
        fw_.masks_read = false;
    }
    const bool new_pass = !fw_.masks_read;
    fw_.last_layer = layer;
    // The alpha-blended layers (flag 0x40: _AF_ _A_ _AL_) go before the guest's own blocks of the layer - the cache's
    // are the farther ones, so the painter's order holds; every other layer after the guest's (depth sorts them, and
    // additive blending does not depend on order).
    const u32 flags = c.mem_read32(kLayerTable + kLayerStride * layer_word + kLayerFlags);
    const bool blended = (flags & 0x40u) != 0u;
    if (before && !blended)
        return;
    if ((fw_.done & (1u << layer)) == 0u)
        fw_.pending |= 1u << layer;
    if (fw_.pending == 0u)
        return;
    const u32 camera = c.mem_read32(layout::kInStageCameraHolder);
    if (camera == 0u || current_camera_ != 0u)
        return;
    // The camera's frame must be synchronised (the guest's brackets of this frame have done it); a hierarchy still
    // marked stale would draw with the previous frame's view - wait for the next layer.
    const u32 frame = c.mem_read32(camera + layout::kCameraFrame);
    if (frame != 0u) {
        const u32 root = c.mem_read32(frame + layout::kFrameRoot);
        if (root != 0u && (c.mem_read8(root + layout::kFramePrivateFlags) & 1u) != 0u) {
            ++fw_.deferred;
            return;
        }
    }
    if (!fw_.masks_read)
        far_world_read_guest(c);
    camera_begin(c, camera);
    if (!bracket_valid_) {
        current_camera_ = 0u;
        return;
    }
    if (new_pass)
        fw_.cameras.push_back(far_camera(bracket_camera_, output_aspect(), far_pixel_height_ > 0.0f ? far_pixel_height_ : 720.0f));
    for (int l = 0; l <= layer; ++l) {
        if ((fw_.pending & (1u << l)) == 0u)
            continue;
        // Inside the glare window the frame's draws are glare sources: only the glare layers belong there.
        if (glare_window_ && l < kGlareLayerFirst)
            continue;
        far_world_draw_layer(c, l);
        ++fw_.layers_drawn;
    }
    fw_.done |= fw_.pending;
    fw_.pending = 0u;
    strip_flush();
    current_camera_ = 0u;
}

void RwDriver::far_world_draw_layer(Cpu& c, int layer) {
    const u32 flags = c.mem_read32(kLayerTable + kLayerStride * static_cast<u32>(layer) + kLayerFlags);
    // The level recipe 0x80046D80's states for these flags (as layer_recipe), over the driver's current fog planes
    // and colour (the guest's FOGCOLOR / FOGENABLE arming, render_states.cpp).
    render::Recipe r = recipe();
    float cutoff = 0.0f;
    const auto blend = [](u32 rw) { return static_cast<render::Blend>(rw - 1u); };
    if ((flags & 0x40u) != 0u) {
        r.src = blend(5u), r.dst = blend(6u), r.depth_test = true, r.depth_write = false;
    } else if ((flags & 0x80u) != 0u) {
        r.src = blend(5u), r.dst = blend(2u), r.depth_test = true, r.depth_write = false;
    } else if ((flags & 0x100u) != 0u) {
        r.src = blend(10u), r.dst = blend(1u);
    } else if ((flags & 0x800u) != 0u) {
        r.src = blend(5u), r.dst = blend(6u), r.depth_test = true, r.depth_write = true;
        cutoff = 200.0f / 255.0f;
    } else if ((flags & 0x400u) != 0u) {
        r.src = blend(5u), r.dst = blend(6u), r.depth_test = false, r.depth_write = false;
    } else {
        r.src = blend(5u), r.dst = blend(6u), r.depth_test = true, r.depth_write = true;
        cutoff = 1.0f / 255.0f;
    }
    r.cull = (flags & 0x10u) != 0u ? render::Cull::None : render::Cull::Back;
    r.fog = (flags & 0x4u) != 0u && c.mem_read8(kLandManager + kLandFogEnable) != 0u;
    r.alpha_cutoff = 0.0f;
    // Once a plain world model has given this frame's fog states, layer_recipe() is the one recipe the far proxies and
    // this cache share - and the one the host haze (W-C, RwDriver::far_fog) finishes - so the cached blocks fog exactly
    // as everything else Far World draws. Its rules for the flags are the ones above.
    if (world_recipe_valid_) {
        float layer_cutoff = 0.0f;
        r = layer_recipe(c, layer, &layer_cutoff);
        cutoff = layer_cutoff;
    }
    // V10a (REGION_VIS.md 4e): an unfogged additive layer (_G_, _K_: destination factor One, no fog flag) is scaled by
    // 1 - w beyond the guest's far plane, as a black fog that is 0 inside the far plane and w beyond it (the haze part
    // is 0: cap 0) - in a black-void zone the glare does not float in the void; w = 0 elsewhere leaves it untouched.
    if (!r.fog && r.dst == render::Blend::One && e5_valid_ && e5_.void_weight() > 0.0f && e5_fog_far_ > 0.0f) {
        r.fog = true;
        r.fog_mode = render::kFogCapped;
        r.fog_colour = render::Float4{0.0f, 0.0f, 0.0f, 0.0f};
        r.fog_start = 0.0f;
        r.fog_end = 1.0f;
        r.void_weight = std::min(e5_.void_weight(), 1.0f);
        r.void_start = e5_fog_far_;
        r.void_end = e5_fog_far_ * 1.0001f;
        ++fw_.void_scaled_layers;
    }
    const ::far_world::Camera view =
        far_camera(bracket_camera_, output_aspect(), far_pixel_height_ > 0.0f ? far_pixel_height_ : 720.0f);
    ::far_world::HostView host_view;
    if (!::far_world::view(static_cast<unsigned>(bracket_view_), &host_view) || host_view.frame != stats_.frames)
        host_view.valid = false;
    // The candidates: resident, holding this layer, not drawn by the guest, allowed by the skyline rule, in view.
    struct Candidate {
        ::far_world::BlockInfo* block;
        float distance;
    };
    std::vector<Candidate> candidates;
    for (::far_world::BlockInfo& b : world_cache_->blocks()) {
        if (b.state != ::far_world::BlockState::Resident || b.id < 0 || b.id >= ::far_world::kMaxBlocks)
            continue;
        const ::far_world::ResidentLayer& rl = b.layers[static_cast<std::size_t>(layer)];
        if (rl.mesh == 0u)
            continue;
        const auto id = static_cast<std::size_t>(b.id);
        if (fw_.guest_drawn.test(id) && !g_far_world_all)
            continue;
        // A region backdrop (far_world/backdrop_class.h: decided from the block's geometry, not its layer tag) only
        // while its block is in the guest's current mask; a local _N_ / _D_ detail is real scenery and draws like any
        // other layer (distance-streaming-re/r2-06 1.5).
        if (b.layer_class[static_cast<std::size_t>(layer)] == ::far_world::LayerClass::Backdrop &&
            !fw_.current_mask.test(id))
            continue;
        // V3: a block BlockChange forces out of the mask the guest draws by is out for the host too.
        if (g_skip_blocks.test(id) || (g_skip_layers & (1u << layer)) != 0u)
            continue;
        if (fw_.forced_out.test(id) && g_region_mode != RegionMode::Off) {
            ++fw_.forced_out_blocks;
            continue;
        }
        // W-C's host view of this viewport (far_world/far_render.h, published by this bracket's camera_begin): the
        // displayed frustum, the horizon (the stage's farthest corner: it never rejects a block of the stage) and a
        // one-pixel size cull. Without a published view (it is published only with Far World's renderer side on) the
        // cache's own test: the same planes widened 10 %, the same one-pixel diameter.
        if (host_view.valid) {
            if (::far_world::classify_sphere(host_view, ::far_world::Vec3{rl.centre[0], rl.centre[1], rl.centre[2]},
                                             rl.radius) != ::far_world::Visibility::Visible)
                continue;
        } else {
            float pixels = 0.0f;
            if (!::far_world::sphere_in_view(view, rl.centre, rl.radius, 1.1f, &pixels) || pixels < 0.5f)
                continue;
        }
        const float d[3] = {rl.centre[0] - view.position[0], rl.centre[1] - view.position[1],
                            rl.centre[2] - view.position[2]};
        candidates.push_back({&b, d[0] * d[0] + d[1] * d[1] + d[2] * d[2]});
    }
    if (candidates.empty())
        return;
    // Blended layers far to near (the painter's order within the layer); depth-writing ones as listed (block order).
    if (!r.depth_write)
        std::stable_sort(candidates.begin(), candidates.end(),
                         [](const Candidate& a, const Candidate& b) { return a.distance > b.distance; });
    if (!ensure_pass())
        return;
    if (tag_layers_) {
        const render::EffectLayer tag = land_layer_of(flags);
        if (tag != builder_.layer())
            strip_flush();
        builder_.set_layer(tag);
    }
    builder_.set_key(0u);  // the land does not move
    for (const Candidate& candidate : candidates) {
        ::far_world::BlockInfo& b = *candidate.block;
        ::far_world::ResidentLayer& rl = b.layers[static_cast<std::size_t>(layer)];
        const bool prelit = (rl.world_format & 0x08u) != 0u;
        const bool modulate = (rl.world_format & 0x40u) != 0u;
        const bool second_uv = (rl.world_format & 0x80u) != 0u;  // kGeometryTextured2: the dual pass reads UV1
        // V1 / V2: the eye region (the current mask) withholds the triangles of this block that lie in the region of
        // a block it is never shown with (far_world/region_vis.h). A block of the current mask itself (drawn here only
        // while the guest has not loaded it) is shown whole, as the original shows it.
        const bool outside_mask = !fw_.current_mask.test(static_cast<std::size_t>(b.id));
        const bool region_applies = g_region_mode != RegionMode::Off && outside_mask;
        // V5: a block co-located with the eye region does not exist from here (the whole layer is withheld).
        const bool colocated = region_applies && fw_.colocated.test(static_cast<std::size_t>(b.id));
        if (colocated) {
            ++fw_.colocated_hidden;
            if (g_region_mode != RegionMode::Show)
                continue;
        }
        // V8b (far_world/spaces.h): a block of a space separated from the eye's does not exist from here (the whole
        // layer is withheld), as the original never has the two spaces in one mask.
        // V8c: a passage block (every region box free of active collision: a ride's tube) only from its own boxes, i.e.
        // while it is in the current mask - the original shows it from nowhere else.
        const bool spaced = region_applies && ((fw_.space_withhold != 0u &&
                                                ::far_world::space_hides(b.space_code, fw_.space_withhold)) ||
                                               fw_.passage.test(static_cast<std::size_t>(b.id)));
        if (spaced) {
            ++fw_.space_hidden;
            if (g_region_mode != RegionMode::Show)
                continue;
        }
        // V7 (far_world/region_vis.h "never nearer than the original"): while a near cluster of this layer is nearer
        // to the mask point than its d_own, a plain submesh holding such a cluster is drawn as its other pieces;
        // every other submesh, and the whole layer otherwise, exactly as before.
        const ::far_world::NearLayer* nl = rl.near_layer.get();
        const std::size_t split_first =
            nl != nullptr ? std::min<std::size_t>(nl->split_first, rl.materials.size()) : rl.materials.size();
        bool split = false;
        if (nl != nullptr && region_applies && g_near_rule && fw_.has_mask_point &&
            ::far_world::near_hides(nl->near_all, fw_.mask_point))
            split = ::far_world::near_withheld(nl->clusters, nl->near_groups, nl->near_order, fw_.mask_point,
                                               &fw_.cluster_hidden);
        // FW-T1 (far_world/patterns.h): the layer's submeshes matched against the guest's ADB list as 0x8004FC8C matches
        // the world's materials (once per list epoch).
        if (!fw_.adbs.empty() && rl.patterns_epoch != fw_.adb_epoch) {
            std::vector<std::string> names;
            names.reserve(rl.world_textures.size());
            for (const std::string& t : rl.world_textures)
                names.push_back(t.empty() ? t : world_cache_->dictionary_name(t));
            const std::vector<int> match = ::far_world::match_world_patterns(names, fw_.adbs);
            rl.patterns.assign(rl.materials.size(), -1);
            for (std::size_t j = 0; j < rl.materials.size(); ++j) {
                const std::uint32_t wm = rl.materials[j].world_material;
                if (wm < match.size() && match[wm] >= 0 && fw_.adb_frames[static_cast<std::size_t>(match[wm])].usable)
                    rl.patterns[j] = static_cast<std::int16_t>(match[wm]);
            }
            rl.patterns_epoch = fw_.adb_epoch;
        }
        const bool patterned = !fw_.adbs.empty() && rl.patterns.size() == rl.materials.size();
        // The per-submesh draw, force-inlined into both loops (the hot path is then step 16's loop body in line).
        struct SubmeshDraw {
            RwDriver& d;
            Cpu& c;
            const ::far_world::ResidentLayer& rl;
            const ::far_world::BlockInfo& b;
            const render::Recipe& r;
            float cutoff;
            bool prelit, modulate, second_uv, colocated, region_applies, patterned;
            GEKKO_ALWAYS_INLINE void operator()(std::size_t j, bool near_withheld) const {
                const ::far_world::DrawMaterial& dm = rl.materials[j];
                bool withheld = colocated || near_withheld;
                if (region_applies && dm.region_group != 0u && dm.region_group < rl.region_groups.size() &&
                    ::far_world::region_hides(rl.region_groups[dm.region_group], d.fw_.eye_regions)) {
                    ++d.fw_.region_hidden;
                    if (g_region_mode != RegionMode::Show)
                        return;
                    withheld = true;
                }
                // V6: glare standing in no region is the light of its own block's region only.
                if (region_applies && (dm.placeless || b.light_only)) {
                    ++d.fw_.placeless_hidden;
                    if (g_region_mode != RegionMode::Show)
                        return;
                    withheld = true;
                }
                render::Material m;
                m.combine = render::Combine::OneStage;
                m.vertex_colours = prelit;
                m.modulate = modulate;
                m.colour = render::Float4{dm.colour[0], dm.colour[1], dm.colour[2], dm.colour[3]};
                if (g_far_world_tint) {
                    // Diagnostics (SHADOW_FAR_WORLD_TINT=1): the cache's draws in red, to see which pixels are its.
                    m.modulate = true;
                    m.colour = render::Float4{1.0f, 0.2f, 0.2f, dm.colour[3]};
                }
                m.ka = dm.ka;
                std::uint32_t texture = dm.texture;
                bool has_alpha = dm.has_alpha;
                if (patterned && rl.patterns[j] >= 0) {
                    // FW-T1: the frame the guest's TTextureChange rule shows now, in place of the load-time texture.
                    bool frame_alpha = false;
                    if (const std::uint32_t frame = d.far_world_pattern_texture(c, rl.patterns[j], &frame_alpha)) {
                        texture = frame;
                        has_alpha = frame_alpha;
                        ++d.fw_.pattern_draws;
                    }
                }
                if (texture != 0u) {
                    m.texture = render::TextureHandle{texture};
                    m.sampler = d.sampler_of(dm.filter_address);
                }
                if (dm.dual != 0u && dm.dual <= rl.duals.size()) {
                    // FW-T2: the MatFX DUAL second pass, as matfx_layers builds it for the game's own sectors.
                    const ::far_world::DualPass& dp = rl.duals[dm.dual - 1u];
                    m.extra.kind = render::ExtraPass::Kind::Dual;
                    m.extra.texture = render::TextureHandle{dp.texture};
                    m.extra.sampler = dp.texture != 0u ? d.sampler_of(dp.filter_address) : render::Sampler{};
                    m.extra.src = dp.src >= 1u && dp.src <= 10u ? static_cast<render::Blend>(dp.src - 1u) : render::Blend::One;
                    m.extra.dst = dp.dst >= 1u && dp.dst <= 10u ? static_cast<render::Blend>(dp.dst - 1u) : render::Blend::One;
                    m.extra.second_uv_set = second_uv;
                    m.extra.alpha_cutoff = dp.has_alpha ? cutoff : 0.0f;
                    ++d.fw_.dual_draws;
                }
                render::Recipe dr = r;
                dr.alpha_cutoff = has_alpha ? cutoff : 0.0f;
                if (g_far_world_xray)
                    dr.depth_test = false;
                if (withheld) {
                    // Diagnostics (SHADOW_FAR_WORLD_REGION=show): what the region rule withholds, magenta, over
                    // everything.
                    m.modulate = true;
                    m.colour = render::Float4{1.0f, 0.0f, 1.0f, 1.0f};
                    dr.depth_test = false;
                }
                d.builder_.draw(render::MeshHandle{rl.mesh}, static_cast<std::uint32_t>(j), m, render::Float3x4{}, dr);
                ++d.fw_.draws;
            }
        };
        const SubmeshDraw draw_submesh{
            *this, c, rl, b, r, cutoff, prelit, modulate, second_uv, colocated || spaced, region_applies, patterned};
        if (!split) {
            for (std::size_t j = 0; j < split_first; ++j)
                draw_submesh(j, false);
        } else {
            // `split` implies `nl` (a cluster was withheld).
            const std::size_t n = rl.materials.size();
            for (std::size_t j = 0; j < split_first; ++j) {
                const std::uint32_t first = nl->piece_first[j], pieces = nl->pieces[j];
                bool cut = false;
                if (pieces != 0u && first >= split_first && first + pieces <= n)
                    for (std::uint32_t k = first; k < first + pieces && !cut; ++k)
                        cut = fw_.cluster_hidden[nl->piece_cluster[k - split_first]] != 0u;
                if (!cut) {
                    draw_submesh(j, false);
                    continue;
                }
                ++fw_.near_split;
                for (std::uint32_t k = first; k < first + pieces; ++k) {
                    if (fw_.cluster_hidden[nl->piece_cluster[k - split_first]] != 0u) {
                        ++fw_.near_hidden;
                        if (g_region_mode == RegionMode::Show)
                            draw_submesh(k, true);
                        continue;
                    }
                    draw_submesh(k, false);
                }
            }
        }
        world_cache_->note_drawn(b, stats_.frames);
        ++fw_.blocks;
    }
}

void RwDriver::far_world_frame(Cpu& c) {
    if (!world_cache_)
        return;
    ::far_world::FrameInput input;
    input.frame = stats_.frames;
    const u32 tbm = c.mem_read32(kBlockManageRegistry);
    const u32 bdt = tbm != 0u ? c.mem_read32(tbm + kTbmBdt) : 0u;
    if (tbm != 0u && bdt != 0u) {
        const u32 count = std::min<u32>(c.mem_read32(bdt + kBdtCount), static_cast<u32>(::far_world::kMaxBlocks));
        char name[kBdtNameBytes + 1u] = {};
        for (u32 i = 0; i < kBdtNameBytes; ++i) {
            name[i] = static_cast<char>(c.mem_read8(bdt + kBdtName + i));
            if (name[i] == '\0')
                break;
        }
        if (tbm != fw_.tbm || bdt != fw_.bdt || count != fw_.records || fw_.stage != name) {
            fw_.override_tap = false;  // the owner's hook reports the new TBlockManage from its next build
            fw_.forced_out.reset();
            fw_.region_gate_ready = false;  // a new stage: no gate until its masks are read
            fw_.point_tap = false;
            fw_.has_mask_point = false;
            fw_.tbm = tbm;
            fw_.bdt = bdt;
            fw_.records = count;
            fw_.stage = name;
            fw_.boxes.clear();
            for (u32 r = 0; r < count; ++r) {
                const u32 rec = bdt + kBdtRecords + kBdtRecordStride * r;
                ::far_world::Box box;
                for (u32 k = 0; k < 3u; ++k) {
                    box.lo[k] = read_f32(c, rec + 4u + 4u * k);
                    box.hi[k] = read_f32(c, rec + 0x10u + 4u * k);
                }
                fw_.boxes.push_back({static_cast<int>(c.mem_read32(rec)), box});
            }
        }
        input.has_stage = !fw_.stage.empty();
        input.stage = fw_.stage;
        input.records = fw_.boxes;
        input.stage_ready = c.mem_read8(tbm + kTbmReadyLatch) != 0u;
    } else {
        fw_.tbm = fw_.bdt = fw_.records = 0u;
        fw_.stage.clear();
    }
    if (!fw_.masks_read)
        far_world_read_guest(c);
    input.current_mask = fw_.current_mask;
    input.either_mask = fw_.either_mask;
    input.guest_drawn = fw_.guest_drawn;
    input.cameras = fw_.cameras;
    // Misses: blocks in a view this frame that the cache does not hold yet (and the guest does not draw).
    for (const ::far_world::BlockInfo& b : world_cache_->blocks()) {
        if (b.state == ::far_world::BlockState::Resident || b.state == ::far_world::BlockState::NoArchive || b.id < 0 ||
            b.id >= ::far_world::kMaxBlocks || fw_.guest_drawn.test(static_cast<std::size_t>(b.id)))
            continue;
        const ::far_world::Box& box = b.has_bounds ? b.bounds : b.region;
        const float centre[3] = {0.5f * (box.lo[0] + box.hi[0]), 0.5f * (box.lo[1] + box.hi[1]),
                                 0.5f * (box.lo[2] + box.hi[2])};
        const float radius = 0.5f * std::sqrt((box.hi[0] - box.lo[0]) * (box.hi[0] - box.lo[0]) +
                                              (box.hi[1] - box.lo[1]) * (box.hi[1] - box.lo[1]) +
                                              (box.hi[2] - box.lo[2]) * (box.hi[2] - box.lo[2]));
        for (const ::far_world::Camera& cam : fw_.cameras)
            if (::far_world::sphere_in_view(cam, centre, radius, 1.1f, nullptr)) {
                ++fw_.misses;
                break;
            }
    }
    world_cache_->note_frame_draws(fw_.blocks, fw_.draws, fw_.misses);
    world_cache_->note_region_frame(fw_.region_hidden, fw_.forced_out_blocks, fw_.colocated_hidden,
                                    fw_.placeless_hidden, fw_.near_split, fw_.near_hidden, fw_.space_hidden);
    world_cache_->update(input);
    {
        std::lock_guard<std::mutex> lock(fw_text_mutex_);
        fw_text_ = world_cache_->summary();
    }
    fw_.cameras.clear();
    fw_.blocks = fw_.draws = fw_.misses = 0u;
    fw_.region_hidden = fw_.forced_out_blocks = 0u;
    fw_.colocated_hidden = fw_.placeless_hidden = 0u;
    fw_.near_split = fw_.near_hidden = 0u;
    fw_.space_hidden = 0u;
    fw_.masks_read = false;
    fw_.last_layer = 99;
    fw_.pending = 0u;
    fw_.done = 0u;
}

void RwDriver::far_world_shutdown() {
    if (!world_cache_)
        return;
    gekko::far_world_hook::land_layer_drawn = nullptr;
    gekko::far_world_hook::mask_overrides = nullptr;
    gekko::far_world_hook::mask_point = nullptr;
    gekko::far_world_hook::point_land_shown = nullptr;
    world_cache_->stop(true);
}

std::string RwDriver::far_world_hud_text() const {
    std::lock_guard<std::mutex> lock(fw_text_mutex_);
    return fw_text_;
}

std::string RwDriver::far_world_report() const {
    if (!world_cache_)
        return {};
    const ::far_world::Telemetry& t = world_cache_->telemetry();
    char line[1600];
    std::snprintf(line, sizeof(line),
                  "[far-world] %s\n[far-world] stages %llu; loads %llu (failures %llu), evictions %llu, worker time "
                  "%.1f ms; draws %llu, misses %llu; textures %llu (names not found %llu); peak resident %.2f MiB; "
                  "collision %s, %zu triangles, %.2f MiB (game-thread wait %.1f ms); layer hooks %llu, layers drawn "
                  "%llu, deferred %llu\n[far-world] region rule: resident foreign triangles %llu, submesh draws "
                  "withheld %llu, force-out block draws withheld %llu, co-located block-layer draws withheld %llu, "
                  "placeless glare draws withheld %llu\n[far-world] V7 never nearer: resident near triangles %llu, "
                  "plain submeshes drawn as pieces %llu, near pieces withheld %llu\n",
                  world_cache_->summary().c_str(), static_cast<unsigned long long>(t.stages),
                  static_cast<unsigned long long>(t.loads_done), static_cast<unsigned long long>(t.load_failures),
                  static_cast<unsigned long long>(t.evictions), t.load_ms_total,
                  static_cast<unsigned long long>(t.draws_total), static_cast<unsigned long long>(t.misses_total),
                  static_cast<unsigned long long>(t.textures), static_cast<unsigned long long>(t.textures_missing),
                  static_cast<double>(t.peak_bytes) / 1048576.0, t.collision_ready ? "published" : "not published",
                  t.collision_triangles, static_cast<double>(t.collision_bytes) / 1048576.0,
                  static_cast<double>(t.collision_wait_us) / 1000.0, static_cast<unsigned long long>(fw_.hooks),
                  static_cast<unsigned long long>(fw_.layers_drawn), static_cast<unsigned long long>(fw_.deferred),
                  static_cast<unsigned long long>(t.foreign_triangles),
                  static_cast<unsigned long long>(t.region_hidden_total),
                  static_cast<unsigned long long>(t.forced_out_total),
                  static_cast<unsigned long long>(t.colocated_hidden_total),
                  static_cast<unsigned long long>(t.placeless_hidden_total),
                  static_cast<unsigned long long>(t.near_triangles),
                  static_cast<unsigned long long>(t.near_split_layers_total),
                  static_cast<unsigned long long>(t.near_hidden_total));
    std::size_t usable = 0;
    for (const FarWorldFrame::AdbFrames& f : fw_.adb_frames)
        usable += f.usable ? 1u : 0u;
    char patterns[200];
    std::snprintf(patterns, sizeof(patterns),
                  "[far-world] FW-T1 patterns: ADBs %zu (%zu with every frame in the dictionary), submesh draws with a "
                  "pattern frame %llu" "\n",
                  fw_.adbs.size(), usable, static_cast<unsigned long long>(fw_.pattern_draws));
    char duals[160];
    std::snprintf(duals, sizeof(duals), "[far-world] FW-T2 dual: submesh draws with the MatFX DUAL second pass %llu" "\n",
                  static_cast<unsigned long long>(fw_.dual_draws));
    char spaces[200];
    std::snprintf(spaces, sizeof(spaces), "[far-world] V8 spaces: %s; block-layer draws withheld as another space %llu" "\n",
                  g_region_mode != RegionMode::Off && g_space_rule ? "on" : "off",
                  static_cast<unsigned long long>(t.space_hidden_total));
    char voids[200];
    std::snprintf(voids, sizeof(voids),
                  "[far-world] V10a void: weight %.3f; additive layer draws scaled beyond the guest far plane %llu" "\n",
                  static_cast<double>(e5_.void_weight()), static_cast<unsigned long long>(fw_.void_scaled_layers));
    return std::string(line) + patterns + duals + spaces + voids;
}

}  // namespace gekko::scaffold
