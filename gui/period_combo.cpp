// SPDX-License-Identifier: GPL-3.0-or-later
#include "period_combo.h"

#include <QComboBox>
#include <QCoreApplication>
#include <QSignalBlocker>

namespace bandsight::gui {

bool fill_period_combo(QComboBox* box, const QVector<Period>& fixed,
                       const std::optional<Period>& custom) {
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
    if (!fixed.isEmpty()) box->insertSeparator(box->count());
    for (const Period& p : fixed) box->addItem(period_label(p), period_key(p));
    box->insertSeparator(box->count());
    if (custom) box->addItem(period_label(*custom), period_key(*custom));
    box->addItem(QCoreApplication::translate("Period", "Choose dates\u2026"),
                 QString::fromLatin1(kChooseKey));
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

Period period_from_key(const QString& key, const QVector<Period>& fixed,
                       const std::optional<Period>& custom) {
    if (custom && period_key(*custom) == key) return *custom;
    for (Window w : all_windows())
        if (period_key(Period::rolling(w)) == key) return Period::rolling(w);
    for (const Period& p : fixed)
        if (period_key(p) == key) return p;
    for (const Period& p : fixed)
        if (p.current) return p;
    return Period::rolling(Window::FiveMin);
}

}  // namespace bandsight::gui
