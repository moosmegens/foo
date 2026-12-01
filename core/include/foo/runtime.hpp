#ifndef FOO_RUNTIME_HPP
#define FOO_RUNTIME_HPP


#include <foo/error.hpp>

#include <deque>
#include <format>
#include <functional>
#include <span>
#include <stdexcept>
#include <foo/heap.hpp>
#include <foo/resolver.hpp>
#include <foo/value.hpp>


namespace foo
{
    class Runtime;


    inline ValueRef make_void()                 { return make<Value>(Value::Storage{std::monostate{}}); }
    inline ValueRef make_bool(bool b)           { return make<Value>(Value::Storage{b}); }
    inline ValueRef make_int(int64_t i)         { return make<Value>(Value::Storage{i}); }
    inline ValueRef make_float(double d)        { return make<Value>(Value::Storage{d}); }
    inline ValueRef make_string(std::string s)  { return make<Value>(Value::Storage{std::move(s)}); }

    [[noreturn]] inline void type_error(const Value&)
    {
        throw std::runtime_error(std::format("got wrong type"));
    }

    template<class T>
    T& expect(Value& v)
    {
        if (auto* p = std::get_if<T>(&v.v))
            return *p;

        type_error(v);
    }

    template<class T>
    T& native_cast(Value& v)
    {
        if (auto* p = dynamic_cast<T*>(expect<Rc<Native>>(v).get()))
            return *p;

        throw std::runtime_error("wrong native type");
    }

    inline bool&        as_bool  (const ValueRef& r) { return expect<bool>(*r); }
    inline int64_t&     as_int   (const ValueRef& r) { return expect<int64_t>(*r); }
    inline double&      as_float (const ValueRef& r) { return expect<double>(*r); }
    inline std::string& as_string(const ValueRef& r) { return expect<std::string>(*r); }
    inline Array&       as_array (const ValueRef& r) { return expect<Array>(*r); }
    inline Map&         as_map   (const ValueRef& r) { return expect<Map>(*r); }
    inline Set&         as_set   (const ValueRef& r) { return expect<Set>(*r); }

    using Args = std::span<const ValueRef>;
    using NativeFn =
        std::function<ValueRef(Runtime&, Args, const FunctionSig&)>;

    class NativeTable
    {
    public:
        struct Info
        {
            std::string api;
            std::string explanation;
            std::string example;
        };

        void set(NativeFunctionId id, NativeFn fn, const Info& info = {})
        {
            if (id >= _fns.size())
                _fns.resize(static_cast<size_t>(id) + 1);

            if (id >= _infos.size())
                _infos.resize(static_cast<size_t>(id) + 1);


            _fns[id] = std::move(fn);
            _infos[id] = info;
        }

        bool has(NativeFunctionId id) const
        {
            return id < _fns.size() && _fns[id];
        }

        const NativeFn* get(NativeFunctionId id) const
        {
            if (id >= _fns.size())
                return nullptr;

            return &_fns[id];
        }

        const Info get_info(NativeFunctionId id) const
        {
            if (id >= _fns.size())
                return {};

            return _infos[id];
        }

        [[nodiscard]] const std::vector<Info>& get_infos() const
        {
            return _infos;
        }

        [[nodiscard]] const std::vector<NativeFn>& get_fns() const
        {
            return _fns;
        }

    private:
        std::vector<NativeFn> _fns;
        std::vector<Info> _infos;
    };


    struct RuntimeError
    {
        std::string what;

        int file_index;
        SourceSpan span;
    };


    struct RuntimeInput
    {
        ResolveOutput resolver_info;
        NativeTable native_table;

        size_t max_depth = 256;
    };

    class Runtime
    {
    public:
        Runtime(RuntimeInput input);
        ~Runtime();

        std::optional<FunctionId> find_function(std::string_view name) const;
        Result<ValueRef, RuntimeError> call(FunctionId fn, Args args);
        Result<ValueRef, RuntimeError> call(std::string_view name, Args args);

        ValueRef call_closure(const ValueRef& fn, std::vector<ValueRef> args);

        ValueRef create_value(Value::Storage storage);

        ValueRef copy_value(const ValueRef& value);

        Heap& heap();

        const TypeTable& types() const;

        const ResolveOutput& resolved() const;

        Runtime(const Runtime&) = delete;
        Runtime& operator=(const Runtime&) = delete;

    private:
        class Runner;
        std::unique_ptr<Runner> _runner;

    };
}


#endif //FOO_RUNTIME_HPP