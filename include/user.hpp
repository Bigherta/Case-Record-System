#pragma once
#ifndef USER_HPP
#define USER_HPP

#include <cstdio>
#include <cstring>
#include <string>
#include "storage.hpp"


class user
{
public:
    // 定长数组长度按“标准要求最大长度 * 4 + 1(\0)”设置，
    // 用于为未来可能的多字节字符（如 UTF-8 中文）预留空间。
    static constexpr std::size_t kStdPasswordMaxLen = 30;
    static constexpr std::size_t kBufPassword = kStdPasswordMaxLen * 4 + 1;
    char password[kBufPassword]{}; // 存储盐化哈希后的密码字符串
    int privilegeLevel = 0; // 0: visitor, 7: manager
    user() {}
    user(const std::string &password_, int privilegeLevel_ = 0) : privilegeLevel(privilegeLevel_)
    {
        std::snprintf(password, sizeof(password), "%s", password_.c_str());
    }
};

class UserManager
{
public:
    /**
     * @brief 构造函数，初始化 UserManager 对象
     */
    UserManager();

    // 返回经过固定盐处理的 djb2 风格哈希（字符串形式）
    std::string HashPassword(const std::string &password_);

    bool count();
    /**
     * @brief 用户登录操作
     * @param userID_ 用户ID
     * @param password_ 用户密码
     * @return true 登录成功
     * @return false 登录失败（用户不存在或密码错误）
     */
    bool login(const std::string &userID_, const std::string &password_);

    /**
     * @brief 用户登出操作
     * @return true 登出成功
     * @return false 当前没有用户登录
     */
    bool logout();
    /**
     * @brief 修改用户密码
     * @param userID_ 用户ID
     * @param cur_Password_ 当前密码
     * @param new_Password_ 新密码
     * @return true 修改成功
     * @return false 当前密码错误或用户不存在
     */
    bool passwd(const std::string &userID_, const std::string &cur_Password_, const std::string &new_Password_);

    /**
     * @brief 获取当前登录用户对象
     * @return user& 当前用户的引用
     */
    user &getCurrentUser();

    /**
        * @brief 获取当前选中的卷宗
        * @return std::string& 当前选中的卷宗 case_id
     */
        std::string &getSelectedCaseId();

        bool is_valid_to_getSelectedCaseId();

    void exit();

private:
    /// 用户数据库，使用 MemoryRiver 存储 user 对象
    MemoryRiver<user> userDatabase;
    /// 当前登录用户
    user currentUser;
};

#endif
