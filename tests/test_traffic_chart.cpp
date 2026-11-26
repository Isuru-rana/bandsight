// SPDX-License-Identifier: GPL-3.0-or-later
// The Graph chart's scale is a speed on every window, including the ones whose
// points are minute or hour buckets.
// Runs on Qt's offscreen platform (set by ctest).
#include <QApplication>

#include "check.h"
#include "units.h"
#include "widgets/traffic_chart.h"

using namespace bandsight::gui;

namespace {

// Two points `res` seconds apart, each moving `bytes` down and nothing up.
QVector<SeriesPoint> two(qint64 res, quint64 bytes) {
    return {SeriesPoint{1000, bytes, 0}, SeriesPoint{1000 + res, bytes, 0}};
}

}  // namespace

int main(int argc, char** argv) {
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

    // Back to a rolling window: the axis ends at the newest point again.
    chart.setSeries(two(1, 5'000'000), Window::FiveMin);
    CHECK(chart.resolution() == 1);
    CHECK(chart.axisRange() == qMakePair(qint64(1001 - 300), qint64(1001)));
    CHECK(chart.timeFormat() == QLatin1String("HH:mm:ss"));
    chart.setSeries({}, Window::Day);
    CHECK(chart.axisRange() == qMakePair(qint64(0), qint64(0)));

    if (g_failures) std::fprintf(stderr, "%d check(s) failed\n", g_failures);
    else std::printf("test_traffic_chart: all checks passed\n");
    return g_failures ? 1 : 0;
}
