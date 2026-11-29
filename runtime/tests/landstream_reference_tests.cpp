// Oracle for the native landscape block streamer (runtime/src/landstream; docs/distance-streaming/landstream/README.md):
// the ORIGINAL functions of PAL main.dol run in the reference interpreter (rwcore_oracle.h) and the native ones run on
// the same inputs; every output the original produces is compared - guest object fields byte for byte (through the
// guest layout on one side and the native state on the other), return values, and the ordered list of calls the
// original makes across its seams (land manager, ONE layer, RenderWare, material animation, busy registry), with the
// seam functions stubbed by host code that answers both sides identically.
//
// Each section states its input domain and runs a negative control: a deliberately wrong native variant (or the
// native erratum switch) that the same comparison must reject.
// liveness-roots: reference-interpreter-only
//
// Usage: landstream_reference_tests <main.dol>
#include "landstream/bdt.h"
#include "landstream/block_manage.h"
#include "landstream/collision_select.h"
#include "landstream/land_loader.h"
#include "landstream/land_manager.h"
#include "landstream/layout.h"
#include "rwcore_oracle.h"

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace {
using namespace rworacle;
namespace ls = landstream;
namespace lg = landstream::guest;

// ---- pinned originals (entry, size, first word, last word) ---------------------------------------------------------
constexpr Original kPointInBox{"PointInBox", 0x8003A578u, 0x164u, 0x9421FFF0u, 0x4E800020u};
constexpr Original kStream{"Stream", 0x8003A6DCu, 0x18Cu, 0x9421FFD0u, 0x4E800020u};
constexpr Original kBuildMask{"BuildMask", 0x8003A8D4u, 0x184u, 0x9421FE90u, 0x4E800020u};
constexpr Original kIsInMask{"IsInMask", 0x8003AA58u, 0x80u, 0x2C050001u, 0x4E800020u};
constexpr Original kSetOverride{"SetOverride", 0x8003AAD8u, 0x10u, 0x5480103Au, 0x4E800020u};
constexpr Original kExec{"TBlockManage::Exec", 0x8003AAE8u, 0x48u, 0x9421FFF0u, 0x4E800020u};
constexpr Original kReset{"Reset", 0x8003AB30u, 0x60u, 0x9421FFF0u, 0x4E800020u};
constexpr Original kSetBdt{"SetBDT", 0x8003AB90u, 0xE4u, 0x9421FFA0u, 0x4E800020u};
constexpr Original kForceFlip{"ForceFlip", 0x8003A554u, 0x14u, 0x38800001u, 0x4E800020u};
constexpr Original kGetSlot{"GetSlot", 0x8003A568u, 0x10u, 0x5480103Au, 0x4E800020u};
constexpr Original kIsLoading{"IsLoading", 0x8003A4E8u, 0x3Cu, 0x5480103Au, 0x4E800020u};
constexpr Original kIsResident{"IsResident", 0x8003A524u, 0x30u, 0x5480103Au, 0x4E800020u};
constexpr Original kBlocksAtPoint{"BlocksAtPoint", 0x8003A3A8u, 0x140u, 0x9421FF20u, 0x4E800020u};
constexpr Original kAnyLoading{"AnyLoading", 0x80039F04u, 0xCCu, 0x9421FFD0u, 0x4E800020u};
constexpr Original kMakeList{"MakeBlockListAt", 0x8003A17Cu, 0xDCu, 0x9421FFD0u, 0x4E800020u};
constexpr Original kSetPoint{"SetPoint", 0x8003ACD0u, 0x8u, 0x9083003Cu, 0x4E800020u};
constexpr Original kRequest{"Request", 0x800462ECu, 0xBCu, 0x9421FFE0u, 0x4E800020u};
constexpr Original kUnloadAll{"UnloadAll", 0x80047338u, 0x70u, 0x9421FFE0u, 0x4E800020u};
constexpr Original kUnloadSlot{"UnloadSlot", 0x800473A8u, 0x134u, 0x9421FFE0u, 0x4E800020u};
constexpr Original kLoadTexCM{"LoadTexCM", 0x80046BB4u, 0x138u, 0x9421FFE0u, 0x4E800020u};
constexpr Original kLoaderExec{"LandALoadMananger::Exec", 0x800466B4u, 0x3ACu, 0x9421FFA0u, 0x4E800020u};
constexpr Original kStartLayers{"StartLayers", 0x8004652Cu, 0x188u, 0x9421FFC0u, 0x4E800020u};
constexpr Original kLayerLoaded{"LayerLoaded", 0x80046438u, 0xF4u, 0x9421FFE0u, 0x4E800020u};
constexpr Original kColiLoaded{"ColiLoaded", 0x80046418u, 0x20u, 0x80C400A8u, 0x4E800020u};
constexpr Original kTexDictLoaded{"TexDictLoaded", 0x800463A8u, 0x70u, 0x9421FFE0u, 0x4E800020u};
constexpr Original kLoaderCtor{"LandALoadMananger ctor", 0x80046AF0u, 0xC4u, 0x9421FFE0u, 0x4E800020u};
constexpr Original kLoaderDtor{"LandALoadMananger dtor", 0x80046A60u, 0x90u, 0x9421FFF0u, 0x4E800020u};
constexpr Original kFileExists{"file exists 0x801E2A28", 0x801E2A28u, 0x12Cu, 0x9421FF60u, 0x4E800020u};
constexpr Original kFileIndex{"file index 0x801E2B88", 0x801E2B88u, 0xDCu, 0x9421FFF0u, 0x4E800020u};
constexpr Original kSweepSphere{"SweepSphere", 0x80021934u, 0x1D4u, 0x9421FF90u, 0x4E800020u};
constexpr Original kOverlapSphere{"OverlapSphere", 0x80021CA4u, 0x140u, 0x9421FFC0u, 0x4E800020u};
constexpr Original kRayNearest{"RayNearest", 0x80021E24u, 0x1C0u, 0x9421FF70u, 0x4E800020u};
constexpr Original kRayAll{"RayAll", 0x80021FE4u, 0x16Cu, 0x9421FFC0u, 0x4E800020u};
constexpr u32 kSprintf = 0x803AA248u;
constexpr u32 kTexSprintfSite = 0x80046884u;  // `bl sprintf` of the `_TEX` name in loader state 2
constexpr u32 kFmtBlock = 0x804ACAD0u, kFmtTexCM = 0x804AC2CCu;

// ---- guest placement of the test objects (inside the legacy heap window, away from the harness's) ----------------
constexpr u32 kTbm = 0x81720000u, kLand = 0x81730000u, kBdt = 0x81740000u, kLoader = 0x81750000u;
constexpr u32 kStrings = 0x81760000u, kPoint = 0x81770000u, kPlayer0 = 0x81770010u, kPlayerList = 0x81770100u;
constexpr u32 kGroup = 0x81780000u, kScratch = 0x81790000u;

unsigned g_failures = 0;
void check(bool ok, const std::string& what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
        ++g_failures;
    }
}

std::string gstr(GuestMemory& m, u32 address) {
    std::string s;
    for (u32 a = address; a; ++a) {
        const char c = static_cast<char>(m.peek8(a));
        if (!c) break;
        s.push_back(c);
    }
    return s;
}
u32 g_string_top = kStrings;
u32 put_str(GuestMemory& m, const std::string& s) {
    const u32 at = g_string_top;
    m.write_block(at, s.c_str(), s.size() + 1);
    g_string_top += static_cast<u32>((s.size() + 1 + 3) & ~std::size_t{3});
    return at;
}
void fill(GuestMemory& m, u32 address, u32 size, u8 value) {
    std::vector<u8> v(size, value);
    m.write_block(address, v.data(), size);
}
u32 fbits(float f) { return std::bit_cast<u32>(f); }

// A printf for the guest formats the loader uses ("%s", "%d", "%02d"), arguments from r5 on.
std::string guest_format(GuestMemory& m, const std::string& fmt, const u32* args) {
    std::string out;
    unsigned next = 0;
    for (std::size_t i = 0; i < fmt.size(); ++i) {
        if (fmt[i] != '%') {
            out.push_back(fmt[i]);
            continue;
        }
        std::string spec = "%";
        while (++i < fmt.size() && !std::isalpha(static_cast<unsigned char>(fmt[i]))) spec.push_back(fmt[i]);
        spec.push_back(fmt[i]);
        char buffer[64];
        if (fmt[i] == 's') out += gstr(m, args[next++]);
        else {
            std::snprintf(buffer, sizeof buffer, spec.c_str(), static_cast<int>(args[next++]));
            out += buffer;
        }
    }
    return out;
}

// =====================================================================================================================
// TBlockManage: guest object <-> native fields
// =====================================================================================================================

struct Scenario {
    ls::Bdt bdt;
};

void write_bdt_be(GuestMemory& m, const ls::Bdt& bdt) {
    m.write_block(kBdt, bdt.name.data(), 0x40);
    m.write32(kBdt + 0x40, static_cast<u32>(bdt.count));
    for (std::size_t r = 0; r < bdt.records.size(); ++r) {
        const u32 at = kBdt + 0x44 + 0x20 * static_cast<u32>(r);
        const ls::BdtRecord& rec = bdt.records[r];
        m.write32(at, static_cast<u32>(rec.block));
        for (int k = 0; k < 3; ++k) {
            m.write32(at + 4 + 4 * k, fbits(rec.min[k]));
            m.write32(at + 0x10 + 4 * k, fbits(rec.max[k]));
        }
        m.write32(at + 0x1C, rec.word1c);
    }
}

u32 slot_address(ls::SlotIndex s) { return s == ls::kNoSlot ? 0u : kLand + lg::kLandSlotStride * static_cast<u32>(s); }
ls::SlotIndex slot_index(u32 address) {
    if (address == 0) return ls::kNoSlot;
    const u32 off = address - kLand;
    if (address < kLand || off % lg::kLandSlotStride != 0 || off / lg::kLandSlotStride >= 32) return -2;  // foreign
    return static_cast<ls::SlotIndex>(off / lg::kLandSlotStride);
}

void write_tbm(GuestMemory& m, const ls::BlockManage::Fields& f, u32 bdt, u32 point) {
    m.write32(kTbm + lg::kTbmBdt, bdt);
    m.write8(kTbm + lg::kTbmForceFlip, f.force_flip);
    m.write32(kTbm + lg::kTbmPoint, point);
    m.write32(kTbm + lg::kTbmGrace, static_cast<u32>(f.grace));
    m.write32(kTbm + lg::kTbmCurrent, static_cast<u32>(f.current));
    for (int b = 0; b < 2; ++b)
        for (int i = 0; i < ls::kBlocks; ++i)
            m.write16(kTbm + lg::kTbmMasks + lg::kTbmMaskBytes * b + 2 * i, static_cast<u16>(f.masks[b][i]));
    for (int i = 0; i < ls::kBlocks; ++i) {
        m.write32(kTbm + lg::kTbmOverride + 4 * i, static_cast<u32>(f.overrides[i]));
        m.write32(kTbm + lg::kTbmSlot + 4 * i, slot_address(f.slots[i]));
    }
    for (std::size_t i = 0; i < f.list.size(); ++i) m.write16(kTbm + lg::kTbmList + 2 * static_cast<u32>(i), static_cast<u16>(f.list[i]));
    m.write16(kTbm + lg::kTbmList + 2 * static_cast<u32>(f.list.size()), 0xFFFFu);
    m.write8(kTbm + lg::kTbmNotReady, f.not_ready);
    m.write8(kTbm + lg::kTbmReadyLatch, f.ready_latched);
}

