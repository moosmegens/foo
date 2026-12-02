#include "type_rules.hpp"

#include <algorithm>


namespace foo::resolving
{
    bool assignable(const ResolveOutput& out, TypeId to, TypeId from)
    {
        const TypeTable& types = out.type_table;

        if (to == BaseTypes::Error || from == BaseTypes::Error || to == from)
            return true;

        if (to == BaseTypes::Any)
            return from != BaseTypes::Void;

        if (to == BaseTypes::Float && from == BaseTypes::Int)
            return true;

        switch (types.kind(to))
        {
            case TypeKind::Variant:
            {
                const std::vector<TypeId>& alternatives = types.members(to);

                if (types.kind(from) == TypeKind::Variant)
                {
                    return std::ranges::all_of(types.members(from), [&](TypeId f)
                    {
                        return std::ranges::find(alternatives, f) != alternatives.end();
                    });
                }

                return std::ranges::find(alternatives, from) != alternatives.end();
            }

            case TypeKind::Interface:
                return out.impls.contains({from, types.interface_id(to)});

            case TypeKind::Function:
                return types.kind(from) == TypeKind::Function
                    && types.function_return(to) == BaseTypes::Infer
                    && types.members(to) == types.members(from);

            case TypeKind::Optional:
                if (from == BaseTypes::None)
                    return true;

                return types.kind(from) != TypeKind::Optional && assignable(out, types.element(to), from);

            default:
                return false;
        }
    }

    namespace
    {
        bool has_default(const ResolveOutput& out, TypeId type, std::vector<StructId>& visiting)
        {
            const TypeTable& types = out.type_table;

            switch (types.kind(type))
            {
                case TypeKind::Bool:
                case TypeKind::Int:
                case TypeKind::Float:
                case TypeKind::String:
                case TypeKind::Array:
                case TypeKind::Map:
                case TypeKind::Optional:
                case TypeKind::Void:
                case TypeKind::Set:
                case TypeKind::Error:
                    return true;

                case TypeKind::Tuple:
                    return std::ranges::all_of(types.members(type), [&](TypeId m) { return has_default(out, m, visiting); });

                case TypeKind::Struct:
                {
                    const StructId id = types.struct_id(type);

                    if (std::ranges::find(visiting, id) != visiting.end())
                        return true;

                    visiting.push_back(id);

                    const bool ok = std::ranges::all_of(out.structs[static_cast<size_t>(id)].fields,
                        [&](const FieldInfo& f) { return has_default(out, f.type, visiting); });

                    visiting.pop_back();
                    return ok;
                }

                default:
                    return false;
            }
        }

        TypeId with_element(TypeTable& types, TypeKind kind, TypeId element)
        {
            switch (kind)
            {
                case TypeKind::Array:    return types.array_of(element);
                case TypeKind::Set:      return types.set_of(element);
                case TypeKind::Range:    return types.range_of(element);
                case TypeKind::Ref:      return types.ref_of(element);
                default:                 return types.optional_of(element);
            }
        }
    }

    bool has_default(const ResolveOutput& out, TypeId type)
    {
        std::vector<StructId> visiting;
        return has_default(out, type, visiting);
    }

    bool is_value_type(const TypeTable& types, TypeId type)
    {
        switch (types.kind(type))
        {
            case TypeKind::Error:
            case TypeKind::None:
            case TypeKind::Bool:
            case TypeKind::Int:
            case TypeKind::Float:
            case TypeKind::String:
            case TypeKind::Enum:
                return true;

            case TypeKind::Optional:
                return is_value_type(types, types.element(type));

            case TypeKind::Tuple:
                return std::ranges::all_of(types.members(type), [&](TypeId m) { return is_value_type(types, m); });

            default:
                return false;
        }
    }

    bool contains_infer(const TypeTable& types, TypeId type)
    {
        if (type == BaseTypes::Infer)
            return true;

        switch (types.kind(type))
        {
            case TypeKind::Array:
            case TypeKind::Optional:
            case TypeKind::Set:
            case TypeKind::Range:
            case TypeKind::Ref:
                return contains_infer(types, types.element(type));

            case TypeKind::Map:
                return contains_infer(types, types.key(type)) || contains_infer(types, types.value(type));

            case TypeKind::Tuple:
            case TypeKind::Variant:
                return std::ranges::any_of(types.members(type), [&](TypeId m) { return contains_infer(types, m); });

            default:
                return false;
        }
    }

    bool assignable_decayed(const ResolveOutput& out, TypeId to, TypeId from)
    {
        if (assignable(out, to, from))
            return true;

        const TypeTable& types = out.type_table;
        return types.kind(from) == TypeKind::Ref && assignable(out, to, types.element(from));
    }

    std::optional<TypeId> fill_holes(TypeTable& types, TypeId pattern, TypeId actual)
    {
        if (pattern == BaseTypes::Infer)
        {
            if (actual == BaseTypes::Void || actual == BaseTypes::None)
                return std::nullopt;

            return actual;
        }

        if (!contains_infer(types, pattern))
            return pattern;

        if (actual == BaseTypes::Error)
            return BaseTypes::Error;

        const TypeKind pattern_kind = types.kind(pattern);
        const TypeKind actual_kind = types.kind(actual);

        if (pattern_kind == TypeKind::Optional)
        {
            const TypeId inner_actual = actual_kind == TypeKind::Optional ? types.element(actual) : actual;

            if (const auto inner = fill_holes(types, types.element(pattern), inner_actual))
                return types.optional_of(*inner);

            return std::nullopt;
        }

        if (pattern_kind != actual_kind)
            return std::nullopt;

        switch (pattern_kind)
        {
            case TypeKind::Array:
            case TypeKind::Set:
            case TypeKind::Range:
            case TypeKind::Ref:
            {
                const auto element = fill_holes(types, types.element(pattern), types.element(actual));
                return element ? std::optional<TypeId>(with_element(types, pattern_kind, *element)) : std::nullopt;
            }

            case TypeKind::Map:
            {
                const auto key = fill_holes(types, types.key(pattern), types.key(actual));
                const auto value = fill_holes(types, types.value(pattern), types.value(actual));
                return key && value ? std::optional<TypeId>(types.map_of(*key, *value)) : std::nullopt;
            }

            case TypeKind::Tuple:
            {
                const std::vector<TypeId> wanted = types.members(pattern);
                const std::vector<TypeId> found = types.members(actual);

                if (wanted.size() != found.size())
                    return std::nullopt;

                std::vector<TypeId> elements;

                for (size_t i = 0; i < wanted.size(); ++i)
                {
                    const auto member = fill_holes(types, wanted[i], found[i]);

                    if (!member)
                        return std::nullopt;

                    elements.push_back(*member);
                }

                return types.tuple_of(std::move(elements));
            }

            default:
                return std::nullopt;
        }
    }
}