#include "../include/user.hpp"

#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <sys/types.h>

namespace
{
    constexpr const char kSalt[] = "sjtu_case_salt";
}

std::string UserManager::HashPassword(const std::string &password_)
{
    uint64_t hash = 5381;
    for (unsigned char c: kSalt)
        hash = (hash * 33u) + c;
    for (unsigned char c: password_)
        hash = (hash * 33u) + c;
    return std::to_string(hash);
}

namespace
{
    int root_pos() { return 2 * static_cast<int>(sizeof(int)); }

    std::string &selected_case_id_singleton()
    {
        static std::string selected;
        return selected;
    }
} // namespace

UserManager::UserManager()
{
    userDatabase.initialise(resolve_data_path("data/userData"));
    // 初始化时保证存在默认管理员账户 root（单用户模型）
    if (!count())
    {
        user admin(HashPassword("88888888"), 7);
        userDatabase.write(admin);
    }
}

bool UserManager::count() { return userDatabase.end() > root_pos(); }


// 用户登录
bool UserManager::login(const std::string &userID_, const std::string &password_)
{
    // 仅支持 root 用户（与当前 user.hpp 的单用户数据结构保持一致）
    if (userID_ != "root")
        return false;

    if (!count())
        return false;

    user temp{};
    if (!userDatabase.read(temp, root_pos()))
        return false;
    // 只允许输入正确密码登录
    if (password_.empty() || HashPassword(password_) != temp.password)
        return false;

    currentUser = temp;
    selected_case_id_singleton().clear();
    return true;
}

// 用户登出
bool UserManager::logout()
{
    if (currentUser.privilegeLevel < 1)
        return false;

    currentUser = user();
    selected_case_id_singleton().clear();
    return true;
}

// 修改密码：支持用户自己修改或管理员修改他人密码
bool UserManager::passwd(const std::string &userID_, const std::string &cur_Password_, const std::string &new_Password_)
{
    if (cur_Password_.size() > 30 || new_Password_.size() > 30 || new_Password_.empty())
        return false;

    // 检查密码字符合法性
    if (!cur_Password_.empty())
        for (char ch: cur_Password_)
            if (!std::isalnum(ch) && ch != '_')
                return false;

    if (!new_Password_.empty())
        for (char ch: new_Password_)
            if (!std::isalnum(ch) && ch != '_')
                return false;

    if (userID_ != "root")
        return false;

    if (currentUser.privilegeLevel < 1)
        return false;

    if (!count())
        return false;

    user temp{};
    if (!userDatabase.read(temp, root_pos()))
        return false;

    // 权限检查：管理员可以不提供旧密码
    if (currentUser.privilegeLevel < 7 && cur_Password_.empty())
        return false;

    // 验证旧密码（如果提供）
    if (!cur_Password_.empty())
        if (HashPassword(cur_Password_) != temp.password)
            return false;

    const std::string new_hash = HashPassword(new_Password_);
    std::snprintf(temp.password, sizeof(temp.password), "%s", new_hash.c_str());
    userDatabase.update(temp, root_pos());
    std::snprintf(currentUser.password, sizeof(currentUser.password), "%s", new_hash.c_str());
    return true;
}

// 获取当前登录用户
user &UserManager::getCurrentUser() { return currentUser; }

std::string &UserManager::getSelectedCaseId() { return selected_case_id_singleton(); }

bool UserManager::is_valid_to_getSelectedCaseId() { return currentUser.privilegeLevel >= 1; }

void UserManager::exit()
{
    currentUser = user();
    selected_case_id_singleton().clear();
}
