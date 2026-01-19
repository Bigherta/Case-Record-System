#pragma once

#include <cstdio>
#include <cstdlib>
#include <endian.h>
#include <iostream>

using namespace std;

/// 每个月的天数（1-based：month_days[1] 表示 1 月天数；2 月需结合闰年额外处理）
const int month_days[] = {0, 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};

/**
 * @brief 日期类（公历）。
 *
 * 约定与边界：
 * - 默认构造得到 1900-1-1。
 * - 若构造参数非法（月份越界/日越界），会回退为 1900-1-1。
 * - `operator-(Date, Date)` 返回两个日期相差的“天数”（a 在 b 之后为正，之前为负）。
 */
class Date
{
private:
    int _year;
    int _month;
    int _day;

public:
    /**
     * @brief 默认构造函数。
     * @details 生成默认日期 1900-1-1。
     */
    Date();

    /**
     * @brief 构造指定日期。
     * @param yy 年
     * @param mm 月（1-12）
     * @param dd 日（根据月份/闰年校验）
     * @details 若参数不合法，则回退为 1900-1-1。
     */
    Date(int yy, int mm, int dd);

    /**
     * @brief 判断是否为闰年。
     * @param yy 年
     * @return true 表示闰年
     */
    static bool IsRunYear(int yy);

    /**
     * @brief 日期加上若干天。
     * @param days 天数（允许为 0；若为负数，行为等价于减去对应天数）
     * @return 新日期（不修改原对象）
     */
    Date operator+(int days);

    /**
     * @brief 日期减去若干天。
     * @param days 天数（允许为 0；若为负数，行为等价于加上对应天数）
     * @return 新日期（不修改原对象）
     */
    Date operator-(int days);

    /**
     * @brief 两个日期相减得到天数差。
     * @return a - b 的结果；若 a<b 则为负。
     */
    friend int operator-(const Date a, const Date b);

    /** @brief 前置自增：日期 +1 天（修改自身并返回引用）。 */
    Date &operator++();

    /** @brief 后置自增：日期 +1 天（返回自增前的副本）。 */
    Date operator++(int x);

    /** @brief 前置自减：日期 -1 天（修改自身并返回引用）。 */
    Date &operator--();

    /** @brief 后置自减：日期 -1 天（返回自减前的副本）。 */
    Date operator--(int x);

    /**
     * @brief 小于比较，用于排序。
     * @return 若 a 的年月日严格早于 b，返回 true。
     */
    friend bool operator<(const Date a, const Date b);

    /**
     * @brief 输出日期。
     * @details 格式为 yyyy-m-d（不补零）。
     */
    friend ostream &operator<<(ostream &os, const Date &obj);
};
