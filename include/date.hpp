#include <cstdio>
#include <cstdlib>
#include <endian.h>
#include <iostream>
using namespace std;
const int month_days[] = {0, 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
class Date
{
private:
    int _year;
    int _month;
    int _day;

public:
    // 构造函数
    Date();
    Date(int yy, int mm, int dd);
    // 判断是否为闰年
    static bool IsRunYear(int yy);
    // 一个日期加上一个天数
    Date operator+(int days);
    // 一个日期减去一个天数
    Date operator-(int days);
    friend int operator-(const Date a, const Date b);
    // 前置++
    Date &operator++();
    // 后置++
    Date operator++(int x);
    // 前置--
    Date &operator--();
    // 后置--
    Date operator--(int x);
    //<重载
    friend bool operator<(const Date a, const Date b);
    // 重载输出运算符
    friend ostream &operator<<(ostream &os, const Date &obj);
    // 以上仅为提示，不代表你需要完成所有，你也可以添加其他需要的函数。
};
