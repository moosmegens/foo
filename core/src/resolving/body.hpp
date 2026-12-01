#ifndef FOO_RESOLVE_BODY_HPP
#define FOO_RESOLVE_BODY_HPP


#include "names.hpp"
#include "type_resolver.hpp"


namespace foo::resolving
{
    struct Env
    {
        ResolveOutput& out;
        const Names& names;
        TypeResolver& types;
        Diagnostics& diag;
    };

    void resolve_body(const Env& env, FunctionInfo& info);
}


#endif //FOO_RESOLVE_BODY_HPP