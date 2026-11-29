#pragma once

// setid.bin: which object types a stage uses (docs/distance-streaming/stageload/README.md, "setid.bin").
//
// File (3,632 bytes on the disc, little-endian): u32 0, u32 count (302), then count records {u32 type id, u32 w0,
// u32 w1}. The guest loader 0x800CB044 reads the whole file (0x800450C4), swaps the header (0x800CB728), copies the
// records into RwMalloc(count * 0xC, hint 2) and swaps each record's three words (0x800CB6EC). A type is used on
// stage-table index i when bit (0x80000000 >> (i % 32)) of word i / 32 is set (0x800CA7F0, which marks bit 0 of the
// type descriptor's byte +0x1B). The marker types "...Start" / "...End" carry their own bits (RE 06, setid_by_stage).
//
// This is the native parser and predicate for host use (manifests, prefetch, tools); the guest-memory form of
// 0x800CA7F0 is the guest owner in stageload/guest_owners.h, proven against the original.

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace stageload {

struct SetIdRecord {
    std::uint32_t type = 0;   // object type id (descriptor +0x18, u16 compare)
    std::uint32_t words[2] = {0, 0};
};

/// The bit test of 0x800CA7F0 for one record, with the original's arithmetic for any int index: word index truncated
/// toward zero, bit = 1 << (31 - i % 32) with PowerPC slw (a shift of 32..63 gives 0). Indices outside 0..63 read
/// outside the two words in the original; here they give false.
bool setid_bit(const SetIdRecord& record, int stage_index) noexcept;

class SetIdTable {
public:
    /// Parses the file image (little-endian). nullopt when the header is short or the count does not fit.
    static std::optional<SetIdTable> parse(std::span<const std::uint8_t> file);

    std::span<const SetIdRecord> records() const noexcept { return records_; }
    /// The type ids used on a stage, in file order (what the preload pass 0x800CA780 then visits by descriptor order).
    std::vector<std::uint32_t> used_types(int stage_index) const;
    bool uses(std::uint32_t type, int stage_index) const noexcept;

private:
    std::vector<SetIdRecord> records_;
};

}  // namespace stageload
