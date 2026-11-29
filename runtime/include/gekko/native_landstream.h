#pragma once

// The landscape block streamer, owned natively (docs/distance-streaming/landstream/README.md, "Installed").
//
// Owned guest entries (extract/native-owners.txt; Owners::addresses()): the whole group-10 "Landscape" pass and the
// callbacks of its loaders.
//   0x8003AAE8 TBlockManage::Exec       - BuildMask, Stream (Request, the loader ctor, UnloadSlot), grace counter
//   0x800466B4 LandALoadMananger::Exec  - the 13-state loader, StartLayers
//   0x80046438 / 0x80046418 / 0x800463A8 - the layer, COLI and TEX-dictionary callbacks (run by member jobs, group 0)
//   0x80046A60 LandALoadMananger dtor   - run by the task walker when a killed loader is deleted
// Their only-callers-are-owned callees (BuildMask 0x8003A8D4, Stream 0x8003A6DC, Request 0x800462EC, the loader ctor
// 0x80046AF0, StartLayers 0x8004652C) are no longer reached.
//
// The guest objects stay guest memory, exactly as the original leaves them: TBlockManage (0x980), the land manager
// (0x80572560), the `_TEX` table (0x805742E0) and every loader task (0xD8, allocated with the game's own operator new,
// so the heap is the original's). The readiness readers, the layer draw, the fog task, the collision facades, WarpHole
// and the event code keep reading and writing them. The TBlockManage pass is the native landstream::BlockManage run
// through a guest-layout adapter (load the fields, run, write back); the land manager and loader paths are the native
// rules of land_manager.cpp / land_loader.cpp written over the guest layout. Every function the original calls on
// other subsystems - the ONE layer and its member jobs (archives piece, not installed), RenderWare destroys, the
// material-animation manager, the busy registry, the task tree, operator new / delete, player 0's position - is still
// called, through guest_call, at the original call site's stack depth and return address.
//
// Proof: runtime/tests/landstream_owner_contract_tests.cpp runs the original instructions and these owners on two
// machines over the same scenarios and compares every call and all of guest memory (the stack below the owner's frame
// excepted).

#include "gekko/types.h"
#include "landstream/extended_set.h"

#include <cstddef>

namespace gekko {
class Cpu;
}

namespace gekko::landstream_owner {

constexpr u32 kTbmExec = 0x8003AAE8u;
constexpr u32 kLoaderExec = 0x800466B4u;
constexpr u32 kLayerLoaded = 0x80046438u;
constexpr u32 kColiLoaded = 0x80046418u;
constexpr u32 kTexDictLoaded = 0x800463A8u;
constexpr u32 kLoaderDtor = 0x80046A60u;

struct Owners {
    struct Address {
        u32 address;
        const char* name;
    };
    static const Address* addresses(std::size_t& count) noexcept {
        static constexpr Address kAddresses[] = {{kTbmExec, "TBlockManage::Exec"},
                                                 {kLoaderExec, "LandALoadMananger::Exec"},
                                                 {kLayerLoaded, "LandALoad LayerLoaded"},
                                                 {kColiLoaded, "LandALoad ColiLoaded"},
                                                 {kTexDictLoaded, "LandALoad TexDictLoaded"},
                                                 {kLoaderDtor, "LandALoadMananger::~LandALoadMananger"}};
        count = sizeof(kAddresses) / sizeof(kAddresses[0]);
        return kAddresses;
    }
};

void install(Cpu& cpu);

// The original core as Far World's extended set reads it (landstream::observe over the guest objects; read only).
::landstream::GuestView observe(Cpu& cpu);

}  // namespace gekko::landstream_owner
