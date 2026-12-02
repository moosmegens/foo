#ifndef FOO_AST_HPP
#define FOO_AST_HPP


#include <cstdint>
#include <memory>
#include <memory_resource>
#include <string>
#include <variant>
#include <vector>

#include <foo/source.hpp>

#include <foo/path.hpp>

#include <foo/util/ptr_eq.hpp>



namespace foo::ast
{
    inline std::pmr::unsynchronized_pool_resource ast_pool {
        std::pmr::pool_options{ .max_blocks_per_chunk = 1 << 14, .largest_required_pool_block = 256 }
    };

    struct Stmt;
    struct Expr;
    struct TypeExpr;
    struct Decl;

    struct Pattern;



    using TypeExprPtr = std::unique_ptr<TypeExpr>;
    using StmtPtr = std::unique_ptr<Stmt>;
    using ExprPtr = std::unique_ptr<Expr>;
    using DeclPtr = std::unique_ptr<Decl>;

    using PatternPtr = std::unique_ptr<Pattern>;


    // type expressions

    struct NamedType
    {
        Path path;

        bool operator==(const NamedType&) const = default;
    };
    struct ArrayType
    {
        TypeExprPtr element_type;

        bool operator==(const ArrayType& other) const
        {
            return ptr_equal(element_type, other.element_type);
        }
    };
    struct MapType
    {
        TypeExprPtr key_type; TypeExprPtr value_type;

        bool operator==(const MapType& other) const
        {
            return ptr_equal(key_type, other.key_type) && foo::ptr_equal(value_type, other.value_type);
        }
    };
    struct SetType
    {
        TypeExprPtr element_type;

        bool operator==(const SetType& other) const
        {
            return ptr_equal(element_type, other.element_type);
        }
    };
    struct OptionalType
    {
        TypeExprPtr element_type;

        bool operator==(const OptionalType& other) const
        {
            return ptr_equal(element_type, other.element_type);
        }
    };
    struct TupleElem
    {
        std::string name; // documentation only, it is not part of the type

        TypeExprPtr type;

        bool operator==(const TupleElem& other) const
        {
            return ptr_equal(type, other.type);
        }
    };
    struct TupleType
    {
        std::vector<TupleElem> elements;

        bool operator==(const TupleType&) const = default;
    };
    struct VariantType
    {
        std::vector<TypeExprPtr> alternatives;

        bool operator==(const VariantType& other) const
        {
            return ptr_range_equal(alternatives, other.alternatives);
        }
    };

    struct FnType
    {
        std::vector<TypeExprPtr> params;
        TypeExprPtr ret;

        bool operator==(const FnType& other) const
        {
            return ptr_range_equal(params, other.params)
                && ptr_equal(ret, other.ret);
        }
    };

    struct RefType
    {
        TypeExprPtr element_type;

        bool operator==(const RefType& other) const
        {
            return ptr_equal(element_type, other.element_type);
        }
    };

    using TypeExprKind = std::variant<NamedType, ArrayType, MapType, SetType, OptionalType, TupleType, VariantType, FnType, RefType>;

    struct TypeExpr
    {
        TypeExprKind type;
        SourceSpan span = {};

        bool operator==(const TypeExpr& other) const
        {
            return type == other.type;
        }

        static void* operator new(std::size_t n) { return ast_pool.allocate(n); }
        static void operator delete(void* p, std::size_t n) noexcept { ast_pool.deallocate(p, n); }
    };


    // ops

    enum class UnaryOp
    {
        Neg, Not, Copy, Ref
    };

    enum class BinaryOp
    {
        Add, Sub, Mul, Div, Mod,
        Eq, NotEq, Less, LessEq, Greater, GreaterEq, Identical, NotIdentical,
        And, Or,
        Range, RangeInclusive,
        Assign, Rebind
    };



    struct Param
    {
        std::string name;
        TypeExprPtr type;
        bool reffed = false;
        SourceSpan span = {};