// Compares every field TBlockManage's functions write (the list up to its terminator).
void same_tbm(GuestMemory& m, const ls::BlockManage& n, const std::string& what) {
    bool ok = m.peek8(kTbm + lg::kTbmForceFlip) == n.force_flip_pending() &&
              static_cast<s32>(m.peek32(kTbm + lg::kTbmGrace)) == n.grace() &&
              static_cast<s32>(m.peek32(kTbm + lg::kTbmCurrent)) == n.current() &&
              m.peek8(kTbm + lg::kTbmNotReady) == n.not_ready() && m.peek8(kTbm + lg::kTbmReadyLatch) == n.ready_latched();
    std::string detail;
    if (!ok) detail = " (scalars)";
    for (int b = 0; b < 2 && ok; ++b)
        for (int i = 0; i < ls::kBlocks; ++i)
            if (static_cast<s16>(m.peek16(kTbm + lg::kTbmMasks + lg::kTbmMaskBytes * b + 2 * i)) != n.mask(b)[i]) {
                ok = false;
                detail = " (mask)";
                break;
            }
    for (int i = 0; i < ls::kBlocks && ok; ++i) {
        if (static_cast<s32>(m.peek32(kTbm + lg::kTbmOverride + 4 * i)) != n.overrides()[i]) ok = false, detail = " (override)";
        if (slot_index(m.peek32(kTbm + lg::kTbmSlot + 4 * i)) != n.slots()[i]) ok = false, detail = " (slot)";
    }
    if (ok) {
        const auto& list = n.resident_list();
        for (std::size_t i = 0; i <= list.size(); ++i) {
            const s16 g = static_cast<s16>(m.peek16(kTbm + lg::kTbmList + 2 * static_cast<u32>(i)));
            if (g != (i < list.size() ? list[i] : -1)) {
                ok = false;
                detail = " (list)";
                break;
            }
        }
    }
    check(ok, what + detail);
}

// The land manager as TBlockManage sees it, scripted identically on both sides: 32 slot state words, a freeze flag,
// first free slot on request (its state becomes the loader ctor's 1), UnloadSlot acting on state 5.
struct PoolScript {
    std::array<s32, 32> state{};
    bool frozen = false;
    std::vector<std::string> log;
};

class NativePool final : public ls::SlotPool {
public:
    PoolScript s;
    ls::SlotIndex request(const ls::Bdt&, std::int32_t block) override {
        s.log.push_back("request " + std::to_string(block));
        if (s.frozen) return ls::kNoSlot;
        for (int i = 0; i < 32; ++i)
            if (s.state[i] == 0) {
                s.state[i] = 1;
                return i;
            }
        return ls::kNoSlot;
    }
    std::int32_t slot_state(ls::SlotIndex slot) const override { return s.state[static_cast<std::size_t>(slot)]; }
    void unload(ls::SlotIndex slot) override {
        s.log.push_back("unload " + std::to_string(slot));
        if (s.state[static_cast<std::size_t>(slot)] == 5) s.state[static_cast<std::size_t>(slot)] = 0;
    }
    void unload_all() override { s.log.push_back("unload_all"); }
};

struct GuestPool {
    Guest& g;
    bool frozen = false;
    std::vector<std::string> log;
    explicit GuestPool(Guest& guest) : g(guest) {
        g.stub(lg::kGetLandManager, [](Cpu& c) { c.gpr[3] = kLand; });
        g.stub(lg::kRequest, [this](Cpu& c) {
            const s32 block = static_cast<s32>(c.gpr[5]);
            log.push_back("request " + std::to_string(block));
            require(c.gpr[3] == kLand && c.gpr[4] == kBdt, "Request arguments");
            c.gpr[3] = 0;
            if (frozen) return;
            for (u32 i = 0; i < 32; ++i)
                if (g.memory().peek32(kLand + 0xC0 * i) == 0) {
                    g.memory().write32(kLand + 0xC0 * i, 1);
                    c.gpr[3] = kLand + 0xC0 * i;
                    return;
                }
        });
        g.stub(lg::kUnloadSlot, [this](Cpu& c) {
            const ls::SlotIndex s = slot_index(c.gpr[4]);
            log.push_back("unload " + std::to_string(s));
            if (g.memory().peek32(c.gpr[4]) == 5) g.memory().write32(c.gpr[4], 0);
        });
        g.stub(lg::kUnloadAll, [this](Cpu&) { log.push_back("unload_all"); });
        g.stub(0x80009548u, [](Cpu& c) { c.gpr[3] = kPlayerList; });
        g.stub(0x80010244u, [](Cpu& c) {
            require(c.gpr[3] == kPlayerList && c.gpr[4] == 0, "player 0 query");
            c.gpr[3] = kPlayer0;
        });
    }
    void write_states(const PoolScript& s) {
        for (u32 i = 0; i < 32; ++i) g.memory().write32(kLand + 0xC0 * i, static_cast<u32>(s.state[i]));
        frozen = s.frozen;
    }
    bool same_states(const PoolScript& s) {
        for (u32 i = 0; i < 32; ++i)
            if (static_cast<s32>(g.memory().peek32(kLand + 0xC0 * i)) != s.state[i]) return false;
        return true;
    }
};

float pick_coord(Rng& rng) {
    // Integer-valued coordinates on a small grid so that p == min and p == max happen often; now and then a NaN,
    // an infinity or a signed zero.
    const u32 r = rng.next() % 64u;
    if (r == 0) return std::numeric_limits<float>::quiet_NaN();
    if (r == 1) return std::numeric_limits<float>::infinity();
    if (r == 2) return -std::numeric_limits<float>::infinity();
    if (r == 3) return -0.0f;
    return static_cast<float>(static_cast<int>(rng.next() % 41u) - 20) * 5.0f;
}

ls::Bdt random_bdt(Rng& rng, int max_records) {
    ls::Bdt bdt;
    std::snprintf(bdt.name.data(), bdt.name.size(), "stg%04u", static_cast<unsigned>(rng.next() % 10000u));
    bdt.count = static_cast<s32>(rng.next() % static_cast<u32>(max_records + 1));
    for (s32 r = 0; r < bdt.count; ++r) {
        ls::BdtRecord rec;
        rec.block = (rng.next() % 8u == 0) ? static_cast<s32>(rng.next() % 168u) : static_cast<s32>(rng.next() % 12u);
        for (int k = 0; k < 3; ++k) {
            rec.min[k] = static_cast<float>(static_cast<int>(rng.next() % 31u) - 15) * 5.0f;
            rec.max[k] = rec.min[k] + static_cast<float>(rng.next() % 9u) * 5.0f;
        }
        rec.word1c = 80;
        bdt.records.push_back(rec);
    }
    return bdt;
}

// ---- 1. PointInBox ------------------------------------------------------------------------------------------------
void test_point_in_box(Guest& g) {
    g.clear_stubs();
    GuestPool pool(g);
    GuestMemory& m = g.memory();
    Rng rng;
    unsigned cases = 0, control = 0;
    const auto closed_max = [](const float mn[3], const float mx[3], const ls::Vec3& p) {
        const float c[3] = {p.x, p.y, p.z};
        for (int k = 0; k < 3; ++k)
            if (c[k] < mn[k] || c[k] > mx[k]) return false;
        return true;
    };
    for (int i = 0; i < 40000; ++i) {
        float mn[3], mx[3];
        ls::Vec3 p{pick_coord(rng), pick_coord(rng), pick_coord(rng)};
        for (int k = 0; k < 3; ++k) {
            mn[k] = pick_coord(rng);
            mx[k] = (rng.next() & 1u) ? pick_coord(rng) : mn[k] + 5.0f;
        }
        for (int k = 0; k < 3; ++k) {
            m.write32(kScratch + 4 * k, fbits(mn[k]));
            m.write32(kScratch + 0x10 + 4 * k, fbits(mx[k]));
        }
        const bool use_player = (rng.next() & 3u) == 0;
        const u32 target = use_player ? kPlayer0 : kPoint;
        m.write32(target, fbits(p.x));
        m.write32(target + 4, fbits(p.y));
        m.write32(target + 8, fbits(p.z));
        g.call(kPointInBox.entry, {kTbm, kScratch, kScratch + 0x10, use_player ? 0u : kPoint});
        const bool original = (g.r3() & 0xFFu) != 0;
        const bool native = ls::BlockManage::point_in_box(mn, mx, p);
        check(original == native, "PointInBox case " + std::to_string(i));
        if (original != closed_max(mn, mx, p)) ++control;
        ++cases;
    }
    check(control > 0, "PointInBox negative control (closed max) was not detected");
    std::printf("PASS-SECTION PointInBox: %u cases (grid coordinates with equal faces, NaN, +-inf, -0; point and "
                "player-0 forms); negative control (closed max) differs in %u\n", cases, control);
}

// ---- 2. BuildMask / Stream / Exec over frame sequences ---------------------------------------------------------------
struct RunResult {
    unsigned frames = 0, requests = 0, unloads = 0, refusals = 0;
};

