#include <foo/heap.hpp>

#include <algorithm>
#include <unordered_map>

#include <foo/util/overloaded.hpp>


namespace foo
{
    ValueRef Heap::create(Value::Storage storage)
    {
        ValueRef value = make<Value>(std::move(storage));

        if (is_container(value->v))
        {
            value->tracked = true;
            _registry.push_back(value);
            _made_since++;
        }

        return value;
    }

    size_t Heap::tracked() const
    {
        return static_cast<size_t>(std::ranges::count_if(_registry, [](const auto& weak) { return !weak.expired(); }));
    }

    size_t Heap::collect()
    {
        _made_since = 0;
        
        std::vector<std::weak_ptr<Value>> alive;
        std::vector<const Value*> object;
        std::unordered_map<const Value*, size_t> index;

        for (auto& weak : _registry)
        {
            const Value* raw = weak.lock().get();

            if (!raw)
                continue;

            index.emplace(raw, alive.size());
            object.push_back(raw);
            alive.push_back(std::move(weak));
        }

        _registry = alive;

        std::vector<long> outside(alive.size());

        for (size_t i = 0; i < alive.size(); i++)
            outside[i] = alive[i].use_count();

        for (const Value* value : object)
        {
            for_each_child(*value, [&](const ValueRef& child)
            {
                if (const auto it = index.find(child.get()); it != index.end())
                    outside[it->second]--;
            });
        }

        std::vector<bool> reached(alive.size(), false);
        std::vector<size_t> pending;

        for (size_t i = 0; i < alive.size(); i++)
        {
            if (outside[i] > 0)
            {
                reached[i] = true;
                pending.push_back(i);
            }
        }

        while (!pending.empty())
        {
            const size_t i = pending.back();
            pending.pop_back();

            for_each_child(*object[i], [&](const ValueRef& child)
            {
                if (const auto it = index.find(child.get()); it != index.end() && !reached[it->second])
                {
                    reached[it->second] = true;
                    pending.push_back(it->second);
                }
            });
        }

        std::vector<ValueRef> garbage;

        for (size_t i = 0; i < alive.size(); i++)
            if (!reached[i])
                garbage.push_back(alive[i].lock());

        for (const ValueRef& value : garbage)
            value->v = std::monostate{};

        const size_t freed = garbage.size();
        garbage.clear();

        _threshold = std::max(_minimum, (alive.size() - freed) * 2);
        return freed;
    }


    namespace
    {
        using Memo = std::unordered_map<const Value*, ValueRef>;

        bool is_scalar(const Value::Storage& s)
        {
            return std::holds_alternative<std::monostate>(s) || std::holds_alternative<bool>(s)
                || std::holds_alternative<int64_t>(s) || std::holds_alternative<double>(s)
                || std::holds_alternative<std::string>(s) || std::holds_alternative<EnumValue>(s);
        }

        ValueRef copy_ref(Heap& heap, const ValueRef& original, Memo& memo, bool share_closures)
        {
            if (!original)
                return original;

            if (const auto done = memo.find(original.get()); done != memo.end())
                return done->second;

            ValueRef copy;

            auto start = [&](auto empty) -> auto&
            {
                copy = heap.create(std::move(empty));
                memo.emplace(original.get(), copy);
                return std::get<decltype(empty)>(copy->v);
            };

            std::visit(overload{
                [&](const Array& x)
                {
                    auto& out = start(Array{});
                    out.items.reserve(x.items.size());

                    for (const ValueRef& e : x.items)
                        out.items.push_back(copy_ref(heap, e, memo, share_closures));
                },
                [&](const Tuple& x)
                {
                    auto& out = start(Tuple{});
                    out.items.reserve(x.items.size());

                    for (const ValueRef& e : x.items)
                        out.items.push_back(copy_ref(heap, e, memo, share_closures));
                },
                [&](const Struct& x)
                {
                    auto& out = start(Struct{});
                    out.fields.reserve(x.fields.size());

                    for (const ValueRef& e : x.fields)
                        out.fields.push_back(copy_ref(heap, e, memo, share_closures));
                },
                [&](const Map& x)
                {
                    auto& out = start(Map{});

                    for (const auto& [k, e] : x.items)
                        out.items.emplace(copy_ref(heap, k, memo, share_closures), copy_ref(heap, e, memo, share_closures));
                },
                [&](const Set& x)
                {
                    auto& out = start(Set{});

                    for (const ValueRef& e : x.items)
                        out.items.emplace(copy_ref(heap, e, memo, share_closures));
                },
                [&](const Boxed& x)
                {
                    auto& out = start(Boxed{nullptr, x.type});
                    out.v = copy_ref(heap, x.v, memo, share_closures);
                },
                [&](const Cell& x)
                {
                    auto& out = start(Cell{});
                    out.v = copy_ref(heap, x.v, memo, share_closures);
                },
                [&](const Closure& x)
                {
                    if (share_closures)
                    {
                        copy = heap.create(x);
                        return;
                    }

                    auto& out = start(Closure{x.lambda, make<std::vector<ValueRef>>()});

                    for (const ValueRef& e : *x.captured)
                        out.captured->push_back(copy_ref(heap, e, memo, share_closures));
                },
                [&](const Range& x)
                {
                    copy = heap.create(Range(copy_ref(heap, x.lo, memo, share_closures),
                                             copy_ref(heap, x.hi, memo, share_closures), x.inclusive));
                },
                [&](const Rc<Native>& x)
                {
                    if (auto c = x->clone())
                        copy = heap.create(std::move(*c));
                    else
                        copy = heap.create(x);
                },
                [&](const auto& x) { copy = heap.create(x); }
            }, original->v);

            return copy;
        }
    }

    ValueRef Heap::copy(const ValueRef& value)
    {
        Memo memo;
        return copy_ref(*this, value, memo, false);
    }

    ValueRef Heap::duplicate(const ValueRef& value)
    {
        if (is_scalar(value->v))
            return make<Value>(value->v);

        Memo memo;
        return copy_ref(*this, value, memo, true);
    }

    void Heap::track(const ValueRef& value)
    {
        if (value->tracked || !is_container(value->v))
            return;

        value->tracked = true;
        _registry.push_back(value);
        _made_since++;
    }
}