        bool operator==(const Param& other) const
        {
            return name == other.name
                && ptr_equal(type, other.type)
                && reffed == other.reffed;
        }
    };

    struct Block
    {
        std::vector<StmtPtr> statements;

        bool operator==(const Block& other) const
        {
            return ptr_range_equal(statements, other.statements);
        }
    };


    // expressions

    struct IntLit
    {
        int64_t value;
        bool operator==(const IntLit&) const = default;
    };
    struct FloatLit
    {
        double value;
        bool operator==(const FloatLit&) const = default;
    };
    struct StringLit
    {
        std::string value;
        bool operator==(const StringLit&) const = default;
    };
    struct BoolLit
    {
        bool value;
        bool operator==(const BoolLit&) const = default;
    };
    struct ArrayLit
    {
        std::vector<ExprPtr> elements;

        bool operator==(const ArrayLit& other) const
        {
            return ptr_range_equal(elements, other.elements);
        }
    };
    struct TupleLit
    {
        std::vector<ExprPtr> elements;

        bool operator==(const TupleLit& other) const
        {
            return ptr_range_equal(elements, other.elements);
        }
    };
    struct NoneLit
    {
        bool operator==(const NoneLit&) const { return true; };
    };

    struct FieldInit
    {
        std::string name;
        ExprPtr value;
        SourceSpan span = {};

        bool operator==(const FieldInit& other) const
        {
            return name == other.name && ptr_equal(value, other.value);
        }
    };
    struct StructLit
    {
        TypeExprPtr type;
        std::vector<FieldInit> fields;

        bool operator==(const StructLit& other) const
        {
            return ptr_equal(type, other.type) && fields == other.fields;
        }
    };

    struct Name
    {
        Path path;
        bool operator==(const Name&) const = default;
    };
    struct Unary
    {
        UnaryOp op; ExprPtr operant;

        bool operator==(const Unary& other) const
        {
            return op == other.op
                && ptr_equal(operant, other.operant);
        }
    };
    struct Binary
    {
        BinaryOp op; ExprPtr lhs; ExprPtr rhs;

        bool operator==(const Binary& other) const
        {
            return op == other.op
                && ptr_equal(lhs, other.lhs)
                && ptr_equal(rhs, other.rhs);
        }
    };
    struct Call
    {
        ExprPtr callee; std::vector<ExprPtr> args;

        bool operator==(const Call& other) const
        {
            return ptr_equal(callee, other.callee)
                && ptr_range_equal(args, other.args);
        }
    };
    struct Index
    {
        ExprPtr target; ExprPtr indexer;

        bool operator==(const Index& other) const
        {
            return ptr_equal(target, other.target)
                && ptr_equal(indexer, other.indexer);
        }
    };
    struct Member
    {
        ExprPtr target; std::string name;

        bool operator==(const Member& other) const
        {
            return ptr_equal(target, other.target)
                && name == other.name;
        }
    };

    struct StaticCall
    {
        TypeExprPtr target;
        std::string method;
        std::vector<ExprPtr> args;

        bool operator==(const StaticCall& other) const
        {
            return ptr_equal(target, other.target)
                && method == other.method
                && ptr_range_equal(args, other.args);
        }
    };

    struct As
    {
        ExprPtr expr;
        TypeExprPtr type;

        bool operator==(const As& other) const
        {
            return ptr_equal(expr, other.expr)
                && ptr_equal(type, other.type);
        }
    };

    struct PatternAssign
    {
        PatternPtr pattern;
        ExprPtr value;

        bool operator==(const PatternAssign& other) const
        {
            return ptr_equal(pattern, other.pattern)
                && ptr_equal(value, other.value);
        }
    };

    struct Lambda
    {
        std::vector<Param> params;
        TypeExprPtr return_type;
        Block body;

        bool reffed = false;

        bool operator==(const Lambda& other) const
        {
            return params == other.params
                && ptr_equal(return_type, other.return_type)
                && body == other.body
                && reffed == other.reffed;;
        }
    };

