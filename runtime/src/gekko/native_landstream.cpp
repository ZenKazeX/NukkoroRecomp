// The native owner of the landscape block streamer (gekko/native_landstream.h).
#include "gekko/native_landstream.h"

#include "gekko/cpu.h"
#include "gekko/far_world_hook.h"
#include "gekko/native_guest_call.h"
#include "landstream/block_manage.h"
#include "landstream/layout.h"
#include "stageload/stage_switches.h"

#include <bit>
#include <cstring>
#include <memory>
#include <string>

namespace gekko::landstream_owner {

namespace {
namespace ls = ::landstream;
namespace lg = ::landstream::guest;
namespace sw = ::stageload::sw;  // stage-loading debug switches B63..B68 (docs/STAGE_LOADING_SWITCHES.md)

// Guest functions the owners call (all through guest_call, at the original's call site).
constexpr u32 kNew = 0x803A1380u, kDelete = 0x803A1334u;
constexpr u32 kTaskCtor = 0x8004F014u, kTaskDtor = 0x8004EF18u;
constexpr u32 kRoot = 0x8001C4F8u, kGroup = 0x801EB614u;
constexpr u32 kBusyRegistry = 0x80014B90u, kBusyAdd = 0x8025D580u, kBusyRemove = 0x8025D4C8u;
constexpr u32 kOneCtor = 0x8004CFD8u, kOneOpenAsync = 0x8004CC94u, kOneReady = 0x8004CB20u, kOneDestroy = 0x8004CF90u;
constexpr u32 kOneMemberName = 0x8004CA50u, kOneFindMember = 0x8004C878u;
constexpr u32 kMemberWorld = 0x8004B318u, kMemberDict = 0x8004BF68u;
constexpr u32 kSetCurrentDict = 0x8048E114u;
constexpr u32 kHandleResolve = 0x80045AC0u, kAnimManager = 0x80013BC4u, kAnimUnregister = 0x8004F9F4u;
constexpr u32 kAnimRegister = 0x8004FBD0u, kEnvMap = 0x80038148u;
constexpr u32 kDestroyWorld = 0x80043A8Cu, kDestroyDict = 0x80043A68u;
constexpr u32 kSprintf = 0x803AA248u;
constexpr u32 kPlayerList = 0x80009548u, kPlayerPosition = 0x80010244u;
// Data.
constexpr u32 kLoaderVtable = 0x8051E504u, kLoaderNameWord = 0x805E4950u;  // [r13-0x7BB0]
constexpr u32 kBusyName = 0x804ACAE0u;      // "LandALoadManager"
constexpr u32 kSourceFile = 0x804ACAF4u;    // "LandManager.cpp"
constexpr u32 kTexFormat = 0x804ACABCu;     // "%s/%s_TEX%02d.one"
constexpr u32 kColiTag = 0x805F2CB4u;       // "_COLI"
constexpr u32 kLand = lg::kLandManager;

struct Stopped {};

// One owner call: the machine, the caller's r1 at entry, and the guest-call helper that runs a callee from the
// original's frame depth with the original's return address, so the callee's frames and link words land where the
// original's callees put them.
struct Run {
    Cpu& c;
    u32 entry_sp;

    u32 r8(u32 a) const { return c.mem_read8(a); }
    u32 r16(u32 a) const { return c.mem_read16(a); }
    u32 r32(u32 a) const { return c.mem_read32(a); }
    void w8(u32 a, u32 v) { c.mem_write8(a, static_cast<u8>(v)); }
    void w16(u32 a, u32 v) { c.mem_write16(a, static_cast<u16>(v)); }
    void w32(u32 a, u32 v) { c.mem_write32(a, v); }

