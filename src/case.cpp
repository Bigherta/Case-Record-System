#include "../include/case.hpp"

#include <cstdio>
#include <cstring>
#include <ostream>
#include <string>

std::string Case::get_case_id() const { return std::string(case_id); }
std::string Case::get_client() const { return std::string(client); }
std::string Case::get_counterpart() const { return std::string(counterpart); }
std::string Case::get_third_party() const { return std::string(third_party); }
Date Case::get_assign_date() const { return assign_date; }
Date Case::get_judge_date() const { return judge_date; }
std::string Case::get_timenode() const { return std::string(timenode); }
bool Case::get_is_closed() const { return is_closed; }

void Case::set_case_id(const std::string &case_id_) { std::snprintf(case_id, sizeof(case_id), "%s", case_id_.c_str()); }

void Case::set_client(const std::string &client_) { std::snprintf(client, sizeof(client), "%s", client_.c_str()); }

void Case::set_counterpart(const std::string &counterpart_)
{
    std::snprintf(counterpart, sizeof(counterpart), "%s", counterpart_.c_str());
}

void Case::set_third_party(const std::string &third_party_)
{
    std::snprintf(third_party, sizeof(third_party), "%s", third_party_.c_str());
}

void Case::set_assign_date(const Date &assign_date_) { assign_date = assign_date_; }
void Case::set_judge_date(const Date &judge_date_) { judge_date = judge_date_; }

void Case::set_timenode(const std::string &timenode_)
{
    std::snprintf(timenode, sizeof(timenode), "%s", timenode_.c_str());
}

void Case::set_is_closed(bool closed) { is_closed = closed; }

Case::Case() = default;

Case::Case(const std::string &case_id_) { set_case_id(case_id_); }

Case::Case(const Case &other)
{
    std::strncpy(case_id, other.case_id, sizeof(case_id));
    std::strncpy(client, other.client, sizeof(client));
    std::strncpy(counterpart, other.counterpart, sizeof(counterpart));
    std::strncpy(third_party, other.third_party, sizeof(third_party));
    assign_date = other.assign_date;
    judge_date = other.judge_date;
    std::strncpy(timenode, other.timenode, sizeof(timenode));
    is_closed = other.is_closed;
}

Case &Case::operator=(const Case &other)
{
    if (this != &other)
    {
        std::strncpy(case_id, other.case_id, sizeof(case_id));
        std::strncpy(client, other.client, sizeof(client));
        std::strncpy(counterpart, other.counterpart, sizeof(counterpart));
        std::strncpy(third_party, other.third_party, sizeof(third_party));
        assign_date = other.assign_date;
        judge_date = other.judge_date;
        std::strncpy(timenode, other.timenode, sizeof(timenode));
        is_closed = other.is_closed;
    }
    return *this;
}

bool Case::operator<(const Case &other) const { return std::strcmp(this->case_id, other.case_id) < 0; }

bool Case::operator==(const Case &other) const { return std::strcmp(this->case_id, other.case_id) == 0; }

std::ostream &operator<<(std::ostream &os, const Case &other)
{
    os << std::string(other.case_id) << '\t' << std::string(other.client) << '\t' << std::string(other.counterpart)
       << '\t' << std::string(other.third_party) << '\t' << other.assign_date << '\t' << other.judge_date << '\t'
       << std::string(other.timenode) << '\t' << (other.is_closed ? "已结案" : "未结案") << '\n';
    return os;
}
