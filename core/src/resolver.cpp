#include <foo/resolver.hpp>

#include <algorithm>

#include <foo/util/overloaded.hpp>

#include "resolving/body.hpp"

namespace foo
{
// type table
    TypeTable::TypeTable()
    {
        for (TypeKind k : BaseKinds)
            intern(k);
    }

    TypeId TypeTable::intern(TypeKind kind, Id a, Id b, std::vector<TypeId> list)
    {
        Type t{kind, a, b, std::move(list)};

        auto [it, inserted] = _ids.try_emplace(t, static_cast<TypeId>(_types.size()));
        if (inserted)
            _types.push_back(t);

        return it->second;
    }

    TypeId TypeTable::variant_of(std::vector<TypeId> alternatives)
    {
        std::vector<TypeId> flat;

        for (TypeId a : alternatives)
        {
            if (a == BaseTypes::Error)
                return BaseTypes::Error;

            if (kind(a) == TypeKind::Variant)
                flat.insert(flat.end(), members(a).begin(), members(a).end());
            else
                flat.push_back(a);
        }

        std::ranges::sort(flat);
        flat.erase(std::unique(flat.begin(), flat.end()), flat.end());

        if (flat.size() == 1)
            return flat[0];

        return intern(TypeKind::Variant, EmptyId, EmptyId, std::move(flat));
    }

// native reg
    TypeId NativeRegistry::type(TypeTable& types, std::string_view full_name)
    {
        std::string key{full_name};

        auto [it, inserted] = _type_ids.try_emplace(key, static_cast<NativeTypeId>(_type_names.size()));

        if (inserted)
            _type_names.push_back(std::move(key));

        return types.native_of(it->second);
    }

    TypeId NativeRegistry::find_type(TypeTable& types, std::string_view full_name) const
    {
        auto it = _type_ids.find(std::string{full_name});
        if (it == _type_ids.end())
            return EmptyType;

        return types.native_of(it->second);
    }

    NativeFunctionId NativeRegistry::add_function(std::string name, FunctionSig sig, NativeRefine refine)
    {
        return add(std::move(name), Kind::Function,
            [sig = std::move(sig)](TypeTable&, TypeId) -> std::optional<FunctionSig>
            {
                return sig;
            },
            std::move(refine));
    }

    NativeFunctionId NativeRegistry::add_method(std::string name, TypeId receiver, FunctionSig sig)
    {
        return add(std::move(name), Kind::Method,
            [receiver, sig = std::move(sig)](TypeTable&, TypeId r) -> std::optional<FunctionSig>
            {
                if (r != receiver)
                    return std::nullopt;

                return sig;
            });
    }

    NativeFunctionId NativeRegistry::add_method(std::string name, NativeResolver resolve, NativeRefine refine)
    {
        return add(std::move(name), Kind::Method, std::move(resolve), std::move(refine));
    }

    NativeFunctionId NativeRegistry::add_static_function(std::string name, TypeId target, FunctionSig sig)
    {
        return add(std::move(name), Kind::Static,
            [target, sig = std::move(sig)](TypeTable&, TypeId t) -> std::optional<FunctionSig>
            {
                if (t != target)
                    return std::nullopt;

                return sig;
            });
    }

    NativeFunctionId NativeRegistry::add_static_function(std::string name, NativeResolver resolve)
    {
        return add(std::move(name), Kind::Static, std::move(resolve));
    }


    NativeFunctionId NativeRegistry::add(std::string name, Kind kind, NativeResolver resolve, NativeRefine refine)
    {
        _entries.push_back({std::move(name), kind, std::move(resolve), std::move(refine)});

        return static_cast<NativeFunctionId>(_entries.size() - 1);
    }

