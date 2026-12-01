#pragma once

// Far World V10a: the black-void classifier of the stage fog zones (docs/far-world/REGION_VIS.md section 4e; record
// distance-streaming-re\r4-02-stage-specific-visibility README sections 7.1-7.4, user decision 2026-12-01).
//
// A .fog entry (TFogSet 0x8016A904's zone: its 128-bit area mask names the BDT blocks it covers) is a VOID zone when
// all three hold (data only; no stage id, no stage list):
//   1. black: fog on (+0x18 == 1) and the authored colour (+0x24..+0x26) is (0, 0, 0). The clear colour is the fog
//      colour in every fog-on zone (TFogSet writes the same eased lanes to 0x8057E760), so the background is black too;
//   2. no authored horizon: no block of the zone has a backdrop-class _N_ / _D_ layer (backdrop_class.h; a local
//      _N_ / _D_ detail is a wall or tunnel, not a horizon);
//   3. the far plane hides no authored land: for each eye block of the zone (its BDT boxes that are not whole-stage),
//      the share of the stage's fogged land area (every layer but _N_, _D_, _G_, _GL_) whose triangle centroid is
//      farther than the entry's far plane from the block's boxes; median <= 2 % AND max <= 25 % over the zone's eye
//      blocks (a zone whose blocks have only whole-stage boxes: the union of its boxes, i.e. 0). r4-02 wrote max <= 20 %;
//      25 % here (kVoidHiddenMax: r4-02 measured without block 68).
// Every other fog-on zone is a LIMIT zone (the hardware draw distance: normal Far World). Fog-off entries keep nothing.
//
// Pure functions of the disc data (the stage's .fog, BDT and block geometry): the world cache runs it on a worker at
// the stage's inventory; the unit test reproduces r4-02's verdict table 7.3 over every stage on the disc.

#include <array>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "far_world/types.h"

namespace far_world {

inline constexpr unsigned kVoidFogEntries = 24u;        // .fog: 24 entries of 0x28 bytes
inline constexpr float kVoidHiddenMedianMax = 0.02f;    // rule 3: median share of fogged land beyond the far plane
// rule 3: largest share over the zone's eye blocks. r4-02 7.2 wrote 20 %, just above Mad Matrix's 19.7 % measured on
// land without block 68 (its RW 3.6 world was missing from r2-06's geo.pkl); with block 68's 342 triangles Mad Matrix
// is 20.6 %. Deliberate spec change (REGION_VIS.md 4e): 25 %; no other zone of the disc is decided by this bound (every
// other black zone without a horizon has a median above 2 %).
inline constexpr float kVoidHiddenMax = 0.25f;
inline constexpr float kVoidWholeStageShare = 0.9f;     // a box spanning this share of the stage extent on x or z

// One .fog entry as the file holds it (05-fog section 8: little-endian; +0x20 < 1 defaulted to far by 0x8016A4EC).
struct VoidFogEntry {
    std::uint32_t mask[4] = {0, 0, 0, 0};  // area a = bit (a & 31) of word (a >> 5)
    float far_plane = 0.0f;
    float start = 0.0f;
    std::uint32_t on = 0;
    std::uint8_t b = 0, g = 0, r = 0;      // +0x24, +0x25, +0x26
};
// Parses a stgNNNN.fog file (960 bytes); false when it is shorter than 24 entries.
bool parse_fog_file(const std::uint8_t* data, std::size_t size, std::array<VoidFogEntry, kVoidFogEntries>* out);

// The stage as the classifier sees it.
struct VoidStage {
    std::vector<std::pair<int, Box>> records;  // the BDT {block, box}
    std::vector<float> centroids;              // fogged land triangles of every block: 3 floats each ...
    std::vector<float> areas;                  // ... and their areas
    std::vector<int> horizon_blocks;           // blocks with a backdrop-class _N_ / _D_ layer
};

struct VoidVerdict {
    bool used = false;      // the entry's mask is not empty
    bool fog_on = false;
    bool black = false;
    bool horizon = false;   // a block of the zone has a backdrop-class _N_ / _D_ layer
    unsigned eye_blocks = 0;  // blocks with region boxes (0: the union of the zone's boxes was used)
    float hidden_median = 0.0f, hidden_max = 0.0f;
    bool is_void = false;
    std::string reason;     // why (for logs and the test table)
};
VoidVerdict classify_void_entry(const VoidFogEntry& entry, const VoidStage& stage);
std::array<VoidVerdict, kVoidFogEntries> classify_void_zones(const std::array<VoidFogEntry, kVoidFogEntries>& entries,
                                                             const VoidStage& stage);

// Whether any entry can be void (fog on, black, with areas): only then does the classifier need the stage's land.
bool stage_void_census_needed(const std::array<VoidFogEntry, kVoidFogEntries>& entries);

// The void weight w itself (eased like TFogSet's colour lanes) lives with erratum E5's fog evaluation:
// far_world::FogErratum (include/far_world/haze.h).

}  // namespace far_world
