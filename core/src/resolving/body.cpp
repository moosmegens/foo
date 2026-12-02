#include "body.hpp"

#include <algorithm>
#include <ranges>

#include <foo/util/overloaded.hpp>

#include "type_rules.hpp"


namespace foo::resolving
{
    namespace
    {
        bool is_numeric(TypeId type)
        {
            return type == BaseTypes::Int || type == BaseTypes::Float;
        }

        TypeId promote_numeric(TypeId lhs, TypeId rhs)
        {
            return lhs == BaseTypes::Float || rhs == BaseTypes::Float ? BaseTypes::Float : BaseTypes::Int;
        }

        ExprInfo make_einfo(TypeId type, RefKind ref = RefKind::None, Id index = -1)
        {
            ExprInfo info;
            info.type = type;
            info.ref = ref;
            info.index = index;
            return info;
        }

        bool stmt_always_returns(const ast::Stmt& stmt);

        bool block_always_returns(const ast::Block& block)
        {
            return std::ranges::any_of(block.statements, [](const ast::StmtPtr& s) { return stmt_always_returns(*s); });
        }

        bool stmt_always_returns(const ast::Stmt& stmt)
        {
            return std::visit(overload{
                [](const ast::Return&) { return true; },
                [](const ast::Block& block) { return block_always_returns(block); },
                [](const ast::If& s)
                {
                    return s.else_branch && stmt_always_returns(*s.then_branch) && stmt_always_returns(*s.else_branch);
                },
                [](const ast::Check& s)
                {
                    return s.bad_branch && stmt_always_returns(*s.good_branch) && stmt_always_returns(*s.bad_branch);
                },
                [](const auto&) { return false; }
            }, stmt.kind);
        }

        struct VarRef
        {
            TypeId type = EmptyType;
            RefKind ref = RefKind::None;
            Id index = -1;

        };

        struct Callee
        {
            FunctionSig sig;
            RefKind ref = RefKind::None;
            Id index = -1;

            const ast::Expr* receiver = nullptr;

            NativeRefine refine;
            TypeId receiver_type = EmptyType;
        };

        Callee make_callee(const FunctionSig& sig, RefKind ref, Id index, const ast::Expr* receiver = nullptr)
        {
            Callee callee;
            callee.sig = sig;
            callee.ref = ref;
            callee.index = index;
            callee.receiver = receiver;
            return callee;
        }

        const ParamSig* param_for_argument(const FunctionSig& sig, size_t arg_index)
        {
            if (arg_index < sig.params.size())
                return &sig.params[arg_index];

            if (sig.variadic && !sig.params.empty())
                return &sig.params.back();

            return nullptr;
        }

        class Body
        {
        public:
            Body(const Env& env, Site site, const FunctionInfo* caller, std::optional<TypeId> ret, Body* parent = nullptr)
                : _env(env), _out(env.out), _site(std::move(site)), _caller(caller), _parent(parent), _ret(ret) {}

            Body(const Body&) = delete;
            Body& operator=(const Body&) = delete;

            int slot_count() const { return _max_slot; }
            std::vector<bool> take_boxed() { return std::move(_boxed); }

            void resolve_function(const FunctionInfo& info)
            {
                const ast::FnDecl& decl = *info.decl;

                scoped([&]
                {
                    size_t first_param = 0;

                    if (info.is_method)
                    {
                        const TypeId self_type = info.sig.self_by_ref && info.owner_type != BaseTypes::Error
                            ? types().ref_of(info.owner_type)
                            : info.owner_type;

                        declare_local("self", self_type, decl.signature.params[0].span);
                        first_param = 1;
                    }

                    for (size_t i = first_param; i < decl.signature.params.size(); i++)
                    {
                        const ast::Param& param = decl.signature.params[i];
                        const ParamSig& sig = info.sig.params[i - first_param];

                        declare_local(param.name, sig.type, param.span);
                    }

                    resolve_block(decl.body);

                    if (info.sig.ret != BaseTypes::Void && !block_always_returns(decl.body))
                        error(info.span, "'" + to_string(info.path) + "' does not return a value on every path");
                });
            }

        private:
            struct Scope
            {
                std::unordered_map<std::string, LocalInfo> names;
                SlotId first_slot;
            };

            struct Captures
            {
                std::vector<LambdaCapture> list;
                std::vector<TypeId> types;
                std::unordered_map<std::string, size_t> by_name;
            };

            const Env& _env;
            ResolveOutput& _out;
            const Site _site;
            const FunctionInfo* const _caller;
            Body* const _parent;

            std::optional<TypeId> _ret;
            std::vector<Scope> _scopes;
            SlotId _next_slot = 0;
            SlotId _max_slot = 0;
            int _loop_depth = 0;
            Captures _captures;
            std::vector<bool> _boxed;



            TypeTable& types() { return _out.type_table; }
            const TypeTable& types() const { return _out.type_table; }

            void error(const SourceSpan& span, std::string message) const { _env.diag.error(_site.file, span, std::move(message)); }
            void warn(const SourceSpan& span, std::string message) const { _env.diag.warn(_site.file, span, std::move(message)); }

            std::string type_name(TypeId type) const { return foo::type_name(type, _out); }

            TypeId resolve_type(const ast::TypeExprPtr& type, TypeCtx ctx = {}) { return _env.types.resolve(type, _site, ctx); }

            bool assignable(TypeId to, TypeId from) const { return resolving::assignable_decayed(_out, to, from); }

            void expect_assignable(TypeId to, TypeId from, const SourceSpan& span)
            {
                if (assignable(to, from))
                    return;

                std::string message = "type mismatch: cannot assign '" + type_name(from) + "' to '" + type_name(to) + "'";

                if (types().kind(to) == TypeKind::Ref && assignable(types().element(to), from))
                    message += ", write '&' in front to take a reference";

                error(span, std::move(message));
            }

            bool is_struct_type(TypeId type) const { return type != EmptyType && types().kind(type) == TypeKind::Struct; }
            bool is_function_type(TypeId type) const { return type != EmptyType && types().kind(type) == TypeKind::Function; }

