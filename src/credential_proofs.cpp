#include "credential_proofs.hpp"
#include <algorithm>

namespace archive
{
Verifier login_verifier(const nlohmann::json &account)
{
    return {account.at("salt").get<std::string>(), account.at("hash").get<std::string>()};
}
PasswordChecks password_checks(const nlohmann::json &account)
{
    auto checks = account.find("merge_checks");
    if (checks != account.end() && checks->is_object() && !checks->empty() &&
        std::all_of(checks->begin(), checks->end(), [](const auto &digest) { return digest.is_string(); }))
        return checks->get<PasswordChecks>();
    // An initial (or pre-upgrade) PBKDF2 verifier is its own comparison reference.
    if (account.contains("salt"))
        return {login_verifier(account)};
    return {};
}
CredentialClasses retained_credential_classes(const CredentialClasses &previous,
                                             const std::set<std::string> &versions)
{
    if (versions.size() < 2)
        return {};
    std::map<Verifier, std::vector<Verifier>> links;
    auto link = [&](const Verifier &a, const Verifier &b)
    {
        if (a != b)
        {
            links[a].push_back(b);
            links[b].push_back(a);
        }
    };
    std::map<int64_t, Verifier> representatives;
    for (const auto &[verifier, group] : previous)
    {
        auto [it, first] = representatives.emplace(group, verifier);
        if (!first)
            link(it->second, verifier);
    }

    std::set<Verifier> reachable, logins;
    for (const auto &version : versions)
    {
        auto account = nlohmann::json::parse(version, nullptr, false);
        if (!account.contains("salt") || !account.at("salt").is_string() ||
            !account.contains("hash") || !account.at("hash").is_string())
            continue;
        const auto login = login_verifier(account);
        logins.insert(login);
        reachable.insert(login);
        for (const auto &check : password_checks(account))
        {
            reachable.insert(check);
            link(login, check);
        }
    }

    // Traverse whole classes before dropping unreachable members: the only path
    // between two surviving verifiers may go through a now-deleted witness.
    CredentialClasses kept;
    std::set<Verifier> visited;
    int64_t group = 0;
    for (const auto &start : logins)
    {
        if (!visited.insert(start).second)
            continue;
        std::vector<Verifier> pending{start}, members;
        size_t live_logins = 0;
        while (!pending.empty())
        {
            auto current = std::move(pending.back());
            pending.pop_back();
            if (reachable.contains(current))
                members.push_back(current);
            live_logins += logins.count(current);
            for (const auto &next : links[current])
                if (visited.insert(next).second)
                    pending.push_back(next);
        }
        // A lone login already carries its own comparisons in its account record.
        if (live_logins > 1)
        {
            ++group;
            for (const auto &member : members)
                kept.emplace(member, group);
        }
    }
    return kept;
}
} // namespace archive
