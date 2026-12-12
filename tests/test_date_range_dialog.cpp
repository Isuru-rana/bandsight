// SPDX-License-Identifier: GPL-3.0-or-later
// The Choose dates window: what it shows, what it asks the history worker
// for, and that a late answer for an older selection is ignored.
// Runs on Qt's offscreen platform (set by ctest).
#include <QApplication>
#include <QCalendarWidget>
#include <QEventLoop>
#include <QPushButton>
#include <QTimer>
#include <QTextCharFormat>
#include <QToolButton>

#include <cstdlib>
#include <ctime>

#include "check.h"
#include "colour_checks.h"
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

void wait(int ms) {
    QEventLoop loop;
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    loop.exec();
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
    // Clicks in quick succession ask for one total, the last selection's.
    CHECK(asked.isEmpty());
    wait(400);
    CHECK(asked.size() == 1);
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

    // ... and look it: Qt leaves them in the normal text colour.
    if (cal) {
        const QColor grey = cal->palette().color(QPalette::Disabled, QPalette::Text);
        CHECK(cal->dateTextFormat(QDate(2026, 11, 27)).foreground().color() == grey);
        CHECK(cal->dateTextFormat(QDate(2026, 7, 30)).foreground().color() == grey);
        CHECK(cal->dateTextFormat(QDate(2026, 11, 25)).foreground().color() != grey);
    }
    // A quick pick turns the calendar to what it picked.
    for (QPushButton* b : d.findChildren<QPushButton*>())
        if (b->text() == QLatin1String("Last month")) b->click();
    CHECK(cal && cal->monthShown() == 10 && cal->yearShown() == 2026);

    // Months view: months with no data are disabled.
    d.setView(PickUnit::Month);
    CHECK(tile(d, QStringLiteral("Jun")) && !tile(d, QStringLiteral("Jun"))->isEnabled());
    CHECK(tile(d, QStringLiteral("Jul")) && tile(d, QStringLiteral("Jul"))->isEnabled());

    // A second window never reuses the first one's tokens, so a late total
    // for the closed window cannot land in the new one.
    {
        DateRangeDialog other(QDate(2026, 7, 31), QDate(2026, 11, 26), 1, std::nullopt, nullptr);
        int other_token = -1;
        QObject::connect(&other, &DateRangeDialog::totalNeeded,
                         [&](qint64, qint64, int tok) { other_token = tok; });
        other.pickDay(QDate(2026, 11, 2));
        wait(400);
        CHECK(other_token > token);
        other.setTotal(token, 1, true);   // the first window's last request
        CHECK(other.summary().endsWith(QString::fromUtf8("\u2026")));
    }

    // The year arrows are off where there is no other year to go to.
    {
        auto* prev = tile(d, QString::fromUtf8("\u2039"));
        auto* next = tile(d, QString::fromUtf8("\u203a"));
        CHECK(prev && next && !prev->isEnabled() && !next->isEnabled());   // 2026 only
        DateRangeDialog two(QDate(2025, 3, 1), QDate(2026, 11, 26), 1, std::nullopt, nullptr);
        two.setView(PickUnit::Month);
        prev = tile(two, QString::fromUtf8("\u2039"));
        next = tile(two, QString::fromUtf8("\u203a"));
        CHECK(prev && next && prev->isEnabled() && !next->isEnabled());
        if (prev) prev->click();
        CHECK(prev && next && !prev->isEnabled() && next->isEnabled());
    }

    // Opened before the first sample is known: bounded to today, then widened
    // when the answer comes, keeping a selection the user already made.
    {
        const QDate today(2026, 11, 26);
        DateRangeDialog early(today, today, 1, std::nullopt, nullptr);
        CHECK(early.period() == Period::range(midnight(2026, 11, 26), midnight(2026, 11, 27)));
        early.setFirstData(QDate(2025, 7, 31));
        auto* c = early.findChild<QCalendarWidget*>();
        CHECK(c && c->minimumDate() == QDate(2025, 7, 31));
        CHECK(early.period() == Period::range(midnight(2026, 11, 1), midnight(2026, 11, 27)));
        CHECK(tile(early, QStringLiteral("2025")) && tile(early, QStringLiteral("2026")));
        DateRangeDialog picked(today, today, 1, std::nullopt, nullptr);
        picked.pickDay(today);
        picked.setFirstData(QDate(2026, 7, 31));
        CHECK(picked.period() == Period::range(midnight(2026, 11, 26), midnight(2026, 11, 27)));
    }

    // Cancel leaves no result.
    d.reject();
    CHECK(d.result() == QDialog::Rejected);

    // Reopened on a chosen range, it shows that range.
    DateRangeDialog again(QDate(2026, 7, 31), QDate(2026, 11, 26), 1,
                          Period::range(midnight(2026, 9, 1), midnight(2026, 10, 1)), nullptr);
    CHECK(again.period() == Period::range(midnight(2026, 9, 1), midnight(2026, 10, 1)));

    // On a dark theme the shaded days stay readable: the live run showed white
    // numbers on a near-white band.
    {
        QPalette dark;
        dark.setColor(QPalette::Window, QColor(0x20, 0x23, 0x26));
        dark.setColor(QPalette::Base, QColor(0x1b, 0x1e, 0x20));
        dark.setColor(QPalette::Text, Qt::white);
        dark.setColor(QPalette::WindowText, Qt::white);
        dark.setColor(QPalette::Highlight, QColor(0x3d, 0xae, 0xe9));
        dark.setColor(QPalette::HighlightedText, Qt::white);
        QApplication::setPalette(dark);
        DateRangeDialog dd(QDate(2026, 7, 31), QDate(2026, 11, 26), 1, std::nullopt, nullptr);
        auto* c = dd.findChild<QCalendarWidget*>();
        const QTextCharFormat f = c ? c->dateTextFormat(QDate(2026, 11, 10)) : QTextCharFormat();
        const QColor base = c ? c->palette().color(QPalette::Base) : QColor();
        const QColor over = f.background().color();
        const double a = over.alphaF();
        const QColor bg = QColor::fromRgbF(over.redF() * a + base.redF() * (1 - a),
                                           over.greenF() * a + base.greenF() * (1 - a),
                                           over.blueF() * a + base.blueF() * (1 - a));
        const QColor fg = f.hasProperty(QTextFormat::ForegroundBrush) ? f.foreground().color()
                                                                       : c->palette().color(QPalette::Text);
        CHECK(f.hasProperty(QTextFormat::BackgroundBrush));
        CHECK(contrast_ratio(fg, bg) >= 4.5);
    }

    if (g_failures) std::fprintf(stderr, "%d check(s) failed\n", g_failures);
    else std::printf("test_date_range_dialog: all checks passed\n");
    return g_failures ? 1 : 0;
}
