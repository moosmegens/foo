#ifndef FOO_RESOLVER_HPP
#define FOO_RESOLVER_HPP

#include <cassert>
#include <deque>
#include <expected>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>
#include <array>

#include <foo/ast.hpp>

#include <foo/source_file.hpp>


namespace foo
{
    using Id = int;

    constexpr Id EmptyId    = -1;

    using TypeId            = Id;

    using StructId          = Id;
    using EnumId            = Id;
    using NativeTypeId      = Id;
    using InterfaceId       = Id;
    using InterfaceFnId     = Id;

    using FunctionId        = Id;
    using NativeFunctionId  = Id;

    using SlotId            = Id;

    constexpr TypeId EmptyType = -1;


    enum class TypeKind
    {
        Error, Void, Bool, Int, Float, String, Any, None,

        // only exists while resolving
        Infer,

        Range, Array, Map, Set, Optional, Struct, Native, Tuple, Variant, Enum, Function, Interface, Ref
    };

    constexpr std::array BaseKinds =
    {
        TypeKind::Error,
        TypeKind::Void,
        TypeKind::Bool,
        TypeKind::Int,
        TypeKind::Float,
        TypeKind::String,
        TypeKind::Any,
        TypeKind::None,
        TypeKind::Infer,
    };

    constexpr TypeId base_id(TypeKind k)
    {
        for (size_t i = 0; i < BaseKinds.size(); ++i)
            if (BaseKinds[i] == k)
                return static_cast<TypeId>(i);

        throw "not a base kind";
    }

    namespace BaseTypes
    {
        constexpr TypeId Error  = base_id(TypeKind::Error);
        constexpr TypeId Void   = base_id(TypeKind::Void);
        constexpr TypeId Bool   = base_id(TypeKind::Bool);
        constexpr TypeId Int    = base_id(TypeKind::Int);
        constexpr TypeId Float  = base_id(TypeKind::Float);
        constexpr TypeId String = base_id(TypeKind::String);
        constexpr TypeId Any    = base_id(TypeKind::Any);
        constexpr TypeId None   = base_id(TypeKind::None);
        constexpr TypeId Infer  = base_id(TypeKind::Infer);
    }


    class TypeTable
    {
    public:
        TypeTable();


        TypeId array_of(TypeId e)           { return intern(TypeKind::Array, e); }
        TypeId map_of(TypeId k, TypeId v)   { return intern(TypeKind::Map, k, v); }
        TypeId optional_of(TypeId e)        { return intern(TypeKind::Optional, e); }
        TypeId range_of(TypeId e)           { return intern(TypeKind::Range, e); }
        TypeId struct_of(StructId s)        { return intern(TypeKind::Struct, s); }
        TypeId enum_of(EnumId e)            { return intern(TypeKind::Enum, e); }
        TypeId native_of(NativeTypeId n)    { return intern(TypeKind::Native, n); }
        TypeId set_of(TypeId n)             { return intern(TypeKind::Set, n); }
        TypeId interface_of(InterfaceId i)  { return intern(TypeKind::Interface, i); }
        TypeId ref_of(TypeId e)             { return intern(TypeKind::Ref, e); }

        TypeId tuple_of(std::vector<TypeId> elements)
        {
            return intern(TypeKind::Tuple, EmptyId, EmptyId, std::move(elements));
        }

        TypeId function_of(std::vector<TypeId> params, TypeId ret)
        {
            return intern(TypeKind::Function, ret, EmptyId, std::move(params));
        }

        // flattens nested variants, sorts and removes duplicates, so (int | string) is (string | int).
        // one alternative left is just that alternative, an Error alternative makes the whole thing Error
        TypeId variant_of(std::vector<TypeId> alternatives);


        TypeKind kind(TypeId t) const           { return at(t).kind; }

        TypeId element(TypeId t) const          { return at(t).a; }
        TypeId key(TypeId t) const              { return at(t).a; }
        TypeId value(TypeId t) const            { return at(t).b; }
        StructId struct_id(TypeId t) const      { return at(t).a; }
        EnumId enum_id(TypeId t) const          { return at(t).a; }
        InterfaceId interface_id(TypeId t) const { return at(t).a; }

        NativeTypeId native_id(TypeId t) const  { return at(t).a; }
        TypeId function_return(TypeId t) const  { return at(t).a; }

