// SPDX-License-Identifier: GPL-3.0-or-later
// The Apps, Hosts and Traffic type queries against a database the daemon's
// own Store wrote: which interface kinds count toward the breakdowns.
#include <QCoreApplication>
#include <QTemporaryDir>

#include <sqlite3.h>

#include <cstdlib>
#include <ctime>

#include "check.h"
#include "core/cycle.h"
#include "fixture_db.h"
#include "history_store.h"
#include "period.h"
#include "store.h"
#include "time_buckets.h"

using namespace bandsight;
using fixture::kFixtureNow;

namespace {

bool has_host(const QVector<gui::AppHostTotal>& pairs, const QString& name) {
    for (const auto& p : pairs)
        if (p.hostname == name) return true;
    return false;
}

// A billing cycle or all time: totals stitched across the retention tiers, a
// graph series exactly once per request (MainWindow counts the replies), and
// the first sample the period list starts from.
void period_queries(const QString& dir) {
    const QString path = dir + QStringLiteral("/fixture.db");
    fixture::write(path.toStdString());
    const core::Cycle cycle = core::cycle_for(kFixtureNow, 1);

    gui::HistoryStore h;
    h.open(path);
    int ifaces = 0, apps = 0, hosts = 0, types = 0, series = 0, firsts = 0;
    QVector<gui::AppHostTotal> pairs;
    gui::Period got;
    QVector<gui::SeriesPoint> points;
    qint64 first = -1;
    QObject::connect(&h, &gui::HistoryStore::ifaceTotals, [&] { ++ifaces; });
    QObject::connect(&h, &gui::HistoryStore::appTotals, [&] { ++apps; });
    QObject::connect(&h, &gui::HistoryStore::hostPairs,
                     [&](const QVector<gui::AppHostTotal>& p) { ++hosts; pairs = p; });
    QObject::connect(&h, &gui::HistoryStore::typeTotals, [&] { ++types; });
    QObject::connect(&h, &gui::HistoryStore::periodSeries,
                     [&](const gui::Period& p, const QVector<gui::SeriesPoint>& pts) {
                         ++series;
                         got = p;
                         points = pts;
                     });
    QObject::connect(&h, &gui::HistoryStore::firstSample, [&](qint64 ts) { ++firsts; first = ts; });

    h.queryPeriodTotals(cycle.start, kFixtureNow, kFixtureNow);
    CHECK(ifaces == 1 && apps == 1 && hosts == 1 && types == 1);
    CHECK(has_host(pairs, QStringLiteral("github.com")));

    gui::Period month;
    month.kind = gui::Period::Kind::Cycle;
    month.from = cycle.start;
    month.to = cycle.end;
    month.current = true;
    h.queryPeriodSeries(month, {2, 3}, kFixtureNow);
    const qint64 hour = bandsight::bucket_start(kFixtureNow, 3600);
    CHECK(series == 1 && got == month);
    CHECK(!points.isEmpty() && points.front().ts == cycle.start && points.back().ts < hour);
    CHECK(points.size() == (hour - cycle.start) / 3600);

    h.queryFirstSample();
    CHECK(firsts == 1 && first == bandsight::bucket_start(kFixtureNow - 20 * fixture::kDay, 86400));

    // The Choose dates window's total: the measured interfaces over the
    // range, the same read as the headline, answered with its token.
    int totals = 0;
    int got_token = 0;
    quint64 got_bytes = 0;
    QObject::connect(&h, &gui::HistoryStore::rangeTotal, [&](int t, quint64 b, bool ok) {
        ++totals;
        got_token = ok ? t : -1;
        got_bytes = b;
    });
    h.queryRangeTotal(cycle.start, kFixtureNow, kFixtureNow, 7);
    core::HistoryDb raw;
    raw.open(path.toStdString());
    CHECK(totals == 1 && got_token == 7 && got_bytes == raw.quota(kFixtureNow).used);

    // The last ten minutes, as in the first minutes of a billing cycle: the
    // minute rows the quota reads, not the live per-second ones.
    h.queryRangeTotal(kFixtureNow - 600, kFixtureNow + 1, kFixtureNow, 8);
    quint64 minutes = 0;
    const auto plain = raw.iface_totals(bandsight::bucket_start(kFixtureNow - 600, 60), kFixtureNow, 60);
    for (const auto& t : plain.value())
        if (t.kind == "physical" || t.kind == "wifi") minutes += t.rx + t.tx;
    CHECK(got_token == 8 && got_bytes == minutes);

    // A round of totals is bracketed, so a reader can tell whose replies these
    // are, and says whether every part of it was read.
    int begun = 0, ended = 0;
    bool round_ok = false;
    QObject::connect(&h, &gui::HistoryStore::totalsBegin, [&](int r) { begun = r; });
    QObject::connect(&h, &gui::HistoryStore::totalsEnd, [&](int r, bool ok) { ended = r; round_ok = ok; });
    h.beginTotals(41);
    h.queryPeriodTotals(cycle.start, kFixtureNow, kFixtureNow);
    h.endTotals(41);
    CHECK(begun == 41 && ended == 41 && round_ok);
    {
        sqlite3* db = nullptr;
        sqlite3_open(path.toUtf8().constData(), &db);
        sqlite3_exec(db, "ALTER TABLE app_samples RENAME TO hidden", nullptr, nullptr, nullptr);
        h.beginTotals(42);
        h.queryPeriodTotals(cycle.start, kFixtureNow, kFixtureNow);
        h.endTotals(42);
        CHECK(ended == 42 && !round_ok);
        sqlite3_exec(db, "ALTER TABLE hidden RENAME TO app_samples", nullptr, nullptr, nullptr);
        // A failed graph read is no points and ok=false, not an idle network.
        bool series_ok = true;
        QObject::connect(&h, &gui::HistoryStore::periodSeries,
                         [&](const gui::Period&, const QVector<gui::SeriesPoint>&, bool ok) { series_ok = ok; });
        sqlite3_exec(db, "ALTER TABLE iface_samples RENAME TO hidden", nullptr, nullptr, nullptr);
        h.queryPeriodSeries(month, {2, 3}, kFixtureNow);
        CHECK(!series_ok && points.isEmpty());
        sqlite3_exec(db, "ALTER TABLE hidden RENAME TO iface_samples", nullptr, nullptr, nullptr);
        sqlite3_close(db);
    }

    // Never opened: still exactly one reply each, and no first sample.
    gui::HistoryStore closed;
    int closed_series = 0;
    qint64 closed_first = -1;
    QObject::connect(&closed, &gui::HistoryStore::periodSeries, [&] { ++closed_series; });
    QObject::connect(&closed, &gui::HistoryStore::firstSample, [&](qint64 ts) { closed_first = ts; });
    closed.queryPeriodSeries(month, {2, 3}, kFixtureNow);
    closed.queryFirstSample();
    CHECK(closed_series == 1 && closed_first == 0);
}

}  // namespace

