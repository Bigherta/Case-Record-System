#include "archive.hpp"
#include "credential_proofs.hpp"
#include "validator.hpp"
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <algorithm>
#include <array>
#include <charconv>
#include <cstdio>
#include <ctime>
#include <map>
#include <set>

namespace archive
{
namespace
{
using namespace std::chrono;
void require(bool ok, const char *why, int status = 400)
{
    if (!ok)
        throw Failure(status, why);
}
std::string hex(const unsigned char *data, size_t size)
{
    const char *alphabet = "0123456789abcdef";
    std::string out;
    for (size_t i = 0; i < size; ++i)
    {
        out += alphabet[data[i] >> 4];
        out += alphabet[data[i] & 15];
    }
    return out;
}
std::string unhex(const std::string &s)
{
    require(s.size() % 2 == 0 && s.size() <= 1024, "无效游标");
    std::string out;
    for (size_t i = 0; i < s.size(); i += 2)
    {
        unsigned v = 0;
        auto r = std::from_chars(s.data() + i, s.data() + i + 2, v, 16);
        require(r.ec == std::errc{} && r.ptr == s.data() + i + 2, "无效游标");
        out += static_cast<char>(v);
    }
    return out;
}
std::string hash_text(const std::string &s)
{
    std::array<unsigned char, 32> digest{};
    if (EVP_Digest(s.data(), s.size(), digest.data(), nullptr, EVP_sha256(), nullptr) != 1)
        throw std::runtime_error("SHA-256 unavailable");
    return hex(digest.data(), digest.size());
}
int64_t unix_seconds()
{
    return duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
}
std::string text(const Json &j, const char *key)
{
    require(j.contains(key) && j.at(key).is_string(), "字段缺失或类型错误");
    return j.at(key).get<std::string>();
}
bool ascii_id(const std::string &s, size_t max, bool alnum = false)
{
    if (s.empty() || s.size() > max)
        return false;
    for (unsigned char c : s)
    {
        if (alnum)
        {
            if (!(c >= 'a' && c <= 'z') && !(c >= 'A' && c <= 'Z') && !(c >= '0' && c <= '9'))
                return false;
        }
        else if (c < 33 || c > 126 || c == '"')
            return false;
    }
    return true;
}
std::string derive(const std::string &password, const std::string &salt)
{
    std::array<unsigned char, 32> digest{};
    if (PKCS5_PBKDF2_HMAC(password.data(), int(password.size()),
                          reinterpret_cast<const unsigned char *>(salt.data()), int(salt.size()), 210000,
                          EVP_sha256(), digest.size(), digest.data()) != 1)
        throw std::runtime_error("password derivation failed");
    return hex(digest.data(), digest.size());
}
void set_merge_checks(Transaction &tx, const std::string &user, Json &account, const std::string &password)
{
    // Reuse the account's comparison salt across branches, even after deletion.
    // Old snapshots can have several distinct salts; derive once per salt, not per snapshot.
    std::map<std::string, std::set<std::string>> historical;
    for (const auto &value : tx.snapshot_values("U" + user))
        for (const auto &[salt, hash] : password_checks(Json::parse(value)))
            historical[salt].insert(hash);
    const auto login_salt = text(account, "salt");
    PasswordChecks checks;
    for (const auto &[salt, hashes] : historical)
    {
        auto hash = salt == login_salt ? text(account, "hash") : derive(password, salt);
        // One common salt suffices for new archives. Keep another old-format
        // comparison only if it actually proves equality to a retained password.
        if (checks.empty() || hashes.contains(hash))
            checks.emplace(salt, std::move(hash));
    }
    account["merge_checks"] = std::move(checks);
}
void set_password(Transaction &tx, const std::string &user, Json &account, const std::string &password)
{
    constexpr std::string_view allowed = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_";
    try
    {
        expect(password.size()).ge(1u).And.le(30u);
        expect(password).toBeConsistedOf(allowed);
    }
    catch (const std::invalid_argument &)
    {
        throw Failure(400, "密码须为 1 至 30 位英文字母、数字或下划线");
    }
    account["salt"] = random_token();
    account["hash"] = derive(password, account.at("salt"));
    account["version"] = random_token();
    account.erase("legacy");
    set_merge_checks(tx, user, account, password);
}
bool verifies(const Json &account, const std::string &password)
{
    if (password.empty() || password.size() > 256)
        return false;
    if (account.contains("legacy"))
    {
        uint64_t h = 5381;
        for (unsigned char c : "sjtu_case_salt")
            h = h * 33 + c;
        for (unsigned char c : password)
            h = h * 33 + c;
        return account.at("legacy") == std::to_string(h);
    }
    auto digest = derive(password, account.at("salt"));
    auto &saved = account.at("hash").get_ref<const std::string &>();
    return digest.size() == saved.size() && CRYPTO_memcmp(digest.data(), saved.data(), saved.size()) == 0;
}
std::optional<Json> record(Transaction &tx, const std::string &key)
{
    auto value = tx.get(key);
    return value ? std::optional(Json::parse(*value)) : std::nullopt;
}
int integer(std::string_view s, int low, int high)
{
    int v = 0;
    auto r = std::from_chars(s.data(), s.data() + s.size(), v);
    require(r.ec == std::errc{} && r.ptr == s.data() + s.size() && v >= low && v <= high,
            "数字超出范围或格式不正确");
    return v;
}
std::string iso(year_month_day d)
{
    char out[20];
    std::snprintf(out, sizeof(out), "%04d-%02u-%02u", int(d.year()), unsigned(d.month()), unsigned(d.day()));
    return out;
}
year_month_day today()
{
    std::time_t now = std::time(nullptr);
    std::tm t{};
#ifdef _WIN32
    localtime_s(&t, &now);
#else
    localtime_r(&now, &t);
#endif
    return year(t.tm_year + 1900) / (t.tm_mon + 1) / t.tm_mday;
}
std::string date_value(std::string_view s)
{
    auto a = s.find('-'), b = s.rfind('-');
    require(a >= 1 && a <= 4 && b > a && b - a <= 3 && b < s.size() && s.size() - b <= 3, "日期格式不正确");
    auto d = year(integer(s.substr(0, a), 1, 9999)) / integer(s.substr(a + 1, b - a - 1), 1, 12) /
             integer(s.substr(b + 1), 1, 31);
    require(d.ok(), "日期不存在");
    return iso(d);
}
// Decode at Unicode code-point boundaries for validation and Chinese substring postings.
std::vector<std::string> characters(const std::string &s, size_t max)
{
    require(s.size() <= 4 * max, "姓名或节点过长");
    std::vector<std::string> chars;
    for (size_t i = 0; i < s.size();)
    {
        unsigned char c = s[i];
        require(c < 128 || (c >= 0xc2 && c <= 0xf4), "无效 UTF-8");
        size_t n = c < 128 ? 1 : c < 224 ? 2 : c < 240 ? 3 : 4;
        require(i + n <= s.size(), "无效 UTF-8");
        unsigned cp = n == 1 ? c : c & ((1U << (7 - n)) - 1);
        for (size_t j = 1; j < n; ++j)
        {
            unsigned char next = s[i + j];
            require((next & 192) == 128, "无效 UTF-8");
            cp = (cp << 6) | (next & 63);
        }
        require((n != 3 || cp >= 0x800) && (n != 4 || cp >= 0x10000), "无效 UTF-8");
        bool visible = (cp >= 33 && cp <= 126 && cp != 34);
        bool chinese = (cp >= 0x3400 && cp <= 0x4dbf) || (cp >= 0x4e00 && cp <= 0x9fff) ||
                       (cp >= 0x20000 && cp <= 0x2a6df) || (cp >= 0x2a700 && cp <= 0x2b73f) ||
                       (cp >= 0x2b740 && cp <= 0x2b81f) || (cp >= 0x2b820 && cp <= 0x2ceaf) ||
                       (cp >= 0x2ceb0 && cp <= 0x2ebef) || (cp >= 0x30000 && cp <= 0x323af);
        require(visible || chinese || cp == 0xb7 || cp == 0x2014 || cp == 0xff08 || cp == 0xff09 ||
                    cp == 0xff1a,
                "姓名或节点包含不支持的字符");
        chars.push_back(s.substr(i, n));
        i += n;
    }
    require(chars.size() <= max, "姓名或节点过长");
    return chars;
}
Json new_case()
{
    return {{"uid", random_token()},  {"client", ""},          {"counterpart", ""}, {"third_party", nullptr},
            {"assign_date", nullptr}, {"judge_date", nullptr}, {"timenode", ""},    {"is_closed", false}};
}
void patch_case(Json &c, const Json &args, bool importing)
{
    for (auto key : {"case_id", "client", "counterpart", "third_party", "assign_date", "judge_date",
                     "timenode", "is_closed"})
        if (args.contains(key))
            c[key] = args.at(key);
    require(ascii_id(text(c, "case_id"), 60), "卷宗号不合法");
    std::set<std::string> names;
    for (auto key : {"client", "counterpart", "third_party"})
    {
        if (std::string_view(key) == "third_party" && c[key].is_null())
            continue;
        auto name = text(c, key);
        characters(name, 60);
        if (!name.empty())
            require(names.insert(name).second, "三个姓名不能重复");
    }
    characters(text(c, "timenode"), 13);
    require(c.at("is_closed").is_boolean(), "结案状态应为布尔值");
    for (auto key : {"assign_date", "judge_date"})
        if (!c[key].is_null())
            c[key] = date_value(text(c, key));
    require(importing || c["assign_date"].is_null() || c["judge_date"].is_null() ||
                c["assign_date"] <= c["judge_date"],
            "结案日期不能早于委托日期");
    c["version"] = random_token();
}
std::string next_prefix(std::string prefix)
{
    while (!prefix.empty() && static_cast<unsigned char>(prefix.back()) == 255)
        prefix.pop_back();
    if (!prefix.empty())
        prefix.back() = char(static_cast<unsigned char>(prefix.back()) + 1);
    return prefix;
}
Rows indexes(const Json &c)
{
    auto uid = text(c, "uid");
    Rows keys{{"I" + text(c, "case_id"), uid}};
    auto posting = [&](std::string prefix) { keys.emplace(prefix + '\0' + text(c, "case_id"), uid); };
    posting(c.at("is_closed") == true ? "S1" : "S0");
    if (!c.at("judge_date").is_null())
        posting("D" + text(c, "judge_date"));
    for (auto key : {"client", "counterpart", "third_party"})
        if (!c.at(key).is_null())
            for (auto &ch : characters(text(c, key), 60))
                posting("N" + ch);
    return keys;
}
void change_indexes(Transaction &tx, const Rows &before, const Rows &after)
{
    for (const auto &[key, uid] : before)
        if (!after.contains(key))
            tx.erase(key);
    for (const auto &[key, uid] : after)
        if (!before.contains(key))
        {
            if (key.front() == 'I')
                require(!tx.get(key), "卷宗号已存在", 409);
            tx.put(key, uid);
        }
}
Json save(Transaction &tx, const Json &args, bool create, bool importing = false)
{
    Json c;
    Rows before;
    if (create)
        c = new_case();
    else
    {
        auto old = record(tx, "C" + text(args, "uid"));
        require(old.has_value(), "记录已被删除", 409);
        require(old->at("version") == text(args, "version"), "其他用户已修改此卷，草稿已保留，请重新载入核对",
                409);
        c = *old;
        before = indexes(c);
    }
    patch_case(c, args, importing);
    change_indexes(tx, before, indexes(c));
    tx.put("C" + text(c, "uid"), c.dump());
    return c;
}
Json list_cases(Transaction &tx, const Json &args, bool cli_show)
{
    auto number = args.value("case_id", std::string{}), name = args.value("name", std::string{});
    auto status = args.value("closed", std::string{});
    require(status.empty() || status == "0" || status == "1", "无效案件状态");
    auto now = today();
    std::string since, until = iso(now);
    if (args.contains("dis_time"))
    {
        auto count = integer(text(args, "dis_time"), 0, 2147483647);
        auto earliest = sys_days(year(1) / 1 / 1);
        since = iso(year_month_day(std::max(earliest, sys_days(now) - days(count))));
    }
    std::string prefix = "I", lo = prefix, hi = "J";
    bool date_order = false;
    if (!number.empty())
    {
        require(ascii_id(number, 60), "卷宗号不合法");
        lo = "I" + number;
        hi = lo + '\0';
    }
    else if (!name.empty())
    {
        auto chars = characters(name, 60);
        prefix = "N" + chars.front() + '\0';
        lo = prefix;
        hi = next_prefix(lo);
    }
    else if (!status.empty())
    {
        prefix = "S" + status + '\0';
        lo = prefix;
        hi = next_prefix(lo);
    }
    else if (!since.empty())
    {
        date_order = true;
        lo = "D" + since;
        hi = next_prefix("D" + until);
    }
    auto after = unhex(args.value("cursor", std::string{}));
    if (!after.empty())
    {
        require(ascii_id(after, 60), "无效游标");
        if (!date_order)
            lo = std::max(lo, prefix + after + '\0');
    }
    // The original CLI show command returns the complete result from one read
    // transaction; the web UI returns keyset-paginated subsets.
    size_t limit = cli_show ? SIZE_MAX - 1 : integer(args.value("limit", std::string("100")), 1, 500);
    size_t batch_size = cli_show ? 256 : limit + 1;
    Rows selected;
    while (lo < hi)
    {
        Rows batch;
        if (!number.empty())
        {
            if (auto uid = tx.get(lo))
                batch.emplace(lo, *uid);
        }
        else
            batch = tx.range(lo, hi, batch_size);
        if (batch.empty())
            break;
        for (const auto &[k, uid] : batch)
        {
            // All posting keys end in the visible case number. A date range
            // spans several dates, so keep just the smallest limit+1 numbers.
            auto id = k.substr(date_order ? k.find('\0') + 1 : prefix.size());
            if (id <= after)
                continue;
            if (!date_order && (!name.empty() || !since.empty() || !status.empty()))
            {
                auto obj = record(tx, "C" + uid);
                if (!obj)
                    throw std::runtime_error("orphan case index");
                auto &c = *obj;
                if (!status.empty() && (c.at("is_closed") == true) != (status == "1"))
                    continue;
                if (!since.empty() &&
                    (c["judge_date"].is_null() || c["judge_date"] < since || c["judge_date"] > until))
                    continue;
                if (!name.empty())
                {
                    bool match = false;
                    for (auto key : {"client", "counterpart", "third_party"})
                        if (c[key].is_string() && (cli_show ? c[key] == name
                                                            : c[key].get_ref<const std::string &>().find(
                                                                  name) != std::string::npos))
                            match = true;
                    if (!match)
                        continue;
                }
            }
            selected.emplace(id, uid);
            if (selected.size() > limit + 1)
                selected.erase(std::prev(selected.end()));
        }
        if ((!date_order && selected.size() > limit) || !number.empty() || batch.size() < batch_size)
            break;
        lo = batch.rbegin()->first + '\0';
    }
    Json cases = Json::array(), cursor = nullptr;
    if (selected.size() > limit)
    {
        selected.erase(std::prev(selected.end()));
        const auto &last = selected.rbegin()->first;
        cursor = hex(reinterpret_cast<const unsigned char *>(last.data()), last.size());
    }
    for (const auto &[id, uid] : selected)
    {
        auto c = record(tx, "C" + uid);
        if (!c)
            throw std::runtime_error("orphan case index");
        cases.push_back(*c);
    }
    return {{"cases", cases}, {"next", cursor}};
}
Json merge_fields(const std::string &data)
{
    auto obj = Json::parse(data);
    obj.erase("version");
    obj.erase("uid");
    return obj;
}
bool same_merge_state(Transaction &tx, const std::string &key, const Json &a, const Json &b)
{
    if (key.front() != 'U' || !a.contains("salt") || !b.contains("salt"))
        return a == b;
    if (a.at("level") != b.at("level"))
        return false;
    return tx.equivalent_credentials(key.substr(1), login_verifier(a), login_verifier(b));
}
Rows new_case_keys_by_number(const Rows &branch, const Rows &base)
{
    Rows keys;
    for (const auto &[key, data] : branch)
        if (key.front() == 'C' && !base.contains(key))
            keys.emplace(text(Json::parse(data), "case_id"), key);
    return keys;
}
Rows::const_iterator match_ancestor(const Rows &branch, const Rows &new_cases, const std::string &key,
                                    const Json &base)
{
    auto same = branch.find(key);
    if (same != branch.end() || key.front() != 'C')
        return same;
    // The original UID is gone. Only a non-ancestral UID can be a rebuild:
    // another ancestor renamed to this number still belongs to its own slot.
    auto rebuilt = new_cases.find(text(base, "case_id"));
    return rebuilt == new_cases.end() ? branch.end() : branch.find(rebuilt->second);
}
void merge(Transaction &tx, const std::string &name)
{
    auto branches = tx.branches(name);
    auto current_cases = new_case_keys_by_number(branches.current, branches.base);
    auto incoming_cases = new_case_keys_by_number(branches.incoming, branches.base);
    std::map<std::string, std::optional<Json>> changes;
    for (const auto &[key, data] : branches.base)
    {
        auto base = merge_fields(data);
        auto ours = match_ancestor(branches.current, current_cases, key, base);
        auto theirs = match_ancestor(branches.incoming, incoming_cases, key, base);
        if (theirs == branches.incoming.end())
        {
            if (ours != branches.current.end())
                changes[ours->first] = std::nullopt;
            continue;
        }
        // Consume the local copy even when deletion wins, so a matched rebuild
        // cannot be imported a second time as an independent addition.
        auto matched = branches.incoming.extract(theirs);
        if (ours == branches.current.end())
            continue;
        auto fields = merge_fields(matched.mapped());
        if (!same_merge_state(tx, key, fields, base))
        {
            require(same_merge_state(tx, key, merge_fields(ours->second), base), "双方修改了同一对象", 409);
            // Keep the UID that actually underwent a rename, so a later merge
            // can still follow that ancestor even if its old number is reused.
            bool renamed = key.front() == 'C' && fields.at("case_id") != base.at("case_id");
            const auto &target = renamed ? matched.key() : ours->first;
            if (target != ours->first)
                changes[ours->first] = std::nullopt;
            changes[target] = std::move(fields);
        }
    }
    for (const auto &[key, data] : branches.incoming)
    {
        auto old = changes.find(key);
        bool vacated = old != changes.end() && !old->second;
        require(!branches.current.contains(key) || vacated, "双方新增了同一对象", 409);
        changes[key] = merge_fields(data);
    }
    // Remove all obsolete keys first so that legal renames do not depend on iteration order.
    for (auto &[key, value] : changes)
        if (key.front() == 'C')
        {
            auto old = branches.current.find(key);
            if (old != branches.current.end())
                change_indexes(tx, indexes(Json::parse(old->second)), {});
        }
    for (auto &[key, value] : changes)
    {
        if (!value)
        {
            tx.erase(key);
            continue;
        }
        (*value)["version"] = random_token();
        if (key.front() == 'C')
        {
            (*value)["uid"] = key.substr(1);
            change_indexes(tx, {}, indexes(*value));
        }
        tx.put(key, value->dump());
    }
    tx.invalidate_sessions();
}
} // namespace

std::string random_token()
{
    std::array<unsigned char, 24> bytes{};
    if (RAND_bytes(bytes.data(), bytes.size()) != 1)
        throw std::runtime_error("random generator unavailable");
    return hex(bytes.data(), bytes.size());
}
Archive::Archive(const std::filesystem::path &folder, std::string_view default_password)
    : store(folder / "archive.db")
{
    store.run(
        [&](Transaction &tx)
        {
            initial_password.clear();
            if (tx.get("Uroot"))
                return;
            auto old = read_legacy(folder);
            Json root = {{"level", 7}, {"version", random_token()}};
            if (old.root_hash)
                root["legacy"] = *old.root_hash;
            else
            {
                const char *configured = std::getenv("ARCHIVEDB_ADMIN_PASSWORD");
                if (configured && *configured)
                    set_password(tx, "root", root, configured);
                else if (!default_password.empty())
                    set_password(tx, "root", root, std::string(default_password));
                else
                {
                    initial_password = random_token().substr(0, 30);
                    set_password(tx, "root", root, initial_password);
                }
            }
            tx.put("Uroot", root.dump());
            for (auto &c : old.cases)
                save(tx, c, true, true);
            tx.audit("root", "initialize");
        },
        true);
}
Archive::Login Archive::login(const std::string &user, const std::string &password)
{
    require(ascii_id(user, 60), "登录失败", 401);
    Session session;
    int level = 0;
    auto token = random_token();
    store.run(
        [&](Transaction &tx)
        {
            auto obj = record(tx, "U" + user);
            require(obj && verifies(*obj, password), "登录失败", 401);
            if (!obj->contains("merge_checks"))
            {
                if (obj->contains("legacy"))
                    set_password(tx, user, *obj, password);
                else
                    set_merge_checks(tx, user, *obj, password);
                tx.put("U" + user, obj->dump());
            }
            level = obj->at("level");
            session = {user, text(*obj, "version"), tx.session_epoch(), steady_clock::now() + hours(8)};
            if (store.distributed())
            {
                auto now = unix_seconds();
                tx.save_login(hash_text(token), {user, session.credential_version, session.epoch}, now, now + 8 * 3600);
            }
        });
    if (store.distributed())
        return {token, level};
    std::lock_guard guard(lock);
    std::erase_if(sessions, [](const auto &item) { return item.second.expires <= steady_clock::now(); });
    sessions.emplace(token, std::move(session));
    return {token, level};
}
void Archive::logout(const std::string &token)
{
    if (store.distributed())
    {
        store.run([&](Transaction &tx) { tx.revoke_login(hash_text(token)); });
        return;
    }
    std::lock_guard guard(lock);
    sessions.erase(token);
}
Json Archive::call(const std::string &token, const std::string &op, const Json &args, const std::string &request_id)
{
    require(args.is_object(), "请求应为 JSON 对象");
    Session session;
    const bool distributed = store.distributed();
    if (!distributed)
    {
        std::lock_guard guard(lock);
        auto it = sessions.find(token);
        require(it != sessions.end() && it->second.expires > steady_clock::now(), "未登录或会话已过期", 401);
        session = it->second;
    }
    else
        require(token.size() == 48, "未登录或会话已过期", 401);
    std::string token_hash = distributed ? hash_text(token) : std::string{};
    std::string fingerprint;
    if (!request_id.empty())
    {
        require(op == "create" || op == "update" || op == "delete", "该操作不支持 Idempotency-Key");
        require(request_id.size() <= 64 && request_id.find_first_not_of(
                    "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") == request_id.npos,
                "无效的 Idempotency-Key");
        fingerprint = hash_text(op + "\n" + args.dump());
    }
    Json result;
    std::optional<int64_t> new_epoch;
    std::optional<std::string> new_credential_version;
    store.run(
        [&](Transaction &tx)
        {
            new_epoch.reset();
            new_credential_version.reset();
            if (distributed)
            {
                auto identity = tx.login_identity(token_hash, unix_seconds());
                require(identity.has_value(), "未登录或会话已过期", 401);
                session.user = identity->user;
                session.credential_version = identity->credential;
                session.epoch = identity->epoch;
            }
            auto account = record(tx, "U" + session.user);
            require(session.epoch == tx.session_epoch() && account &&
                        account->at("version") == session.credential_version,
                    "会话已失效，请重新登录", 401);
            auto admin = [&] { require(account->at("level") == 7, "需要 7 级管理员权限", 403); };
            std::string receipt_key;
            auto now = unix_seconds();
            if (!request_id.empty())
            {
                receipt_key = hash_text(session.user + '\0' + session.credential_version + '\0' +
                                        std::to_string(session.epoch) + '\0' + request_id);
                if (auto prior = tx.case_receipt(receipt_key, now))
                {
                    auto saved = Json::parse(*prior);
                    require(saved.at("digest") == fingerprint, "该请求号已用于其他操作", 409);
                    result = saved.at("result");
                    return;
                }
            }
            result = {{"ok", true}};
            if (op == "session")
            {
                result["user"] = session.user;
                result["level"] = account->at("level");
                return;
            }
            if (op == "case")
            {
                auto c = record(tx, "C" + text(args, "uid"));
                require(c.has_value(), "卷宗已删除", 404);
                result = *c;
                return;
            }
            if (op == "select")
            {
                auto id = text(args, "case_id");
                require(ascii_id(id, 60), "卷宗号不合法");
                if (auto uid = tx.get("I" + id))
                    result = Json::parse(tx.get("C" + *uid).value());
                else
                {
                    result = save(tx, {{"case_id", id}}, true);
                    tx.audit(session.user, "select create " + id);
                }
                result["ok"] = true;
                result["selected"] = id;
                return;
            }
            if (op == "cases" || op == "show")
            {
                result = list_cases(tx, args, op == "show");
                return;
            }
            if (op == "update" || op == "delete")
                require(args.contains("uid") && args.contains("version"), "请提交所编辑卷宗的 uid 和 version",
                        428);
            if (op == "create" || op == "update")
                result = save(tx, args, op == "create");
            else if (op == "delete")
            {
                auto old = record(tx, "C" + text(args, "uid"));
                require(old && old->at("version") == text(args, "version"), "记录版本冲突", 409);
                change_indexes(tx, indexes(*old), {});
                tx.erase("C" + text(args, "uid"));
            }
            else if (op == "passwd")
            {
                require(args.value("user", session.user) == session.user, "只能修改本账号密码", 403);
                require(verifies(*account, text(args, "old_password")), "旧密码错误", 403);
                set_password(tx, session.user, *account, text(args, "new_password"));
                tx.put("U" + session.user, account->dump());
                new_credential_version = text(*account, "version");
            }
            else if (op == "adminpasswd")
            {
                admin();
                auto id = text(args, "user");
                auto target = record(tx, "U" + id);
                require(target.has_value(), "账号不存在", 404);
                set_password(tx, id, *target, text(args, "new_password"));
                tx.put("U" + id, target->dump());
                if (id == session.user)
                    new_credential_version = text(*target, "version");
            }
            else if (op == "useradd" || op == "userdel")
            {
                admin();
                auto id = text(args, "user");
                require(ascii_id(id, 60, true) && id != "root", "账号不合法或为保留账号");
                auto existing = tx.get("U" + id);
                if (op == "userdel")
                {
                    require(existing.has_value(), "账号不存在", 404);
                    tx.erase("U" + id);
                }
                else
                {
                    require(!existing, "账号已存在", 409);
                    require(args.contains("level") && args["level"].is_number_integer() &&
                                (args["level"] == 1 || args["level"] == 7),
                            "权限应为 1 或 7");
                    Json obj = {{"level", args["level"]}};
                    set_password(tx, id, obj, text(args, "password"));
                    tx.put("U" + id, obj.dump());
                }
            }
            else if (op == "snapshots")
            {
                admin();
                result["snapshots"] = tx.snapshots();
                return;
            }
            else if (op == "snapshot")
            {
                admin();
                auto action = text(args, "action"), id = text(args, "id");
                require(ascii_id(id, 16, true), "快照名须为 1 至 16 位英文字母或数字");
                if (action == "create")
                    tx.create(id);
                else if (action == "delete")
                    tx.forget(id);
                else if (action == "restore")
                    tx.restore(id);
                else if (action == "merge")
                    merge(tx, id);
                else
                    throw Failure(400, "未知快照操作");
                if (action == "restore" || action == "merge")
                    new_epoch = tx.session_epoch();
                tx.audit(session.user, "snapshot " + action + " " + id);
                return;
            }
            else
                throw Failure(404, "未知操作");
            tx.audit(session.user, op);
            if (!receipt_key.empty())
                tx.save_case_receipt(receipt_key, Json{{"digest", fingerprint}, {"result", result}}.dump(), now);
            if (distributed && new_credential_version)
                tx.update_login_credential(token_hash, *new_credential_version);
        },
        op == "snapshot" || !request_id.empty());
    if (distributed)
        return result;
    if (new_epoch)
    {
        std::lock_guard guard(lock);
        std::erase_if(sessions, [&](const auto &item) { return item.second.epoch < *new_epoch; });
    }
    if (new_credential_version)
    {
        std::lock_guard guard(lock);
        auto it = sessions.find(token);
        if (it != sessions.end() && it->second.credential_version == session.credential_version)
            it->second.credential_version = *new_credential_version;
    }
    return result;
}
} // namespace archive
