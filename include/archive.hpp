#pragma once
#include "page_store.hpp"
#include <nlohmann/json.hpp>
#include <chrono>
#include <mutex>
#include <string_view>
#include <unordered_map>

namespace archive
{
using Json = nlohmann::json;
std::string random_token();
std::filesystem::path data_directory();
struct Legacy
{
    std::optional<std::string> root_hash;
    std::vector<Json> cases;
};
Legacy read_legacy(const std::filesystem::path &folder);
class Archive
{
  public:
    explicit Archive(const std::filesystem::path &folder, std::string_view default_password = {});
    std::string initial_password;
    struct Login
    {
        std::string token;
        int level;
    };
    Login login(const std::string &user, const std::string &password);
    void logout(const std::string &token);
    Json call(const std::string &token, const std::string &operation, const Json &args = Json::object(),
              const std::string &request_id = {});

  private:
    struct Session
    {
        std::string user, credential_version;
        int64_t epoch;
        std::chrono::steady_clock::time_point expires;
    };
    Store store;
    std::mutex lock;
    std::unordered_map<std::string, Session> sessions;
};
} // namespace archive
