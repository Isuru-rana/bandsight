// SPDX-License-Identifier: GPL-3.0-or-later
#include "store.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <stdexcept>

#include "time_buckets.h"

namespace bandsight {
namespace {

// v2: dropped the UNIQUE constraint on ifaces.name. The ifindex (id) is the
// real key; interface names are not unique over time (wg-quick down/up,
// tailscaled restart, docker0 recreation, a USB tether replug all reuse a
// name at a new ifindex), and upsert_iface only handles ON CONFLICT(id). A
// name collision on the old schema aborted the insert and crashed the daemon.
//
// v3: app_host_samples gained iface_id, so host bytes obey the same accounting
// rule (only physical and wifi interfaces count) as every other total.
//
// Not a version bump: type_samples (bytes per interface, protocol and service
// port, for the Traffic type column) is a new table and nothing else changes,
// so it is created by kSchema's IF NOT EXISTS on any v3 database. A daemon
// that predates it ignores the table, and rolling back a package keeps
// working; a version bump would have made every older daemon refuse the file
// (the check at the end of migrate()).
//
// Future idea, not implemented: store a separate "min_reader_version" next to
// schema_version. A change that older readers can safely ignore (a new table,
// a new nullable column) raises schema_version only; one they would misread
// raises min_reader_version too, and a daemon refuses a database only when
// min_reader_version is above what it understands. Additive changes would then
// never block a downgrade.
constexpr int kSchemaVersion = 3;

const char* kSchema = R"SQL(
CREATE TABLE IF NOT EXISTS apps(
  id INTEGER PRIMARY KEY,
  exe TEXT NOT NULL UNIQUE,
  name TEXT,
  cgroup_hint TEXT
);
CREATE TABLE IF NOT EXISTS ifaces(
  id INTEGER PRIMARY KEY,
  name TEXT NOT NULL,
  kind TEXT NOT NULL
);
CREATE TABLE IF NOT EXISTS hosts(
  id INTEGER PRIMARY KEY,
  ip TEXT NOT NULL UNIQUE,
  hostname TEXT,
  first_seen INTEGER,
  last_seen INTEGER
);
CREATE TABLE IF NOT EXISTS app_samples(
  res INTEGER NOT NULL,
  ts INTEGER NOT NULL,
  app_id INTEGER NOT NULL REFERENCES apps(id),
  iface_id INTEGER NOT NULL REFERENCES ifaces(id),
  rx INTEGER NOT NULL,
  tx INTEGER NOT NULL,
  PRIMARY KEY(res, ts, app_id, iface_id)
) WITHOUT ROWID;
CREATE TABLE IF NOT EXISTS iface_samples(
  res INTEGER NOT NULL,
  ts INTEGER NOT NULL,
  iface_id INTEGER NOT NULL REFERENCES ifaces(id),
  rx INTEGER NOT NULL,
  tx INTEGER NOT NULL,
  PRIMARY KEY(res, ts, iface_id)
) WITHOUT ROWID;
CREATE TABLE IF NOT EXISTS app_host_samples(
  res INTEGER NOT NULL,
  ts INTEGER NOT NULL,
  app_id INTEGER NOT NULL REFERENCES apps(id),
  iface_id INTEGER NOT NULL REFERENCES ifaces(id),
  host_id INTEGER NOT NULL REFERENCES hosts(id),
  rx INTEGER NOT NULL,
  tx INTEGER NOT NULL,
  PRIMARY KEY(res, ts, app_id, iface_id, host_id)
) WITHOUT ROWID;
CREATE TABLE IF NOT EXISTS type_samples(
  res INTEGER NOT NULL,
  ts INTEGER NOT NULL,
  iface_id INTEGER NOT NULL REFERENCES ifaces(id),
  proto INTEGER NOT NULL,
  port INTEGER NOT NULL,
  rx INTEGER NOT NULL,
  tx INTEGER NOT NULL,
  PRIMARY KEY(res, ts, iface_id, proto, port)
) WITHOUT ROWID;
CREATE TABLE IF NOT EXISTS rollup_state(res INTEGER PRIMARY KEY, last_ts INTEGER NOT NULL);
CREATE TABLE IF NOT EXISTS config(key TEXT PRIMARY KEY, value TEXT NOT NULL);
)SQL";

[[noreturn]] void fail(const std::string& what, const std::string& path) {
    const std::string why = std::strerror(errno);
    throw std::runtime_error("Store: " + what + " " + path + ": " + why);
}

// Replaces the file at path with a copy of it that this user owns. The copy is
// complete before it takes the name, so a stop at any point leaves one or the
// other, and they are the same bytes.
void replace_with_own_copy(const std::string& path) {
    const std::string copy = path + ".new";
    const int in = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (in < 0) fail("cannot take over", path);
    ::unlink(copy.c_str());   // from a run that was stopped here
    const int out = ::open(copy.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0640);
    bool ok = out >= 0;
    char buf[65536];
    ssize_t n = 0;
    while (ok && (n = ::read(in, buf, sizeof(buf))) > 0) ok = ::write(out, buf, n) == n;
    ok = ok && n == 0 && ::fsync(out) == 0 && ::rename(copy.c_str(), path.c_str()) == 0;
    const int err = errno;
    ::close(in);
    if (out >= 0) ::close(out);
    if (!ok) {
        ::unlink(copy.c_str());
        errno = err;
        fail("cannot take over", path);
    }
}

// Before 0.8.0 group members could create files in the state directory, and a
// GUI opened while no daemon ran did: it left a -wal and -shm of its own. The
// owner of a file can always change its mode back, and the daemon may not even
// be allowed to open it, so it works only from files it owns.
//
// Its own files stay in place even if they were group-writable: a running GUI
// does not reopen the database, and would show old history from then on.
void own_files(const std::string& path) {
    for (const char* suffix : {"-journal", "-wal", "", "-shm"}) {
        const std::string p = path + suffix;
        struct stat st{};
        if (::lstat(p.c_str(), &st) != 0) {
            if (errno == ENOENT) continue;
            fail("cannot read", p);
        }
        // Anything but a regular file is refused further on.
        if (st.st_uid == ::geteuid() || !S_ISREG(st.st_mode)) continue;
        // SQLite rebuilds the -shm from the -wal, and an empty -wal holds nothing.
        // A -journal is not the daemon's, which uses WAL, and SQLite would play
        // it back into the database.
        const bool disposable = std::strcmp(suffix, "-shm") == 0 ||
                                std::strcmp(suffix, "-journal") == 0 ||
                                (std::strcmp(suffix, "-wal") == 0 && st.st_size == 0);
        if (!disposable) replace_with_own_copy(p);
        else if (::unlink(p.c_str()) != 0) fail("cannot replace", p);
        std::fprintf(stderr, "bandsightd: %s belonged to uid %u; replaced it\n", p.c_str(),
                     static_cast<unsigned>(st.st_uid));
    }
}

}  // namespace

