// Set objects: the native model. Contract: include/setobj/set_objects.h, docs/distance-streaming/setobj/README.md.

#include "setobj/set_objects.h"

#include <cstdio>

namespace setobj {

namespace {

u32 le32(const u8* p) noexcept {
    return static_cast<u32>(p[0]) | (static_cast<u32>(p[1]) << 8) | (static_cast<u32>(p[2]) << 16) |
           (static_cast<u32>(p[3]) << 24);
}
u16 le16(const u8* p) noexcept { return static_cast<u16>(p[0] | (p[1] << 8)); }
float lef32(const u8* p) noexcept {
    const u32 bits = le32(p);
    float f;
    std::memcpy(&f, &bits, sizeof f);
    return f;
}

}  // namespace

bool parse_layout(std::span<const u8> bytes, LayoutFile& out, std::string& error) {
    out = LayoutFile{};
    // 0x800450C4 returns 0 for a file it cannot read; the loader then adds nothing (beq 0x800CB1D0).
    if (bytes.empty()) {
        error = "no file";
        return false;
    }
    // strncmp(file, "sky2", 4) (0x800CB1E4): a mismatch frees the file and adds nothing.
    if (bytes.size() < 4 || std::memcmp(bytes.data(), "sky2", 4) != 0) {
        error = "bad magic";
        return false;
    }
    if (bytes.size() < kLayoutHeaderBytes) {
        error = "short header";
        return false;
    }
    const u64 count = le32(bytes.data() + 4);
    const u64 misc_bytes = le32(bytes.data() + 8);
    const u64 misc_at = kLayoutHeaderBytes + count * kLayoutEntryBytes;
    // The original trusts the header; a native reader does not read past the file.
    if (misc_at > bytes.size() || misc_bytes > bytes.size() - misc_at) {
        error = "header sizes exceed the file";
        return false;
    }
    out.entries.resize(static_cast<std::size_t>(count));
    const u8* p = bytes.data() + kLayoutHeaderBytes;
    // Swap format "ffffffiisccii" (0x804B7768): six floats, two words, a halfword, two bytes, two words.
    u64 cursor_words = 0;
    for (auto& e : out.entries) {
        e.position = {lef32(p + 0x00), lef32(p + 0x04), lef32(p + 0x08)};
        e.rotation_degrees = {lef32(p + 0x0C), lef32(p + 0x10), lef32(p + 0x14)};
        e.flags = le32(p + 0x18);
        e.saved = le32(p + 0x1C);
        e.class_id = le16(p + 0x20);
        e.link = p[0x22];
        e.range = p[0x23];
        e.misc_size = le32(p + 0x24);
        e.misc_pointer = le32(p + 0x28);
        // The loader's word cursor: misc_size / 4 per entry, signed division toward zero.
        e.misc_offset = static_cast<std::size_t>(cursor_words * 4u);
        cursor_words += static_cast<u64>(static_cast<s32>(e.misc_size) / 4);
        p += kLayoutEntryBytes;
    }
    // Misc: copied as M bytes, swapped as (M + 3) / 4 words (0x80043D34).
    out.misc_bytes = static_cast<std::size_t>(misc_bytes);
    out.misc.resize(static_cast<std::size_t>((misc_bytes + 3u) / 4u));
    const u8* m = bytes.data() + misc_at;
    for (std::size_t i = 0; i < out.misc.size(); ++i) {
        u8 word[4] = {0, 0, 0, 0};
        for (std::size_t b = 0; b < 4 && i * 4 + b < misc_bytes; ++b) word[b] = m[i * 4 + b];
        out.misc[i] = le32(word);
    }
    return true;
}

LayerStamp layer_stamp(LayerKind kind) noexcept {
    switch (kind) {
        case LayerKind::Cmn: return {0u, 0u};  // loaded by Layout_LoadFile directly: authored bits kept
        case LayerKind::Nrm: return {0x2000u, 0xD000u};  // 0x800CBD10 / 0x800CBD14
        case LayerKind::Hrd: return {0x4000u, 0xB000u};  // 0x800CBCE4 / 0x800CBCE8
        case LayerKind::Ds1: return {0x8000u, 0x7000u};  // 0x800CBD3C / 0x800CBD38
    }
    return {};
}

std::string layout_path(LayerKind kind, int stage_number) {
    const char* suffix = kind == LayerKind::Cmn ? "cmn" : kind == LayerKind::Nrm ? "nrm" : kind == LayerKind::Hrd ? "hrd" : "ds1";
    char text[64];
    std::snprintf(text, sizeof text, "stg%04d/stg%04d_%s.dat", stage_number, stage_number, suffix);
    return text;
}

bool parse_setid(std::span<const u8> bytes, std::vector<SetIdRecord>& out, std::string& error) {
    out.clear();
    if (bytes.size() < 8) {
        error = "short setid";
        return false;
    }
    const u64 count = le32(bytes.data() + 4);
    if (count * 12u > bytes.size() - 8u) {
        error = "setid count exceeds the file";
        return false;
    }
    out.resize(static_cast<std::size_t>(count));
    for (std::size_t i = 0; i < out.size(); ++i) {
        const u8* r = bytes.data() + 8 + i * 12;
        out[i] = {le32(r), le32(r + 4), le32(r + 8)};
    }
    return true;
}

// 0x800CA828..0x800CA858, operation for operation (32-bit two's complement).
StageBit stage_bit(s32 stage_index) noexcept {
    const u32 idx = static_cast<u32>(stage_index);
    const u32 sign = idx >> 31;                       // srwi r6, r5, 31
    u32 t = (idx << 27) - sign;                       // slwi r0, r5, 27; subf r0, r6, r0
    t = (t << 5) | (t >> 27);                         // rotlwi r0, r0, 5
    t = t + sign;                                     // add r0, r0, r6  (= stage_index mod 32, C remainder)
    const u32 shift = (0x1Fu - t) & 0x3Fu;            // subfic r7, r0, 0x1F; slw uses the low 6 bits
    StageBit bit;
    bit.mask = shift >= 32u ? 0u : (1u << shift);
    // srawi r0, r5, 5; addze r0, r0: division by 32 toward zero; slwi 2.
    bit.word_offset = (stage_index / 32) * 4;
    return bit;
}

bool record_has_stage(const SetIdRecord& record, s32 stage_index) noexcept {
    const StageBit bit = stage_bit(stage_index);
    if (bit.word_offset == 0) return (record.mask_hi & bit.mask) != 0u;
    if (bit.word_offset == 4) return (record.mask_lo & bit.mask) != 0u;
    return false;  // the original reads past the record (another record's words); a native record has none
}

std::size_t ClassRegistry::add(ClassInfo info) {
    const std::size_t index = classes_.size();
    first_.try_emplace(info.id, index);
    classes_.push_back(std::move(info));
    return index;
}

std::optional<std::size_t> ClassRegistry::index_of(u16 id) const noexcept {
    const auto it = first_.find(id);
    if (it == first_.end()) return std::nullopt;
    return it->second;
}

const ClassInfo* ClassRegistry::find(u16 id) const noexcept {
    const auto index = index_of(id);
    return index ? &classes_[*index] : nullptr;
}

bool ClassRegistry::mark_used(std::span<const SetIdRecord> records, s32 stage_index) {
    if (records.empty()) return false;
    for (auto& c : classes_) c.used = false;
    for (const auto& r : records) {
        if (!record_has_stage(r, stage_index)) continue;
        // The original compares the record's whole class word with the factory's u16 id: a word above 0xFFFF matches
        // nothing.
        if (r.class_id > 0xFFFFu) continue;
        if (const auto index = index_of(static_cast<u16>(r.class_id))) classes_[*index].used = true;
    }
    return true;
}

void ClassRegistry::clear() {
    classes_.clear();
    first_.clear();
}

}  // namespace setobj
