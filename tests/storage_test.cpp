#include "arc.hpp"
#include "archive.hpp"
#include <sqlite3.h>
#include <algorithm>
#include <atomic>
#include <barrier>
#include <cstdio>
#include <cstdlib>
#include <future>
#include <iostream>
#include <numeric>
#include <random>
#include <thread>

using namespace archive;
namespace
{
void expect(bool value, const char *reason)
{
    if (!value)
        throw std::runtime_error(reason);
}
std::string key(int n)
{
    char b[32];
    std::snprintf(b, sizeof(b), "case:%08d", n);
    return b;
}
int64_t number(const std::filesystem::path &path, const char *sql)
{
    sqlite3 *db = nullptr;
    expect(sqlite3_open(path.string().c_str(), &db) == SQLITE_OK, "open metrics");
    sqlite3_stmt *q = nullptr;
    expect(sqlite3_prepare_v2(db, sql, -1, &q, nullptr) == SQLITE_OK, "prepare metrics");
    expect(sqlite3_step(q) == SQLITE_ROW, "read metrics");
    auto n = sqlite3_column_int64(q, 0);
    sqlite3_finalize(q);
    sqlite3_close(db);
    return n;
}
void arc_test()
{
    Arc<int, int> cache(2);
    int reads = 0;
    auto fetch = [&](int k)
    {
        return cache.get(k,
                         [&]
                         {
                             ++reads;
                             return k;
                         });
    };
    auto pinned = fetch(1);
    fetch(2);
    fetch(1);
    fetch(3);
    fetch(2);
    fetch(1);
    fetch(1);
    expect(reads == 5 && *pinned == 1, "ARC promotion, both ghost hits and pinned page");
}
void restore_with_active_transactions(Store &store)
{
    store.run([](Transaction &tx) { tx.put("switch", "base"); });
    store.run([](Transaction &tx) { tx.create("Race"); }, true);
    store.run([](Transaction &tx) { tx.put("switch", "unsnapshotted"); });
    store.run(
        [&](Transaction &reader)
        {
            auto epoch = reader.session_epoch();
            expect(reader.get("switch") == "unsnapshotted", "reader began on wrong view");
            bool switched = false;
            try
            {
                store.run(
                    [&](Transaction &writer)
                    {
                        if (writer.session_epoch() != epoch)
                            throw Failure(401, "old session");
                        writer.put("switch", "late save");
                        expect(!switched, "stale writer retried without epoch validation");
                        std::async(std::launch::async, [&]
                                   { store.run([](Transaction &admin) { admin.restore("Race"); }, true); })
                            .get();
                        switched = true;
                    });
                throw std::runtime_error("prepared write survived restore");
            }
            catch (const Failure &e)
            {
                expect(switched && e.status == 401, "unexpected restore failure");
            }
            expect(reader.get("switch") == "unsnapshotted", "reclamation changed an active read view");
        });
    store.run([](Transaction &tx)
              { expect(tx.get("switch") == "base", "late writer overwrote restored state"); });
    std::cout
        << "Concurrent restore: existing reader kept its old view; a prepared stale save was rejected.\n";
}
void exercise(const std::filesystem::path &folder)
{
    auto path = folder / "buffer.db";
    Store store(path, 8);
    Rows reference;
    std::vector<int> indices(7000);
    std::iota(indices.begin(), indices.end(), 0);
    std::mt19937 generator(421);
    std::shuffle(indices.begin(), indices.end(), generator);
    store.run(
        [&](Transaction &tx)
        {
            for (int i : indices)
            {
                auto value = std::string(160, 'a' + i % 26) + key(i);
                reference[key(i)] = value;
                tx.put(key(i), value);
            }
            for (int i = 0; i < 7000; i += 13)
            {
                reference.erase(key(i));
                tx.erase(key(i));
            }
        });
    store.run(
        [&](Transaction &tx)
        {
            expect(tx.range("case:", "case;") == reference, "buffered range including deletes");
            for (int i : indices)
            {
                auto item = tx.get(key(i));
                expect(item.has_value() == reference.contains(key(i)), "point lookup presence");
                if (item)
                    expect(*item == reference.at(key(i)), "point lookup contents");
            }
            auto part = tx.range(key(997), key(1100), 15);
            expect(part.size() == 15 && part.begin()->first == reference.lower_bound(key(997))->first,
                   "bounded lower bound");
        });
    auto pages = [&] { return number(path, "SELECT count(*) FROM pages"); };
    auto physical = [&]
    {
        expect(number(path, "PRAGMA wal_checkpoint(TRUNCATE)") == 0,
               "unable to checkpoint space measurement");
        return std::filesystem::file_size(path);
    };
    auto original = pages();
    auto original_bytes = physical();
    for (int i = 0; i < 100; ++i)
        store.run([&](Transaction &tx) { tx.create("S" + std::to_string(i)); }, true);
    expect(pages() == original, "snapshots copied data pages");
    auto hundred_bytes = physical();
    expect(hundred_bytes < original_bytes + 128 * 1024, "snapshot metadata space");
    store.run([&](Transaction &tx) { tx.put(key(1), "changed"); });
    auto forked = pages();
    expect(forked > original && forked <= original + 8, "first fork must copy only a bounded path");
    for (int i = 0; i < 80; ++i)
        store.run([&](Transaction &tx) { tx.put(key(1), std::to_string(i)); });
    expect(pages() == forked, "repeated private writes allocated new page IDs");
    store.run([&](Transaction &tx) { tx.create("branch"); }, true);
    auto edited_bytes = physical();
    expect(pages() == forked && edited_bytes < hundred_bytes + 128 * 1024, "small edit snapshot space");
    store.run([&](Transaction &tx) { tx.restore("S0"); }, true);
    store.run([&](Transaction &tx) { expect(tx.get(key(1)) == reference.at(key(1)), "restore old"); });
    store.run([&](Transaction &tx) { tx.restore("branch"); }, true);
    store.run([&](Transaction &tx) { expect(tx.get(key(1)) == "79", "restore new"); });
    for (int i = 0; i < 100; ++i)
        store.run([&](Transaction &tx) { tx.forget("S" + std::to_string(i)); }, true);
    store.run([&](Transaction &tx) { tx.forget("branch"); }, true);
    expect(pages() == original, "unreachable snapshot pages retained");
    expect(number(path, "SELECT count(*) FROM snapshots") == 0, "unnecessary ancestors retained");
    for (int i = 0; i < 250; ++i)
        store.run([&](Transaction &tx) { tx.put(key(2), i == 249 ? "private" : std::to_string(i)); });
    expect(pages() == original, "no-snapshot updates forked pages");
    auto reclaimed_bytes = physical();
    expect(reclaimed_bytes <= hundred_bytes, "snapshot disk space not released");
    std::cout << "B-epsilon: 7000 keys; pages baseline=" << original << " after 100 snapshots=" << original
              << " after one edit=" << forked << " after deletion=" << pages() << "; checkpointed bytes "
              << original_bytes << " -> " << hundred_bytes << " -> " << edited_bytes << " -> "
              << reclaimed_bytes << " (including 250 unsnapshotted updates)\n";

    reference[key(1)] = "79";
    reference[key(2)] = "private";
    store.run([](Transaction &tx) { tx.create("BeforeBatch"); }, true);
    store.run([&](Transaction &tx) { tx.put(key(2), "temporary"); });
    store.run([](Transaction &tx) { tx.create("ShortLived"); }, true);
    store.run([](Transaction &tx) { tx.forget("ShortLived"); }, true);
    auto private_pages = pages();
    store.run([&](Transaction &tx) { tx.put(key(2), "private"); });
    expect(pages() == private_pages, "page exclusive after partial snapshot deletion forked again");
    Rows branch = reference;
    store.run(
        [&](Transaction &tx)
        {
            for (int i : indices)
            {
                if (i % 3)
                {
                    tx.erase(key(i));
                    branch.erase(key(i));
                }
                else
                {
                    tx.put(key(7000 + i), "new");
                    branch[key(7000 + i)] = "new";
                }
            }
            expect(tx.range("case:", "case;") == branch, "splits/coalescing within write transaction");
        });
    store.run([](Transaction &tx) { tx.create("AfterBatch"); }, true);
    store.run([](Transaction &tx) { tx.restore("BeforeBatch"); }, true);
    store.run([&](Transaction &tx)
              { expect(tx.range("case:", "case;") == reference, "snapshot mutated by buffer flush"); });
    store.run([](Transaction &tx) { tx.restore("AfterBatch"); }, true);
    store.run([&](Transaction &tx)
              { expect(tx.range("case:", "case;") == branch, "branch lost after reopen"); });

    std::atomic<bool> failed = false;
    std::barrier preparation(8);
    std::vector<std::thread> workers;
    for (int i = 0; i < 8; ++i)
        workers.emplace_back(
            [&, i]
            {
                try
                {
                    bool first = true;
                    for (int j = 0; j < 60; ++j)
                        store.run(
                            [&](Transaction &tx)
                            {
                                auto old = tx.get("counter");
                                tx.put("counter", std::to_string(old ? std::stoi(*old) + 1 : 1));
                                tx.put("worker" + std::to_string(i), std::to_string(j));
                                if (first)
                                {
                                    first = false;
                                    preparation.arrive_and_wait();
                                }
                            });
                }
                catch (const std::exception &e)
                {
                    std::cerr << e.what() << '\n';
                    failed = true;
                }
            });
    for (auto &t : workers)
        t.join();
    expect(!failed, "concurrent writer failed");
    store.run([](Transaction &tx) { expect(tx.get("counter") == "480", "lost increment"); });
    std::cout << "ARC promotions/ghosts/pins; eight overlapping writers: 480/480 increments\n";
    restore_with_active_transactions(store);
}
// Test-only SQLite hooks terminate the process inside the real serving
// storage path, on either side of the durable WAL commit.
int crash_status = 0;
int trace(unsigned, void *, void *stmt, void *)
{
    auto *s = static_cast<sqlite3_stmt *>(stmt);
    if (crash_status && std::string_view(sqlite3_sql(s)).starts_with("UPDATE meta SET serial"))
    {
        auto db = sqlite3_db_handle(s);
        if (crash_status == 80)
            std::_Exit(sqlite3_db_cacheflush(db) == SQLITE_OK ? 80 : 79);
        sqlite3_commit_hook(
            db,
            [](void *) -> int
            {
                if (crash_status == 81)
                    std::_Exit(81);
                return 0;
            },
            nullptr);
        sqlite3_wal_hook(
            db,
            [](void *, sqlite3 *, const char *, int) -> int
            {
                if (crash_status == 82)
                    std::_Exit(82);
                return 0;
            },
            nullptr);
    }
    return 0;
}
int extension(sqlite3 *db, char **, const sqlite3_api_routines *)
{
    return sqlite3_trace_v2(db, SQLITE_TRACE_STMT, trace, nullptr);
}
} // namespace
int main(int argc, char **argv)
{
    try
    {
        if (argc == 3 && std::string_view(argv[1]) == "--account-fixture")
        {
            // Seed historical account formats through the tree without logging in and upgrading them.
            Json accounts;
            std::cin >> accounts;
            Store store(argv[2]);
            store.run([&](Transaction &tx)
                      {
                          for (const auto &[user, account] : accounts.items())
                              tx.put("U" + user, account.dump());
                      });
            return 0;
        }
        if ((argc == 4 || argc == 6 || (argc == 7 && std::string_view(argv[4]) == "adminpasswd")) &&
            std::string_view(argv[1]) == "--crash")
        {
            sqlite3_auto_extension(reinterpret_cast<void (*)()>(extension));
            Archive db(argv[2]);
            auto session = db.login("root", std::getenv("ARCHIVEDB_ADMIN_PASSWORD"));
            if (argc == 4)
            {
                auto c = db.call(session.token, "cases", {{"case_id", "CrashA"}}).at("cases").at(0);
                c["case_id"] = "CrashB";
                c["client"] = "changed";
                crash_status = std::stoi(argv[3]);
                db.call(session.token, "update", c);
            }
            else if (argc == 7)
            {
                crash_status = std::stoi(argv[3]);
                db.call(session.token, "adminpasswd", {{"user", argv[5]}, {"new_password", argv[6]}});
            }
            else
            {
                crash_status = std::stoi(argv[3]);
                db.call(session.token, "snapshot", {{"action", argv[4]}, {"id", argv[5]}});
            }
            throw std::runtime_error("crash hook was not reached");
        }
        arc_test();
        if (argc != 2)
            throw std::runtime_error("usage: storage_test directory");
        std::filesystem::path parent(argv[1]);
        std::filesystem::create_directories(parent);
        auto folder = parent / random_token();
        expect(std::filesystem::create_directory(folder), "test directory already exists");
        exercise(folder);
        std::filesystem::remove_all(folder);
    }
    catch (const std::exception &e)
    {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
