// Native contracts of the landscape block streamer (runtime/src/landstream): what an oracle against single original
// functions cannot show.
//  1. Frame schedule: with an archives seam that follows r2-04 1.5(e) (read done within the pass after the request,
//     member job callbacks in group 0 five passes after the job's creation), a block requested in pass N is listed,
//     ready and drawable in pass N+14 and its loader is deleted in N+15 - r2-04 1.5(f) and round 7's 14.1 frames.
//     Pause: no step while paused; callbacks still land; the schedule shifts by the paused passes.
//  2. Extended set E: no slot limit (all 80 blocks of a stg0403-sized stage resident at once), never touches the
//     original core (every core field equal with and without E over a whole run), draw set excludes what the
//     original draws, far collision merge in ascending id with guest worlds kept.
//  3. The readiness erratum switch and the UnloadAll erratum switch do what they say (and are off by default).
// Negative controls: the schedule check fails for a seam one pass slower; the isolation check fails when E writes an
// override into the core.
//
// Usage: landstream_native_tests
#include "landstream/block_manage.h"
#include "landstream/collision_select.h"
#include "landstream/extended_set.h"
#include "landstream/streamer.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace {
namespace ls = landstream;

unsigned g_failures = 0;
void check(bool ok, const std::string& what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
        ++g_failures;
    }
}

// An archives + content seam with the original pass counts.
class Model final : public ls::ArchiveApi, public ls::ContentApi {
public:
    int pass = 0;
    int read_passes = 2;    // ready from open pass + 2 (r2-04 1.5(f): A = N + 2)
    int job_passes = 5;     // member job created in P calls back in P + 5 (r2-04 1.5(e), PRS member)
    std::map<ls::ArchiveHandle, int> opened;
    std::map<ls::ArchiveHandle, std::vector<std::string>> members;
    std::vector<std::string> block_members = {"stg0100_05_N_.RG1", "stg0100_05_D_.RG1", "stg0100_05_O_.RG1",
                                              "stg0100_05_COLI.BSP"};
    struct Job {
        int due;
        std::function<void()> fire;
    };
    std::deque<Job> jobs;
    ls::ArchiveHandle next = 1;
    std::uint64_t worlds = 0x100;
    int busy = 0;

    void group0() {  // completions of this pass, in creation order
        for (auto it = jobs.begin(); it != jobs.end();) {
            if (it->due <= pass) {
                auto f = std::move(it->fire);
                it = jobs.erase(it);
                f();
            } else {
                ++it;
            }
        }
    }
    ls::ArchiveHandle create(const char* name) override {
        const ls::ArchiveHandle h = next++;
        members[h] = name ? std::vector<std::string>{"TEXCM.TXD"} : block_members;
        return h;
    }
    bool open_async(ls::ArchiveHandle a, const char*) override {
        opened[a] = pass;
        return true;
    }
    bool ready(ls::ArchiveHandle a) override { return pass >= opened[a] + read_passes; }
    std::int32_t member_count(ls::ArchiveHandle a) override { return static_cast<std::int32_t>(members[a].size()); }
    const char* member_name(ls::ArchiveHandle a, std::int32_t i) override {
        auto& m = members[a];
        return i >= 2 && i < static_cast<std::int32_t>(m.size()) + 2 ? m[static_cast<std::size_t>(i - 2)].c_str() : nullptr;
    }
    std::int32_t find_member(ls::ArchiveHandle a, const char* tag, std::int32_t from) override {
        auto& m = members[a];
        for (std::int32_t i = from; i < static_cast<std::int32_t>(m.size()) + 2; ++i)
            if (m[static_cast<std::size_t>(i - 2)].find(tag) != std::string::npos) return i;
        return -1;
    }
    std::int32_t find_member_named(ls::ArchiveHandle, const char*) override { return -1; }
    void load_world_async(ls::ArchiveHandle, std::int32_t, std::function<void(ls::WorldHandle)> done) override {
        const ls::WorldHandle w = worlds++;
        jobs.push_back({pass + job_passes, [done, w] { done(w); }});
    }
    void load_dict_async(ls::ArchiveHandle, std::int32_t, std::function<void(ls::DictHandle)> done) override {
        jobs.push_back({pass + job_passes, [done] { done(0x900); }});
    }
    ls::DictHandle load_dict_sync(ls::ArchiveHandle, std::int32_t) override { return 0x800; }
    void destroy(ls::ArchiveHandle) override {}
    void set_current_dict(ls::DictHandle) override {}
    void destroy_world(ls::WorldHandle, int) override {}
    void destroy_dict(ls::DictHandle, int) override {}
    ls::AnimHandle register_animation(ls::WorldHandle w, const char*) override { return {static_cast<std::uint16_t>(w), 1}; }
    bool animation_live(const ls::AnimHandle&) override { return false; }
    void unregister_animation(const ls::AnimHandle&) override {}
    void prepare_world(ls::WorldHandle) override {}
    void filter_texcm(ls::DictHandle) override {}
    void busy_add(const void*) override { ++busy; }
    void busy_remove(const void*) override { --busy; }
};

