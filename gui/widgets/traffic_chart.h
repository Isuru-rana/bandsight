// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <QPair>
#include <QVector>
#include <QWidget>

#include "frame_types.h"

namespace bandsight::gui {

// The Graph tab's chart: download and upload as smooth, overlapping areas rising
// from a common floor, over alternating time bands, with one reference line.
//
// Custom-painted rather than QtCharts. QtCharts can neither draw the time bands
// nor overlap two areas cleanly, and its spline overshoots (see smooth.h).
//
// Overlap means one series can stand in front of the other. Both fills are
// opaque - translucent blending was tried and rejected by the palette validator,
// see traffic_chart.cpp - with upload in front. Each curve is also drawn as a
// line with a 2px surface halo, and download's line goes on last, so neither
// series can disappear behind the other whichever is larger.
class TrafficChart : public QWidget {
    Q_OBJECT
public:
    explicit TrafficChart(QWidget* parent = nullptr);

    // Points are bytes per bucket, and `window` gives the bucket's length: one
    // second up to 30 minutes, a minute up to a day, an hour beyond. The chart
    // draws each point divided by its bucket length, so every window's scale is
    // a speed - on minute and hour buckets, the average over that bucket. Bursts
    // shorter than a bucket are flattened; the daemon keeps no per-bucket peak.
    void setSeries(const QVector<SeriesPoint>& points, Window window);

    // A fixed span - a billing cycle, all time - rather than a window that
    // scrolls: the axis is pinned to [t0, t1] and points are bytes per
    // `res`-second bucket. data_end (when non-zero) is where the data stops:
    // a last bucket it cuts short (the current hour, today) is averaged over
    // its elapsed seconds, not over a whole bucket. setSeries() returns the
    // chart to a rolling window.
    void setSeriesSpan(const QVector<SeriesPoint>& points, int res, qint64 t0, qint64 t1,
                       qint64 data_end = 0);

    // Seconds per point: the window's resolution, or the span's.
    int resolution() const;
    // The time axis: a window's length ending at the newest point ((0, 0) with
    // no points), or the span as given.
    QPair<qint64, qint64> axisRange() const;
    // The time labels' format, by the axis length: seconds up to 30 minutes,
    // minutes up to a day, days up to 400 days, then months.
    QString timeFormat() const;

    // What is being drawn, before smoothing. For tests: painting is checked
    // separately, by pixel.
    const QVector<SeriesPoint>& points() const { return points_; }
    Window window() const { return window_; }

    // The reference line's value, in bytes per second, and its label, so a test
    // can check the scale says something true about the data.
    quint64 referenceValue() const;
    QString referenceLabel() const;

    // Where the data is drawn, and the speed at the top edge of it. Public so a
    // pixel test can locate a value on screen from the same arithmetic the paint
    // uses, instead of hardcoding margins that drift.
    QRectF plotRect() const;
    double yMax() const;

    QSize sizeHint() const override { return {640, 320}; }
    QSize minimumSizeHint() const override { return {240, 140}; }

protected:
    void paintEvent(QPaintEvent*) override;

private:
    double perSecond(quint64 bytes, qint64 ts) const;   // a point's bytes as its bucket's average speed
    double peakRate() const;                 // the largest point, as a speed

    QVector<SeriesPoint> points_;
    Window window_ = Window::FiveMin;
    bool span_ = false;   // setSeriesSpan: the fields below hold the axis
    int span_res_ = 1;
    qint64 span_t0_ = 0;
    qint64 span_t1_ = 0;
    qint64 span_data_end_ = 0;
};

// A "nice" value at or below `v` - 1, 2 or 5 times a power of ten - for the
// reference line, so the label reads as a round number rather than as 387.21 KB.
quint64 nice_floor(quint64 v);

}  // namespace bandsight::gui