            TypeId decay(TypeId type) const
            {
                return type != EmptyType && types().kind(type) == TypeKind::Ref ? types().element(type) : type;
            }

            bool is_ref_typed(const ast::Expr& expr) const
            {
                const auto it = _out.exprs.find(&expr);
                return it != _out.exprs.end() && it->second.type != EmptyType
                    && types().kind(it->second.type) == TypeKind::Ref;
            }

            static bool is_explicit_ref(const ast::Expr& expr)
            {
                const auto* unary = std::get_if<ast::Unary>(&expr.kind);
                return unary && unary->op == ast::UnaryOp::Ref;
            }

            TypeId stored_type(const ast::Expr& expr, TypeId type) const
            {
                return is_explicit_ref(expr) ? type : decay(type);
            }

            StructInfo& struct_of_type(TypeId type) { return _out.structs[static_cast<size_t>(types().struct_id(type))]; }
            FunctionInfo& function_at(FunctionId id) { return _out.functions[static_cast<size_t>(id)]; }

            static int find_field(const StructInfo& info, const std::string& name)
            {
                for (size_t i = 0; i < info.fields.size(); i++)
                    if (info.fields[i].name == name)
                        return static_cast<int>(i);

                return -1;
            }

            std::optional<FunctionId> find_code_function(TypeId type, const std::string& name) const
            {
                const auto it = _out.methods.find({type, name});

                if (it == _out.methods.end())
                    return std::nullopt;

                return it->second;
            }

            template<class F>
            void scoped(F&& body)
            {
                _scopes.push_back({{}, _next_slot});
                body();
                _next_slot = _scopes.back().first_slot;
                _scopes.pop_back();
            }

            LocalInfo declare_local(const std::string& name, TypeId type, const SourceSpan& span)
            {
                LocalInfo local;
                local.type = type;
                local.slot = _next_slot;

                if (!_scopes.back().names.try_emplace(name, local).second)
                {
                    error(span, "'" + name + "' is already declared in this scope");
                    return local;
                }

                _next_slot += 1;
                _max_slot = std::max(_max_slot, _next_slot);

                return local;
            }

            void mark_boxed(SlotId slot)
            {
                if (_boxed.size() <= static_cast<size_t>(slot))
                    _boxed.resize(static_cast<size_t>(slot) + 1);

                _boxed[static_cast<size_t>(slot)] = true;
            }

            std::optional<VarRef> find_variable(const std::string& name)
            {
                for (const Scope& scope : std::views::reverse(_scopes))
                    if (const auto found = scope.names.find(name); found != scope.names.end())
                        return VarRef{found->second.type, RefKind::Local, found->second.slot};

                if (!_parent)
                    return std::nullopt;

                if (const auto known = _captures.by_name.find(name); known != _captures.by_name.end())
                    return VarRef{_captures.types[known->second], RefKind::Capture, static_cast<Id>(known->second)};

                const std::optional<VarRef> outer = _parent->find_variable(name);

                if (!outer)
                    return std::nullopt;

                if (outer->ref == RefKind::Local)
                    _parent->mark_boxed(outer->index);

                const size_t index = _captures.list.size();
                _captures.list.push_back({outer->ref, outer->index});
                _captures.types.push_back(outer->type);
                _captures.by_name.emplace(name, index);

                return VarRef{outer->type, RefKind::Capture, static_cast<Id>(index)};
            }


            void resolve_block(const ast::Block& block)
            {
                scoped([&]
                {
                    for (const ast::StmtPtr& stmt : block.statements)
                        resolve_stmt(*stmt);
                });
            }

            void resolve_stmt_in_own_scope(const ast::StmtPtr& stmt)
            {
                scoped([&] { resolve_stmt(*stmt); });
            }

            void resolve_stmt(const ast::Stmt& stmt)
            {
                const SourceSpan span = stmt.span;

                std::visit(overload{
                    [&](const ast::Block& s)    { resolve_block(s); },
                    [&](const ast::VarDecl& s)  { resolve_var_decl(s, span); },
                    [&](const ast::Return& s)   { resolve_return(s, span); },
                    [&](const ast::If& s)       { resolve_if(s); },
                    [&](const ast::While& s)    { resolve_while(s); },
                    [&](const ast::ForIn& s)    { resolve_for_in(s, span); },
                    [&](const ast::ExprStmt& s) { resolve_expr(*s.expr); },
                    [&](const ast::Check& s)    { resolve_check(s, span); },
                    [&](const ast::Break&)      { if (_loop_depth == 0) error(span, "'break' outside of a loop"); },
                    [&](const ast::Continue&)   { if (_loop_depth == 0) error(span, "'continue' outside of a loop"); },
                }, stmt.kind);
            }

            TypeId infer_type(TypeId written, TypeId init_type, const SourceSpan& span)
            {
                if (const auto filled = fill_holes(types(), written, init_type))
                    return *filled;

                error(span, "cannot infer '_' from '" + type_name(init_type) + "'");
                return BaseTypes::Error;
            }

            void resolve_var_decl(const ast::VarDecl& var, const SourceSpan& span)
            {
                const auto* single = std::get_if<ast::PatName>(&var.pattern->kind);

                const TypeId written_type = var.type ? resolve_type(var.type, {.allow_infer = true}) : EmptyType;
                const bool has_hole = written_type != EmptyType && contains_infer(types(), written_type);
                TypeId type = written_type;

                if (var.init)
                {
                    const TypeId init_type = resolve_expr(*var.init, has_hole ? EmptyType : written_type);

                    if (written_type == EmptyType)
                        type = stored_type(*var.init, init_type);
                    else
                    {
                        if (has_hole)
                            type = infer_type(written_type, stored_type(*var.init, init_type), var.init->span);

                        expect_assignable(type, init_type, var.init->span);
                    }
                }
                else if (has_hole)
                {
                    error(span, "this declaration uses '_' and needs an initializer to infer from");
                    type = BaseTypes::Error;
                }
                else if (!single)
                {
                    type = BaseTypes::Error;
                }
                else if (written_type == EmptyType)
                {
                    error(span, "variable '" + single->name + "' needs a type or an initializer");
                    type = BaseTypes::Error;
                }
                else if (!has_default(_out, written_type))
                {
                    error(span, "variable '" + single->name + "' has type '" + type_name(written_type)
                        + "' which has no default value, give it an initializer");
                }
                else
                {
                    warn(span, "variable '" + single->name + "' doesn't have a initial value");
                }

                resolve_pattern(*var.pattern, type);
            }

