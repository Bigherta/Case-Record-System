#pragma once
#ifndef TOKEN_HPP
#define TOKEN_HPP

#include <memory>
#include <string>
#include <vector>

/**
 * @enum TokenType
 * @brief 枚举指令或关键字类型，用于解析用户输入
 */
enum TokenType {
    LOGIN,       ///< 登录指令
    LOGOUT,      ///< 登出指令
    PASSWD,      ///< 修改密码指令
   
    SHOW,        ///< 显示指令
    SELECT,      ///< 选中指令
    MODIFY,      ///< 修改指令

    // 卷宗字段
    CASE_ID,
    CLIENT,
    COUNTERPART,
    THIRD_PARTY,
    ASSIGN_DATE,
    JUDGE_DATE,
    TIMENODE,
    IS_CLOSED,
   
    TEXT,        ///< 文本类型
    EXIT,        ///< 退出指令
    BLANK,       ///< 空白类型
};

/**
 * @brief 将关键字字符串匹配到 TokenType 枚举
 * @param text 输入的字符串
 * @return 匹配的 TokenType，如果未匹配返回 BLANK
 */
TokenType matchTokenType(const std::string &text);

/**
 * @struct Token
 * @brief 封装词法分析得到的基本单元
 */
struct Token {
    TokenType type{TokenType::BLANK}; ///< Token 类型
    std::string text{};                ///< 原始文本内容
    int column{0};                     ///< 在输入行中的列位置
};

/**
 * @class TokenStream
 * @brief 封装 Token 流，用于指令解析
 */
class TokenStream {
public:
    /**
     * @brief 默认构造函数
     */
    TokenStream() = default;

    /**
     * @brief 构造函数，使用移动语义初始化 Token 流
     * @param tokens 需要初始化的 Token 向量
     */
    explicit TokenStream(std::vector<Token> &&tokens);

    /**
     * @brief 查看当前 Token，不移动游标
     * @return std::shared_ptr<Token> 当前 Token 指针
     */
    const std::shared_ptr<Token> peek() const;

    /**
     * @brief 获取当前 Token，并移动游标到下一个
     * @return std::shared_ptr<Token> 当前 Token 指针
     */
    const std::shared_ptr<Token> get();

    /**
     * @brief 获取 Token 流的大小
     * @return int Token 数量
     */
    int size() const;

    /**
     * @brief 向 Token 流中推入新的 Token
     * @param token 要添加的 Token
     */
    void push(Token &&token);

private:
    std::vector<Token> tokens_{}; ///< 存储 Token 的向量
    int cursor_{0};                ///< 当前游标位置
};

#endif // TOKEN_HPP
