#ifndef FOO_HEAP_HPP
#define FOO_HEAP_HPP


#include <cstddef>
#include <memory>
#include <vector>

#include <foo/value.hpp>


namespace foo
{
    class Heap
    {
    public:
        Heap() = default;
        Heap(const Heap&) = delete;
        Heap& operator=(const Heap&) = delete;

        ValueRef create(Value::Storage storage);

        ValueRef copy(const ValueRef& value);

        bool due() const { return _made_since >= _threshold; }

        size_t collect();

        size_t tracked() const;

        ValueRef duplicate(const ValueRef& value);

        void track(const ValueRef& value);

        void set_threshold(size_t count) { _minimum = _threshold = count; }

    private:
        std::vector<std::weak_ptr<Value>> _registry;
        size_t _made_since = 0;
        size_t _minimum = 20'000;
        size_t _threshold = 20'000;
    };
}


#endif //FOO_HEAP_HPP