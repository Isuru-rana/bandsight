// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <QString>
#include <QVector>

#include "period.h"

class QComboBox;

namespace bandsight::gui {

// Fills a period dropdown, the same on the Graph and Usage tabs: the nine
// rolling windows, a separator, each billing cycle in `fixed` (newest first), a
// separator, all time. Item data is period_key(). Signals are blocked while it
// runs. The selected key is kept; when it is gone (a past cycle after the
// renewal day changed) "This month" is selected and the call returns true. An
// empty combo selects nothing: the caller picks the first entry.
bool fill_period_combo(QComboBox* box, const QVector<Period>& fixed);

// The period an item's key stands for. A key no entry has any more reads as
// this month, or as 5 minutes when there is no period list yet.
Period period_from_key(const QString& key, const QVector<Period>& fixed);

}  // namespace bandsight::gui
