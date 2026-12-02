// Stage-loading debug switches: the entry hooks of the "hook" switches (stageload/stage_switches.h,
// docs/STAGE_LOADING_SWITCHES.md). install() puts a hook only on the entries of switches that are not at their
// default, each chained in front of whatever owner or hook is already there: with every switch at its default it
// installs nothing.
#pragma once

#include "gekko/types.h"

namespace gekko {
class Cpu;
}

namespace gekko::stage_switches {

// Reads the environment and the --sl assignments (stageload::sw::configure), prints the effective settings line and,
// when asked, the registry. Call once before the owners are installed.
void configure();
// Installs the hooks of the switches that are set. Call after every other entry hook is installed.
u32 install(Cpu& cpu);

}  // namespace gekko::stage_switches