std::shared_ptr<ls::Bdt> one_box_bdt(int blocks) {
    auto bdt = std::make_shared<ls::Bdt>();
    std::snprintf(bdt->name.data(), bdt->name.size(), "stg0100");
    for (int b = 0; b < blocks; ++b) {
        ls::BdtRecord r;
        r.block = b;
        r.min[0] = static_cast<float>(b) * 100.0f;
        r.max[0] = r.min[0] + 100.0f;
        r.min[1] = r.min[2] = -1000.0f;
        r.max[1] = r.max[2] = 1000.0f;
        r.word1c = 80;
        bdt->records.push_back(r);
    }
    bdt->count = blocks;
    return bdt;
}

struct Schedule {
    int requested = -1, listed = -1, ready = -1, deleted = -1;
};

Schedule run_schedule(int read_passes, int job_passes, int pause_from, int pause_passes) {
    Model model;
    model.read_passes = read_passes;
    model.job_passes = job_passes;
    ls::Streamer streamer(model, model);
    streamer.stage_init();
    ls::BlockManage& tbm = streamer.create_block_manage(one_box_bdt(4));
    ls::Vec3 at{550.0f, 0.0f, 0.0f};  // block 5? no: blocks 0..3 cover x 0..400; use block 2
    at.x = 250.0f;
    tbm.set_point(&at);
    const auto player0 = [] { return ls::Vec3{}; };
    Schedule s;
    for (int pass = 0; pass < 40; ++pass) {
        model.pass = pass;
        model.group0();
        const bool paused = pass >= pause_from && pass < pause_from + pause_passes;
        const bool had_loader = !streamer.loaders().empty();
        streamer.run_group(paused, player0);
        if (s.requested < 0 && tbm.slot(2) != ls::kNoSlot) s.requested = pass;
        if (s.listed < 0 && !tbm.resident_list().empty() && tbm.resident_list()[0] == 2) s.listed = pass;
        if (s.ready < 0 && s.requested >= 0 && tbm.ready() && tbm.ready_latched()) s.ready = pass;
        if (s.deleted < 0 && had_loader && streamer.loaders().empty()) s.deleted = pass;
    }
    return s;
}

void test_schedule() {
    const Schedule s = run_schedule(2, 5, 1000, 0);
    check(s.requested == 0 && s.listed == 14 && s.ready == 14 && s.deleted == 15,
          "schedule N+14 (requested " + std::to_string(s.requested) + ", listed " + std::to_string(s.listed) +
              ", ready " + std::to_string(s.ready) + ", deleted " + std::to_string(s.deleted) + ")");
    // A stored member (callback in P+4) and a read one pass slower move the schedule as r2-04 says.
    const Schedule slow = run_schedule(3, 5, 1000, 0);
    check(slow.listed == 15, "one extra read pass -> N+15");
    // Pause passes 2..4 (the loader waits on the read, state 7): its steps stop, so everything moves by 3.
    const Schedule paused = run_schedule(2, 5, 2, 3);
    check(paused.listed == 17, "pause during the read wait: N+17 (listed " + std::to_string(paused.listed) + ")");
    // Pause passes 5..7 (state 9, waiting on member jobs that keep running and calling back): no shift.
    const Schedule waiting = run_schedule(2, 5, 5, 3);
    check(waiting.listed == 14, "pause during the member jobs: N+14 (listed " + std::to_string(waiting.listed) + ")");
    // Negative control: the N+14 check rejects the slow seam.
    check(slow.listed != 14, "schedule negative control");
    std::printf("PASS-SECTION schedule: request N=%d, listed / ready N+%d, loader deleted N+%d; +1 read pass -> N+%d; "
                "3 paused passes -> N+%d\n", s.requested, s.listed, s.deleted, slow.listed, paused.listed);
}