    using ExprKind = std::variant<
        IntLit, FloatLit, StringLit, BoolLit, ArrayLit, NoneLit,
        TupleLit,
        StructLit,
        Name,
        Unary, Binary,
        Index, Call, Member,
        StaticCall,
        As, PatternAssign,
        Lambda>;

    struct Expr
    {
        ExprKind kind;
        SourceSpan span = {};

        bool operator==(const Expr& other) const
        {
            return kind == other.kind;
        }

        static void* operator new(std::size_t n) { return ast_pool.allocate(n); }
        static void operator delete(void* p, std::size_t n) noexcept { ast_pool.deallocate(p, n); }
    };

    inline bool is_wildcard(const Expr& e)
    {
        const auto* name = std::get_if<Name>(&e.kind);
        return name && name->path.size() == 1 && name->path[0] == "_";
    }


    // patterns


    struct PatWild
    {
        bool operator==(const PatWild&) const { return true; }
    };
    struct PatName
    {
        std::string name;
        bool operator==(const PatName&) const = default;
    };
    struct PatPlace
    {
        ExprPtr place;

        bool operator==(const PatPlace& other) const
        {
            return ptr_equal(place, other.place);
        }
    };
    struct PatTuple
    {
        std::vector<PatternPtr> elements;

        bool operator==(const PatTuple& other) const
        {
            return ptr_range_equal(elements, other.elements);
        }
    };

    using PatternKind = std::variant<PatWild, PatName, PatPlace, PatTuple>;

    struct Pattern
    {
        PatternKind kind;
        SourceSpan span = {};

        bool operator==(const Pattern& other) const
        {
            return kind == other.kind;
        }

        static void* operator new(std::size_t n) { return ast_pool.allocate(n); }
        static void operator delete(void* p, std::size_t n) noexcept { ast_pool.deallocate(p, n); }
    };


    // statements

    struct VarDecl
    {
        PatternPtr pattern;
        TypeExprPtr type;
        ExprPtr init{}; // can be null

        bool operator==(const VarDecl& other) const
        {
            return ptr_equal(pattern, other.pattern)
                && ptr_equal(type, other.type)
                && ptr_equal(init, other.init);
        }
    };

    struct ExprStmt
    {
        ExprPtr expr;

        bool operator==(const ExprStmt& other) const
        {
            return ptr_equal(expr, other.expr);
        }
    };
    struct Return
    {
        ExprPtr value{}; /* can be null */
        bool reffed = false;

        bool operator==(const Return& other) const
        {
            return ptr_equal(value, other.value)
                && this->reffed == other.reffed;
        }
    };

    struct If
    {
        ExprPtr cond;
        StmtPtr then_branch;
        StmtPtr else_branch{}; // nullptr if no else


        bool operator==(const If& other) const
        {
            return ptr_equal(cond, other.cond)
                && ptr_equal(then_branch, other.then_branch)
                && ptr_equal(else_branch, other.else_branch);
        }
    };

    struct While
    {
        ExprPtr cond;
        StmtPtr body;

        bool operator==(const While& other) const
        {
            return ptr_equal(cond, other.cond)
                && ptr_equal(body, other.body);
        }
    };

    struct ForIn
    {
        std::string variable_name;
        bool reffed;
        ExprPtr iterable;
        StmtPtr body;

        bool operator==(const ForIn& other) const
        {
            return variable_name == other.variable_name
                && reffed == other.reffed
                && ptr_equal(iterable, other.iterable)
                && ptr_equal(body, other.body);
        }
    };

    struct Check
    {
        ExprPtr expr;
        std::string variable_name;
        bool reffed;
        StmtPtr good_branch;
        StmtPtr bad_branch{}; // can be null ofc


        bool operator==(const Check& other) const
        {
            return ptr_equal(expr, other.expr)
                && variable_name == other.variable_name
                && reffed == other.reffed
                && ptr_equal(good_branch, other.good_branch)
                && ptr_equal(bad_branch, other.bad_branch);
        }
    };

