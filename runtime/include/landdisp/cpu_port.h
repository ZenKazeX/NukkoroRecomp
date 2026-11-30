#pragma once

// The running game's port for the land display / culling functions (guest_port.h): guest memory through the Cpu's
// accessors, guest calls through gekko::guest_call (the recompiled table in production, the nested interpreter in the
// reference build). `link` must be an address inside the original function the native code stands in for
// (native_guest_call.h); temporaries live in a GuestFrame above the r1 the calls use.

#include "gekko/cpu.h"
#include "gekko/native_guest_call.h"
#include "landdisp/guest_port.h"

#include <bit>
#include <initializer_list>
#include <optional>

namespace landdisp {

class CpuPort {
public:
    CpuPort(gekko::Cpu& c, u32 link) : c_(c), link_(link) {}

    u8 r8(u32 a) { return c_.mem_read8(a); }
    u16 r16(u32 a) { return c_.mem_read16(a); }
    u32 r32(u32 a) { return c_.mem_read32(a); }
    float rf(u32 a) { return std::bit_cast<float>(c_.mem_read32(a)); }
    void w8(u32 a, u8 v) { c_.mem_write8(a, v); }
    void w16(u32 a, u16 v) { c_.mem_write16(a, v); }
    void w32(u32 a, u32 v) { c_.mem_write32(a, v); }
    void wf(u32 a, float v) { c_.mem_write32(a, std::bit_cast<u32>(v)); }

    u32 call(u32 fn, std::initializer_list<u32> args) {
        if (!ok_) return 0;
        u32 result = 0;
        ok_ = gekko::guest_call(c_, fn, link_, args, result);
        return ok_ ? result : 0u;
    }
    u32 call_f(u32 fn, std::initializer_list<u32> args, float f1) {
        const double d = f1;
        c_.fpr[1].bits[0] = c_.fpr[1].bits[1] = std::bit_cast<gekko::u64>(d);
        return call(fn, args);
    }
    float f1() const { return static_cast<float>(std::bit_cast<double>(c_.fpr[1].bits[0])); }
    u32 temp(u32 bytes) {
        if (!frame_) frame_.emplace(c_, bytes < 0x40u ? 0x40u : bytes);
        return frame_->base();
    }
    bool ok() const { return ok_; }

private:
    gekko::Cpu& c_;
    u32 link_;
    bool ok_ = true;
    std::optional<gekko::GuestFrame> frame_;
};

}  // namespace landdisp