            void resolve_return(const ast::Return& ret, const SourceSpan& span)
            {
                if (!_ret)
                {
                    TypeId type = ret.value ? resolve_expr(*ret.value) : BaseTypes::Void;

                    if (type == BaseTypes::None)
                    {
                        error(span, "cannot infer the return type from 'none', write the return type down");
                        type = BaseTypes::Error;
                    }

                    _ret = type;
                    return;
                }

                if (!ret.value)
                {
                    if (*_ret != BaseTypes::Void)
                        error(span, "missing return value, expected '" + type_name(*_ret) + "'");

                    return;
                }

                const TypeId value_type = resolve_expr(*ret.value, *_ret);

                if (*_ret == BaseTypes::Void)
                    error(ret.value->span, "a void function cannot return a value");
                else if (!assignable(*_ret, value_type))
                    error(span, "type mismatch: expected return type '" + type_name(*_ret)
                        + "' but got '" + type_name(value_type) + "'");
            }

            void expect_condition(const ast::Expr& cond)
            {
                const TypeId type = resolve_expr(cond);

                if (!assignable(BaseTypes::Bool, type))
                    error(cond.span, "type mismatch: condition doesn't result in bool, got '" + type_name(type) + "'");
            }

            void resolve_if(const ast::If& stmt)
            {
                expect_condition(*stmt.cond);
                resolve_stmt_in_own_scope(stmt.then_branch);

                if (stmt.else_branch)
                    resolve_stmt_in_own_scope(stmt.else_branch);
            }

            void resolve_while(const ast::While& stmt)
            {
                expect_condition(*stmt.cond);

                _loop_depth++;
                resolve_stmt_in_own_scope(stmt.body);
                _loop_depth--;
            }

            void resolve_for_in(const ast::ForIn& stmt, const SourceSpan& span)
            {
                const TypeId iterable_type = decay(resolve_expr(*stmt.iterable));

                TypeId element = BaseTypes::Error;

                if (iterable_type != BaseTypes::Error)
                {
                    const TypeKind kind = types().kind(iterable_type);

                    if (kind == TypeKind::Range || kind == TypeKind::Array || kind == TypeKind::Set)
                        element = types().element(iterable_type);
                    else if (kind == TypeKind::Map)
                        element = types().key(iterable_type);
                    else
                        error(stmt.iterable->span, "cannot iterate over '" + type_name(iterable_type) + "'");

                }

                scoped([&]
                {
                    _out.for_vars[&stmt] = declare_local(stmt.variable_name, element, span);

                    _loop_depth++;
                    resolve_stmt(*stmt.body);
                    _loop_depth--;
                });
            }

            void resolve_check(const ast::Check& check, const SourceSpan& span)
            {
                const TypeId expr_type = decay(resolve_expr(*check.expr));
                TypeId inner_type = BaseTypes::Error;

                if (expr_type != BaseTypes::Error)
                {
                    if (types().kind(expr_type) == TypeKind::Optional)
                        inner_type = types().element(expr_type);
                    else
                        error(check.expr->span, "'check' needs an optional, found '" + type_name(expr_type) + "'");
                }

                scoped([&]
                {
                    _out.check_vars[&check] = declare_local(check.variable_name, inner_type, span);
                    resolve_stmt(*check.good_branch);
                });

                if (check.bad_branch)
                    resolve_stmt_in_own_scope(check.bad_branch);
            }


            std::vector<TypeId> tuple_members(TypeId type, size_t count, const SourceSpan& span)
            {
                if (type != BaseTypes::Error)
                {
                    if (types().kind(type) == TypeKind::Tuple && types().members(type).size() == count)
                        return types().members(type);

                    error(span, "cannot destructure '" + type_name(type) + "' into " + std::to_string(count) + " elements");
                }

                return std::vector<TypeId>(count, BaseTypes::Error);
            }

            void resolve_pattern(const ast::Pattern& pattern, TypeId type)
            {
                std::visit(overload{
                    [&](const ast::PatWild&) {},
                    [&](const ast::PatName& n)
                    {
                        _out.pattern_vars[&n] = declare_local(n.name, type, pattern.span);
                    },
                    [&](const ast::PatPlace& n)
                    {
                        const TypeId place_type = decay(resolve_expr(*n.place));

                        if (place_type == BaseTypes::Error)
                            return;

                        if (!is_lvalue(*n.place))
                            error(n.place->span, "this is not an lvalue");
                        else
                        {
                            expect_assignable(place_type, type, n.place->span);
                        }
                    },
                    [&](const ast::PatTuple& t)
                    {
                        const std::vector<TypeId> members = tuple_members(type, t.elements.size(), pattern.span);

                        for (size_t i = 0; i < t.elements.size(); ++i)
                            resolve_pattern(*t.elements[i], members[i]);
                    }
                }, pattern.kind);
            }

            bool is_lvalue(const ast::Expr& expr) const
            {
                if (is_ref_typed(expr))
                    return true;

                return std::visit(overload{
                    [&](const ast::Name&)
                    {
                        const auto it = _out.exprs.find(&expr);
                        return it != _out.exprs.end()
                            && (it->second.ref == RefKind::Local || it->second.ref == RefKind::Capture);
                    },
                    [&](const ast::Index& index)   { return is_lvalue(*index.target); },
                    [&](const ast::Member& member) { return is_lvalue(*member.target); },
                    [](const auto&)                { return false; }
                }, expr.kind);
            }