    // A frame of the original at `sp` (its back chain to `caller_sp`, its link word saved in the caller's frame).
    void frame(u32 sp, u32 caller_sp, u32 return_address) {
        w32(sp, caller_sp);
        w32(caller_sp + 4u, return_address);
    }
    // Calls `target` as the original function whose r1 is `sp` (and whose own frame word holds `back`) does at the
    // call returning to `link`.
    u32 call(u32 sp, u32 back, u32 target, u32 link, std::initializer_list<u32> args) {
        const u32 saved_r1 = c.gpr[1];
        c.gpr[1] = sp + 0x10u;  // guest_call puts the callee's r1 16 bytes lower: exactly `sp`
        u32 result = 0;
        const bool ok = guest_call(c, target, link, args, result);
        c.gpr[1] = saved_r1;
        if (!ok) throw Stopped{};
        w32(sp, back);  // guest_call's back-chain word lands on the original frame's
        return result;
    }
    void stop(const std::string& why) {
        c.request_stop(StopReason::ExecutionFault, "landstream owner: " + why);
        throw Stopped{};
    }
    std::string str(u32 a, u32 limit = 0x100u) const {
        std::string s;
        for (u32 i = 0; i < limit; ++i) {
            const char ch = static_cast<char>(r8(a + i));
            if (!ch) break;
            s.push_back(ch);
        }
        return s;
    }
    void put(u32 a, const std::string& s) {
        for (std::size_t i = 0; i < s.size(); ++i) w8(a + static_cast<u32>(i), static_cast<u8>(s[i]));
        w8(a + static_cast<u32>(s.size()), 0);
    }
    // "_TEX" + two signed chars, unchecked (0x800467C4 / 0x800465B0): read from guest memory as the original does.
    s32 tex_digits(u32 name) const {
        const std::string s = str(name);
        const std::size_t at = s.find("_TEX");
        if (at == std::string::npos) return 0;
        const u32 p = name + static_cast<u32>(at) + 4u;
        const s32 c0 = static_cast<s8>(r8(p)), c1 = static_cast<s8>(r8(p + 1u));
        return (c0 - '0') * 10 + c1 - '0';
    }
};

u32 slot_address(ls::SlotIndex s) { return s == ls::kNoSlot ? 0u : kLand + lg::kLandSlotStride * static_cast<u32>(s); }

// ---- the loader ctor (0x80046AF0), run from Request's frame -----------------------------------------------------------
void construct_loader(Run& g, u32 ctor_sp, u32 request_sp, u32 obj, u32 parent, u32 bdt, s32 block, u32 slot) {
    g.frame(ctor_sp, request_sp, 0x80046390u);
    g.call(ctor_sp, request_sp, kTaskCtor, 0x80046B14u, {obj, parent});
    g.w32(obj + 0x18u, kLoaderVtable);
    g.w32(obj + 0x00u, g.r32(kLoaderNameWord));
    const std::string stage = g.str(bdt + lg::kBdtName, lg::kBdtNameBytes);
    g.put(obj + lg::kLoaderPath, ls::block_path(stage.c_str(), block));  // sprintf 0x80046B44 (proven equal)
    g.put(obj + lg::kLoaderStage, stage);                                 // strcpy 0x80046B50
    g.w32(obj + lg::kLoaderSlot, slot);
    g.w32(obj + lg::kLoaderState, 1);
    g.w32(slot + lg::kSlotState, 1);
    g.w32(obj + lg::kLoaderArchive, 0);
    g.w32(obj + lg::kLoaderTexArchive, 0);
    g.w32(obj + lg::kLoaderCursor, 2);
    g.w32(obj + lg::kLoaderTexSet, 0);
    g.w32(obj + lg::kLoaderBlock, static_cast<u32>(block));
    const u32 registry = g.call(ctor_sp, request_sp, kBusyRegistry, 0x80046B88u, {});
    g.call(ctor_sp, request_sp, kBusyAdd, 0x80046B9Cu, {registry, obj, 0u, kBusyName});
}

// ---- the land manager as TBlockManage's Stream uses it (Request 0x800462EC, UnloadSlot 0x800473A8) -------------------
class GuestPool final : public ls::SlotPool {
public:
    GuestPool(Run& g, u32 bdt) : g_(g), bdt_(bdt) {}
    // Stream's frame: Exec (0x10) then Stream (0x30) below the entry r1.
    u32 stream_sp() const { return g_.entry_sp - 0x40u; }

