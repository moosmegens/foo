#ifndef FOO_RESOLVE_TYPE_RULES_HPP
#define FOO_RESOLVE_TYPE_RULES_HPP


#include <optional>

#include <foo/resolver.hpp>


namespace foo::resolving
{
    bool assignable(const ResolveOutput& out, TypeId to, TypeId from);

    bool is_value_type(const TypeTable& types, TypeId type);

    bool has_default(const ResolveOutput& out, TypeId type);

    bool contains_infer(const TypeTable& types, TypeId type);
    
    bool assignable_decayed(const ResolveOutput& out, TypeId to, TypeId from);

    std::optional<TypeId> fill_holes(TypeTable& types, TypeId pattern, TypeId actual);
}


#endif //FOO_RESOLVE_TYPE_RULES_HPP