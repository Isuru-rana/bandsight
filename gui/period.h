// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <QMetaType>
#include <QString>
#include <QVector>

#include <utility>

#include "frame_types.h"

namespace bandsight::gui {

// What the Graph and Usage tabs show: a rolling window (the last N minutes,
// hours or days), a billing cycle, or everything since the first sample. A
// "month" is a billing cycle (core::cycle_for), so on any renewal day other
// than the 1st it spans two calendar months.
struct Period {
    enum class Kind { Rolling, Cycle, AllTime, Range };
    Kind kind = Kind::Rolling;
    Window window = Window::FiveMin;   // Rolling only
    qint64 from = 0;                   // Cycle, AllTime, Range: local midnight, inclusive
    qint64 to = 0;                     // Cycle, Range: local midnight, exclusive; otherwise 0
    bool current = false;              // the Cycle holding now ("This month")

    static Period rolling(Window w);
    // Whole local days chosen in the Choose dates window: [from, to).
    static Period range(qint64 from, qint64 to);
    bool operator==(const Period&) const = default;
};

// The combo's item data: "w:<int(window)>", "cycle:this", "cycle:<from>", "all",
// "range:<from>:<to>".
// The current cycle keeps one key across a month rollover, so its selection
// survives it.
QString period_key(const Period& p);

// window_label, "This month", "October 2026" (a cycle renewing on the 1st),
// "5 Oct – 4 Nov 2026" (any other day), "All time".
QString period_label(const Period& p);

bool is_live(const Period& p);    // a rolling window the live ring serves
bool is_fixed(const Period& p);   // a cycle, all time or a chosen range
// Nothing new can arrive in it: a past cycle, a range that ended, and all time
// (static until reselected, by the spec). Its reads are issued once.
bool is_static(const Period& p, qint64 now);

// The current cycle, then all time from first_ts's day. first_ts == 0 means no
// data: all time then starts with the current cycle. Earlier spans are chosen
// in the Choose dates window, not listed.
QVector<Period> fixed_periods(qint64 first_ts, qint64 now, int cycle_day);

// Seconds per graph point: hourly while the hourly tier still holds the
// period's start (about 720 points a month) and, for a chosen range, while it
// is at most 62 days long; else daily.
int period_graph_res(const Period& p, qint64 now);

// [from, to] inclusive, as the range reads take it: to now for the current
// cycle and all time, to the cycle's last second for a past one.
std::pair<qint64, qint64> period_span(const Period& p, qint64 now);

// A timeline selection inside a fixed period, as the stitched reads take it.
// The timeline names its last bucket by that bucket's start, and the stitched
// reads go finer than the chart, so the span runs to the end of that bucket -
// never past the period's own end.
std::pair<qint64, qint64> selection_span(const Period& p, qint64 sel_from, qint64 sel_to,
                                         qint64 now);

}  // namespace bandsight::gui

Q_DECLARE_METATYPE(bandsight::gui::Period)
