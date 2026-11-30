#include "landstream/land_loader.h"

#include <cstdio>
#include <cstring>

namespace landstream {

std::string tex_set_path(const std::string& stage, std::int32_t n) {
    char buffer[0x60];
    std::snprintf(buffer, sizeof buffer, "%s/%s_TEX%02d.one", stage.c_str(), stage.c_str(), static_cast<int>(n));
    return buffer;
}

std::shared_ptr<LandLoader> LandLoader::make(LandManager& land, ArchiveApi& archives, const Bdt& bdt,
                                             std::int32_t block, SlotIndex slot) {
    return std::make_shared<LandLoader>(land, archives, bdt, block, slot);
}

LandLoader::LandLoader(LandManager& land, ArchiveApi& archives, const Bdt& bdt, std::int32_t block, SlotIndex slot)
    : land_(land), archives_(archives), content_(land.content()), stage_(bdt.c_name()),
      path_(block_path(bdt.c_name(), block)), slot_(slot), block_(block) {
    // 0x80046B54..0x80046B98: +0xA8 slot, +0xB4 = 1, slot.state = 1, archives 0, cursor 2, TEX set 0, block id;
    // busy registry add.
    land_.slot(slot_).state = 1;
    content_.busy_add(this);
}

LandLoader::~LandLoader() {
    // 0x80046A88..0x80046AB8: the archives (and so the block's file buffer) live until the task is deleted.
    if (archive_ != 0) archives_.destroy(archive_);
    if (tex_archive_ != 0) archives_.destroy(tex_archive_);
    content_.busy_remove(this);
}

LandSlot* LandLoader::slot_ptr() noexcept { return abandoned_ ? nullptr : &land_.slot(slot_); }

void LandLoader::load_fields(std::int32_t state, std::int32_t cursor, std::int32_t tex_set, ArchiveHandle archive,
                             ArchiveHandle tex_archive) {
    state_ = state;
    cursor_ = cursor;
    tex_set_ = tex_set;
    archive_ = archive;
    tex_archive_ = tex_archive;
}

std::int32_t LandLoader::tex_digits(const char* name) const {
    // 0x800467C4..0x800467F8 / 0x800465B0..0x800465E4: strstr(name, "_TEX"), then two signed chars after the tag
    // as (c0 - '0') * 10 + c1 - '0' - no digit check, no range check.
    const char* p = std::strstr(name, "_TEX");
    if (!p) return 0;
    const std::size_t tag = std::strlen("_TEX");
    const signed char c0 = static_cast<signed char>(p[tag]);
    const signed char c1 = c0 == 0 ? 0 : static_cast<signed char>(p[tag + 1]);  // input domain: NUL-padded names
    return (c0 - '0') * 10 + c1 - '0';
}

void LandLoader::exec() {
    const std::uint32_t state = static_cast<std::uint32_t>(state_);
    if (state > 0xC) return;  // 0x800466CC `cmplwi 0xC; bgt`
    std::array<TexSet, kTexSets>& table = land_.tex_sets();
    switch (state) {
    case 1:
        state_ = 6;
        [[fallthrough]];
    case 6: {
        if (LandSlot* s = slot_ptr()) s->state = 2;
        archive_ = archives_.create(nullptr);
        if (archive_ == 0) {  // allocation failure: the slot stays 2 forever (unreachable natively)
            state_ = 0xC;
            break;
        }
        if (archives_.open_async(archive_, path_.c_str())) {
            state_ = 7;
        } else {  // not in the baked file table (or busy): an EMPTY resident block
            if (LandSlot* s = slot_ptr()) s->state = 5;
            state_ = 0xC;
        }
        break;
    }
    case 7:
        if (archives_.ready(archive_)) state_ = 2;
        break;
    case 2: {
        const std::int32_t count = archives_.member_count(archive_);
        while (cursor_ < count + 2) {
            const std::int32_t n = tex_digits(archives_.member_name(archive_, cursor_));
            tex_set_ = n;
            cursor_ = cursor_ + 1;
            if (n == 0) continue;
            // Input domain: n in 1..9 (the original indexes the 10-entry table unchecked).
            if (n < 0 || n >= kTexSets) continue;  // outside the input domain (the original indexes past the table)
            TexSet& set = table[static_cast<std::size_t>(n)];
            if (set.count == 0) {
                tex_archive_ = archives_.create(nullptr);
                if (tex_archive_ == 0) continue;  // allocation failure: the set is skipped silently
                if (archives_.open_async(tex_archive_, tex_set_path(stage_, n).c_str())) {
                    state_ = 3;
                    return;
                }
                archives_.destroy(tex_archive_);
                tex_archive_ = 0;
            } else {
                set.count = set.count + 1;
            }
        }
        state_ = 8;
        break;
    }
    case 3: {
        if (!archives_.ready(tex_archive_)) break;
        const std::int32_t n = tex_set_;
        const DictHandle have = (n > 0 && n < kTexSets) ? table[static_cast<std::size_t>(n)].dict : 0;
        if (have == 0) {
            std::weak_ptr<LandLoader> self = weak_from_this();
            ContentApi* content = &content_;
            archives_.load_dict_async(tex_archive_, 2, [self, content](DictHandle dict) {
                if (auto loader = self.lock()) loader->on_dict_loaded(dict);
                else if (dict != 0) content->destroy_dict(dict, 0);  // loader deleted: drop the result
            });
        }
        // A set already present (a second loader of the same set): no callback will come - stuck in 4 (03 5.6).
        state_ = 4;
        break;
    }
    case 5:
        archives_.destroy(tex_archive_);
        tex_archive_ = 0;
        state_ = 2;
        break;
    case 8:
        state_ = start_layers() ? 9 : 0xA;
        break;
    case 0xA: {
        const std::int32_t index = archives_.find_member(archive_, "_COLI", 2);
        if (index > 0) {
            std::weak_ptr<LandLoader> self = weak_from_this();
            ContentApi* content = &content_;
            archives_.load_world_async(archive_, index, [self, content](WorldHandle world) {
                if (auto loader = self.lock()) loader->on_coli_loaded(world);
                else if (world != 0) content->destroy_world(world, 0);  // loader deleted: drop the result
            });
            state_ = 0xB;
        } else {
            if (LandSlot* s = slot_ptr()) s->state = 5;
            state_ = 0xC;
        }
        break;
    }
    case 0xC:
        state_ = 0;
        killed_ = true;
        break;
    default:  // 0, 4, 9, 0xB: waiting for a callback
        break;
    }
}

bool LandLoader::start_layers() {
    // 0x8004652C: pending[] cleared; per layer the first member >= 2 containing the tag; its `_TEXnn` digits select
    // the dictionary made current (texCM for 0, the set's for 1..9, none otherwise); one asynchronous world load per
    // layer; then the slot's block id. Returns whether any layer load was started.
    pending_.fill(0);
    bool any = false;
    LandSlot* slot = slot_ptr();
    for (int layer = 0; layer < kLayers; ++layer) {
        const std::int32_t index = archives_.find_member(archive_, kLayerTags[layer], 2);
        if (index <= 0) continue;
        const std::int32_t n = tex_digits(archives_.member_name(archive_, index));
        if (slot) slot->layers[static_cast<std::size_t>(layer)].tex_set = n;
        if (n != 0) {
            const DictHandle dict = (n > 0 && n < kTexSets) ? land_.tex_sets()[static_cast<std::size_t>(n)].dict : 0;
            content_.set_current_dict(dict);
        } else {
            content_.set_current_dict(land_.texcm());
        }
        pending_[static_cast<std::size_t>(layer)] = 1;
        std::weak_ptr<LandLoader> self = weak_from_this();
        ContentApi* content = &content_;
        archives_.load_world_async(archive_, index, [self, content, layer](WorldHandle world) {
            if (auto loader = self.lock()) loader->on_layer_loaded(layer, world);
            else if (world != 0) content->destroy_world(world, 0);  // loader deleted: drop the result
        });
        any = true;
    }
    if (slot) slot->block = block_;  // 0x80046698: the only writer of +0xBC
    return any;
}

void LandLoader::on_layer_loaded(int layer, WorldHandle world) {
    LandSlot* slot = slot_ptr();
    if (!slot) {  // erratum release: the slot is gone; drop the world
        if (world != 0) content_.destroy_world(world, 0);
        return;
    }
    LayerRec& rec = slot->layers[static_cast<std::size_t>(layer)];
    rec.world = world;
    if (rec.world != 0) {
        rec.animation = content_.register_animation(rec.world, path_.c_str());
        content_.prepare_world(rec.world);
    }
    pending_[static_cast<std::size_t>(layer)] = 0;
    for (const std::uint8_t p : pending_)
        if (p != 0) return;
    slot->state = 4;
    state_ = 0xA;
}

void LandLoader::on_coli_loaded(WorldHandle world) {
    LandSlot* slot = slot_ptr();
    if (!slot) {
        if (world != 0) content_.destroy_world(world, 0);
        state_ = 0xC;
        return;
    }
    slot->coli = world;
    slot->state = 5;
    state_ = 0xC;
}

void LandLoader::on_dict_loaded(DictHandle dict) {
    // 0x800463A8: n = +0xBC unchecked (input domain 0..9; outside it the original writes past the table).
    if (tex_set_ < 0 || tex_set_ >= kTexSets) { state_ = 5; return; }
    TexSet& set = land_.tex_sets()[static_cast<std::size_t>(tex_set_)];
    set.dict = dict;
    set.count = set.count + 1;
    state_ = 5;
}

}  // namespace landstream
