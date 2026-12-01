#ifndef FOO_RESOLVING_NAMES_HPP
#define FOO_RESOLVING_NAMES_HPP


#include <map>
#include <optional>
#include <string>
#include <vector>

#include <foo/resolver.hpp>

namespace foo::resolving
{
    struct Site
    {
        int file = -1;
        Path scope;
    };

    inline Site site_of(const DeclInfo& decl) { return {decl.file_index, decl.scope}; }

    enum class NameKind { Struct, Enum, Interface, Alias, Function };

    struct Named
    {
        NameKind kind;
        Id id;
    };

    class Names
    {
    public:
        void set_imports(int file, std::vector<Path> imports)
        {
            if (static_cast<size_t>(file) >= _imports.size())
                _imports.resize(static_cast<size_t>(file) + 1);

            _imports[static_cast<size_t>(file)] = std::move(imports);
        }

        bool declare(const Path& path, Named named)
        {
            return (named.kind == NameKind::Function ? _functions : _types).emplace(path, named).second;
        }

        std::optional<Named> find_type(const Site& site, const Path& name) const
        {
            return find(_types, site, name);
        }

        std::optional<FunctionId> find_function(const Site& site, const Path& name) const
        {
            if (const auto found = find(_functions, site, name))
                return found->id;

            return std::nullopt;
        }

    private:
        using Table = std::map<Path, Named>;

        std::optional<Named> find(const Table& table, const Site& site, const Path& name) const
        {
            Path scope = site.scope;

            while (true)
            {
                if (const auto it = table.find(path_concat(scope, name)); it != table.end())
                    return it->second;

                if (scope.empty())
                    break;

                scope.pop_back();
            }

            if (site.file >= 0 && static_cast<size_t>(site.file) < _imports.size())
                for (const Path& import : _imports[static_cast<size_t>(site.file)])
                    if (const auto it = table.find(path_concat(import, name)); it != table.end())
                        return it->second;

            return std::nullopt;
        }

        Table _types;
        Table _functions;
        std::vector<std::vector<Path>> _imports;
    };
}

#endif //FOO_RESOLVING_NAMES_HPP