Store::Store(const std::string& path) {
    if (path != ":memory:") own_files(path);
    // NOFOLLOW: before 0.8.0 the state directory was writable by group
    // bandsight, so a member could have replaced the database with a symlink,
    // and the root daemon would create or rewrite whatever file it points at.
    if (sqlite3_open_v2(path.c_str(), &db_,
                        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOFOLLOW,
                        nullptr) != SQLITE_OK) {
        const std::string msg = db_ ? sqlite3_errmsg(db_) : "open failed";
        sqlite3_close(db_);
        throw std::runtime_error("Store: " + msg);
    }
    // Group members (the GUI) read, and only read: their changes go through the
    // control socket and its set_config allowlist, never straight into a file
    // this root process works from. SQLite creates sidecars with the db file's
    // mode, so fixing the db here covers fresh files; the explicit sidecar
    // chmods heal databases an older daemon left behind. ENOENT on a sidecar is
    // expected (they appear lazily, on first write). Any other failure is fatal:
    // running on would leave the file writable by the group.
    //
    // Never through a symlink, which would change some other file's mode. One
    // is refused here (EOPNOTSUPP), and SQLite refuses to use one as well.
    if (path != ":memory:") {
        for (const std::string& p : {path, path + "-wal", path + "-shm"}) {
            if (::fchmodat(AT_FDCWD, p.c_str(), 0640, AT_SYMLINK_NOFOLLOW) != 0 &&
                errno != ENOENT) {
                const int err = errno;
                sqlite3_close(db_);
                errno = err;
                fail("cannot set mode 0640 on", p);
            }
        }
    }
    // A reader that can write nothing cannot create the -wal and -shm files it
    // needs, so a clean stop must leave them. Otherwise closing the last
    // connection deletes them, and history is unreadable until the next start.
    // The size limit is what empties the -wal on that close.
    int keep_wal = 1;
    sqlite3_file_control(db_, "main", SQLITE_FCNTL_PERSIST_WAL, &keep_wal);
    exec("PRAGMA journal_size_limit=8388608");
    // The daemon's schema has no triggers and no views, so none may run.
    sqlite3_db_config(db_, SQLITE_DBCONFIG_ENABLE_TRIGGER, 0, static_cast<int*>(nullptr));
    sqlite3_db_config(db_, SQLITE_DBCONFIG_ENABLE_VIEW, 0, static_cast<int*>(nullptr));
    sqlite3_db_config(db_, SQLITE_DBCONFIG_TRUSTED_SCHEMA, 0, static_cast<int*>(nullptr));
    // auto_vacuum only takes effect on a database with no tables yet, so it
    // must run before migrate() creates the schema. incremental_vacuum (run
    // daily alongside the rollup, see rollup.cpp) is a silent no-op without
    // this having been set here first.
    exec("PRAGMA auto_vacuum=INCREMENTAL");
    // WAL is a no-op for :memory: but harmless. foreign_keys is per-connection and
    // must be set here, not in the schema.
    exec("PRAGMA journal_mode=WAL");
    exec("PRAGMA synchronous=NORMAL");
    exec("PRAGMA foreign_keys=ON");
}

