#pragma once

// Far World (docs/far-world/ARCHITECTURE.md): the modern far-visibility mode, `--far-world`. OFF (the default) is the
// original game bit for bit: none of the Far World hooks is installed and no Far World code touches guest state.
//
// This header is the one switch every Far World part reads. It is set once, before System::start, and never changes
// during a run. Header-only so that libraries which cannot link the runtime (the lifted renderer) can read it.

namespace gekko::far_world {

inline bool g_enabled = false;  // written once, before the game's first instruction

inline bool enabled() noexcept { return g_enabled; }

}  // namespace gekko::far_world
