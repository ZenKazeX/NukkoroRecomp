#pragma once

// The landscape streamer's seams to the other rewrite pieces (docs/distance-streaming/landstream/README.md, "Seams").
// Each interface is written against the CURRENT guest behaviour of the function it stands for (the address is
// given), so the guest functions, a native archives piece or a test fake can sit behind it without changing the
// streamer. Handles are opaque 64-bit values (0 = none); the streamer never looks inside them.
//
// Owners: ArchiveApi is the archives piece's (ONE layer, TOneFileAsync member loads; RE area 07), its read underneath
// is the asyncio piece's (TBGRead, area 08). ContentApi is RenderWare / the material-animation manager / the busy
// registry. The streamer calls every function at the original call site and in the original order (that order is
// what the oracle tests compare).

#include <cstdint>
#include <functional>

namespace landstream {

using ArchiveHandle = std::uint64_t;  // a ONE object (0x58 bytes in the guest)
using WorldHandle = std::uint64_t;    // an RpWorld
using DictHandle = std::uint64_t;     // an RwTexDictionary

// The material-animation handle the land manager keeps per layer ({u16 index, s16 serial} in the guest).
struct AnimHandle {
    std::uint16_t index = 0;
    std::int16_t serial = -1;
    friend bool operator==(const AnimHandle&, const AnimHandle&) = default;
};

// The ONE layer and its member jobs (RE area 07). Callbacks are made later, by the job, on the game thread, in the
// pass the archives piece decides (r2-04 1.5(e): a job created in pass P calls back in P+5, P+4 for a stored member).
class ArchiveApi {
public:
    virtual ~ArchiveApi() = default;
    // `new ONE(0x58)` + ctor 0x8004CFD8(arc, name, 0). name == nullptr: an empty object for an asynchronous open;
    // otherwise a SYNCHRONOUS open of that file (texCM). 0 = the allocation failed.
    virtual ArchiveHandle create(const char* name) = 0;
    // 0x8004CC94(arc, path, 0, 0, 0, 0): queue the asynchronous read. false = refused (busy object or a name the baked
    // file table does not have: the block becomes an EMPTY resident block, 03 5.6).
    virtual bool open_async(ArchiveHandle archive, const char* path) = 0;
    // 0x8004CB20(arc): the queued read has finished and the archive is usable.
    virtual bool ready(ArchiveHandle archive) = 0;
    // The member count, read by the loader as `[arc+0x34]+0x10` (members are indexed 2 .. count+1).
    virtual std::int32_t member_count(ArchiveHandle archive) = 0;
    // 0x8004CA50(arc, index): the member's name, or nullptr.
    virtual const char* member_name(ArchiveHandle archive, std::int32_t index) = 0;
    // 0x8004C878(arc, tag, from): the first member index >= from whose name contains tag; <= 0 = none.
    virtual std::int32_t find_member(ArchiveHandle archive, const char* tag, std::int32_t from) = 0;
    // 0x8004C938(arc, name): the member called name.
    virtual std::int32_t find_member_named(ArchiveHandle archive, const char* name) = 0;
    // 0x8004B318(arc, index, cb, ctx): an asynchronous RpWorld member load (a group-0 job); done(world) later.
    virtual void load_world_async(ArchiveHandle archive, std::int32_t index, std::function<void(WorldHandle)> done) = 0;
    // 0x8004BF68(arc, index, cb, ctx) with a callback: an asynchronous dictionary load; done(dict) later.
    virtual void load_dict_async(ArchiveHandle archive, std::int32_t index, std::function<void(DictHandle)> done) = 0;
    // 0x8004BF68(arc, index, 0, 0): a SYNCHRONOUS dictionary load.
    virtual DictHandle load_dict_sync(ArchiveHandle archive, std::int32_t index) = 0;
    // 0x8004CF90(arc, 1): close and delete (frees the archive buffer).
    virtual void destroy(ArchiveHandle archive) = 0;
};

// RenderWare objects, the material-animation manager and the busy registry, as the land code uses them.
class ContentApi {
public:
    virtual ~ContentApi() = default;
    // RwTexDictionarySetCurrent 0x8048E114.
    virtual void set_current_dict(DictHandle dict) = 0;
    // 0x80043A8C(world, "LandManager.cpp", line): RpWorldDestroy.
    virtual void destroy_world(WorldHandle world, int line) = 0;
    // 0x80043A68(dict, "LandManager.cpp", line): RwTexDictionaryDestroy.
    virtual void destroy_dict(DictHandle dict, int line) = 0;
    // 0x8004FBD0(&h, 0x80013BC4(), world, 0, name, 0, 0): register the world's material animations.
    virtual AnimHandle register_animation(WorldHandle world, const char* name) = 0;
    // 0x80045AC0(&h) != 0: the handle still names a live registration.
    virtual bool animation_live(const AnimHandle& handle) = 0;
    // 0x8004F9F4(0x80013BC4(), &h): unregister.
    virtual void unregister_animation(const AnimHandle& handle) = 0;
    // 0x80038148(world): environment-map scale of a freshly loaded layer world.
    virtual void prepare_world(WorldHandle world) = 0;
    // 0x80039640(0x80014534(), dict, 6): texture filter mode 6 over the stage's texCM (also called with 0).
    virtual void filter_texcm(DictHandle dict) = 0;
    // 0x8025D580(0x80014B90(), loader, 0, "LandALoadManager") / 0x8025D4C8(0x80014B90(), loader): the busy registry
    // (RE 07 "busy-registry"); `loader` is the loader's identity.
    virtual void busy_add(const void* loader) = 0;
    virtual void busy_remove(const void* loader) = 0;
};

}  // namespace landstream
