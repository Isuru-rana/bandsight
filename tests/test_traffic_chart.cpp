// SPDX-License-Identifier: GPL-3.0-or-later
// The Graph chart's scale is a speed on every window, including the ones whose
// points are minute or hour buckets.
// Runs on Qt's offscreen platform (set by ctest).
#include <QApplication>
#include <QComboBox>

#include <cstdlib>
#include <ctime>

#include "check.h"
#include "period.h"
#include "period_combo.h"
#include "tabs/graph_tab.h"
#include "units.h"
#include "widgets/traffic_chart.h"

using namespace bandsight::gui;

namespace {

// Two points `res` seconds apart, each moving `bytes` down and nothing up.
QVector<SeriesPoint> two(qint64 res, quint64 bytes) {
    return {SeriesPoint{1000, bytes, 0}, SeriesPoint{1000 + res, bytes, 0}};
}

qint64 midnight(int y, int m, int d) {
    std::tm tm{};
    tm.tm_year = y - 1900;
    tm.tm_mon = m - 1;
    tm.tm_mday = d;
    tm.tm_isdst = -1;
    return qint64(std::mktime(&tm));
}

// The Graph tab with billing cycles in its dropdown: the source of truth for
// the period, and the gate on which replies may draw.
void graph_periods() {
    const qint64 first = midnight(2026, 7, 31) + 600;
    const qint64 now = midnight(2026, 11, 26) + 3600;
    const QVector<Period> list = fixed_periods(first, now, 1);
    GraphTab g;
    int changed = 0;
    QVector<Period> asked;
    QObject::connect(&g, &GraphTab::periodChanged, [&] { ++changed; });
    QObject::connect(&g, &GraphTab::seriesNeeded,
                     [&](const Period& p, const QSet<int>&, qint64) { asked.push_back(p); });

    // Shown before the cycles arrive, as at startup: the dropdown still widens
    // to fit them, or "October 2026" is cut to "October 202".
    g.show();
    QApplication::processEvents();
    g.setFixedPeriods(list);
    CHECK(changed == 0 && g.period() == Period::rolling(Window::FiveMin));   // the default stays
    QApplication::processEvents();   // the layout settles
    QComboBox knew_all;   // a dropdown filled before it was ever shown
    fill_period_combo(&knew_all, list);
    if (auto* combo = g.findChild<QComboBox*>())
        CHECK(combo->width() >= knew_all.sizeHint().width());

    g.selectPeriod(list[1]);
    CHECK(changed == 1 && g.period() == list[1]);
    CHECK(!asked.isEmpty() && asked.back() == list[1]);

    // October, hourly: the axis is the whole month.
    QVector<SeriesPoint> hourly;
    for (qint64 t = list[1].from; t < list[1].from + 48 * 3600; t += 3600) hourly.push_back({t, 3'600'000, 0});
    g.onSeries(list[1], hourly);
    CHECK(g.plottedPoints().size() == hourly.size());
    CHECK(g.chart()->axisRange() == qMakePair(list[1].from, list[1].to));
    CHECK(g.chart()->resolution() == 3600);

    // A late reply for October while this month is selected draws nothing.
    g.selectPeriod(list[0]);
    CHECK(changed == 2);
    const QVector<SeriesPoint> before = g.plottedPoints();
    g.onSeries(list[1], {SeriesPoint{list[1].from, 1, 1}, SeriesPoint{list[1].from + 3600, 1, 1}});
    CHECK(g.plottedPoints().size() == before.size());

    // The renewal day changes while October is selected: that entry is gone,
    // and the selection falls back to this month, once.
    g.selectPeriod(list[1]);
    changed = 0;
    g.setFixedPeriods(fixed_periods(first, now, 5));
    CHECK(g.period().current && g.period().kind == Period::Kind::Cycle);
    CHECK(changed == 1);
}

}  // namespace

int main(int argc, char** argv) {
    ::setenv("TZ", "UTC", 1);
    ::tzset();
    QApplication app(argc, argv);
    set_rate_unit(RateUnit::Bits);
    TrafficChart chart;

    // Per-second window: a point is already bytes per second.
    chart.setSeries(two(1, 5'000'000), Window::FiveMin);
    CHECK(chart.referenceValue() == 5'000'000);
    CHECK(chart.referenceLabel() == QLatin1String("40.0 Mb/s"));
    CHECK(chart.yMax() == 5'000'000 * 1.15);

    // Minute buckets: 600 MB in one minute is 10 MB/s on average, 80 Mb/s.
    chart.setSeries(two(60, 600'000'000), Window::Hour);
    CHECK(chart.referenceValue() == 10'000'000);
    CHECK(chart.referenceLabel() == QLatin1String("80.0 Mb/s"));
    CHECK(chart.yMax() == 10'000'000 * 1.15);

    // Hour buckets: 3.6 GB in one hour is 1 MB/s on average, 8 Mb/s.
    chart.setSeries(two(3600, 3'600'000'000ULL), Window::Week);
    CHECK(chart.referenceValue() == 1'000'000);
    CHECK(chart.referenceLabel() == QLatin1String("8.0 Mb/s"));

    // The rate unit preference applies to the long windows too.
    set_rate_unit(RateUnit::Bytes);
    chart.setSeries(two(60, 600'000'000), Window::Day);
    CHECK(chart.referenceLabel() == QLatin1String("10.0 MB/s"));
    set_rate_unit(RateUnit::Bits);

    // The chart keeps the raw bucket volumes: the Graph tab's totals card sums
    // them, and they must stay bytes moved, not speeds.
    CHECK(chart.points().front().rx == 600'000'000);

    // A fixed span (a billing cycle, all time): the axis is pinned to it, the
    // bucket length comes with the points, and long spans label months.
    chart.setSeriesSpan(two(3600, 3'600'000'000ULL), 3600, 1000, 1000 + 31 * 86400);
    CHECK(chart.resolution() == 3600);
    CHECK(chart.referenceLabel() == QLatin1String("8.0 Mb/s"));
    CHECK(chart.axisRange() == qMakePair(qint64(1000), qint64(1000 + 31 * 86400)));
    CHECK(chart.timeFormat() == QLatin1String("d MMM"));
    chart.setSeriesSpan(two(86400, 864'000'000'000ULL), 86400, 1000, 1000 + 500LL * 86400);
    CHECK(chart.referenceValue() == 10'000'000);
    CHECK(chart.timeFormat() == QLatin1String("MMM yyyy"));

    // The last bucket of a span that ends now is partial: 360 MB in the six
    // minutes of this hour so far is 1 MB/s, not 360 MB over a whole hour.
    chart.setSeriesSpan({SeriesPoint{1000, 360'000'000, 0}, SeriesPoint{4600, 360'000'000, 0}}, 3600,
                        1000, 1000 + 31 * 86400, 4600 + 360);
    CHECK(chart.referenceValue() == 1'000'000);

    // Back to a rolling window: the axis ends at the newest point again.
    chart.setSeries(two(1, 5'000'000), Window::FiveMin);
    CHECK(chart.resolution() == 1);
    CHECK(chart.axisRange() == qMakePair(qint64(1001 - 300), qint64(1001)));
    CHECK(chart.timeFormat() == QLatin1String("HH:mm:ss"));
    chart.setSeries({}, Window::Day);
    CHECK(chart.axisRange() == qMakePair(qint64(0), qint64(0)));

    graph_periods();

    if (g_failures) std::fprintf(stderr, "%d check(s) failed\n", g_failures);
    else std::printf("test_traffic_chart: all checks passed\n");
    return g_failures ? 1 : 0;
}