// Runs the core over a walk through every block of an 80-block stage, with or without E reading it after each pass.
struct CoreTrace {
    std::vector<std::string> states;
};
std::string core_state(const ls::Streamer& st) {
    const ls::BlockManage* t = st.block_manage();
    std::string s = std::to_string(t->current()) + "|" + std::to_string(t->not_ready()) + std::to_string(t->ready_latched()) + "|";
    for (int b = 0; b < ls::kBlocks; ++b) s += std::to_string(t->mask(0)[b]) + std::to_string(t->mask(1)[b]) + ":" + std::to_string(t->slots()[b]) + ",";
    for (auto id : t->resident_list()) s += std::to_string(id) + " ";
    for (const auto& slot : st.land().slots()) s += std::to_string(slot.state);
    return s;
}

CoreTrace run_with_extended(bool with_e, bool e_writes, ls::ExtendedSet* out_e, unsigned* max_resident) {
    Model model;
    ls::Streamer streamer(model, model);
    streamer.stage_init();
    auto bdt = one_box_bdt(80);
    ls::BlockManage& tbm = streamer.create_block_manage(bdt);
    ls::Vec3 at{50.0f, 0.0f, 0.0f};
    tbm.set_point(&at);
    std::vector<std::int32_t> started;
    ls::ExtendedSet e({0, 8}, [&](std::int32_t b) { started.push_back(b); }, [](std::int32_t) {});
    e.set_stage(*bdt);
    CoreTrace trace;
    for (int pass = 0; pass < 400; ++pass) {
        model.pass = pass;
        model.group0();
        at.x = static_cast<float>((pass / 5) % 80) * 100.0f + 50.0f;
        streamer.run_group(false, [] { return ls::Vec3{}; });
        if (with_e) {
            const ls::GuestView view = ls::observe(streamer.block_manage(), streamer.land());
            e.update(view, [](std::int32_t b) { return -static_cast<double>(b); });
            for (const std::int32_t b : started) e.loaded(b, 1000, true);
            started.clear();
            if (e_writes) tbm.set_override(3, 1);  // the negative control: E must not do this
            if (max_resident) {
                unsigned n = 0;
                for (const auto& [b, entry] : e.entries()) n += entry.state == ls::ExtendedSet::State::Resident;
                *max_resident = std::max(*max_resident, n);
            }
        }
        trace.states.push_back(core_state(streamer));
    }
    if (out_e) *out_e = e;
    return trace;
}

