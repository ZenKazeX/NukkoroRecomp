#pragma once

// The land manager, native (static object 0x80572560, "LandManager.cpp"; RE 03 3.2, 4.2, 5.3, 5.6). 32 block slots
// of 15 display-layer worlds + one collision world, the stage's common texture dictionary (texCM), the `_TEXnn` set
// table, the freeze byte and the render bytes other areas own.
//
// Original rules kept (proven: landstream_reference_tests): 32 slots, the FIRST free slot (state 0) wins, refusal
// when frozen or full, slot index order is the draw order (area 04 walks the slots 0..31), UnloadSlot acts only on
// state 5 and releases per layer animation / world / texture-set reference in that order, then the COLI world;
// UnloadAll leaves in-flight slots (1/2/4) alone - an original bug kept with the erratum off.

#include <array>
#include <cstdint>
#include <functional>

#include "landstream/bdt.h"
#include "landstream/block_manage.h"
#include "landstream/seams.h"

namespace landstream {

inline constexpr int kSlots = 32;
inline constexpr int kLayers = 15;
inline constexpr int kTexSets = 10;  // 0x805742E0 [10] {count, dict}; index 0 unused

// The layer tags in layer-table order (0x8051E328, shared with area 04).
extern const char* const kLayerTags[kLayers];

struct LayerRec {
    WorldHandle world = 0;        // +0
    std::int32_t tex_set = 0;     // +4: 0 = texCM, else the `_TEXnn` set
    // +8 / +0xA. The LayerRec ctor writes {0, -1}, but the land ctor's memset(this, 0, 0x1800) and Request's
    // memset(slot, 0, 0xC0) leave {0, 0}: that is the value UnloadSlot resolves for a layer without a world.
    AnimHandle animation{0, 0};
};

struct LandSlot {
    std::int32_t state = 0;                  // +0: 0 free, 1 loader created, 2 reading, 4 layers in, 5 resident
    std::array<LayerRec, kLayers> layers{};  // +4
    WorldHandle coli = 0;                    // +0xB8
    std::int32_t block = 0;                  // +0xBC: written only by StartLayers (an EMPTY block keeps 0)
};

struct TexSet {
    std::int32_t count = 0;
    DictHandle dict = 0;
};

struct LandManagerErrata {
    // 03 5.6: UnloadAll also releases slots whose loader is still running (their loaders are told to drop the
    // result). Off: the original keeps them (orphan / leak).
    bool unload_all_releases_in_flight = false;
};

class LandManager final : public SlotPool {
public:
    // Called by Request for the loader task it creates (block, slot); the streamer appends the loader to group 10.
    using SpawnLoader = std::function<void(const Bdt& bdt, std::int32_t block, SlotIndex slot)>;
    // Called by UnloadAll (erratum on only) for every in-flight slot it releases.
    using AbandonLoader = std::function<void(SlotIndex slot)>;

    LandManager(ContentApi& content, LandManagerErrata errata = {});

    void set_spawn_loader(SpawnLoader spawn) { spawn_ = std::move(spawn); }
    void set_abandon_loader(AbandonLoader abandon) { abandon_ = std::move(abandon); }

    // ---- SlotPool (Request 0x800462EC, UnloadSlot 0x800473A8, UnloadAll 0x80047338) ------------------------------
    SlotIndex request(const Bdt& bdt, std::int32_t block) override;
    std::int32_t slot_state(SlotIndex slot) const override { return slots_[static_cast<std::size_t>(slot)].state; }
    void unload(SlotIndex slot) override;
    void unload_all() override;

    // LoadTexCM 0x80046BB4 (land, name, member): destroys the old texCM, opens the archive synchronously, loads the
    // named member or else the first member 2..14 whose name contains ".TXD", deletes the archive, stores the
    // dictionary, applies filter mode 6 (also to 0). Returns dict != 0.
    bool load_texcm(ArchiveApi& archives, const char* name, const char* member);

    // Stage init 0x800460C0 (this area's part): unfreeze, COLI debug draw off, fog enable off. The LandDispManager
    // tasks it also creates are area 04's (landdisp).
    void stage_init() noexcept { frozen_ = 0; coli_debug_ = 0; fog_enable_ = 0; }

    // ---- state --------------------------------------------------------------------------------------------------------
    const std::array<LandSlot, kSlots>& slots() const noexcept { return slots_; }
    LandSlot& slot(SlotIndex s) noexcept { return slots_[static_cast<std::size_t>(s)]; }
    std::array<TexSet, kTexSets>& tex_sets() noexcept { return tex_sets_; }  // zeroed once, by the ctor
    DictHandle texcm() const noexcept { return texcm_; }                     // +0x1804
    void set_texcm(DictHandle dict) noexcept { texcm_ = dict; }             // mirroring a guest object (tests)
    void set_frozen(std::uint8_t v) noexcept { frozen_ = v; }               // +0x1810 (0x80204E0C, 0x80205E90)
    std::uint8_t frozen() const noexcept { return frozen_; }
    std::uint8_t coli_debug() const noexcept { return coli_debug_; }        // +0x1808 (read by area 04)
    std::uint8_t& fog_enable() noexcept { return fog_enable_; }             // +0x1809 (written by area 05)
    std::uint8_t& pause_mirror() noexcept { return pause_mirror_; }         // +0x180A (no reader)
    float& stage_float() noexcept { return stage_float_; }                  // +0x180C (no reader)
    ContentApi& content() noexcept { return content_; }

private:
    ContentApi& content_;
    LandManagerErrata errata_;
    SpawnLoader spawn_;
    AbandonLoader abandon_;
    std::array<LandSlot, kSlots> slots_{};
    std::array<TexSet, kTexSets> tex_sets_{};
    DictHandle texcm_ = 0;
    std::uint8_t coli_debug_ = 0, fog_enable_ = 0, pause_mirror_ = 1, frozen_ = 0;
    float stage_float_ = -7.0f;  // [r2-0x7AAC] = 0x805F2CD4
};

}  // namespace landstream
