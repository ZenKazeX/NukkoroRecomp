#pragma once

// LandALoadMananger (sic), native: the per-block loader task (0xD8 bytes in the guest, group 10, appended after
// TBlockManage; exec 0x800466B4, jump table 0x8051E4C4; RE 03 3.2, 4.3, 5.5, 5.6). One state transition per exec
// (2 and 8 do all their work in one exec), the slot states 1 -> 2 -> 4 -> 5, the member selection rules, the
// callbacks, and the destruction of the archives only when the task is deleted - all as the original
// (landstream_reference_tests).
//
// States: 0/4/9/0xB wait for a callback, 1 -> 6 (same exec), 6 open, 7 wait for the archive, 2 `_TEX` scan, 3 TEX
// archive wait, 5 TEX done, 8 start the layer loads, 0xA the collision load, 0xC kill.

#include <array>
#include <cstdint>
#include <memory>
#include <string>

#include "landstream/bdt.h"
#include "landstream/land_manager.h"
#include "landstream/seams.h"

namespace landstream {

class LandLoader : public std::enable_shared_from_this<LandLoader> {
public:
    // ctor 0x80046AF0 (this, parent, bdt, b, slot): path "%s/%s_%02d.one", stage name copy, slot state 1, busy
    // registry add. Create through make() so the callbacks can hold the loader weakly.
    static std::shared_ptr<LandLoader> make(LandManager& land, ArchiveApi& archives, const Bdt& bdt,
                                            std::int32_t block, SlotIndex slot);
    LandLoader(LandManager& land, ArchiveApi& archives, const Bdt& bdt, std::int32_t block, SlotIndex slot);
    ~LandLoader();  // dtor 0x80046A60: block archive, TEX archive destroyed; busy registry remove

    void exec();  // 0x800466B4
    bool killed() const noexcept { return killed_; }  // task flag bit 0 (state 0xC)
    // Erratum release (LandManager::unload_all with unload_all_releases_in_flight): the slot is no longer ours.
    // The loader is deleted at its next visit; callbacks still in flight then drop their results.
    void abandon() noexcept { abandoned_ = true; killed_ = true; state_ = 0; }

    // The callbacks (they run in group 0 of a later pass, from the archives piece's member jobs).
    void on_layer_loaded(int layer, WorldHandle world);  // 0x80046438
    void on_coli_loaded(WorldHandle world);              // 0x80046418
    void on_dict_loaded(DictHandle dict);                // 0x800463A8

    // state (guest field)
    std::int32_t state() const noexcept { return state_; }             // +0xB4
    std::int32_t cursor() const noexcept { return cursor_; }           // +0xB8
    std::int32_t tex_set() const noexcept { return tex_set_; }         // +0xBC
    std::int32_t block() const noexcept { return block_; }             // +0xC0
    SlotIndex slot() const noexcept { return slot_; }                  // +0xA8
    ArchiveHandle archive() const noexcept { return archive_; }        // +0xAC
    ArchiveHandle tex_archive() const noexcept { return tex_archive_; }  // +0xB0
    const std::string& path() const noexcept { return path_; }         // +0x68
    const std::string& stage() const noexcept { return stage_; }       // +0x28
    const std::array<std::uint8_t, kLayers>& pending() const noexcept { return pending_; }  // +0xC4

    // For the oracle tests: set the state fields at once.
    void load_fields(std::int32_t state, std::int32_t cursor, std::int32_t tex_set, ArchiveHandle archive,
                     ArchiveHandle tex_archive);

private:
    bool start_layers();  // 0x8004652C
    LandSlot* slot_ptr() noexcept;
    std::int32_t tex_digits(const char* name) const;  // "_TEX" + two digits, unchecked

    LandManager& land_;
    ArchiveApi& archives_;
    ContentApi& content_;
    std::string stage_;   // char[0x40]
    std::string path_;    // char[0x40]
    SlotIndex slot_;
    ArchiveHandle archive_ = 0, tex_archive_ = 0;
    std::int32_t state_ = 1, cursor_ = 2, tex_set_ = 0, block_;
    std::array<std::uint8_t, kLayers> pending_{};
    bool killed_ = false;
    bool abandoned_ = false;
};

// The TEX archive name the original MEANT: "%s/%s_TEX%02d.one" with the stage twice. The original passes only the
// stage and n (0x80046870..0x80046884), so its second %s dereferences the integer n - a bad pointer on hardware;
// only the test stage stg9900 has `_TEX` members (RE 03 5.6). Native contract: the intended name.
std::string tex_set_path(const std::string& stage, std::int32_t n);

}  // namespace landstream