            bool ensure_access_field(const StructInfo& info, const FieldInfo& field, const SourceSpan& span, const std::string& extra = "")
            {
                if (field.pub || (_caller && _caller->scope == info.scope))
                    return true;

                error(span, "field '" + field.name + "' is private" + extra);
                return false;
            }

            bool ensure_access_function(const FunctionInfo& fn, const SourceSpan& span)
            {
                if (fn.pub || (_caller && _caller->scope == fn.scope))
                    return true;

                error(span, "function '" + to_string(fn.path) + "' is private");
                return false;
            }



            TypeId resolve_expr(const ast::Expr& expr, TypeId expected = EmptyType)
            {
                const SourceSpan& span = expr.span;

                const ExprInfo info = std::visit(overload{
                    [&](const ast::NoneLit&)            { return make_einfo(BaseTypes::None); },
                    [&](const ast::IntLit&)             { return make_einfo(BaseTypes::Int); },
                    [&](const ast::FloatLit&)           { return make_einfo(BaseTypes::Float); },
                    [&](const ast::StringLit&)          { return make_einfo(BaseTypes::String); },
                    [&](const ast::BoolLit&)            { return make_einfo(BaseTypes::Bool); },
                    [&](const ast::ArrayLit& e)         { return resolve_array(e, span, expected); },
                    [&](const ast::TupleLit& e)         { return resolve_tuple_lit(e, expected); },
                    [&](const ast::StructLit& e)        { return resolve_struct_lit(e, span); },
                    [&](const ast::Name& e)             { return resolve_name(e, span); },
                    [&](const ast::Unary& e)            { return resolve_unary(e, span); },
                    [&](const ast::Binary& e)           { return resolve_binary(e, span); },
                    [&](const ast::Index& e)            { return resolve_index(e, span); },
                    [&](const ast::Member& e)           { return resolve_member(e, span); },
                    [&](const ast::Call& e)             { return resolve_call(e, span); },
                    [&](const ast::StaticCall& e)       { return resolve_static_call(e, span); },
                    [&](const ast::As& e)               { return resolve_as(e, span); },
                    [&](const ast::PatternAssign& e)    { return resolve_pattern_assign(e); },
                    [&](const ast::Lambda& e)           { return resolve_lambda(e, span, expected); }
                }, expr.kind);

                _out.exprs[&expr] = info;
                return info.type;
            }

            static TypeId without_optional(const TypeTable& types, TypeId expected)
            {
                return expected != EmptyType && types.kind(expected) == TypeKind::Optional ? types.element(expected) : expected;
            }

            ExprInfo resolve_array(const ast::ArrayLit& array, const SourceSpan& span, TypeId expected)
            {
                expected = without_optional(types(), expected);

                TypeId element_type = EmptyType;
                if (expected != EmptyType && types().kind(expected) == TypeKind::Array)
                    element_type = types().element(expected);

                for (const ast::ExprPtr& element : array.elements)
                {
                    const TypeId type = resolve_expr(*element, element_type);

                    if (element_type == EmptyType)
                        element_type = stored_type(*element, type);
                    else
                        expect_assignable(element_type, type, element->span);
                }

                if (element_type == EmptyType)
                {
                    error(span, "cannot infer the element type of an empty array, add a type annotation");
                    element_type = BaseTypes::Error;
                }

                return make_einfo(types().array_of(element_type));
            }

            ExprInfo resolve_tuple_lit(const ast::TupleLit& tuple, TypeId expected)
            {
                expected = without_optional(types(), expected);

                std::vector<TypeId> hints;
                if (expected != EmptyType && types().kind(expected) == TypeKind::Tuple
                    && types().members(expected).size() == tuple.elements.size())
                    hints = types().members(expected);

                std::vector<TypeId> actual;
                bool fits = !hints.empty();

                for (size_t i = 0; i < tuple.elements.size(); ++i)
                {
                    TypeId type = resolve_expr(*tuple.elements[i], hints.empty() ? EmptyType : hints[i]);

                    if (type == BaseTypes::Void)
                    {
                        error(tuple.elements[i]->span, "a tuple element cannot be void");
                        type = BaseTypes::Error;
                    }

                    if (!hints.empty() && !assignable(hints[i], type))
                        fits = false;

                    actual.push_back(stored_type(*tuple.elements[i], type));
                }

                return make_einfo(fits ? expected : types().tuple_of(std::move(actual)));
            }

            ExprInfo resolve_as(const ast::As& as, const SourceSpan& span)
            {
                const TypeId source = decay(resolve_expr(*as.expr));
                const TypeId target = resolve_type(as.type);

                if (source == BaseTypes::Error || target == BaseTypes::Error)
                    return make_einfo(BaseTypes::Error);

                if (target == BaseTypes::Void || types().kind(target) == TypeKind::Optional)
                {
                    error(as.type->span, "cannot use '" + type_name(target) + "' with 'as'");
                    return make_einfo(BaseTypes::Error);
                }

                if (types().kind(source) == TypeKind::Variant)
                {
                    const std::vector<TypeId>& alternatives = types().members(source);

                    if (std::ranges::find(alternatives, target) == alternatives.end())
                    {
                        error(as.type->span, "'" + type_name(target) + "' is not part of '" + type_name(source) + "'");
                        return make_einfo(BaseTypes::Error);
                    }
                }
                else if (types().kind(source) == TypeKind::Interface)
                {
                    if (!_out.impls.contains({target, types().interface_id(source)}))
                    {
                        error(as.type->span, "'" + type_name(target) + "' does not implement '" + type_name(source) + "'");
                        return make_einfo(BaseTypes::Error);
                    }
                }
                else if (source != BaseTypes::Any)
                {
                    error(span, "'as' needs a variant, an interface or any, found '" + type_name(source) + "'");
                    return make_einfo(BaseTypes::Error);
                }

                return make_einfo(types().optional_of(target));
            }

