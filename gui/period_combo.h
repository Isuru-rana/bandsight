// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <QComboBox>
#include <QString>
#include <QVector>

#include <optional>

#include "period.h"

namespace bandsight::gui {

// A dropdown that knows whether its selection moved because the wheel or a key
// stepped the closed box, or because an entry was picked from the list. Only
// the second may open "Choose dates…". Qt's activated() cannot tell: it fires
// for both, and after a pick it names whatever is selected by then.
class PeriodCombo : public QComboBox {
public:
    using QComboBox::QComboBox;
    bool stepping() const { return stepping_; }   // valid inside currentIndexChanged

protected:
    void wheelEvent(QWheelEvent* e) override { Step s(this); QComboBox::wheelEvent(e); }
    void keyPressEvent(QKeyEvent* e) override { Step s(this); QComboBox::keyPressEvent(e); }

private:
    struct Step {
        explicit Step(PeriodCombo* c) : c(c) { c->stepping_ = true; }
        ~Step() { c->stepping_ = false; }
        PeriodCombo* c;
    };
    bool stepping_ = false;
};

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