Store::~Store() { sqlite3_close(db_); }

void Store::exec(const std::string& sql) {
    char* err = nullptr;
    if (sqlite3_exec(db_, sql.c_str(), nullptr, nullptr, &err) != SQLITE_OK) {
        const std::string msg = err ? err : "exec failed";
        sqlite3_free(err);
        throw std::runtime_error("Store::exec: " + msg + " [" + sql + "]");
    }
}

void Store::migrate() {
    exec("BEGIN");
    exec(kSchema);
    exec("INSERT OR IGNORE INTO ifaces(id, name, kind) VALUES(0, 'unknown', 'unknown')");
    exec("INSERT OR IGNORE INTO ifaces(id, name, kind) VALUES(" +
         std::to_string(kIfaceOtherNetns) + ", 'other-netns', 'virtual')");
    exec("INSERT OR IGNORE INTO config(key, value) VALUES('schema_version', '" +
         std::to_string(kSchemaVersion) + "')");
    exec("COMMIT");

    // v2 -> v3. app_host_samples gained iface_id. No daemon before v3 ever wrote
    // that table, so it is dropped and recreated rather than copied: there is
    // nothing in it to preserve, and every other table is untouched.
    if (schema_version() == 2) {
        exec("BEGIN");
        exec("DROP TABLE app_host_samples");
        exec(kSchema);   // IF NOT EXISTS: recreates only what is missing
        exec("UPDATE config SET value='3' WHERE key='schema_version'");
        exec("COMMIT");
    }

    // INSERT OR IGNORE above means an existing database keeps whatever version
    // it already had, so a mismatch reaches this point silently and only shows
    // up later as an obscure failure - a v1 database still carries the UNIQUE
    // index on ifaces.name and crash-loops the daemon on an interface rename
    // (C1 residual).
    //
    // No migration is written, deliberately: v1 was never deployed and nothing
    // in the wild carries it, so a table rebuild here would be speculative code
    // that has never run against a real database of the shape it claims to fix.
    // What IS written is the refusal, because it costs ten lines and turns a
    // crash into a sentence. The same check catches the opposite case, which
    // will certainly happen one day: a database written by a NEWER daemon, whose
    // tables this build does not understand.
    const int found = schema_version();
    if (found != kSchemaVersion) {
        throw std::runtime_error(
            "database schema is version " + std::to_string(found) + ", but this "
            "build of bandsightd expects version " + std::to_string(kSchemaVersion) +
            ". No migration exists between them. Move the file aside to start a "
            "fresh database (the history in it will be lost), or run a build that "
            "matches it.");
    }
}