// Runs `frames` frames of `entry` (Exec, or BuildMask then Stream separately) on the guest and on the native object
// from the same random start; returns false at the first difference (reported when report is set).
bool run_tbm_sequence(Guest& g, GuestPool& pool, Rng& rng, ls::BlockManageErrata errata, bool report, RunResult& out) {
    GuestMemory& m = g.memory();
    ls::Bdt bdt = random_bdt(rng, 30);
    write_bdt_be(m, bdt);
    auto shared = std::make_shared<ls::Bdt>(bdt);
    ls::BlockManage native(errata);
    native.set_bdt(shared);
    NativePool np;
    // Start state: random current buffer, random old masks (0/1 and, rarely, other values), no slots.
    ls::BlockManage::Fields f;
    f.current = static_cast<s32>(rng.next() & 1u);
    for (int b = 0; b < 2; ++b)
        for (int i = 0; i < ls::kBlocks; ++i) {
            const u32 r = rng.next() % 16u;
            f.masks[b][i] = static_cast<s16>(r == 0 ? 1 : (r == 1 ? static_cast<s16>(rng.next()) : 0));
        }
    f.slots.fill(ls::kNoSlot);
    f.grace = static_cast<s32>(rng.next() % 4u) - 1;
    f.not_ready = static_cast<u8>(rng.next() & 1u);
    native.load_fields(f);
    ls::Vec3 point{};
    write_tbm(m, f, kBdt, 0);
    np.s = PoolScript{};
    pool.write_states(np.s);
    pool.log.clear();
    const bool exec_form = (rng.next() & 1u) != 0;
    for (int frame = 0; frame < 60; ++frame) {
        // The world between frames: slot states advance, the freeze flag flips, overrides and a force flip are
        // set, the point moves or falls back to player 0, the grace counter is set now and then.
        for (int s = 0; s < 32; ++s) {
            s32& st = np.s.state[static_cast<std::size_t>(s)];
            const u32 r = rng.next() % 4u;
            if (st == 1 && r) st = 2;
            else if (st == 2 && r == 1) st = 4;
            else if (st == 2 && r == 2) st = 5;  // empty block or no COLI
            else if (st == 4 && r) st = 5;
        }
        if (rng.next() % 6u == 0) np.s.frozen = !np.s.frozen;
        if (rng.next() % 5u == 0) {  // fill the pool with in-flight slots so requests are refused
            for (int s = 0; s < 32; ++s)
                if (np.s.state[static_cast<std::size_t>(s)] == 0 && (rng.next() & 1u)) np.s.state[static_cast<std::size_t>(s)] = 2;
        }
        pool.write_states(np.s);
        for (int k = static_cast<int>(rng.next() % 4u); k > 0; --k) {
            const s32 b = static_cast<s32>(rng.next() % 12u);
            const s32 v = static_cast<s32>(rng.next() % 5u) - 1;
            native.set_override(b, v);
            g.call(kSetOverride.entry, {kTbm, static_cast<u32>(b), static_cast<u32>(v)});
        }
        if (rng.next() % 7u == 0) {
            native.force_flip();
            g.call(kForceFlip.entry, {kTbm});
        }
        if (rng.next() % 9u == 0) {
            native.set_grace(2);
            m.write32(kTbm + lg::kTbmGrace, 2);
        }
        point = {pick_coord(rng), pick_coord(rng), pick_coord(rng)};
        const bool use_point = (rng.next() & 3u) != 0;
        native.set_point(use_point ? &point : nullptr);
        g.call(kSetPoint.entry, {kTbm, use_point ? kPoint : 0u});
        const u32 tgt = use_point ? kPoint : kPlayer0;
        m.write32(tgt, fbits(point.x));
        m.write32(tgt + 4, fbits(point.y));
        m.write32(tgt + 8, fbits(point.z));
        const auto player0 = [&point] { return point; };
        if (exec_form) {
            g.call(kExec.entry, {kTbm});
            native.exec(np, player0);
        } else {
            g.call(kBuildMask.entry, {kTbm});
            native.build_mask(player0);
            g.call(kStream.entry, {kTbm});
            native.stream(np);
        }
        ++out.frames;
        const std::size_t before = g_failures;
        if (report) {
            same_tbm(m, native, "TBlockManage frame " + std::to_string(frame));
            check(pool.log == np.s.log, "land calls frame " + std::to_string(frame));
            check(pool.same_states(np.s), "slot states frame " + std::to_string(frame));
            if (g_failures != before) return false;
        } else {
            // Control run: silent; any difference counts as detected.
            bool same = pool.log == np.s.log && pool.same_states(np.s) &&
                        m.peek8(kTbm + lg::kTbmNotReady) == native.not_ready() &&
                        m.peek8(kTbm + lg::kTbmReadyLatch) == native.ready_latched();
            if (!same) return false;
        }
        for (const auto& e : np.s.log) {
            if (e.rfind("request", 0) == 0) ++out.requests;
            if (e.rfind("unload", 0) == 0) ++out.unloads;
        }
        if (np.s.frozen) ++out.refusals;
        pool.log.clear();
        np.s.log.clear();
    }
    return true;
}

void test_tbm_frames(Guest& g) {
    g.clear_stubs();
    GuestPool pool(g);
    Rng rng;
    rng.s = 0x1234ABCD5678EF01ull;
    RunResult r;
    unsigned sequences = 0;
    for (int i = 0; i < 300; ++i, ++sequences)
        if (!run_tbm_sequence(g, pool, rng, {}, true, r)) break;
    // Negative control: the native erratum (refused block counts as not ready) must be told apart.
    Rng crng;
    crng.s = 0x1234ABCD5678EF01ull;
    RunResult cr;
    unsigned detected = 0;
    ls::BlockManageErrata fix;
    fix.refused_block_not_ready = true;
    for (int i = 0; i < 300; ++i)
        if (!run_tbm_sequence(g, pool, crng, fix, false, cr)) ++detected;
    check(detected > 0, "TBlockManage negative control (readiness erratum on) was not detected");
    std::printf("PASS-SECTION TBlockManage frames: %u sequences x 60 frames (Exec and BuildMask+Stream forms; "
                "BDTs of 0-30 records, ids 0..167, overrides -1..3, force flips, grace, point and player 0, slot "
                "states 0/1/2/4/5, freeze and full-pool refusals): %u requests, %u unloads; all fields, slot states "
                "and land calls equal; negative control (readiness erratum) differs in %u sequences\n",
                sequences, r.requests, r.unloads, detected);
}

// ---- 3. queries: IsInMask, GetSlot, IsLoading, IsResident, BlocksAtPoint, AnyLoading, MakeBlockListAt -------------
void test_queries(Guest& g) {
    g.clear_stubs();
    GuestPool pool(g);
    GuestMemory& m = g.memory();
    Rng rng;
    rng.s = 0xFEEDFACE01234567ull;
    unsigned cases = 0;
    std::vector<std::pair<u32, u32>> heap_allocs;
    g.stub(0x80049BB8u, [&](Cpu& c) {  // heap alloc (size, heap)
        heap_allocs.push_back({c.gpr[3], c.gpr[4]});
        c.gpr[3] = g.heap_alloc(c.gpr[3]);
    });
    std::vector<u32> frees;
    g.stub(0x80049B5Cu, [&](Cpu& c) { frees.push_back(c.gpr[3]); });
    g.stub(0x803A1380u, [&](Cpu& c) { c.gpr[3] = g.heap_alloc(c.gpr[3]); });  // operator new
    g.stub(0x800097E0u, [](Cpu&) {});                                          // shared count ++
    g.stub(0x8003A010u, [](Cpu&) {});                                          // shared_ptr release
    g.stub(0x8003A060u, [&](Cpu& c) {  // weak -> shared lock: copy {ptr, ctrl}
        m.write32(c.gpr[3], m.peek32(c.gpr[4]));
        m.write32(c.gpr[3] + 4, m.peek32(c.gpr[4] + 4));
    });
    g.stub(0x8003A258u, [&](Cpu& c) {  // shared_ptr from the raw list
        m.write32(c.gpr[3], c.gpr[4]);
        m.write32(c.gpr[3] + 4, 0x81781000u);
    });
    m.write32(lg::kRegistry, kTbm);
    unsigned control = 0;
    for (int i = 0; i < 3000; ++i) {
        ls::Bdt bdt = random_bdt(rng, 24);
        write_bdt_be(m, bdt);
        ls::BlockManage n;
        n.set_bdt(std::make_shared<ls::Bdt>(bdt));
        ls::BlockManage::Fields f;
        f.current = static_cast<s32>(rng.next() & 1u);
        for (int b = 0; b < 2; ++b)
            for (int k = 0; k < ls::kBlocks; ++k) f.masks[b][k] = static_cast<s16>((rng.next() % 3u) == 0);
        NativePool np;
        for (int s = 0; s < 32; ++s) np.s.state[s] = static_cast<s32>(rng.next() % 7u);
        f.slots.fill(ls::kNoSlot);
        for (int k = 0; k < ls::kBlocks; ++k)
            if (rng.next() % 3u == 0) f.slots[k] = static_cast<ls::SlotIndex>(rng.next() % 32u);
        n.load_fields(f);
        write_tbm(m, f, kBdt, 0);
        pool.write_states(np.s);
        for (int k = 0; k < 24; ++k) {
            const s32 b = static_cast<s32>(rng.next() % 168u);
            const s32 mode = static_cast<s32>(rng.next() % 5u) - 1;
            g.call(kIsInMask.entry, {kTbm, static_cast<u32>(b), static_cast<u32>(mode)});
            check(((g.r3() & 0xFF) != 0) == n.is_in_mask(b, mode), "IsInMask");
            g.call(kGetSlot.entry, {kTbm, static_cast<u32>(b)});
            check(slot_index(g.r3()) == n.slot(b), "GetSlot");
            g.call(kIsLoading.entry, {kTbm, static_cast<u32>(b)});
            check(((g.r3() & 0xFF) != 0) == n.is_loading(np, b), "IsLoading");
            g.call(kIsResident.entry, {kTbm, static_cast<u32>(b)});
            check(((g.r3() & 0xFF) != 0) == n.is_resident(np, b), "IsResident");
            cases += 4;
        }
        // BlocksAtPoint and MakeBlockListAt at a point (or player 0).
        ls::Vec3 p{pick_coord(rng), pick_coord(rng), pick_coord(rng)};
        const bool use_point = (rng.next() & 3u) != 0;
        const u32 tgt = use_point ? kPoint : kPlayer0;
        m.write32(tgt, fbits(p.x));
        m.write32(tgt + 4, fbits(p.y));
        m.write32(tgt + 8, fbits(p.z));
        const auto player0 = [&p] { return p; };
        heap_allocs.clear();
        g.call(kBlocksAtPoint.entry, {kTbm, kScratch, use_point ? kPoint : 0u});
        const s32 count = static_cast<s32>(g.r3());
        const auto ids = n.blocks_at_point(use_point ? &p : nullptr, player0);
        bool same = count == static_cast<s32>(ids.size());
        if (count > 0) {
            same = same && heap_allocs.size() == 1 && heap_allocs[0].first == static_cast<u32>(count * 2) &&
                   heap_allocs[0].second == 2;
            const u32 list = m.peek32(kScratch);
            for (s32 k = 0; same && k < count; ++k) same = static_cast<s16>(m.peek16(list + 2 * k)) == ids[static_cast<std::size_t>(k)];
        } else {
            same = same && heap_allocs.empty() && m.peek32(kScratch) == 0;
        }
        check(same, "BlocksAtPoint");
        // Control: a closed-interval variant gives other ids somewhere.
        {
            std::vector<s16> alt;
            std::array<u8, 168> seen{};
            for (const auto& rec : bdt.records) {
                bool in = true;
                const float c[3] = {p.x, p.y, p.z};
                for (int k = 0; k < 3; ++k) in = in && !(c[k] < rec.min[k]) && !(c[k] > rec.max[k]);
                if (in) seen[static_cast<std::size_t>(rec.block)] = 1;
            }
            for (int b = 0; b < 168; ++b) if (seen[b]) alt.push_back(static_cast<s16>(b));
            if (alt != ids) ++control;
        }
        g.call(kMakeList.entry, {kScratch + 0x100, use_point ? kPoint : 0u});
        const u32 raw = m.peek32(kScratch + 0x100);
        const auto shared = ls::make_block_list_at(&n, use_point ? &p : nullptr, player0);
        same = (raw == 0) == (shared == nullptr);
        if (raw && shared) {
            same = static_cast<s32>(m.peek32(raw)) == static_cast<s32>(shared->ids.size());
            for (std::size_t k = 0; same && k < shared->ids.size(); ++k)
                same = static_cast<s16>(m.peek16(raw + 4 + 2 * static_cast<u32>(k))) == shared->ids[k];
        }
        check(same, "MakeBlockListAt");
        // AnyLoading over a list the caller holds (weak {ptr, ctrl}; ptr 0 = expired).
        ls::BlockList list;
        for (int k = static_cast<int>(rng.next() % 6u); k > 0; --k) list.ids.push_back(static_cast<s16>(rng.next() % 168u));
        const bool expired = rng.next() % 8u == 0;
        const u32 obj = kScratch + 0x200;
        m.write32(obj, static_cast<u32>(list.ids.size()));
        for (std::size_t k = 0; k < list.ids.size(); ++k) m.write16(obj + 4 + 2 * static_cast<u32>(k), static_cast<u16>(list.ids[k]));
        m.write32(kScratch + 0x300, expired ? 0u : obj);
        m.write32(kScratch + 0x304, 0x81781000u);
        g.call(kAnyLoading.entry, {kScratch + 0x300});
        check(((g.r3() & 0xFF) != 0) == n.any_loading(np, expired ? nullptr : &list), "AnyLoading");
        cases += 3;
    }
    // No TBlockManage: AnyLoading 0, MakeBlockListAt empty.
    m.write32(lg::kRegistry, 0);
    m.write32(kScratch + 0x300, kScratch + 0x200);
    g.call(kAnyLoading.entry, {kScratch + 0x300});
    check(g.r3() == 0, "AnyLoading without TBlockManage");
    g.call(kMakeList.entry, {kScratch + 0x100, kPoint});
    check(m.peek32(kScratch + 0x100) == 0 && ls::make_block_list_at(nullptr, nullptr, {}) == nullptr,
          "MakeBlockListAt without TBlockManage");
    m.write32(lg::kRegistry, kTbm);
    check(control > 0, "BlocksAtPoint negative control (closed interval) was not detected");
    std::printf("PASS-SECTION queries: %u cases (IsInMask modes -1..3, GetSlot, IsLoading, IsResident, BlocksAtPoint "
                "with its heap allocation, MakeBlockListAt, AnyLoading incl. expired and no TBlockManage); negative "
                "control differs in %u\n", cases, control);
}

