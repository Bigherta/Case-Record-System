#include "validator.hpp"
#include <iostream>
#include <memory_resource>

namespace
{
template <class F> void must_reject(const char *label, F test)
{
    try
    {
        test();
    }
    catch (const std::invalid_argument &)
    {
        return;
    }
    throw std::runtime_error(std::string("accepted: ") + label);
}

struct Base
{
    virtual ~Base() = default;
};
struct Child : Base {};
struct Grandchild : Child {};
struct Unrelated {};
struct Plain {};
struct PlainChild : Plain {};

template <class T, class U> concept CanTestType = requires(T &value) { expect(value).template toBe<U>(); };
template <class T> concept CanTestString = requires(T &value) { expect(value).toMatch("x"); };
template <class T> concept CanTestEmptySet = requires(T &value) { expect(value).toBeOneOf(); };
static_assert(CanTestType<const Base, Child> && CanTestType<Plain, Plain>);
static_assert(!CanTestType<Base, Unrelated> && !CanTestType<Child, Base>);
static_assert(!CanTestType<Plain, PlainChild>); // No RTTI through a non-polymorphic base reference.
static_assert(CanTestString<std::string> && !CanTestString<int> && !CanTestEmptySet<int>);

// The validator may only use the requested comparison, not its presumed opposite.
struct Number
{
    int n;
    bool operator==(const Number &) const = default;
    bool operator<=(const Number &other) const { return n <= other.n; }
    bool operator>=(const Number &other) const { return n >= other.n; }
};

void comparisons()
{
    expect(42).ge(10).And.le(100).but.Not().toBeOneOf(2, 3, 5, 7).Or.toBe(11);
    expect(Number{4}).Not().le(Number{3}).And().ge(Number{5}).but().Not().toBeOneOf(Number{4});
    must_reject("persistent Not after Or", [] { expect(2).Not().toBe(1).Or.toBe(2); });
    must_reject("Or is only a connector", [] { expect(2).toBe(1).Or.toBe(2); });
    must_reject("empty intersection", [] { expect(4).toBeOneOf(1, 2, 3); });
    must_reject("lower bound", [] { expect(9).ge(10); });
    must_reject("upper bound", [] { expect(11).le(10); });

    Grandchild child;
    const Base &ref = child;
    expect(ref).toBe<Base>().And.toBe<Child>().And.toBe<Grandchild>();
    Base base;
    expect(base).Not().toBe<Child>();
    must_reject("wrong dynamic type", [&] { expect(base).toBe<Child>(); });
    must_reject("negated matching type", [&] { expect(ref).Not().toBe<Child>(); });

    auto original = expect(std::string("owned"));
    auto copy = original;
    copy.And.Not().toBe("other");
    original.Or.toBe("owned");
    auto moved = std::move(copy);
    moved.but.Not().toBe("owned");
    expect(std::make_unique<int>(3)).Not().toBe(nullptr);
}

void strings()
{
    expect(std::string("1024.00")).toBeConsistedOf("42.01").And.toMatch(R"(\d+\.\d{2})");
    expect(std::string{}).toBeConsistedOf("").And.toMatch("a*");
    expect(std::wstring(L"\u7532\u4e59")).toBeConsistedOf(L"\u4e59\u7532").Or().toMatch(L"[\u7532\u4e59]{2}");
    expect(std::u8string(u8"abc")).toMatch(u8"[a-z]+");
    expect(std::u16string(u"\u4e593")).toBe(u"\u4e593").And.toMatch(u"[\u7532\u4e59][0-9]");
    expect(std::u32string(U"\U00030edd"))
        .toBeConsistedOf(U"\U00030edd")
        .And.toMatch(U".")
        .And.toMatch(U"[\U00030edd]");
    expect(std::pmr::string("ab")).toMatch("a.").Not().toBeConsistedOf("a").And.toMatch("a");
    must_reject("character outside alphabet", [] { expect(std::string("ab!")).toBeConsistedOf("abc"); });
    must_reject("negated empty alphabet match", [] { expect(std::string{}).Not().toBeConsistedOf(""); });
    must_reject("substring-only regex match", [] { expect(std::wstring(L"abc")).toMatch(L"bc"); });
    must_reject("negated regex match", [] { expect(std::u16string(u"aa")).Not().toMatch(u"a+"); });
}
} // namespace

int main()
{
    try
    {
        comparisons();
        strings();
        std::cout << "Validator: chain syntax, persistent negation, runtime types, owned and borrowed values, "
                     "five character types, full regex matches and compile-time restrictions passed.\n";
    }
    catch (const std::exception &error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
