// Stage-loading debug switches (docs/STAGE_LOADING_SWITCHES.md; RE record distance-streaming-re/r7-stage-loading).
//
// One switch per distinct behaviour of the original stage-loading sequence (B01..B98 of r7 section 14) plus three
// global switches. Every switch defaults to the original behaviour; a run with no switch set installs nothing and
// changes nothing (the native checks read one byte that equals the original's choice).
//
// A switch is set by the environment variable SHADOW_SL_<NAME> (NAME upper case) or on the command line with
// --sl <name>=<value> (repeatable; the command line wins over the environment). Values:
//   orig | on | default        the original behaviour (the default)
//   trace                      log every occurrence (one "[sl] ..." line each) and keep the original behaviour
//   off                        turn the behaviour off (only where the registry lists "off")
//   alt                        the switch's alternative behaviour (only where the registry lists "alt")
//   <integer>                  a replacement value (only for value switches; the registry lists "value")
// Globals: SHADOW_SL_TRACE=all|<id or name>,... traces several at once; SHADOW_SL_TRACE_FILE=<path> sends the trace
// lines to a file instead of stdout; SHADOW_SL_LIST=1 (or --sl-list, which then exits) prints the registry.
//
// Pure C++20, no guest header: the native owners (stageload, landstream, setobj) and the hook installer
// (gekko/native_stage_switches.cpp) read it.
#pragma once

#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

namespace stageload::sw {

enum class Mode : std::uint8_t { Orig = 0, Trace = 1, Off = 2, Alt = 3 };

// What a switch accepts besides "orig".
enum Accept : std::uint8_t { kTrace = 1, kOff = 2, kAlt = 4, kValue = 8 };

// How the switch acts. Hook: an entry hook at each `addresses` entry, installed only when the switch is not "orig"
// (chained in front of any owner already there). Native: a check inside a native owner (stageload, landstream,
// setobj), which reads the switch's mode byte.
enum class Mechanism : std::uint8_t { Hook, Native, Global };

// The behaviour ids. Order = r7 section 14; Count follows the last.
enum Id : std::uint16_t {
    B01, B02, B03, B04, B05, B06, B07, B08, B09, B10, B11, B12, B13, B14, B15, B16, B17, B18, B19, B20,
    B21, B22, B23, B24, B25, B26, B27, B28, B29, B30, B31, B32, B33, B34, B35, B36, B37, B38, B39, B40,
    B41, B42, B43, B44, B45, B46, B47, B48, B49, B50, B51, B52, B53, B54, B55, B56, B57, B58, B59, B60,
    B61, B62, B63, B64, B65, B66, B67, B68, B69, B70, B71, B72, B73, B74, B75, B76, B77, B78, B79, B80,
    B81, B82, B83, B84, B85, B86, B87, B88, B89, B90, B91, B92, B93, B94, B95, B96, B97, B98,
    kBehaviours,
    G_TRACE = kBehaviours, G_TRACE_FILE, G_LIST,
    // Trace channels for the gimmick catalogue (distance-streaming-re/r7-gimmick-catalogue); their variables keep the
    // catalogue's names (SHADOW_GIMMICK_TRACE, SHADOW_LINKSW_TRACE, ...), see env_name().
    G_GIMMICK, G_LINKSW, G_CHARCMD, G_MISSION, G_SCORE, G_STAGEDISPATCH,
    kCount
};

struct Def {
    const char* id;        // "B07" / "G1"
    const char* name;      // lower_snake; the variable is SHADOW_SL_<NAME>
    const char* phase;     // r7 phase (P0..P13)
    std::uint32_t owner;   // the owning original function (r7 section 14)
    Mechanism mechanism;
    std::uint8_t accept;   // Accept bits
    std::int32_t value;    // value switches: the original's value
    std::uint32_t skip_r3; // Hook + off: r3 the skipped function returns
    const std::uint32_t* addresses;  // Hook: the hooked entries (null-terminated); null = {owner}
    std::uint32_t lr_lo, lr_hi;      // Hook: off / trace act only when LR is in [lr_lo, lr_hi) (0, 0 = any caller)
    const char* behaviour; // what the original does
    const char* effect;    // what off / alt / value / trace does
};

const Def* defs() noexcept;  // kCount entries
constexpr std::size_t count() noexcept { return kCount; }

// The effective settings. Plain bytes / words: the native checks are one load each.
struct State {
    Mode mode[kCount]{};
    std::int32_t value[kCount]{};
};
extern State g_state;

inline Mode mode(Id id) noexcept { return g_state.mode[id]; }
inline bool tracing(Id id) noexcept { return g_state.mode[id] == Mode::Trace; }
inline bool is_off(Id id) noexcept { return g_state.mode[id] == Mode::Off; }
inline bool is_alt(Id id) noexcept { return g_state.mode[id] == Mode::Alt; }
// Value switches: the original's value unless a value was given.
inline std::int32_t value(Id id) noexcept { return g_state.value[id]; }

// Resets to the defaults (every mode Orig, every value the original's).
void reset() noexcept;
// Parses one assignment "<name or id>=<value>" (or a name and a value). False with a reason when the name is unknown
// or the value is not accepted by that switch.
bool set(std::string_view name, std::string_view value, std::string* error = nullptr);
// A command-line assignment, applied by configure() after the environment.
void add_cli(std::string assignment);
// Reads SHADOW_SL_* (through `getenv`, the C library's by default) and then the command-line assignments. Returns the
// errors (one line each); unknown or refused values leave that switch at its default.
std::vector<std::string> configure(const char* (*getenv_fn)(const char*) = nullptr);
// True when any switch is not at its default.
bool any_set() noexcept;
// "none" or "name=value,..." of every switch not at its default (for the run's own output).
std::string summary();
// The registry as a table (id, env variable, default, accepts, mechanism, owner, phase, behaviour, effect).
void dump(std::FILE* out);
bool list_requested() noexcept;  // SHADOW_SL_LIST=1 or --sl-list

// The variable of a switch: SHADOW_SL_<NAME>, or the catalogue's own name for the trace channels.
std::string env_name(Id id);
// The gimmick channel (SHADOW_GIMMICK_TRACE=<CLASS>,...|*): true when the class's Create is traced.
bool gimmick_traced(std::string_view cls);
struct GimmickCreate {
    const char* cls;
    std::uint32_t create;
};
// Every class of the catalogue with its Create address (generated: gimmick_create_data.inc).
const GimmickCreate* gimmick_creates(std::size_t& n) noexcept;

// One trace line: "[sl] <id> <name> <text>". Goes to SHADOW_SL_TRACE_FILE or stdout.
void trace_line(Id id, const char* fmt, ...);
// Lines written so far (tests and the end-of-run summary).
std::uint64_t trace_lines() noexcept;

}  // namespace stageload::sw
