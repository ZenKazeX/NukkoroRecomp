// setid.bin parser and the used-type predicate (setid.h).

#include "stageload/setid.h"

namespace stageload {

namespace {
std::uint32_t le32(const std::uint8_t* p) noexcept {
    return std::uint32_t{p[0]} | std::uint32_t{p[1]} << 8 | std::uint32_t{p[2]} << 16 | std::uint32_t{p[3]} << 24;
}
}  // namespace

bool setid_bit(const SetIdRecord& record, int stage_index) noexcept {
    const int word = stage_index / 32;  // srawi + addze: truncation toward zero
    const int rem = stage_index % 32;   // C remainder, the dividend's sign (the original's rotate sequence)
    const std::uint32_t shift = static_cast<std::uint32_t>(31 - rem) & 63u;
    const std::uint32_t mask = shift > 31u ? 0u : (1u << shift);
    if (word < 0 || word > 1) return false;
    return (record.words[word] & mask) != 0u;
}

std::optional<SetIdTable> SetIdTable::parse(std::span<const std::uint8_t> file) {
    if (file.size() < 8u) return std::nullopt;
    const std::uint64_t count = le32(file.data() + 4);
    if (8u + count * 12u > file.size()) return std::nullopt;
    SetIdTable t;
    t.records_.resize(static_cast<std::size_t>(count));
    for (std::size_t k = 0; k < t.records_.size(); ++k) {
        const std::uint8_t* p = file.data() + 8 + 12 * k;
        t.records_[k].type = le32(p);
        t.records_[k].words[0] = le32(p + 4);
        t.records_[k].words[1] = le32(p + 8);
    }
    return t;
}

std::vector<std::uint32_t> SetIdTable::used_types(int stage_index) const {
    std::vector<std::uint32_t> out;
    for (const SetIdRecord& r : records_)
        if (setid_bit(r, stage_index)) out.push_back(r.type);
    return out;
}

bool SetIdTable::uses(std::uint32_t type, int stage_index) const noexcept {
    for (const SetIdRecord& r : records_)
        if (r.type == type && setid_bit(r, stage_index)) return true;
    return false;
}

}  // namespace stageload