    ls::SlotIndex request(const ls::Bdt&, std::int32_t block) override {
        const u32 sp = stream_sp() - 0x20u;  // Request's frame
        g_.frame(sp, stream_sp(), 0x8003A774u);
        if (g_.r8(kLand + lg::kLandFrozen) != 0) {
            if (sw::tracing(sw::B66)) sw::trace_line(sw::B66, "block %d refused: land frozen", block);
            return ls::kNoSlot;
        }
        ls::SlotIndex chosen = ls::kNoSlot;
        for (int s = 0; s < 32; ++s)
            if (static_cast<s32>(g_.r32(slot_address(s))) == 0) {
                chosen = s;
                break;
            }
        if (sw::tracing(sw::B66)) {
            if (chosen == ls::kNoSlot) sw::trace_line(sw::B66, "block %d refused: 32 slots in use", block);
            else sw::trace_line(sw::B66, "block %d -> slot %d", block, chosen);
        }
        if (sw::tracing(sw::B64)) sw::trace_line(sw::B64, "request block %d", block);
        if (chosen == ls::kNoSlot) return ls::kNoSlot;
        const u32 slot = slot_address(chosen);
        for (u32 k = 0; k < lg::kLandSlotStride; k += 4) g_.w32(slot + k, 0);  // memset(slot, 0, 0xC0)
        const u32 obj = g_.call(sp, stream_sp(), kNew, 0x80046364u, {0xD8u});
        if (obj != 0) {
            const u32 root = g_.call(sp, stream_sp(), kRoot, 0x80046370u, {});
            const u32 parent = g_.call(sp, stream_sp(), kGroup, 0x80046378u, {root, 10u});
            construct_loader(g_, sp - 0x20u, sp, obj, parent, bdt_, block, slot);
            g_.w32(sp, stream_sp());
        }
        return chosen;  // a failed allocation returns the zeroed slot (state 0), as the original does
    }
    std::int32_t slot_state(ls::SlotIndex s) const override { return static_cast<s32>(g_.r32(slot_address(s))); }
    void unload(ls::SlotIndex s) override {
        const u32 slot = slot_address(s);
        if (static_cast<s32>(g_.r32(slot)) != 5) return;
        if (sw::tracing(sw::B64)) sw::trace_line(sw::B64, "unload slot %d (block %d)", s, static_cast<s32>(g_.r32(slot + lg::kSlotBlock)));
        const u32 sp = stream_sp() - 0x20u;  // UnloadSlot's frame
        g_.frame(sp, stream_sp(), 0x8003A7C8u);
        for (u32 l = 0; l < 15u; ++l) {
            const u32 rec = slot + lg::kSlotLayers + lg::kLayerRecStride * l;
            if (g_.call(sp, stream_sp(), kHandleResolve, 0x800473E0u, {rec + 8u}) != 0) {
                g_.w16(sp + 8u, g_.r16(rec + 8u));
                g_.w16(sp + 0xAu, g_.r16(rec + 0xAu));
                const u32 manager = g_.call(sp, stream_sp(), kAnimManager, 0x800473FCu, {});
                g_.call(sp, stream_sp(), kAnimUnregister, 0x80047404u, {manager, sp + 8u});
            }
            const u32 world = g_.r32(rec);
            if (world != 0) {
                g_.call(sp, stream_sp(), kDestroyWorld, 0x80047420u, {world, kSourceFile, 0x12Cu});
                g_.w32(rec, 0);
            }
            const s32 n = static_cast<s32>(g_.r32(rec + 4u));
            if (n != 0) {
                const u32 entry = lg::kTexSetTable + (static_cast<u32>(n) << 3);  // unchecked, as the original
                const s32 count = static_cast<s32>(g_.r32(entry));
                if (count != 0) {
                    g_.w32(entry, static_cast<u32>(count - 1));
                    if (g_.r32(entry) == 0) {
                        const u32 dict = g_.r32(entry + 4u);
                        if (dict != 0) g_.call(sp, stream_sp(), kDestroyDict, 0x80047484u, {dict, kSourceFile, 0x323u});
                        g_.w32(entry + 4u, 0);
                    }
                }
            }
        }
        const u32 coli = g_.r32(slot + lg::kSlotColi);
        if (coli != 0) {
            g_.call(sp, stream_sp(), kDestroyWorld, 0x800474B8u, {coli, kSourceFile, 0x139u});
            g_.w32(slot + lg::kSlotColi, 0);
        }
        g_.w32(slot, 0);
    }
    void unload_all() override { g_.stop("UnloadAll is not reached from Exec"); }

private:
    Run& g_;
    u32 bdt_;
};

// ---- the guest-layout adapter for TBlockManage --------------------------------------------------------------------
struct Adapter {
    // B65 alt: the fixed readiness rule; B64 alt: resident blocks are kept (stage switches, read at install).
    ls::BlockManage tbm{ls::BlockManageErrata{sw::is_alt(sw::B65), sw::is_alt(sw::B64)}};
    std::shared_ptr<ls::Bdt> bdt = std::make_shared<ls::Bdt>();
    ls::BlockManage::Fields fields;
    ls::Vec3 point{};

