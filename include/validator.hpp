#pragma once
#include <concepts>
#include <cwchar>
#include <memory>
#include <regex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#if WCHAR_MAX < 0x10ffff
#include <srell.hpp>
#endif

namespace archive::validation
{
template <class T> inline constexpr bool is_string = false;
template <class Char, class Traits, class Allocator>
inline constexpr bool is_string<std::basic_string<Char, Traits, Allocator>> = true;

template <class S>
using StringView = std::basic_string_view<typename S::value_type, typename S::traits_type>;

template <class T> class Validator
{
    using Value = std::remove_cvref_t<T>;
    T value_;
    bool negated_ = false;

    Validator &check(bool matches)
    {
        if (matches == negated_)
            throw std::invalid_argument("validation failed");
        return *this;
    }

  public:
    explicit Validator(T &&value) : value_(std::forward<T>(value)) {}
    // Each connector must refer to its own validator, including after a copy or move.
    Validator(const Validator &other) requires std::is_copy_constructible_v<T>
        : value_(other.value_), negated_(other.negated_) {}
    Validator(Validator &&other) requires std::is_move_constructible_v<T>
        : value_(std::forward<T>(other.value_)), negated_(other.negated_) {}

    Validator &And = *this;
    Validator &Or = *this;
    Validator &but = *this;
    Validator &operator()() noexcept { return *this; } // Also accepts .And(), .Or(), .but().
    Validator &Not() noexcept
    {
        negated_ = !negated_;
        return *this;
    }

    template <class U> Validator &toBe(const U &other) { return check(static_cast<bool>(value_ == other)); }

    // Only a polymorphic base carries runtime type information for a downcast.
    template <class U>
        requires (std::same_as<Value, std::remove_cv_t<U>> ||
                  (std::derived_from<U, Value> && std::is_polymorphic_v<Value>))
    Validator &toBe()
    {
        if constexpr (std::same_as<Value, std::remove_cv_t<U>>)
            return check(true);
        else
            return check(dynamic_cast<const volatile U *>(std::addressof(value_)) != nullptr);
    }

    template <class First, class... Rest> Validator &toBeOneOf(const First &first, const Rest &...rest)
    {
        return check((static_cast<bool>(value_ == first) || ... || static_cast<bool>(value_ == rest)));
    }
    template <class U> Validator &le(const U &upper) { return check(static_cast<bool>(value_ <= upper)); }
    template <class U> Validator &ge(const U &lower) { return check(static_cast<bool>(value_ >= lower)); }

    template <class S = Value> requires is_string<Value>
    Validator &toBeConsistedOf(StringView<S> alphabet)
    {
        return check(value_.find_first_not_of(alphabet) == Value::npos);
    }

    template <class S = Value> requires is_string<Value>
    Validator &toMatch(StringView<S> pattern)
    {
        using Char = typename S::value_type;
        if constexpr (std::same_as<Char, char> || std::same_as<Char, wchar_t>)
        {
            std::basic_regex<Char> regex(pattern.begin(), pattern.end());
            return check(std::regex_match(value_.begin(), value_.end(), regex));
        }
#if WCHAR_MAX < 0x10ffff
        else if constexpr (std::same_as<Char, char32_t>)
        {
            // On Windows, converting to wstring would split a single UTF-32 '.' match in two.
            srell::u32regex regex(pattern.begin(), pattern.end());
            return check(srell::regex_match(value_.begin(), value_.end(), regex));
        }
#endif
        else
        {
            // Standard locales supply regex facets for char and wchar_t, not for char8/16/32_t.
            std::wstring text(value_.begin(), value_.end());
            std::wstring expression(pattern.begin(), pattern.end());
            return check(std::regex_match(text, std::wregex(expression)));
        }
    }
};
} // namespace archive::validation

// Borrow lvalues (preserving dynamic type), and own temporaries used in a saved validator.
template <class T> [[nodiscard]] auto expect(T &&value)
{
    return archive::validation::Validator<T>(std::forward<T>(value));
}