        // tuple elements, variant alternatives, or function parameters
        const std::vector<TypeId>& members(TypeId t) const { return at(t).list; }

    private:
        struct Type
        {
            TypeKind kind;
            Id a = EmptyId;
            Id b = EmptyId;
            std::vector<TypeId> list;

            auto operator<=>(const Type&) const = default;
        };

        const Type& at(TypeId t) const
        {
            assert(static_cast<size_t>(t) < _types.size());
            return _types[static_cast<size_t>(t)];
        }

        TypeId intern(TypeKind kind, Id a = EmptyId, Id b = EmptyId, std::vector<TypeId> list = {});

        // indexed by TypeID.
        // a deque so references from members() stay valid when intern() adds a type
        std::deque<Type> _types;

        std::map<Type, TypeId> _ids;
    };


    struct ParamSig
    {
        TypeId type = EmptyType;
        bool by_ref = false;

        bool operator==(const ParamSig&) const = default;
    };

    struct FunctionSig
    {
        // when method:
        //  params is without self.
        std::vector<ParamSig> params;

        // for last param
        bool variadic = false;

        // for methods
        bool self_by_ref = false;

        TypeId ret = BaseTypes::Void;

        bool operator==(const FunctionSig&) const = default;
    };


    using NativeResolver = std::function<std::optional<FunctionSig>(TypeTable&, TypeId receiver)>;
    using NativeRefine = std::function<std::expected<TypeId, std::string>(TypeTable&, TypeId, const std::vector<TypeId>&)>;


    class NativeRegistry
    {
    public:
        struct Match
        {
            NativeFunctionId id;
            FunctionSig sig;
            NativeRefine refine = nullptr;
        };

        TypeId type(TypeTable& types, std::string_view full_name);

        TypeId find_type(TypeTable& types, std::string_view full_name) const;

        const std::vector<std::string>& type_names() const { return _type_names; }


        NativeFunctionId add_function(std::string name, FunctionSig sig, NativeRefine refine = nullptr);

        NativeFunctionId add_static_function(std::string name, TypeId target, FunctionSig sig);

        NativeFunctionId add_static_function(std::string name, NativeResolver resolve);

        NativeFunctionId add_method(std::string name, TypeId target, FunctionSig sig);

        NativeFunctionId add_method(std::string name, NativeResolver resolve, NativeRefine refine = nullptr);


        std::optional<Match> find_function(TypeTable& types, std::string_view name) const
        {
            return find(Kind::Function, types, EmptyType, name);
        }

        std::optional<Match> find_method(TypeTable& types, TypeId receiver, std::string_view name) const
        {
            return find(Kind::Method, types, receiver, name);
        }

        std::optional<Match> find_static_function(TypeTable& types, TypeId target, std::string_view name) const
        {
            return find(Kind::Static, types, target, name);
        }

    private:
        enum class Kind { Function, Static, Method };
        struct Entry
        {
            std::string name;
            Kind kind;
            NativeResolver resolve;
            NativeRefine refine;
        };

        NativeFunctionId add(std::string name, Kind kind, NativeResolver resolve, NativeRefine refine = nullptr);

        std::optional<Match> find(
            Kind kind, TypeTable& types, TypeId receiver, std::string_view name) const;

        std::vector<std::string> _type_names;
        std::unordered_map<std::string, NativeTypeId> _type_ids;
        std::vector<Entry> _entries;
    };


    struct ResolverFile
    {
        std::string path;
        int source_id = -1;

        std::vector<ast::DeclPtr> decls;
        std::vector<ast::ImportDecl> imports;
    };

    struct ResolverInput
    {
        std::vector<SourceFile> sources;
        std::vector<ResolverFile> files;

        TypeTable types{};
        NativeRegistry natives;
    };





    struct DeclInfo
    {
        // name with path:
        //  io::filesystem::dir
        Path path;

        Path scope;

        bool pub = true;

        int file_index = -1;
        SourceSpan span = {};
    };

    struct FieldInfo
    {
        std::string name;
        TypeId type = EmptyType;
        bool pub = true;
    };

    struct StructInfo : DeclInfo
    {
        const ast::StructDecl* decl = nullptr;

        TypeId type = EmptyType;

        std::vector<FieldInfo> fields;
        // std::unordered_map<std::string, FunctionId> methods;
    };