    std::optional<NativeRegistry::Match> NativeRegistry::find(
        Kind kind, TypeTable& types, TypeId receiver, std::string_view name) const
    {
        for (auto i = _entries.size(); i-- > 0;)
        {
            const Entry& e = _entries[i];

            if (e.kind != kind || e.name != name)
                continue;

            if (auto sig = e.resolve(types, receiver))
                return Match{static_cast<NativeFunctionId>(i), std::move(*sig), e.refine};
        }

        return std::nullopt;
    }

// type name
    std::string type_name(TypeId type, const ResolveOutput& output)
    {
        const auto& natives = output.natives;

        if (type == EmptyType)
            return "<none>";

        const TypeTable& types = output.type_table;

        switch (types.kind(type))
        {
            case TypeKind::Error:   return "ERROR";
            case TypeKind::Void:    return "void";
            case TypeKind::Bool:    return "bool";
            case TypeKind::Int:     return "int";
            case TypeKind::Float:   return "float";
            case TypeKind::String:  return "string";
            case TypeKind::Any:     return "any";
            case TypeKind::None:    return "none";
            case TypeKind::Infer:   return "_";

            case TypeKind::Range:
                return "range<" + type_name(types.element(type), output) + ">";

            case TypeKind::Array:
                return "[]" + type_name(types.element(type), output);

            case TypeKind::Optional:
                return "?" + type_name(types.element(type), output);

            case TypeKind::Map:
                return "[" + type_name(types.key(type), output)
                    + ", " + type_name(types.value(type), output) + "]";

            case TypeKind::Set:
                return "[" + type_name(types.element(type), output) + "]";

            case TypeKind::Ref:
                return "&" + type_name(types.element(type), output);

            case TypeKind::Interface:
            {
                InterfaceId id = types.interface_id(type);
                return to_string(output.interfaces[static_cast<size_t>(id)].path);
            }

            case TypeKind::Tuple:
            case TypeKind::Variant:
            {
                const bool tuple = types.kind(type) == TypeKind::Tuple;

                std::string out = "(";
                bool first = true;

                for (TypeId member : types.members(type))
                {
                    if (!first)
                        out += tuple ? ", " : " | ";

                    first = false;
                    out += type_name(member, output);
                }

                return out + ")";
            }

            case TypeKind::Function:
            {
                std::string out = "fn(";
                bool first = true;

                for (TypeId param : types.members(type))
                {
                    if (!first)
                        out += ", ";

                    first = false;
                    out += type_name(param, output);
                }

                out += ")";

                if (types.function_return(type) != BaseTypes::Void)
                    out += " -> " + type_name(types.function_return(type), output);

                return out;
            }

            case TypeKind::Struct:
            {
                StructId id = types.struct_id(type);
                return to_string(output.structs[static_cast<size_t>(id)].path);
            }

            case TypeKind::Enum:
            {
                EnumId id = types.enum_id(type);
                return to_string(output.enums[static_cast<size_t>(id)].path);
            }

            case TypeKind::Native:
            {
                NativeTypeId id = types.native_id(type);
                return natives.type_names()[static_cast<size_t>(id)];
            }
        }

        return "<unknown>";
    }

    std::string to_string(const ResolveOutput& o, const StructInfo& _struct, bool nerd)
    {
        std::string result = foo::to_string(_struct.path);


        result += "{ ";
        bool first = true;
        for (const auto& f : _struct.fields)
        {
            if (!first)
                result += ", ";

            result += f.name;
            if (nerd)
            {
                result += ": ";
                result += type_name(f.type, o);
            }

            first = false;
        }

        result += " }";


        return result;
    }

    std::string to_string(const ResolveOutput& o, const FunctionSig& sig)
    {
        std::string result;

        result += "(";
        bool first = true;
        for (const ParamSig& arg : sig.params)
        {
            if (!first)
                result += ", ";

            result += type_name(arg.type, o);
            first = false;
        }
        if (sig.variadic)
        {
            result += "...";
        }
        result += ")";

        result += " -> " + type_name(sig.ret, o);

        return result;
    }