// ---- 4. SetBDT (and the texCM name through the real sprintf), Reset --------------------------------------------
void test_set_bdt_reset(Guest& g) {
    g.clear_stubs();
    GuestPool pool(g);
    GuestMemory& m = g.memory();
    Rng rng;
    rng.s = 0x0BADC0DE0BADC0DEull;
    std::vector<std::string> texcm;
    g.stub(lg::kLoadTexCM, [&](Cpu& c) {
        require(c.gpr[3] == kLand && c.gpr[5] == 0, "LoadTexCM arguments");
        texcm.push_back(gstr(m, c.gpr[4]));
        c.gpr[3] = 1;
    });
    unsigned cases = 0, control = 0;
    for (int i = 0; i < 400; ++i) {
        // A little-endian BDT as on the disc; counts up to 175 (the clamp at 168), ids in range.
        const s32 file_count = (i % 25 == 0) ? 168 + static_cast<s32>(rng.next() % 8u) : static_cast<s32>(rng.next() % 40u);
        std::vector<u8> bytes(0x44 + 0x20 * static_cast<std::size_t>(file_count));
        char name[0x40] = {};
        std::snprintf(name, sizeof name, "stg%04u", static_cast<unsigned>(rng.next() % 10000u));
        std::memcpy(bytes.data(), name, 0x40);
        const auto le = [&](std::size_t at, u32 v) {
            for (int k = 0; k < 4; ++k) bytes[at + k] = static_cast<u8>(v >> (8 * k));
        };
        le(0x40, static_cast<u32>(file_count));
        for (s32 r = 0; r < file_count; ++r) {
            const std::size_t at = 0x44 + 0x20 * static_cast<std::size_t>(r);
            le(at, rng.next() % 168u);
            for (int k = 0; k < 6; ++k) le(at + 4 + 4 * k, fbits(pick_coord(rng)));
            le(at + 0x1C, rng.next());
        }
        m.write_block(kBdt, bytes.data(), bytes.size());
        texcm.clear();
        g.call(kSetBdt.entry, {kTbm, kBdt});
        const auto parsed = ls::parse_bdt(bytes);
        bool same = parsed.has_value() && g.r3() == 1 && m.peek32(kTbm + lg::kTbmBdt) == kBdt &&
                    static_cast<s32>(m.peek32(kBdt + 0x40)) == parsed->count && texcm.size() == 1 &&
                    texcm[0] == ls::texcm_path(*parsed);
        for (std::size_t r = 0; same && r < parsed->records.size(); ++r) {
            const u32 at = kBdt + 0x44 + 0x20 * static_cast<u32>(r);
            const ls::BdtRecord& rec = parsed->records[r];
            same = static_cast<s32>(m.peek32(at)) == rec.block && m.peek32(at + 0x1C) == rec.word1c;
            for (int k = 0; k < 3 && same; ++k)
                same = m.peek32(at + 4 + 4 * k) == fbits(rec.min[k]) && m.peek32(at + 0x10 + 4 * k) == fbits(rec.max[k]);
        }
        check(same, "SetBDT case " + std::to_string(i));
        if (file_count >= 168 && static_cast<s32>(m.peek32(kBdt + 0x40)) != file_count) ++control;  // unclamped native
        ++cases;
    }
    g.call(kSetBdt.entry, {kTbm, 0});
    check(g.r3() == 0, "SetBDT(null)");
    // Reset: random object bytes; the original frees the BDT, unloads all, zeroes +0x44..+0x977, clears +0x979.
    std::vector<u32> frees;
    g.stub(0x80049B5Cu, [&](Cpu& c) { frees.push_back(c.gpr[3]); });
    for (int i = 0; i < 50; ++i) {
        std::vector<u8> before(lg::kTbmSize);
        for (auto& b : before) b = static_cast<u8>(rng.next());
        if (i % 2) std::memset(before.data() + lg::kTbmBdt, 0, 4);
        m.write_block(kTbm, before.data(), before.size());
        frees.clear();
        pool.log.clear();
        g.call(kReset.entry, {kTbm});
        std::vector<u8> after(lg::kTbmSize);
        m.peek_block(kTbm, after.data(), after.size());
        std::vector<u8> expect = before;
        std::memset(expect.data() + lg::kTbmBdt, 0, 4);
        std::memset(expect.data() + 0x44, 0, 0x934);
        expect[lg::kTbmReadyLatch] = 0;
        const u32 old_bdt = (u32{before[0x34]} << 24) | (u32{before[0x35]} << 16) | (u32{before[0x36]} << 8) | before[0x37];
        check(after == expect && pool.log == std::vector<std::string>{"unload_all"} &&
                  frees == (old_bdt ? std::vector<u32>{old_bdt} : std::vector<u32>{}),
              "Reset bytes");
        // The native reset on the same fields.
        ls::BlockManage n;
        ls::BlockManage::Fields f;
        f.not_ready = before[lg::kTbmNotReady];
        f.ready_latched = before[lg::kTbmReadyLatch];
        f.grace = 7;
        f.current = 1;
        f.slots.fill(3);
        f.list = {1, 2};
        n.load_fields(f);
        n.set_bdt(std::make_shared<ls::Bdt>());
        NativePool np;
        n.reset(np);
        bool zero = n.bdt() == nullptr && n.current() == 0 && n.resident_list().empty() && n.ready_latched() == 0 &&
                    n.not_ready() == before[lg::kTbmNotReady] && n.grace() == 7 &&
                    np.s.log == std::vector<std::string>{"unload_all"};
        for (int k = 0; k < ls::kBlocks; ++k)
            zero = zero && n.slots()[k] == ls::kNoSlot && n.overrides()[k] == 0 && n.mask(0)[k] == 0 && n.mask(1)[k] == 0;
        check(zero, "native Reset");
        ++cases;
    }
    check(control > 0, "SetBDT negative control (no clamp) was not detected");
    std::printf("PASS-SECTION SetBDT / Reset: %u cases (little-endian BDTs with 0-39 and 168-175 records: swapped "
                "words, clamped count, texCM name through the original sprintf; Reset of random objects keeps "
                "+0x978 and the grace counter); negative control (no clamp) differs in %u\n", cases, control);
}

// =====================================================================================================================
// Land manager, loader: the seams scripted identically on both sides
// =====================================================================================================================

// One ONE object's script: its members (index 2 ..), whether its open is accepted, after how many polls it is
// ready, and the values its loads return.
struct ArcScript {
    std::vector<std::string> members;
    bool open_ok = true;
    int ready_after = 0;
};

struct Shared {
    std::deque<bool> alloc;         // results of the ONE allocations, in order (empty = success)
    std::vector<ArcScript> arcs;    // by creation order
    std::map<std::string, s32> named;  // find_member_named answers
    std::vector<std::string> log;
};

std::string hex(u64 v) {
    char b[24];
    std::snprintf(b, sizeof b, "%llx", static_cast<unsigned long long>(v));
    return b;
}
u64 dict_value(int arc, s32 index) { return 0x70000000u + static_cast<u64>(arc) * 0x100u + static_cast<u64>(index); }
ls::AnimHandle anim_for(u64 world) { return {static_cast<u16>(world & 0xFFFFu), static_cast<s16>((world >> 4) & 0x7FFF)}; }
bool anim_live(const ls::AnimHandle& h) { return ((h.index ^ static_cast<u16>(h.serial)) & 1u) != 0; }

std::int32_t find_in(const ArcScript& a, const std::string& tag, s32 from) {
    for (s32 i = std::max(from, 2); i < static_cast<s32>(a.members.size()) + 2; ++i)
        if (a.members[static_cast<std::size_t>(i - 2)].find(tag) != std::string::npos) return i;
    return -1;
}

