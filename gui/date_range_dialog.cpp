// SPDX-License-Identifier: GPL-3.0-or-later
#include "date_range_dialog.h"

#include <QButtonGroup>
#include <QCalendarWidget>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QPushButton>
#include <QStackedWidget>
#include <QTextCharFormat>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>

#include "units.h"

namespace bandsight::gui {

DateRangeDialog::DateRangeDialog(QDate first_data, QDate today, int cycle_day,
                                 std::optional<Period> current, QWidget* parent)
    : QDialog(parent),
      pick_(first_data, today),
      cycle_day_(cycle_day),
      today_(today),
      first_data_(first_data),
      month_year_(today.year()),
      ask_(new QTimer(this)),
      calendar_(new QCalendarWidget(this)),
      views_(new QStackedWidget(this)),
      month_year_label_(new QLabel(this)),
      summary_(new QLabel(this)) {
    setWindowTitle(tr("Choose dates"));
    ask_->setSingleShot(true);
    connect(ask_, &QTimer::timeout, this, [this] {
        const Period p = pick_.period();
        emit totalNeeded(p.from, p.to, token_);
    });

    if (current && current->kind == Period::Kind::Range) {
        pick_.set(QDateTime::fromSecsSinceEpoch(current->from).date(),
                  QDateTime::fromSecsSinceEpoch(current->to).date().addDays(-1));
        month_year_ = pick_.last().year();
        touched_ = true;
    } else {
        pick_.quick(QuickPick::ThisMonth, cycle_day_);
    }

    // Quick picks.
    auto* quick = new QVBoxLayout;
    const std::pair<QString, QuickPick> picks[] = {
        {tr("This month"), QuickPick::ThisMonth},   {tr("Last month"), QuickPick::LastMonth},
        {tr("Last 3 months"), QuickPick::Last3Months}, {tr("This year"), QuickPick::ThisYear},
        {tr("All time"), QuickPick::AllTime}};
    for (const auto& [label, q] : picks) {
        auto* b = new QPushButton(label, this);
        b->setFlat(true);
        b->setAutoDefault(false);
        connect(b, &QPushButton::clicked, this, [this, q = q] {
            touched_ = true;
            pick_.quick(q, cycle_day_);
            if (const QDate at = pick_.last(); at.isValid()) {   // turn to what was picked
                month_year_ = at.year();
                calendar_->setSelectedDate(at);
                calendar_->setCurrentPage(at.year(), at.month());
            }
            changed();
        });
        quick->addWidget(b);
    }
    quick->addStretch();

    // View tabs.
    auto* tabs = new QHBoxLayout;
    auto* group = new QButtonGroup(this);
    const std::pair<QString, PickUnit> units[] = {
        {tr("Days"), PickUnit::Day}, {tr("Months"), PickUnit::Month}, {tr("Years"), PickUnit::Year}};
    for (const auto& [label, u] : units) {
        auto* t = new QToolButton(this);
        t->setText(label);
        t->setCheckable(true);
        group->addButton(t);
        connect(t, &QToolButton::clicked, this, [this, u = u] { setView(u); });
        view_tabs_.push_back(t);
        tabs->addWidget(t);
    }
    tabs->addStretch();

    // Days: Qt's calendar, bounded to the data so other days are greyed.
    calendar_->setMinimumDate(first_data);
    calendar_->setMaximumDate(today);
    calendar_->setVerticalHeaderFormat(QCalendarWidget::NoVerticalHeader);
    calendar_->setSelectedDate(pick_.last());
    connect(calendar_, &QCalendarWidget::clicked, this, &DateRangeDialog::pickDay);
    views_->addWidget(calendar_);

    // Months: a year of tiles, with the year stepped by arrows.
    auto* months = new QWidget(this);
    auto* mbox = new QVBoxLayout(months);
    auto* mhead = new QHBoxLayout;
    prev_year_ = new QToolButton(months);
    next_year_ = new QToolButton(months);
    prev_year_->setText(QStringLiteral("‹"));
    next_year_->setText(QStringLiteral("›"));
    connect(prev_year_, &QToolButton::clicked, this, [this] {
        if (month_year_ > first_data_.year()) { --month_year_; fillMonths(); }
    });
    connect(next_year_, &QToolButton::clicked, this, [this] {
        if (month_year_ < today_.year()) { ++month_year_; fillMonths(); }
    });
    mhead->addWidget(prev_year_);
    mhead->addStretch();
    mhead->addWidget(month_year_label_);
    mhead->addStretch();
    mhead->addWidget(next_year_);
    mbox->addLayout(mhead);
    auto* mgrid = new QGridLayout;
    const QLocale c = QLocale::c();
    for (int m = 1; m <= 12; ++m) {
        auto* t = new QToolButton(months);
        t->setText(c.monthName(m, QLocale::ShortFormat));
        t->setCheckable(true);
        t->setMinimumSize(56, 36);
        connect(t, &QToolButton::clicked, this, [this, m] { click(QDate(month_year_, m, 1), PickUnit::Month); });
        month_tiles_.push_back(t);
        mgrid->addWidget(t, (m - 1) / 4, (m - 1) % 4);
    }
    mbox->addLayout(mgrid);
    mbox->addStretch();
    views_->addWidget(months);

    // Years: one tile per year that holds data.
    auto* years = new QWidget(this);
    year_grid_ = new QGridLayout(years);
    buildYears();
    views_->addWidget(years);

    auto* right = new QVBoxLayout;
    right->addLayout(tabs);
    right->addWidget(views_, 1);

    auto* body = new QHBoxLayout;
    body->addLayout(quick);
    body->addLayout(right, 1);

    auto* buttons = new QDialogButtonBox(this);
    buttons->addButton(QDialogButtonBox::Cancel);
    show_ = buttons->addButton(tr("Show"), QDialogButtonBox::AcceptRole);
    show_->setDefault(true);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    auto* foot = new QHBoxLayout;
    foot->addWidget(summary_, 1);
    foot->addWidget(buttons);

    auto* box = new QVBoxLayout(this);
    box->addLayout(body, 1);
    box->addLayout(foot);

    setView(PickUnit::Day);
    changed();
}

void DateRangeDialog::setView(PickUnit u) {
    const int i = int(u);
    views_->setCurrentIndex(i);
    view_tabs_[i]->setChecked(true);
    if (u == PickUnit::Month) fillMonths();
}

void DateRangeDialog::pickDay(QDate d) { click(d, PickUnit::Day); }

void DateRangeDialog::click(QDate d, PickUnit u) {
    touched_ = true;
    pick_.click(d, u);
    changed();
}

void DateRangeDialog::buildYears() {
    qDeleteAll(year_tiles_);
    year_tiles_.clear();
    for (int y = first_data_.year(), i = 0; y <= today_.year(); ++y, ++i) {
        auto* t = new QToolButton(year_grid_->parentWidget());
        t->setText(QString::number(y));
        t->setCheckable(true);
        t->setMinimumSize(56, 36);
        connect(t, &QToolButton::clicked, this, [this, y] { click(QDate(y, 1, 1), PickUnit::Year); });
        year_tiles_.push_back(t);
        year_grid_->addWidget(t, i / 4, i % 4);
    }
    year_grid_->setRowStretch(int(year_tiles_.size()) / 4 + 1, 1);
}

void DateRangeDialog::setFirstData(QDate d) {
    d = std::min(d, today_);
    if (d == first_data_ && total_ok_) return;   // nothing learned, nothing to ask again
    first_data_ = d;
    pick_.setFirstData(d);
    if (!touched_) pick_.quick(QuickPick::ThisMonth, cycle_day_);
    calendar_->setMinimumDate(d);
    buildYears();
    changed();
}

void DateRangeDialog::fillMonths() {
    prev_year_->setEnabled(month_year_ > first_data_.year());
    next_year_->setEnabled(month_year_ < today_.year());
    month_year_label_->setText(QString::number(month_year_));
    for (int m = 1; m <= 12; ++m) {
        QToolButton* t = month_tiles_[m - 1];
        const QDate start(month_year_, m, 1);
        t->setEnabled(pick_.enabled(start, PickUnit::Month));
        t->setChecked(pick_.first().isValid() && start <= pick_.last() &&
                      QDate(month_year_, m, start.daysInMonth()) >= pick_.first());
    }
}

void DateRangeDialog::changed() {
    // The range on the calendar: every chosen day shaded, nothing else.
    calendar_->setDateTextFormat(QDate(), QTextCharFormat());
    // A translucent highlight under the normal text colour: readable on light
    // and dark themes alike (lighter() turned the band near-white on dark).
    QColor band = palette().color(QPalette::Highlight);
    band.setAlphaF(0.35);
    QTextCharFormat in;
    in.setBackground(band);
    in.setForeground(calendar_->palette().color(QPalette::Text));
    // Qt refuses days outside the bounds but draws them like any other. A page
    // shows six weeks, so that is as far as they can be seen.
    QTextCharFormat off;
    off.setForeground(calendar_->palette().color(QPalette::Disabled, QPalette::Text));
    for (int i = 1; i <= 42; ++i) {
        calendar_->setDateTextFormat(today_.addDays(i), off);
        calendar_->setDateTextFormat(first_data_.addDays(-i), off);
    }
    for (QDate d = pick_.first(); d.isValid() && d <= pick_.last(); d = d.addDays(1))
        calendar_->setDateTextFormat(d, in);
    fillMonths();
    for (QToolButton* t : year_tiles_) {
        const int y = t->text().toInt();
        t->setEnabled(pick_.enabled(QDate(y, 1, 1), PickUnit::Year));
        t->setChecked(pick_.first().isValid() && y >= pick_.first().year() && y <= pick_.last().year());
    }
    show_->setEnabled(pick_.first().isValid());

    total_.reset();
    total_ok_ = true;
    summary_->setText(summary());
    // One counter for every window: a total still queued for a closed window
    // must never match a token of the next one.
    static int next_token = 0;
    token_ = ++next_token;
    // Not at once: the opening request must wait for the connections made after
    // construction, and quick clicks replace each other.
    if (pick_.first().isValid())
        ask_->start(150);
    else
        ask_->stop();   // nothing picked, nothing to total
}

void DateRangeDialog::setTotal(int token, quint64 bytes, bool ok) {
    if (token != token_) return;   // for an older selection
    total_ = bytes;
    total_ok_ = ok;
    summary_->setText(summary());
}

QString DateRangeDialog::summary() const {
    if (!pick_.first().isValid()) return tr("Pick a day, a month or a year");
    const QString dot = QStringLiteral(" · ");
    const int n = pick_.days();
    const QString days = n == 1 ? tr("1 day") : tr("%1 days").arg(n);
    const QString total = !total_ ? QStringLiteral("…")
                          : total_ok_ ? format_volume(*total_)
                                      : tr("total unavailable");
    return period_label(pick_.period()) + dot + days + dot + total;
}

}  // namespace bandsight::gui