void test_extended() {
    unsigned resident = 0;
    ls::ExtendedSet e({}, nullptr, nullptr);
    const CoreTrace without = run_with_extended(false, false, nullptr, nullptr);
    const CoreTrace with = run_with_extended(true, false, &e, &resident);
    const CoreTrace writes = run_with_extended(true, true, nullptr, nullptr);
    check(without.states == with.states, "E changes the original core");
    check(without.states != writes.states, "isolation negative control (E writing an override) was not detected");
    check(resident == 80, "E holds all 80 blocks at once (" + std::to_string(resident) + ")");

    // Draw set and far collision merge on a hand-made state.
    Model model;
    ls::Streamer st(model, model);
    auto bdt = one_box_bdt(10);
    ls::BlockManage& tbm = st.create_block_manage(bdt);
    ls::BlockManage::Fields f;
    f.slots.fill(ls::kNoSlot);
    f.current = 0;
    f.masks[0][2] = f.masks[0][3] = 1;  // current {2, 3}
    f.masks[1][4] = 1;                  // previous {4}
    f.slots[2] = 0;
    f.slots[4] = 1;
    f.slots[3] = 2;
    f.list = {2, 4};
    tbm.load_fields(f);
    st.land().slot(0).state = 5;
    st.land().slot(0).coli = 0xC2;
    st.land().slot(1).state = 5;
    st.land().slot(1).coli = 0xC4;
    st.land().slot(2).state = 2;  // block 3 still loading
    const ls::GuestView view = ls::observe(&tbm, st.land());
    std::vector<std::int32_t> starts;
    ls::ExtendedSet x({}, [&](std::int32_t b) { starts.push_back(b); }, nullptr);
    x.set_stage(*bdt);
    x.update(view, nullptr);
    for (const auto b : starts) x.loaded(b, 10, b != 7);
    starts.clear();
    for (int k = 0; k < 3; ++k) {
        x.update(view, nullptr);
        for (const auto b : starts) x.loaded(b, 10, b != 7);
        starts.clear();
    }
    const auto draw = x.draw_set(view);
    check(draw == std::vector<std::int32_t>({0, 1, 3, 4, 5, 6, 7, 8, 9}), "draw set excludes resident AND current (2)");
    const auto live = x.far_collision_blocks(ls::ExtendedSet::Form::Live, &tbm, st.land());
    std::string got;
    for (const auto& b : live) got += std::to_string(b.block) + (b.host ? "h " : "g ");
    check(got == "0h 1h 2g 3h 4g 5h 6h 8h 9h ", "far collision live merge: " + got);
    const auto orig = ls::collision_worlds_live(&tbm, st.land());
    check(orig.size() == 2 && orig[0].world == 0xC2 && orig[1].world == 0xC4, "original live selection unchanged");
    std::printf("PASS-SECTION extended set: 80 blocks resident at once; core identical with and without E over 400 "
                "passes (negative control differs); draw set and ascending far-collision merge as specified\n");
}

void test_errata() {
    // Readiness: a frozen land manager refuses the block of the current mask.
    for (const bool fix : {false, true}) {
        Model model;
        ls::StreamerErrata errata;
        errata.block_manage.refused_block_not_ready = fix;
        ls::Streamer st(model, model, errata);
        ls::BlockManage& tbm = st.create_block_manage(one_box_bdt(4));
        ls::Vec3 at{150.0f, 0.0f, 0.0f};
        tbm.set_point(&at);
        st.land().set_frozen(1);
        st.run_group(false, [] { return ls::Vec3{}; });
        check(tbm.slot(1) == ls::kNoSlot, "refused");
        check(tbm.ready() == !fix, fix ? "erratum: refused block is not ready" : "original: refused block reads ready");
        check(tbm.ready_latched() == (fix ? 0 : 1), "latch follows");
    }
    // UnloadAll with a block in flight: original keeps the slot, erratum releases it.
    for (const bool fix : {false, true}) {
        Model model;
        ls::StreamerErrata errata;
        errata.land.unload_all_releases_in_flight = fix;
        ls::Streamer st(model, model, errata);
        ls::BlockManage& tbm = st.create_block_manage(one_box_bdt(4));
        ls::Vec3 at{150.0f, 0.0f, 0.0f};
        tbm.set_point(&at);
        for (int pass = 0; pass < 3; ++pass) {
            model.pass = pass;
            model.group0();
            st.run_group(false, [] { return ls::Vec3{}; });
        }
        const ls::SlotIndex s = tbm.slot(1);
        check(s != ls::kNoSlot && st.land().slot_state(s) == 2, "in flight");
        st.land().unload_all();
        check((st.land().slot_state(s) == 0) == fix, fix ? "erratum releases" : "original keeps the in-flight slot");
        for (int pass = 3; pass < 30; ++pass) {  // the loader finishes (or was abandoned)
            model.pass = pass;
            model.group0();
            st.run_group(false, [] { return ls::Vec3{}; });
        }
    }
    std::printf("PASS-SECTION errata: readiness and UnloadAll switches off = original, on = fixed\n");
}

}  // namespace

int main() {
    test_schedule();
    test_extended();
    test_errata();
    if (g_failures) {
        std::fprintf(stderr, "%u failures\n", g_failures);
        return 1;
    }
    std::printf("PASS landstream_native_tests\n");
    return 0;
}