class NativeSeams final : public ls::ArchiveApi, public ls::ContentApi {
public:
    Shared& s;
    std::map<ls::ArchiveHandle, int> ids;  // handle -> creation index
    std::map<ls::ArchiveHandle, int> polls;
    std::deque<std::pair<std::string, std::function<void(u64)>>> pending;  // (event, callback)
    std::deque<bool> alloc;  // this side's copy of the allocation script
    explicit NativeSeams(Shared& shared) : s(shared), alloc(shared.alloc) {}
    int id(ls::ArchiveHandle a) const { return ids.at(a); }
    // ArchiveApi
    ls::ArchiveHandle create(const char* name) override {
        bool ok = true;
        if (!alloc.empty()) {
            ok = alloc.front();
            alloc.pop_front();
        }
        if (!ok) return 0;
        const int k = static_cast<int>(ids.size());
        const ls::ArchiveHandle h = 0x1000u + static_cast<u64>(k);
        ids[h] = k;
        s.log.push_back("create#" + std::to_string(k) + " " + (name ? name : "-"));
        return h;
    }
    bool open_async(ls::ArchiveHandle a, const char* path) override {
        s.log.push_back("open#" + std::to_string(id(a)) + " " + path);
        return s.arcs[static_cast<std::size_t>(id(a))].open_ok;
    }
    bool ready(ls::ArchiveHandle a) override {
        s.log.push_back("ready#" + std::to_string(id(a)));
        return polls[a]++ >= s.arcs[static_cast<std::size_t>(id(a))].ready_after;
    }
    std::int32_t member_count(ls::ArchiveHandle a) override {
        return static_cast<s32>(s.arcs[static_cast<std::size_t>(id(a))].members.size());
    }
    const char* member_name(ls::ArchiveHandle a, std::int32_t index) override {
        s.log.push_back("name#" + std::to_string(id(a)) + " " + std::to_string(index));
        const auto& m = s.arcs[static_cast<std::size_t>(id(a))].members;
        if (index < 2 || index >= static_cast<s32>(m.size()) + 2) return nullptr;
        return m[static_cast<std::size_t>(index - 2)].c_str();
    }
    std::int32_t find_member(ls::ArchiveHandle a, const char* tag, std::int32_t from) override {
        s.log.push_back("find#" + std::to_string(id(a)) + " " + tag + " " + std::to_string(from));
        return find_in(s.arcs[static_cast<std::size_t>(id(a))], tag, from);
    }
    std::int32_t find_member_named(ls::ArchiveHandle a, const char* name) override {
        s.log.push_back("findnamed#" + std::to_string(id(a)) + " " + name);
        return s.named.count(name) ? s.named.at(name) : -1;
    }
    void load_world_async(ls::ArchiveHandle a, std::int32_t index, std::function<void(ls::WorldHandle)> done) override {
        const std::string e = "loadw#" + std::to_string(id(a)) + " " + std::to_string(index);
        s.log.push_back(e);
        pending.push_back({e, std::move(done)});
    }
    void load_dict_async(ls::ArchiveHandle a, std::int32_t index, std::function<void(ls::DictHandle)> done) override {
        const std::string e = "loadd#" + std::to_string(id(a)) + " " + std::to_string(index);
        s.log.push_back(e);
        pending.push_back({e, std::move(done)});
    }
    ls::DictHandle load_dict_sync(ls::ArchiveHandle a, std::int32_t index) override {
        s.log.push_back("dictsync#" + std::to_string(id(a)) + " " + std::to_string(index));
        return dict_value(id(a), index);
    }
    void destroy(ls::ArchiveHandle a) override { s.log.push_back("destroy#" + std::to_string(id(a))); }
    // ContentApi
    void set_current_dict(ls::DictHandle d) override { s.log.push_back("setdict " + hex(d)); }
    void destroy_world(ls::WorldHandle w, int line) override { s.log.push_back("dworld " + hex(w) + " " + std::to_string(line)); }
    void destroy_dict(ls::DictHandle d, int line) override { s.log.push_back("ddict " + hex(d) + " " + std::to_string(line)); }
    ls::AnimHandle register_animation(ls::WorldHandle w, const char* name) override {
        s.log.push_back("anim " + hex(w) + " " + name);
        return anim_for(w);
    }
    bool animation_live(const ls::AnimHandle& h) override {
        s.log.push_back("live " + std::to_string(h.index) + " " + std::to_string(h.serial));
        return anim_live(h);
    }
    void unregister_animation(const ls::AnimHandle& h) override {
        s.log.push_back("unanim " + std::to_string(h.index) + " " + std::to_string(h.serial));
    }
    void prepare_world(ls::WorldHandle w) override { s.log.push_back("envmap " + hex(w)); }
    void filter_texcm(ls::DictHandle d) override { s.log.push_back("filter " + hex(d)); }
    void busy_add(const void*) override { s.log.push_back("busy+"); }
    void busy_remove(const void*) override { s.log.push_back("busy-"); }
};

// The same seams for the original: stubs over the guest.
struct GuestSeams {
    Guest& g;
    Shared& s;
    std::map<u32, int> ids;
    std::map<u32, int> polls;
    std::map<std::pair<int, s32>, u32> names;  // guest copies of member names
    struct Pending {
        std::string event;
        u32 cb, ctx;
    };
    std::deque<Pending> pending;
    std::vector<std::pair<u32, s32>> tex_sprintf;  // (r5 stage, r6 n) of the `_TEX` name's sprintf
    std::deque<bool> alloc;  // this side's copy of the allocation script
    GuestSeams(Guest& guest, Shared& shared) : g(guest), s(shared), alloc(shared.alloc) {
        GuestMemory& m = g.memory();
        g.stub(lg::kGetLandManager, [](Cpu& c) { c.gpr[3] = kLand; });
        g.stub(0x803A1380u, [this](Cpu& c) {  // operator new
            const u32 size = c.gpr[3];
            bool ok = true;
            if (size == 0x58u && !alloc.empty()) {
                ok = alloc.front();
                alloc.pop_front();
            }
            c.gpr[3] = ok ? g.heap_alloc(size) : 0u;
        });
        g.stub(0x803A1334u, [](Cpu&) {});  // operator delete (heap plumbing, not a seam)
        g.stub(0x8004CFD8u, [this, &m](Cpu& c) {  // ONE ctor (arc, name, 0)
            const int k = static_cast<int>(ids.size());
            ids[c.gpr[3]] = k;
            s.log.push_back("create#" + std::to_string(k) + " " + (c.gpr[4] ? gstr(m, c.gpr[4]) : std::string("-")));
            // [arc+0x34]+0x10 = member count, as the loader reads it.
            const u32 header = g.heap_alloc(0x20);
            m.write32(c.gpr[3] + 0x34, header);
            const auto& arcs = s.arcs;
            m.write32(header + 0x10, k < static_cast<int>(arcs.size()) ? static_cast<u32>(arcs[static_cast<std::size_t>(k)].members.size()) : 0u);
        });
        g.stub(0x8004CC94u, [this, &m](Cpu& c) {
            const int k = ids.at(c.gpr[3]);
            s.log.push_back("open#" + std::to_string(k) + " " + gstr(m, c.gpr[4]));
            c.gpr[3] = s.arcs[static_cast<std::size_t>(k)].open_ok ? 1u : 0u;
        });
        g.stub(0x8004CB20u, [this](Cpu& c) {
            const int k = ids.at(c.gpr[3]);
            s.log.push_back("ready#" + std::to_string(k));
            c.gpr[3] = polls[c.gpr[3]]++ >= s.arcs[static_cast<std::size_t>(k)].ready_after ? 1u : 0u;
        });
        g.stub(0x8004CA50u, [this, &m](Cpu& c) {
            const int k = ids.at(c.gpr[3]);
            const s32 index = static_cast<s32>(c.gpr[4]);
            s.log.push_back("name#" + std::to_string(k) + " " + std::to_string(index));
            const auto& mem = s.arcs[static_cast<std::size_t>(k)].members;
            if (index < 2 || index >= static_cast<s32>(mem.size()) + 2) {
                c.gpr[3] = 0;
                return;
            }
            auto it = names.find({k, index});
            if (it == names.end()) {
                // A NUL-padded 0x40-byte field, as in the ONE directory.
                const u32 at = g.heap_alloc(0x40);
                fill(m, at, 0x40, 0);
                const std::string& n = mem[static_cast<std::size_t>(index - 2)];
                m.write_block(at, n.c_str(), n.size() + 1);
                it = names.emplace(std::make_pair(k, index), at).first;
            }
            c.gpr[3] = it->second;
        });
        g.stub(0x8004C878u, [this, &m](Cpu& c) {
            const int k = ids.at(c.gpr[3]);
            const std::string tag = gstr(m, c.gpr[4]);
            const s32 from = static_cast<s32>(c.gpr[5]);
            s.log.push_back("find#" + std::to_string(k) + " " + tag + " " + std::to_string(from));
            c.gpr[3] = static_cast<u32>(find_in(s.arcs[static_cast<std::size_t>(k)], tag, from));
        });
        g.stub(0x8004C938u, [this, &m](Cpu& c) {
            const int k = ids.at(c.gpr[3]);
            const std::string name = gstr(m, c.gpr[4]);
            s.log.push_back("findnamed#" + std::to_string(k) + " " + name);
            c.gpr[3] = static_cast<u32>(s.named.count(name) ? s.named.at(name) : -1);
        });
        g.stub(0x8004B318u, [this](Cpu& c) {
            const std::string e = "loadw#" + std::to_string(ids.at(c.gpr[3])) + " " + std::to_string(static_cast<s32>(c.gpr[4]));
            s.log.push_back(e);
            pending.push_back({e, c.gpr[5], c.gpr[6]});
        });
        g.stub(0x8004BF68u, [this](Cpu& c) {
            const int k = ids.at(c.gpr[3]);
            const s32 index = static_cast<s32>(c.gpr[4]);
            if (c.gpr[5] == 0) {
                s.log.push_back("dictsync#" + std::to_string(k) + " " + std::to_string(index));
                c.gpr[3] = static_cast<u32>(dict_value(k, index));
            } else {
                const std::string e = "loadd#" + std::to_string(k) + " " + std::to_string(index);
                s.log.push_back(e);
                pending.push_back({e, c.gpr[5], c.gpr[6]});
                c.gpr[3] = 0;
            }
        });
        g.stub(0x8004CF90u, [this](Cpu& c) {
            require(c.gpr[4] == 1, "archive destroy flag");
            s.log.push_back("destroy#" + std::to_string(ids.at(c.gpr[3])));
        });
        g.stub(0x8048E114u, [this](Cpu& c) { s.log.push_back("setdict " + hex(c.gpr[3])); });
        g.stub(0x80043A8Cu, [this](Cpu& c) {
            require(gstr(g.memory(), c.gpr[4]) == "LandManager.cpp", "world destroy file");
            s.log.push_back("dworld " + hex(c.gpr[3]) + " " + std::to_string(c.gpr[5]));
        });
        g.stub(0x80043A68u, [this](Cpu& c) {
            require(gstr(g.memory(), c.gpr[4]) == "LandManager.cpp", "dict destroy file");
            s.log.push_back("ddict " + hex(c.gpr[3]) + " " + std::to_string(c.gpr[5]));
        });
        g.stub(0x80013BC4u, [](Cpu& c) { c.gpr[3] = 0x81781100u; });  // material-animation manager
        g.stub(0x8004FBD0u, [this, &m](Cpu& c) {  // register (&h, mgr, world, 0, name, 0, 0)
            require(c.gpr[4] == 0x81781100u && c.gpr[6] == 0 && c.gpr[8] == 0 && c.gpr[9] == 0, "anim register args");
            s.log.push_back("anim " + hex(c.gpr[5]) + " " + gstr(m, c.gpr[7]));
            const ls::AnimHandle h = anim_for(c.gpr[5]);
            m.write16(c.gpr[3], h.index);
            m.write16(c.gpr[3] + 2, static_cast<u16>(h.serial));
        });
        g.stub(0x80045AC0u, [this, &m](Cpu& c) {  // handle resolve
            const ls::AnimHandle h{m.peek16(c.gpr[3]), static_cast<s16>(m.peek16(c.gpr[3] + 2))};
            s.log.push_back("live " + std::to_string(h.index) + " " + std::to_string(h.serial));
            c.gpr[3] = anim_live(h) ? 0x81781200u : 0u;
        });
        g.stub(0x8004F9F4u, [this, &m](Cpu& c) {
            require(c.gpr[3] == 0x81781100u, "anim unregister manager");
            s.log.push_back("unanim " + std::to_string(m.peek16(c.gpr[4])) + " " +
                            std::to_string(static_cast<s16>(m.peek16(c.gpr[4] + 2))));
        });
        g.stub(0x80038148u, [this](Cpu& c) { s.log.push_back("envmap " + hex(c.gpr[3])); });
        g.stub(0x80014534u, [](Cpu& c) { c.gpr[3] = 0x81781300u; });
        g.stub(0x80039640u, [this](Cpu& c) {
            require(c.gpr[3] == 0x81781300u && c.gpr[5] == 6, "filter args");
            s.log.push_back("filter " + hex(c.gpr[4]));
        });
        g.stub(0x80014B90u, [](Cpu& c) { c.gpr[3] = 0x81781400u; });  // busy registry
        g.stub(0x8025D580u, [this, &m](Cpu& c) {
            require(c.gpr[3] == 0x81781400u && c.gpr[5] == 0 && gstr(m, c.gpr[6]) == "LandALoadManager", "busy add args");
            s.log.push_back("busy+");
        });
        g.stub(0x8025D4C8u, [this](Cpu& c) {
            require(c.gpr[3] == 0x81781400u, "busy remove args");
            s.log.push_back("busy-");
        });
        g.stub(0x8004F014u, [this](Cpu& c) {  // Task ctor (this, parent): links and flags zero
            fill(g.memory(), c.gpr[3], 0x28, 0);
            require(c.gpr[4] == kGroup, "loader parent group");
        });
        g.stub(0x8004EF18u, [](Cpu&) {});  // Task dtor
        g.stub(0x8001C4F8u, [](Cpu& c) { c.gpr[3] = 0x81781500u; });
        g.stub(0x801EB614u, [](Cpu& c) {
            require(c.gpr[3] == 0x81781500u && c.gpr[4] == 10, "landscape group");
            c.gpr[3] = kGroup;
        });
        // The `_TEX` name's sprintf (only this call site): the original passes (stage, n) for "%s/%s_TEX%02d.one".
        g.stub(kTexSprintfSite, [this, &m](Cpu& c) {
            tex_sprintf.push_back({c.gpr[5], static_cast<s32>(c.gpr[6])});
            const std::string name = ls::tex_set_path(gstr(m, c.gpr[5]), static_cast<s32>(c.gpr[6]));
            m.write_block(c.gpr[3], name.c_str(), name.size() + 1);
            c.lr = kTexSprintfSite + 4;  // continue after the call
        });
    }
};