            ExprInfo resolve_pattern_assign(const ast::PatternAssign& assign)
            {
                resolve_pattern(*assign.pattern, resolve_expr(*assign.value));
                return make_einfo(BaseTypes::Void);
            }

            ExprInfo resolve_lambda(const ast::Lambda& lambda, const SourceSpan& span, TypeId expected)
            {
                expected = without_optional(types(), expected);

                std::vector<TypeId> hint_params;
                TypeId hint_ret = EmptyType;

                if (is_function_type(expected) && types().members(expected).size() == lambda.params.size())
                {
                    hint_params = types().members(expected);
                    hint_ret = types().function_return(expected);
                }

                std::vector<TypeId> param_types;

                for (size_t i = 0; i < lambda.params.size(); ++i)
                {
                    const ast::Param& param = lambda.params[i];
                    TypeId type = BaseTypes::Error;

                    if (param.type)
                        type = resolve_type(param.type);
                    else if (!hint_params.empty())
                        type = hint_params[i];
                    else
                        error(param.span, "cannot infer the type of parameter '" + param.name + "', add a type annotation");

                    if (type == BaseTypes::Void)
                    {
                        error(param.span, "a parameter cannot be void");
                        type = BaseTypes::Error;
                    }

                    param_types.push_back(type);
                }

                std::optional<TypeId> ret;

                if (lambda.return_type)
                    ret = resolve_type(lambda.return_type);
                else if (hint_ret != EmptyType && hint_ret != BaseTypes::Void && hint_ret != BaseTypes::Error
                    && hint_ret != BaseTypes::Infer)
                    ret = hint_ret;

                Body inner(_env, _site, _caller, ret, this);

                inner.scoped([&]
                {
                    for (size_t i = 0; i < lambda.params.size(); ++i)
                        inner.declare_local(lambda.params[i].name, param_types[i], lambda.params[i].span);

                    inner.resolve_block(lambda.body);
                });

                const TypeId final_ret = inner._ret.value_or(BaseTypes::Void);

                if (final_ret != BaseTypes::Void && final_ret != BaseTypes::Error && !block_always_returns(lambda.body))
                    error(span, "lambda does not return a value on every path");

                LambdaInfo info;

                for (TypeId type : param_types)
                    info.sig.params.push_back({type, false});

                info.sig.ret = final_ret;
                info.slot_count = inner.slot_count();
                info.file_index = _site.file;
                info.boxed = inner.take_boxed();
                info.captures = std::move(inner._captures.list);

                _out.lambdas[&lambda] = std::move(info);

                return make_einfo(types().function_of(std::move(param_types), final_ret));
            }

            ExprInfo resolve_struct_lit(const ast::StructLit& lit, const SourceSpan& span)
            {
                TypeId type = resolve_type(lit.type);

                if (type != BaseTypes::Error && !is_struct_type(type))
                {
                    error(span, "'" + type_name(type) + "' is not a struct");
                    type = BaseTypes::Error;
                }

                if (type == BaseTypes::Error)
                {
                    for (const ast::FieldInit& init : lit.fields)
                        resolve_expr(*init.value);

                    return make_einfo(BaseTypes::Error);
                }

                StructInfo& info = struct_of_type(type);
                std::vector<bool> field_was_set(info.fields.size(), false);
                std::vector<int> field_indices;

                for (const ast::FieldInit& init : lit.fields)
                {
                    const int field_index = find_field(info, init.name);
                    field_indices.push_back(field_index);

                    if (field_index < 0)
                    {
                        error(init.span, "'" + to_string(info.path) + "' has no field '" + init.name + "'");
                        resolve_expr(*init.value);
                        continue;
                    }

                    const size_t index = static_cast<size_t>(field_index);
                    const FieldInfo& field = info.fields[index];

                    ensure_access_field(info, field, init.span, ", make a factory function instead");

                    if (field_was_set[index])
                        error(init.span, "field '" + init.name + "' is set twice");

                    field_was_set[index] = true;

                    const TypeId value_type = resolve_expr(*init.value, field.type);
                    expect_assignable(field.type, value_type, init.value->span);
                }

                for (size_t i = 0; i < field_was_set.size(); i++)
                {
                    if (!field_was_set[i] && !has_default(_out, info.fields[i].type))
                        error(span, "missing field '" + info.fields[i].name + "', type '"
                            + type_name(info.fields[i].type) + "' has no default value");
                }

                _out.struct_lit_fields[&lit] = std::move(field_indices);

                return make_einfo(type, RefKind::StructLit, types().struct_id(type));
            }

            ExprInfo resolve_name(const ast::Name& name, const SourceSpan& span)
            {
                if (name.path.size() == 1)
                {
                    if (const auto variable = find_variable(name.path[0]))
                        return make_einfo(variable->type, variable->ref, variable->index);
                }

                if (name.path.size() >= 2)
                {
                    const Path type_path(name.path.begin(), name.path.end() - 1);

                    if (const auto found = _env.types.find_enum(_site, type_path))
                    {
                        const EnumInfo& info = _out.enums[static_cast<size_t>(*found)];
                        const auto variant = std::ranges::find(info.variants, name.path.back());

                        if (variant == info.variants.end())
                        {
                            error(span, "enum '" + to_string(info.path) + "' has no variant '" + name.path.back() + "'");
                            return make_einfo(BaseTypes::Error);
                        }

                        return make_einfo(info.type, RefKind::EnumVariant, static_cast<Id>(variant - info.variants.begin()));
                    }
                }

                error(span, "unknown variable '" + to_string(name.path) + "'");
                return make_einfo(BaseTypes::Error);
            }

            ExprInfo operator_error(const SourceSpan& span, TypeId lhs, TypeId rhs)
            {
                error(span, "operator cannot be applied to '" + type_name(lhs) + "' and '" + type_name(rhs) + "'");
                return make_einfo(BaseTypes::Error);
            }