    struct Break
    {
        bool operator==(const Break& other) const { return true; }
    };

    struct Continue
    {
        bool operator==(const Continue& other) const { return true; }
    };


    using StmtKind = std::variant<
            Block, VarDecl, Return, If, While, ForIn,
            Break, Continue,
            ExprStmt, Check>;

    struct Stmt
    {
        StmtKind kind;
        SourceSpan span = {};

        bool operator==(const Stmt& other) const
        {
            return kind == other.kind;
        }

        static void* operator new(std::size_t n) { return ast_pool.allocate(n); }
        static void operator delete(void* p, std::size_t n) noexcept { ast_pool.deallocate(p, n); }
    };


    // declarations

    struct FunctionSignature
    {
        std::vector<Param> params;
        TypeExprPtr return_type;

        bool operator==(const FunctionSignature& other) const
        {
            return params == other.params
                && ptr_equal(return_type, other.return_type);
        }
    };

    struct FnInterface
    {
        std::string name;
        FunctionSignature signature;

        bool operator==(const FnInterface& other) const
        {
            return name == other.name
                && signature == other.signature;
        }
    };

    struct FnDecl
    {
        std::string name;
        FunctionSignature signature;
        Block body;

        bool pub = true;
        SourceSpan decl_span = {};

        bool operator==(const FnDecl& other) const
        {
            return name == other.name
                && signature == other.signature
                && body == other.body
                && pub == other.pub;
        }
    };

    struct StructField
    {
        std::string name;
        TypeExprPtr type;
        bool pub = true;
        SourceSpan span = {};

        bool operator==(const StructField& other) const
        {
            return name == other.name
                && foo::ptr_equal(type, other.type);
        }
    };

    struct StructDecl
    {
        std::string name;
        std::vector<StructField> fields;

        bool operator==(const StructDecl&) const = default;
    };

    struct NamespaceDecl
    {
        std::string name;
        std::vector<DeclPtr> decls;

        bool operator==(const NamespaceDecl& other) const
        {
            return name == other.name
                && foo::ptr_range_equal(decls, other.decls);
        }
    };

    struct EnumVariant
    {
        std::string name;
        SourceSpan span = {};

        bool operator==(const EnumVariant& other) const
        {
            return name == other.name;
        }
    };

    struct EnumDecl
    {
        std::string name;
        std::vector<EnumVariant> variants;

        bool operator==(const EnumDecl&) const = default;
    };

    struct AliasDecl
    {
        std::string name;
        TypeExprPtr type;

        bool operator==(const AliasDecl& other) const
        {
            return name == other.name
                && ptr_equal(type, other.type);
        }
    };

    struct InterfaceDecl
    {
        std::string name;
        std::vector<FnInterface> functions;

        bool operator==(const InterfaceDecl& other) const
        {
            return name == other.name
                && functions == other.functions;
        }
    };

    struct ImportDecl
    {
        std::string name;
        SourceSpan span = {};

        bool operator==(const ImportDecl& other) const
        {
            return name == other.name;
        }
    };

    struct CodeDecl
    {
        TypeExprPtr target;
        TypeExprPtr interface;
        std::vector<FnDecl> functions;

        bool operator==(const CodeDecl& other) const
        {
            return ptr_equal(target, other.target)
                && ptr_equal(interface, other.interface)
                && functions == other.functions;
        }
    };

    using DeclKind = std::variant<FnDecl, StructDecl, EnumDecl, NamespaceDecl, AliasDecl, InterfaceDecl, CodeDecl>;

    struct Decl
    {
        DeclKind kind;
        SourceSpan span = {};

        bool operator==(const Decl& other) const
        {
            return kind == other.kind;
        }

        static void* operator new(std::size_t n) { return ast_pool.allocate(n); }
        static void operator delete(void* p, std::size_t n) noexcept { ast_pool.deallocate(p, n); }
    };
}



#endif //FOO_AST_HPP