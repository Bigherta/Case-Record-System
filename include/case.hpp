#pragma once
#ifndef CASE_HPP
#define CASE_HPP
#include <cstdio>
#include <cstring>
#include <ostream>
#include <string>
#include "date.hpp"

/**
 * @class Case
 * @brief 表示案件卷宗的类，包含卷宗号、当事人、对方当事人、第三方、日期与状态信息。
 */
class Case
{
private:
    // 说明：定长数组长度按“标准要求最大长度 * 4 + 1(\0)”设置，
    // 用于为未来可能的多字节字符（如 UTF-8 中文）预留空间。
    // 当前实现的输入校验仍以标准要求的“字符数”限制为准。
    static constexpr std::size_t kStdIdMaxLen = 60;
    static constexpr std::size_t kStdNameMaxLen = 60;
    static constexpr std::size_t kStdTimeNodeMaxLen = 13;

    static constexpr std::size_t kBufId = kStdIdMaxLen * 4 + 1;
    static constexpr std::size_t kBufName = kStdNameMaxLen * 4 + 1;
    static constexpr std::size_t kBufTimeNode = kStdTimeNodeMaxLen * 4 + 1;

    char case_id[kBufId]{}; ///< 卷宗号
    char client[kBufName]{}; ///< 当事人
    char counterpart[kBufName]{}; ///< 对方当事人
    char third_party[kBufName]{}; ///< 第三方
    char timenode[kBufTimeNode]{}; ///< 时间节点
    bool is_closed = false; ///< 是否结案
    Date assign_date{}; ///< 委托日期
    Date judge_date{}; ///< 判决日期
public:
    std::string get_case_id() const;
    std::string get_client() const;
    std::string get_counterpart() const;
    std::string get_third_party() const;
    Date get_assign_date() const;
    Date get_judge_date() const;
    std::string get_timenode() const;
    bool get_is_closed() const;

    void set_case_id(const std::string &case_id_);
    void set_client(const std::string &client_);
    void set_counterpart(const std::string &counterpart_);
    void set_third_party(const std::string &third_party_);
    void set_assign_date(const Date &assign_date_);
    void set_judge_date(const Date &judge_date_);
    void set_timenode(const std::string &timenode_);
    void set_is_closed(bool closed);

    Case();
    explicit Case(const std::string &case_id_);
    Case(const Case &other);

    bool operator<(const Case &other) const;
    bool operator==(const Case &other) const;
    Case &operator=(const Case &other);
    friend std::ostream &operator<<(std::ostream &os, const Case &other);
};

#endif