int main(int argc, char** argv) {
    ::setenv("TZ", "UTC", 1);   // the fixture's times are UTC
    ::tzset();
    QCoreApplication app(argc, argv);
    QTemporaryDir dir;
    CHECK(dir.isValid());
    period_queries(dir.path());
    const QString path = dir.filePath(QStringLiteral("t.db"));

    const std::int64_t ts = 1'700'000'040;   // a minute boundary
    {
        Store s(path.toStdString());
        s.migrate();
        s.upsert_iface(2, "wlan0", "wifi");
        s.upsert_iface(1, "lo", "loopback");
        s.upsert_iface(5, "tailscale0", "vpn");
        const std::int64_t a = s.upsert_app("/usr/bin/teams", "teams", "");
        // One app, bytes on every kind of interface row.
        s.write_samples(ts, {},
                        {{a, 2, 100, 10},                  // wifi: counted
                         {a, 0, 1000, 50},                 // unknown: now counted
                         {a, 1, 5000, 5000},               // loopback: not
                         {a, 5, 300, 300},                 // vpn: not
                         {a, kIfaceOtherNetns, 7000, 7000}},  // container: not
                        {{a, 2, "1.1.1.1", 100, 10},
                         {a, 0, "2.2.2.2", 1000, 50},
                         {a, 1, "127.0.0.1", 5000, 5000},
                         {a, kIfaceOtherNetns, "172.17.0.2", 7000, 7000}},
                        {{2, 6, 443, 100, 10},                  // wifi: counted
                         {0, 17, 443, 1000, 50},                // unknown: counted
                         {1, 6, 8080, 5000, 5000},              // loopback: not
                         {5, 17, 41641, 300, 300},              // vpn: not
                         {kIfaceOtherNetns, 6, 443, 7000, 7000}});  // container: not
    }

    gui::HistoryStore h;
    bool opened = false;
    QObject::connect(&h, &gui::HistoryStore::opened, [&] { opened = true; });
    h.open(path);
    CHECK(opened);

    QVector<gui::AppTotal> apps;
    QObject::connect(&h, &gui::HistoryStore::appTotals,
                     [&](const QVector<gui::AppTotal>& t) { apps = t; });
    h.queryAppTotalsRange(ts - 10, ts + 10, 1);
    CHECK(apps.size() == 1);
    if (apps.size() == 1) {
        CHECK(apps[0].rx == 1100);
        CHECK(apps[0].tx == 60);
    }

    QVector<gui::AppHostTotal> pairs;
    QObject::connect(&h, &gui::HistoryStore::hostPairs,
                     [&](const QVector<gui::AppHostTotal>& p, bool, qint64) { pairs = p; });
    h.queryHostTotalsRange(ts, ts + 59, 60);
    quint64 rx = 0, tx = 0;
    for (const auto& p : pairs) { rx += p.rx; tx += p.tx; }
    CHECK(pairs.size() == 2);
    CHECK(rx == 1100);
    CHECK(tx == 60);

    // Traffic types: the same interface rule, one row per (proto, port).
    QVector<gui::TypeTotal> types;
    bool collected = false;
    qint64 since = -1;
    bool query_ok = false;
    QObject::connect(&h, &gui::HistoryStore::typeTotals,
                     [&](const QVector<gui::TypeTotal>& t, bool c, qint64 s, bool ok) {
                         types = t;
                         collected = c;
                         since = s;
                         query_ok = ok;
                     });
    h.queryTypeTotalsRange(ts, ts + 59, 60);
    CHECK(collected && query_ok);
    CHECK(since == 0);   // recording began at or before the period
    CHECK(types.size() == 2);
    rx = tx = 0;
    for (const auto& t : types) {
        rx += t.rx;
        tx += t.tx;
        CHECK(t.port == 443);
    }
    CHECK(rx == 1100);
    CHECK(tx == 60);

    // A period that starts before the first type row says since when.
    h.queryTypeTotalsRange(ts - 3600, ts + 59, 60);
    CHECK(collected && since == ts);

    // A rolled-up daily row is stamped at the start of its day, before the
    // first byte; the recorded start still wins over that row's ts.
    {
        sqlite3* db = nullptr;
        sqlite3_open(path.toUtf8().constData(), &db);
        const std::string sql = "INSERT INTO type_samples VALUES(86400," +
                                std::to_string(ts - 50'000) + ",2,6,443,1,1)";
        sqlite3_exec(db, sql.c_str(), nullptr, nullptr, nullptr);
        sqlite3_close(db);
    }
    h.queryTypeTotalsRange(ts - 3600, ts + 59, 60);
    CHECK(collected && since == ts);

    // A database only a 0.3.1 or older daemon has touched has no table.
    {
        sqlite3* db = nullptr;
        sqlite3_open(path.toUtf8().constData(), &db);
        sqlite3_exec(db, "DROP TABLE type_samples", nullptr, nullptr, nullptr);
        sqlite3_close(db);
    }
    h.open(path);
    types = {gui::TypeTotal{}};
    collected = true;
    h.queryTypeTotalsRange(ts, ts + 59, 60);
    CHECK(!collected);
    CHECK(types.isEmpty());

    // A table the query cannot read: reported as a failure, not as no traffic.
    {
        sqlite3* db = nullptr;
        sqlite3_open(path.toUtf8().constData(), &db);
        sqlite3_exec(db, "CREATE TABLE type_samples(x)", nullptr, nullptr, nullptr);
        sqlite3_close(db);
    }
    h.open(path);
    query_ok = true;
    h.queryTypeTotalsRange(ts, ts + 59, 60);
    CHECK(collected && !query_ok);
    CHECK(types.isEmpty());

    if (g_failures) std::fprintf(stderr, "%d check(s) failed\n", g_failures);
    else std::printf("test_history_query: all checks passed\n");
    return g_failures ? 1 : 0;
}