void write_slot(GuestMemory& m, ls::SlotIndex s, const ls::LandSlot& slot) {
    const u32 at = slot_address(s);
    m.write32(at, static_cast<u32>(slot.state));
    for (int l = 0; l < ls::kLayers; ++l) {
        const u32 r = at + 4 + 0xC * l;
        m.write32(r, static_cast<u32>(slot.layers[l].world));
        m.write32(r + 4, static_cast<u32>(slot.layers[l].tex_set));
        m.write16(r + 8, slot.layers[l].animation.index);
        m.write16(r + 10, static_cast<u16>(slot.layers[l].animation.serial));
    }
    m.write32(at + 0xB8, static_cast<u32>(slot.coli));
    m.write32(at + 0xBC, static_cast<u32>(slot.block));
}
bool same_slot(GuestMemory& m, ls::SlotIndex s, const ls::LandSlot& slot) {
    const u32 at = slot_address(s);
    bool ok = static_cast<s32>(m.peek32(at)) == slot.state && m.peek32(at + 0xB8) == slot.coli &&
              static_cast<s32>(m.peek32(at + 0xBC)) == slot.block;
    for (int l = 0; ok && l < ls::kLayers; ++l) {
        const u32 r = at + 4 + 0xC * l;
        ok = m.peek32(r) == slot.layers[l].world && static_cast<s32>(m.peek32(r + 4)) == slot.layers[l].tex_set &&
             m.peek16(r + 8) == slot.layers[l].animation.index &&
             static_cast<s16>(m.peek16(r + 10)) == slot.layers[l].animation.serial;
    }
    return ok;
}
void write_tex_table(GuestMemory& m, const std::array<ls::TexSet, ls::kTexSets>& t) {
    for (u32 n = 0; n < ls::kTexSets; ++n) {
        m.write32(lg::kTexSetTable + 8 * n, static_cast<u32>(t[n].count));
        m.write32(lg::kTexSetTable + 8 * n + 4, static_cast<u32>(t[n].dict));
    }
}
bool same_tex_table(GuestMemory& m, const std::array<ls::TexSet, ls::kTexSets>& t) {
    for (u32 n = 0; n < ls::kTexSets; ++n)
        if (static_cast<s32>(m.peek32(lg::kTexSetTable + 8 * n)) != t[n].count || m.peek32(lg::kTexSetTable + 8 * n + 4) != t[n].dict)
            return false;
    return true;
}

ls::LandSlot random_slot(Rng& rng) {
    ls::LandSlot s;
    const s32 states[] = {0, 1, 2, 4, 5, 5, 5};
    s.state = states[rng.next() % 7u];
    for (auto& l : s.layers) {
        l.world = (rng.next() & 1u) ? 0x50000000u + (rng.next() & 0xFFFFu) * 4u : 0u;
        l.tex_set = (rng.next() % 4u == 0) ? static_cast<s32>(rng.next() % 10u) : 0;
        l.animation = {static_cast<u16>(rng.next()), static_cast<s16>(rng.next())};
    }
    s.coli = (rng.next() & 1u) ? 0x58000000u + (rng.next() & 0xFFFFu) * 4u : 0u;
    s.block = static_cast<s32>(rng.next() % 168u);
    return s;
}

// ---- 5. Request, UnloadSlot, UnloadAll, LoadTexCM ---------------------------------------------------------------
void test_land_manager(Guest& g) {
    g.clear_stubs();
    GuestMemory& m = g.memory();
    Shared shared;
    GuestSeams gs(g, shared);
    Rng rng;
    rng.s = 0x5151515151515151ull;
    unsigned cases = 0, control = 0;
    std::vector<std::string> ctor_calls;
    g.stub(lg::kLoaderCtor, [&](Cpu& c) {
        require(c.gpr[4] == kGroup && c.gpr[5] == kBdt, "loader ctor args");
        ctor_calls.push_back(std::to_string(static_cast<s32>(c.gpr[6])) + " " + std::to_string(slot_index(c.gpr[7])));
    });
    ls::Bdt bdt;
    std::snprintf(bdt.name.data(), bdt.name.size(), "stg0100");
    for (int i = 0; i < 2000; ++i) {
        NativeSeams ns(shared);
        ls::LandManager land(ns);
        std::vector<std::string> spawns;
        land.set_spawn_loader([&](const ls::Bdt&, s32 b, ls::SlotIndex s) {
            spawns.push_back(std::to_string(b) + " " + std::to_string(s));
        });
        for (int s = 0; s < ls::kSlots; ++s) {
            land.slot(s) = random_slot(rng);
            if (rng.next() % 3u) land.slot(s).state = (rng.next() % 6u == 0) ? 0 : 5;
            write_slot(m, s, land.slot(s));
        }
        for (int n = 0; n < ls::kTexSets; ++n)
            land.tex_sets()[static_cast<std::size_t>(n)] = {static_cast<s32>(rng.next() % 3u),
                                                            (rng.next() & 1u) ? 0x60000000u + static_cast<u32>(n) * 16u : 0u};
        write_tex_table(m, land.tex_sets());
        const u8 frozen = static_cast<u8>(rng.next() % 5u == 0);
        land.set_frozen(frozen);
        m.write8(kLand + lg::kLandFrozen, frozen);
        const u32 kind = rng.next() % 3u;
        shared.log.clear();
        ctor_calls.clear();
        if (kind == 0) {  // Request
            const s32 b = static_cast<s32>(rng.next() % 168u);
            g.call(kRequest.entry, {kLand, kBdt, static_cast<u32>(b)});
            const ls::SlotIndex native = land.request(bdt, b);
            check(slot_index(g.r3()) == native && ctor_calls == spawns, "Request " + std::to_string(i));
        } else if (kind == 1) {  // UnloadSlot
            const ls::SlotIndex s = static_cast<ls::SlotIndex>(rng.next() % 32u);
            g.call(kUnloadSlot.entry, {kLand, slot_address(s)});
            const auto glog = shared.log;
            shared.log.clear();
            land.unload(s);
            check(glog == shared.log, "UnloadSlot calls " + std::to_string(i));
        } else {  // UnloadAll (with a texCM now and then)
            const u64 texcm = (rng.next() & 1u) ? 0x6F000000u : 0u;
            m.write32(kLand + lg::kLandTexCM, static_cast<u32>(texcm));
            land.set_texcm(texcm);
            g.call(kUnloadAll.entry, {kLand});
            const auto glog = shared.log;
            shared.log.clear();
            land.unload_all();
            check(glog == shared.log && m.peek32(kLand + lg::kLandTexCM) == land.texcm(),
                  "UnloadAll calls " + std::to_string(i));
        }
        bool same = true;
        for (int s = 0; s < ls::kSlots; ++s) same = same && same_slot(m, s, land.slots()[static_cast<std::size_t>(s)]);
        check(same && same_tex_table(m, land.tex_sets()), "land state " + std::to_string(i));
        // Control: a pool that takes the LAST free slot answers differently somewhere.
        if (kind == 0 && !frozen) {
            ls::SlotIndex last = ls::kNoSlot;
            for (int s = 0; s < ls::kSlots; ++s)
                if (land.slots()[static_cast<std::size_t>(s)].state == 0 || slot_index(g.r3()) == s) last = s;
            if (last != slot_index(g.r3())) ++control;
        }
        ++cases;
    }
    // LoadTexCM: named member, scanned member (first ".TXD" of 2..14, stop at a missing name), failed allocation,
    // with and without an old texCM.
    unsigned texcm_cases = 0;
    for (int i = 0; i < 400; ++i) {
        NativeSeams ns(shared);
        ls::LandManager land(ns);
        ArcScript arc;
        const int members = static_cast<int>(rng.next() % 16u);
        for (int k = 0; k < members; ++k) {
            const u32 r = rng.next() % 5u;
            arc.members.push_back(r == 0 ? "STG0100_TEXCM.TXD" : (r == 1 ? "X.TXDX" : "OTHER.BIN"));
        }
        shared.arcs = {arc};
        shared.named = {{"MEMBER.TXD", static_cast<s32>(rng.next() % 6u)}};
        shared.alloc.clear();
        if (rng.next() % 6u == 0) shared.alloc.push_back(false);
        const u64 old_dict = (rng.next() & 1u) ? 0x6E000000u : 0u;
        const bool named = rng.next() % 3u == 0;
        if (g_string_top > kStrings + 0xF000u) g_string_top = kStrings + 0x100u;
        const u32 name_addr = put_str(m, "stg0100/stg0100_texCM.one");
        const u32 member_addr = put_str(m, "MEMBER.TXD");
        // Native first; the guest then consumes the same allocation script (refilled).
        const auto alloc = shared.alloc;
        ns.alloc = alloc;
        gs.alloc = alloc;
        gs.names.clear();
        land.set_texcm(old_dict);
        shared.log.clear();
        const bool nret = land.load_texcm(ns, "stg0100/stg0100_texCM.one", named ? "MEMBER.TXD" : nullptr);
        const auto nlog = shared.log;
        gs.ids.clear();
        gs.polls.clear();
        shared.log.clear();
        m.write32(kLand + lg::kLandTexCM, static_cast<u32>(old_dict));
        g.call(kLoadTexCM.entry, {kLand, name_addr, named ? member_addr : 0u});
        check(((g.r3() & 0xFF) != 0) == nret && shared.log == nlog && m.peek32(kLand + lg::kLandTexCM) == land.texcm(),
              "LoadTexCM " + std::to_string(i));
        ++texcm_cases;
    }
    check(control > 0, "Request negative control (last free slot) was not detected");
    std::printf("PASS-SECTION land manager: %u cases (Request with frozen / full / partly free pools, UnloadSlot "
                "on every state with layer worlds, tex sets 0..9, live and dead animation handles, COLI; UnloadAll "
                "with and without texCM: slots, TEX table and every call equal) + %u LoadTexCM cases; negative "
                "control (last free slot) differs in %u\n", cases, texcm_cases, control);
}

