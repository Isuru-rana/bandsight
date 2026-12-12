// SPDX-License-Identifier: GPL-3.0-or-later
// GUI logic with no widgets: the data-cap cycle and its usage query, the live
// socket's frame decoding, and LAN/WAN classification.
#include <QCoreApplication>
#include <QTemporaryDir>

#include <sqlite3.h>

#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <string>

#include "check.h"
#include "frame_codec.h"
#include "history_store.h"
#include "json_frame.h"
#include "period.h"
#include "range_pick.h"
#include "host_class.h"
#include "quota.h"
#include "store.h"
#include "time_buckets.h"

using namespace bandsight;
using namespace bandsight::gui;

namespace {

// Local midnight, in whatever TZ is set.
qint64 midnight(int y, int m, int d) {
    std::tm tm{};
    tm.tm_year = y - 1900;
    tm.tm_mon = m - 1;
    tm.tm_mday = d;
    tm.tm_isdst = -1;
    return qint64(std::mktime(&tm));
}

void cycles() {
    // Renewing on the 5th: the 10th is in this month's cycle, the 3rd in last.
    Cycle c = cycle_for(midnight(2026, 3, 10) + 3600, 5);
    CHECK(c.start == midnight(2026, 3, 5));
    CHECK(c.end == midnight(2026, 4, 5));
    c = cycle_for(midnight(2026, 3, 3) + 3600, 5);
    CHECK(c.start == midnight(2026, 2, 5));
    CHECK(c.end == midnight(2026, 3, 5));
    // Across a year.
    c = cycle_for(midnight(2026, 1, 2), 15);
    CHECK(c.start == midnight(2025, 12, 15));
    CHECK(c.end == midnight(2026, 1, 15));
    // Exactly at the renewal instant: the new cycle.
    c = cycle_for(midnight(2026, 6, 1), 1);
    CHECK(c.start == midnight(2026, 6, 1));
    // Out-of-range days are clamped, not trusted.
    CHECK(cycle_for(midnight(2026, 6, 10), 0).start == midnight(2026, 6, 1));
    CHECK(cycle_for(midnight(2026, 6, 30), 31).start == midnight(2026, 6, 28));

    // Projection: nothing extrapolated from the first 1% of a cycle.
    const Cycle m{0, 1000};
    CHECK(project_to_cycle_end(500, m, 5) == 500);
    CHECK(project_to_cycle_end(500, m, 500) == 1000);
    CHECK(project_to_cycle_end(500, m, 2000) == 500);   // past the end: as measured
    CHECK(cycle_elapsed_fraction(Cycle{10, 10}, 10) == 1.0);
}

// The cap's usage: closed days from the daily tier, the rest from minutes.
// On the day after a 25-hour day, the boundary between them must be the real
// next midnight, or the extra hour is counted twice.
void quota_across_a_long_day(const QString& path) {
    {
        Store s(path.toStdString());
        s.migrate();
        s.upsert_iface(2, "wlan0", "wifi");
        s.set_config("cycle_start_day", "1");
    }
    // Europe/London leaves BST on 25 Oct 2026: that local day has 25 hours.
    const std::int64_t day25 = midnight(2026, 10, 25);
    const std::int64_t day26 = midnight(2026, 10, 26);
    CHECK(day26 - day25 == 25 * 3600);
    CHECK(bucket_start(day25 + 12 * 3600, kRes1d) == day25);

    sqlite3* db = nullptr;
    sqlite3_open(path.toUtf8().constData(), &db);
    auto row = [&](int res, std::int64_t ts, int rx) {
        const std::string sql = "INSERT INTO iface_samples VALUES(" + std::to_string(res) +
                                "," + std::to_string(ts) + ",2," + std::to_string(rx) + ",0)";
        CHECK(sqlite3_exec(db, sql.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK);
    };
    // The 25th as a daily row, including its last hour's minute row.
    row(86400, day25, 5000);
    row(60, day26 - 1800, 1000);   // 23:30 on the 25th: inside the daily row
    row(60, day26 + 600, 7);       // the 26th, not closed yet
    sqlite3_close(db);

    HistoryStore h;
    h.open(path);
    QuotaInfo got;
    QObject::connect(&h, &HistoryStore::quota, [&](const QuotaInfo& q) { got = q; });
    h.queryQuota(day26 + 12 * 3600);
    CHECK(got.used == 5007);
}

// The period list: rolling windows, billing cycles back to the first data,
// and all time. A month is a billing cycle.
void periods() {
    const qint64 first = midnight(2026, 7, 31) + 600;
    const qint64 now = midnight(2026, 11, 26) + 3600;
    const QString dash = QString::fromUtf8(" \u2013 ");

    // The list is this month and all time; past months come from Choose dates.
    const QVector<Period> list = fixed_periods(first, now, 1);
    CHECK(list.size() == 2);
    if (list.size() == 2) {
        CHECK(list[0].current && period_label(list[0]) == QLatin1String("This month"));
        CHECK(period_key(list[0]) == QLatin1String("cycle:this"));
        CHECK(list[1].kind == Period::Kind::AllTime && period_label(list[1]) == QLatin1String("All time"));
        CHECK(list[1].from == midnight(2026, 7, 31));
        CHECK(period_graph_res(list[1], now) == 86400);
        CHECK(period_span(list[0], now).second == now);
        CHECK(is_static(list[1], now) && !is_static(list[0], now));
    }

    // A chosen range: whole local days, labelled the same way every time.
    const Period r = Period::range(midnight(2026, 10, 5), midnight(2026, 11, 19));
    CHECK(r.kind == Period::Kind::Range && is_fixed(r) && !is_live(r));
    CHECK(period_label(r) == QStringLiteral("5 Oct") + dash + QStringLiteral("18 Nov 2026"));
    CHECK(period_label(Period::range(midnight(2026, 12, 5), midnight(2027, 1, 5))) ==
          QStringLiteral("5 Dec 2026") + dash + QStringLiteral("4 Jan 2027"));
    CHECK(period_label(Period::range(midnight(2026, 9, 1), midnight(2026, 12, 1))) ==
          QStringLiteral("1 Sep") + dash + QStringLiteral("30 Nov 2026"));
    CHECK(period_graph_res(r, now) == 3600);   // 45 days
    CHECK(period_graph_res(Period::range(midnight(2026, 9, 24), midnight(2026, 11, 26)), now) == 86400);   // 63 days
    CHECK(period_graph_res(Period::range(midnight(2025, 10, 1), midnight(2025, 10, 5)), now) == 86400);    // past the hourly tier
    CHECK(period_span(r, now) == std::make_pair(midnight(2026, 10, 5), midnight(2026, 11, 19) - 1));
    const Period to_tomorrow = Period::range(midnight(2026, 11, 20), midnight(2026, 11, 27));
    CHECK(period_span(to_tomorrow, now).second == now);
    CHECK(is_static(r, now) && !is_static(to_tomorrow, now));
    // Just after midnight its last minutes are not rolled up yet: still read.
    CHECK(!is_static(to_tomorrow, to_tomorrow.to + 90) && is_static(to_tomorrow, to_tomorrow.to + 900));
    // One day is one date.
    CHECK(period_label(Period::range(midnight(2026, 11, 30), midnight(2026, 12, 1))) ==
          QLatin1String("30 Nov 2026"));

    // Keys: unique across the whole dropdown.
    QSet<QString> keys;
    for (const Period& p : list) keys.insert(period_key(p));
    keys.insert(period_key(r));
    for (Window w : all_windows()) keys.insert(period_key(Period::rolling(w)));
    CHECK(keys.size() == list.size() + 1 + all_windows().size());
    CHECK(is_live(Period::rolling(Window::FiveMin)) && !is_fixed(Period::rolling(Window::Day)));

    // A timeline selection names its last bucket by that bucket's start; the
    // stitched reads go finer than the chart, so the span must run to the
    // bucket's end, and never past now.
    if (list.size() == 2) {
        const auto all = selection_span(list[1], midnight(2026, 9, 1), midnight(2026, 9, 3), now);
        CHECK(all == std::make_pair(midnight(2026, 9, 1), midnight(2026, 9, 4) - 1));
        const qint64 h = midnight(2026, 11, 20) + 5 * 3600;
        CHECK(selection_span(list[0], h - 7200, h, now).second == h + 3599);
        CHECK(selection_span(list[0], now - 7200, bucket_start(now, 3600), now).second == now);
        CHECK(selection_span(r, midnight(2026, 10, 6), midnight(2026, 10, 7) + 3600, now).second ==
              midnight(2026, 10, 7) + 7199);
    }

    // The month rolls over while the window is open.
    const QVector<Period> december = fixed_periods(first, midnight(2026, 12, 1) + 5, 1);
    CHECK(december.size() == 2 && december[0].current && december[0].from == midnight(2026, 12, 1));

    // No data yet: this month and all time, which starts with this month.
    const QVector<Period> none = fixed_periods(0, now, 1);
    CHECK(none.size() == 2 && none[1].from == midnight(2026, 11, 1));
}

// The Choose dates window's rules, without the window: what a click selects
// in each view, the quick picks, and what cannot be picked.
void range_pick() {
    const QDate first(2026, 7, 31), today(2026, 11, 26);
    auto is = [](const RangePick& r, QDate a, QDate b) { return r.first() == a && r.last() == b; };

    RangePick r(first, today);
    CHECK(!r.first().isValid());
    r.click(QDate(2026, 10, 5), PickUnit::Day);
    CHECK(is(r, QDate(2026, 10, 5), QDate(2026, 10, 5)) && r.days() == 1);
    r.click(QDate(2026, 11, 18), PickUnit::Day);
    CHECK(is(r, QDate(2026, 10, 5), QDate(2026, 11, 18)) && r.days() == 45);
    CHECK(r.period() == Period::range(midnight(2026, 10, 5), midnight(2026, 11, 19)));
    r.click(QDate(2026, 11, 1), PickUnit::Day);   // third click starts over
    CHECK(is(r, QDate(2026, 11, 1), QDate(2026, 11, 1)));

    RangePick back(first, today);                 // reversed clicks
    back.click(QDate(2026, 11, 18), PickUnit::Day);
    back.click(QDate(2026, 10, 5), PickUnit::Day);
    CHECK(is(back, QDate(2026, 10, 5), QDate(2026, 11, 18)));

    RangePick m(first, today);
    m.click(QDate(2026, 9, 15), PickUnit::Month);
    m.click(QDate(2026, 11, 2), PickUnit::Month);
    CHECK(is(m, QDate(2026, 9, 1), QDate(2026, 11, 26)));   // clamped to today
    RangePick jul(first, today);
    jul.click(QDate(2026, 7, 1), PickUnit::Month);
    CHECK(is(jul, QDate(2026, 7, 31), QDate(2026, 7, 31)));  // clamped to the first data
    RangePick y(first, today);
    y.click(QDate(2026, 3, 3), PickUnit::Year);
    CHECK(is(y, first, today));

    CHECK(!r.enabled(QDate(2026, 7, 30), PickUnit::Day) && r.enabled(QDate(2026, 7, 31), PickUnit::Day));
    CHECK(r.enabled(QDate(2026, 7, 1), PickUnit::Month) && !r.enabled(QDate(2026, 6, 1), PickUnit::Month));
    CHECK(!r.enabled(QDate(2026, 11, 27), PickUnit::Day) && !r.enabled(QDate(2026, 12, 1), PickUnit::Month));
    CHECK(!r.enabled(QDate(2025, 1, 1), PickUnit::Year) && r.enabled(QDate(2026, 1, 1), PickUnit::Year));

    RangePick q(first, today);
    q.quick(QuickPick::LastMonth, 1);
    CHECK(is(q, QDate(2026, 10, 1), QDate(2026, 10, 31)));
    q.quick(QuickPick::Last3Months, 1);
    CHECK(is(q, QDate(2026, 9, 1), QDate(2026, 11, 26)));
    q.quick(QuickPick::ThisMonth, 5);
    CHECK(is(q, QDate(2026, 11, 5), QDate(2026, 11, 26)));
    q.quick(QuickPick::ThisYear, 1);
    CHECK(is(q, first, today));
    q.quick(QuickPick::AllTime, 1);
    CHECK(is(q, first, today));
    q.set(QDate(2026, 8, 1), QDate(2026, 8, 31));
    CHECK(is(q, QDate(2026, 8, 1), QDate(2026, 8, 31)));
    q.click(QDate(2026, 9, 3), PickUnit::Day);    // after set, a click starts over
    CHECK(is(q, QDate(2026, 9, 3), QDate(2026, 9, 3)));

    // A quick pick with no data in it selects nothing, never a backwards range:
    // data from 20 Nov, and last month is October.
    RangePick fresh(QDate(2026, 11, 20), today);
    fresh.quick(QuickPick::LastMonth, 1);
    CHECK(!fresh.first().isValid() && fresh.days() == 0);
    RangePick none(today, today);   // no data yet: bounded to today
    none.quick(QuickPick::LastMonth, 1);
    CHECK(!none.first().isValid());
}

void frames() {
    // Two frames and a partial third in one read.
    QByteArray buf;
    auto add = [&](const QByteArray& body) {
        const quint32 n = quint32(body.size());
        buf.append(char(n & 0xFF)).append(char((n >> 8) & 0xFF));
        buf.append(char((n >> 16) & 0xFF)).append(char((n >> 24) & 0xFF));
        buf.append(body);
    };
    add(R"({"t":"hello","ver":1,"db":"/var/lib/bandsight/bandsight.db","ifaces":[{"id":2,"n":"eth0","kind":"physical"}]})");
    add(R"({"t":"sample","ts":1700000000,"ifaces":[{"id":2,"rx":10,"tx":20}],"apps":[]})");
    buf.append("\x05\x00", 2);   // the next frame's length, cut short
    auto out = extract_frames(buf);
    CHECK(out && out->size() == 2);
    CHECK(buf.size() == 2);      // the partial tail stays for the next read
    if (out && out->size() == 2) {
        const auto h = decode_hello((*out)[0]);
        CHECK(h && h->db_path == QLatin1String("/var/lib/bandsight/bandsight.db"));
        CHECK(h && h->ifaces.size() == 1 && h->ifaces[0].kind == QLatin1String("physical"));
        const auto s = decode_sample((*out)[1]);
        CHECK(s && s->ts == 1700000000 && s->ifaces.size() == 1 && s->ifaces[0].tx == 20);
        CHECK(!decode_hello((*out)[1]));   // the wrong type is refused
        CHECK(!decode_sample((*out)[0]));
        // A hello from a daemon that predates the version field.
        CHECK(h && h->version.isEmpty());
    }

    // The optional version field, as the daemon writes it and the GUI reads it.
    {
        const std::vector<HelloIface> ifs{{2, "eth0", "physical"}};
        const std::string with = encode_hello("/var/lib/bandsight/bandsight.db", ifs, "0.4.0");
        const std::string without = encode_hello("/var/lib/bandsight/bandsight.db", ifs);
        CHECK(with.find("\"version\":\"0.4.0\"") != std::string::npos);
        CHECK(without.find("version") == std::string::npos);   // absent, not ""
        CHECK(with.find("\"ver\":1") != std::string::npos);    // protocol unchanged
        const auto hv = decode_hello(QByteArray::fromStdString(with));
        CHECK(hv && hv->version == QLatin1String("0.4.0"));
        CHECK(hv && hv->db_path == QLatin1String("/var/lib/bandsight/bandsight.db"));
        CHECK(hv && hv->ifaces.size() == 1 && hv->ifaces[0].name == QLatin1String("eth0"));
        const auto hn = decode_hello(QByteArray::fromStdString(without));
        CHECK(hn && hn->version.isEmpty() && hn->ifaces.size() == 1);
        // Escaped like every other string in the frame.
        const auto he = decode_hello(QByteArray::fromStdString(
            encode_hello("/db", {}, "1.0 \"rc\"\\x")));
        CHECK(he && he->version == QLatin1String("1.0 \"rc\"\\x"));
        // A newer daemon's extra keys are ignored, and a version that is not a
        // string reads as absent rather than refusing the frame.
        const auto hx = decode_hello(R"({"t":"hello","ver":2,"version":7,"db":"/d",)"
                                     R"("future":{"a":[1,2]},"ifaces":[]})");
        CHECK(hx && hx->db_path == QLatin1String("/d") && hx->version.isEmpty());
    }

    // An implausible length is corruption, not an allocation.
    QByteArray bad("\xff\xff\xff\x7f", 4);
    CHECK(!extract_frames(bad));
    QByteArray limit;
    const quint32 over = kMaxFrameBytes + 1;
    limit.append(char(over & 0xFF)).append(char((over >> 8) & 0xFF));
    limit.append(char((over >> 16) & 0xFF)).append(char((over >> 24) & 0xFF));
    CHECK(!extract_frames(limit));
    QByteArray empty;
    CHECK(extract_frames(empty) && extract_frames(empty)->empty());

    // Garbage bodies decode to nothing rather than to zeros.
    CHECK(!decode_hello("not json"));
    CHECK(!decode_sample(R"({"t":"sample"})"));
    CHECK(decode_error(R"({"t":"error","msg":"cap_bytes must be a non-negative integer"})")
              .startsWith(QLatin1String("cap_bytes")));
}

void zones() {
    for (const char* lan : {"10.1.2.3", "172.16.0.1", "172.31.255.255", "192.168.1.1",
                            "169.254.10.10", "224.0.0.251", "fe80::1", "fd00::1", "ff02::fb"})
        CHECK(host_zone(QString::fromLatin1(lan)) == HostZone::Lan);
    for (const char* wan : {"1.1.1.1", "172.32.0.1", "8.8.8.8", "2606:4700::1111"})
        CHECK(host_zone(QString::fromLatin1(wan)) == HostZone::Wan);
    CHECK(host_zone(QString()) == HostZone::None);
    CHECK(host_zone(QStringLiteral("not an address")) == HostZone::None);
}

}  // namespace

int main(int argc, char** argv) {
    // Fixed so DST cases are the same everywhere; skipped without tzdata.
    const bool have_tz = std::filesystem::exists("/usr/share/zoneinfo/Europe/London");
    ::setenv("TZ", have_tz ? "Europe/London" : "UTC", 1);
    ::tzset();
    QCoreApplication app(argc, argv);

    cycles();
    periods();
    range_pick();
    frames();
    zones();
    if (have_tz) {
        QTemporaryDir dir;
        CHECK(dir.isValid());
        quota_across_a_long_day(dir.filePath(QStringLiteral("q.db")));
    } else {
        std::printf("test_gui_logic: no tzdata, DST quota case skipped\n");
    }

    if (g_failures) std::fprintf(stderr, "%d check(s) failed\n", g_failures);
    else std::printf("test_gui_logic: all checks passed\n");
    return g_failures ? 1 : 0;
}