int Store::schema_version() {
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT value FROM config WHERE key='schema_version'", -1,
                           &st, nullptr) != SQLITE_OK) {
        return 0;
    }
    int version = 0;
    if (sqlite3_step(st) == SQLITE_ROW) version = sqlite3_column_int(st, 0);
    sqlite3_finalize(st);
    return version;
}

std::int64_t Store::upsert_app(const std::string& exe, const std::string& name,
                               const std::string& cgroup_hint) {
    sqlite3_stmt* st = nullptr;
    const char* sql =
        "INSERT INTO apps(exe, name, cgroup_hint) VALUES(?,?,?) "
        "ON CONFLICT(exe) DO UPDATE SET name=excluded.name, cgroup_hint=excluded.cgroup_hint "
        "RETURNING id";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) {
        throw std::runtime_error("upsert_app prepare");
    }
    sqlite3_bind_text(st, 1, exe.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 3, cgroup_hint.c_str(), -1, SQLITE_TRANSIENT);
    std::int64_t id = 0;
    if (sqlite3_step(st) == SQLITE_ROW) id = sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);
    if (id == 0) throw std::runtime_error("upsert_app returned no id");
    return id;
}

std::string Store::get_config(const std::string& key, const std::string& fallback) {
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT value FROM config WHERE key=?", -1, &st,
                           nullptr) != SQLITE_OK) {
        return fallback;
    }
    sqlite3_bind_text(st, 1, key.c_str(), -1, SQLITE_TRANSIENT);
    std::string out = fallback;
    if (sqlite3_step(st) == SQLITE_ROW) {
        const unsigned char* v = sqlite3_column_text(st, 0);
        if (v) out = reinterpret_cast<const char*>(v);
    }
    sqlite3_finalize(st);
    return out;
}

void Store::set_config(const std::string& key, const std::string& value) {
    sqlite3_stmt* st = nullptr;
    const char* sql =
        "INSERT INTO config(key, value) VALUES(?,?) "
        "ON CONFLICT(key) DO UPDATE SET value=excluded.value";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) {
        throw std::runtime_error("set_config prepare");
    }
    sqlite3_bind_text(st, 1, key.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, value.c_str(), -1, SQLITE_TRANSIENT);
    // The caller reports success to the GUI on return, so a write that did not
    // happen (SQLITE_BUSY, SQLITE_FULL) must throw rather than read as "ok".
    if (sqlite3_step(st) != SQLITE_DONE) {
        const std::string msg = sqlite3_errmsg(db_);
        sqlite3_finalize(st);
        throw std::runtime_error("set_config step: " + msg);
    }
    sqlite3_finalize(st);
}

void Store::set_hostnames(const std::vector<IpName>& names) {
    if (names.empty()) return;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "UPDATE hosts SET hostname=?2 WHERE ip=?1 AND hostname IS NOT ?2",
            -1, &st, nullptr) != SQLITE_OK) {
        throw std::runtime_error("set_hostnames prepare");
    }
    // Same shape as write_samples, for the same reasons: every path finalizes
    // the statement, COMMIT is inside the guard so a failed one cannot leave a
    // transaction open for the next tick's BEGIN, and a ROLLBACK that fails
    // because SQLite already rolled back must not replace the real error.
    try {
        exec("BEGIN");
        for (const auto& n : names) {
            sqlite3_reset(st);
            sqlite3_bind_text(st, 1, n.ip.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 2, n.name.c_str(), -1, SQLITE_TRANSIENT);
            if (sqlite3_step(st) != SQLITE_DONE)
                throw std::runtime_error(std::string("set_hostnames step: ") +
                                         sqlite3_errmsg(db_));
        }
        sqlite3_finalize(st);
        st = nullptr;
        exec("COMMIT");
    } catch (...) {
        sqlite3_finalize(st);   // a no-op on nullptr
        if (!sqlite3_get_autocommit(db_)) {
            try {
                exec("ROLLBACK");
            } catch (const std::exception& rollback_failed) {
                std::fprintf(stderr, "bandsightd: rollback after a failed name write also "
                                     "failed (%s); reporting the original error\n",
                             rollback_failed.what());
            }
        }
        throw;
    }
}

