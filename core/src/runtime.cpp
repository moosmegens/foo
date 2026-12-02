#include <foo/runtime.hpp>

#include <foo/util/overloaded.hpp>

#include <cmath>
#include <iostream>
#include <utility>

#include <foo/heap.hpp>
#include <foo/natives.hpp>



namespace foo
{

    #define FOO_TRY(name, expr)                                         \
        auto name##_result = (expr);                                    \
        if (!name##_result)                                             \
            return std::unexpected(std::move(name##_result.error()));   \
        auto name = std::move(*name##_result)

    namespace
    {
        using namespace ast;

        enum class Flow
        {
            Next, Return, Break, Continue
        };

        using ValueResult = Result<ValueRef, RuntimeError>;
        using FlowResult = Result<Flow, RuntimeError>;
        using PlaceResult = Result<ValueRef*, RuntimeError>;
        using OpResult = Result<ValueRef, std::string>;

        OpResult int_op(BinaryOp op, int64_t a, int64_t b)
        {
            const auto ua = static_cast<uint64_t>(a);
            const auto ub = static_cast<uint64_t>(b);

            switch (op)
            {
            case BinaryOp::Add:
                return make_int(static_cast<int64_t>(ua + ub));

            case BinaryOp::Sub:
                return make_int(static_cast<int64_t>(ua - ub));

            case BinaryOp::Mul:
                return make_int(static_cast<int64_t>(ua * ub));

            case BinaryOp::Div:
                if (b == 0)
                    return std::unexpected(std::string("division by zero"));

                if (b == -1)
                    return make_int(static_cast<int64_t>(0 - ua));

                return make_int(a / b);

            case BinaryOp::Mod:
                if (b == 0)
                    return std::unexpected(std::string("modulo by zero"));

                if (b == -1)
                    return make_int(0);

                return make_int(a % b);

            default:
                return std::unexpected(std::string("internal int_op: bad op"));
            }
        }

        OpResult float_op(BinaryOp op, double a, double b)
        {
            switch (op)
            {
            case BinaryOp::Add: return make_float(a + b);
            case BinaryOp::Sub: return make_float(a - b);
            case BinaryOp::Mul: return make_float(a * b);
            case BinaryOp::Div: return make_float(a / b);
            case BinaryOp::Mod: return make_float(std::fmod(a, b));

            default:
                return std::unexpected(std::string("internal float_op: bad op"));
            }
        }

        std::optional<double> number(const Value& v)
        {
            if (const auto* i = std::get_if<int64_t>(&v.v))
                return static_cast<double>(*i);

            if (const auto* d = std::get_if<double>(&v.v))
                return *d;

            return std::nullopt;
        }

        ValueRef array_concat(Heap& heap, const Array& a, const Array& b)
        {
            Array result;
            result.items.reserve(a.items.size() + b.items.size());

            for (const ValueRef& e : a.items)
                result.items.push_back(heap.duplicate(e));

            for (const ValueRef& e : b.items)
                result.items.push_back(heap.duplicate(e));

            return heap.create(std::move(result));
        }

        ValueRef set_union(Heap& heap, const Set& a, const Set& b)
        {
            Set result;
            result.items.insert(a.items.begin(), a.items.end());
            result.items.insert(b.items.begin(), b.items.end());

            return heap.create(std::move(result));
        }

        OpResult arithmetic(Heap& heap, BinaryOp op, const Value& l, const Value& r)
        {
            if (const auto* a = std::get_if<int64_t>(&l.v))
                if (const auto* b = std::get_if<int64_t>(&r.v))
                    return int_op(op, *a, *b);

            if (const auto a = number(l))
                if (const auto b = number(r))
                    return float_op(op, *a, *b);

            if (op == BinaryOp::Add)
            {
                if (const auto* a = std::get_if<std::string>(&l.v))
                    if (const auto* b = std::get_if<std::string>(&r.v))
                        return make_string(*a + *b);

                if (const auto* a = std::get_if<Array>(&l.v))
                    if (const auto* b = std::get_if<Array>(&r.v))
                        return array_concat(heap, *a, *b);

                if (const auto* a = std::get_if<Set>(&l.v))
                    if (const auto* b = std::get_if<Set>(&r.v))
                        return set_union(heap, *a, *b);
            }

            return std::unexpected(std::string("internal arithmetic: bad op"));
        }

        OpResult float_comparison(BinaryOp op, double a, double b)
        {
            switch (op)
            {
            case BinaryOp::Eq:        return make_bool(a == b);
            case BinaryOp::NotEq:     return make_bool(a != b);
            case BinaryOp::Less:      return make_bool(a < b);
            case BinaryOp::LessEq:    return make_bool(a <= b);
            case BinaryOp::Greater:   return make_bool(a > b);
            case BinaryOp::GreaterEq: return make_bool(a >= b);

            default:
                return std::unexpected(std::string("internal float_comparison: bad cmp"));
            }
        }

        OpResult comparison(BinaryOp op, const Value& l, const Value& r)
        {
            const bool ints = std::holds_alternative<int64_t>(l.v) && std::holds_alternative<int64_t>(r.v);

            if (!ints)
                if (const auto a = number(l))
                    if (const auto b = number(r))
                        return float_comparison(op, *a, *b);

            const std::strong_ordering c = l <=> r;

            switch (op)
            {
            case BinaryOp::Eq:        return make_bool(c == 0);
            case BinaryOp::NotEq:     return make_bool(c != 0);
            case BinaryOp::Less:      return make_bool(c < 0);
            case BinaryOp::LessEq:    return make_bool(c <= 0);
            case BinaryOp::Greater:   return make_bool(c > 0);
            case BinaryOp::GreaterEq: return make_bool(c >= 0);

            default:
                return std::unexpected(std::string("internal comparison: bad cmp op"));
            }
        }

        const Value& through_boxes(const Value& v)
        {
            const auto* boxed = std::get_if<Boxed>(&v.v);
            return boxed ? through_boxes(*boxed->v) : v;
        }

        bool identical(const Value& a, const Value& b)
        {
            const Value& x = through_boxes(a);
            const Value& y = through_boxes(b);

            if (&x == &y)
                return true;

            if (const auto* nx = std::get_if<Rc<Native>>(&x.v))
                if (const auto* ny = std::get_if<Rc<Native>>(&y.v))
                    return nx->get() == ny->get();

            if (is_container(x.v) || is_container(y.v))
                return false;

            const auto equal = comparison(BinaryOp::Eq, x, y);
            return equal && as_bool(*equal);
        }

        struct Frame
        {
            std::vector<ValueRef> slots;

            const std::vector<bool>* boxed = nullptr;

            int file_index = -1;

            TypeId ret = BaseTypes::Void;

            Rc<std::vector<ValueRef>> captures;
        };

        struct FramePopHelper
        {
            std::deque<Frame>& frames;
            ~FramePopHelper() { frames.pop_back(); }
        };

        template<class M, class K>
        const auto& lookup(const M& m, const K* key, const char* what)
        {
            auto it = m.find(key);
            if (it == m.end())
                throw std::runtime_error(std::format("internal: unresolved {}", what));

            return it->second;
        }

        std::optional<size_t> index_in(int64_t i, size_t size)
        {
            if (i < 0 || static_cast<uint64_t>(i) >= size)
                return std::nullopt;

            return static_cast<size_t>(i);
        }

        const ParamSig* param_for(const FunctionSig& sig, size_t arg)
        {
            if (arg < sig.params.size())
                return &sig.params[arg];

            if (sig.variadic && !sig.params.empty())
                return &sig.params.back();

            return nullptr;
        }

        bool callable(RefKind k)
        {
            return k == RefKind::Function || k == RefKind::Method || k == RefKind::Native
                || k == RefKind::NativeMethod || k == RefKind::Closure || k == RefKind::InterfaceMethod;
        }
    }

    class Runtime::Runner
    {
    public:
        Runner(Runtime& rt, RuntimeInput input)
            : _rt(rt), _input(std::move(input))
        {
        }

        std::optional<FunctionId> find_function(std::string_view name) const
        {
            const auto& functions = resolved().functions;

            for (size_t i = 0; i < functions.size(); i++)
                if (!functions[i].is_method && functions[i].owner_type == EmptyType
                    && functions[i].decl && functions[i].decl->name == name)
                    return static_cast<FunctionId>(i);

            return std::nullopt;
        }

        const RuntimeInput& get_input() const
        {
            return _input;
        }

        Heap& heap() { return _heap; }

        ValueRef create(Value::Storage storage) { return _heap.create(std::move(storage)); }

        ValueResult call_closure_value(const ValueRef& fn, std::vector<ValueRef> args)
        {
            const auto* held = std::get_if<Closure>(&fn->v);

            if (!held || !held->lambda)
                return error("internal: calling something that is not a function");

            const Closure closure = *held;
            return call_closure(closure, std::move(args), {});
        }

        ValueResult call(FunctionId fn, Args args)
        {
            const auto& functions = resolved().functions;

            if (fn < 0 || static_cast<size_t>(fn) >= functions.size())
                return error("no such function");

            const FunctionInfo& f = functions[static_cast<size_t>(fn)];
            const size_t self = f.is_method ? 1 : 0;

            if (args.size() != f.sig.params.size() + self)
                return error(std::format("expected {} arguments, got {}", f.sig.params.size() + self, args.size()));

            return call_function(fn, std::vector<ValueRef>(args.begin(), args.end()), {});
        }

    private:
        Runtime& _rt;
        RuntimeInput _input;
        Heap _heap;
        std::deque<Frame> _frames;

        ValueRef _ret;


        static std::unexpected<RuntimeError> error(const std::string& what, const DeclInfo& decl)
        {
            return error(what, decl.file_index, decl.span);
        }

        std::unexpected<RuntimeError> error(const std::string& what, const SourceSpan& span) const
        {
            return error(what, _frames.empty() ? -1 : _frames.back().file_index, span);
        }

        static std::unexpected<RuntimeError> error(const std::string& what, int file_index = -1, SourceSpan span = {})
        {
            return std::unexpected(RuntimeError{
              .what = what, .file_index = file_index, .span = span}
            );
        }

        const ResolveOutput& resolved() const { return _input.resolver_info; }

        const FunctionInfo& function(Id id) const
        {
            if (id < 0 || static_cast<size_t>(id) >= resolved().functions.size())
                throw std::runtime_error("internal: bad function id");

            return resolved().functions[static_cast<size_t>(id)];
        }

        const ExprInfo* find_info(const Expr& e) const
        {
            auto it = resolved().exprs.find(&e);
            return it == resolved().exprs.end() ? nullptr : &it->second;
        }

        const StructInfo& struct_info(Id id) const
        {
            if (id < 0 || static_cast<size_t>(id) >= resolved().structs.size())
                throw std::runtime_error("internal: bad struct id");

            return resolved().structs[static_cast<size_t>(id)];
        }

        const ExprInfo& info(const Expr& e) const
        {
            if (const ExprInfo* i = find_info(e))
                return *i;

            throw std::runtime_error("internal: unresolved expression");
        }

        std::vector<ValueRef>& slots() { return _frames.back().slots; }

        bool is_boxed(SlotId s) const
        {
            const auto* boxed = _frames.back().boxed;
            return boxed && static_cast<size_t>(s) < boxed->size() && (*boxed)[static_cast<size_t>(s)];
        }

        PlaceResult local_place(SlotId s)
        {
            auto& all = slots();

            if (s < 0 || static_cast<size_t>(s) >= all.size())
                return error("internal: bad slot");

            ValueRef& raw = all[static_cast<size_t>(s)];

            if (!raw)
                return error("internal: use of an uninitialized variable");

            if (is_boxed(s))
                return &expect<Cell>(*raw).v;

            return &raw;
        }

        PlaceResult capture_place(Id index)
        {
            const auto& captures = _frames.back().captures;

            if (!captures || index < 0 || static_cast<size_t>(index) >= captures->size())
                return error("internal: bad capture");

            return &expect<Cell>(*(*captures)[static_cast<size_t>(index)]).v;
        }

        ValueResult cell_of_local(SlotId s)
        {
            auto& all = slots();

            if (s < 0 || static_cast<size_t>(s) >= all.size() || !all[static_cast<size_t>(s)]
                || !std::holds_alternative<Cell>(all[static_cast<size_t>(s)]->v))
                return error("internal: a captured variable is not in a cell");

            return all[static_cast<size_t>(s)];
        }

        ValueResult local(SlotId s)
        {
            FOO_TRY(place, local_place(s));
            return *place;
        }

        void bind(SlotId s, ValueRef v)
        {
            auto& all = slots();

            if (s < 0 || static_cast<size_t>(s) >= all.size())
                throw std::runtime_error("internal: bad slot");

            all[static_cast<size_t>(s)] = is_boxed(s) ? create(Cell{std::move(v)}) : std::move(v);
        }

        bool is_ref_type(TypeId t) const
        {
            return t >= 0 && resolved().type_table.kind(t) == TypeKind::Ref;
        }

        TypeId peeled(TypeId t) const
        {
            const TypeTable& types = resolved().type_table;
            return t >= 0 && types.kind(t) == TypeKind::Ref ? types.element(t) : t;
        }

        static ValueRef deref_ref(ValueRef v)
        {
            if (const auto* r = std::get_if<Ref>(&v->v))
                return r->target;

            return v;
        }

        ValueRef own(ValueRef v)
        {
            return v.use_count() == 1 ? v : _heap.duplicate(v);
        }

        ValueResult eval_v(const Expr& e)
        {
            FOO_TRY(v, eval(e));

            const ExprInfo* i = find_info(e);
            return i && is_ref_type(i->type) ? deref_ref(std::move(v)) : v;
        }

        bool is_place_expr(const Expr& e) const
        {
            if (std::holds_alternative<Name>(e.kind))
            {
                const ExprInfo* i = find_info(e);
                return i && (i->ref == RefKind::Local || i->ref == RefKind::Capture);
            }

            if (std::holds_alternative<Member>(e.kind))
            {
                const ExprInfo* i = find_info(e);
                return i && i->ref == RefKind::Field;
            }

            return std::holds_alternative<Index>(e.kind);
        }

        ValueResult make_ref(const Expr& e)
        {
            if (is_ref_type(info(e).type))
            {
                FOO_TRY(v, eval(e));
                return own(std::move(v));
            }

            if (is_place_expr(e))
            {
                FOO_TRY(place, place_of(e));
                return create(Ref{*place});
            }

            FOO_TRY(temp, eval(e));
            return create(Ref{own(std::move(temp))});
        }

        ValueRef nudge(ValueRef v, TypeId from, TypeId to)
        {
            const TypeTable& types = resolved().type_table;

            auto peel = [&](TypeId dest, TypeId source)
            {
                while (types.kind(dest) == TypeKind::Optional && types.kind(source) != TypeKind::Optional)
                    dest = types.element(dest);

                return dest;
            };

            if (types.kind(from) == TypeKind::Ref)
            {
                const TypeId dest = peel(to, from);

                const bool keeps = types.kind(dest) == TypeKind::Ref
                    || (types.kind(dest) == TypeKind::Variant
                        && std::ranges::find(types.members(dest), from) != types.members(dest).end());

                if (!keeps)
                {
                    v = deref_ref(std::move(v));
                    from = types.element(from);
                }
            }

            to = peel(to, from);

            if (types.kind(to) == TypeKind::Ref)
                return own(std::move(v));

            const TypeKind to_kind = types.kind(to);
            const TypeKind from_kind = types.kind(from);
            const bool from_boxed = from_kind == TypeKind::Variant || from_kind == TypeKind::Interface;

            if ((to_kind == TypeKind::Variant || to_kind == TypeKind::Interface) && from != to
                && from != BaseTypes::None && !from_boxed)
                return create(Boxed{own(std::move(v)), from});

            if (to == BaseTypes::Any && from_boxed)
                return own(std::move(v));

            if (to == BaseTypes::Any && from != BaseTypes::Any)
                return create(Boxed{own(std::move(v)), from});

            if (to == BaseTypes::Float && from == BaseTypes::Int)
                return make_float(static_cast<double>(as_int(v)));

            return own(std::move(v));
        }

        ValueResult default_value(const SourceSpan& span, TypeId t)
        {
            if (t < 0)
                return error("internal: untyped value");

            const TypeTable& types = resolved().type_table;

            switch (types.kind(t))
            {
            case TypeKind::Bool:    return make_bool(false);
            case TypeKind::Int:     return make_int(0);
            case TypeKind::Float:   return make_float(0.0);
            case TypeKind::String:  return make_string({});
            case TypeKind::Array:   return create(Array{});
            case TypeKind::Map:     return create(Map{});
            case TypeKind::Set:     return create(Set{});

            case TypeKind::Void:
            case TypeKind::Optional:
                return make_void();

            case TypeKind::Tuple:
            {
                Tuple tuple;

                for (TypeId member : types.members(t))
                {
                    FOO_TRY(value, default_value(span, member));
                    tuple.items.push_back(std::move(value));
                }

                return create(std::move(tuple));
            }

            case TypeKind::Struct:
            {
                Struct s;

                s.fields.reserve(struct_info(types.struct_id(t)).fields.size());
                for (const FieldInfo& f : struct_info(types.struct_id(t)).fields)
                {
                    FOO_TRY(value, default_value(span, f.type));
                    s.fields.push_back(std::move(value));
                }

                return create(std::move(s));
            }

            case TypeKind::Ref:
                return error("a reference has no default value", span);

            default:
                return error("internal: this type has no default value", span);
            }
        }



        ValueResult eval(const Expr& e)
        {
            return std::visit(overload{
                [&](const IntLit& x) -> ValueResult     { return make_int(x.value); },
                [&](const FloatLit& x) -> ValueResult   { return make_float(x.value); },
                [&](const StringLit& x) -> ValueResult  { return make_string(x.value); },
                [&](const BoolLit& x) -> ValueResult    { return make_bool(x.value); },
                [&](const ArrayLit& x)                  { return eval_array(e, x); },
                [&](const TupleLit& x)                  { return eval_tuple_lit(e, x); },
                [&](const NoneLit&) -> ValueResult      { return make_void(); },
                [&](const StructLit& x)                 { return eval_struct_lit(e, x); },
                [&](const Name&)                        { return eval_name(e); },
                [&](const Unary& x)                     { return eval_unary(x); },
                [&](const Binary& x)                    { return eval_binary(e, x); },
                [&](const Index& x)                     { return eval_index(e, x); },
                [&](const Call& x)                      { return eval_call(e, x); },
                [&](const Member& x)                    { return eval_member(e, x); },
                [&](const StaticCall& x)                { return eval_static_call(e, x); },
                [&](const As& x)                        { return eval_as(e, x); },
                [&](const PatternAssign& x)             { return eval_pattern_assign(x); },
                [&](const Lambda& x)                    { return eval_lambda(x); }
            }, e.kind);
        }

        ValueResult eval_array(const Expr& e, const ArrayLit& x)
        {
            const TypeTable& types = resolved().type_table;
            const TypeId type = info(e).type;
            const TypeId element = (type >= 0 && types.kind(type) == TypeKind::Array) ? types.element(type) : EmptyType;

            Array a;
            a.items.reserve(x.elements.size());

            for (const ExprPtr& el : x.elements)
            {
                FOO_TRY(value, eval(*el));
                a.items.push_back(nudge(std::move(value), info(*el).type, element));
            }

            return create(std::move(a));
        }

        ValueResult eval_tuple_lit(const Expr& e, const TupleLit& x)
        {
            const TypeTable& types = resolved().type_table;
            const TypeId type = info(e).type;

            if (type < 0 || types.kind(type) != TypeKind::Tuple)
                return error("internal: tuple literal not resolved", e.span);

            const std::vector<TypeId>& members = types.members(type);

            Tuple t;
            t.items.reserve(x.elements.size());

            for (size_t i = 0; i < x.elements.size(); ++i)
            {
                FOO_TRY(value, eval(*x.elements[i]));
                t.items.push_back(nudge(std::move(value), info(*x.elements[i]).type, members[i]));
            }

            return create(std::move(t));
        }

        ValueResult eval_struct_lit(const Expr& e, const StructLit& lit)
        {
            const ExprInfo& i = info(e);

            if (i.ref != RefKind::StructLit)
                return error("internal: struct literal not resolved");

            const StructInfo& s = struct_info(i.index);
            const std::vector<int>& order = lookup(resolved().struct_lit_fields, &lit, "struct literal");

            if (order.size() != lit.fields.size())
                return error("internal: struct literal field mismatch");

            Struct v;
            v.fields.resize(s.fields.size());

            for (size_t k = 0; k < lit.fields.size(); k++)
            {
                const int idx = order[k];

                if (idx < 0 || static_cast<size_t>(idx) >= s.fields.size())
                    return error("internal: bad field index");

                const Expr& fe = *lit.fields[k].value;

                FOO_TRY(value, eval(fe));
                v.fields[static_cast<size_t>(idx)] =
                    nudge(std::move(value), info(fe).type, s.fields[static_cast<size_t>(idx)].type);
            }

            for (size_t idx = 0; idx < s.fields.size(); idx++)
                if (!v.fields[idx])
                {
                    FOO_TRY(value, default_value(e.span, s.fields[idx].type));
                    v.fields[idx] = std::move(value);
                }

            return create(std::move(v));
        }

        ValueResult eval_name(const Expr& e)
        {
            const ExprInfo& i = info(e);

            if (i.ref == RefKind::Local)
                return local(i.index);

            if (i.ref == RefKind::Capture)
            {
                FOO_TRY(place, capture_place(i.index));
                return *place;
            }

            if (i.ref == RefKind::EnumVariant)
                return create(EnumValue{resolved().type_table.enum_id(i.type), static_cast<int>(i.index)});

            return error("internal: a name that is not a value");
        }

        ValueResult eval_unary(const Unary& x)
        {
            if (x.op == UnaryOp::Ref)
                return make_ref(*x.operant);

            FOO_TRY(v, eval_v(*x.operant));

            switch (x.op)
            {
                case UnaryOp::Neg:
                    if (const auto* i = std::get_if<int64_t>(&v->v))
                        return make_int(static_cast<int64_t>(0 - static_cast<uint64_t>(*i)));

                    return make_float(-expect<double>(*v));

                case UnaryOp::Not:
                    return make_bool(!as_bool(v));

                case UnaryOp::Copy:
                    return _heap.copy(v);

                case UnaryOp::Ref:
                    break;
            }

            return error("internal: bad unary operator");
        }

        ValueResult eval_binary(const Expr& e, const Binary& b)
        {
            switch (b.op)
            {
                case BinaryOp::Assign:
                {
                    FOO_TRY(done, assign(b));
                    (void)done;

                    return make_void();
                }

                case BinaryOp::Rebind:
                {
                    FOO_TRY(ref, make_ref(*b.rhs));
                    FOO_TRY(place, place_of(*b.lhs));

                    (*place)->v = std::move(ref->v);
                    return make_void();
                }

                case BinaryOp::And:
                {
                    FOO_TRY(l, eval_v(*b.lhs));

                    if (!as_bool(l))
                        return make_bool(false);

                    FOO_TRY(r, eval_v(*b.rhs));
                    return make_bool(as_bool(r));
                }

                case BinaryOp::Or:
                {
                    FOO_TRY(l, eval_v(*b.lhs));

                    if (as_bool(l))
                        return make_bool(true);

                    FOO_TRY(r, eval_v(*b.rhs));
                    return make_bool(as_bool(r));
                }

                case BinaryOp::Range:
                case BinaryOp::RangeInclusive:
                {
                    FOO_TRY(lo, eval_v(*b.lhs));
                    FOO_TRY(hi, eval_v(*b.rhs));

                    return create(Range(own(std::move(lo)), own(std::move(hi)), b.op == BinaryOp::RangeInclusive));
                }

                case BinaryOp::Identical:
                case BinaryOp::NotIdentical:
                {
                    FOO_TRY(l, eval_v(*b.lhs));
                    FOO_TRY(r, eval_v(*b.rhs));

                    return make_bool(identical(*l, *r) == (b.op == BinaryOp::Identical));
                }

                default:
                    break;
            }

            FOO_TRY(l, eval_v(*b.lhs));
            FOO_TRY(r, eval_v(*b.rhs));

            switch (b.op)
            {
                case BinaryOp::Eq:
                case BinaryOp::NotEq:
                case BinaryOp::Less:
                case BinaryOp::LessEq:
                case BinaryOp::Greater:
                case BinaryOp::GreaterEq:
                {
                    const auto result = comparison(b.op, *l, *r);

                    if (result)
                        return result.value();

                    return error(result.error(), e.span);
                }

                default:
                    break;
            }

            auto result = arithmetic(_heap, b.op, *l, *r);

            if (!result)
                return error(result.error(), e.span);

            return *result;
        }

        ValueResult eval_member(const Expr& e, const Member& m)
        {
            const ExprInfo& i = info(e);

            if (i.ref != RefKind::Field)
                return error("internal: a member that is not a field");

            FOO_TRY(target, eval_v(*m.target));
            FOO_TRY(place, field_place(target, i.index));
            return *place;
        }

        PlaceResult field_place(const ValueRef& target, Id index)
        {
            Struct& s = expect<Struct>(*target);

            if (index < 0 || static_cast<size_t>(index) >= s.fields.size())
                return error("internal: bad field index");

            return &s.fields[static_cast<size_t>(index)];
        }

        ValueResult index_key(const Index& x)
        {
            const TypeTable& types = resolved().type_table;
            const TypeId target = peeled(info(*x.target).type);
            const TypeId from = peeled(info(*x.indexer).type);

            FOO_TRY(key, eval_v(*x.indexer));

            if (target >= 0 && types.kind(target) == TypeKind::Map)
                return nudge(std::move(key), from, types.key(target));

            return key;
        }

        ValueResult eval_index(const Expr& e, const Index& x)
        {
            FOO_TRY(target, eval_v(*x.target));
            FOO_TRY(key, index_key(x));

            Value& t = *target;

            if (auto* m = std::get_if<Map>(&t.v))
            {
                const auto it = m->items.find(key);

                if (it == m->items.end())
                    return error(std::format("key {} not found in map", to_string(*key)), e.span);

                return it->second;
            }

            if (const auto* s = std::get_if<std::string>(&t.v))
            {
                const int64_t i = as_int(key);
                const auto at = index_in(i, s->size());

                if (!at)
                    return error(std::format("index {} out of range (size {})", i, s->size()), e.span);

                return make_string(std::string(1, (*s)[*at]));
            }

            FOO_TRY(place, index_place(e.span, target, key, peeled(info(*x.target).type)));
            return *place;
        }

        PlaceResult index_place(const SourceSpan& span, const ValueRef& target, const ValueRef& key, TypeId target_type)
        {
            Value& t = *target;

            if (auto* a = std::get_if<Array>(&t.v))
            {
                const int64_t i = as_int(key);
                const auto at = index_in(i, a->items.size());

                if (!at)
                    return error(std::format("index {} out of range (size {})", i, a->items.size()), span);

                return &a->items[*at];
            }

            if (auto* tuple = std::get_if<Tuple>(&t.v))
            {
                const int64_t i = as_int(key);
                const auto at = index_in(i, tuple->items.size());

                if (!at)
                    return error(std::format("index {} out of range (size {})", i, tuple->items.size()), span);

                return &tuple->items[*at];
            }

            if (auto* m = std::get_if<Map>(&t.v))
            {
                auto it = m->items.find(key);

                if (it == m->items.end())
                {
                    FOO_TRY(value, default_value(span, resolved().type_table.value(target_type)));
                    it = m->items.emplace(key, std::move(value)).first;
                }

                return &it->second;
            }

            return error("cannot index here");
        }

        ValueResult eval_as(const Expr& e, const As& x)
        {
            FOO_TRY(v, eval_v(*x.expr));

            const TypeId requested = resolved().type_table.element(info(e).type);

            const auto* boxed = std::get_if<Boxed>(&v->v);
            if (!boxed || boxed->type != requested)
                return make_void();

            return boxed->v;
        }

        ValueResult eval_lambda(const Lambda& x)
        {
            const LambdaInfo& li = lookup(resolved().lambdas, &x, "lambda");

            auto captured = make<std::vector<ValueRef>>();
            captured->reserve(li.captures.size());

            for (const LambdaCapture& c : li.captures)
            {
                if (c.from == RefKind::Capture)
                {
                    const auto& mine = _frames.back().captures;

                    if (!mine || c.index < 0 || static_cast<size_t>(c.index) >= mine->size())
                        return error("internal: bad capture");

                    captured->push_back((*mine)[static_cast<size_t>(c.index)]);
                }
                else
                {
                    FOO_TRY(cell, cell_of_local(c.index));
                    captured->push_back(std::move(cell));
                }
            }

            return create(Closure{&x, std::move(captured)});
        }

        ValueResult eval_call(const Expr& e, const Call& c)
        {
            const ExprInfo* target = find_info(*c.callee);

            if (!target || !callable(target->ref))
                target = find_info(e);

            if (!target || !callable(target->ref))
                return error("internal: call target was not resolved");

            if (target->ref == RefKind::Closure)
                return eval_closure_call(e, c);

            const Expr* self = nullptr;

            if (target->ref == RefKind::Method || target->ref == RefKind::NativeMethod
                || target->ref == RefKind::InterfaceMethod)
            {
                const auto* m = std::get_if<Member>(&c.callee->kind);

                if (!m)
                    return error("internal: method call without a receiver");

                self = m->target.get();
            }

            return invoke(*target, self, c.args, &c, e.span);
        }

        ValueResult call_closure(const Closure& closure, std::vector<ValueRef> args, const SourceSpan& span)
        {
            const LambdaInfo& li = lookup(resolved().lambdas, closure.lambda, "lambda");

            if (li.sig.params.size() != args.size())
                return error("internal: wrong number of arguments", span);

            if (li.slot_count < 0 || static_cast<size_t>(li.slot_count) < args.size())
                return error("internal: lambda has too few slots", span);

            if (_frames.size() >= _input.max_depth)
                return error("recursion limit exceeded", span);

            _frames.emplace_back();
            FramePopHelper pop{_frames};

            Frame& frame = _frames.back();
            frame.file_index = li.file_index;
            frame.ret = li.sig.ret;
            frame.captures = closure.captured;
            frame.boxed = &li.boxed;
            frame.slots.resize(static_cast<size_t>(li.slot_count));

            for (size_t i = 0; i < args.size(); i++)
                bind(static_cast<SlotId>(i), std::move(args[i]));

            return run_body(closure.lambda->body, li.file_index, span);
        }

        ValueResult eval_closure_call(const Expr& e, const Call& c)
        {
            FOO_TRY(callee, eval_v(*c.callee));

            const auto* held = std::get_if<Closure>(&callee->v);

            if (!held || !held->lambda)
                return error("internal: calling something that is not a function", e.span);

            const Closure closure = *held;
            const LambdaInfo& li = lookup(resolved().lambdas, closure.lambda, "lambda");

            if (li.sig.params.size() != c.args.size())
                return error("internal: wrong number of arguments", e.span);

            std::vector<ValueRef> args;
            args.reserve(c.args.size());

            for (size_t i = 0; i < c.args.size(); i++)
            {
                const Expr& a = *c.args[i];

                FOO_TRY(argument, eval(a));
                args.push_back(nudge(std::move(argument), info(a).type, li.sig.params[i].type));
            }

            return call_closure(closure, std::move(args), e.span);
        }

        ValueResult eval_static_call(const Expr& e, const StaticCall& c)
        {
            const ExprInfo& target = info(e);

            if (!callable(target.ref))
                return error("internal: static call was not resolved");

            return invoke(target, nullptr, c.args, &c, e.span);
        }

        ValueResult eval_function_args(const FunctionInfo& f, const std::vector<ExprPtr>& arg_exprs, std::vector<ValueRef>& args)
        {
            for (size_t i = 0; i < arg_exprs.size(); i++)
            {
                const Expr& a = *arg_exprs[i];

                FOO_TRY(argument, eval(a));
                args.push_back(nudge(std::move(argument), info(a).type, f.sig.params[i].type));
            }

            return make_void();
        }

        ValueResult invoke(const ExprInfo& target, const Expr* self, const std::vector<ExprPtr>& arg_exprs, const void* call_node, const SourceSpan& span)
        {
            std::vector<ValueRef> args;
            args.reserve(arg_exprs.size() + 1);

            if (target.ref == RefKind::InterfaceMethod)
            {
                if (!self)
                    return error("internal: interface call without a receiver", span);

                const InterfaceFnInfo& ifn = resolved().interface_fns[static_cast<size_t>(target.index)];

                FOO_TRY(receiver, eval_v(*self));

                const auto* boxed = std::get_if<Boxed>(&receiver->v);
                if (!boxed)
                    return error("internal: an interface value is not boxed", span);

                const auto impl = resolved().impls.find(std::pair<TypeId, InterfaceId>{boxed->type, ifn.owner});
                if (impl == resolved().impls.end() || static_cast<size_t>(ifn.index) >= impl->second.size())
                    return error("internal: no implementation found for this interface call", span);

                const FunctionId id = impl->second[static_cast<size_t>(ifn.index)];
                const FunctionInfo& f = function(id);

                if (f.sig.params.size() != arg_exprs.size())
                    return error("internal: wrong number of arguments", span);

                args.push_back(f.sig.self_by_ref ? create(Ref{boxed->v}) : own(boxed->v));

                FOO_TRY(done, eval_function_args(f, arg_exprs, args));
                (void)done;

                return call_function(id, std::move(args), span);
            }

            if (target.ref == RefKind::Function || target.ref == RefKind::Method)
            {
                const FunctionInfo& f = function(target.index);

                if (f.sig.params.size() != arg_exprs.size())
                    return error("internal: wrong number of arguments");

                if (self)
                {
                    if (f.sig.self_by_ref)
                    {
                        FOO_TRY(receiver, make_ref(*self));
                        args.push_back(std::move(receiver));
                    }
                    else
                    {
                        FOO_TRY(receiver, eval_v(*self));
                        args.push_back(own(std::move(receiver)));
                    }
                }

                FOO_TRY(done, eval_function_args(f, arg_exprs, args));
                (void)done;

                return call_function(target.index, std::move(args), span);
            }

            const FunctionSig& sig = lookup(resolved().native_sigs, call_node, "native signature");

            if (self)
            {
                FOO_TRY(receiver, eval_v(*self));
                args.push_back(std::move(receiver));
            }

            for (size_t i = 0; i < arg_exprs.size(); i++)
            {
                const ParamSig* p = param_for(sig, i);
                const Expr& a = *arg_exprs[i];

                FOO_TRY(argument, eval(a));
                args.push_back(p ? nudge(std::move(argument), info(a).type, p->type) : std::move(argument));
            }

            return call_native(target.index, args, sig, span);
        }

        ValueResult call_native(NativeFunctionId id, const std::vector<ValueRef>& args, const FunctionSig& sig, const SourceSpan& span)
        {
            const NativeFn* fn = _input.native_table.get(id);

            if (!fn)
                return error("native function has no implementation", span);

            try
            {
                ValueRef result = (*fn)(_rt, args, sig);

                return result ? result : make_void();
            }
            catch (const RuntimeError& e)
            {
                return std::unexpected(e);
            }
            catch (const std::exception& ex)
            {
                return error(ex.what(), span);
            }
        }

        ValueResult run_body(const Block& body, int file_index, const SourceSpan& span)
        {
            FOO_TRY(flow, exec_block(body));

            switch (flow)
            {
            case Flow::Break:
                return error("'break' outside of a loop", file_index, span);

            case Flow::Continue:
                return error("'continue' outside of a loop", file_index, span);

            case Flow::Return:
            case Flow::Next:
                break;
            }

            ValueRef result = std::move(_ret);
            _ret = nullptr;

            return result ? result : make_void();
        }

        ValueResult call_function(FunctionId id, std::vector<ValueRef> args, const SourceSpan& call_span)
        {
            const FunctionInfo& f = function(id);

            if (!f.decl)
                return error("function has no body", f);

            const size_t expected = f.sig.params.size() + (f.is_method ? 1 : 0);

            if (args.size() != expected)
                return error("internal: wrong number of arguments");

            if (f.slot_count < 0 || static_cast<size_t>(f.slot_count) < expected)
                return error("internal: function has too few slots");

            if (_frames.size() >= _input.max_depth)
                return error("recursion limit exceeded", call_span);

            _frames.emplace_back();
            FramePopHelper pop{_frames};

            Frame& frame = _frames.back();
            frame.file_index = f.file_index;
            frame.ret = f.sig.ret;
            frame.boxed = &f.boxed;
            frame.slots.resize(static_cast<size_t>(f.slot_count));

            for (size_t i = 0; i < expected; i++)
                bind(static_cast<SlotId>(i), std::move(args[i]));

            return run_body(f.decl->body, f.file_index, f.span);
        }


        ValueResult value_for_write(const Expr& e)
        {
            if (std::holds_alternative<Index>(e.kind))
            {
                FOO_TRY(place, place_of(e));
                return is_ref_type(info(e).type) ? deref_ref(*place) : *place;
            }

            return eval_v(e);
        }

        PlaceResult place_of(const Expr& e)
        {
            if (std::holds_alternative<Name>(e.kind))
            {
                const ExprInfo& i = info(e);

                if (i.ref == RefKind::Local)
                    return local_place(i.index);

                if (i.ref == RefKind::Capture)
                    return capture_place(i.index);
            }
            else if (const auto* m = std::get_if<Member>(&e.kind))
            {
                const ExprInfo& i = info(e);

                if (i.ref == RefKind::Field)
                {
                    FOO_TRY(target, value_for_write(*m->target));
                    return field_place(target, i.index);
                }
            }
            else if (const auto* x = std::get_if<Index>(&e.kind))
            {
                FOO_TRY(target, value_for_write(*x->target));
                FOO_TRY(key, index_key(*x));

                return index_place(e.span, target, key, peeled(info(*x->target).type));
            }

            return error("internal: expression cannot be assigned to", e.span);
        }

        ValueResult assign(const Binary& b)
        {
            const TypeTable& types = resolved().type_table;
            const TypeId lhs_type = info(*b.lhs).type;
            const bool write_through = is_ref_type(lhs_type);

            FOO_TRY(value, eval(*b.rhs));

            ValueRef converted =
                nudge(std::move(value), info(*b.rhs).type, write_through ? types.element(lhs_type) : lhs_type);

            ValueRef target;

            if (is_place_expr(*b.lhs))
            {
                FOO_TRY(place, place_of(*b.lhs));
                target = write_through ? deref_ref(*place) : *place;
            }
            else if (write_through)
            {
                FOO_TRY(ref, eval(*b.lhs));
                target = deref_ref(std::move(ref));
            }
            else
            {
                return error("internal: expression cannot be assigned to", b.lhs->span);
            }

            target->v = std::move(converted->v);
            _heap.track(target);

            return make_void();
        }

        ValueResult eval_pattern_assign(const PatternAssign& x)
        {
            FOO_TRY(value, eval(*x.value));

            FOO_TRY(stored, bind_pattern(*x.pattern, std::move(value), info(*x.value).type));
            (void)stored;

            return make_void();
        }

        ValueResult bind_pattern(const Pattern& p, ValueRef value, TypeId value_type)
        {
            if (std::holds_alternative<PatWild>(p.kind))
                return make_void();

            if (const auto* name = std::get_if<PatName>(&p.kind))
            {
                const LocalInfo& li = lookup(resolved().pattern_vars, name, "pattern variable");

                bind(li.slot, nudge(std::move(value), value_type, li.type));
                return make_void();
            }

            if (const auto* place = std::get_if<PatPlace>(&p.kind))
            {
                FOO_TRY(target, place_of(*place->place));

                const TypeId place_type = info(*place->place).type;
                ValueRef dest = is_ref_type(place_type) ? deref_ref(*target) : *target;

                ValueRef converted = nudge(std::move(value), value_type, peeled(place_type));
                dest->v = std::move(converted->v);
                _heap.track(dest);

                return make_void();
            }

            const PatTuple& tuple = std::get<PatTuple>(p.kind);
            const std::vector<TypeId>& members = resolved().type_table.members(value_type);
            const auto items = expect<Tuple>(*value).items;

            if (items.size() != tuple.elements.size() || members.size() != items.size())
                return error("internal: destructuring size mismatch", p.span);

            for (size_t i = 0; i < items.size(); ++i)
            {
                FOO_TRY(done, bind_pattern(*tuple.elements[i], items[i], members[i]));
                (void)done;
            }

            return make_void();
        }


        FlowResult exec_block(const Block& b)
        {
            for (const StmtPtr& s : b.statements)
            {
                FOO_TRY(flow, exec(*s));

                if (flow != Flow::Next)
                    return flow;
            }

            return Flow::Next;
        }

        FlowResult exec(const Stmt& s)
        {
            if (_heap.due())
                _heap.collect();

            return std::visit(overload{
                [&](const Block& b)     { return exec_block(b); },
                [&](const VarDecl& v)   { return exec_var_decl(s, v); },
                [&](const Return& r)    { return exec_return(r); },
                [&](const If& i)        { return exec_if(i); },
                [&](const While& w)     { return exec_while(w); },
                [&](const ForIn& f)     { return exec_for(s, f); },
                [&](const ExprStmt& x)  { return exec_expr(x); },
                [&](const Check& c)     { return exec_check(c); },
                [&](const Break&) -> FlowResult     { return Flow::Break; },
                [&](const Continue&) -> FlowResult  { return Flow::Continue; },
            }, s.kind);
        }

        FlowResult exec_var_decl(const Stmt& s, const VarDecl& v)
        {
            if (v.init)
            {
                FOO_TRY(value, eval(*v.init));

                FOO_TRY(stored, bind_pattern(*v.pattern, std::move(value), info(*v.init).type));
                (void)stored;

                return Flow::Next;
            }

            const PatName& name = std::get<PatName>(v.pattern->kind);
            const LocalInfo& li = lookup(resolved().pattern_vars, &name, "variable");

            FOO_TRY(value, default_value(s.span, li.type));
            bind(li.slot, std::move(value));

            return Flow::Next;
        }

        FlowResult exec_return(const Return& r)
        {
            if (!r.value)
            {
                _ret = make_void();
                return Flow::Return;
            }

            FOO_TRY(value, eval(*r.value));

            _ret = nudge(std::move(value), info(*r.value).type, _frames.back().ret);
            return Flow::Return;
        }

        FlowResult exec_if(const If& i)
        {
            FOO_TRY(cond, eval_v(*i.cond));

            if (as_bool(cond))
                return exec(*i.then_branch);

            if (i.else_branch)
                return exec(*i.else_branch);

            return Flow::Next;
        }

        static bool leaves_loop(Flow flow)
            { return flow == Flow::Return || flow == Flow::Break; }

        static Flow flow_after_loop(Flow flow)
            { return flow == Flow::Break ? Flow::Next : flow; }

        FlowResult exec_while(const While& w)
        {
            while (true)
            {
                FOO_TRY(cond, eval_v(*w.cond));

                if (!as_bool(cond))
                    break;

                FOO_TRY(flow, exec(*w.body));

                if (leaves_loop(flow))
                    return flow_after_loop(flow);
            }

            return Flow::Next;
        }

        FlowResult exec_expr(const ExprStmt& x)
        {
            FOO_TRY(value, eval(*x.expr));
            (void)value;

            return Flow::Next;
        }

        FlowResult exec_check(const Check& c)
        {
            FOO_TRY(value, eval_v(*c.expr));

            if (!std::holds_alternative<std::monostate>(value->v))
            {
                bind(lookup(resolved().check_vars, &c, "check variable").slot, own(std::move(value)));
                return exec(*c.good_branch);
            }

            if (c.bad_branch)
                return exec(*c.bad_branch);

            return Flow::Next;
        }

        template<class Elements>
        FlowResult exec_each(const LocalInfo& var, const ForIn& f, const Elements& elements)
        {
            for (const ValueRef& element : elements)
            {
                bind(var.slot, own(element));

                FOO_TRY(flow, exec(*f.body));

                if (leaves_loop(flow))
                    return flow_after_loop(flow);
            }

            return Flow::Next;
        }

        FlowResult exec_for(const Stmt& s, const ForIn& f)
        {
            const LocalInfo& li = lookup(resolved().for_vars, &f, "loop variable");

            FOO_TRY(it, eval_v(*f.iterable));

            if (const auto* r = std::get_if<Range>(&it->v))
            {
                const int64_t lo = as_int(r->lo);
                const int64_t hi = as_int(r->hi);
                const bool inclusive = r->inclusive;

                if (inclusive ? lo > hi : lo >= hi)
                    return Flow::Next;

                for (int64_t i = lo;; i++)
                {
                    bind(li.slot, make_int(i));

                    FOO_TRY(flow, exec(*f.body));

                    if (leaves_loop(flow))
                        return flow_after_loop(flow);

                    if (inclusive ? i == hi : i + 1 == hi)
                        return Flow::Next;
                }
            }

            if (const auto* a = std::get_if<Array>(&it->v))
                return exec_each(li, f, std::vector<ValueRef>(a->items));

            if (const auto* m = std::get_if<Map>(&it->v))
            {
                std::vector<ValueRef> keys;
                keys.reserve(m->items.size());

                for (const auto& entry : m->items)
                    keys.push_back(entry.first);

                return exec_each(li, f, keys);
            }

            if (const auto* set = std::get_if<Set>(&it->v))
                return exec_each(li, f, std::vector<ValueRef>(set->items.begin(), set->items.end()));

            return error(std::format("cannot iterate over this"), s.span);
        }
    };


    Runtime::Runtime(RuntimeInput input)
        : _runner(std::make_unique<Runner>(*this, std::move(input)))
    { }

    Runtime::~Runtime() = default;

    std::optional<FunctionId> Runtime::find_function(std::string_view name) const
    {
        return _runner->find_function(name);
    }

    Result<ValueRef, RuntimeError> Runtime::call(FunctionId fn, Args args)
    {
        try
        {
            return _runner->call(fn, args);
        }
        catch (const std::exception& ex)
        {
            return std::unexpected(RuntimeError{.what = ex.what(), .file_index = -1, .span = {}});
        }
    }

    Result<ValueRef, RuntimeError> Runtime::call(std::string_view name, Args args)
    {
        const std::optional<FunctionId> fn = _runner->find_function(name);

        if (!fn)
            return std::unexpected(RuntimeError{
                .what = std::format("no function named '{}'", name), .file_index = -1, .span = {}});

        return call(*fn, args);
    }

    ValueRef Runtime::call_closure(const ValueRef& fn, std::vector<ValueRef> args)
    {
        auto result = _runner->call_closure_value(fn, std::move(args));

        if (!result)
            throw RuntimeError(result.error());

        return *result;
    }

    ValueRef Runtime::create_value(Value::Storage storage)
    {
        return _runner->create(std::move(storage));
    }

    ValueRef Runtime::copy_value(const ValueRef& value)
    {
        return _runner->heap().copy(value);
    }

    Heap& Runtime::heap()
    {
        return _runner->heap();
    }

    const TypeTable& Runtime::types() const
    {
        return _runner->get_input().resolver_info.type_table;
    }

    const ResolveOutput& Runtime::resolved() const
    {
        return _runner->get_input().resolver_info;
    }
}