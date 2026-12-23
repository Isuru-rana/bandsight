// SPDX-License-Identifier: GPL-3.0-or-later
// Store's handling of the files it is pointed at. Group bandsight reads the
// database and never writes it. Before 0.8.0 the directory and the files were
// group-writable, so nothing in it may be followed as a symlink either.
#include <fcntl.h>
#include <grp.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

#include "check.h"
#include "core/history_db.h"
#include "store.h"

using namespace bandsight;

namespace {

std::string make_dir() {
    char tmpl[] = "/tmp/bandsight-test-store-XXXXXX";
    const char* d = ::mkdtemp(tmpl);
    return d ? d : "";
}

mode_t mode_of(const std::string& p) {
    struct stat st{};
    return ::stat(p.c_str(), &st) == 0 ? (st.st_mode & 07777) : 0;
}

off_t size_of(const std::string& p) {
    struct stat st{};
    return ::stat(p.c_str(), &st) == 0 ? st.st_size : -1;
}

void write_file(const std::string& p, const char* text, mode_t mode) {
    if (FILE* f = std::fopen(p.c_str(), "w")) {
        std::fputs(text, f);
        std::fclose(f);
    }
    ::chmod(p.c_str(), mode);
}

void remove_all(const std::string& dir) {
    for (const char* n : {"/db", "/db-wal", "/db-shm", "/db-journal", "/target", "/link.db", "/plain.db",
                          "/plain.db-wal", "/plain.db-shm"})
        ::unlink((dir + n).c_str());
    ::rmdir(dir.c_str());
}

// A database path that is a symlink is refused, and its target is untouched.
void db_symlink_refused() {
    const std::string dir = make_dir();
    CHECK(!dir.empty());
    write_file(dir + "/target", "not a database", 0600);
    CHECK(::symlink((dir + "/target").c_str(), (dir + "/link.db").c_str()) == 0);

    bool threw = false;
    try {
        Store s(dir + "/link.db");
    } catch (const std::exception&) {
        threw = true;
    }
    CHECK(threw);
    CHECK(mode_of(dir + "/target") == 0600);
    CHECK(size_of(dir + "/target") == 14);
    remove_all(dir);
}

// A planted sidecar symlink does not get its target chmodded.
void sidecar_symlink_not_chmodded() {
    const std::string dir = make_dir();
    CHECK(!dir.empty());
    {
        Store s(dir + "/db");   // a real database first
        s.migrate();
    }
    ::unlink((dir + "/db-wal").c_str());
    ::unlink((dir + "/db-shm").c_str());
    write_file(dir + "/target", "secret", 0600);
    CHECK(::symlink((dir + "/target").c_str(), (dir + "/db-wal").c_str()) == 0);

    bool threw = false;
    try {
        Store s(dir + "/db");
    } catch (const std::exception&) {
        threw = true;
    }
    CHECK(threw);
    CHECK(mode_of(dir + "/target") == 0600);
    CHECK(size_of(dir + "/target") == 6);
    remove_all(dir);
}

// The database and its sidecars are group readable and not group writable,
// also when an older daemon left them 0660.
void files_are_0640() {
    const std::string dir = make_dir();
    CHECK(!dir.empty());
    write_file(dir + "/plain.db", "", 0660);
    {
        Store s(dir + "/plain.db");
        s.migrate();
        CHECK(s.schema_version() == 3);
        for (const char* n : {"/plain.db", "/plain.db-wal", "/plain.db-shm"})
            ::chmod((dir + n).c_str(), 0660);
        Store again(dir + "/plain.db");
        for (const char* n : {"/plain.db", "/plain.db-wal", "/plain.db-shm"})
            CHECK(mode_of(dir + n) == 0640);
    }
    remove_all(dir);
}

// What a group member gets: the directory and the files readable, neither
// writable. Reads the cap through the GUI's own reader, as another user when
// the test runs as root (root ignores file modes). 1 = read, 0 = not.
int member_reads(const std::string& dir, const std::string& want) {
    for (const char* n : {"/db", "/db-wal", "/db-shm"}) ::chmod((dir + n).c_str(), 0444);
    ::chmod(dir.c_str(), 0555);
    const pid_t pid = ::fork();
    if (pid == 0) {
        if (::geteuid() == 0 &&
            (::setgroups(0, nullptr) != 0 || ::setgid(65534) != 0 || ::setuid(65534) != 0))
            ::_exit(3);
        core::HistoryDb d;
        ::_exit(d.open(dir + "/db") && d.config_value("cap_bytes") == want ? 1 : 0);
    }
    int status = 0;
    ::waitpid(pid, &status, 0);
    ::chmod(dir.c_str(), 0755);
    for (const char* n : {"/db", "/db-wal", "/db-shm"}) ::chmod((dir + n).c_str(), 0640);
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

// History stays readable without write access to anything: while the daemon
// runs, after it stopped, and after it was killed with rows only in the WAL.
void members_read_without_writing() {
    const std::string dir = make_dir();
    CHECK(!dir.empty());
    {
        Store s(dir + "/db");
        s.migrate();
        s.set_config("cap_bytes", "1");
        CHECK(member_reads(dir, "1") == 1);
        s.set_config("cap_bytes", "2");
        CHECK(member_reads(dir, "2") == 1);
    }
    CHECK(member_reads(dir, "2") == 1);
    CHECK(size_of(dir + "/db-wal") == 0);   // checkpointed, not left at full size

    const pid_t pid = ::fork();
    if (pid == 0) {
        Store s(dir + "/db");
        s.set_config("cap_bytes", "3");
        ::_exit(0);   // no destructor: a crash
    }
    int status = 0;
    ::waitpid(pid, &status, 0);
    CHECK(size_of(dir + "/db-wal") > 0);
    CHECK(member_reads(dir, "3") == 1);
    remove_all(dir);
}

// Files another user owns, from when the directory was group-writable: their
// owner could undo any chmod, so the daemon works from its own copies, with
// nothing lost. Needs root, to give files away.
void files_of_other_users_are_replaced() {
    if (::geteuid() != 0) {
        std::fprintf(stderr, "files_of_other_users_are_replaced: skipped, needs root\n");
        return;
    }
    const auto uid_of = [](const std::string& p) {
        struct stat st{};
        return ::lstat(p.c_str(), &st) == 0 ? static_cast<long>(st.st_uid) : -1L;
    };
    // Each set of files given away, and all of them.
    for (const std::vector<const char*>& given :
         std::vector<std::vector<const char*>>{{"/db"}, {"/db-wal"}, {"/db-shm"},
                                               {"/db", "/db-wal", "/db-shm"}}) {
        const std::string dir = make_dir();
        CHECK(!dir.empty());
        const pid_t pid = ::fork();
        if (pid == 0) {
            Store s(dir + "/db");
            s.migrate();
            s.set_config("cap_bytes", "7");
            ::_exit(0);   // no destructor: the row is only in the WAL
        }
        ::waitpid(pid, nullptr, 0);
        CHECK(size_of(dir + "/db-wal") > 0);
        for (const char* n : given) {
            CHECK(::chown((dir + n).c_str(), 65534, 0) == 0);
            CHECK(::chmod((dir + n).c_str(), 0660) == 0);
        }
        const int held = ::open((dir + given[0]).c_str(), O_RDWR);   // still open for writing
        {
            Store s(dir + "/db");
            s.migrate();
            CHECK(s.get_config("cap_bytes", "0") == "7");
            for (const char* n : {"/db", "/db-wal", "/db-shm"}) {
                CHECK(uid_of(dir + n) == 0);
                CHECK(mode_of(dir + n) == 0640);
            }
            struct stat old{}, now{};
            CHECK(::fstat(held, &old) == 0 && ::stat((dir + given[0]).c_str(), &now) == 0);
            CHECK(old.st_ino != now.st_ino);
        }
        ::close(held);
        int left = 0;
        for ([[maybe_unused]] const auto& e : std::filesystem::directory_iterator(dir)) ++left;
        CHECK(left == 3);   // no working copy stays behind
        remove_all(dir);
    }
}

// A rollback journal of another user is dropped, not played back. The daemon
// uses WAL and leaves none, and SQLite would write its pages into the database.
void journal_of_another_user_is_dropped() {
    if (::geteuid() != 0) {
        std::fprintf(stderr, "journal_of_another_user_is_dropped: skipped, needs root\n");
        return;
    }
    const std::string dir = make_dir();
    CHECK(!dir.empty());
    {
        Store s(dir + "/db");
        s.migrate();
        s.set_config("cap_bytes", "7");
    }
    const pid_t pid = ::fork();
    if (pid == 0) {   // the database says 8, and the journal would undo that
        sqlite3* raw = nullptr;
        sqlite3_open((dir + "/db").c_str(), &raw);
        sqlite3_exec(raw, "PRAGMA journal_mode=DELETE; BEGIN IMMEDIATE; "
                          "UPDATE config SET value='8' WHERE key='cap_bytes'",
                     nullptr, nullptr, nullptr);
        sqlite3_db_cacheflush(raw);
        ::_exit(0);
    }
    ::waitpid(pid, nullptr, 0);
    CHECK(size_of(dir + "/db-journal") > 0);
    CHECK(::chown((dir + "/db-journal").c_str(), 65534, 65534) == 0);
    {
        Store s(dir + "/db");
        s.migrate();
        CHECK(s.get_config("cap_bytes", "0") == "8");
    }
    CHECK(size_of(dir + "/db-journal") == -1);
    remove_all(dir);
}

// A GUI left open across a daemon restart, which is every package upgrade: it
// opened the files while no daemon ran, and must still see what the new one
// writes. The reader is a process of its own, asked over a pipe.
void open_reader_survives_a_restart() {
    const std::string dir = make_dir();
    CHECK(!dir.empty());
    {
        Store s(dir + "/db");
        s.migrate();
        s.set_config("cap_bytes", "1");
    }
    for (const char* n : {"/db", "/db-wal", "/db-shm"}) ::chmod((dir + n).c_str(), 0444);
    ::chmod(dir.c_str(), 0755);
    int ask[2], tell[2];
    CHECK(::pipe(ask) == 0 && ::pipe(tell) == 0);
    const pid_t pid = ::fork();
    if (pid == 0) {
        ::close(ask[1]);
        // As root: another user, still in the files' group.
        if (::geteuid() == 0 && (::setgroups(0, nullptr) != 0 || ::setuid(65534) != 0)) ::_exit(3);
        core::HistoryDb d;
        d.open(dir + "/db");
        char c;
        while (::read(ask[0], &c, 1) == 1) {
            const std::string v = d.config_value("cap_bytes").value_or("?");
            if (::write(tell[1], v.data(), 1) != 1) break;
        }
        ::_exit(0);
    }
    ::close(ask[0]);
    const auto read_cap = [&] {
        char c = '!';
        return ::write(ask[1], "?", 1) == 1 && ::read(tell[0], &c, 1) == 1 ? c : '!';
    };
    CHECK(read_cap() == '1');
    for (const char* n : {"/db", "/db-wal", "/db-shm"}) ::chmod((dir + n).c_str(), 0640);
    for (const char* cap : {"2", "3"}) {   // two restarts
        Store s(dir + "/db");
        s.migrate();
        s.set_config("cap_bytes", cap);
        CHECK(read_cap() == cap[0]);
        s.upsert_app("/bin/x", "x", "");
        CHECK(read_cap() == cap[0]);
    }
    CHECK(read_cap() == '3');
    ::close(ask[1]);
    ::close(tell[0]);
    ::close(tell[1]);
    ::waitpid(pid, nullptr, 0);
    remove_all(dir);
}

// The daemon's schema has no triggers; one that is in the file never runs.
void triggers_do_not_run() {
    const std::string dir = make_dir();
    CHECK(!dir.empty());
    {
        Store s(dir + "/db");
        s.migrate();
        s.upsert_iface(2, "eth0", "physical");
    }
    sqlite3* raw = nullptr;
    CHECK(sqlite3_open((dir + "/db").c_str(), &raw) == SQLITE_OK);
    CHECK(sqlite3_exec(raw, "CREATE TRIGGER t AFTER INSERT ON iface_samples BEGIN "
                            "INSERT INTO config VALUES('ran', '1'); END",
                       nullptr, nullptr, nullptr) == SQLITE_OK);
    sqlite3_close(raw);
    Store s(dir + "/db");
    s.migrate();
    s.write_samples(1700000000, {{2, 10, 20}}, {}, {}, {});
    CHECK(s.get_config("ran", "no") == "no");
    remove_all(dir);
}

}  // namespace

int main() {
    db_symlink_refused();
    sidecar_symlink_not_chmodded();
    files_are_0640();
    members_read_without_writing();
    files_of_other_users_are_replaced();
    journal_of_another_user_is_dropped();
    open_reader_survives_a_restart();
    triggers_do_not_run();
    if (g_failures) std::fprintf(stderr, "%d check(s) failed\n", g_failures);
    else std::printf("test_store: all checks passed\n");
    return g_failures ? 1 : 0;
}
