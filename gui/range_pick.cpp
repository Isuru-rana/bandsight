// SPDX-License-Identifier: GPL-3.0-or-later
#include "range_pick.h"

#include <QDateTime>
#include <QTime>

#include <algorithm>

#include "core/cycle.h"

namespace bandsight::gui {

namespace {

qint64 local_midnight(QDate d) { return QDateTime(d, QTime(0, 0)).toSecsSinceEpoch(); }

QDate date_of(qint64 ts) { return QDateTime::fromSecsSinceEpoch(ts).date(); }

}  // namespace

RangePick::RangePick(QDate first_data, QDate today) : min_(first_data), max_(today) {}

QDate RangePick::unitStart(QDate d, PickUnit u) const {
    switch (u) {
        case PickUnit::Day: return d;
        case PickUnit::Month: return QDate(d.year(), d.month(), 1);
        case PickUnit::Year: return QDate(d.year(), 1, 1);
    }
    return d;
}

QDate RangePick::unitEnd(QDate d, PickUnit u) const {
    switch (u) {
        case PickUnit::Day: return d;
        case PickUnit::Month: return QDate(d.year(), d.month(), d.daysInMonth());
        case PickUnit::Year: return QDate(d.year(), 12, 31);
    }
    return d;
}

bool RangePick::enabled(QDate d, PickUnit u) const {
    return unitStart(d, u) <= max_ && unitEnd(d, u) >= min_;
}

void RangePick::apply(QDate a, QDate b) {
    if (std::max(a, b) < min_ || std::min(a, b) > max_) {   // no data in it: nothing
        first_ = last_ = QDate();
        return;
    }
    first_ = std::max(std::min(a, b), min_);
    last_ = std::min(std::max(a, b), max_);
}

void RangePick::click(QDate d, PickUnit u) {
    if (!enabled(d, u)) return;
    const QDate lo = unitStart(d, u), hi = unitEnd(d, u);
    if (waiting_) {
        apply(std::min(anchor_lo_, lo), std::max(anchor_hi_, hi));
        waiting_ = false;
        return;
    }
    anchor_lo_ = lo;
    anchor_hi_ = hi;
    apply(lo, hi);
    waiting_ = true;
}

void RangePick::quick(QuickPick q, int cycle_day) {
    waiting_ = false;
    const qint64 now = local_midnight(max_) + 12 * 3600;   // a moment inside today
    switch (q) {
        case QuickPick::ThisMonth:
        case QuickPick::LastMonth:
        case QuickPick::Last3Months: {
            core::Cycle c = core::cycle_for(now, cycle_day);
            const QDate end = q == QuickPick::ThisMonth ? max_ : date_of(c.end).addDays(-1);
            if (q == QuickPick::LastMonth) c = core::cycle_for(c.start - 1, cycle_day);
            if (q == QuickPick::Last3Months)
                for (int i = 0; i < 2; ++i) c = core::cycle_for(c.start - 1, cycle_day);
            apply(date_of(c.start), q == QuickPick::LastMonth ? date_of(c.end).addDays(-1) : end);
            break;
        }
        case QuickPick::ThisYear: apply(QDate(max_.year(), 1, 1), max_); break;
        case QuickPick::AllTime: apply(min_, max_); break;
    }
}

void RangePick::set(QDate first, QDate last) {
    waiting_ = false;
    apply(first, last);
}

int RangePick::days() const {
    return first_.isValid() ? int(first_.daysTo(last_)) + 1 : 0;
}

Period RangePick::period() const {
    return Period::range(local_midnight(first_), local_midnight(last_.addDays(1)));
}

}  // namespace bandsight::gui
