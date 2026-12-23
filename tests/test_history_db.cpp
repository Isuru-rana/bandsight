// SPDX-License-Identifier: GPL-3.0-or-later
// core::HistoryDb (no Qt) against a database the daemon's own Store wrote, the
// open-failure kinds a command-line user needs told apart, and the Qt-free
// live-frame decoder.
#include <grp.h>
#include <sys/stat.h>
#include <sqlite3.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>

#include "check.h"
#include "core/cycle.h"
#include "core/frames.h"
#include "core/history_db.h"
#include "core/tiers.h"
#include "fixture_db.h"
#include "json_frame.h"
#include "time_buckets.h"

using namespace bandsight;
using bandsight::fixture::kFixtureNow;

namespace {

std::uint64_t app_sum(const std::vector<core::AppTotal>& v, const std::string& exe, bool rx) {
    for (const auto& a : v)
        if (a.exe == exe) return rx ? a.rx : a.tx;
    return 0;
}

void queries(const std::string& path) {
    core::HistoryDb db;
    CHECK(db.open(path));

    // Last 24 hours at the minute tier: the window the CLI defaults to.
    const core::Span day = core::window_span(60, 86400, kFixtureNow);
    const auto apps = db.app_totals(day.from, day.to, 60);
    CHECK(apps.has_value());
    if (apps) {
        // Largest first; loopback-only python is not there; tailscaled's
        // route-less bytes (row 0) are.
        CHECK(!apps->empty() && apps->front().exe == "/usr/lib/firefox/firefox");
        CHECK(app_sum(*apps, "/usr/bin/python3.12", true) == 0);
        CHECK(app_sum(*apps, "/usr/sbin/tailscaled", true) == 8'400'000);
        // 5 h + 3 min + 40 s ago; the 40 s row is in a closed minute.
        CHECK(app_sum(*apps, "/usr/lib/firefox/firefox", true) ==
              640'000'000ull + 12'000'000 + 4'500'000);
        for (std::size_t i = 1; i < apps->size(); ++i)
            CHECK((*apps)[i - 1].rx + (*apps)[i - 1].tx >= (*apps)[i].rx + (*apps)[i].tx);
    }

    const auto ifs = db.iface_totals(day.from, day.to, 60);
    CHECK(ifs.has_value());
    if (ifs) {
        // Every named interface, alphabetical, idle ones at zero; other-netns is
        // the row the daemon keeps for container sockets.
        std::vector<std::string> names;
        for (const auto& i : *ifs) names.push_back(i.name);
        CHECK((names == std::vector<std::string>{"docker0", "eth0", "lo", "other-netns", "tailscale0", "wlan0"}));
        for (const auto& i : *ifs)
            if (i.name == "lo") CHECK(i.rx == 0 && i.kind == "loopback" && i.ids == std::vector<int>{1});
    }

    const auto hosts = db.host_pairs_window(60, 86400, kFixtureNow);
    CHECK(hosts.collected && hosts.ok && hosts.since == 0);
    bool saw_no_peer = false, saw_loopback = false;
    for (const auto& p : hosts.pairs) {
        if (p.ip.empty()) saw_no_peer = true;
        if (p.ip == "127.0.0.1") saw_loopback = true;
        if (p.ip == "2606:4700::1111") CHECK(p.hostname == "one.one.one.one");
    }
    CHECK(saw_no_peer && !saw_loopback);

    // Types recorded since the first write, 20 days ago: inside a 30-day
    // window, so the 30-day answer says so; outside 24 hours, so that one does not.
    const auto types = db.type_totals_window(60, 86400, kFixtureNow);
    CHECK(types.collected && types.ok && types.since == 0 && !types.totals.empty());
    const auto month = db.type_totals_window(3600, 30 * 86400, kFixtureNow);
    CHECK(month.since == kFixtureNow - 20 * 86400);

    // The cap: the cycle that began on 1 November, closed days from the daily
    // tier and the rest from the minute tier - everything measured since then
    // except the current minute, which is not rolled up yet.
    const core::Quota q = db.quota(kFixtureNow);
    CHECK(q.cap == 100'000'000'000ull && q.cycle_day == 1);
    const std::int64_t nov1 = 1'793'491'200;   // 2026-11-01 00:00 UTC
    CHECK(q.cycle_start == nov1);
    CHECK(q.cycle_end == 1'796'083'200);       // 2026-12-01 00:00 UTC
    std::uint64_t expect = 0;
    for (const auto& e : fixture::events()) {
        const std::int64_t ts = kFixtureNow - e.ago;
        if (ts < nov1 || ts >= kFixtureNow - 30) continue;   // 30 s: the current minute
        if (e.iface == 2 || e.iface == 3 || e.iface == 0) expect += e.rx + e.tx;
    }
    for (const auto& [ago, rx] : fixture::unowned_rx())
        if (kFixtureNow - ago >= nov1) expect += rx + rx / 20;
    CHECK(q.used == expect);
    CHECK(q.projected > q.used);

    // Series: one point per bucket, zero-filled.
    bool ok = false;
    const core::Span hour = core::window_span(60, 3600, kFixtureNow);
    const auto pts = db.series(60, hour.from, hour.to, {2, 3}, &ok);
    CHECK(ok && pts.size() == 60);
    std::uint64_t rx = 0;
    for (const auto& p : pts) rx += p.rx;
    CHECK(rx == 84'000'000ull + 9'000 + 26'000'000 + 3'300'000 + 41'000'000 + 12'220'000 +
                    4'500'000);

    CHECK(db.config_value("cap_bytes") == std::string("100000000000"));
    CHECK(!db.config_value("no such key"));
}

void open_failures(const std::string& dir) {
    core::HistoryDb db;
    CHECK(!db.open(dir + "/missing.db"));
    CHECK(db.open_error() == core::OpenError::NotFound);
    CHECK(!db.is_open());

    const std::string junk = dir + "/junk.db";
    std::ofstream(junk) << "this is not a database, it is a text file long enough to have a header";
    CHECK(!db.open(junk));
    CHECK(db.open_error() == core::OpenError::NotADatabase);
    // Without the read check SQLite opens it, as the Qt driver always did.
    CHECK(db.open(junk, core::HistoryDb::Check::None));
    db.close();

    // Unreadable: run as an unprivileged user when the test itself is root,
    // since root reads anything.
    const std::string locked = dir + "/locked.db";
    fixture::write(locked);
    ::chmod(locked.c_str(), 0000);   // 0600 is still readable by its owner
    const pid_t pid = ::fork();
    if (pid == 0) {
        if (::geteuid() == 0 &&
            (::setgroups(0, nullptr) != 0 || ::setgid(65534) != 0 || ::setuid(65534) != 0))
            ::_exit(3);
        if (::geteuid() == 0) ::_exit(3);
        core::HistoryDb d;
        const bool opened = d.open(locked);
        ::_exit(!opened && d.open_error() == core::OpenError::Permission ? 0 : 1);
    }
    int status = 0;
    ::waitpid(pid, &status, 0);
    // Exit 3: no user to drop to, which is not this code's failure.
    CHECK(WIFEXITED(status) && (WEXITSTATUS(status) == 0 || WEXITSTATUS(status) == 3));
}

void frames() {
    std::string buf = frame(encode_hello("/var/lib/bandsight/bandsight.db",
                                         {{2, "eth0", "physical"}}, "0.5.0")) +
                      frame(encode_sample(1700000000, {{2, 1500, 300}}, {}));
    const std::string whole = buf;
    buf.resize(buf.size() - 3);   // a partial tail stays for the next read
    std::vector<std::string> out;
    CHECK(core::extract_frames(buf, out));
    CHECK(out.size() == 1 && buf.size() == whole.size() - 3 - out[0].size() - 4);
    const auto h = core::decode_hello(out[0]);
    CHECK(h && h->db_path == "/var/lib/bandsight/bandsight.db" && h->version == "0.5.0");
    CHECK(h && h->ifaces.size() == 1 && h->ifaces[0].name == "eth0" && h->ifaces[0].kind == "physical");
    CHECK(!core::decode_sample(out[0]));

    buf += whole.substr(whole.size() - 3);
    out.clear();
    CHECK(core::extract_frames(buf, out) && out.size() == 1 && buf.empty());
    const auto s = core::decode_sample(out[0]);
    CHECK(s && s->ts == 1700000000 && s->ifaces.size() == 1 && s->ifaces[0].rx == 1500 &&
          s->ifaces[0].tx == 300);
    CHECK(core::frame_type(out[0]) == "sample");

    // An old daemon's hello has no version; a non-string one is absent.
    CHECK(core::decode_hello(encode_hello("/d", {}))->version.empty());
    CHECK(core::decode_hello(R"({"t":"hello","version":7,"db":"/d","ifaces":[]})")->version.empty());
    CHECK(!core::decode_hello(R"({"t":"hello","ifaces":[]})"));
    CHECK(!core::decode_sample("not json"));

    std::string huge("\xff\xff\xff\x7f", 4);
    CHECK(!core::extract_frames(huge, out));
}

// The finest tier whose retention still holds a period's start, per table,
// each edge less a margin (core/tiers.h mirrors daemon enforce_retention).
void tiers() {
    using core::Table;
    using core::tier_for;
    using fixture::kDay;
    using fixture::kHour;
    const std::int64_t now = kFixtureNow;
    CHECK(tier_for(Table::Iface, now - 600, now) == 1);
    CHECK(tier_for(Table::Iface, now - 3600, now) == 60);
    CHECK(tier_for(Table::App, now - 29 * kDay, now) == 60);
    CHECK(tier_for(Table::Iface, now - 30 * kDay, now) == 3600);
    CHECK(tier_for(Table::Iface, now - 364 * kDay, now) == 3600);
    CHECK(tier_for(Table::Iface, now - 364 * kDay - 1, now) == 86400);
    CHECK(tier_for(Table::Host, now - 600, now) == 60);            // no per-second host rows
    CHECK(tier_for(Table::Host, now - 47 * kHour, now) == 60);
    CHECK(tier_for(Table::Host, now - 47 * kHour - 1, now) == 3600);
    CHECK(tier_for(Table::Type, now - 89 * kDay, now) == 3600);
    CHECK(tier_for(Table::Type, now - 89 * kDay - 1, now) == 86400);
}

// A period read across the daemon's retention tiers: the coarsest tier still
// holding its start, then finer tiers from where each one's newest row ends.
std::uint64_t measured(const std::optional<std::vector<core::IfaceTotal>>& v) {
    std::uint64_t sum = 0;
    if (v)
        for (const auto& i : *v)
            if (i.kind == "physical" || i.kind == "wifi") sum += i.rx + i.tx;
    return sum;
}

std::uint64_t type_sum(const core::TypeTotals& t) {
    std::uint64_t sum = 0;
    for (const auto& x : t.totals) sum += x.rx + x.tx;
    return sum;
}

bool has_host(const core::HostPairs& h, const std::string& name) {
    for (const auto& p : h.pairs)
        if (p.hostname == name) return true;
    return false;
}

void stitched(const std::string& dir) {
    using core::Table;
    using fixture::kDay;
    const std::int64_t now = kFixtureNow;
    const std::string fixture_db = dir + "/fixture.db";
    const std::string pruned = dir + "/pruned.db";
    const std::string lagged = dir + "/lagged.db";

    // What a live database holds: the daemon's own retention, run at now.
    std::filesystem::copy_file(fixture_db, pruned);
    {
        Store s(pruned);
        enforce_retention(s.handle(), now);
    }
    // And one whose daily rollup is three days behind: the events 3 days ago
    // are then only in the hourly rows (the minute type rows are pruned).
    std::filesystem::copy_file(pruned, lagged);
    {
        Store s(lagged);
        const std::string cut = std::to_string(bandsight::bucket_start(now - 3 * kDay, 86400));
        for (const char* t : {"iface_samples", "app_samples", "app_host_samples", "type_samples"}) {
            std::string sql = "DELETE FROM ";
            sql += t;
            sql += " WHERE res=86400 AND ts>=";
            sql += cut;
            CHECK(sqlite3_exec(s.handle(), sql.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK);
        }
    }

    const core::Cycle cycle = core::cycle_for(now, 1);
    core::HistoryDb p, f, l;
    CHECK(p.open(pruned) && f.open(fixture_db) && l.open(lagged));

    // Git's host, 3 days ago, is only in the hourly host rows once the minute
    // rows are pruned (2 days). Reading the minute tier alone loses it.
    CHECK(has_host(p.host_pairs_stitched(cycle.start, now, now), "github.com"));
    CHECK(!has_host(p.host_pairs_range(cycle.start, now, 60, now), "github.com"));

    // "This month" is the quota bar's number.
    CHECK(measured(p.iface_totals_stitched(cycle.start, now, now)) == p.quota(now).used);

    // Inside the minute tier the stitched read is the plain one.
    const auto stitched_apps = f.app_totals_stitched(cycle.start, now, now);
    const auto plain_apps = f.app_totals(bandsight::bucket_start(cycle.start, 60), now, 60);
    CHECK(stitched_apps.has_value() && plain_apps.has_value());
    if (stitched_apps && plain_apps) {
        CHECK(stitched_apps->size() == plain_apps->size());
        for (std::size_t i = 0; i < std::min(stitched_apps->size(), plain_apps->size()); ++i)
            CHECK((*stitched_apps)[i].id == (*plain_apps)[i].id &&
                  (*stitched_apps)[i].rx == (*plain_apps)[i].rx &&
                  (*stitched_apps)[i].tx == (*plain_apps)[i].tx);
    }

    // Rollup lag: 100 days on, the fixture's start is in the daily tier; days
    // the daily rollup has not written yet come from the hourly rows.
    const std::int64_t later = now + 100 * kDay;
    const auto first = f.first_sample_ts();
    CHECK(first == bandsight::bucket_start(now - 20 * kDay, 86400));
    const std::int64_t all_from = bandsight::bucket_start(first.value_or(0), 86400);
    const std::uint64_t full = type_sum(f.type_totals_range(all_from, now, 60, now));
    CHECK(full > 0);
    CHECK(type_sum(p.type_totals_stitched(all_from, now, later)) == full);
    CHECK(type_sum(l.type_totals_stitched(all_from, now, later)) == full);

    // The graph's points hold the same bytes as the headline: what the chart's
    // own tier has not rolled up yet (today, on a daily chart) comes from the
    // finer tiers, folded into its buckets - and the last bucket is today's.
    for (core::HistoryDb* db : {&p, &l}) {
        bool ok = false;
        const auto pts = db->series_stitched(86400, all_from, now, {2, 3}, &ok);
        std::uint64_t sum = 0;
        for (const auto& x : pts) sum += x.rx + x.tx;
        CHECK(ok);
        CHECK(sum == measured(p.iface_totals_stitched(all_from, now, now)));
        CHECK(!pts.empty() && pts.back().ts == bandsight::bucket_start(now, 86400));
    }
    {
        bool ok = false;
        std::uint64_t sum = 0;
        for (const auto& x : p.series_stitched(3600, cycle.start, now, {2, 3}, &ok)) sum += x.rx + x.tx;
        CHECK(ok && sum == p.quota(now).used);
    }

    // Interfaces and applications merged across daily, hourly and minute rows
    // are the same rows the minute tier alone gives, in the same order.
    {
        const auto ifs = p.iface_totals_stitched(all_from, now, later);
        const auto ifs_plain = f.iface_totals(all_from, now, 60);
        CHECK(ifs && ifs_plain && ifs->size() == ifs_plain->size());
        if (ifs && ifs_plain && ifs->size() == ifs_plain->size())
            for (std::size_t i = 0; i < ifs->size(); ++i)
                CHECK((*ifs)[i].name == (*ifs_plain)[i].name && (*ifs)[i].rx == (*ifs_plain)[i].rx &&
                      (*ifs)[i].tx == (*ifs_plain)[i].tx && (*ifs)[i].ids == (*ifs_plain)[i].ids);
        const auto as = p.app_totals_stitched(all_from, now, later);
        const auto as_plain = f.app_totals(all_from, now, 60);
        CHECK(as && as_plain && as->size() == as_plain->size());
        if (as && as_plain && as->size() == as_plain->size())
            for (std::size_t i = 0; i < as->size(); ++i)
                CHECK((*as)[i].id == (*as_plain)[i].id && (*as)[i].rx == (*as_plain)[i].rx);
    }

    // In the first hour of a billing cycle "This month" must still read the
    // minute rows the quota bar reads, not the live per-second ones.
    {
        const auto live = f.iface_totals_stitched(now - 600, now, now);
        const auto minutes = f.iface_totals_stitched(now - 600, now, now, 60);
        CHECK(measured(minutes) == measured(f.iface_totals(bandsight::bucket_start(now - 600, 60), now, 60)));
        CHECK(measured(live) > measured(minutes));   // the current minute, 10 s ago
    }

    // A read that fails says so: it must not pass for "this tier has no rows",
    // which would read a pruned tier instead and under-count.
    {
        core::HistoryDb closed;
        CHECK(!closed.tier_end(Table::Iface, 86400, all_from, now));
        const std::string bad = dir + "/bad.db";
        std::filesystem::copy_file(pruned, bad);
        sqlite3* raw = nullptr;
        sqlite3_open(bad.c_str(), &raw);
        sqlite3_exec(raw, "DROP TABLE type_samples", nullptr, nullptr, nullptr);
        core::HistoryDb b;
        CHECK(b.open(bad));
        const auto old_daemon = b.type_totals_stitched(all_from, now, later);
        CHECK(!old_daemon.collected && old_daemon.ok);          // no table: an old daemon
        sqlite3_exec(raw, "CREATE TABLE type_samples(x)", nullptr, nullptr, nullptr);
        const auto broken = b.type_totals_stitched(all_from, now, later);
        CHECK(broken.collected && !broken.ok && broken.totals.empty());
        CHECK(!b.last_query_error().empty());
        sqlite3_close(raw);
    }

    // A row written before the clock was set (1970) is not the first data.
    {
        const std::string skew = dir + "/skew.db";
        std::filesystem::copy_file(pruned, skew);
        sqlite3* raw = nullptr;
        sqlite3_open(skew.c_str(), &raw);
        sqlite3_exec(raw, "INSERT INTO iface_samples(res, ts, iface_id, rx, tx) VALUES(86400, 0, 2, 1, 1)",
                     nullptr, nullptr, nullptr);
        CHECK(sqlite3_changes(raw) == 1);
        sqlite3_close(raw);
        core::HistoryDb k;
        CHECK(k.open(skew));
        CHECK(k.first_sample_ts() == first);
    }

    // Where each tier's data ends: the day after its newest closed day, or the
    // start when it has none.
    CHECK(p.tier_end(Table::Iface, 86400, all_from, now) == bandsight::bucket_start(now, 86400));
    CHECK(p.tier_end(Table::Iface, 86400, now, now) == now);

    // A brand-new install: no first sample, and nothing fails.
    const std::string empty = dir + "/empty.db";
    {
        Store s(empty);
        s.migrate();
    }
    core::HistoryDb e;
    CHECK(e.open(empty));
    CHECK(!e.first_sample_ts());
    const auto none = e.iface_totals_stitched(cycle.start, now, now);
    CHECK(none.has_value());
    CHECK(measured(none) == 0);
}

void parsing() {
    CHECK(core::parse_u64("100000000000") == 100'000'000'000ull);
    CHECK(core::parse_u64(" 7 ") == 7u);
    CHECK(!core::parse_u64("-1") && !core::parse_u64("") && !core::parse_u64("1e9") &&
          !core::parse_u64("99999999999999999999"));
    CHECK(core::parse_i64("-5") == -5 && !core::parse_i64("5x"));
}

// What the reader's connections cost, seen from SQLite itself: every handle
// opened in this process reports the steps each statement took.
struct Cost {
    sqlite3* db = nullptr;
    std::int64_t steps = 0;
};
Cost g_cost;

int on_statement(unsigned, void*, void* stmt, void*) {
    g_cost.steps += sqlite3_stmt_status(static_cast<sqlite3_stmt*>(stmt), SQLITE_STMTSTATUS_VM_STEP, 1);
    return 0;
}

int on_open(sqlite3* db, char**, const void*) {
    g_cost.db = db;
    sqlite3_trace_v2(db, SQLITE_TRACE_PROFILE, on_statement, nullptr);
    return SQLITE_OK;
}

// Docker gives every container start a new veth, and each keeps its row, so a
// laptop collects thousands. The interface totals once read every sample of
// the period again for each of them.
void many_dead_interfaces(const std::string& dir) {
    const std::string path = dir + "/veths.db";
    {
        Store s(path);
        s.migrate();
        s.upsert_iface(2, "eth0", "physical");
        for (int i = 0; i < 1000; ++i) s.upsert_iface(100 + i, std::string("veth").append(std::to_string(i)), "virtual");
        for (int i = 0; i < 500; ++i) s.write_samples(kFixtureNow - i, {{2, 3, 1}}, {}, {}, {});
    }
    sqlite3_auto_extension(reinterpret_cast<void (*)()>(on_open));
    {
        core::HistoryDb db;
        CHECK(db.open(path));
        g_cost.steps = 0;
        const auto t = db.iface_totals(kFixtureNow - 1000, kFixtureNow, 1);
        CHECK(t && t->size() == 1002);
        if (t)
            for (const auto& i : *t) CHECK(i.rx == (i.name == "eth0" ? 1500u : 0u));
        // 1,000 interfaces and 500 samples: near their sum, not their product.
        CHECK(g_cost.steps > 0 && g_cost.steps < 100'000);
    }
    sqlite3_cancel_auto_extension(reinterpret_cast<void (*)()>(on_open));
}

// Sorting a month of hosts spilled megabytes to a temporary file at every
// refresh, all day long.
void sorts_stay_in_memory(const std::string& path) {
    sqlite3_auto_extension(reinterpret_cast<void (*)()>(on_open));
    {
        core::HistoryDb db;
        CHECK(db.open(path, core::HistoryDb::Check::None));   // as the GUI opens it
        int store = -1;
        sqlite3_exec(g_cost.db, "PRAGMA temp_store", [](void* out, int, char** v, char**) {
            *static_cast<int*>(out) = std::atoi(v[0]);
            return 0;
        }, &store, nullptr);
        CHECK(store == 2);
    }
    sqlite3_cancel_auto_extension(reinterpret_cast<void (*)()>(on_open));
}

}  // namespace

int main() {
    ::setenv("TZ", "UTC", 1);
    ::tzset();
    const std::string dir = std::filesystem::temp_directory_path() /
                            ("bandsight-history-db-" + std::to_string(::getpid()));
    std::filesystem::create_directories(dir);
    ::chmod(dir.c_str(), 0755);   // the unprivileged child must reach locked.db
    const std::string path = dir + "/fixture.db";
    fixture::write(path);

    queries(path);
    open_failures(dir);
    frames();
    parsing();
    tiers();
    stitched(dir);
    many_dead_interfaces(dir);
    sorts_stay_in_memory(path);

    std::filesystem::remove_all(dir);
    return g_failures == 0 ? 0 : 1;
}