    struct EnumInfo : DeclInfo
    {
        const ast::EnumDecl* decl = nullptr;

        TypeId type = EmptyType;

        // the index is the runtime value of a variant
        std::vector<std::string> variants;
    };

    struct FunctionInfo : DeclInfo
    {
        const ast::FnDecl* decl = nullptr;

        TypeId owner_type = EmptyType; // for methods
        bool is_method = false;

        FunctionSig sig;

        int slot_count = 0;

        // by slot: the local lives in a cell because a lambda captures it
        std::vector<bool> boxed;
    };

    struct InterfaceFnInfo
    {
        InterfaceId owner = EmptyId;
        int index = 0;              // position inside the interface, also the position in a vtable
        std::string name;
        FunctionSig sig;            // without self, like every method
        SourceSpan span = {};
    };

    struct InterfaceInfo : DeclInfo
    {
        const ast::InterfaceDecl* decl = nullptr;

        TypeId type = EmptyType;

        std::vector<InterfaceFnId> fns;
    };

    struct CodeInfo : DeclInfo
    {
        const ast::CodeDecl* decl = nullptr;

        TypeId target = EmptyType;
        InterfaceId interface = EmptyId;

        std::vector<FunctionId> functions;
    };

    enum class RefKind
    {
        None,
        Local,          // index = slot
        Field,          // index = field index
        Function,       // index = FunctionId (function or static)
        Method,         // index = FunctionId
        Native,         // index = NativeId
        NativeMethod,   // index = NativeId
        StructLit,      // StructLit: index = StructId
        EnumVariant,    // Color::red: index = variant index
        Capture,        // index = position in the captured values of the running closure
        Closure,         // a call through a function value (only on Call expressions)
        InterfaceMethod
    };

    struct ExprInfo
    {
        TypeId type = EmptyType;
        RefKind ref = RefKind::None;

        Id index = -1;
    };

    struct LocalInfo
    {
        TypeId type = EmptyType;

        SlotId slot = -1;

        // a `reffed` local that can be used, but not assignable.
        bool borrowed = false;
    };

    struct LambdaCapture
    {
        RefKind from = RefKind::None;
        Id index = -1;
    };

    struct LambdaInfo
    {
        FunctionSig sig;

        int slot_count = 0;
        int file_index = -1;

        // like FunctionInfo::boxed, for the locals of the lambda itself
        std::vector<bool> boxed;

        std::vector<LambdaCapture> captures;
    };


    struct ResolveError
    {
        std::string message;
        int file_index;
        SourceSpan span;
    };

    struct ResolveWarning
    {
        std::string message;
        int file_index;
        SourceSpan span;
    };

    struct ResolveOutput
    {
        std::vector<ResolveError> errors;
        std::vector<ResolveWarning> warnings;

        NativeRegistry natives;

        TypeTable type_table;
        std::vector<StructInfo> structs;
        std::vector<EnumInfo> enums;
        std::vector<FunctionInfo> functions;

        std::vector<InterfaceInfo> interfaces;
        std::vector<InterfaceFnInfo> interface_fns;
        std::vector<CodeInfo> codes;

        std::map<std::pair<TypeId, std::string>, FunctionId> methods;

        std::map<std::pair<TypeId, InterfaceId>, std::vector<FunctionId>> impls;

        std::unordered_map<const ast::StructLit*, std::vector<int>> struct_lit_fields;

        // Call and StaticCall
        std::unordered_map<const void*, FunctionSig> native_sigs;

        std::unordered_map<const ast::Expr*, ExprInfo> exprs;
        std::unordered_map<const ast::PatName*, LocalInfo> pattern_vars;
        std::unordered_map<const ast::ForIn*, LocalInfo> for_vars;
        std::unordered_map<const ast::Check*, LocalInfo> check_vars;

        std::unordered_map<const ast::Lambda*, LambdaInfo> lambdas;

        std::unordered_map<const void*, int> to_file_index;
    };

    ResolveOutput resolve(const ResolverInput& input);


    std::string type_name(TypeId type, const ResolveOutput& output);

    std::string to_string(const ResolveOutput& o, const FunctionSig& sig);
    std::string to_string(const ResolveOutput& o, const StructInfo& _struct, bool nerd = false);
    std::string to_string(const ResolveOutput& o, const FunctionInfo& _function, bool nerd = false);
}

#endif //FOO_RESOLVER_HPP