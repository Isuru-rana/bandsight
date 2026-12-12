// SPDX-License-Identifier: GPL-3.0-or-later
#include "period.h"

#include <QCoreApplication>
#include <QDateTime>

#include <algorithm>

#include "core/cycle.h"
#include "core/tiers.h"
#include "time_buckets.h"

namespace bandsight::gui {

Period Period::rolling(Window w) {
    Period p;
    p.window = w;
    return p;
}

Period Period::range(qint64 from, qint64 to) {
    Period p;
    p.kind = Kind::Range;
    p.from = from;
    p.to = to;
    return p;
}

QString period_key(const Period& p) {
    switch (p.kind) {
        case Period::Kind::Rolling: return QStringLiteral("w:%1").arg(int(p.window));
        case Period::Kind::Cycle:
            return p.current ? QStringLiteral("cycle:this") : QStringLiteral("cycle:%1").arg(p.from);
        case Period::Kind::AllTime: return QStringLiteral("all");
        case Period::Kind::Range: return QStringLiteral("range:%1:%2").arg(p.from).arg(p.to);
    }
    return QString();
}

QString period_label(const Period& p) {
    switch (p.kind) {
        case Period::Kind::Rolling: return window_label(p.window);
        case Period::Kind::AllTime: return QCoreApplication::translate("Period", "All time");
        case Period::Kind::Cycle:
        case Period::Kind::Range: break;
    }
    if (p.current) return QCoreApplication::translate("Period", "This month");
    // QDate::toString with a format is English in Qt 6, whatever the locale.
    const QDate first = QDateTime::fromSecsSinceEpoch(p.from).date();
    const QDate last = QDateTime::fromSecsSinceEpoch(p.to).date().addDays(-1);
    if (p.kind == Period::Kind::Cycle && first.day() == 1)
        return first.toString(QStringLiteral("MMMM yyyy"));
    if (first == last) return first.toString(QStringLiteral("d MMM yyyy"));
    const QString dash = QStringLiteral(" – ");
    if (first.year() == last.year())
        return first.toString(QStringLiteral("d MMM")) + dash + last.toString(QStringLiteral("d MMM yyyy"));
    return first.toString(QStringLiteral("d MMM yyyy")) + dash + last.toString(QStringLiteral("d MMM yyyy"));
}

bool is_live(const Period& p) { return p.kind == Period::Kind::Rolling && is_live(p.window); }

bool is_fixed(const Period& p) { return p.kind != Period::Kind::Rolling; }

bool is_static(const Period& p, qint64 now) {
    switch (p.kind) {
        case Period::Kind::Rolling: return false;
        case Period::Kind::AllTime: return true;
        case Period::Kind::Cycle: return !p.current;
        // The last minutes before midnight are rolled up a minute or two after
        // it; a range read once before that would miss them for good.
        case Period::Kind::Range: return p.to + 600 <= now;
    }
    return false;
}

QVector<Period> fixed_periods(qint64 first_ts, qint64 now, int cycle_day) {
    QVector<Period> out;
    const core::Cycle c = core::cycle_for(now, cycle_day);
    Period p;
    p.kind = Period::Kind::Cycle;
    p.from = c.start;
    p.to = c.end;
    p.current = true;
    out.push_back(p);

    Period all;
    all.kind = Period::Kind::AllTime;
    all.from = first_ts > 0 ? bandsight::bucket_start(first_ts, 86400) : c.start;
    out.push_back(all);
    return out;
}

int period_graph_res(const Period& p, qint64 now) {
    switch (p.kind) {
        case Period::Kind::Rolling: return window_spec(p.window).res;
        case Period::Kind::AllTime: return 86400;
        case Period::Kind::Range:
            if (p.to - p.from > 62LL * 86400) return 86400;
            break;
        case Period::Kind::Cycle: break;
    }
    return core::tier_for(core::Table::Iface, p.from, now) <= 3600 ? 3600 : 86400;
}

std::pair<qint64, qint64> period_span(const Period& p, qint64 now) {
    switch (p.kind) {
        case Period::Kind::Rolling: return {now - window_spec(p.window).range_s, now};
        case Period::Kind::AllTime: return {p.from, now};
        case Period::Kind::Range: return {p.from, std::min(p.to - 1, now)};
        case Period::Kind::Cycle: break;
    }
    return {p.from, p.current ? now : p.to - 1};
}

std::pair<qint64, qint64> selection_span(const Period& p, qint64 sel_from, qint64 sel_to,
                                         qint64 now) {
    const qint64 end = bandsight::bucket_next(sel_to, period_graph_res(p, now)) - 1;
    return {sel_from, std::min(end, period_span(p, now).second)};
}

}  // namespace bandsight::gui