    std::string to_string(const ResolveOutput& o, const FunctionInfo& _function, [[maybe_unused]] bool nerd)
    {
        std::string result = foo::to_string(_function.path);

        result += to_string(o, _function.sig);

        return result;
    }


    namespace resolving
    {
        namespace
        {
            template<class Info>
            Info make_info(int file, const Path& scope, const std::string& name, SourceSpan span)
            {
                Info info;
                info.path = path_child(scope, name);
                info.scope = scope;
                info.file_index = file;
                info.span = span;
                return info;
            }

            bool has_field(const StructInfo& info, const std::string& name)
            {
                return std::ranges::any_of(info.fields, [&](const FieldInfo& f) { return f.name == name; });
            }

            enum class Visit { No, Visiting, Done };
        }


        class Resolver
        {
        public:
            explicit Resolver(const ResolverInput& input)
                : _input(input), _diag(_out.errors, _out.warnings), _types(_out, _names, _diag), _env{_out, _names, _types, _diag} {}

            ResolveOutput run()
            {
                _out.type_table = _input.types;
                _out.natives = _input.natives;

                declare_files();
                resolve_data_types();
                resolve_codes();
                resolve_signatures();
                check_impls();

                for (FunctionInfo& info : _out.functions)
                    resolve_body(_env, info);

                return std::move(_out);
            }

        private:
            const ResolverInput& _input;
            ResolveOutput _out;
            Names _names;
            Diagnostics _diag;
            TypeResolver _types;
            Env _env;


            void error(int file, SourceSpan span, std::string message) { _diag.error(file, span, std::move(message)); }

            std::string name_of(TypeId type) const { return type_name(type, _out); }

            StructInfo& struct_at(StructId id) { return _out.structs[static_cast<size_t>(id)]; }
            FunctionInfo& function_at(FunctionId id) { return _out.functions[static_cast<size_t>(id)]; }



            void declare_files()
            {
                for (size_t i = 0; i < _input.files.size(); ++i)
                {
                    const ResolverFile& file = _input.files[i];

                    std::vector<Path> imports;
                    for (const ast::ImportDecl& import : file.imports)
                        imports.push_back(from_file_path(import.name));

                    _names.set_imports(static_cast<int>(i), std::move(imports));
                    declare(static_cast<int>(i), file.decls, from_file_path(file.path));
                }
            }

            void declare(int file, const std::vector<ast::DeclPtr>& decls, const Path& scope)
            {
                for (const ast::DeclPtr& decl : decls)
                {
                    const SourceSpan span = decl->span;

                    std::visit(overload{
                        [&](const ast::FnDecl& d)        { declare_function(file, scope, d, span); },
                        [&](const ast::StructDecl& d)    { declare_struct(file, scope, d, span); },
                        [&](const ast::EnumDecl& d)      { declare_enum(file, scope, d, span); },
                        [&](const ast::NamespaceDecl& d) { declare(file, d.decls, path_child(scope, d.name)); },
                        [&](const ast::AliasDecl& d)     { declare_alias(file, scope, d, span); },
                        [&](const ast::InterfaceDecl& d) { declare_interface(file, scope, d, span); },
                        [&](const ast::CodeDecl& d)      { declare_code(file, scope, d, span); }
                    }, decl->kind);
                }
            }

            bool declare_name(int file, const Path& path, NameKind kind, size_t id, SourceSpan span)
            {
                if (_names.declare(path, {kind, static_cast<Id>(id)}))
                    return true;

                error(file, span, "'" + to_string(path) + "' is already declared");
                return false;
            }

            void declare_function(int file, const Path& scope, const ast::FnDecl& decl, SourceSpan span)
            {
                auto info = make_info<FunctionInfo>(file, scope, decl.name, decl.decl_span);
                info.decl = &decl;
                info.pub = decl.pub;

                if (!declare_name(file, info.path, NameKind::Function, _out.functions.size(), span))
                    return;

                _out.to_file_index[&decl] = file;
                _out.functions.push_back(std::move(info));
            }

