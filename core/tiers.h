// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>

namespace bandsight::core {

// The daemon's sample tables, by retention. Interface and application rows
// share one retention; host and type rows another (see tier_for).
enum class Table { Iface, App, Host, Type };

// The finest tier (seconds per bucket) whose retention still holds `from`.
// These edges mirror daemon/rollup.cpp enforce_retention and change with it:
//   iface/app: 1 s for an hour, 60 s for 30 days, 3600 s for 365 days,
//              86400 s forever;
//   host/type: 60 s for 2 days, 3600 s for 90 days, 86400 s forever (no
//              per-second tier).
// Each edge is less a margin of one bucket of the next tier, so a row about to
// be pruned is never what a period starts on.
int tier_for(Table t, std::int64_t from, std::int64_t now);

}  // namespace bandsight::core
