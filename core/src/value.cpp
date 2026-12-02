#include <foo/value.hpp>

#include <foo/util/overloaded.hpp>

#include <algorithm>
#include <cmath>
#include <compare>
#include <format>
#include <unordered_map>
#include <variant>

namespace foo
{
    bool is_container(const Value::Storage& s)
    {
        return std::holds_alternative<Array>(s) || std::holds_alternative<Tuple>(s)
            || std::holds_alternative<Map>(s) || std::holds_alternative<Set>(s)
            || std::holds_alternative<Struct>(s) || std::holds_alternative<Boxed>(s)
            || std::holds_alternative<Closure>(s) || std::holds_alternative<Cell>(s)
            || std::holds_alternative<Ref>(s);
    }

    void for_each_child(const Value& value, const std::function<void(const ValueRef&)>& visit)
    {
        std::visit(overload{
            [&](const Array& a)     { for (const ValueRef& e : a.items) visit(e); },
            [&](const Tuple& t)     { for (const ValueRef& e : t.items) visit(e); },
            [&](const Struct& s)    { for (const ValueRef& e : s.fields) visit(e); },
            [&](const Set& s)       { for (const ValueRef& e : s.items) visit(e); },
            [&](const Map& m)       { for (const auto& [k, e] : m.items) { visit(k); visit(e); } },
            [&](const Boxed& b)     { visit(b.v); },
            [&](const Cell& c)      { visit(c.v); },
            [&](const Closure& c)   { for (const ValueRef& e : *c.captured) visit(e); },
            [&](const Ref& r)       { visit(r.target); },
            [](const auto&) {}
        }, value.v);
    }

    namespace
    {
        using Ord = std::strong_ordering;
        using Storage = Value::Storage;


        class Comparer
        {
        public:
            Ord compare(const Value& a, const Value& b)
            {
                if (a.v.index() != b.v.index())
                    return a.v.index() <=> b.v.index();

                if (&a == &b)
                    return Ord::equal;

                const bool container = is_container(a.v);

                if (container && !_active.emplace(&a, &b).second)
                    return Ord::equal;

                const Ord result = std::visit([&]<typename T>(const T& x) -> Ord
                {
                    return cmp(x, std::get<std::decay_t<T>>(b.v));
                }, a.v);

                if (container)
                    _active.erase({&a, &b});

                return result;
            }

        private:
            std::set<std::pair<const Value*, const Value*>> _active;

            Ord cmp_ref(const ValueRef& a, const ValueRef& b)
            {
                return compare(*a, *b);
            }

            Ord cmp(std::monostate, std::monostate) { return Ord::equal; }
            Ord cmp(bool a, bool b) { return a <=> b; }
            Ord cmp(int64_t a, int64_t b) { return a <=> b; }

            Ord cmp(double a, double b)
            {
                if (a < b)
                    return Ord::less;

                if (a > b)
                    return Ord::greater;

                return Ord::equal;
            }

            Ord cmp(const std::string& a, const std::string& b) { return a <=> b; }

            Ord cmp(const Range& a, const Range& b)
            {
                if (auto c = cmp_ref(a.lo, b.lo); c != 0)
                    return c;

                if (auto c = cmp_ref(a.hi, b.hi); c != 0)
                    return c;

                return a.inclusive <=> b.inclusive;
            }

            Ord cmp(const Array& a, const Array& b)
            {
                return std::lexicographical_compare_three_way(
                    a.items.begin(), a.items.end(), b.items.begin(), b.items.end(), [this](const ValueRef& x, const ValueRef& y) { return cmp_ref(x, y); });
            }

            Ord cmp(const Tuple& a, const Tuple& b)
            {
                return std::lexicographical_compare_three_way(
                    a.items.begin(), a.items.end(), b.items.begin(), b.items.end(), [this](const ValueRef& x, const ValueRef& y) { return cmp_ref(x, y); });
            }

            Ord cmp(const Map& a, const Map& b)
            {
                return std::lexicographical_compare_three_way(
                    a.items.begin(), a.items.end(), b.items.begin(), b.items.end(),
                    [this](const auto& x, const auto& y) -> Ord
                    {
                        if (auto c = cmp_ref(x.first, y.first); c != 0)
                            return c;

                        return cmp_ref(x.second, y.second);
                    });
            }

            Ord cmp(const Set& a, const Set& b)
            {
                return std::lexicographical_compare_three_way(
                    a.items.begin(), a.items.end(), b.items.begin(), b.items.end(),
                    [this](const auto& x, const auto& y) -> Ord { return cmp_ref(x, y); });
            }

            Ord cmp(const Struct& a, const Struct& b)
            {
                return std::lexicographical_compare_three_way(
                    a.fields.begin(), a.fields.end(), b.fields.begin(), b.fields.end(), [this](const ValueRef& x, const ValueRef& y) { return cmp_ref(x, y); });
            }