            ExprInfo resolve_unary(const ast::Unary& unary, const SourceSpan& span)
            {
                const TypeId raw = resolve_expr(*unary.operant);

                if (raw == BaseTypes::Error)
                    return make_einfo(BaseTypes::Error);

                if (unary.op == ast::UnaryOp::Ref)
                {
                    if (raw == BaseTypes::Void)
                    {
                        error(span, "cannot take a reference to 'void'");
                        return make_einfo(BaseTypes::Error);
                    }

                    return make_einfo(types().kind(raw) == TypeKind::Ref ? raw : types().ref_of(raw));
                }

                const TypeId type = decay(raw);

                if (unary.op == ast::UnaryOp::Neg && is_numeric(type))
                    return make_einfo(type);

                if (unary.op == ast::UnaryOp::Not && type == BaseTypes::Bool)
                    return make_einfo(BaseTypes::Bool);

                if (unary.op == ast::UnaryOp::Copy && type != BaseTypes::Void)
                    return make_einfo(type);

                error(span, "operator cannot be applied to '" + type_name(type) + "'");
                return make_einfo(BaseTypes::Error);
            }

            ExprInfo resolve_binary(const ast::Binary& binary, const SourceSpan& span)
            {
                using Op = ast::BinaryOp;

                if (binary.op == Op::Assign)
                    return resolve_assign(binary);

                if (binary.op == Op::Rebind)
                    return resolve_rebind(binary);

                const TypeId lhs = decay(resolve_expr(*binary.lhs));
                const TypeId rhs = decay(resolve_expr(*binary.rhs));

                if (lhs == BaseTypes::Error || rhs == BaseTypes::Error)
                    return make_einfo(BaseTypes::Error);

                const bool same_type = lhs == rhs;
                const bool both_numeric = is_numeric(lhs) && is_numeric(rhs);

                switch (binary.op)
                {
                    case Op::Add:
                        if (both_numeric)
                            return make_einfo(promote_numeric(lhs, rhs));

                        if (lhs == BaseTypes::String && rhs == BaseTypes::String)
                            return make_einfo(BaseTypes::String);

                        if (same_type && (types().kind(lhs) == TypeKind::Array || types().kind(lhs) == TypeKind::Set))
                            return make_einfo(lhs);

                        return operator_error(span, lhs, rhs);

                    case Op::Sub:
                    case Op::Mul:
                    case Op::Div:
                        return both_numeric ? make_einfo(promote_numeric(lhs, rhs)) : operator_error(span, lhs, rhs);

                    case Op::Mod:
                        return lhs == BaseTypes::Int && rhs == BaseTypes::Int
                            ? make_einfo(BaseTypes::Int) : operator_error(span, lhs, rhs);

                    case Op::Eq:
                    case Op::NotEq:
                        return both_numeric || (same_type && lhs != BaseTypes::Void)
                            ? make_einfo(BaseTypes::Bool) : operator_error(span, lhs, rhs);

                    case Op::Identical:
                    case Op::NotIdentical:
                        return lhs != BaseTypes::Void && rhs != BaseTypes::Void && (assignable(lhs, rhs) || assignable(rhs, lhs))
                            ? make_einfo(BaseTypes::Bool) : operator_error(span, lhs, rhs);

                    case Op::Less:
                    case Op::LessEq:
                    case Op::Greater:
                    case Op::GreaterEq:
                        return both_numeric || (same_type && lhs == BaseTypes::String)
                            ? make_einfo(BaseTypes::Bool) : operator_error(span, lhs, rhs);

                    case Op::And:
                    case Op::Or:
                        return lhs == BaseTypes::Bool && rhs == BaseTypes::Bool
                            ? make_einfo(BaseTypes::Bool) : operator_error(span, lhs, rhs);

                    case Op::Range:
                    case Op::RangeInclusive:
                        return lhs == BaseTypes::Int && rhs == BaseTypes::Int
                            ? make_einfo(types().range_of(BaseTypes::Int)) : operator_error(span, lhs, rhs);

                    case Op::Assign:
                    case Op::Rebind:
                        break;
                }

                return make_einfo(BaseTypes::Error);
            }

            ExprInfo resolve_assign(const ast::Binary& assign)
            {
                const TypeId target_type = resolve_expr(*assign.lhs);
                const TypeId written_type = decay(target_type);
                const TypeId rhs_type = resolve_expr(*assign.rhs, written_type);

                if (target_type != BaseTypes::Error && !is_lvalue(*assign.lhs))
                    error(assign.lhs->span, "the left side of '=' is not an lvalue");
                else
                    expect_assignable(written_type, rhs_type, assign.rhs->span);

                return make_einfo(BaseTypes::Void);
            }

            ExprInfo resolve_rebind(const ast::Binary& rebind)
            {
                const TypeId target_type = resolve_expr(*rebind.lhs);
                const TypeId source_type = resolve_expr(*rebind.rhs);

                if (target_type == BaseTypes::Error || source_type == BaseTypes::Error)
                    return make_einfo(BaseTypes::Error);

                const bool stored = std::holds_alternative<ast::Name>(rebind.lhs->kind)
                    || std::holds_alternative<ast::Member>(rebind.lhs->kind)
                    || std::holds_alternative<ast::Index>(rebind.lhs->kind);

                if (types().kind(target_type) != TypeKind::Ref || !stored || !is_lvalue(*rebind.lhs))
                {
                    error(rebind.lhs->span, "'&=' needs a reference variable, field or element on the left, found '"
                        + type_name(target_type) + "'");
                    return make_einfo(BaseTypes::Error);
                }

                if (source_type == BaseTypes::Void)
                {
                    error(rebind.rhs->span, "cannot take a reference to 'void'");
                    return make_einfo(BaseTypes::Error);
                }

                const TypeId wanted = types().kind(source_type) == TypeKind::Ref ? source_type : types().ref_of(source_type);

                if (wanted != target_type)
                    error(rebind.rhs->span, "cannot rebind '" + type_name(target_type) + "' to '" + type_name(wanted) + "'");

                return make_einfo(BaseTypes::Void);
            }

