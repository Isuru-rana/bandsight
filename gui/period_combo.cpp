// SPDX-License-Identifier: GPL-3.0-or-later
#include "period_combo.h"

#include <QComboBox>
#include <QSignalBlocker>

namespace bandsight::gui {

bool fill_period_combo(QComboBox* box, const QVector<Period>& fixed) {
    const QString keep = box->currentData().toString();
    const QSignalBlocker block(box);
    // The cycles arrive after the window is first shown; sized on first show
    // only, the combo kept the rolling windows' width and cut "October 2026".
    box->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    box->clear();
    for (Window w : all_windows()) {
        const Period p = Period::rolling(w);
        box->addItem(period_label(p), period_key(p));
    }
    bool cycles = false;
    for (const Period& p : fixed) {
        if (p.kind != Period::Kind::Cycle) continue;
        if (!cycles) box->insertSeparator(box->count());
        cycles = true;
        box->addItem(period_label(p), period_key(p));
    }
    for (const Period& p : fixed) {
        if (p.kind != Period::Kind::AllTime) continue;
        box->insertSeparator(box->count());
        box->addItem(period_label(p), period_key(p));
    }
    if (keep.isEmpty()) return false;
    const int i = box->findData(keep);
    if (i >= 0) {
        box->setCurrentIndex(i);
        return false;
    }
    const int fallback = box->findData(QStringLiteral("cycle:this"));
    box->setCurrentIndex(fallback >= 0 ? fallback : 0);
    return true;
}

Period period_from_key(const QString& key, const QVector<Period>& fixed) {
    for (Window w : all_windows())
        if (period_key(Period::rolling(w)) == key) return Period::rolling(w);
    for (const Period& p : fixed)
        if (period_key(p) == key) return p;
    for (const Period& p : fixed)
        if (p.current) return p;
    return Period::rolling(Window::FiveMin);
}

}  // namespace bandsight::gui
