// Stage-loading debug switches: configuration and the entry hooks (gekko/native_stage_switches.h).
#include "gekko/native_stage_switches.h"

#include "gekko/cpu.h"
#include "stageload/stage_switches.h"

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>

namespace gekko::stage_switches {

namespace sw = ::stageload::sw;

namespace {

constexpr u32 kRequestList = 0x80576FA4u;  // the load request list (r7 section 4; B98)  // liveness-roots: value-only

bool in_range(const sw::Def& d, u32 lr) { return d.lr_lo == 0u || (lr >= d.lr_lo && lr < d.lr_hi); }

// The text of one occurrence. Most switches log the entry's arguments; a few log what makes them readable.
void log_call(Cpu& c, sw::Id id, u32 address, u64& last) {
    switch (id) {
    case sw::B05: {  // one line per state change of StageManager +8
        const u64 state = c.mem_read32(c.gpr[3] + 8u);
        if (state == last) return;
        last = state;
        sw::trace_line(id, "tb=%llu manager=0x%08X state=%u", static_cast<unsigned long long>(c.time_base()), c.gpr[3],
                       static_cast<unsigned>(state));
        return;
    }
    case sw::B98:
        sw::trace_line(id, "tb=%llu teardown: list 0x%08X words %08X %08X %08X %08X", static_cast<unsigned long long>(c.time_base()),
                       kRequestList, c.mem_read32(kRequestList), c.mem_read32(kRequestList + 4u),
                       c.mem_read32(kRequestList + 8u), c.mem_read32(kRequestList + 0xCu));
        return;
    default:
        sw::trace_line(id, "tb=%llu at=0x%08X lr=0x%08X r3=0x%08X r4=0x%08X r5=0x%08X r6=0x%08X",
                       static_cast<unsigned long long>(c.time_base()), address, c.lr, c.gpr[3], c.gpr[4], c.gpr[5],
                       c.gpr[6]);
        return;
    }
}

// A function the generator inlined into its callers cannot be hooked (its direct calls never reach a hook; the CPU
// refuses the install). The switch then acts only where a native check covers it; the line says so.
bool hookable(Cpu& cpu, u32 address, const char* what) {
    if (!cpu.is_inlined_leaf(address)) return true;
    std::printf("[stage-switches] %s: 0x%08X not hooked, the image inlines it into its callers\n", what, address);
    return false;
}

void chain(Cpu& cpu, u32 address, sw::Id id) {
    if (!hookable(cpu, address, sw::defs()[id].name)) return;
    Cpu::HleHandler previous;
    std::string previous_name;
    for (const auto& entry : cpu.hle_entries()) {
        if (entry.address == address) {
            previous = entry.handler;
            previous_name = entry.name;
        }
    }
    const sw::Def& d = sw::defs()[id];
    const sw::Mode mode = sw::mode(id);
    auto last = std::make_shared<u64>(~0ull);
    cpu.install_hle(
        address,
        [previous, id, address, mode, last](Cpu& c) {
            const sw::Def& def = sw::defs()[id];
            if (in_range(def, c.lr)) {
                if (mode == sw::Mode::Trace) {
                    log_call(c, id, address, *last);
                } else if (mode == sw::Mode::Off && (id != sw::B03 || c.gpr[3] == 1u)) {
                    sw::trace_line(id, "off: skipped at=0x%08X lr=0x%08X", address, c.lr);
                    c.gpr[3] = def.skip_r3;
                    return true;
                }
            }
            return previous ? previous(c) : false;
        },
        std::string("stage switch ") + d.id + " " + d.name + (previous ? " + " + previous_name : std::string()));
}

// The gimmick channel: one line per Create of a listed class (trace channel gimmick.<class>).
void chain_gimmick(Cpu& cpu, u32 address, const char* cls) {
    if (!hookable(cpu, address, cls)) return;
    Cpu::HleHandler previous;
    for (const auto& entry : cpu.hle_entries())
        if (entry.address == address) previous = entry.handler;
    cpu.install_hle(
        address,
        [previous, address, cls](Cpu& c) {
            sw::trace_line(sw::G_GIMMICK, "gimmick.%s create tb=%llu at=0x%08X lr=0x%08X r3=0x%08X r4=0x%08X r5=0x%08X", cls,
                           static_cast<unsigned long long>(c.time_base()), address, c.lr, c.gpr[3], c.gpr[4], c.gpr[5]);
            return previous ? previous(c) : false;
        },
        std::string("stage switch G4 gimmick.") + cls);
}

}  // namespace

void configure() {
    const auto errors = sw::configure();
    for (const auto& e : errors) std::fprintf(stderr, "[stage-switches] %s (left at its default)\n", e.c_str());
    if (sw::list_requested()) sw::dump(stdout);
    std::printf("[stage-switches] %u switches; non-default: %s\n", static_cast<unsigned>(sw::count()), sw::summary().c_str());
}

u32 install(Cpu& cpu) {
    u32 hooks = 0;
    if (sw::mode(sw::G_GIMMICK) == sw::Mode::Trace) {
        std::size_t n = 0;
        const sw::GimmickCreate* list = sw::gimmick_creates(n);
        for (std::size_t k = 0; k < n; ++k)
            if (sw::gimmick_traced(list[k].cls)) {
                chain_gimmick(cpu, list[k].create, list[k].cls);
                ++hooks;
            }
    }
    for (int i = 0; i < sw::kCount; ++i) {
        const sw::Id id = static_cast<sw::Id>(i);
        const sw::Def& d = sw::defs()[i];
        if (d.mechanism != sw::Mechanism::Hook || sw::mode(id) == sw::Mode::Orig) continue;
        if (d.addresses == nullptr) {
            chain(cpu, d.owner, id);
            ++hooks;
        } else {
            for (const u32* a = d.addresses; *a != 0u; ++a) {
                chain(cpu, *a, id);
                ++hooks;
            }
        }
    }
    if (hooks != 0u) std::printf("[stage-switches] %u entry hooks installed\n", static_cast<unsigned>(hooks));
    return hooks;
}

}  // namespace gekko::stage_switches