    // Reads the guest object into the native one. False: a BDT record outside the arrays (no shipped BDT).
    bool load(Run& g, u32 t) {
        const u32 bdt_address = g.r32(t + lg::kTbmBdt);
        if (bdt_address != 0) {
            for (u32 i = 0; i < 0x40u; ++i) bdt->name[i] = static_cast<char>(g.r8(bdt_address + i));
            bdt->count = static_cast<s32>(g.r32(bdt_address + lg::kBdtCount));
            const std::size_t n = bdt->count > 0 ? static_cast<std::size_t>(bdt->count) : 0u;
            bdt->records.resize(n);
            for (std::size_t r = 0; r < n; ++r) {
                const u32 at = bdt_address + lg::kBdtRecords + lg::kBdtRecordStride * static_cast<u32>(r);
                ls::BdtRecord& rec = bdt->records[r];
                rec.block = static_cast<s32>(g.r32(at));
                if (rec.block < 0 || rec.block >= ls::kBlocks) return false;
                for (u32 k = 0; k < 3; ++k) {
                    rec.min[k] = std::bit_cast<float>(g.r32(at + 4u + 4u * k));
                    rec.max[k] = std::bit_cast<float>(g.r32(at + 0x10u + 4u * k));
                }
            }
            tbm.load_bdt(bdt);
        } else {
            tbm.load_bdt(nullptr);
        }
        fields.force_flip = static_cast<u8>(g.r8(t + lg::kTbmForceFlip));
        fields.grace = static_cast<s32>(g.r32(t + lg::kTbmGrace));
        fields.current = static_cast<s32>(g.r32(t + lg::kTbmCurrent));
        if (fields.current != 0 && fields.current != 1) return false;
        for (u32 b = 0; b < 2; ++b)
            for (u32 i = 0; i < static_cast<u32>(ls::kBlocks); ++i)
                fields.masks[b][i] = static_cast<s16>(g.r16(t + lg::kTbmMasks + lg::kTbmMaskBytes * b + 2u * i));
        for (u32 i = 0; i < static_cast<u32>(ls::kBlocks); ++i) {
            fields.overrides[i] = static_cast<s32>(g.r32(t + lg::kTbmOverride + 4u * i));
            const u32 slot = g.r32(t + lg::kTbmSlot + 4u * i);
            if (slot == 0) {
                fields.slots[i] = ls::kNoSlot;
            } else {
                const u32 off = slot - kLand;
                if (slot < kLand || off % lg::kLandSlotStride != 0 || off / lg::kLandSlotStride >= 32u) return false;
                fields.slots[i] = static_cast<ls::SlotIndex>(off / lg::kLandSlotStride);
            }
        }
        fields.list.clear();  // Stream rebuilds it; the old one is not an input
        fields.not_ready = static_cast<u8>(g.r8(t + lg::kTbmNotReady));
        fields.ready_latched = static_cast<u8>(g.r8(t + lg::kTbmReadyLatch));
        tbm.load_fields(fields);
        const u32 p = g.r32(t + lg::kTbmPoint);
        if (p != 0) {
            point = {std::bit_cast<float>(g.r32(p)), std::bit_cast<float>(g.r32(p + 4u)), std::bit_cast<float>(g.r32(p + 8u))};
            tbm.set_point(&point);
        } else {
            tbm.set_point(nullptr);
        }
        return true;
    }

