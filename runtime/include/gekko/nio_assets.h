#pragma once

// The game's files on nio (docs/io/NIO_API.md "Game bridge"): what io-callers (RtGCNFS / RW file API / TBGRead / the
// sync loads) and io-cri (gcCi / ADXF / AFS / ADXSTM / Sofdec) use to read game files on the nio engine.
//
// Why a bridge and not the raw nio::Vfs: the bytes a game read must return are the AssetSystem's - the namespace
// entry's declared size, zero past it, a mod's replacement, a native replacement (AssetSystem::replace /
// replace_virtual: the switchable voice archive, ...), the read patch (button glyphs) - exactly what device_read
// copies. source() wraps all of that as one nio::Source, so an asynchronous read on the engine delivers the same bytes
// device_read delivers, on any thread.
//
//   resolve(token)   the guest-held 32-bit handle (RtFile +0x70, gcCi handles) -> (asset, 64-bit offset), with
//                    device_read's refusals (Unmapped / OutOfRange); const, no counters, any thread
//   source(id)       the asset's bytes as a nio::Source (cached per asset; any thread after the mount)
//   submit(...)      an asynchronous read of an asset range on the process engine (nio::Engine::shared())
//   prefetch(id)     the host page-in hint (replaces ds_asyncio::Prefetcher::submit)
//
// Guest memory as a destination: a host pointer into guest memory (GuestMemory::write_in_place / peek) is a valid
// `dest`. The engine writes it from a worker thread; the caller must not let the guest observe those bytes before
// Ticket::wait returned at its deterministic publication point (docs/io/io-core/README.md "Publication rule").

#include <cstddef>
#include <cstdint>

#include "gekko/asset_runtime.h"
#include "gekko/types.h"
#include "nio/engine.h"
#include "nio/source.h"
#include "nio/vfs.h"

namespace gekko::assets {
class AssetSystem;
}

namespace gekko::nio_assets {

// The engine every game reader uses (nio::Engine::shared()).
nio::Engine& engine() noexcept;

struct Target {
    assets::AssetId id{};
    u64 offset = 0;  // file offset of the token's byte
    u64 size = 0;    // the file's declared size
};
enum class Resolve : u8 { Ok = 0, Unmapped, OutOfRange };
// device_read's decode of `token` for a request of `length` bytes, without its counters or trace.
Resolve resolve(const assets::AssetSystem& assets, u32 token, u64 length, Target& out) noexcept;

// The asset's bytes as device_read returns them (declared size; replacement; read patch). Null for an invalid id or
// before the mount. Reads of the source never zero-fill (nio's contract); a ReadRequest with zero_fill = true (the
// default) gives device_read's zero-fill past the end.
nio::SourcePtr source(assets::AssetSystem& assets, assets::AssetId id);
// The same by namespace entry (RtGCNFS / gcCi opens resolve a path to an entry first).
nio::SourcePtr source_of_entry(assets::AssetSystem& assets, u32 entry);

// An asynchronous read of [offset, offset + length) of the asset into `dest` (zero-filled past the end) on engine().
nio::Ticket submit(assets::AssetSystem& assets, assets::AssetId id, u64 offset, u64 length, std::byte* dest,
                   nio::Priority priority = nio::Priority::Normal, nio::Callback on_complete = {}, u64 group = 0);
// A synchronous read, as device_read without the guest side (counters, trace, observers): true when every byte was
// delivered.
bool read(assets::AssetSystem& assets, assets::AssetId id, u64 offset, u64 length, std::byte* dest);

// The host page-in hint for a whole asset (game thread cost: one queue push).
void prefetch(assets::AssetSystem& assets, assets::AssetId id);

// The host VFS behind the mounted storage backend, or null when the backend is not on nio.
const nio::Vfs* host_vfs(const assets::AssetSystem& assets) noexcept;

}  // namespace gekko::nio_assets