// ---- 6. the loader: ctor, every state, StartLayers, the callbacks, dtor -----------------------------------------
std::string member(const char* stage, int block, const char* tag, const char* suffix) {
    char b[96];
    std::snprintf(b, sizeof b, "%s_%02d%s%s", stage, block, tag, suffix);
    return b;
}

struct LoaderRun {
    unsigned passes = 0, callbacks = 0;
};

// One block from ctor to dtor on both sides. Returns false (and reports) at the first difference.
bool run_loader(Guest& g, Rng& rng, LoaderRun& out, unsigned scenario) {
    g.clear_stubs();
    GuestMemory& m = g.memory();
    Shared shared;
    GuestSeams gs(g, shared);
    NativeSeams ns(shared);
    ls::LandManager land(ns);
    // TEX table and texCM start state.
    std::array<ls::TexSet, ls::kTexSets> tex{};
    for (int n = 1; n < ls::kTexSets; ++n)
        if (rng.next() % 4u == 0) tex[static_cast<std::size_t>(n)] = {static_cast<s32>(1 + rng.next() % 2u), 0x61000000u + static_cast<u32>(n) * 16u};
    land.tex_sets() = tex;
    write_tex_table(m, tex);
    // The block archive's members.
    const char* stage = "stg0100";
    const int block = static_cast<int>(rng.next() % 100u);
    ArcScript arc;
    arc.ready_after = static_cast<int>(rng.next() % 3u);
    arc.open_ok = scenario % 9u != 0;
    for (int l = 0; l < ls::kLayers; ++l)
        if (rng.next() % 3u == 0) {
            const bool tex_member = scenario % 4u == 0 && rng.next() % 3u == 0;
            char t[16];
            std::snprintf(t, sizeof t, "_TEX%02u", static_cast<unsigned>(1 + rng.next() % 3u));
            arc.members.push_back(member(stage, block, ls::kLayerTags[l], tex_member ? (std::string(t) + ".RG1").c_str() : ".RG1"));
        }
    if (rng.next() % 3u) arc.members.push_back(member(stage, block, "_COLI", ".BSP"));
    if (rng.next() % 4u == 0) arc.members.push_back(member(stage, block, "_ON_", ".RG1"));
    for (std::size_t i = arc.members.size(); i > 1; --i) std::swap(arc.members[i - 1], arc.members[rng.next() % i]);
    shared.arcs.push_back(arc);
    for (int k = 0; k < 4; ++k) shared.arcs.push_back(ArcScript{{"S.TXD"}, rng.next() % 3u != 0, static_cast<int>(rng.next() % 2u)});
    if (scenario % 13u == 0) {
        gs.alloc = {false};
        ns.alloc = {false};
    }
    // Slot 0..31, the BDT, the land (texCM).
    const ls::SlotIndex s = static_cast<ls::SlotIndex>(rng.next() % 32u);
    ls::Bdt bdt;
    std::snprintf(bdt.name.data(), bdt.name.size(), "%s", stage);
    m.write_block(kBdt, bdt.name.data(), 0x40);
    write_slot(m, s, ls::LandSlot{});
    m.write32(kLand + lg::kLandTexCM, 0x6F000000u);
    land.set_texcm(0x6F000000u);
    // ctor
    fill(m, kLoader, lg::kLoaderSize, 0xCD);
    // The ctor leaves pending[15] as the heap had it; nothing reads it before StartLayers clears it (natively 0).
    fill(m, kLoader + lg::kLoaderPending, ls::kLayers, 0);
    shared.log.clear();
    g.call(kLoaderCtor.entry, {kLoader, kGroup, kBdt, static_cast<u32>(block), slot_address(s)});
    const auto glog_ctor = shared.log;
    shared.log.clear();
    auto loader = ls::LandLoader::make(land, ns, bdt, block, s);
    bool ok = glog_ctor == shared.log && gstr(m, kLoader + lg::kLoaderPath) == loader->path() &&
              gstr(m, kLoader + lg::kLoaderStage) == loader->stage();
    check(ok, "loader ctor");
    if (!ok) return false;
    // Passes: exec on both, compare, then deliver some callbacks (same choice on both sides).
    for (int pass = 0; pass < 60; ++pass) {
        shared.log.clear();
        const bool killed_before = loader->killed();
        if (killed_before) break;  // the walker would delete it now
        g.call(kLoaderExec.entry, {kLoader});
        const auto glog = shared.log;
        shared.log.clear();
        loader->exec();
        const auto map_arc = [&](u32 v) -> int { return v ? gs.ids.at(v) : -1; };
        const auto map_native = [&](ls::ArchiveHandle h) -> int { return h ? ns.ids.at(h) : -1; };
        bool same = glog == shared.log &&
                    static_cast<s32>(m.peek32(kLoader + lg::kLoaderState)) == loader->state() &&
                    static_cast<s32>(m.peek32(kLoader + lg::kLoaderCursor)) == loader->cursor() &&
                    static_cast<s32>(m.peek32(kLoader + lg::kLoaderTexSet)) == loader->tex_set() &&
                    map_arc(m.peek32(kLoader + lg::kLoaderArchive)) == map_native(loader->archive()) &&
                    map_arc(m.peek32(kLoader + lg::kLoaderTexArchive)) == map_native(loader->tex_archive()) &&
                    ((m.peek16(kLoader + 4) & 1u) != 0) == loader->killed() && same_slot(m, s, land.slots()[static_cast<std::size_t>(s)]) &&
                    same_tex_table(m, land.tex_sets());
        for (int l = 0; same && l < ls::kLayers; ++l) same = m.peek8(kLoader + lg::kLoaderPending + l) == loader->pending()[static_cast<std::size_t>(l)];
        if (!same) {
            std::fprintf(stderr, "  scenario %u pass %d state %d\n", scenario, pass, loader->state());
            for (const auto& e : glog) std::fprintf(stderr, "   guest:  %s\n", e.c_str());
            for (const auto& e : shared.log) std::fprintf(stderr, "   native: %s\n", e.c_str());
        }
        check(same, "loader pass");
        if (!same) return false;
        ++out.passes;
        // Deliver a prefix of the pending callbacks (the archives piece's order is FIFO).
        require(gs.pending.size() == ns.pending.size(), "pending callbacks");
        const std::size_t deliver = gs.pending.empty() ? 0 : rng.next() % (gs.pending.size() + 1);
        for (std::size_t k = 0; k < deliver; ++k) {
            const auto gp = gs.pending.front();
            gs.pending.pop_front();
            auto np = std::move(ns.pending.front());
            ns.pending.pop_front();
            require(gp.event == np.first, "callback order");
            const bool is_dict = gp.event.rfind("loadd", 0) == 0;
            const u64 value = (rng.next() % 7u == 0) ? 0u : (is_dict ? 0x62000000u : 0x52000000u) + (rng.next() & 0xFFFu) * 4u;
            shared.log.clear();
            g.call(gp.cb, {static_cast<u32>(value), gp.ctx});
            const auto clog = shared.log;
            shared.log.clear();
            np.second(value);
            bool cs = clog == shared.log && static_cast<s32>(m.peek32(kLoader + lg::kLoaderState)) == loader->state() &&
                      same_slot(m, s, land.slots()[static_cast<std::size_t>(s)]) && same_tex_table(m, land.tex_sets());
            for (int l = 0; cs && l < ls::kLayers; ++l) cs = m.peek8(kLoader + lg::kLoaderPending + l) == loader->pending()[static_cast<std::size_t>(l)];
            check(cs, "loader callback " + gp.event);
            if (!cs) return false;
            ++out.callbacks;
        }
    }
    // dtor (the walker deletes the task): archives destroyed, busy registry left.
    shared.log.clear();
    g.call(kLoaderDtor.entry, {kLoader, 0});
    const auto dlog = shared.log;
    shared.log.clear();
    loader.reset();
    check(dlog == shared.log, "loader dtor");
    // The `_TEX` sprintf bug: every hit passed the stage string and the integer n (no second string).
    for (const auto& [stage_ptr, n] : gs.tex_sprintf)
        check(stage_ptr == kLoader + lg::kLoaderStage && n >= 1 && n <= 9, "TEX sprintf arguments");
    return dlog == shared.log;
}