            Ord cmp(const EnumValue& a, const EnumValue& b)
            {
                if (auto c = a.id <=> b.id; c != 0)
                    return c;

                return a.index <=> b.index;
            }

            Ord cmp(const Rc<Native>& a, const Rc<Native>& b) { return a->compare(*b); }

            Ord cmp(const Boxed& a, const Boxed& b)
            {
                if (auto c = a.type <=> b.type; c != 0)
                    return c;

                return cmp_ref(a.v, b.v);
            }

            Ord cmp(const Cell& a, const Cell& b) { return cmp_ref(a.v, b.v); }
            Ord cmp(const Ref& a, const Ref& b) { return cmp_ref(a.target, b.target); }

            Ord cmp(const Closure& a, const Closure& b)
            {
                if (auto c = std::compare_three_way{}(a.lambda, b.lambda); c != 0)
                    return c;

                return std::lexicographical_compare_three_way(
                    a.captured->begin(), a.captured->end(), b.captured->begin(), b.captured->end(), [this](const ValueRef& x, const ValueRef& y) { return cmp_ref(x, y); });
            }
        };

        void show(std::string& o, const Value& v, bool nested, const ResolveOutput* names, std::vector<const Value*>& path);

        void show_inner(std::string& o, const Value& v, bool nested, const ResolveOutput* names, std::vector<const Value*>& path)
        {
            auto child = [&](const ValueRef& r) { show(o, *r, true, names, path); };

            std::visit(overload{
                [&](std::monostate)         { o += "void"; },
                [&](bool b)                 { o += b ? "true" : "false"; },
                [&](int64_t i)              { o += std::format("{}", i); },
                [&](double d)               { o += std::format("{}", d); },
                [&](const std::string& s)
                {
                    if (nested) { o += '"'; o += s; o += '"'; }
                    else o += s;
                },
                [&](const Range& r)
                {
                    child(r.lo);
                    o += r.inclusive ? "..=" : "..";
                    child(r.hi);
                },
                [&](const Array& a)
                {
                    o += '[';
                    for (size_t i = 0; i < a.items.size(); ++i)
                    {
                        if (i) o += ", ";
                        child(a.items[i]);
                    }
                    o += ']';
                },
                [&](const Tuple& t)
                {
                    o += '(';
                    for (size_t i = 0; i < t.items.size(); ++i)
                    {
                        if (i) o += ", ";
                        child(t.items[i]);
                    }
                    o += ')';
                },
                [&](const Map& m)
                {
                    o += '{';
                    bool first = true;
                    for (const auto& [k, e] : m.items)
                    {
                        if (!first) o += ", ";
                        first = false;
                        child(k);
                        o += ": ";
                        child(e);
                    }
                    o += '}';
                },
                [&](const Set& s)
                {
                    o += '{';
                    bool first = true;
                    for (const auto& i : s.items)
                    {
                        if (!first) o += ", ";
                        first = false;
                        child(i);
                    }
                    o += '}';
                },
                [&](const Struct& s)
                {
                    o += '{';
                    for (size_t i = 0; i < s.fields.size(); ++i)
                    {
                        if (i) o += ", ";
                        child(s.fields[i]);
                    }
                    o += '}';
                },
                [&](const EnumValue& e)
                {
                    if (names && e.id >= 0 && static_cast<size_t>(e.id) < names->enums.size())
                    {
                        const EnumInfo& info = names->enums[static_cast<size_t>(e.id)];

                        if (e.index >= 0 && static_cast<size_t>(e.index) < info.variants.size())
                        {
                            o += info.path.back();
                            o += "::";
                            o += info.variants[static_cast<size_t>(e.index)];
                            return;
                        }
                    }

                    o += "<enum>";
                },
                [&](const Rc<Native>&)      { o += "<native>"; },
                [&](const Boxed& b)         { show(o, *b.v, nested, names, path); },
                [&](const Cell& c)          { show(o, *c.v, nested, names, path); },
                [&](const Ref& r)           { show(o, *r.target, nested, names, path); },
                [&](const Closure&)         { o += "<fn>"; }
            }, v.v);
        }

        void show(std::string& o, const Value& v, bool nested, const ResolveOutput* names, std::vector<const Value*>& path)
        {
            if (!is_container(v.v))
                return show_inner(o, v, nested, names, path);

            if (std::ranges::find(path, &v) != path.end())
            {
                o += "...";
                return;
            }

            path.push_back(&v);
            show_inner(o, v, nested, names, path);
            path.pop_back();
        }
    }

    std::strong_ordering operator<=>(const Value& a, const Value& b)
    {
        return Comparer{}.compare(a, b);
    }

    bool operator==(const Value& a, const Value& b)
    {
        return (a <=> b) == 0;
    }

    std::string to_string(const Value& v, const ResolveOutput* names)
    {
        std::string out;
        std::vector<const Value*> path;
        show(out, v, false, names, path);
        return out;
    }
}