// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <QDate>

#include <algorithm>

#include "period.h"

namespace bandsight::gui {

// The Choose dates window's rules, kept apart from its widgets so they can be
// tested directly. A selection is whole days, both ends inclusive, always
// inside [first_data, today].
enum class PickUnit { Day, Month, Year };
enum class QuickPick { ThisMonth, LastMonth, Last3Months, ThisYear, AllTime };

class RangePick {
public:
    RangePick(QDate first_data, QDate today);

    // The first stored day, learned after the window opened. The selection is
    // kept.
    void setFirstData(QDate d) { min_ = std::min(d, max_); }

    // First click: that day, calendar month or calendar year. Second click:
    // the range from the first to this one, in either direction. Third click
    // starts over. Clamped to the data; a unit with no data is ignored.
    void click(QDate d, PickUnit u);
    // Billing cycles for the month picks (so they match the quota bar);
    // 1 Jan to today for the year. Replaces the selection.
    void quick(QuickPick q, int cycle_day);
    // An existing selection, e.g. the range on screen when the window opens.
    void set(QDate first, QDate last);

    QDate first() const { return first_; }   // invalid when nothing is picked
    QDate last() const { return last_; }
    int days() const;
    bool enabled(QDate d, PickUnit u) const;   // the unit overlaps the data
    Period period() const;                     // Period::range over whole local days

private:
    QDate unitStart(QDate d, PickUnit u) const;
    QDate unitEnd(QDate d, PickUnit u) const;
    void apply(QDate a, QDate b);

    QDate min_, max_;
    QDate first_, last_;
    QDate anchor_lo_, anchor_hi_;   // the first click's unit, while waiting for the second
    bool waiting_ = false;
};

}  // namespace bandsight::gui
