#pragma once
#include "page_store.hpp"
#include <nlohmann/json.hpp>

namespace archive
{
using PasswordChecks = std::map<std::string, std::string>;
using CredentialClasses = std::map<Verifier, int64_t>;

Verifier login_verifier(const nlohmann::json &account);
PasswordChecks password_checks(const nlohmann::json &account);
CredentialClasses retained_credential_classes(const CredentialClasses &previous,
                                             const std::set<std::string> &versions);
} // namespace archive
