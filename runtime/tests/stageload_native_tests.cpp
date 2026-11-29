// Native tests of the stage-load piece's host-side modules (docs/distance-streaming/stageload/README.md):
//   - the typed stage table equals the DOL's 59 rows word for word (a stale generated table fails here);
//   - setid.bin from the disc parses, and the native bit test equals the reference formula;
//   - the manifest and loader plan reproduce the RE record's facts (Westopolis' resource-pass bytes, boot-resident
//     archives never in a stage plan, the pass offsets);
//   - the prefetch cache returns the files' bytes, waits for in-flight reads, respects its budget and pins, and is
//     safe under concurrent readers;
//   - the Far World preload plan of every stage with blocks finds every archive on the disc within the budget table.
// usage: stageload_native_tests <sys/main.dol>
#include "stageload/far_preload.h"
#include "stageload/prefetch_cache.h"
#include "stageload/setid.h"
#include "stageload/stage_manifest.h"
#include "stageload/stage_table.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {
using namespace stageload;
using u8 = std::uint8_t;
using u32 = std::uint32_t;

void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

std::vector<u8> read_file(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

struct Dol {
    std::vector<u8> raw;
    u32 word(u32 address) const {
        const auto w = [&](std::size_t o) {
            return u32{raw[o]} << 24 | u32{raw[o + 1]} << 16 | u32{raw[o + 2]} << 8 | u32{raw[o + 3]};
        };
        for (u32 i = 0; i < 18u; ++i) {
            const u32 off = w(i * 4u), addr = w(0x48u + i * 4u), size = w(0x90u + i * 4u);
            if (size != 0u && address >= addr && address + 4u <= addr + size) return w(off + (address - addr));
        }
        throw std::runtime_error("address outside the DOL");
    }
    std::string string(u32 address) const {
        std::string s;
        for (u32 a = address;; ++a) {
            const char ch = static_cast<char>((word(a & ~3u) >> (8u * (3u - (a & 3u)))) & 0xFFu);
            if (ch == 0) return s;
            s.push_back(ch);
        }
    }
};

void table_matches_dol(const Dol& dol) {
    const auto rows = stage_rows();
    for (int i = 0; i < kStageCount; ++i) {
        const StageRow& r = rows[static_cast<std::size_t>(i)];
        const u32 a = kStageTableAddress + static_cast<u32>(i) * kStageRowSize;
        const std::string at = "row " + std::to_string(i);
        require(r.guest_row == a, at + ": guest row");
        require(static_cast<u32>(r.id) == dol.word(a), at + ": id");
        require(r.name_ptr == dol.word(a + 4u) && r.name == dol.string(r.name_ptr), at + ": name");
        require(r.flags == dol.word(a + 8u), at + ": flags");
        require(r.hooks.build == dol.word(a + 0xCu) && r.hooks.on_continue == dol.word(a + 0x10u) &&
                    r.hooks.on_restart == dol.word(a + 0x14u) && r.hooks.teardown == dol.word(a + 0x18u),
                at + ": hooks");
        for (u32 p = 0; p < 3u; ++p) {
            require(static_cast<u32>(r.paths[p].next) == dol.word(a + 0x1Cu + 0xCu * p) &&
                        static_cast<u32>(r.paths[p].mission) == dol.word(a + 0x20u + 0xCu * p) &&
                        static_cast<u32>(r.paths[p].clear_text) == dol.word(a + 0x24u + 0xCu * p),
                    at + ": path");
        }
        require(static_cast<u32>(r.expert_mission) == dol.word(a + 0x40u) && static_cast<u32>(r.intro_text) == dol.word(a + 0x44u) &&
                    static_cast<u32>(r.message) == dol.word(a + 0x48u) && static_cast<u32>(r.clear_event_column) == dol.word(a + 0x4Cu),
                at + ": tail words");
        require(index_of(r.id) == i || index_of(r.id) < i, at + ": index_of (first match)");
    }
    require(kUnknownIdFlags == dol.word(kStageTableAddress - kStageRowSize + 8u), "the -1 row's flag word");
    require(index_of(-12345) == -1 && find(-12345) == nullptr, "unknown id");
    const StageRecord unknown = stage_record(-12345);
    require(unknown.index == -1 && unknown.two_players == ((kUnknownIdFlags >> 2) & 1u), "unknown id record (EVEN bug)");
    require(find(100) != nullptr && find(100)->name == "City1" && index_of(100) == 5, "Westopolis row");
    std::printf("stage table: 59 rows equal the DOL\n");
}

void setid_tests(const std::filesystem::path& files) {
    const std::vector<u8> bytes = read_file(files / "setid.bin");
    const auto table = SetIdTable::parse(bytes);
    require(table.has_value() && table->records().size() == 302u, "setid.bin: 302 records");
    require(!SetIdTable::parse(std::span<const u8>(bytes.data(), 7)).has_value(), "short file refused");
    for (const SetIdRecord& r : table->records()) {
        for (int i = -70; i < 100; ++i) {
            bool expect = false;
            if (i >= 0 && i < 64) expect = (r.words[i / 32] & (0x80000000u >> (i % 32))) != 0u;
            require(setid_bit(r, i) == expect, "setid bit formula");
        }
    }
    std::size_t marked_on_westopolis = table->used_types(index_of(100)).size();
    require(marked_on_westopolis > 0u, "Westopolis uses types");
    std::printf("setid.bin: 302 records, Westopolis marks %zu types\n", marked_on_westopolis);
}

void manifest_tests() {
    require(manifest_all().size() == 2075u, "manifest rows (RE stage_files.tsv)");
    for (int i = 0; i < kStageCount; ++i) require(!manifest_for(i).empty(), "every stage has rows");
    const LoaderPlan west = make_plan(index_of(100));
    std::int64_t resource_bytes = 0;
    int last_resource_order = -1;
    for (std::size_t k = 0; k < west.items.size(); ++k) {
        const PlanItem& item = west.items[k];
        if (item.phase == ManifestPhase::Resource) {
            resource_bytes += item.disc_bytes;
            require(static_cast<int>(k) > last_resource_order, "resource order");
            last_resource_order = static_cast<int>(k);
        }
        for (const std::string_view boot : boot_resident_files()) require(item.path != boot, "boot-resident file in a plan");
        if (item.path == "stg0100/stg0100_dat.one")
            require(item.phase == ManifestPhase::Async && item.earliest_pass == StagePasses::kFirstAsyncRead, "dat.one pass");
    }
    // RE 06 section 9 item 2: Westopolis' resource pass reads 2,534,172 bytes of archives (boot files excluded).
    require(resource_bytes == 2534172, "Westopolis resource-pass bytes: " + std::to_string(resource_bytes));
    require(StagePasses::kReadPauseLift == 30 && StagePasses::kFirstAsyncRead == 31, "pass offsets");
    const LoaderPlan west_j = make_plan(index_of(100), PlanOptions{"JP", 'J', true});
    bool saw_j = false;
    for (const PlanItem& item : west_j.items) saw_j |= item.path == "sound/B3_SHADOW_J.mlt";
    require(saw_j, "voice language resolution");
    std::printf("manifest: 2,075 rows, Westopolis plan %zu files, resource pass %lld bytes\n", west.items.size(),
                static_cast<long long>(resource_bytes));
}

void prefetch_tests(const std::filesystem::path& files) {
    std::map<std::string, Bytes> disk;
    for (int i = 0; i < 64; ++i) disk["f" + std::to_string(i)] = Bytes(1000u + 37u * i, static_cast<u8>(i));
    std::atomic<int> reads{0};
    const auto reader = [&](const std::string& path, Bytes& out) {
        ++reads;
        std::this_thread::sleep_for(std::chrono::microseconds(200));
        const auto it = disk.find(path);
        if (it == disk.end()) return false;
        out = it->second;
        return true;
    };
    {
        PrefetchCache cache({0u, 3u}, reader);
        LoaderPlan plan;
        for (int i = 0; i < 64; ++i) plan.items.push_back(PlanItem{"f" + std::to_string(i), ManifestPhase::Build, 0, 0, false});
        plan.items.push_back(PlanItem{"missing", ManifestPhase::Build, 0, 0, true});
        cache.prefetch(plan);
        // concurrent readers while the workers prefetch
        std::vector<std::thread> threads;
        std::atomic<bool> ok{true};
        for (int t = 0; t < 4; ++t)
            threads.emplace_back([&, t] {
                for (int k = 0; k < 64; ++k) {
                    const std::string path = "f" + std::to_string((k * 7 + t) % 64);
                    const SharedBytes b = cache.read(path);
                    if (!b || *b != disk[path]) ok = false;
                }
                if (cache.read("missing") != nullptr) ok = false;
            });
        for (std::thread& t : threads) t.join();
        cache.drain();
        require(ok.load(), "prefetch: bytes equal the file's, absent stays absent");
        require(reads.load() == 65, "prefetch: every file read exactly once (" + std::to_string(reads.load()) + ")");
    }
    {
        reads = 0;
        PrefetchCache cache({20000u, 2u}, reader);
        cache.pin("f63");
        for (int i = 0; i < 40; ++i) cache.request("f" + std::to_string(i));
        cache.drain();
        const auto s = cache.stats();
        require(s.bytes <= 20000u && s.evictions > 0u, "budget respected with evictions");
        require(cache.lookup("f63") != nullptr, "a pinned file survives eviction");
        cache.end_stage();
        require(cache.read("f0") && *cache.read("f0") == disk["f0"], "read after eviction re-reads the same bytes");
    }
    // the real disc: a stage's plan read through the cache equals the files
    PrefetchCache cache({0u, 2u}, [&](const std::string& path, Bytes& out) {
        const auto p = files / path;
        if (!std::filesystem::exists(p)) return false;
        out = read_file(p);
        return true;
    });
    const LoaderPlan west = make_plan(index_of(100));
    cache.prefetch(west);
    cache.drain();
    std::size_t checked = 0;
    for (const PlanItem& item : west.items) {
        const SharedBytes b = cache.lookup(item.path);
        const auto p = files / item.path;
        if (!std::filesystem::exists(p)) {
            require(b == nullptr, "absent disc file cached: " + item.path);
            continue;
        }
        require(b && *b == read_file(p), "cached bytes differ: " + item.path);
        if (item.disc_bytes > 0) require(static_cast<std::int64_t>(b->size()) == item.disc_bytes, "manifest size: " + item.path);
        ++checked;
    }
    std::printf("prefetch: synthetic + Westopolis plan (%zu disc files) equal the files\n", checked);
}

void far_preload_tests(const std::filesystem::path& files) {
    const auto exists = [&](const std::string& path) { return std::filesystem::exists(files / path); };
    int stages = 0;
    for (const StageRow& row : stage_rows()) {
        const BlockBudget* b = block_budget(row.id);
        if (b == nullptr) continue;
        const FarPreloadPlan plan = plan_far_preload(row.id, {}, std::size_t{64} << 20, exists);
        require(static_cast<int>(plan.archives.size()) == b->block_archives,
                "far preload: " + std::string(row.name) + " archives " + std::to_string(plan.archives.size()) + " of " +
                    std::to_string(b->block_archives));
        std::int64_t disc = 0;
        for (const std::string& a : plan.archives) disc += static_cast<std::int64_t>(std::filesystem::file_size(files / a));
        require(disc == b->disc_bytes, "far preload: disc bytes of " + std::string(row.name));
        require(plan.fits, "far preload fits 64 MiB");
        ++stages;
    }
    const FarPreloadPlan tight = plan_far_preload(100, {}, 1000u, exists);
    require(!tight.fits, "a budget below the stage's bytes is reported");
    std::printf("far preload: %d stages, every block archive found, bytes equal the budget table\n", stages);
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc >= 2, "usage: stageload_native_tests main.dol");
        Dol dol{read_file(argv[1])};
        require(dol.raw.size() > 256u, "missing DOL");
        const std::filesystem::path files = std::filesystem::path(argv[1]).parent_path() / ".." / "files";
        table_matches_dol(dol);
        setid_tests(files);
        manifest_tests();
        prefetch_tests(files);
        far_preload_tests(files);
        std::printf("stageload_native_tests: PASS\n");
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "stageload_native_tests: FAIL: %s\n", e.what());
        return 1;
    }
}
