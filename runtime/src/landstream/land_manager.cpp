#include "landstream/land_manager.h"

#include <cstring>

namespace landstream {

// Dumped from the layer table 0x8051E328 (+0 tag pointers; RE 03 4.2).
const char* const kLayerTags[kLayers] = {"_N_", "_D_", "_OS_", "_OSL_", "_O_", "_OW_", "_OL_", "_P_",
                                         "_AF_", "_A_", "_AL_", "_K_", "_M_", "_G_", "_GL_"};

namespace {
constexpr int kLineTexCM = 0x311, kLineLayerWorld = 0x12C, kLineTexSet = 0x323, kLineColi = 0x139;
}  // namespace

LandManager::LandManager(ContentApi& content, LandManagerErrata errata) : content_(content), errata_(errata) {
    // ctor 0x80047618: slots zeroed (memset(this, 0, 0x1800) after the array ctor), texCM 0, +0x180C = -7.0,
    // freeze 0, TEX table zeroed (once per boot), COLI debug 0, pause mirror 1. CreateLayerWorlds (the 15 object
    // worlds of the layer table) is area 04's.
}

SlotIndex LandManager::request(const Bdt& bdt, std::int32_t block) {
    if (frozen_ != 0) return kNoSlot;  // 0x80046304
    for (int s = 0; s < kSlots; ++s) {
        LandSlot& slot = slots_[static_cast<std::size_t>(s)];
        if (slot.state != 0) continue;
        slot = LandSlot{};  // memset(slot, 0, 0xC0)
        // new(0xD8) + LandALoadMananger ctor under group 10: the ctor sets slot.state = 1. The allocation cannot
        // fail natively (in the original a failure returns this slot with state 0).
        if (spawn_) spawn_(bdt, block, s);
        return s;
    }
    return kNoSlot;
}

void LandManager::unload(SlotIndex index) {
    LandSlot& slot = slots_[static_cast<std::size_t>(index)];
    if (slot.state != 5) return;  // 0x800473C4: in-flight slots are never released here
    for (LayerRec& rec : slot.layers) {
        if (content_.animation_live(rec.animation)) content_.unregister_animation(rec.animation);
        if (rec.world != 0) {
            content_.destroy_world(rec.world, kLineLayerWorld);
            rec.world = 0;
        }
        const std::int32_t n = rec.tex_set;
        // 0x80047428: n is not range-checked in the original (input domain here: 0..9).
        if (n != 0 && n > 0 && n < kTexSets) {
            TexSet& set = tex_sets_[static_cast<std::size_t>(n)];
            if (set.count != 0) {
                set.count = set.count - 1;
                if (set.count == 0) {
                    if (set.dict != 0) content_.destroy_dict(set.dict, kLineTexSet);
                    set.dict = 0;
                }
            }
        }
        // LayerRec +4 (tex set) and +8 (animation handle) are not cleared.
    }
    if (slot.coli != 0) {
        content_.destroy_world(slot.coli, kLineColi);
        slot.coli = 0;
    }
    slot.state = 0;  // +0xBC (block id) is not cleared
}

void LandManager::unload_all() {
    for (int s = 0; s < kSlots; ++s) {
        LandSlot& slot = slots_[static_cast<std::size_t>(s)];
        if (errata_.unload_all_releases_in_flight && slot.state != 0 && slot.state != 5) {
            if (abandon_) abandon_(s);
            slot.state = 5;  // released below like a resident slot (whatever arrived so far)
        }
        unload(s);
    }
    if (texcm_ != 0) {
        content_.destroy_dict(texcm_, kLineTexCM);
        texcm_ = 0;
    }
}

bool LandManager::load_texcm(ArchiveApi& archives, const char* name, const char* member) {
    if (texcm_ != 0) {
        content_.destroy_dict(texcm_, kLineTexCM);
        texcm_ = 0;
    }
    DictHandle dict = 0;
    const ArchiveHandle archive = archives.create(name);
    if (archive != 0) {
        if (member) {
            dict = archives.load_dict_sync(archive, archives.find_member_named(archive, member));
        } else {
            for (std::int32_t i = 2; i < 15; ++i) {
                const char* n = archives.member_name(archive, i);
                if (!n) break;
                if (std::strstr(n, ".TXD")) {
                    dict = archives.load_dict_sync(archive, i);
                    break;
                }
            }
        }
        archives.destroy(archive);
    }
    texcm_ = dict;
    content_.filter_texcm(texcm_);
    return texcm_ != 0;
}

}  // namespace landstream
