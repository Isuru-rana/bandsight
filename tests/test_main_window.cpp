// SPDX-License-Identifier: GPL-3.0-or-later
// The main window against a real database on its real worker thread: replies
// belong to the period they are shown under, a failed read is asked again, and
// the Choose dates window never waits for an answer nobody will send.
// Runs on Qt's offscreen platform (set by ctest).
#include <QApplication>
#include <QComboBox>
#include <QDateTime>
#include <QElapsedTimer>
#include <QTemporaryDir>
#include <QTimer>

#include <sqlite3.h>

#include <functional>

#include "check.h"
#include "combo_input.h"
#include "core/history_db.h"
#include "date_range_dialog.h"
#include "fixture_db.h"
#include "history_store.h"
#include "live_client.h"
#include "main_window.h"
#include "models/iface_model.h"
#include "tabs/graph_tab.h"
#include "tabs/iface_tab.h"
#include "tabs/usage_tab.h"
#include "widgets/ranked_list.h"

using namespace bandsight;
using namespace bandsight::gui;

namespace {

bool until(const std::function<bool()>& ok, int ms = 5000) {
    QElapsedTimer t;
    t.start();
    while (!ok() && t.elapsed() < ms) QApplication::processEvents(QEventLoop::AllEvents, 20);
    return ok();
}

void settle(int ms) { until([] { return false; }, ms); }

// The whole local day holding ts.
Period day_of(qint64 ts) {
    const QDate d = QDateTime::fromSecsSinceEpoch(ts).date();
    return Period::range(QDateTime(d, QTime(0, 0)).toSecsSinceEpoch(),
                         QDateTime(d.addDays(1), QTime(0, 0)).toSecsSinceEpoch());
}

quint64 down(const std::string& db, const Period& p, qint64 now) {
    core::HistoryDb h;
    h.open(db);
    quint64 sum = 0;
    if (const auto t = h.iface_totals_stitched(p.from, p.to - 1, now))
        for (const auto& i : *t) sum += i.rx;
    return sum;
}

quint64 model_down(IfaceModel* m) {
    quint64 sum = 0;
    for (const IfaceTotal& t : m->totals()) sum += t.rx;
    return sum;
}

bool lists_app(UsageTab* u, const QString& exe) {
    for (RankedList* l : u->findChildren<RankedList*>())
        for (const auto& r : l->rows())
            if (r.key == exe) return true;
    return false;
}

void hello(MainWindow& w, const QString& db) {
    HelloInfo h;
    h.db_path = db;
    emit w.liveClient()->hello(h);
}

}  // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    QTemporaryDir tmp;
    const QString path = tmp.filePath(QStringLiteral("h.db"));
    const std::string db = path.toStdString();
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    fixture::write(db, now);
    const Period a = day_of(now - 20 * fixture::kDay), b = day_of(now - 6 * fixture::kDay),
                 c = day_of(now - 3 * fixture::kDay);
    const quint64 down_a = down(db, a, now), down_b = down(db, b, now);
    CHECK(down_a > 0 && down_b > 0 && down_a != down_b);

    {
        MainWindow w(tmp.filePath(QStringLiteral("sock")), path);
        auto* graph = w.findChild<GraphTab*>();
        auto* usage = w.findChild<UsageTab*>();
        auto* model = w.findChild<IfaceTab*>()->model();
        auto* combo = graph->findChild<QComboBox*>();
        w.show();
        hello(w, path);
        CHECK(until([&] { return combo->count() == 14; }));
        settle(200);

        // Two periods picked faster than the worker answers: the first one's
        // totals must never be shown under the second one's name.
        int wrong = 0;
        QObject::connect(model, &QAbstractItemModel::modelReset, [&] {
            if (model->periodLabel() == period_label(b) && model_down(model) == down_a) ++wrong;
        });
        graph->setCustomPeriod(a);
        graph->setCustomPeriod(b);
        CHECK(until([&] { return model->periodLabel() == period_label(b) && model_down(model) == down_b; }));
        settle(300);
        CHECK(wrong == 0);
        CHECK(lists_app(usage, QStringLiteral("/opt/spotify/spotify")));

        // A read that failed is asked again at the next refresh, on a past
        // range too, instead of staying empty until it is picked again.
        sqlite3* raw = nullptr;
        sqlite3_open(db.c_str(), &raw);
        sqlite3_busy_timeout(raw, 2000);
        CHECK(sqlite3_exec(raw, "ALTER TABLE app_samples RENAME TO hidden", nullptr, nullptr, nullptr) == SQLITE_OK);
        graph->setCustomPeriod(c);
        CHECK(until([&] { return model->periodLabel() == period_label(c); }));
        settle(300);
        CHECK(!lists_app(usage, QStringLiteral("/usr/bin/git")));
        CHECK(sqlite3_exec(raw, "ALTER TABLE hidden RENAME TO app_samples", nullptr, nullptr, nullptr) == SQLITE_OK);
        sqlite3_close(raw);
        w.findChild<QTimer*>(QStringLiteral("historyRefresh"))->start(100);
        CHECK(until([&] { return lists_app(usage, QStringLiteral("/usr/bin/git")); }, 3000));
    }

    // Hidden in the tray, the window asks for nothing it cannot show: only the
    // data cap, now and then, which the tray icon is coloured by. Shown again,
    // it catches up at once instead of at the next tick.
    {
        MainWindow w(tmp.filePath(QStringLiteral("sock3")), path);
        auto* refresh = w.findChild<QTimer*>(QStringLiteral("historyRefresh"));
        CHECK(refresh);
        int rounds = 0, quotas = 0;
        QObject::connect(w.historyStore(), &HistoryStore::totalsBegin, &w, [&] { ++rounds; });
        QObject::connect(w.historyStore(), &HistoryStore::quota, &w, [&] { ++quotas; });
        w.setTrayAvailable(true);
        w.show();
        hello(w, path);
        CHECK(until([&] { return rounds > 0; }));

        // Out of sight and back between two ticks: nothing is stale, so
        // nothing is read. A Wayland compositor can do this many times a second.
        refresh->start(3'600'000);
        settle(200);
        rounds = quotas = 0;
        for (int i = 0; i < 20; ++i) {
            w.hide();
            w.show();
        }
        settle(200);
        CHECK(rounds == 0 && quotas == 0);

        const auto unseen = [&](auto hide, auto show) {
            hide();
            settle(200);
            rounds = quotas = 0;
            int ticks = 0;
            const auto c = QObject::connect(refresh, &QTimer::timeout, &w, [&] { ++ticks; });
            refresh->start(20);
            CHECK(until([&] { return ticks >= 30; }));
            refresh->start(3'600'000);
            settle(200);
            QObject::disconnect(c);
            CHECK(rounds == 0);
            CHECK(quotas == ticks / 6);
            show();
            CHECK(until([&] { return rounds == 1; }));
            settle(200);
            CHECK(rounds == 1);
        };
        unseen([&] { w.close(); }, [&] { w.show(); });
        // Minimised is as unseen as hidden.
        unseen([&] { w.showMinimized(); }, [&] { w.showNormal(); });
    }

    // No database: the window says the total is unavailable, not "…" for ever.
    {
        MainWindow w(tmp.filePath(QStringLiteral("sock2")), tmp.filePath(QStringLiteral("missing.db")));
        auto* combo = w.findChild<GraphTab*>()->findChild<QComboBox*>();
        QString said;
        QTimer::singleShot(800, [&] {
            if (auto* d = qobject_cast<DateRangeDialog*>(QApplication::activeModalWidget())) {
                said = d->summary();
                d->reject();
            }
        });
        w.show();
        pick_last(combo);
        until([&] { return !said.isEmpty(); }, 2000);
        CHECK(said.endsWith(QLatin1String("total unavailable")));
    }

    if (g_failures) std::fprintf(stderr, "%d check(s) failed\n", g_failures);
    else std::printf("test_main_window: all checks passed\n");
    return g_failures ? 1 : 0;
}
