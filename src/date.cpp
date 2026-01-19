#include "../include/date.hpp"

Date::Date()
{
	_year = 1900;
	_month = 1;
	_day = 1;
}

Date::Date(int yy, int mm, int dd)
{
	if (mm > 12 || mm < 1)
	{
		_year = 1900;
		_month = 1;
		_day = 1;
	}
	else if (mm != 2)
	{
		if (dd < 1 || dd > month_days[mm])
		{
			_year = 1900;
			_month = 1;
			_day = 1;
		}
		else
		{
			_year = yy;
			_month = mm;
			_day = dd;
		}
	}
	else
	{
		if (IsRunYear(yy))
		{
			if (dd < 1 || (dd > month_days[mm] + 1))
			{
				_year = 1900;
				_month = 1;
				_day = 1;
			}
			else
			{
				_year = yy;
				_month = mm;
				_day = dd;
			}
		}
		else
		{
			if (dd < 1 || (dd > month_days[mm]))
			{
				_year = 1900;
				_month = 1;
				_day = 1;
			}
			else
			{
				_year = yy;
				_month = mm;
				_day = dd;
			}
		}
	}
}

bool Date::IsRunYear(int yy)
{
	if ((yy % 4 == 0 && yy % 100 != 0) || (yy % 400 == 0))
		return true;
	else
		return false;
}

Date Date::operator+(int days)
{
	Date temp = *this;
	for (int i = 1; i <= days; i++)
		temp++;
	return temp;
}

Date Date::operator-(int days)
{
	Date temp = *this;
	for (int i = 1; i <= days; i++)
		temp--;
	return temp;
}

int operator-(const Date a, const Date b)
{
	int days = 0;
	Date temp_a = a, temp_b = b;
	while (temp_b < a || temp_a < b)
	{
		temp_a++, temp_b++;
		days++;
	}
	return days;
}

Date &Date::operator++()
{
	_day++;
	if (_day > month_days[_month] && _day != 29)
	{
		_month++;
		_day = 1;
		if (_month > 12)
		{
			_year++;
			_month = 1;
		}
	}
	else if (_day > month_days[_month] && _day == 29)
	{
		if (!IsRunYear(_year))
		{
			_day = 1;
			_month++;
		}
	}
	return *this;
}

Date Date::operator++(int x)
{
	Date temp = *this;
	_day++;
	if (_day > month_days[_month] && _day != 29)
	{
		_month++;
		_day = 1;
		if (_month > 12)
		{
			_year++;
			_month = 1;
		}
	}
	else if (_day > month_days[_month] && _day == 29)
	{
		if (!IsRunYear(_year))
		{
			_day = 1;
			_month++;
		}
	}
	return temp;
}

Date &Date::operator--()
{
	_day--;
	if (_day < 1)
	{
		if (_month > 1)
		{
			_month--;
			_day = month_days[_month];
			if (_month == 2 && IsRunYear(_year))
			{
				_day++;
			}
		}
		else
		{
			_year--;
			_month = 12;
			_day = 31;
		}
	}
	return *this;
}

Date Date::operator--(int x)
{
	Date temp = *this;
	_day--;
	if (_day < 1)
	{
		if (_month > 1)
		{
			_month--;
			_day = month_days[_month];
			if (_month == 2 && IsRunYear(_year))
			{
				_day++;
			}
		}
		else
		{
			_year--;
			_month = 12;
			_day = 31;
		}
	}
	return temp;
}

bool operator<(const Date a, const Date b)
{
	if (a._year < b._year)
		return true;
	if (a._year > b._year)
		return false;
	if (a._month < b._month)
		return true;
	if (a._month > b._month)
		return false;
	if (a._day < b._day)
		return true;
	return false;
}

ostream &operator<<(ostream &os, const Date &obj)
{
	os << obj._year << '-' << obj._month << '-' << obj._day;
	return os;
}
