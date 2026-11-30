// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <QString>
#include <QVector>

#include <optional>

#include "period.h"

class QComboBox;

namespace bandsight::gui {

// The item data of the "Choose dates…" entry, which is not a period.
inline const char* kChooseKey = "choose";

// Fills a period dropdown, the same on the Graph and Usage tabs: the nine
// rolling windows, a separator, the entries of `fixed` (this month, all
// time), a separator, the chosen range if there is one, then "Choose dates…".
// Item data is period_key(). Signals are blocked while it runs. The selected
// key is kept; when it is gone "This month" is selected and the call returns
// true. An empty combo selects nothing: the caller picks the first entry.
bool fill_period_combo(QComboBox* box, const QVector<Period>& fixed,
                       const std::optional<Period>& custom = std::nullopt);

// The period an item's key stands for. A key no entry has any more reads as
// this month, or as 5 minutes when there is no period list yet.
Period period_from_key(const QString& key, const QVector<Period>& fixed,
                       const std::optional<Period>& custom = std::nullopt);

}  // namespace bandsight::gui