            void declare_struct(int file, const Path& scope, const ast::StructDecl& decl, SourceSpan span)
            {
                auto info = make_info<StructInfo>(file, scope, decl.name, span);
                info.decl = &decl;
                info.type = _out.type_table.struct_of(static_cast<StructId>(_out.structs.size()));

                if (!declare_name(file, info.path, NameKind::Struct, _out.structs.size(), span))
                    return;

                _out.to_file_index[&decl] = file;
                _out.structs.push_back(std::move(info));
            }

            void declare_enum(int file, const Path& scope, const ast::EnumDecl& decl, SourceSpan span)
            {
                auto info = make_info<EnumInfo>(file, scope, decl.name, span);
                info.decl = &decl;
                info.type = _out.type_table.enum_of(static_cast<EnumId>(_out.enums.size()));

                if (!declare_name(file, info.path, NameKind::Enum, _out.enums.size(), span))
                    return;

                if (decl.variants.empty())
                    error(file, span, "enum '" + decl.name + "' needs at least one variant");

                for (const ast::EnumVariant& variant : decl.variants)
                {
                    if (std::ranges::find(info.variants, variant.name) != info.variants.end())
                        error(file, variant.span, "enum '" + decl.name + "' already has a variant '" + variant.name + "'");
                    else
                        info.variants.push_back(variant.name);
                }

                _out.to_file_index[&decl] = file;
                _out.enums.push_back(std::move(info));
            }

            void declare_alias(int file, const Path& scope, const ast::AliasDecl& decl, SourceSpan span)
            {
                const Path path = path_child(scope, decl.name);
                const size_t index = _types.add_alias(decl, path, {file, scope}, span);

                if (declare_name(file, path, NameKind::Alias, index, span))
                    _out.to_file_index[&decl] = file;
            }

            void declare_interface(int file, const Path& scope, const ast::InterfaceDecl& decl, SourceSpan span)
            {
                auto info = make_info<InterfaceInfo>(file, scope, decl.name, span);
                info.decl = &decl;
                info.type = _out.type_table.interface_of(static_cast<InterfaceId>(_out.interfaces.size()));

                if (!declare_name(file, info.path, NameKind::Interface, _out.interfaces.size(), span))
                    return;

                _out.to_file_index[&decl] = file;
                _out.interfaces.push_back(std::move(info));
            }

            void declare_code(int file, const Path& scope, const ast::CodeDecl& decl, SourceSpan span)
            {
                CodeInfo code;
                code.scope = scope;
                code.file_index = file;
                code.span = span;
                code.decl = &decl;

                for (const ast::FnDecl& fn : decl.functions)
                {
                    auto info = make_info<FunctionInfo>(file, scope, fn.name, fn.decl_span);
                    info.decl = &fn;
                    info.pub = fn.pub;
                    info.is_method = !fn.signature.params.empty() && fn.signature.params[0].name == "self";

                    code.functions.push_back(static_cast<FunctionId>(_out.functions.size()));
                    _out.to_file_index[&fn] = file;
                    _out.functions.push_back(std::move(info));
                }

                _out.codes.push_back(std::move(code));
            }


            void resolve_data_types()
            {
                _types.resolve_aliases();

                for (StructInfo& info : _out.structs)
                {
                    const Site site = site_of(info);

                    for (const ast::StructField& field : info.decl->fields)
                    {
                        if (has_field(info, field.name))
                        {
                            error(info.file_index, field.span, "duplicate field '" + field.name + "'");
                            continue;
                        }

                        TypeId type = _types.resolve(field.type, site);

                        if (type == BaseTypes::Void)
                        {
                            error(info.file_index, field.span, "a field cannot be void");
                            type = BaseTypes::Error;
                        }

                        info.fields.push_back({field.name, type, field.pub});
                    }
                }

                std::vector<Visit> states(_out.structs.size(), Visit::No);

                for (size_t i = 0; i < _out.structs.size(); i++)
                    check_struct_contains_itself(static_cast<StructId>(i), states);
            }

