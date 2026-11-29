#include "landstream/extended_set.h"

#include <algorithm>

namespace landstream {

GuestView observe(const BlockManage* tbm, const LandManager& land) {
    GuestView view;
    if (!tbm || !tbm->bdt()) return view;
    view.has_stage = true;
    for (std::int32_t b = 0; b < kBlocks; ++b) {
        const std::size_t i = static_cast<std::size_t>(b);
        view.current[i] = tbm->is_in_mask(b, 1);
        view.either[i] = tbm->is_in_mask(b, 0);
        view.resident[i] = tbm->is_resident(land, b);
        view.drawn[i] = view.current[i] && view.resident[i];
    }
    for (const std::int16_t b : tbm->resident_list()) view.listed[static_cast<std::size_t>(b)] = true;
    view.stage_ready = tbm->ready_latched() != 0;
    return view;
}

ExtendedSet::ExtendedSet(Options options, StartLoad start, Release release)
    : options_(options), start_(std::move(start)), release_(std::move(release)) {}

void ExtendedSet::clear() {
    for (const auto& [block, entry] : entries_)
        if (entry.state == State::Resident && release_) release_(block);
    entries_.clear();
    resident_bytes_ = 0;
    in_flight_ = 0;
}

void ExtendedSet::set_stage(const Bdt& bdt) {
    clear();
    for (const BdtRecord& rec : bdt.records) entries_.try_emplace(rec.block);
}

void ExtendedSet::update(const GuestView& guest, const std::function<double(std::int32_t)>& priority) {
    for (auto& [block, entry] : entries_) entry.priority = priority ? priority(block) : 0.0;
    // Eviction under the budget: lowest priority first; a block of the original's current mask is never evicted.
    if (options_.budget != 0) {
        while (resident_bytes_ > options_.budget) {
            auto victim = entries_.end();
            for (auto it = entries_.begin(); it != entries_.end(); ++it) {
                if (it->second.state != State::Resident || guest.current[static_cast<std::size_t>(it->first)]) continue;
                if (victim == entries_.end() || it->second.priority < victim->second.priority) victim = it;
            }
            if (victim == entries_.end()) break;
            resident_bytes_ -= victim->second.bytes;
            victim->second = Entry{State::Wanted, 0, false, victim->second.priority};
            if (release_) release_(victim->first);
        }
    }
    // New loads, highest priority first, while the budget has room (a block's size is unknown before its first
    // load: it is admitted when anything is left).
    std::vector<std::int32_t> wanted;
    for (const auto& [block, entry] : entries_)
        if (entry.state == State::Wanted) wanted.push_back(block);
    std::stable_sort(wanted.begin(), wanted.end(), [&](std::int32_t a, std::int32_t b) {
        return entries_.at(a).priority > entries_.at(b).priority;
    });
    for (const std::int32_t block : wanted) {
        if (in_flight_ >= options_.max_in_flight) break;
        if (options_.budget != 0 && resident_bytes_ >= options_.budget) break;
        entries_.at(block).state = State::Loading;
        ++in_flight_;
        if (start_) start_(block);
    }
}

void ExtendedSet::loaded(std::int32_t block, std::size_t bytes, bool has_collision) {
    auto it = entries_.find(block);
    if (it == entries_.end() || it->second.state != State::Loading) {
        if (release_) release_(block);  // a stage change or eviction overtook the load
        return;
    }
    --in_flight_;
    it->second.state = State::Resident;
    it->second.bytes = bytes;
    it->second.has_collision = has_collision;
    resident_bytes_ += bytes;
}

void ExtendedSet::failed(std::int32_t block) {
    auto it = entries_.find(block);
    if (it == entries_.end() || it->second.state != State::Loading) return;
    --in_flight_;
    it->second.state = State::Failed;
}

std::vector<std::int32_t> ExtendedSet::draw_set(const GuestView& guest) const {
    std::vector<std::int32_t> out;
    for (const auto& [block, entry] : entries_)
        if (entry.state == State::Resident && !guest.drawn[static_cast<std::size_t>(block)]) out.push_back(block);
    return out;
}

std::vector<ExtendedSet::FarBlock> ExtendedSet::far_collision_blocks(Form form, const BlockManage* tbm,
                                                                     const LandManager& land) const {
    const std::vector<CollisionWorld> guest =
        form == Form::Live ? collision_worlds_live(tbm, land) : collision_worlds_listed(tbm, land);
    std::vector<FarBlock> out;
    std::size_t g = 0;
    // The listed form walks +0x828 (ascending ids), the live form 0..167: both ascending, so one merge.
    for (const auto& [block, entry] : entries_) {
        if (entry.state != State::Resident || !entry.has_collision) continue;
        while (g < guest.size() && guest[g].block < block) {
            out.push_back({guest[g].block, guest[g].world, false});
            ++g;
        }
        if (g < guest.size() && guest[g].block == block) continue;  // the original has it: the guest world serves
        out.push_back({block, 0, true});
    }
    for (; g < guest.size(); ++g) out.push_back({guest[g].block, guest[g].world, false});
    return out;
}

}  // namespace landstream
