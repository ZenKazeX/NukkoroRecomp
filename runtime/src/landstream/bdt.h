#pragma once

// The stage's block table, STGnnnn.BDT (member of stgNNNN_dat.one; RE 03 10.1), and the baked disc file table
// (0x8053F638, RE 03 8). Both are plain data readers: no guest memory, no host file system.

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace landstream {

inline constexpr int kBlocks = 168;  // TBlockManage's per-block arrays (0x8003AC20 clamp, loops 0x8003A820..)

struct Vec3 {
    float x = 0.0f, y = 0.0f, z = 0.0f;
};

struct BdtRecord {
    std::int32_t block = 0;         // +0: the block id (unchecked by the original; shipped max 98)
    float min[3] = {0, 0, 0};       // +4: inclusive
    float max[3] = {0, 0, 0};       // +0x10: exclusive
    std::uint32_t word1c = 0;       // +0x1C: 80 in every shipped record; read by no code
};

// What SetBDT 0x8003AB90 leaves in the guest after its in-place byte swap: the name, the count clamped to 168 AFTER
// the swap loop, and the records in file order.
struct Bdt {
    std::array<char, 0x40> name{};  // "stg0100", NUL-padded: both %s of the block, TEX and texCM file names
    std::int32_t count = 0;         // as stored: min(file count, 168) when the file count is >= 168, else unchanged
    std::vector<BdtRecord> records; // the first max(count, 0) records
    const char* c_name() const noexcept { return name.data(); }
};

// Reads the file's little-endian bytes. Fails (nullopt) when the bytes are shorter than the header or than the
// records the (clamped) count names, or when a record's block id is outside 0..167 - inputs on which the original
// writes outside TBlockManage's arrays (0x8003A948 indexes +0x2E8 / the mask with it unchecked); no shipped BDT has
// one (RE 03 9: max id 98).
std::optional<Bdt> parse_bdt(std::span<const std::uint8_t> bytes);
// "%s/%s_texCM.one" with the BDT name twice (fmt 0x804AC2CC; SetBDT 0x8003AC30..0x8003AC48).
std::string texcm_path(const Bdt& bdt);
// "%s/%s_%02d.one" with the name twice and the block id (fmt 0x804ACAD0; LandALoadMananger ctor 0x80046B44).
std::string block_path(const char* stage, std::int32_t block);

// The baked disc file table and its lookup 0x801E2A28 (the "exists" gate every asynchronous read passes, 08).
// Built from the DOL's own table (3,614 sorted, upper-case names), never from the host file system.
class FileTable {
public:
    // The names in table order (as in the DOL).
    explicit FileTable(std::vector<std::string> names);
    // 0x801E2A28: upper-case a..z, '\\' -> '/', then a strcmp scan over the range of the first character's letter
    // (index built as 0x801E2B88 builds it). Input domain: names shorter than 128 bytes whose first byte (after
    // case mapping) is not in 0x5B..0x7F; for those first bytes the original reads its range from memory after the
    // 27-word index (0x80584BCC..), which this returns as "absent".
    bool exists(std::string_view name) const;
    // The per-letter index 0x80584B60: [k] = first entry whose name starts with 'A'+k, missing letters take the next
    // letter's start, [26] = the entry count.
    const std::array<std::int32_t, 27>& index() const noexcept { return index_; }
    const std::vector<std::string>& names() const noexcept { return names_; }

private:
    std::vector<std::string> names_;
    std::array<std::int32_t, 27> index_{};
};

}  // namespace landstream