            void check_struct_contains_itself(StructId id, std::vector<Visit>& states)
            {
                Visit& state = states[static_cast<size_t>(id)];
                const StructInfo& info = struct_at(id);

                if (state == Visit::Done)
                    return;

                if (state == Visit::Visiting)
                {
                    error(info.file_index, info.span, "struct '" + to_string(info.path) + "' contains itself by value");
                    return;
                }

                state = Visit::Visiting;

                for (const FieldInfo& field : info.fields)
                    check_type_contains(field.type, states);

                states[static_cast<size_t>(id)] = Visit::Done;
            }

            void check_type_contains(TypeId type, std::vector<Visit>& states)
            {
                const TypeTable& types = _out.type_table;

                if (types.kind(type) == TypeKind::Struct)
                    check_struct_contains_itself(types.struct_id(type), states);
                else if (types.kind(type) == TypeKind::Tuple)
                    for (TypeId member : types.members(type))
                        check_type_contains(member, states);
            }


            FunctionSig make_signature(const ast::FunctionSignature& signature, bool is_method, const Site& site)
            {
                FunctionSig sig;

                sig.self_by_ref = is_method && signature.params[0].reffed;

                for (size_t i = is_method ? 1 : 0; i < signature.params.size(); i++)
                {
                    const ast::Param& param = signature.params[i];

                    TypeId type = _types.resolve(param.type, site);

                    if (type == BaseTypes::Void)
                    {
                        error(site.file, param.span, "a parameter cannot be void");
                        type = BaseTypes::Error;
                    }

                    sig.params.push_back({type, false});
                }

                sig.ret = signature.return_type ? _types.resolve(signature.return_type, site) : BaseTypes::Void;
                return sig;
            }

            void resolve_interfaces()
            {
                for (size_t i = 0; i < _out.interfaces.size(); i++)
                {
                    InterfaceInfo& info = _out.interfaces[i];
                    const Site site = site_of(info);

                    for (const ast::FnInterface& fn : info.decl->functions)
                    {
                        const bool explicit_self = !fn.signature.params.empty() && fn.signature.params[0].name == "self";

                        InterfaceFnInfo ifn;
                        ifn.owner = static_cast<InterfaceId>(i);
                        ifn.index = static_cast<int>(info.fns.size());
                        ifn.name = fn.name;
                        ifn.span = info.span;

                        for (InterfaceFnId other : info.fns)
                            if (_out.interface_fns[static_cast<size_t>(other)].name == fn.name)
                                error(site.file, info.span, "interface '" + to_string(info.path) + "' already has a function '" + fn.name + "'");

                        ifn.sig = make_signature(fn.signature, explicit_self, site);

                        info.fns.push_back(static_cast<InterfaceFnId>(_out.interface_fns.size()));
                        _out.interface_fns.push_back(std::move(ifn));
                    }
                }
            }

