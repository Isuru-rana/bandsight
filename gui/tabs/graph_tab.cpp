// SPDX-License-Identifier: GPL-3.0-or-later
#include "tabs/graph_tab.h"

#include <QComboBox>
#include <QDateTime>
#include <QHBoxLayout>
#include <QSignalBlocker>
#include <QVBoxLayout>

#include "period_combo.h"
#include "widgets/totals_card.h"
#include "widgets/traffic_chart.h"

namespace bandsight::gui {

GraphTab::GraphTab(QWidget* parent)
    : QWidget(parent),
      combo_(new QComboBox(this)),
      chart_(new TrafficChart(this)),
      totals_(new TotalsCard(this)) {
    fill_period_combo(combo_, fixed_);
    // Five minutes is the window a monitor is normally watched on.
    combo_->setCurrentIndex(combo_->findData(period_key(Period::rolling(Window::FiveMin))));

    auto* top = new QHBoxLayout;
    top->addStretch();
    top->addWidget(combo_);   // top right, as on the Usage screen

    auto* box = new QVBoxLayout(this);
    box->addLayout(top);
    box->addWidget(chart_, 1);
    box->addWidget(totals_);

    last_period_ = period();
    needs_seed_ = is_live(last_period_);
    connect(combo_, &QComboBox::currentIndexChanged, this, &GraphTab::onComboChanged);
    connect(combo_, &QComboBox::activated, this, [this](int i) {
        if (combo_->itemData(i).toString() == QLatin1String(kChooseKey)) emit chooseDatesRequested();
    });
    refresh();
}

Period GraphTab::period() const {
    return period_from_key(combo_->currentData().toString(), fixed_, custom_);
}

void GraphTab::onComboChanged() {
    if (combo_->currentData().toString() == QLatin1String(kChooseKey)) {
        // Not a period: put the selection back. Only a pick from the popup
        // (activated) opens the window; the wheel or an arrow key does not.
        const QSignalBlocker block(combo_);
        combo_->setCurrentIndex(combo_->findData(period_key(last_period_)));
        return;
    }
    refresh();
}

void GraphTab::setCustomPeriod(const Period& p) {
    custom_ = p;
    fill_period_combo(combo_, fixed_, custom_);
    {
        const QSignalBlocker block(combo_);
        combo_->setCurrentIndex(combo_->findData(period_key(p)));
    }
    refresh();
}

void GraphTab::selectPeriod(const Period& p) {
    const int i = combo_->findData(period_key(p));
    if (i >= 0) combo_->setCurrentIndex(i);   // no-op if already there: no loop
}

void GraphTab::setFixedPeriods(const QVector<Period>& fixed) {
    fixed_ = fixed;
    fill_period_combo(combo_, fixed_, custom_);
    // A fallback, or this month moving on at a rollover: either way the
    // period on screen is no longer the one the numbers were asked for.
    if (period() != last_period_) refresh();
}

const QVector<SeriesPoint>& GraphTab::plottedPoints() const { return chart_->points(); }

void GraphTab::onSample(const SampleFrame& f) {
    ring_.append(f, visible_);
    // The rate is this frame, on every window: a frame is one second, so its
    // bytes are bytes per second. Summed over the same interfaces as the chart.
    quint64 rx = 0, tx = 0;
    for (const SampleIface& i : f.ifaces)
        if (visible_.contains(i.id)) { rx += i.rx; tx += i.tx; }
    totals_->setRates(rx, tx);
    const Period p = period();
    if (is_live(p)) redraw(ring_.tail(window_spec(p.window).range_s));
}

void GraphTab::onSeries(Period p, QVector<SeriesPoint> points) {
    // A reply for a period the user has already switched away from would
    // redraw the chart with the wrong range under the wrong label.
    if (p != period()) return;
    if (is_live(p)) {
        // A live window's reply is its seed, not its contents: it fills in the
        // seconds before the GUI was listening and the ring carries on from there.
        ring_.seed(points);
        needs_seed_ = false;
        redraw(ring_.tail(window_spec(p.window).range_s));
        return;
    }
    redraw(points);
}

void GraphTab::onVisibleChanged(QSet<int> visible) {
    visible_ = std::move(visible);
    refresh();
}

void GraphTab::onDisconnected() {
    ring_.clear();
    // A dead daemon is moving nothing we know of; a frozen last rate would lie.
    totals_->setRates(0, 0);
    // Not re-seeded on reconnect: history would backfill the outage with the
    // zero-filled grid, drawing a dead daemon as an idle network.
    if (is_live(period())) redraw({});
}

void GraphTab::setHostPairs(const QVector<AppHostTotal>& pairs, bool collected) {
    totals_->setHostPairs(pairs, collected);
}

void GraphTab::refresh() {
    const Period p = period();
    if (p != last_period_) {
        last_period_ = p;
        // Entering a live window asks for its seed once.
        needs_seed_ = is_live(p);
        emit periodChanged(p);
    }
    if (is_live(p)) {
        redraw(ring_.tail(window_spec(p.window).range_s));
        if (needs_seed_) emit seriesNeeded(p, visible_, QDateTime::currentSecsSinceEpoch());
    } else {
        emit seriesNeeded(p, visible_, QDateTime::currentSecsSinceEpoch());
    }
}

void GraphTab::redraw(const QVector<SeriesPoint>& pts) {
    // Every path into the chart - live ring, history reply, clear on disconnect -
    // goes through here, so the chart and the Usage timeline cannot disagree.
    const Period p = period();
    if (is_fixed(p)) {
        // A cycle's or chosen range's axis is the whole span, any future part included, so a
        // month reads left to right the same way every day of it; all time ends
        // now.
        const qint64 now = QDateTime::currentSecsSinceEpoch();
        chart_->setSeriesSpan(pts, period_graph_res(p, now), p.from,
                              p.kind == Period::Kind::AllTime ? now : p.to, now);
    } else {
        chart_->setSeries(pts, p.window);
    }
    // The card's totals are the plotted points summed - not a separate query -
    // so the numbers under the curve are exactly the area of the curve.
    quint64 rx = 0, tx = 0;
    for (const SeriesPoint& p : pts) { rx += p.rx; tx += p.tx; }
    totals_->setTotals(rx, tx);
    emit plotted(pts);
}

}  // namespace bandsight::gui
