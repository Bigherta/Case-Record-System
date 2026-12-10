#pragma once
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace archive
{
using Rows = std::map<std::string, std::string>;
using Verifier = std::pair<std::string, std::string>; // (salt, PBKDF2 digest)
struct Failure : std::runtime_error
{
    int status;
    Failure(int code, const std::string &why) : runtime_error(why), status(code) {}
};
class Store;
class Transaction
{
  public:
    std::optional<std::string> get(const std::string &key);
    // Distinct values of one key in all retained snapshots, including unnamed ancestors.
    std::set<std::string> snapshot_values(const std::string &key);
    // Lower bound is inclusive; upper bound is exclusive. Empty upper means EOF.
    Rows range(const std::string &lower, const std::string &upper, size_t limit = SIZE_MAX);
    void put(const std::string &key, const std::string &value);
    void erase(const std::string &key);
    int64_t session_epoch() const;
    struct LoginIdentity
    {
        std::string user, credential;
        int64_t epoch;
    };
    std::optional<LoginIdentity> login_identity(const std::string &token_hash, int64_t now);
    void save_login(const std::string &token_hash, const LoginIdentity &identity, int64_t now, int64_t expires);
    void revoke_login(const std::string &token_hash);
    void update_login_credential(const std::string &token_hash, const std::string &credential);
    std::optional<std::string> case_receipt(const std::string &key, int64_t now);
    void save_case_receipt(const std::string &key, const std::string &value, int64_t now);
    void audit(const std::string &user, const std::string &operation);
    std::vector<std::string> snapshots();
    void create(const std::string &name);
    void restore(const std::string &name);
    void forget(const std::string &name);
    // Merge domain records, never derived indexes or the audit journal.
    struct Branches
    {
        Rows base, current, incoming;
    };
    Branches branches(const std::string &name);
    // Compare published branch credentials in the same maintenance transaction as branches().
    bool equivalent_credentials(const std::string &user, const Verifier &left, const Verifier &right);
    void invalidate_sessions();

  private:
    friend class Store;
    struct Impl;
    explicit Transaction(Impl &state) : p(state) {}
    Impl &p;
};
class Store
{
  public:
    explicit Store(const std::filesystem::path &file, size_t cache_pages = 256);
    ~Store();
    Store(const Store &) = delete;
    bool distributed() const;
    // The callback may be retried on an optimistic validation failure; side
    // effects outside the transaction must only be published after this returns.
    void run(const std::function<void(Transaction &)> &work, bool maintenance = false);

  private:
    friend struct Transaction::Impl;
    struct Impl;
    std::unique_ptr<Impl> p;
};
} // namespace archive