void Store::upsert_iface(int ifindex, const std::string& name, const std::string& kind) {
    sqlite3_stmt* st = nullptr;
    const char* sql =
        "INSERT INTO ifaces(id, name, kind) VALUES(?,?,?) "
        "ON CONFLICT(id) DO UPDATE SET name=excluded.name, kind=excluded.kind";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) {
        throw std::runtime_error("upsert_iface prepare");
    }
    sqlite3_bind_int(st, 1, ifindex);
    sqlite3_bind_text(st, 2, name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 3, kind.c_str(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(st) != SQLITE_DONE) {
        sqlite3_finalize(st);
        throw std::runtime_error("upsert_iface step");
    }
    sqlite3_finalize(st);
}

void Store::write_samples(std::int64_t ts, const std::vector<IfaceDelta>& ifaces,
                          const std::vector<AppDelta>& apps,
                          const std::vector<HostDelta>& hosts,
                          const std::vector<TypeDelta>& types) {
    exec("BEGIN");
    try {
        sqlite3_stmt* si = nullptr;
        if (sqlite3_prepare_v2(db_,
                "INSERT INTO iface_samples(res,ts,iface_id,rx,tx) VALUES(1,?,?,?,?) "
                "ON CONFLICT(res,ts,iface_id) DO UPDATE SET rx=rx+excluded.rx, tx=tx+excluded.tx",
                -1, &si, nullptr) != SQLITE_OK) {
            // sqlite3_prepare_v2 guarantees *si is null on failure, so there is
            // nothing to finalize here; a leaked statement is impossible on this path.
            throw std::runtime_error("iface_samples prepare");
        }
        for (const auto& d : ifaces) {
            sqlite3_reset(si);
            sqlite3_bind_int64(si, 1, ts);
            sqlite3_bind_int(si, 2, d.ifindex);
            sqlite3_bind_int64(si, 3, static_cast<sqlite3_int64>(d.rx));
            sqlite3_bind_int64(si, 4, static_cast<sqlite3_int64>(d.tx));
            if (sqlite3_step(si) != SQLITE_DONE) {
                sqlite3_finalize(si);
                throw std::runtime_error("iface_samples insert");
            }
        }
        sqlite3_finalize(si);

        sqlite3_stmt* sa = nullptr;
        if (sqlite3_prepare_v2(db_,
                "INSERT INTO app_samples(res,ts,app_id,iface_id,rx,tx) VALUES(1,?,?,?,?,?) "
                "ON CONFLICT(res,ts,app_id,iface_id) DO UPDATE SET rx=rx+excluded.rx, tx=tx+excluded.tx",
                -1, &sa, nullptr) != SQLITE_OK) {
            throw std::runtime_error("app_samples prepare");
        }
        for (const auto& d : apps) {
            sqlite3_reset(sa);
            sqlite3_bind_int64(sa, 1, ts);
            sqlite3_bind_int64(sa, 2, d.app_id);
            sqlite3_bind_int(sa, 3, d.ifindex);
            sqlite3_bind_int64(sa, 4, static_cast<sqlite3_int64>(d.rx));
            sqlite3_bind_int64(sa, 5, static_cast<sqlite3_int64>(d.tx));
            if (sqlite3_step(sa) != SQLITE_DONE) {
                sqlite3_finalize(sa);
                throw std::runtime_error("app_samples insert");
            }
        }
        sqlite3_finalize(sa);

        if (!hosts.empty()) {
            sqlite3_stmt* sh = nullptr;
            if (sqlite3_prepare_v2(db_,
                    "INSERT INTO hosts(ip, first_seen, last_seen) VALUES(?,?,?) "
                    "ON CONFLICT(ip) DO UPDATE SET last_seen=excluded.last_seen RETURNING id",
                    -1, &sh, nullptr) != SQLITE_OK) {
                throw std::runtime_error("hosts prepare");
            }
            sqlite3_stmt* ss = nullptr;
            if (sqlite3_prepare_v2(db_,
                    "INSERT INTO app_host_samples(res,ts,app_id,iface_id,host_id,rx,tx) "
                    "VALUES(60,?,?,?,?,?,?) "
                    "ON CONFLICT(res,ts,app_id,iface_id,host_id) "
                    "DO UPDATE SET rx=rx+excluded.rx, tx=tx+excluded.tx",
                    -1, &ss, nullptr) != SQLITE_OK) {
                sqlite3_finalize(sh);
                throw std::runtime_error("app_host_samples prepare");
            }
            const std::int64_t minute = bucket_start(ts, kRes1m);
            for (const auto& h : hosts) {
                sqlite3_reset(sh);
                sqlite3_bind_text(sh, 1, h.ip.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_int64(sh, 2, ts);
                sqlite3_bind_int64(sh, 3, ts);
                std::int64_t host_id = 0;
                if (sqlite3_step(sh) == SQLITE_ROW) host_id = sqlite3_column_int64(sh, 0);
                sqlite3_reset(sh);   // RETURNING: finish the statement before reuse
                if (host_id == 0) {
                    sqlite3_finalize(sh);
                    sqlite3_finalize(ss);
                    throw std::runtime_error("hosts upsert returned no id");
                }
                sqlite3_reset(ss);
                sqlite3_bind_int64(ss, 1, minute);
                sqlite3_bind_int64(ss, 2, h.app_id);
                sqlite3_bind_int(ss, 3, h.ifindex);
                sqlite3_bind_int64(ss, 4, host_id);
                sqlite3_bind_int64(ss, 5, static_cast<sqlite3_int64>(h.rx));
                sqlite3_bind_int64(ss, 6, static_cast<sqlite3_int64>(h.tx));
                if (sqlite3_step(ss) != SQLITE_DONE) {
                    sqlite3_finalize(sh);
                    sqlite3_finalize(ss);
                    throw std::runtime_error("app_host_samples insert");
                }
            }
            sqlite3_finalize(sh);
            sqlite3_finalize(ss);
        }

        if (!types.empty()) {
            sqlite3_stmt* st = nullptr;
            if (sqlite3_prepare_v2(db_,
                    "INSERT INTO type_samples(res,ts,iface_id,proto,port,rx,tx) "
                    "VALUES(60,?,?,?,?,?,?) "
                    "ON CONFLICT(res,ts,iface_id,proto,port) "
                    "DO UPDATE SET rx=rx+excluded.rx, tx=tx+excluded.tx",
                    -1, &st, nullptr) != SQLITE_OK) {
                throw std::runtime_error("type_samples prepare");
            }
            const std::int64_t minute = bucket_start(ts, kRes1m);
            for (const auto& t : types) {
                sqlite3_reset(st);
                sqlite3_bind_int64(st, 1, minute);
                sqlite3_bind_int(st, 2, t.ifindex);
                sqlite3_bind_int(st, 3, t.proto);
                sqlite3_bind_int(st, 4, t.port);
                sqlite3_bind_int64(st, 5, static_cast<sqlite3_int64>(t.rx));
                sqlite3_bind_int64(st, 6, static_cast<sqlite3_int64>(t.tx));
                if (sqlite3_step(st) != SQLITE_DONE) {
                    sqlite3_finalize(st);
                    throw std::runtime_error("type_samples insert");
                }
            }
            sqlite3_finalize(st);
            // The exact second recording began. The GUI cannot derive it from
            // the rows: hourly and daily rows are stamped with the start of
            // their bucket, up to a day before the first byte.
            if (!types_since_set_)
                exec("INSERT OR IGNORE INTO config(key, value) VALUES('types_since', '" +
                     std::to_string(ts) + "')");
        }
    } catch (...) {
        // SQLite auto-rolls-back on SQLITE_FULL, so this ROLLBACK then fails
        // with "no transaction is active" - and THAT became the reported error,
        // masking the disk-full that actually caused it (C4 residual). The
        // original exception is what the caller needs.
        try {
            exec("ROLLBACK");
        } catch (const std::exception& rollback_failed) {
            std::fprintf(stderr, "bandsightd: rollback after a failed write also "
                                 "failed (%s); reporting the original error\n",
                         rollback_failed.what());
        }
        throw;
    }
    exec("COMMIT");
    if (!types.empty()) types_since_set_ = true;
}

}  // namespace bandsight
