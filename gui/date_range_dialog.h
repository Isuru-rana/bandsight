// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <QDate>
#include <QDialog>
#include <QVector>

#include <optional>

#include "period.h"
#include "range_pick.h"

class QCalendarWidget;
class QGridLayout;
class QLabel;
class QPushButton;
class QStackedWidget;
class QTimer;
class QToolButton;

namespace bandsight::gui {

// "Choose dates…": quick picks on the left, a calendar with Days, Months and
// Years views, and under it the span, its length and its combined total. The
// rules are RangePick's; this class only shows them and asks for the total.
class DateRangeDialog : public QDialog {
    Q_OBJECT
public:
    // first_data and today bound every view. current: the range on screen,
    // reopened as the selection; otherwise this month.
    DateRangeDialog(QDate first_data, QDate today, int cycle_day,
                    std::optional<Period> current, QWidget* parent);

    Period period() const { return pick_.period(); }
    QString summary() const;

    // What a click in each view does; public so tests drive it like a person.
    void pickDay(QDate d);
    void setView(PickUnit u);

public slots:
    // The total for the request carrying `token`. An answer for an older
    // selection is ignored.
    void setTotal(int token, quint64 bytes, bool ok);
    // The first stored day, when it is learned after the window opened. Widens
    // every view; a selection the user made is kept.
    void setFirstData(QDate d);

signals:
    // [from, to) whole local days; emitted on every selection change, and once
    // when the window opens.
    void totalNeeded(qint64 from, qint64 to, int token);

private:
    void changed();                 // repaint everything from pick_, ask for the total
    void fillMonths();
    void buildYears();
    void click(QDate d, PickUnit u);

    RangePick pick_;
    int cycle_day_;
    QDate today_;
    QDate first_data_;
    int month_year_;                // the year the Months view shows
    int token_ = 0;                 // from one counter for every window: see changed()
    bool touched_ = false;          // the user picked something, or it opened on a range
    // Quick clicks ask for one total, not a queue of long reads.
    QTimer* ask_;
    std::optional<quint64> total_;
    bool total_ok_ = true;

    QCalendarWidget* calendar_;
    QStackedWidget* views_;
    QVector<QToolButton*> view_tabs_;
    QVector<QToolButton*> month_tiles_;
    QVector<QToolButton*> year_tiles_;
    QGridLayout* year_grid_;
    QToolButton* prev_year_;
    QToolButton* next_year_;
    QLabel* month_year_label_;
    QLabel* summary_;
    QPushButton* show_;
};

}  // namespace bandsight::gui