            ExprInfo resolve_index(const ast::Index& index, const SourceSpan& span)
            {
                const TypeId target_type = decay(resolve_expr(*index.target));
                const TypeId index_type = resolve_expr(*index.indexer);

                if (target_type == BaseTypes::Error)
                    return make_einfo(BaseTypes::Error);

                const TypeKind kind = types().kind(target_type);

                if (kind == TypeKind::Array)
                {
                    expect_assignable(BaseTypes::Int, index_type, index.indexer->span);
                    return make_einfo(types().element(target_type));
                }

                if (kind == TypeKind::Map)
                {
                    expect_assignable(types().key(target_type), index_type, index.indexer->span);
                    return make_einfo(types().value(target_type));
                }

                if (kind == TypeKind::Tuple)
                {
                    const auto* literal = std::get_if<ast::IntLit>(&index.indexer->kind);

                    if (!literal)
                    {
                        error(index.indexer->span, "a tuple can only be indexed with an integer literal");
                        return make_einfo(BaseTypes::Error);
                    }

                    const std::vector<TypeId>& members = types().members(target_type);

                    if (literal->value < 0 || static_cast<uint64_t>(literal->value) >= members.size())
                    {
                        error(index.indexer->span, "tuple index " + std::to_string(literal->value)
                            + " is out of range (size " + std::to_string(members.size()) + ")");
                        return make_einfo(BaseTypes::Error);
                    }

                    return make_einfo(members[static_cast<size_t>(literal->value)]);
                }

                error(span, "cannot index into '" + type_name(target_type) + "'");
                return make_einfo(BaseTypes::Error);
            }

            ExprInfo resolve_member(const ast::Member& member, const SourceSpan& span)
            {
                const TypeId target_type = decay(resolve_expr(*member.target));

                if (target_type == BaseTypes::Error)
                    return make_einfo(BaseTypes::Error);

                if (is_struct_type(target_type))
                {
                    const StructInfo& info = struct_of_type(target_type);
                    const int field_index = find_field(info, member.name);

                    if (field_index >= 0)
                    {
                        const FieldInfo& field = info.fields[static_cast<size_t>(field_index)];

                        if (!ensure_access_field(info, field, span))
                            return make_einfo(BaseTypes::Error);

                        return make_einfo(field.type, RefKind::Field, field_index);
                    }
                }

                error(span, "'" + type_name(target_type) + "' has no field '" + member.name + "'");
                return make_einfo(BaseTypes::Error);
            }


            ExprInfo fail_call(const std::vector<ast::ExprPtr>& args)
            {
                for (const ast::ExprPtr& arg : args)
                    resolve_expr(*arg);

                return make_einfo(BaseTypes::Error);
            }

            ExprInfo resolve_call(const ast::Call& call, const SourceSpan& span)
            {
                std::optional<Callee> callee = resolve_callee(*call.callee);

                if (!callee)
                {
                    _out.exprs[call.callee.get()] = make_einfo(BaseTypes::Error);
                    return fail_call(call.args);
                }

                const bool closure = callee->ref == RefKind::Closure;
                const bool native = callee->ref == RefKind::Native || callee->ref == RefKind::NativeMethod;

                const std::vector<TypeId> arg_types = resolve_args(callee->sig, call.args, span);

                if (native && callee->refine)
                {
                    const bool usable = arg_types.size() == callee->sig.params.size()
                        && std::ranges::none_of(arg_types, [](TypeId t) { return t == BaseTypes::Error; });

                    if (!usable)
                    {
                        callee->sig.ret = BaseTypes::Error;
                    }
                    else if (auto refined = callee->refine(types(), callee->receiver_type, arg_types))
                    {
                        callee->sig.ret = *refined;
                    }
                    else
                    {
                        error(span, refined.error());
                        callee->sig.ret = BaseTypes::Error;
                    }
                }

                if (!closure)
                    _out.exprs[call.callee.get()] = make_einfo(callee->sig.ret, callee->ref, callee->index);

                if (native)
                    _out.native_sigs[&call] = callee->sig;

                return make_einfo(callee->sig.ret, closure ? RefKind::Closure : RefKind::None);
            }

            ExprInfo resolve_static_call(const ast::StaticCall& call, const SourceSpan& span)
            {
                const TypeId type = resolve_type(call.target);

                if (type == BaseTypes::Error)
                    return fail_call(call.args);

                std::optional<Callee> callee;

                if (const auto found = find_code_function(type, call.method))
                    callee = code_static_callee(*found, call.method, span);
                else
                    callee = find_native_static_function(type, call.method, span);

                if (!callee)
                    return fail_call(call.args);

                if (callee->ref == RefKind::Native || callee->ref == RefKind::NativeMethod)
                    _out.native_sigs[&call] = callee->sig;

                resolve_args(callee->sig, call.args, span);

                return make_einfo(callee->sig.ret, callee->ref, callee->index);
            }

            std::optional<Callee> code_static_callee(FunctionId id, const std::string& name, const SourceSpan& span)
            {
                const FunctionInfo& function = function_at(id);

                if (function.is_method)
                {
                    error(span, "'" + name + "' is a method, call it on a value");
                    return std::nullopt;
                }

                if (!ensure_access_function(function, span))
                    return std::nullopt;

                return make_callee(function.sig, RefKind::Function, id);
            }

            std::optional<Callee> find_native_static_function(TypeId type, const std::string& name, const SourceSpan& span)
            {
                if (types().kind(type) == TypeKind::Native)
                {
                    const std::string full_name = type_name(type) + "::" + name;

                    if (const auto match = _out.natives.find_function(types(), full_name))
                        return make_callee(match->sig, RefKind::Native, match->id);
                }

                if (const auto match = _out.natives.find_static_function(types(), type, name))
                    return make_callee(match->sig, RefKind::Native, match->id);

                error(span, "'" + type_name(type) + "' has no static function '" + name + "'");
                return std::nullopt;
            }