            void resolve_codes()
            {
                resolve_interfaces();

                for (CodeInfo& code : _out.codes)
                {
                    const Site site = site_of(code);
                    const TypeTable& types = _out.type_table;

                    code.target = _types.resolve(code.decl->target, site);

                    if (code.target == BaseTypes::Void)
                    {
                        error(site.file, code.decl->target->span, "cannot write code for 'void'");
                        code.target = BaseTypes::Error;
                    }
                    else if (code.target != BaseTypes::Error && types.kind(code.target) == TypeKind::Interface)
                    {
                        error(site.file, code.decl->target->span, "cannot write code for an interface, use 'code T as "
                            + name_of(code.target) + "' to implement it");
                        code.target = BaseTypes::Error;
                    }
                    else if (code.target != BaseTypes::Error && types.kind(code.target) == TypeKind::Ref)
                    {
                        error(site.file, code.decl->target->span, "cannot write code for a reference, write it for '"
                            + name_of(types.element(code.target)) + "' instead");
                        code.target = BaseTypes::Error;
                    }

                    if (code.decl->interface)
                    {
                        const TypeId iface = _types.resolve(code.decl->interface, site);

                        if (iface != BaseTypes::Error)
                        {
                            if (types.kind(iface) == TypeKind::Interface)
                                code.interface = types.interface_id(iface);
                            else
                                error(site.file, code.decl->interface->span, "'" + name_of(iface) + "' is not an interface");
                        }
                    }

                    for (FunctionId id : code.functions)
                    {
                        FunctionInfo& fn = function_at(id);
                        const ast::FnDecl& decl = *fn.decl;

                        fn.owner_type = code.target;
                        fn.path = Path{name_of(code.target), decl.name};

                        if (fn.is_method && decl.signature.params[0].type)
                        {
                            const TypeId self_type = _types.resolve(decl.signature.params[0].type, site);

                            if (self_type != BaseTypes::Error && code.target != BaseTypes::Error && self_type != code.target)
                                error(site.file, decl.signature.params[0].span,
                                    "'self' must be '" + name_of(code.target) + "', or have no type");
                        }

                        if (code.target == BaseTypes::Error)
                            continue;

                        if (!_out.methods.try_emplace({code.target, decl.name}, id).second)
                            error(site.file, fn.span, "'" + name_of(code.target) + "' already has a function '" + decl.name + "'");
                    }
                }
            }


            void resolve_signatures()
            {
                for (FunctionInfo& info : _out.functions)
                    info.sig = make_signature(info.decl->signature, info.is_method, site_of(info));
            }


            void check_impls()
            {
                for (CodeInfo& code : _out.codes)
                {
                    if (code.interface == EmptyId || code.target == BaseTypes::Error)
                        continue;

                    const int file = code.file_index;
                    const InterfaceInfo& iface = _out.interfaces[static_cast<size_t>(code.interface)];
                    const std::pair<TypeId, InterfaceId> key{code.target, code.interface};

                    if (_out.impls.contains(key))
                    {
                        error(file, code.span, "'" + name_of(code.target) + "' already implements '" + to_string(iface.path) + "'");
                        continue;
                    }

                    std::vector<FunctionId> table;
                    table.reserve(iface.fns.size());

                    for (InterfaceFnId ifn_id : iface.fns)
                    {
                        const InterfaceFnInfo& want = _out.interface_fns[static_cast<size_t>(ifn_id)];

                        const auto found = std::ranges::find_if(code.functions,
                            [&](FunctionId id) { return function_at(id).decl->name == want.name; });

                        if (found == code.functions.end())
                        {
                            error(file, code.span, "'" + name_of(code.target) + "' does not implement '" + want.name
                                + "' of '" + to_string(iface.path) + "'");

                            table.push_back(EmptyId);
                            continue;
                        }

                        const FunctionInfo& fn = function_at(*found);

                        if (!fn.is_method || !(fn.sig == want.sig))
                            error(file, fn.span, "'" + want.name + "' does not match the interface, expected "
                                + "self, " + to_string(_out, want.sig));

                        table.push_back(*found);
                    }

                    for (FunctionId id : code.functions)
                    {
                        const std::string& name = function_at(id).decl->name;

                        const bool in_interface = std::ranges::any_of(iface.fns, [&](InterfaceFnId f)
                        {
                            return _out.interface_fns[static_cast<size_t>(f)].name == name;
                        });

                        if (!in_interface)
                            error(file, function_at(id).span, "'" + name + "' is not part of '" + to_string(iface.path)
                                + "', put it in a plain 'code' block");
                    }

                    _out.impls.emplace(key, std::move(table));
                }
            }
        };
    }


    ResolveOutput resolve(const ResolverInput& input)
    {
        return resolving::Resolver(input).run();
    }
}