    // Writes back what Exec writes: +0x38, +0x40, +0x44, the buffer the mask was published into, the overrides (when a
    // BDT exists), the slots, the list and its terminator, +0x978, +0x979. Unchanged words are rewritten with the same
    // value, which the guest cannot tell from not writing them.
    void store(Run& g, u32 t) {
        g.w8(t + lg::kTbmForceFlip, tbm.force_flip_pending());
        g.w32(t + lg::kTbmGrace, static_cast<u32>(tbm.grace()));
        g.w32(t + lg::kTbmCurrent, static_cast<u32>(tbm.current()));
        for (u32 b = 0; b < 2; ++b) {
            const auto& m = tbm.mask(static_cast<int>(b));
            for (u32 i = 0; i < static_cast<u32>(ls::kBlocks); ++i)
                if (m[i] != fields.masks[b][i]) g.w16(t + lg::kTbmMasks + lg::kTbmMaskBytes * b + 2u * i, static_cast<u16>(m[i]));
        }
        for (u32 i = 0; i < static_cast<u32>(ls::kBlocks); ++i) {
            if (tbm.overrides()[i] != fields.overrides[i]) g.w32(t + lg::kTbmOverride + 4u * i, static_cast<u32>(tbm.overrides()[i]));
            if (tbm.slots()[i] != fields.slots[i]) g.w32(t + lg::kTbmSlot + 4u * i, slot_address(tbm.slots()[i]));
        }
        const auto& list = tbm.resident_list();
        for (std::size_t i = 0; i < list.size(); ++i) g.w16(t + lg::kTbmList + 2u * static_cast<u32>(i), static_cast<u16>(list[i]));
        g.w16(t + lg::kTbmList + 2u * static_cast<u32>(list.size()), 0xFFFFu);
        g.w8(t + lg::kTbmNotReady, tbm.not_ready());
        g.w8(t + lg::kTbmReadyLatch, tbm.ready_latched());
    }
};

// ---- TBlockManage::Exec 0x8003AAE8 --------------------------------------------------------------------------------
void tbm_exec(Run& g, Adapter& a, u32 t) {
    const u32 e = g.entry_sp;
    g.frame(e - 0x10u, e, g.c.lr);           // Exec's frame
    g.w32(e - 0x10u + 0xCu, g.c.gpr[31]);    // stw r31, 0xC(r1)
    if (!a.load(g, t)) g.stop("TBlockManage holds a value outside the original's arrays");
    GuestPool pool(g, g.r32(t + lg::kTbmBdt));
    // Player 0's position as PointInBox fetches it (0x8003A598 / 0x8003A5A0), from PointInBox's frame under BuildMask.
    const u32 build_sp = e - 0x10u - 0x170u, box_sp = build_sp - 0x10u;
    const auto player0 = [&g, build_sp, box_sp]() -> ls::Vec3 {
        g.frame(box_sp, build_sp, 0x8003A984u);
        const u32 list = g.call(box_sp, build_sp, kPlayerList, 0x8003A59Cu, {});
        const u32 p = g.call(box_sp, build_sp, kPlayerPosition, 0x8003A5A4u, {list, 0u});
        return {std::bit_cast<float>(g.r32(p)), std::bit_cast<float>(g.r32(p + 4u)), std::bit_cast<float>(g.r32(p + 8u))};
    };
    if (a.tbm.bdt()) {
        // Far World's region visibility reads the overrides this build consumes (gekko/far_world_hook.h).
        if (far_world_hook::mask_overrides != nullptr)
            far_world_hook::mask_overrides(a.tbm.overrides().data(), static_cast<u32>(ls::kBlocks));
        g.frame(build_sp, e - 0x10u, 0x8003AB00u);
        // B63 (SHADOW_SL_BUILD_MASK=off): no new mask is built or published; the overrides stay queued.
        const s32 before = a.tbm.current();
        if (!sw::is_off(sw::B63)) a.tbm.build_mask(player0);
        if (sw::tracing(sw::B63) && a.tbm.current() != before) {
            int n = 0;
            for (const auto v : a.tbm.mask(a.tbm.current())) n += v != 0;
            sw::trace_line(sw::B63, "mask published into buffer %d: %d blocks", a.tbm.current(), n);
        }
        if (far_world_hook::mask_point != nullptr) {
            // V7 reads the point this build tested (BlockManage::tested_point: +0x3C's when set, else player 0's as
            // the build fetched it) - a copy of the build's own value, read after it.
            const ls::Vec3* tested = a.tbm.tested_point();
            const float p[3] = {tested ? tested->x : 0.0f, tested ? tested->y : 0.0f, tested ? tested->z : 0.0f};
            far_world_hook::mask_point(tested ? p : nullptr);
        }
    }
    g.frame(pool.stream_sp(), e - 0x10u, 0x8003AB08u);
    a.tbm.stream(pool);
    const s32 grace = a.tbm.grace();
    if (grace != 0) {
        if (sw::tracing(sw::B68)) sw::trace_line(sw::B68, "grace %d", grace);
        // B68 alt: the grace counter is cleared at once (readiness waits only for the blocks).
        a.tbm.set_grace(sw::is_alt(sw::B68) ? 0 : grace - 1);
    }
    a.store(g, t);
    g.c.gpr[3] = static_cast<u32>(grace);  // the original's last r3: the grace word it loaded before the decrement
}

// ---- LandALoadMananger --------------------------------------------------------------------------------------------
bool start_layers(Run& g, u32 x, u32 loader, u32 slot, u32 archive, s32 block) {
    const u32 sp = x - 0x40u;  // StartLayers' frame under Exec's
    g.frame(sp, x, 0x800469B0u);
    for (u32 l = 0; l < 15u; ++l) g.w8(loader + lg::kLoaderPending + l, 0);
    bool any = false;
    for (u32 l = 0; l < 15u; ++l) {
        const u32 tag = g.r32(lg::kLayerTable + lg::kLayerTableStride * l);
        const s32 index = static_cast<s32>(g.call(sp, x, kOneFindMember, 0x80046584u, {archive, tag, 2u}));
        if (index <= 0) continue;
        const u32 rec = slot + lg::kSlotLayers + lg::kLayerRecStride * l;
        const u32 name = g.call(sp, x, kOneMemberName, 0x800465A0u, {archive, static_cast<u32>(index)});
        g.w32(rec + 4u, static_cast<u32>(g.tex_digits(name)));
        const s32 n = static_cast<s32>(g.r32(rec + 4u));
        if (n != 0) {
            const u32 dict = (n > 0 && n < 10) ? g.r32(lg::kTexSetTable + (static_cast<u32>(n) << 3) + 4u) : 0u;
            g.call(sp, x, kSetCurrentDict, 0x80046634u, {dict});
        } else {
            g.call(sp, x, kSetCurrentDict, 0x80046644u, {g.r32(kLand + lg::kLandTexCM)});
        }
        const u32 ctx = g.call(sp, x, kNew, 0x8004664Cu, {0xCu});
        g.w32(ctx, loader);
        g.w32(ctx + 4u, slot);
        g.w32(ctx + 8u, l);
        g.w8(loader + lg::kLoaderPending + g.r32(ctx + 8u), 1);
        g.call(sp, x, kMemberWorld, 0x80046680u, {archive, static_cast<u32>(index), kLayerLoaded, ctx});
        any = true;
    }
    g.w32(slot + lg::kSlotBlock, static_cast<u32>(block));
    return any;
}

void loader_exec(Run& g, u32 l) {
    const u32 e = g.entry_sp, x = e - 0x60u;  // Exec's frame (stwu -0x60)
    g.frame(x, e, g.c.lr);
    const u32 state = g.r32(l + lg::kLoaderState);
    if (state > 0xCu) return;
    const auto set_state = [&](u32 v) { g.w32(l + lg::kLoaderState, v); };
    switch (state) {
    case 1:
        set_state(6);
        [[fallthrough]];
    case 6: {
        g.w32(g.r32(l + lg::kLoaderSlot), 2);
        u32 archive = g.call(x, e, kNew, 0x80046708u, {0x58u});
        if (archive != 0) archive = g.call(x, e, kOneCtor, 0x8004671Cu, {archive, 0u, 0u});
        g.w32(l + lg::kLoaderArchive, archive);
        if (g.r32(l + lg::kLoaderArchive) == 0) {
            set_state(0xC);
            break;
        }
        const u32 ok = g.call(x, e, kOneOpenAsync, 0x80046748u,
                              {g.r32(l + lg::kLoaderArchive), l + lg::kLoaderPath, 0u, 0u, 0u, 0u}) & 0xFFu;
        if (ok) {
            set_state(7);
        } else {
            g.w32(g.r32(l + lg::kLoaderSlot), 5);
            set_state(0xC);
        }
        break;
    }
    case 7:
        if ((g.call(x, e, kOneReady, 0x80046788u, {g.r32(l + lg::kLoaderArchive)}) & 0xFFu) != 0) set_state(2);
        break;
    case 2: {
        const u32 header = g.r32(g.r32(l + lg::kLoaderArchive) + 0x34u);
        while (static_cast<s32>(g.r32(l + lg::kLoaderCursor)) < static_cast<s32>(g.r32(header + 0x10u)) + 2) {
            const u32 name = g.call(x, e, kOneMemberName, 0x800467B4u,
                                    {g.r32(l + lg::kLoaderArchive), g.r32(l + lg::kLoaderCursor)});
            g.w32(l + lg::kLoaderTexSet, static_cast<u32>(g.tex_digits(name)));
            g.w32(l + lg::kLoaderCursor, g.r32(l + lg::kLoaderCursor) + 1u);
            const s32 n = static_cast<s32>(g.r32(l + lg::kLoaderTexSet));
            if (n == 0) continue;
            const u32 entry = lg::kTexSetTable + (static_cast<u32>(n) << 3);  // unchecked, as the original
            if (g.r32(entry) != 0) {
                g.w32(entry, g.r32(entry) + 1u);
                continue;
            }
            u32 tex = g.call(x, e, kNew, 0x80046844u, {0x58u});
            if (tex != 0) tex = g.call(x, e, kOneCtor, 0x80046858u, {tex, 0u, 0u});
            g.w32(l + lg::kLoaderTexArchive, tex);
            if (g.r32(l + lg::kLoaderTexArchive) == 0) continue;
            // The original's sprintf with (stage, n) for "%s/%s_TEX%02d.one" (README "Contracts"): called as it is.
            g.c.cr &= ~0x02000000u;  // crclr cr1eq (no floating-point arguments)
            g.call(x, e, kSprintf, 0x80046888u, {x + 8u, kTexFormat, l + lg::kLoaderStage, g.r32(l + lg::kLoaderTexSet)});
            const u32 ok = g.call(x, e, kOneOpenAsync, 0x800468A4u, {g.r32(l + lg::kLoaderTexArchive), x + 8u, 0u, 0u, 0u, 0u}) & 0xFFu;
            if (ok) {
                set_state(3);
                return;
            }
            g.call(x, e, kOneDestroy, 0x800468C4u, {g.r32(l + lg::kLoaderTexArchive), 1u});
            g.w32(l + lg::kLoaderTexArchive, 0);
        }
        set_state(8);
        break;
    }
    case 3: {
        if ((g.call(x, e, kOneReady, 0x80046918u, {g.r32(l + lg::kLoaderTexArchive)}) & 0xFFu) == 0) break;
        const s32 n = static_cast<s32>(g.r32(l + lg::kLoaderTexSet));
        const u32 dict = (n > 0 && n < 10) ? g.r32(lg::kTexSetTable + (static_cast<u32>(n) << 3) + 4u) : 0u;
        if (dict == 0) g.call(x, e, kMemberDict, 0x80046974u, {g.r32(l + lg::kLoaderTexArchive), 2u, kTexDictLoaded, l});
        set_state(4);
        break;
    }
    case 5:
        g.call(x, e, kOneDestroy, 0x8004698Cu, {g.r32(l + lg::kLoaderTexArchive), 1u});
        g.w32(l + lg::kLoaderTexArchive, 0);
        set_state(2);
        break;
    case 8:
        set_state(start_layers(g, x, l, g.r32(l + lg::kLoaderSlot), g.r32(l + lg::kLoaderArchive),
                               static_cast<s32>(g.r32(l + lg::kLoaderBlock)))
                      ? 9u
                      : 0xAu);
        break;
    case 0xA: {
        const u32 archive = g.r32(l + lg::kLoaderArchive);
        const s32 index = static_cast<s32>(g.call(x, e, kOneFindMember, 0x800469E4u, {archive, kColiTag, 2u}));
        if (index > 0) {
            g.call(x, e, kMemberWorld, 0x80046A00u, {archive, static_cast<u32>(index), kColiLoaded, l});
            set_state(0xB);
        } else {
            g.w32(g.r32(l + lg::kLoaderSlot), 5);
            set_state(0xC);
        }
        break;
    }
    case 0xC:
        set_state(0);
        g.w16(l + 4u, g.r16(l + 4u) | 1u);
        break;
    default:
        break;
    }
}

void layer_loaded(Run& g, u32 world, u32 ctx) {
    const u32 e = g.entry_sp, y = e - 0x20u;
    g.frame(y, e, g.c.lr);
    const u32 loader = g.r32(ctx), slot = g.r32(ctx + 4u), layer = g.r32(ctx + 8u);
    const u32 rec = slot + lg::kSlotLayers + lg::kLayerRecStride * layer;
    g.w32(rec, world);
    if (g.r32(rec) != 0) {
        const u32 manager = g.call(y, e, kAnimManager, 0x80046474u, {});
        g.call(y, e, kAnimRegister, 0x80046498u, {y + 8u, manager, g.r32(rec), 0u, loader + lg::kLoaderPath, 0u, 0u});
        g.w16(rec + 8u, g.r16(y + 8u));
        g.w16(rec + 0xAu, g.r16(y + 0xAu));
        g.call(y, e, kEnvMap, 0x800464B0u, {g.r32(rec)});
    }
    g.w8(loader + lg::kLoaderPending + g.r32(ctx + 8u), 0);
    for (u32 k = 0; k < 15u; ++k)
        if (g.r8(loader + lg::kLoaderPending + k) != 0) {
            g.call(y, e, kDelete, 0x800464ECu, {ctx});
            return;
        }
    g.w32(slot, 4);
    g.w32(loader + lg::kLoaderState, 0xA);
    g.call(y, e, kDelete, 0x80046518u, {ctx});
}

void coli_loaded(Run& g, u32 world, u32 loader) {
    const u32 slot = g.r32(loader + lg::kLoaderSlot);
    g.w32(slot + lg::kSlotColi, world);
    g.w32(slot, 5);
    g.w32(loader + lg::kLoaderState, 0xC);
}

void tex_dict_loaded(Run& g, u32 dict, u32 loader) {
    const u32 e = g.entry_sp;
    g.frame(e - 0x20u, e, g.c.lr);
    const u32 entry = lg::kTexSetTable + (g.r32(loader + lg::kLoaderTexSet) << 3);  // unchecked, as the original
    g.w32(entry + 4u, dict);
    const u32 again = lg::kTexSetTable + (g.r32(loader + lg::kLoaderTexSet) << 3);
    g.w32(again, g.r32(again) + 1u);
    g.w32(loader + lg::kLoaderState, 5);
}

u32 loader_dtor(Run& g, u32 l, u32 flags) {
    if (l == 0) return 0;
    const u32 e = g.entry_sp, sp = e - 0x10u;
    g.frame(sp, e, g.c.lr);
    g.w32(l + 0x18u, kLoaderVtable);
    if (const u32 a = g.r32(l + lg::kLoaderArchive)) g.call(sp, e, kOneDestroy, 0x80046A9Cu, {a, 1u});
    if (const u32 b = g.r32(l + lg::kLoaderTexArchive)) g.call(sp, e, kOneDestroy, 0x80046AB0u, {b, 1u});
    const u32 registry = g.call(sp, e, kBusyRegistry, 0x80046AB4u, {});
    g.call(sp, e, kBusyRemove, 0x80046ABCu, {registry, l});
    g.call(sp, e, kTaskDtor, 0x80046AC8u, {l, 0u});
    if (static_cast<s16>(flags & 0xFFFFu) > 0) g.call(sp, e, kDelete, 0x80046AD8u, {l});
    return l;
}

}  // namespace

void install(Cpu& cpu) {
    auto adapter = std::make_shared<Adapter>();
    const auto own = [&cpu](u32 address, const char* name, auto body) {
        cpu.install_hle(address, [body](Cpu& c) {
            const u32 sp = c.gpr[1];
            u32 saved[18];
            std::memcpy(saved, &c.gpr[14], sizeof(saved));
            try {
                Run g{c, sp};
                body(g);
            } catch (const Stopped&) {
            }
            c.gpr[1] = sp;
            std::memcpy(&c.gpr[14], saved, sizeof(saved));
            return true;  // an owner never declines
        }, std::string("landstream: ") + name);
    };
    own(kTbmExec, "TBlockManage::Exec", [adapter](Run& g) { tbm_exec(g, *adapter, g.c.gpr[3]); });
    own(kLoaderExec, "LandALoadMananger::Exec", [](Run& g) {
        const u32 l = g.c.gpr[3];
        const u32 before = sw::tracing(sw::B67) ? g.r32(l + lg::kLoaderState) : 0u;
        loader_exec(g, l);
        if (sw::tracing(sw::B67) && g.r32(l + lg::kLoaderState) != before)
            sw::trace_line(sw::B67, "loader 0x%08X block %d state %u -> %u", l, static_cast<s32>(g.r32(l + lg::kLoaderBlock)),
                           before, g.r32(l + lg::kLoaderState));
    });
    own(kLayerLoaded, "LayerLoaded", [](Run& g) { layer_loaded(g, g.c.gpr[3], g.c.gpr[4]); });
    own(kColiLoaded, "ColiLoaded", [](Run& g) { coli_loaded(g, g.c.gpr[3], g.c.gpr[4]); });
    own(kTexDictLoaded, "TexDictLoaded", [](Run& g) { tex_dict_loaded(g, g.c.gpr[3], g.c.gpr[4]); });
    own(kLoaderDtor, "LandALoadMananger dtor", [](Run& g) { g.c.gpr[3] = loader_dtor(g, g.c.gpr[3], g.c.gpr[4]); });
}

::landstream::GuestView observe(Cpu& c) {
    ::landstream::GuestView view;
    const u32 t = c.mem_read32(lg::kRegistry);
    if (t == 0 || c.mem_read32(t + lg::kTbmBdt) == 0) return view;
    view.has_stage = true;
    const u32 cur = c.mem_read32(t + lg::kTbmCurrent) & 1u;
    for (u32 b = 0; b < static_cast<u32>(ls::kBlocks); ++b) {
        const bool m0 = c.mem_read16(t + lg::kTbmMasks + 2u * b) != 0;
        const bool m1 = c.mem_read16(t + lg::kTbmMasks + lg::kTbmMaskBytes + 2u * b) != 0;
        view.either[b] = m0 || m1;
        view.current[b] = cur ? m1 : m0;
        const u32 slot = c.mem_read32(t + lg::kTbmSlot + 4u * b);
        view.resident[b] = slot != 0 && static_cast<s32>(c.mem_read32(slot)) == 5;
        view.drawn[b] = view.current[b] && view.resident[b];
    }
    for (u32 i = 0; i < static_cast<u32>(ls::kBlocks); ++i) {
        const s16 b = static_cast<s16>(c.mem_read16(t + lg::kTbmList + 2u * i));
        if (b < 0 || b >= ls::kBlocks) break;
        view.listed[static_cast<std::size_t>(b)] = true;
    }
    view.stage_ready = c.mem_read8(t + lg::kTbmReadyLatch) != 0;
    return view;
}

}  // namespace gekko::landstream_owner
