#ifndef FOO_RESOLVE_TYPE_RESOLVER_HPP
#define FOO_RESOLVE_TYPE_RESOLVER_HPP


#include <optional>

#include "names.hpp"
#include "diagnostics.hpp"


namespace foo::resolving
{
    struct TypeCtx
    {
        bool allow_infer = false;
    };

    class TypeResolver
    {
    public:
        TypeResolver(ResolveOutput& out, const Names& names, Diagnostics& diag)
            : _out(out), _names(names), _diag(diag) {}

        size_t add_alias(const ast::AliasDecl& decl, Path path, Site site, SourceSpan span);

        void resolve_aliases();

        TypeId resolve(const ast::TypeExprPtr& type, const Site& site, TypeCtx ctx = {});

        std::optional<EnumId> find_enum(const Site& site, const Path& path);

    private:
        enum class State { Pending, Resolving, Done };

        struct Alias
        {
            const ast::AliasDecl* decl = nullptr;
            Path path;
            Site site;
            SourceSpan span;

            TypeId type = EmptyType;
            State state = State::Pending;
        };

        TypeId resolve_key(const ast::TypeExprPtr& type, const Site& site, TypeCtx ctx);
        TypeId resolve_named(const Path& path, const Site& site, SourceSpan span, TypeCtx ctx);
        TypeId resolve_alias(size_t index);

        void error(const Site& site, SourceSpan span, std::string message) const
        {
            _diag.error(site.file, span, std::move(message));
        }

        std::string name_of(TypeId type) const { return type_name(type, _out); }

        ResolveOutput& _out;
        const Names& _names;
        Diagnostics& _diag;
        std::vector<Alias> _aliases;
    };
}


#endif //FOO_RESOLVE_TYPE_RESOLVER_HPP