            Callee closure_callee(TypeId type)
            {
                FunctionSig sig;

                for (TypeId param : types().members(type))
                    sig.params.push_back({param, false});

                sig.ret = types().function_return(type);

                return make_callee(sig, RefKind::Closure, -1);
            }

            std::optional<Callee> resolve_callee(const ast::Expr& expr)
            {
                if (const ast::Name* name = std::get_if<ast::Name>(&expr.kind))
                {
                    if (auto closure = resolve_local_function(expr, *name))
                        return closure;

                    return resolve_function_callee(*name, expr.span);
                }

                if (const ast::Member* member = std::get_if<ast::Member>(&expr.kind))
                    return resolve_method_callee(expr, *member);

                return resolve_function_value(expr);
            }

            std::optional<Callee> resolve_local_function(const ast::Expr& expr, const ast::Name& name)
            {
                if (name.path.size() != 1)
                    return std::nullopt;

                const auto variable = find_variable(name.path[0]);

                if (!variable || !is_function_type(decay(variable->type)))
                    return std::nullopt;

                _out.exprs[&expr] = make_einfo(variable->type, variable->ref, variable->index);
                return closure_callee(decay(variable->type));
            }

            std::optional<Callee> resolve_function_value(const ast::Expr& expr)
            {
                const TypeId type = decay(resolve_expr(expr));

                if (type == BaseTypes::Error)
                    return std::nullopt;

                if (!is_function_type(type))
                {
                    error(expr.span, "'" + type_name(type) + "' cannot be called");
                    return std::nullopt;
                }

                return closure_callee(type);
            }

            std::optional<Callee> resolve_function_callee(const ast::Name& name, const SourceSpan& span)
            {
                if (const auto found = _env.names.find_function(_site, name.path))
                {
                    const FunctionInfo& function = function_at(*found);

                    if (!ensure_access_function(function, span))
                        return std::nullopt;

                    return make_callee(function.sig, RefKind::Function, *found);
                }

                const std::string full_name = to_string(name.path);

                if (auto match = _out.natives.find_function(types(), full_name))
                {
                    Callee callee = make_callee(match->sig, RefKind::Native, match->id);
                    callee.refine = match->refine;
                    return callee;
                }

                error(span, "unknown function '" + full_name + "'");
                return std::nullopt;
            }

            std::optional<Callee> resolve_method_callee(const ast::Expr& expr, const ast::Member& member)
            {
                const SourceSpan& span = expr.span;
                const TypeId receiver_type = decay(resolve_expr(*member.target));

                if (receiver_type == BaseTypes::Error)
                    return std::nullopt;

                if (const auto found = find_code_function(receiver_type, member.name))
                {
                    const FunctionInfo& function = function_at(*found);

                    if (!function.is_method)
                    {
                        error(span, "'" + member.name + "' is a static function, not a method");
                        return std::nullopt;
                    }

                    if (!ensure_access_function(function, span))
                        return std::nullopt;

                    return make_callee(function.sig, RefKind::Method, *found, member.target.get());
                }

                if (types().kind(receiver_type) == TypeKind::Interface)
                {
                    const InterfaceInfo& iface = _out.interfaces[static_cast<size_t>(types().interface_id(receiver_type))];

                    for (InterfaceFnId id : iface.fns)
                    {
                        const InterfaceFnInfo& ifn = _out.interface_fns[static_cast<size_t>(id)];

                        if (ifn.name == member.name)
                            return make_callee(ifn.sig, RefKind::InterfaceMethod, id, member.target.get());
                    }
                }

                if (is_struct_type(receiver_type))
                {
                    const StructInfo& info = struct_of_type(receiver_type);
                    const int field_index = find_field(info, member.name);

                    if (field_index >= 0 && is_function_type(info.fields[static_cast<size_t>(field_index)].type))
                    {
                        const FieldInfo& field = info.fields[static_cast<size_t>(field_index)];

                        if (!ensure_access_field(info, field, span))
                            return std::nullopt;

                        _out.exprs[&expr] = make_einfo(field.type, RefKind::Field, field_index);
                        return closure_callee(field.type);
                    }
                }

                if (auto match = _out.natives.find_method(types(), receiver_type, member.name))
                {
                    Callee callee = make_callee(match->sig, RefKind::NativeMethod, match->id, member.target.get());
                    callee.refine = match->refine;
                    callee.receiver_type = receiver_type;
                    return callee;
                }

                error(span, "'" + type_name(receiver_type) + "' has no method '" + member.name + "'");
                return std::nullopt;
            }

            std::vector<TypeId> resolve_args(const FunctionSig& sig, const std::vector<ast::ExprPtr>& args, const SourceSpan& span)
            {
                std::vector<TypeId> arg_types;
                arg_types.reserve(args.size());

                const size_t param_count = sig.params.size();
                const size_t arg_count = args.size();

                if (sig.variadic)
                {
                    const size_t min_args = param_count > 0 ? param_count - 1 : 0;

                    if (arg_count < min_args)
                        error(span, "expected at least " + std::to_string(min_args) + " argument(s), found " + std::to_string(arg_count));
                }
                else if (arg_count != param_count)
                {
                    error(span, "expected " + std::to_string(param_count) + " argument(s), found " + std::to_string(arg_count));
                }

                for (size_t i = 0; i < arg_count; ++i)
                {
                    const ast::Expr& arg = *args[i];
                    const ParamSig* param = param_for_argument(sig, i);

                    if (!param)
                    {
                        arg_types.push_back(resolve_expr(arg));
                        continue;
                    }

                    const TypeId arg_type = resolve_expr(arg, param->type);
                    arg_types.push_back(arg_type);

                    expect_assignable(param->type, arg_type, arg.span);
                }

                return arg_types;
            }
        };
    }


    void resolve_body(const Env& env, FunctionInfo& info)
    {
        Body body(env, site_of(info), &info, info.sig.ret);
        body.resolve_function(info);
        info.slot_count = body.slot_count();
        info.boxed = body.take_boxed();
    }
}