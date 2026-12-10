#include "page_store.hpp"
#include "arc.hpp"
#include "cluster_client.hpp"
#include "credential_proofs.hpp"
#include <nlohmann/json.hpp>
#include <sqlite3.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <bitset>
#include <cstring>
#include <mutex>
#include <set>
#include <thread>

namespace archive
{
namespace
{
using Json = nlohmann::json;
using Id = int64_t;
constexpr size_t shards = 16, leaf_capacity = 32, fanout = 12, buffer_capacity = 24;
using Roots = std::array<Id, shards>;
using RootSets = std::array<std::set<Id>, shards>;
using Messages = std::map<std::string, std::optional<std::string>>;

void check(sqlite3 *db, int rc)
{
    if (rc == SQLITE_OK || rc == SQLITE_ROW || rc == SQLITE_DONE)
        return;
    if ((rc & 255) == SQLITE_BUSY || (rc & 255) == SQLITE_LOCKED)
        throw Failure(503, "数据库繁忙，请重试");
    throw std::runtime_error(sqlite3_errmsg(db));
}
struct Connection
{
    sqlite3 *db = nullptr;
    explicit Connection(const std::filesystem::path &path, bool read_only = false)
    {
        auto utf8 = path.u8string();
        int flags = read_only ? SQLITE_OPEN_READONLY : SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE;
        int rc = sqlite3_open_v2(reinterpret_cast<const char *>(utf8.c_str()), &db,
                                 flags | SQLITE_OPEN_NOMUTEX, nullptr);
        try
        {
            check(db, rc);
            sqlite3_busy_timeout(db, 15000);
            if (!read_only)
                exec("PRAGMA synchronous=FULL; PRAGMA fullfsync=ON; PRAGMA journal_size_limit=4194304; PRAGMA "
                     "wal_autocheckpoint=128");
        }
        catch (...)
        {
            sqlite3_close(db);
            throw;
        }
    }
    ~Connection() { sqlite3_close(db); }
    void exec(const char *sql) { check(db, sqlite3_exec(db, sql, nullptr, nullptr, nullptr)); }
};
struct Statement
{
    sqlite3_stmt *s = nullptr;
    sqlite3 *db;
    Statement(Connection &c, const char *sql) : db(c.db)
    {
        check(db, sqlite3_prepare_v2(db, sql, -1, &s, nullptr));
    }
    ~Statement() { sqlite3_finalize(s); }
    void bind(int n, Id value) { check(db, sqlite3_bind_int64(s, n, value)); }
    void bind(int n, const std::string &value)
    {
        check(db, sqlite3_bind_text(s, n, value.data(), static_cast<int>(value.size()), SQLITE_TRANSIENT));
    }
    void blob(int n, const std::vector<uint8_t> &data)
    {
        check(db, sqlite3_bind_blob64(s, n, data.data(), data.size(), SQLITE_TRANSIENT));
    }
    bool step()
    {
        int rc = sqlite3_step(s);
        check(db, rc);
        return rc == SQLITE_ROW;
    }
    Id number(int n = 0) const { return sqlite3_column_int64(s, n); }
    std::string text(int n = 0) const
    {
        auto bytes = sqlite3_column_bytes(s, n);
        return bytes ? std::string(reinterpret_cast<const char *>(sqlite3_column_blob(s, n)), bytes) : "";
    }
    void reset() { check(db, sqlite3_reset(s)); }
};
Id scalar(Connection &db, const char *sql)
{
    Statement q(db, sql);
    if (!q.step())
        throw std::runtime_error("missing database metadata");
    return q.number();
}
size_t shard_of(const std::string &key)
{
    uint64_t hash = 14695981039346656037ULL;
    for (unsigned char c : key)
    {
        hash ^= c;
        hash *= 1099511628211ULL;
    }
    return hash % shards;
}
struct Page
{
    Id generation = 0;
    std::vector<Id> children;
    std::vector<std::string> fences;
    Rows entries;
    Messages pending;
    bool leaf() const { return children.empty(); }
    size_t child(const std::string &key) const
    {
        return std::upper_bound(fences.begin(), fences.end(), key) - fences.begin();
    }
    std::vector<uint8_t> encode() const
    {
        Json messages = Json::object();
        for (const auto &[k, v] : pending)
            messages[k] = v ? Json(*v) : Json(nullptr);
        return Json::to_cbor(Json::array({generation, children, fences, entries, std::move(messages)}));
    }
    static Page decode(const std::string &data)
    {
        auto j = Json::from_cbor(data.begin(), data.end());
        Page page;
        j.at(0).get_to(page.generation);
        j.at(1).get_to(page.children);
        j.at(2).get_to(page.fences);
        j.at(3).get_to(page.entries);
        for (const auto &[k, v] : j.at(4).items())
            page.pending[k] = v.is_null() ? std::nullopt : std::optional(v.get<std::string>());
        if (!page.leaf() && page.children.size() != page.fences.size() + 1)
            throw std::runtime_error("invalid index page");
        return page;
    }
};
struct CacheKey
{
    Id id, revision;
    bool operator==(const CacheKey &) const = default;
};
struct KeyHash
{
    size_t operator()(CacheKey key) const
    {
        return std::hash<Id>{}(key.id) ^ (std::hash<Id>{}(key.revision) << 1);
    }
};
struct Retry
{
};
} // namespace

struct Store::Impl
{
    std::filesystem::path path;
    Arc<CacheKey, Page, KeyHash> cache;
    std::mutex pool_lock;
    std::vector<std::unique_ptr<Connection>> idle;
    std::atomic<bool> reclaim_wal{false};
    std::unique_ptr<ClusterClient> cluster = ClusterClient::configured();
    std::mutex view_lock;
    std::unique_ptr<Connection> view;
    ClusterClient::Image confirmed;
    void run_cluster(const std::function<void(Transaction &)> &work, bool maintenance);
    void backfill_credential_proofs(Connection &db);
    Impl(const std::filesystem::path &file, size_t capacity) : path(file), cache(capacity)
    {
        if (cluster)
            return;
        if (path.has_parent_path())
            std::filesystem::create_directories(path.parent_path());
        Connection db(path);
        db.exec("PRAGMA auto_vacuum=FULL");
        {
            Statement mode(db, "PRAGMA journal_mode=WAL");
            if (!mode.step() || mode.text() != "wal")
                throw std::runtime_error("WAL unavailable");
        }
        initialize(db);
    }
    void initialize(Connection &db)
    {
        db.exec("BEGIN IMMEDIATE");
        Id format = scalar(db, "PRAGMA user_version");
        if (format == 0)
        {
            db.exec(
                "CREATE TABLE meta(generation INTEGER NOT NULL, epoch INTEGER NOT NULL,"
                " head INTEGER NOT NULL, serial INTEGER NOT NULL, last_page INTEGER NOT NULL);"
                "INSERT INTO meta VALUES(1,1,0,0,0);"
                "CREATE TABLE pages(id INTEGER PRIMARY KEY, revision INTEGER NOT NULL, data BLOB NOT NULL);"
                "CREATE TABLE roots(slot INTEGER PRIMARY KEY, page INTEGER NOT NULL, stamp INTEGER NOT NULL);"
                "CREATE TABLE snapshots(id INTEGER PRIMARY KEY AUTOINCREMENT, name TEXT UNIQUE,"
                " parent INTEGER NOT NULL, roots TEXT NOT NULL);"
                "CREATE TABLE audit(id INTEGER PRIMARY KEY, at TEXT DEFAULT CURRENT_TIMESTAMP,"
                 " actor TEXT NOT NULL, action TEXT NOT NULL);");
            Statement root(db, "INSERT INTO roots VALUES(?,0,0)");
            for (size_t i = 0; i < shards; ++i)
            {
                root.bind(1, i);
                root.step();
                root.reset();
            }
        }
        else if (format != 1 && format != 2)
            throw std::runtime_error("unsupported archive format");
        if (format < 2)
        {
            db.exec("CREATE TABLE credential_equivalence(user_id TEXT NOT NULL, salt TEXT NOT NULL,"
                    " digest TEXT NOT NULL, class_id INTEGER NOT NULL,"
                    " PRIMARY KEY(user_id,salt,digest)) WITHOUT ROWID");
            if (format == 1)
                backfill_credential_proofs(db);
            db.exec("PRAGMA user_version=2");
        }
        db.exec("COMMIT");
    }
    std::unique_ptr<Connection> acquire()
    {
        {
            std::lock_guard lock(pool_lock);
            if (!idle.empty())
            {
                auto db = std::move(idle.back());
                idle.pop_back();
                return db;
            }
        }
        return std::make_unique<Connection>(path);
    }
    void release(std::unique_ptr<Connection> db)
    {
        std::lock_guard lock(pool_lock);
        if (idle.size() < 64)
            idle.push_back(std::move(db));
    }
};

struct Transaction::Impl
{
    Store::Impl &store;
    Connection &db;
    bool maintenance, reserved, collect = false, root_command = false, epoch_changed = false;
    Id generation, epoch, head, next_temp = -1;
    Roots roots{}, stamps{};
    std::bitset<shards> observed, changed;
    std::map<Id, Page> dirty;
    std::set<Id> retired;
    std::set<std::string> changed_users;
    std::vector<std::pair<std::string, std::string>> audit;
    Statement revision, content;
    Impl(Store::Impl &store_, Connection &db_, bool admin, bool reserved_)
        : store(store_), db(db_), maintenance(admin), reserved(reserved_),
          revision(db, "SELECT revision FROM pages WHERE id=?"),
          content(db, "SELECT data FROM pages WHERE id=?")
    {
        Statement meta(db, "SELECT generation,epoch,head FROM meta");
        if (!meta.step())
            throw std::runtime_error("missing archive header");
        generation = meta.number();
        epoch = meta.number(1);
        head = meta.number(2);
        Statement q(db, "SELECT slot,page,stamp FROM roots");
        size_t count = 0;
        while (q.step())
        {
            roots.at(q.number()) = q.number(1);
            stamps.at(q.number()) = q.number(2);
            ++count;
        }
        if (count != shards)
            throw std::runtime_error("incomplete root directory");
    }
    std::shared_ptr<const Page> read(Id id)
    {
        auto it = dirty.find(id);
        if (it != dirty.end())
            // Private pages are borrowed only within this transaction; map
            // insertions during a split do not invalidate their addresses.
            return std::shared_ptr<const Page>(std::shared_ptr<void>{}, &it->second);
        revision.bind(1, id);
        if (!revision.step())
            throw std::runtime_error("missing tree page");
        CacheKey key{id, revision.number()};
        revision.reset();
        return store.cache.get(key,
                               [&]
                               {
                                   content.bind(1, id);
                                   if (!content.step())
                                       throw std::runtime_error("missing page contents");
                                   auto raw = content.text();
                                   content.reset();
                                   return Page::decode(raw);
                               });
    }
    Id allocate(Page page)
    {
        Id id = next_temp--;
        page.generation = generation;
        dirty.emplace(id, std::move(page));
        return id;
    }
    Page &writable(Id &id)
    {
        if (!id)
            id = allocate(Page{});
        if (auto it = dirty.find(id); it != dirty.end())
            return it->second;
        auto page = read(id);
        if (generation && page->generation != generation)
            id = allocate(*page);
        else
            dirty.emplace(id, *page);
        return dirty.at(id);
    }
    void retire(Id id)
    {
        if (id > 0 && generation && read(id)->generation != generation)
            return; // a snapshot may still own it
        dirty.erase(id);
        if (id > 0)
            retired.insert(id);
    }
    void coalesce(Page &parent, size_t child)
    {
        if (parent.children.size() < 2)
            return;
        size_t left = child ? child - 1 : 0, right = left + 1;
        auto a = read(parent.children[left]), b = read(parent.children[right]);
        size_t a_size = a->leaf() ? a->entries.size() : a->children.size();
        size_t b_size = b->leaf() ? b->entries.size() : b->children.size();
        size_t capacity = a->leaf() ? leaf_capacity : fanout;
        if (std::min(a_size, b_size) > capacity / 3 || a_size + b_size > capacity ||
            a->pending.size() + b->pending.size() >= buffer_capacity)
            return;
        auto &merged = writable(parent.children[left]);
        if (merged.leaf())
            merged.entries.insert(b->entries.begin(), b->entries.end());
        else
        {
            merged.fences.push_back(parent.fences[left]);
            merged.fences.insert(merged.fences.end(), b->fences.begin(), b->fences.end());
            merged.children.insert(merged.children.end(), b->children.begin(), b->children.end());
            merged.pending.insert(b->pending.begin(), b->pending.end());
        }
        retire(parent.children[right]);
        parent.children.erase(parent.children.begin() + right);
        parent.fences.erase(parent.fences.begin() + left);
    }
    struct Split
    {
        std::string fence;
        Id right;
    };
    std::optional<Split> insert(Id &id, const std::string &key, const std::optional<std::string> &value)
    {
        Page &page = writable(id);
        Page right;
        std::string fence;
        if (page.leaf())
        {
            if (value)
                page.entries[key] = *value;
            else
                page.entries.erase(key);
            if (page.entries.size() <= leaf_capacity)
                return {};
            auto mid = std::next(page.entries.begin(), page.entries.size() / 2);
            fence = mid->first;
            right.entries.insert(mid, page.entries.end());
            page.entries.erase(mid, page.entries.end());
        }
        else
        {
            page.pending[key] = value;
            if (page.pending.size() < buffer_capacity)
                return {};
            // B-epsilon buffering: flush a batch routed to the busiest child,
            // retaining other messages at this level. Re-route after each split.
            std::vector<size_t> sizes(page.children.size());
            for (auto &[k, v] : page.pending)
                ++sizes[page.child(k)];
            size_t group = std::max_element(sizes.begin(), sizes.end()) - sizes.begin();
            auto first = group ? page.pending.lower_bound(page.fences[group - 1]) : page.pending.begin();
            auto last = group < page.fences.size() ? page.pending.lower_bound(page.fences[group])
                                                   : page.pending.end();
            Messages batch(first, last);
            page.pending.erase(first, last);
            for (const auto &[k, v] : batch)
            {
                size_t i = page.child(k);
                if (auto split = insert(page.children[i], k, v))
                {
                    page.fences.insert(page.fences.begin() + i, split->fence);
                    page.children.insert(page.children.begin() + i + 1, split->right);
                }
                else if (!v)
                    coalesce(page, i);
            }
            if (page.children.size() <= fanout)
                return {};
            size_t mid = page.children.size() / 2;
            fence = page.fences[mid - 1];
            right.fences.assign(page.fences.begin() + mid, page.fences.end());
            right.children.assign(page.children.begin() + mid, page.children.end());
            page.fences.resize(mid - 1);
            page.children.resize(mid);
            auto cut = page.pending.lower_bound(fence);
            right.pending.insert(cut, page.pending.end());
            page.pending.erase(cut, page.pending.end());
        }
        return Split{std::move(fence), allocate(std::move(right))};
    }
    void set(const std::string &key, std::optional<std::string> value)
    {
        if (root_command)
            throw std::logic_error("snapshot command requires a separate transaction");
        const auto i = shard_of(key);
        observed.set(i);
        changed.set(i);
        if (key.starts_with('U'))
            changed_users.insert(key.substr(1));
        if (auto split = insert(roots[i], key, value))
        {
            Page root;
            root.fences.push_back(split->fence);
            root.children = {roots[i], split->right};
            roots[i] = allocate(std::move(root));
        }
        if (!value)
        {
            auto root = read(roots[i]);
            if (root->children.size() == 1 && root->pending.empty())
            {
                auto child = root->children.front();
                retire(roots[i]);
                roots[i] = child;
            }
            else if (root->leaf() && root->entries.empty())
            {
                retire(roots[i]);
                roots[i] = 0;
            }
        }
    }
    std::optional<std::string> find(Id id, const std::string &key)
    {
        while (id)
        {
            auto page = read(id);
            if (auto msg = page->pending.find(key); msg != page->pending.end())
                return msg->second;
            if (page->leaf())
            {
                auto it = page->entries.find(key);
                if (it != page->entries.end())
                    return it->second;
                return {};
            }
            id = page->children[page->child(key)];
        }
        return {};
    }
    void scan(Id id, const std::string &lo, const std::string &hi, const Messages &newer, Rows &out,
              size_t limit)
    {
        if (!id || out.size() >= limit)
            return;
        auto page = read(id);
        if (page->leaf())
        {
            Rows entries = page->entries;
            for (const auto &[k, v] : newer)
            {
                if (v)
                    entries[k] = *v;
                else
                    entries.erase(k);
            }
            for (auto it = entries.lower_bound(lo); it != entries.end() && out.size() < limit; ++it)
            {
                if (!hi.empty() && it->first >= hi)
                    break;
                out.insert(*it);
            }
            return;
        }
        Messages overlay = page->pending;
        for (const auto &[k, v] : newer)
            overlay[k] = v;
        for (size_t i = page->child(lo); i < page->children.size() && out.size() < limit; ++i)
        {
            if (i && !hi.empty() && page->fences[i - 1] >= hi)
                break;
            auto a = i ? overlay.lower_bound(page->fences[i - 1]) : overlay.begin();
            auto b = i < page->fences.size() ? overlay.lower_bound(page->fences[i]) : overlay.end();
            scan(page->children[i], lo, hi, Messages(a, b), out, limit);
        }
    }
    Rows range(const Roots &directory, const std::string &lo, const std::string &hi, size_t limit)
    {
        Rows result;
        for (Id root : directory)
        {
            Rows part;
            scan(root, lo, hi, {}, part, limit);
            result.merge(part);
            while (result.size() > limit)
                result.erase(std::prev(result.end()));
        }
        return result;
    }
    void ensure_maintenance() const
    {
        if (!maintenance)
            throw std::logic_error("snapshot requires maintenance transaction");
    }
    void begin_root_command()
    {
        ensure_maintenance();
        if (changed.any() || root_command)
            throw std::logic_error("snapshot command requires a separate transaction");
        root_command = true;
    }
    Id named(const std::string &name)
    {
        Statement q(db, "SELECT id FROM snapshots WHERE name=?");
        q.bind(1, name);
        if (!q.step())
            throw Failure(404, "快照不存在");
        return q.number();
    }
    Roots directory(Id snap)
    {
        if (!snap)
            return {};
        Statement q(db, "SELECT roots FROM snapshots WHERE id=?");
        q.bind(1, snap);
        if (!q.step())
            throw std::runtime_error("missing ancestor");
        return Json::parse(q.text()).get<Roots>();
    }
    RootSets snapshot_roots()
    {
        RootSets result;
        Statement snapshots(db, "SELECT roots FROM snapshots");
        while (snapshots.step())
        {
            auto saved = Json::parse(snapshots.text()).get<Roots>();
            for (size_t i = 0; i < shards; ++i)
                if (saved[i])
                    result[i].insert(saved[i]);
        }
        return result;
    }
    std::set<std::string> values_at(const std::set<Id> &pages, const std::string &key)
    {
        std::set<std::string> values;
        for (Id page : pages)
            if (auto value = find(page, key))
                values.insert(std::move(*value));
        return values;
    }
    void refresh_credential_proofs(bool migrating = false)
    {
        if (collect)
        {
            // Restore and deletion can remove the last reference even for users not explicitly edited.
            Statement known(db, "SELECT DISTINCT user_id FROM credential_equivalence");
            while (known.step())
                changed_users.insert(known.text());
        }
        if (!migrating && changed_users.empty())
            return;
        auto live = snapshot_roots();
        for (size_t i = 0; i < shards; ++i)
            if (roots[i])
                live[i].insert(roots[i]);
        if (migrating)
        {
            for (const auto &slot : live)
                for (Id page : slot)
                {
                    Rows accounts;
                    scan(page, "U", "V", {}, accounts, SIZE_MAX);
                    for (const auto &[key, value] : accounts)
                        changed_users.insert(key.substr(1));
                }
        }

        Statement read_classes(db, "SELECT salt,digest,class_id FROM credential_equivalence WHERE user_id=?");
        Statement remove(db, "DELETE FROM credential_equivalence WHERE user_id=?");
        Statement add(db, "INSERT INTO credential_equivalence(user_id,salt,digest,class_id) VALUES(?,?,?,?)");
        for (const auto &user : changed_users)
        {
            CredentialClasses previous;
            read_classes.bind(1, user);
            while (read_classes.step())
                previous.emplace(Verifier{read_classes.text(0), read_classes.text(1)}, read_classes.number(2));
            read_classes.reset();
            auto key = "U" + user;
            auto next = retained_credential_classes(previous, values_at(live[shard_of(key)], key));
            if (next == previous)
                continue;
            remove.bind(1, user);
            remove.step();
            remove.reset();
            for (const auto &[verifier, group] : next)
            {
                add.bind(1, user);
                add.bind(2, verifier.first);
                add.bind(3, verifier.second);
                add.bind(4, group);
                add.step();
                add.reset();
            }
        }
    }
    // Retain unnamed branch points (possible LCAs). Bypass unary unnamed
    // ancestors; neither they nor an unreachable leaf can be an observable LCA.
    void prune_ancestors()
    {
        for (;;)
        {
            Statement orphan(db, "SELECT s.id,s.parent FROM snapshots s WHERE s.name IS NULL AND "
                                 "(SELECT count(*) FROM snapshots c WHERE c.parent=s.id)+(s.id=?)<2 LIMIT 1");
            orphan.bind(1, head);
            if (!orphan.step())
                break;
            Id id = orphan.number(), parent = orphan.number(1);
            Statement reparent(db, "UPDATE snapshots SET parent=? WHERE parent=?");
            reparent.bind(1, parent);
            reparent.bind(2, id);
            reparent.step();
            if (head == id)
                head = parent;
            Statement del(db, "DELETE FROM snapshots WHERE id=?");
            del.bind(1, id);
            del.step();
        }
    }
    void garbage_collect(Id serial)
    {
        std::set<Id> live;
        std::vector<Id> stack;
        Statement snaps(db, "SELECT roots FROM snapshots");
        while (snaps.step())
        {
            Roots r = Json::parse(snaps.text()).get<Roots>();
            stack.insert(stack.end(), r.begin(), r.end());
        }
        const bool have_snapshots = !stack.empty();
        Statement private_page(db, "UPDATE pages SET revision=?,data=? WHERE id=?");
        // Mark snapshot pages first. When deleting the newest snapshot of a
        // branch, some older-generation pages can become exclusively current
        // even though other snapshots still exist. Reuse those IDs from now on.
        auto mark = [&](bool current)
        {
            while (!stack.empty())
            {
                Id id = stack.back();
                stack.pop_back();
                if (!id || !live.insert(id).second)
                    continue;
                auto page = read(id);
                stack.insert(stack.end(), page->children.begin(), page->children.end());
                if (current && have_snapshots && page->generation != generation)
                {
                    Page owned = *page;
                    owned.generation = generation;
                    private_page.bind(1, serial);
                    private_page.blob(2, owned.encode());
                    private_page.bind(3, id);
                    private_page.step();
                    private_page.reset();
                }
            }
        };
        mark(false);
        stack.assign(roots.begin(), roots.end());
        mark(true);
        std::vector<Id> unreachable;
        {
            Statement all(db, "SELECT id FROM pages");
            while (all.step())
                if (!live.contains(all.number()))
                    unreachable.push_back(all.number());
        }
        Statement remove(db, "DELETE FROM pages WHERE id=?");
        for (Id id : unreachable)
        {
            remove.bind(1, id);
            remove.step();
            remove.reset();
        }
        // Without snapshots all remaining pages are exclusively owned again.
        if (!have_snapshots)
        {
            // generation 0 is reserved for an entirely private live forest.
            generation = 0;
        }
    }
    void publish()
    {
        if (!root_command && !epoch_changed && changed.none() && audit.empty())
        {
            db.exec("COMMIT");
            return;
        }
        if (!reserved)
        {
            db.exec("COMMIT; BEGIN IMMEDIATE");
            Statement m(db, "SELECT generation,epoch FROM meta");
            if (!m.step() || m.number() != generation || m.number(1) != epoch)
                throw Retry{};
            Statement q(db, "SELECT slot,stamp FROM roots");
            while (q.step())
                if (observed.test(q.number()) && stamps[q.number()] != q.number(1))
                    throw Retry{};
        }
        Statement seq(db, "SELECT serial+1,last_page,head FROM meta");
        if (!seq.step())
            throw std::runtime_error("missing metadata");
        Id serial = seq.number(), high = seq.number(1);
        if (!maintenance)
            head = seq.number(2);
        seq.reset();
        if (collect)
            prune_ancestors();
        // The writer reservation and validated shard view cover proofs, pages and audit together.
        refresh_credential_proofs();
        auto resolve = [high](Id id) { return id < 0 ? high - id : id; };
        Statement save(db, "INSERT INTO pages VALUES(?,?,?) ON CONFLICT(id) DO UPDATE SET "
                           "revision=excluded.revision,data=excluded.data");
        for (auto &[id, page] : dirty)
        {
            for (auto &child : page.children)
                child = resolve(child);
            save.bind(1, resolve(id));
            save.bind(2, serial);
            save.blob(3, page.encode());
            save.step();
            save.reset();
        }
        Statement remove_page(db, "DELETE FROM pages WHERE id=?");
        for (Id id : retired)
        {
            remove_page.bind(1, id);
            remove_page.step();
            remove_page.reset();
        }
        Statement set_root(db, "UPDATE roots SET page=?,stamp=? WHERE slot=?");
        for (size_t i = 0; i < shards; ++i)
            if (changed.test(i))
            {
                roots[i] = resolve(roots[i]);
                set_root.bind(1, roots[i]);
                set_root.bind(2, serial);
                set_root.bind(3, i);
                set_root.step();
                set_root.reset();
            }
        dirty.clear();
        if (collect)
            garbage_collect(serial);
        Statement meta(db, "UPDATE meta SET serial=?,last_page=?,generation=?,epoch=?,head=?");
        meta.bind(1, serial);
        meta.bind(2, high - next_temp - 1);
        meta.bind(3, generation);
        meta.bind(4, epoch);
        meta.bind(5, head);
        meta.step();
        Statement event(db, "INSERT INTO audit(actor,action) VALUES(?,?)");
        for (auto &[user, action] : audit)
        {
            event.bind(1, user);
            event.bind(2, action);
            event.step();
            event.reset();
        }
        db.exec("COMMIT");
    }
};

void Store::Impl::backfill_credential_proofs(Connection &db)
{
    Transaction::Impl state(*this, db, true, true);
    state.refresh_credential_proofs(true);
}
Store::Store(const std::filesystem::path &file, size_t cache_pages)
    : p(std::make_unique<Impl>(file, cache_pages))
{
}
Store::~Store() = default;
bool Store::distributed() const { return bool(p->cluster); }

void Store::Impl::run_cluster(const std::function<void(Transaction &)> &work, bool maintenance)
{
#ifdef ARCHIVE_SQLITE_IMAGES
    // A private projection is visible only to this frontend. A successful
    // local COMMIT is still speculative until the Raft directory accepts CAS.
    std::lock_guard guard(view_lock);
    for (int attempt = 0; attempt < 16; ++attempt)
    {
        auto image = cluster->read(confirmed.etag);
        bool publish_schema = false;
        try
        {
            if (image.status != 304)
            {
                view = std::make_unique<Connection>(":memory:");
                cache.clear();
                sqlite3_int64 size = 0;
                unsigned char *buffer = nullptr;
                if (image.status == 200)
                {
                    if (image.bytes.size() < 100 || image.bytes.compare(0, 16, "SQLite format 3\0", 16))
                        throw std::runtime_error("cluster value is not an archive database image");
                    size = static_cast<sqlite3_int64>(image.bytes.size());
                    buffer = static_cast<unsigned char *>(sqlite3_malloc64(size));
                    if (!buffer)
                        throw std::bad_alloc();
                    std::memcpy(buffer, image.bytes.data(), size);
                }
                else if (image.etag != "\"0\"")
                    throw Failure(410, "集群中的卷宗库已被删除");
                else if (std::filesystem::is_regular_file(path))
                {
                    // Seed an empty key from a consistent read-only backup,
                    // including committed WAL frames. Never open the source for writes.
                    Connection source(path, true);
                    auto *backup = sqlite3_backup_init(view->db, "main", source.db, "main");
                    if (!backup)
                        throw std::runtime_error(sqlite3_errmsg(view->db));
                    auto rc = sqlite3_backup_step(backup, -1);
                    auto finished = sqlite3_backup_finish(backup);
                    check(view->db, rc);
                    check(view->db, finished);
                    buffer = sqlite3_serialize(view->db, "main", &size, 0);
                    if (!buffer || size < 100)
                    {
                        sqlite3_free(buffer);
                        throw std::runtime_error("cannot serialize archive backup");
                    }
                    // The backup includes all committed WAL frames. Its inline
                    // image must use the rollback header to reopen without a WAL.
                    buffer[18] = buffer[19] = 1;
                }
                // Use contiguous, SQLite-owned storage even for a new empty key.
                check(view->db, sqlite3_deserialize(view->db, "main", buffer, size, size,
                          SQLITE_DESERIALIZE_FREEONCLOSE | SQLITE_DESERIALIZE_RESIZEABLE));
                auto format = scalar(*view, "PRAGMA user_version");
                if (image.status == 200 && format != 1 && format != 2)
                    throw std::runtime_error("cluster key does not contain a supported archive format");
                publish_schema = image.status == 404 || format < 2;
                view->exec("PRAGMA auto_vacuum=FULL");
                initialize(*view);
                view->exec("CREATE TABLE IF NOT EXISTS cluster_sessions(token TEXT PRIMARY KEY, user TEXT NOT NULL,"
                           " credential TEXT NOT NULL, epoch INTEGER NOT NULL, expires INTEGER NOT NULL) WITHOUT ROWID;"
                           "CREATE INDEX IF NOT EXISTS cluster_session_expiry ON cluster_sessions(expires)");
                if (image.status == 404)
                    view->exec("DELETE FROM cluster_sessions");
                confirmed = std::move(image);
            }
            else if (!view || confirmed.etag != image.etag)
                throw std::runtime_error("invalid cluster cache response");
            view->exec("BEGIN IMMEDIATE");
            int before = sqlite3_total_changes(view->db);
            {
                Transaction::Impl state(*this, *view, maintenance, true);
                Transaction tx(state);
                work(tx);
                state.publish();
            }
            if (!publish_schema && sqlite3_total_changes(view->db) == before)
                return;
            sqlite3_int64 size = 0;
            // The borrowed view stays valid through publish under view_lock.
            const auto *bytes = sqlite3_serialize(view->db, "main", &size, SQLITE_SERIALIZE_NOCOPY);
            if (!bytes || size < 100)
                throw std::runtime_error("cannot serialize archive view");
            if (cluster->publish(confirmed, {reinterpret_cast<const char *>(bytes), size_t(size)}))
                return;
        }
        catch (...)
        {
            confirmed = {};
            view.reset();
            throw;
        }
        confirmed = {};
        view.reset();
    }
    throw Failure(503, "集群写入冲突，请重试");
#else
    (void)work;
    (void)maintenance;
    throw std::runtime_error("cluster mode requires SQLite with serialize/deserialize support");
#endif
}

void Store::run(const std::function<void(Transaction &)> &work, bool maintenance)
{
    if (p->cluster)
        return p->run_cluster(work, maintenance);
    auto db = p->acquire();
    for (int attempt = 0;; ++attempt)
    {
        // On sustained contention take the writer reservation before the read
        // phase. Ordinary disjoint writers prepare their B-epsilon pages in parallel.
        bool reserved = maintenance || attempt >= 5;
        db->exec(reserved ? "BEGIN IMMEDIATE" : "BEGIN");
        try
        {
            {
                Transaction::Impl state(*p, *db, maintenance, reserved);
                Transaction tx(state);
                work(tx);
                state.publish();
                if (state.collect)
                    p->reclaim_wal = true;
            }
            if (p->reclaim_wal.exchange(false))
            {
                // A reader on the previous view can delay physical truncation;
                // the database pages are already free. Retry after it releases its view.
                sqlite3_busy_timeout(db->db, 0);
                int rc =
                    sqlite3_wal_checkpoint_v2(db->db, nullptr, SQLITE_CHECKPOINT_TRUNCATE, nullptr, nullptr);
                sqlite3_busy_timeout(db->db, 15000);
                if (rc != SQLITE_OK)
                    p->reclaim_wal = true;
            }
            p->release(std::move(db));
            return;
        }
        catch (const Retry &)
        {
            db->exec("ROLLBACK");
            std::this_thread::yield();
        }
        catch (...)
        {
            if (!sqlite3_get_autocommit(db->db))
                db->exec("ROLLBACK");
            p->release(std::move(db));
            throw;
        }
    }
}
std::optional<std::string> Transaction::get(const std::string &key)
{
    auto slot = shard_of(key);
    p.observed.set(slot);
    return p.find(p.roots[slot], key);
}
std::set<std::string> Transaction::snapshot_values(const std::string &key)
{
    auto slot = shard_of(key);
    p.observed.set(slot);
    return p.values_at(p.snapshot_roots()[slot], key);
}
Rows Transaction::range(const std::string &lo, const std::string &hi, size_t limit)
{
    p.observed.set();
    return p.range(p.roots, lo, hi, limit);
}
void Transaction::put(const std::string &key, const std::string &value) { p.set(key, value); }
void Transaction::erase(const std::string &key)
{
    if (get(key))
        p.set(key, std::nullopt);
}
Id Transaction::session_epoch() const { return p.epoch; }
std::optional<Transaction::LoginIdentity> Transaction::login_identity(const std::string &token_hash, Id now)
{
    Statement q(p.db, "SELECT user,credential,epoch FROM cluster_sessions WHERE token=? AND expires>?");
    q.bind(1, token_hash);
    q.bind(2, now);
    if (!q.step())
        return {};
    return LoginIdentity{q.text(0), q.text(1), q.number(2)};
}
void Transaction::save_login(const std::string &token_hash, const LoginIdentity &identity, Id now, Id expires)
{
    Statement prune(p.db, "DELETE FROM cluster_sessions WHERE expires<=?");
    prune.bind(1, now);
    prune.step();
    Statement q(p.db, "INSERT INTO cluster_sessions VALUES(?,?,?,?,?)");
    q.bind(1, token_hash);
    q.bind(2, identity.user);
    q.bind(3, identity.credential);
    q.bind(4, identity.epoch);
    q.bind(5, expires);
    q.step();
}
void Transaction::revoke_login(const std::string &token_hash)
{
    Statement q(p.db, "DELETE FROM cluster_sessions WHERE token=?");
    q.bind(1, token_hash);
    q.step();
}
void Transaction::update_login_credential(const std::string &token_hash, const std::string &credential)
{
    Statement q(p.db, "UPDATE cluster_sessions SET credential=? WHERE token=?");
    q.bind(1, credential);
    q.bind(2, token_hash);
    q.step();
}
std::optional<std::string> Transaction::case_receipt(const std::string &key, Id now)
{
    p.ensure_maintenance();
    p.db.exec("CREATE TABLE IF NOT EXISTS case_receipts(key TEXT PRIMARY KEY,value TEXT NOT NULL,"
              " expires INTEGER NOT NULL) WITHOUT ROWID;"
              "CREATE INDEX IF NOT EXISTS case_receipt_expiry ON case_receipts(expires)");
    Statement q(p.db, "SELECT value FROM case_receipts WHERE key=? AND expires>?");
    q.bind(1, key);
    q.bind(2, now);
    if (!q.step())
        return {};
    return q.text();
}
void Transaction::save_case_receipt(const std::string &key, const std::string &value, Id now)
{
    Statement old(p.db, "DELETE FROM case_receipts WHERE expires<=?");
    old.bind(1, now);
    old.step();
    Statement add(p.db, "INSERT INTO case_receipts VALUES(?,?,?)");
    add.bind(1, key);
    add.bind(2, value);
    add.bind(3, now + 8 * 3600);
    add.step();
}
void Transaction::audit(const std::string &user, const std::string &action)
{
    p.audit.emplace_back(user, action);
}
std::vector<std::string> Transaction::snapshots()
{
    Statement q(p.db, "SELECT name FROM snapshots WHERE name IS NOT NULL ORDER BY name");
    std::vector<std::string> names;
    while (q.step())
        names.push_back(q.text());
    return names;
}
void Transaction::create(const std::string &name)
{
    p.begin_root_command();
    Statement exists(p.db, "SELECT 1 FROM snapshots WHERE name=?");
    exists.bind(1, name);
    if (exists.step())
        throw Failure(409, "快照名称已存在");
    Statement add(p.db, "INSERT INTO snapshots(name,parent,roots) VALUES(?,?,?)");
    add.bind(1, name);
    add.bind(2, p.head);
    add.bind(3, Json(p.roots).dump());
    add.step();
    p.head = sqlite3_last_insert_rowid(p.db.db);
    p.generation = scalar(p.db, "SELECT serial+2 FROM meta");
}
void Transaction::restore(const std::string &name)
{
    p.begin_root_command();
    p.head = p.named(name);
    p.roots = p.directory(p.head);
    p.changed.set();
    p.collect = true;
    p.generation = scalar(p.db, "SELECT serial+2 FROM meta");
    invalidate_sessions();
}
void Transaction::forget(const std::string &name)
{
    p.begin_root_command();
    Statement del(p.db, "UPDATE snapshots SET name=NULL WHERE id=?");
    del.bind(1, p.named(name));
    del.step();
    // A writer prepared before reclamation must recheck which pages it owns.
    p.changed.set();
    p.collect = true;
}
Transaction::Branches Transaction::branches(const std::string &name)
{
    p.ensure_maintenance();
    Id other = p.named(name);
    std::map<Id, Id> parent;
    Statement q(p.db, "SELECT id,parent FROM snapshots");
    while (q.step())
        parent.emplace(q.number(), q.number(1));
    std::set<Id> ancestors{0};
    for (Id n = p.head; n; n = parent.at(n))
        ancestors.insert(n);
    Id base = other;
    while (!ancestors.contains(base))
        base = parent.at(base);
    auto objects = [&](const Roots &roots)
    {
        Rows rows = p.range(roots, "C", "D", SIZE_MAX);
        rows.merge(p.range(roots, "U", "V", SIZE_MAX));
        return rows;
    };
    return {objects(p.directory(base)), objects(p.roots), objects(p.directory(other))};
}
bool Transaction::equivalent_credentials(const std::string &user, const Verifier &left, const Verifier &right)
{
    p.ensure_maintenance();
    if (left.first == right.first)
        return left.second == right.second;
    Statement q(p.db, "SELECT 1 FROM credential_equivalence a JOIN credential_equivalence b"
                      " ON a.user_id=b.user_id AND a.class_id=b.class_id"
                      " WHERE a.user_id=? AND a.salt=? AND a.digest=? AND b.salt=? AND b.digest=?");
    q.bind(1, user);
    q.bind(2, left.first);
    q.bind(3, left.second);
    q.bind(4, right.first);
    q.bind(5, right.second);
    return q.step();
}
void Transaction::invalidate_sessions()
{
    p.ensure_maintenance();
    if (p.store.cluster)
        p.db.exec("DELETE FROM cluster_sessions");
    ++p.epoch;
    p.epoch_changed = true;
}
} // namespace archive
