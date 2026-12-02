#include "type_resolver.hpp"

#include <foo/util/overloaded.hpp>

#include "type_rules.hpp"


namespace foo::resolving
{
    size_t TypeResolver::add_alias(const ast::AliasDecl& decl, Path path, Site site, SourceSpan span)
    {
        _aliases.push_back({&decl, std::move(path), std::move(site), span});
        return _aliases.size() - 1;
    }

    void TypeResolver::resolve_aliases()
    {
        for (size_t i = 0; i < _aliases.size(); i++)
            resolve_alias(i);
    }

    TypeId TypeResolver::resolve_alias(size_t index)
    {
        Alias& alias = _aliases[index];

        if (alias.state == State::Done)
            return alias.type;

        if (alias.state == State::Resolving)
        {
            error(alias.site, alias.span, "type alias '" + to_string(alias.path) + "' refers to itself");
            return BaseTypes::Error;
        }

        alias.state = State::Resolving;

        alias.type = resolve(alias.decl->type, alias.site);
        alias.state = State::Done;

        return alias.type;
    }

    std::optional<EnumId> TypeResolver::find_enum(const Site& site, const Path& path)
    {
        const auto found = _names.find_type(site, path);

        if (!found)
            return std::nullopt;

        if (found->kind == NameKind::Enum)
            return found->id;

        if (found->kind == NameKind::Alias)
        {
            const TypeId aliased = resolve_alias(static_cast<size_t>(found->id));

            if (_out.type_table.kind(aliased) == TypeKind::Enum)
                return _out.type_table.enum_id(aliased);
        }

        return std::nullopt;
    }

    TypeId TypeResolver::resolve(const ast::TypeExprPtr& type, const Site& site, TypeCtx ctx)
    {
        if (!type)
            return BaseTypes::Error;

        TypeTable& types = _out.type_table;

        return std::visit(overload{
            [&](const ast::NamedType& n) -> TypeId
            {
                return resolve_named(n.path, site, type->span, ctx);
            },
            [&](const ast::ArrayType& a) -> TypeId
            {
                return types.array_of(resolve(a.element_type, site, ctx));
            },
            [&](const ast::MapType& m) -> TypeId
            {
                const TypeId key = resolve_key(m.key_type, site, ctx);
                return types.map_of(key, resolve(m.value_type, site, ctx));
            },
            [&](const ast::SetType& s) -> TypeId
            {
                return types.set_of(resolve_key(s.element_type, site, ctx));
            },
            [&](const ast::OptionalType& o) -> TypeId
            {
                return types.optional_of(resolve(o.element_type, site, ctx));
            },
            [&](const ast::TupleType& t) -> TypeId
            {
                std::vector<TypeId> elements;

                for (const ast::TupleElem& element : t.elements)
                {
                    TypeId id = resolve(element.type, site, ctx);

                    if (id == BaseTypes::Void)
                    {
                        error(site, element.type->span, "a tuple element cannot be void");
                        id = BaseTypes::Error;
                    }

                    elements.push_back(id);
                }

                return types.tuple_of(std::move(elements));
            },
            [&](const ast::VariantType& v) -> TypeId
            {
                std::vector<TypeId> alternatives;

                for (const ast::TypeExprPtr& alternative : v.alternatives)
                {
                    TypeId id = resolve(alternative, site, ctx);

                    if (id == BaseTypes::Void || id == BaseTypes::Any)
                    {
                        error(site, alternative->span, "a variant cannot contain '" + name_of(id) + "'");
                        id = BaseTypes::Error;
                    }

                    alternatives.push_back(id);
                }

                return types.variant_of(std::move(alternatives));
            },
            [&](const ast::FnType& f) -> TypeId
            {
                std::vector<TypeId> params;

                for (const ast::TypeExprPtr& param : f.params)
                {
                    TypeId id = resolve(param, site);

                    if (id == BaseTypes::Void)
                    {
                        error(site, param->span, "a function type parameter cannot be void");
                        id = BaseTypes::Error;
                    }

                    params.push_back(id);
                }

                return types.function_of(std::move(params), f.ret ? resolve(f.ret, site) : BaseTypes::Void);
            },
            [&](const ast::RefType& r) -> TypeId
            {
                const TypeId element = resolve(r.element_type, site, ctx);

                if (element == BaseTypes::Error)
                    return BaseTypes::Error;

                if (element == BaseTypes::Void)
                {
                    error(site, type->span, "cannot make a reference to 'void'");
                    return BaseTypes::Error;
                }

                if (types.kind(element) == TypeKind::Ref)
                {
                    error(site, type->span, "a reference to a reference is not allowed, '" + name_of(element) + "' is already one");
                    return BaseTypes::Error;
                }

                return types.ref_of(element);
            },
        }, type->type);
    }

    TypeId TypeResolver::resolve_key(const ast::TypeExprPtr& type, const Site& site, TypeCtx ctx)
    {
        const TypeId key = resolve(type, site, ctx);

        if (key != BaseTypes::Infer && !is_value_type(_out.type_table, key))
            error(site, type->span, "'" + name_of(key) + "' cannot be a key or set element: only int, float, bool, "
                "string, enums and tuples or optionals of those can");

        return key;
    }

    TypeId TypeResolver::resolve_named(const Path& path, const Site& site, SourceSpan span, TypeCtx ctx)
    {
        TypeTable& types = _out.type_table;

        if (path.size() == 1)
        {
            const std::string& s = path[0];

            if (s == "int")     return BaseTypes::Int;
            if (s == "float")   return BaseTypes::Float;
            if (s == "bool")    return BaseTypes::Bool;
            if (s == "string")  return BaseTypes::String;
            if (s == "void")    return BaseTypes::Void;
            if (s == "any")     return BaseTypes::Any;

            if (s == "_")
            {
                if (ctx.allow_infer)
                    return BaseTypes::Infer;

                error(site, span, "'_' can only be used in the type of a variable, it is inferred from the initializer");
                return BaseTypes::Error;
            }
        }

        if (const auto found = _names.find_type(site, path))
        {
            switch (found->kind)
            {
                case NameKind::Struct:      return types.struct_of(found->id);
                case NameKind::Enum:        return types.enum_of(found->id);
                case NameKind::Interface:   return types.interface_of(found->id);
                case NameKind::Alias:       return resolve_alias(static_cast<size_t>(found->id));
                case NameKind::Function:    break;
            }
        }

        if (const TypeId native = _out.natives.find_type(types, to_string(path)); native != EmptyType)
            return native;

        error(site, span, "unknown type '" + to_string(path) + "'");
        return BaseTypes::Error;
    }
}