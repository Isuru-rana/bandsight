// SPDX-License-Identifier: GPL-3.0-or-later
// The Choose dates window: what it shows, what it asks the history worker
// for, and that a late answer for an older selection is ignored.
// Runs on Qt's offscreen platform (set by ctest).
#include <QApplication>
#include <QCalendarWidget>
#include <QToolButton>

#include <cstdlib>
#include <ctime>

#include "check.h"
#include "date_range_dialog.h"
#include "units.h"

using namespace bandsight::gui;

namespace {

qint64 midnight(int y, int m, int d) {
    std::tm tm{};
    tm.tm_year = y - 1900;
    tm.tm_mon = m - 1;
    tm.tm_mday = d;
    tm.tm_isdst = -1;
    return qint64(std::mktime(&tm));
}

QToolButton* tile(DateRangeDialog& d, const QString& text) {
    for (QToolButton* b : d.findChildren<QToolButton*>())
        if (b->text() == text) return b;
    return nullptr;
}

}  // namespace

int main(int argc, char** argv) {
    ::setenv("TZ", "UTC", 1);
    ::tzset();
    QApplication app(argc, argv);
    const QString dash = QString::fromUtf8(" – "), dot = QString::fromUtf8(" · ");

    DateRangeDialog d(QDate(2026, 7, 31), QDate(2026, 11, 26), 1, std::nullopt, nullptr);
    QVector<std::tuple<qint64, qint64, int>> asked;
    QObject::connect(&d, &DateRangeDialog::totalNeeded,
                     [&](qint64 f, qint64 t, int tok) { asked.push_back({f, t, tok}); });

    // Opens on this month, total still loading.
    CHECK(d.summary() == QStringLiteral("1 Nov") + dash + QStringLiteral("26 Nov 2026") + dot +
                             QStringLiteral("26 days") + dot + QString::fromUtf8("…"));

    d.pickDay(QDate(2026, 10, 5));
    d.pickDay(QDate(2026, 11, 18));
    CHECK(asked.size() == 2);
    const int token = asked.isEmpty() ? -1 : std::get<2>(asked.back());
    if (!asked.isEmpty()) {
        CHECK(std::get<0>(asked.back()) == midnight(2026, 10, 5));
        CHECK(std::get<1>(asked.back()) == midnight(2026, 11, 19));
    }
    d.setTotal(token - 1, 1, true);   // an answer for an older selection
    CHECK(d.summary().endsWith(QString::fromUtf8("…")));
    d.setTotal(token, 312'400'000'000ULL, true);
    CHECK(d.summary() == QStringLiteral("5 Oct") + dash + QStringLiteral("18 Nov 2026") + dot +
                             QStringLiteral("45 days") + dot + format_volume(312'400'000'000ULL));
    CHECK(d.period() == Period::range(midnight(2026, 10, 5), midnight(2026, 11, 19)));

    // Days outside the data cannot be picked.
    auto* cal = d.findChild<QCalendarWidget*>();
    CHECK(cal && cal->minimumDate() == QDate(2026, 7, 31) && cal->maximumDate() == QDate(2026, 11, 26));

    // Months view: months with no data are disabled.
    d.setView(PickUnit::Month);
    CHECK(tile(d, QStringLiteral("Jun")) && !tile(d, QStringLiteral("Jun"))->isEnabled());
    CHECK(tile(d, QStringLiteral("Jul")) && tile(d, QStringLiteral("Jul"))->isEnabled());

    // Cancel leaves no result.
    d.reject();
    CHECK(d.result() == QDialog::Rejected);

    // Reopened on a chosen range, it shows that range.
    DateRangeDialog again(QDate(2026, 7, 31), QDate(2026, 11, 26), 1,
                          Period::range(midnight(2026, 9, 1), midnight(2026, 10, 1)), nullptr);
    CHECK(again.period() == Period::range(midnight(2026, 9, 1), midnight(2026, 10, 1)));

    if (g_failures) std::fprintf(stderr, "%d check(s) failed\n", g_failures);
    else std::printf("test_date_range_dialog: all checks passed\n");
    return g_failures ? 1 : 0;
}
