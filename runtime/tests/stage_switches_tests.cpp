// The stage-loading debug switch registry (stageload/stage_switches.h, docs/STAGE_LOADING_SWITCHES.md): every switch
// parses every value it accepts and refuses the others, defaults are the original's, the environment and the command
// line are read as documented, and the registry has one switch per r7 behaviour (B01..B98).
#include "stageload/stage_switches.h"

#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <string>

namespace sw = stageload::sw;

namespace {

int failures = 0;
void check(bool ok, const std::string& what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what.c_str());
        ++failures;
    }
}

std::map<std::string, std::string> g_env;
const char* fake_getenv(const char* name) {
    const auto it = g_env.find(name);
    return it == g_env.end() ? nullptr : it->second.c_str();
}

bool all_default() {
    for (std::size_t i = 0; i < sw::count(); ++i) {
        const auto id = static_cast<sw::Id>(i);
        if (sw::mode(id) != sw::Mode::Orig) return false;
        if (sw::value(id) != sw::defs()[i].value) return false;
    }
    return true;
}

}  // namespace

int main() {
    const sw::Def* d = sw::defs();
    // Shape: 98 behaviours in r7 order, unique names and ids, every behaviour traceable or alterable, owners set.
    check(sw::kBehaviours == 98, "98 behaviours");
    check(sw::count() == 107, "107 switches (98 + 9 globals)");
    std::set<std::string> names, ids;
    for (std::size_t i = 0; i < sw::count(); ++i) {
        check(names.insert(d[i].name).second, std::string("unique name ") + d[i].name);
        check(ids.insert(d[i].id).second, std::string("unique id ") + d[i].id);
        if (i < sw::kBehaviours) {
            char want[8];
            std::snprintf(want, sizeof(want), "B%02u", static_cast<unsigned>(i + 1));
            check(std::strcmp(d[i].id, want) == 0, std::string("order ") + d[i].id);
            check(d[i].owner != 0u, std::string("owner of ") + d[i].id);
            check(d[i].accept != 0u, std::string("accepts something: ") + d[i].id);
            check(d[i].mechanism != sw::Mechanism::Global, std::string("mechanism of ") + d[i].id);
            check((d[i].accept & sw::kValue) == 0u || d[i].value > 0, std::string("value default of ") + d[i].id);
        }
    }

    // Defaults: nothing set, summary "none".
    g_env.clear();
    check(sw::configure(fake_getenv).empty(), "empty environment: no errors");
    check(all_default(), "empty environment: every switch at its default");
    check(!sw::any_set() && sw::summary() == "none", "summary none");
    check(sw::value(sw::B49) == 30 && sw::value(sw::B60) == 3, "original values 30 / 3");

    // Every behaviour: each accepted value parses and sets the mode; each refused value is refused and leaves it alone.
    const char* words[] = {"trace", "off", "alt", "17"};
    for (int i = 0; i < sw::kBehaviours; ++i) {
        const auto id = static_cast<sw::Id>(i);
        const std::uint8_t a = d[i].accept;
        const bool accepts[] = {(a & sw::kTrace) != 0, (a & sw::kOff) != 0, (a & sw::kAlt) != 0, (a & sw::kValue) != 0};
        const sw::Mode modes[] = {sw::Mode::Trace, sw::Mode::Off, sw::Mode::Alt, sw::Mode::Alt};
        for (int w = 0; w < 4; ++w) {
            sw::reset();
            std::string error;
            const bool ok = sw::set(d[i].name, words[w], &error);
            check(ok == accepts[w], std::string(d[i].name) + "=" + words[w] + (ok ? " accepted" : " refused: " + error));
            if (ok) check(sw::mode(id) == modes[w], std::string(d[i].name) + "=" + words[w] + " mode");
            else check(sw::mode(id) == sw::Mode::Orig, std::string(d[i].name) + "=" + words[w] + " left at default");
            if (ok && w == 3) check(sw::value(id) == 17, std::string(d[i].name) + "=17 value");
            for (const char* back : {"orig", "on", "default"}) {
                check(sw::set(d[i].name, back), std::string(d[i].name) + "=" + back);
                check(sw::mode(id) == sw::Mode::Orig && sw::value(id) == d[i].value, std::string(d[i].name) + " back to orig");
            }
            // The id spelling and upper case work too.
            check(sw::set(d[i].id, "orig") && sw::set(std::string(d[i].name) == "" ? "x" : d[i].id, "ORIG"), "id spelling");
        }
        check(!sw::set(d[i].name, "bogus"), std::string(d[i].name) + "=bogus refused");
    }
    // A value equal to the original's is the default; a value below 1 is refused.
    sw::reset();
    check(sw::set("read_pause_countdown", "30") && sw::mode(sw::B49) == sw::Mode::Orig, "countdown 30 = orig");
    check(!sw::set("read_pause_countdown", "0"), "countdown 0 refused");
    check(!sw::set("no_such_switch", "trace"), "unknown name refused");

    // The environment: SHADOW_SL_<NAME>, the global trace list, the catalogue channels, the command line last.
    g_env = {{"SHADOW_SL_BUILD_MASK", "off"},
             {"SHADOW_SL_INIT_SETTLE", "5"},
             {"SHADOW_SL_TRACE", "b43,stream,dat_request"},
             {"SHADOW_SL_STREAM", "alt"},
             {"SHADOW_GIMMICK_TRACE", "RING,DASHPANEL"},
             {"SHADOW_SCORE_TRACE", "1"},
             {"SHADOW_SL_READY_BUG", "trace"}};  // ready_bug does not accept trace: an error, left at default
    sw::add_cli("spawn_gate=alt");
    sw::add_cli("init_settle=7");
    const auto errors = sw::configure(fake_getenv);
    check(errors.size() == 1, "one error (ready_bug=trace)");
    check(sw::is_off(sw::B63), "env build_mask=off");
    check(sw::value(sw::B60) == 7 && sw::is_alt(sw::B60), "command line wins: init_settle=7");
    check(sw::tracing(sw::B43) && sw::tracing(sw::B42), "SHADOW_SL_TRACE list");
    check(sw::is_alt(sw::B64), "a switch's own variable refines the trace list (stream=alt)");
    check(sw::is_alt(sw::B62), "command line spawn_gate=alt");
    check(sw::mode(sw::B65) == sw::Mode::Orig, "refused value left at default");
    check(sw::gimmick_traced("RING") && sw::gimmick_traced("dashpanel") && !sw::gimmick_traced("SPRING"), "gimmick filter");
    check(sw::tracing(sw::G_SCORE), "score channel");
    check(sw::env_name(sw::B63) == "SHADOW_SL_BUILD_MASK" && sw::env_name(sw::G_GIMMICK) == "SHADOW_GIMMICK_TRACE",
          "variable names");
    check(sw::summary().find("build_mask=off") != std::string::npos && sw::summary().find("init_settle=7") != std::string::npos,
          "summary lists the set switches");
    std::size_t n = 0;
    const sw::GimmickCreate* g = sw::gimmick_creates(n);
    check(n == 188 && g[0].create != 0u, "188 gimmick classes with a Create address");

    // SHADOW_SL_TRACE=all traces every traceable behaviour and nothing else changes.
    g_env = {{"SHADOW_SL_TRACE", "all"}};
    // The command-line list still holds the two assignments above; configure applies it again (documented).
    sw::configure(fake_getenv);
    int traced = 0;
    for (int i = 0; i < sw::kBehaviours; ++i) traced += sw::tracing(static_cast<sw::Id>(i)) ? 1 : 0;
    int traceable = 0;
    for (int i = 0; i < sw::kBehaviours; ++i) traceable += (d[i].accept & sw::kTrace) ? 1 : 0;
    check(traced == traceable - 2, "trace=all traces every traceable behaviour (two set by the command line)");

    // The registry dump has one row per switch.
    std::FILE* out = std::tmpfile();
    if (out != nullptr) {
        sw::dump(out);
        std::rewind(out);
        int lines = 0;
        for (int ch; (ch = std::fgetc(out)) != EOF;) lines += ch == '\n';
        check(lines == static_cast<int>(sw::count()) + 2, "dump: header + one line per switch");
        std::fclose(out);
    }

    sw::reset();
    check(all_default(), "reset");
    std::printf("stage_switches_tests: %zu switches (%d behaviours), %d failures\n", sw::count(), static_cast<int>(sw::kBehaviours),
                failures);
    return failures == 0 ? 0 : 1;
}
