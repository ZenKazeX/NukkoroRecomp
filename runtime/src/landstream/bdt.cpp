#include "landstream/bdt.h"

#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstring>

namespace landstream {

namespace {

std::uint32_t le32(const std::uint8_t* p) noexcept {
    return std::uint32_t{p[0]} | (std::uint32_t{p[1]} << 8) | (std::uint32_t{p[2]} << 16) | (std::uint32_t{p[3]} << 24);
}

}  // namespace

std::optional<Bdt> parse_bdt(std::span<const std::uint8_t> bytes) {
    constexpr std::size_t kHeader = 0x44, kRecord = 0x20;
    if (bytes.size() < kHeader) return std::nullopt;
    Bdt bdt;
    std::memcpy(bdt.name.data(), bytes.data(), bdt.name.size());
    // SetBDT swaps the count, swaps `count` records (re-reading the swapped count each iteration), and only then
    // clamps the stored count to 168 (0x8003AC20). Records past 168 are swapped but never read again.
    std::int32_t count = static_cast<std::int32_t>(le32(bytes.data() + 0x40));
    if (count >= kBlocks) count = kBlocks;
    bdt.count = count;
    const std::size_t used = count > 0 ? static_cast<std::size_t>(count) : 0u;
    if (bytes.size() < kHeader + used * kRecord) return std::nullopt;
    bdt.records.resize(used);
    for (std::size_t r = 0; r < used; ++r) {
        const std::uint8_t* p = bytes.data() + kHeader + r * kRecord;
        BdtRecord& rec = bdt.records[r];
        rec.block = static_cast<std::int32_t>(le32(p));
        if (rec.block < 0 || rec.block >= kBlocks) return std::nullopt;
        for (int k = 0; k < 3; ++k) {
            rec.min[k] = std::bit_cast<float>(le32(p + 4 + 4 * k));
            rec.max[k] = std::bit_cast<float>(le32(p + 0x10 + 4 * k));
        }
        rec.word1c = le32(p + 0x1C);
    }
    return bdt;
}

std::string texcm_path(const Bdt& bdt) {
    char buffer[0x60];
    std::snprintf(buffer, sizeof buffer, "%s/%s_texCM.one", bdt.c_name(), bdt.c_name());
    return buffer;
}

std::string block_path(const char* stage, std::int32_t block) {
    char buffer[0x60];
    std::snprintf(buffer, sizeof buffer, "%s/%s_%02d.one", stage, stage, static_cast<int>(block));
    return buffer;
}

FileTable::FileTable(std::vector<std::string> names) : names_(std::move(names)) {
    // 0x801E2B88: memset(index, 0xFF, 0x6C); entries from last to first: a first byte 'A'..'Z' (signed compare)
    // stores its entry index, so each letter ends with its FIRST entry; [26] = count; then from 25 down to 0 a
    // negative entry takes the next one.
    index_.fill(-1);
    const std::int32_t count = static_cast<std::int32_t>(names_.size());
    for (std::int32_t i = count - 1; i >= 0; --i) {
        const signed char c = names_[static_cast<std::size_t>(i)].empty()
                                  ? 0
                                  : static_cast<signed char>(names_[static_cast<std::size_t>(i)][0]);
        if (c >= 'A' && c <= 'Z') index_[static_cast<std::size_t>(c - 'A')] = i;
    }
    index_[26] = count;
    for (int k = 25; k >= 0; --k)
        if (index_[static_cast<std::size_t>(k)] < 0) index_[static_cast<std::size_t>(k)] = index_[static_cast<std::size_t>(k) + 1];
}

bool FileTable::exists(std::string_view name) const {
    // 0x801E2A48..0x801E2AAC: at most 128 bytes, copied with the case / separator mapping until a copied NUL.
    char buffer[129] = {};
    std::size_t n = 0;
    for (; n < 128; ++n) {
        const signed char c = n < name.size() ? static_cast<signed char>(name[n]) : 0;
        char out = static_cast<char>(c);
        if (c >= 'a' && c <= 'z') out = static_cast<char>(c - 0x20);
        else if (c == '\\') out = '/';
        buffer[n] = out;
        if (out == 0) break;
    }
    const signed char first = static_cast<signed char>(buffer[0]);
    std::int32_t start = 0, end = 0;
    if (first < 'A') {
        // 0x801E2AC0: start 0, end = index[1] (the 'B' start) - only the 'A' range and what sorts before it.
        start = 0;
        end = index_[1];
    } else {
        const int k = first - 'A';
        if (k + 1 > 26) return false;  // out of the input domain (the original reads past the index)
        start = index_[static_cast<std::size_t>(k)];
        end = index_[static_cast<std::size_t>(k) + 1];
    }
    if (start == -1) return false;
    for (std::int32_t i = start; i < end; ++i)
        if (std::strcmp(names_[static_cast<std::size_t>(i)].c_str(), buffer) == 0) return true;
    return false;
}

}  // namespace landstream
