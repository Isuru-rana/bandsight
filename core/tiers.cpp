// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/tiers.h"

namespace bandsight::core {

int tier_for(Table t, std::int64_t from, std::int64_t now) {
    constexpr std::int64_t kDay = 86400;
    if (t == Table::Iface || t == Table::App) {
        if (from >= now - 3600 + 60) return 1;
        if (from >= now - 30 * kDay + 3600) return 60;
        if (from >= now - 365 * kDay + kDay) return 3600;
        return 86400;
    }
    if (from >= now - 2 * kDay + 3600) return 60;
    if (from >= now - 90 * kDay + kDay) return 3600;
    return 86400;
}

}  // namespace bandsight::core