void test_loader(Guest& g) {
    g.clear_stubs();
    Rng rng;
    rng.s = 0x7777000011112222ull;
    LoaderRun r;
    unsigned scenarios = 0;
    for (unsigned i = 0; i < 1500; ++i, ++scenarios)
        if (!run_loader(g, rng, r, i)) break;
    std::printf("PASS-SECTION loader: %u blocks ctor..dtor, %u exec passes, %u callbacks (layers 0-15 per block in "
                "shuffled member order, COLI or not, `_ON_` extras, `_TEX01..03` sets with present / absent table "
                "entries and refused TEX opens, refused block opens (empty block), failed archive allocation (slot "
                "stuck at 2), worlds / dicts 0 now and then): states, cursor, TEX set, archives, pending bytes, kill "
                "bit, slot, TEX table and every seam call equal; the `_TEX` name compared as intended (the original "
                "passes (stage, n) for two %%s)\n", scenarios, r.passes, r.callbacks);
}

// ---- 7. names: block / texCM paths through the original sprintf ---------------------------------------------------
void test_paths(Guest& g) {
    g.clear_stubs();
    GuestMemory& m = g.memory();
    unsigned cases = 0;
    const char* stages[] = {"stg0100", "stg9900", "stg0403", "x"};
    for (const char* st : stages) {
        const u32 name = put_str(m, st);
        for (int b = 0; b < 168; ++b) {
            // sprintf(buf, fmt, stage, stage, b) as the loader ctor 0x80046B44 calls it.
            g.call(kSprintf, {kScratch, kFmtBlock, name, name, static_cast<u32>(b)});
            check(gstr(m, kScratch) == ls::block_path(st, b), "block path");
            ++cases;
        }
        g.call(kSprintf, {kScratch, kFmtTexCM, name, name});
        ls::Bdt bdt;
        std::snprintf(bdt.name.data(), bdt.name.size(), "%s", st);
        check(gstr(m, kScratch) == ls::texcm_path(bdt), "texCM path");
        ++cases;
    }
    check(gstr(m, kFmtBlock) == "%s/%s_%02d.one" && gstr(m, kFmtTexCM) == "%s/%s_texCM.one" &&
              gstr(m, 0x804ACABCu) == "%s/%s_TEX%02d.one",
          "format strings");
    for (int l = 0; l < ls::kLayers; ++l)
        check(gstr(m, m.peek32(lg::kLayerTable + lg::kLayerTableStride * l)) == ls::kLayerTags[l], "layer tag");
    std::printf("PASS-SECTION paths: %u names through the original sprintf; format strings and the 15 layer tags "
                "read from the DOL\n", cases);
}

// ---- 8. the baked file table -----------------------------------------------------------------------------------
void test_file_table(Guest& g) {
    g.clear_stubs();
    GuestMemory& m = g.memory();
    const u32 count = m.peek32(lg::kFileTableCount);
    std::vector<std::string> names;
    for (u32 i = 0; i < count; ++i) names.push_back(gstr(m, m.peek32(lg::kFileTable + 4 * i)));
    check(count == 3614, "file table count");
    m.write8(0x805F0A65u, 0);  // the index-built flag (BSS)
    g.call(kFileIndex.entry, {});
    const ls::FileTable table(names);
    for (u32 k = 0; k < 27; ++k)
        check(static_cast<s32>(m.peek32(lg::kFileTableIndex + 4 * k)) == table.index()[k], "file index word " + std::to_string(k));
    Rng rng;
    rng.s = 0x3141592653589793ull;
    unsigned cases = 0, hits = 0, control = 0;
    std::vector<std::string> probes;
    for (const auto& n : names) {
        probes.push_back(n);
        std::string lower = n;
        for (auto& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        probes.push_back(lower);
        std::string back = n;
        for (auto& c : back) if (c == '/') c = '\\';
        probes.push_back(back);
        std::string changed = n;
        if (!changed.empty()) changed[rng.next() % changed.size()] ^= 0x01;
        probes.push_back(changed);
        probes.push_back(n.substr(0, n.size() / 2));
        probes.push_back(n + "X");
    }
    probes.push_back("");
    probes.push_back("/STG0100/STG0100_05.ONE");
    probes.push_back("0ABC");
    probes.push_back("ZZZZ");
    const ls::FileTable missing([&] {
        auto v = names;
        v.erase(v.begin() + static_cast<std::ptrdiff_t>(rng.next() % v.size()));
        return v;
    }());
    for (const auto& p : probes) {
        if (p.size() >= 127) continue;
        // Input domain: the first byte after case mapping is not 0x5B..0x7F.
        const signed char c0 = p.empty() ? 0 : static_cast<signed char>(p[0]);
        const signed char mapped = (c0 >= 'a' && c0 <= 'z') ? static_cast<signed char>(c0 - 0x20) : (c0 == '\\' ? '/' : c0);
        if (mapped >= 0x5B && mapped <= 0x7F) continue;
        const u32 at = put_str(m, p);
        g.call(kFileExists.entry, {at});
        const bool original = (g.r3() & 0xFF) != 0;
        check(original == table.exists(p), "exists(" + p + ")");
        if (original != missing.exists(p)) ++control;
        hits += original;
        ++cases;
        if (g_string_top > kStrings + 0xF000u) g_string_top = kStrings + 0x100u;
    }
    check(control > 0, "file table negative control (one name removed) was not detected");
    std::printf("PASS-SECTION file table: index words equal; %u lookups (%u present: every name, lower-case, "
                "backslash, one bit changed, prefix, suffix); negative control differs in %u\n", cases, hits, control);
}

// ---- 9. collision block selection through the four facades -----------------------------------------------------
void test_collision(Guest& g) {
    g.clear_stubs();
    GuestMemory& m = g.memory();
    Rng rng;
    rng.s = 0xC011C011C011C011ull;
    std::vector<u32> walked;
    const auto record = [&walked](Cpu& c) {
        walked.push_back(c.gpr[4]);
        c.gpr[3] = 0;  // no hit
    };
    g.stub(0x80021480u, record);
    g.stub(0x800215C0u, record);
    g.stub(0x80021678u, record);
    bool handle_live = true;
    g.stub(0x80045AC0u, [&](Cpu& c) {
        require(m.peek16(c.gpr[3]) == 1 && static_cast<s16>(m.peek16(c.gpr[3] + 2)) == 5, "TBlockManage handle");
        c.gpr[3] = handle_live ? kTbm + lg::kTbmHandleUser : 0u;
    });
    m.write16(lg::kHandles, 1);
    m.write16(lg::kHandles + 2, 5);
    unsigned cases = 0, control = 0;
    for (int i = 0; i < 1500; ++i) {
        Shared shared;
        NativeSeams ns(shared);
        ls::LandManager land(ns);
        ls::BlockManage n;
        ls::BlockManage::Fields f;
        f.current = static_cast<s32>(rng.next() & 1u);
        f.slots.fill(ls::kNoSlot);
        for (int b = 0; b < 2; ++b)
            for (int k = 0; k < ls::kBlocks; ++k) f.masks[b][k] = static_cast<s16>(rng.next() % 4u == 0);
        for (int s = 0; s < 32; ++s) {
            land.slot(s) = random_slot(rng);
            write_slot(m, s, land.slot(s));
        }
        for (int k = 0; k < ls::kBlocks; ++k)
            if (rng.next() % 3u == 0) f.slots[k] = static_cast<ls::SlotIndex>(rng.next() % 32u);
        for (int k = 0; k < ls::kBlocks; ++k)
            if ((f.masks[0][k] || f.masks[1][k]) && f.slots[k] != ls::kNoSlot && rng.next() % 2u) f.list.push_back(static_cast<s16>(k));
        n.load_fields(f);
        write_tbm(m, f, kBdt, 0);
        handle_live = rng.next() % 10u != 0;
        // Arguments: a sphere / segment in scratch, flags 1 (landscape only), group 0, no filter.
        for (int k = 0; k < 8; ++k) m.write32(kScratch + 4 * k, fbits(1.0f));
        const auto words = [&](const std::vector<ls::CollisionWorld>& v) {
            std::vector<u32> out;
            for (const auto& w : v) out.push_back(static_cast<u32>(w.world));
            return out;
        };
        const ls::BlockManage* tbm = handle_live ? &n : nullptr;
        walked.clear();
        g.call(kSweepSphere.entry, {0x81781600u, kScratch, kScratch + 0x40, 1u, 0u, 0u, 0u, 0u});
        check(walked == words(ls::collision_worlds_live(tbm, land)), "SweepSphere selection");
        walked.clear();
        g.call(kOverlapSphere.entry, {0x81781600u, kScratch, 1u, 0u, 0u, 0u, 0u});
        check(walked == words(ls::collision_worlds_live(tbm, land)), "OverlapSphere selection");
        walked.clear();
        g.call(kRayNearest.entry, {0x81781600u, kScratch, 1u, 0u, 0u, 0u});
        check(walked == words(ls::collision_worlds_listed(tbm, land)), "RayNearest selection");
        const auto listed = walked;
        walked.clear();
        g.call(kRayAll.entry, {0x81781600u, kScratch, 1u, 0u, 0u, 0u});
        check(walked == words(ls::collision_worlds_listed(tbm, land)), "RayAll selection");
        if (listed != words(ls::collision_worlds_live(tbm, land))) ++control;  // the two forms differ
        cases += 4;
    }
    check(control > 0, "collision negative control (live form for a listed query) was not detected");
    std::printf("PASS-SECTION collision selection: %u facade calls (flags 1; random masks, slots, COLI worlds, "
                "resident lists; dead handle = no TBlockManage): the COLI worlds walked, in order, equal the native "
                "live / listed forms; negative control (the other form) differs in %u\n", cases, control);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: landstream_reference_tests <main.dol>\n");
        return 2;
    }
    try {
        Guest g(argv[1]);
        for (const Original& f : {kPointInBox, kStream, kBuildMask, kIsInMask, kSetOverride, kExec, kReset, kSetBdt,
                                  kForceFlip, kGetSlot, kIsLoading, kIsResident, kBlocksAtPoint, kAnyLoading, kMakeList,
                                  kSetPoint, kRequest, kUnloadAll, kUnloadSlot, kLoadTexCM, kLoaderExec, kStartLayers,
                                  kLayerLoaded, kColiLoaded, kTexDictLoaded, kLoaderCtor, kLoaderDtor, kFileExists,
                                  kFileIndex, kSweepSphere, kOverlapSphere, kRayNearest, kRayAll}) {
            if (g.memory().peek32(f.entry) != f.first || g.memory().peek32(f.entry + f.size - 4) != f.last) {
                std::fprintf(stderr, "FAIL: %s is not the pinned original (first %08X last %08X)\n", f.name,
                             g.memory().peek32(f.entry), g.memory().peek32(f.entry + f.size - 4));
                return 1;
            }
        }
        test_point_in_box(g);
        test_tbm_frames(g);
        test_queries(g);
        test_set_bdt_reset(g);
        test_paths(g);
        test_file_table(g);
        test_land_manager(g);
        test_loader(g);
        test_collision(g);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "FAIL: %s\n", e.what());
        return 1;
    }
    if (g_failures) {
        std::fprintf(stderr, "%u failures\n", g_failures);
        return 1;
    }
    std::printf("PASS landstream_reference_tests\n");
    return 0;
}
