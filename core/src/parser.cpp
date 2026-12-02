#include <foo/parser.hpp>

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstdlib>
#include <format>
#include <initializer_list>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>


#include "internal/cursor.hpp"
#include "internal/lexer.hpp"


namespace foo
{
    namespace
    {
        using Op = ast::BinaryOp;

        struct BinaryOpInfo
        {
            std::string_view text;
            Op op;
            int left;
            int right;
        };

        constexpr int assign_bp  = 2;
        constexpr int as_bp      = 18;
        constexpr int unary_bp   = 19;
        constexpr int postfix_bp = 21;

        constexpr BinaryOpInfo binary_ops[] = {
            {"=",   Op::Assign,         assign_bp, 1},
            {"&=",  Op::Rebind,         assign_bp, 1},
            {"..",  Op::Range,          4, 5},
            {"..=", Op::RangeInclusive, 4, 5},
            {"||",  Op::Or,             6, 7},
            {"&&",  Op::And,            8, 9},
            {"==",  Op::Eq,             10, 11},
            {"!=",  Op::NotEq,          10, 11},
            {"===", Op::Identical,      10, 11},
            {"!==", Op::NotIdentical,   10, 11},
            {"<",   Op::Less,           12, 13},
            {"<=",  Op::LessEq,         12, 13},
            {">",   Op::Greater,        12, 13},
            {">=",  Op::GreaterEq,      12, 13},
            {"+",   Op::Add,            14, 15},
            {"-",   Op::Sub,            14, 15},
            {"*",   Op::Mul,            16, 17},
            {"/",   Op::Div,            16, 17},
            {"%",   Op::Mod,            16, 17},
        };

        const BinaryOpInfo* find_binary(std::string_view text)
        {
            for (const BinaryOpInfo& info : binary_ops)
                if (info.text == text)
                    return &info;

            return nullptr;
        }

        ast::PatternPtr to_place_pattern(ast::ExprPtr expr)
        {
            const SourceSpan span = expr->span;
            ast::PatternKind kind;

            if (ast::is_wildcard(*expr))
            {
                kind = ast::PatWild{};
            }
            else if (auto* tuple = std::get_if<ast::TupleLit>(&expr->kind))
            {
                ast::PatTuple result;

                for (auto& element : tuple->elements)
                    result.elements.push_back(to_place_pattern(std::move(element)));

                kind = std::move(result);
            }
            else
            {
                kind = ast::PatPlace{std::move(expr)};
            }

            return std::make_unique<ast::Pattern>(std::move(kind), span);
        }


        class Parser
        {
        public:
            Parser(Cursor cursor, std::vector<ParseError>& errors)
                : _cur(cursor), _errors(errors) {}

            bool at_end() const { return peek().kind == TokKind::End; }

            void error_here(std::string message)
            {
                const Tok tok = peek();

                if (tok.kind == TokKind::Comment)
                    message = "unterminated comment";

                error_at(tok.kind == TokKind::End ? SourceSpan{_cur.end() > 0 ? _cur.end() - 1 : 0, 1} : tok.span(),
                         std::move(message));
            }



            void parse_file(ParseOutput& out)
            {
                repeat([] { return false; }, [&]
                {
                    if (accept("import"))
                        parse_imports(out.imports);
                    else if (auto decl = parse_decl())
                        out.decls.push_back(std::move(decl));
                });
            }

            void parse_imports(std::vector<ast::ImportDecl>& out)
            {
                do
                {
                    const Tok tok = peek();

                    if (tok.kind != TokKind::String)
                    {
                        expected("import path string");
                        break;
                    }

                    out.push_back({parse_string(), tok.span()});
                }
                while (accept(","));

                accept(";");
            }


            ast::DeclPtr parse_decl()
            {
                const size_t start = begin();
                const bool pub = !accept("priv");

                if (!pub && !at("fn"))
                {
                    error_here("expected 'fn' after 'priv'");
                    return skip_to_declaration();
                }

                if (accept("fn"))        return node<ast::Decl>(parse_fn_decl(pub), start);
                if (accept("struct"))    return node<ast::Decl>(parse_struct_decl(), start);
                if (accept("enum"))      return node<ast::Decl>(parse_enum_decl(), start);
                if (accept("interface")) return node<ast::Decl>(parse_interface_decl(), start);
                if (accept("code"))      return node<ast::Decl>(parse_code_decl(), start);

                if (at_alias_decl())
                {
                    bump(); // 'type'
                    return node<ast::Decl>(parse_alias_decl(), start);
                }

                error_here("expected declaration");
                return skip_to_declaration();
            }

            ast::FnDecl parse_fn_decl(bool pub)
            {
                const size_t start = begin();

                std::string name = ident("function name");
                ast::FunctionSignature signature = parse_signature();
                const SourceSpan decl_span = since(start);

                return {std::move(name), std::move(signature), parse_block(), pub, decl_span};
            }

            ast::StructDecl parse_struct_decl()
            {
                ast::StructDecl decl;
                decl.name = ident("struct name");

                members([&]
                {
                    const bool pub = !accept("priv");
                    const Tok fn = peek();

                    if (accept("fn"))
                    {
                        error_at(fn.span(), "methods are declared in a 'code' block, not inside a struct");
                        parse_fn_decl(pub);
                        return;
                    }

                    const size_t start = begin();
                    std::string name = ident("a field");
                    expect(":");
                    ast::TypeExprPtr type = parse_type();
                    const SourceSpan span = since(start);
                    accept(";");

                    decl.fields.push_back({std::move(name), std::move(type), pub, span});
                });

                return decl;
            }

            ast::EnumDecl parse_enum_decl()
            {
                ast::EnumDecl decl;
                decl.name = ident("enum name");

                if (expect("{"))
                {
                    decl.variants = list("}", [&]
                    {
                        const SourceSpan span = peek().span();
                        return ast::EnumVariant{ident("variant name"), span};
                    });
                }

                return decl;
            }

            ast::InterfaceDecl parse_interface_decl()
            {
                ast::InterfaceDecl decl;
                decl.name = ident("interface name");

                members([&]
                {
                    std::string name = ident("function name in interface");
                    decl.functions.push_back({std::move(name), parse_signature()});
                    accept(";");
                });

                return decl;
            }

            ast::CodeDecl parse_code_decl()
            {
                ast::CodeDecl decl;
                decl.target = parse_type();

                if (accept("as"))
                    decl.interface = parse_type();

                members([&]
                {
                    const bool pub = !accept("priv");

                    if (expect("fn"))
                        decl.functions.push_back(parse_fn_decl(pub));
                });

                return decl;
            }

            ast::AliasDecl parse_alias_decl()
            {
                std::string name = ident("alias name");
                expect("=");
                ast::TypeExprPtr type = parse_type();
                accept(";");

                return {std::move(name), std::move(type)};
            }

            ast::FunctionSignature parse_signature()
            {
                ast::FunctionSignature signature;

                if (!expect("("))
                    return signature;

                signature.params = list(")", [&] { return parse_param(); });

                if (accept("->"))
                    signature.return_type = parse_type();

                return signature;
            }

            ast::Param parse_param()
            {
                ast::Param param;
                const size_t start = begin();

                param.reffed = accept("&");
                param.name = ident("parameter name");

                if (param.reffed && param.name != "self")
                    error_at(since(start), "only 'self' can be written as '&self', write the type as '&T' for other parameters");

                if (accept(":"))
                    param.type = parse_type();
                else if (param.name != "self")
                {
                    expected("':', a parameter needs a type");
                    param.type = error_type();
                }

                param.span = since(start);
                return param;
            }



            ast::TypeExprPtr parse_type()
            {
                const size_t start = begin();

                if (at("&") || at("&&"))
                {
                    const bool twice = at("&&");
                    bump();

                    ast::TypeExprPtr element = parse_type();

                    if (twice)
                        element = node<ast::TypeExpr>(ast::RefType{std::move(element)}, start);

                    return node<ast::TypeExpr>(ast::RefType{std::move(element)}, start);
                }

                if (accept("?"))
                {
                    ast::TypeExprPtr element = parse_type();
                    return node<ast::TypeExpr>(ast::OptionalType{std::move(element)}, start);
                }

                if (at("[") && peek(1).text == "]")
                {
                    bump();
                    bump();

                    ast::TypeExprPtr element = parse_type();
                    return node<ast::TypeExpr>(ast::ArrayType{std::move(element)}, start);
                }

                return parse_type_base();
            }

            ast::TypeExprPtr parse_type_base()
            {
                const size_t start = begin();

                if (accept("["))
                {
                    ast::TypeExprPtr first = parse_type();
                    ast::TypeExprPtr second;

                    if (accept(","))
                        second = parse_type();

                    expect("]");

                    if (second)
                        return node<ast::TypeExpr>(ast::MapType{std::move(first), std::move(second)}, start);

                    return node<ast::TypeExpr>(ast::SetType{std::move(first)}, start);
                }

                if (accept("("))
                {
                    std::vector<ast::TupleElem> items;
                    bool variant = false;

                    do
                    {
                        ast::TupleElem item;

                        if (at_ident() && peek(1).text == ":")
                        {
                            item.name = ident("name");
                            bump(); // ':'
                        }

                        item.type = parse_type();
                        items.push_back(std::move(item));

                        if (!at(",") && !at("|"))
                            break;

                        const bool pipe = at("|");

                        if (items.size() == 1)
                            variant = pipe;
                        else if (pipe != variant)
                            error_here("cannot mix ',' and '|', wrap one of them in parentheses");

                        bump();
                    }
                    while (true);

                    expect(")");

                    if (items.size() == 1)
                    {
                        if (!items[0].name.empty())
                            error_at(since(start), "a tuple or variant needs at least 2 types");

                        return std::move(items[0].type);
                    }

                    if (!variant)
                        return node<ast::TypeExpr>(ast::TupleType{std::move(items)}, start);

                    ast::VariantType alternatives;

                    for (ast::TupleElem& item : items)
                        alternatives.alternatives.push_back(std::move(item.type));

                    return node<ast::TypeExpr>(std::move(alternatives), start);
                }

                if (accept("fn"))
                {
                    ast::FnType fn;

                    if (expect("("))
                        fn.params = list(")", [&] { return parse_type(); });

                    if (accept("->"))
                        fn.ret = parse_type();

                    return node<ast::TypeExpr>(std::move(fn), start);
                }

                if (at_ident())
                    return node<ast::TypeExpr>(ast::NamedType{parse_path()}, start);

                expected("type expression");
                return error_type();
            }



            ast::PatternPtr parse_pattern()
            {
                const size_t start = begin();

                if (at_ident())
                {
                    std::string name = ident("variable name");

                    if (name == "_")
                        return node<ast::Pattern>(ast::PatWild{}, start);

                    return node<ast::Pattern>(ast::PatName{std::move(name)}, start);
                }

                if (accept("("))
                {
                    auto elements = list(")", [&] { return parse_pattern(); });

                    if (elements.size() < 2)
                        error_at(since(start), "a tuple pattern needs at least 2 elements");

                    return node<ast::Pattern>(ast::PatTuple{std::move(elements)}, start);
                }

                expected("a variable name, '_' or '('");
                return node<ast::Pattern>(ast::PatWild{}, start);
            }



            ast::StmtPtr parse_stmt()
            {
                const size_t start = begin();

                if (accept("var"))      return node<ast::Stmt>(parse_var(), start);
                if (accept("return"))   return node<ast::Stmt>(parse_return(), start);
                if (accept("if"))       return node<ast::Stmt>(parse_if(), start);
                if (accept("while"))    return node<ast::Stmt>(parse_while(), start);
                if (accept("for"))      return node<ast::Stmt>(parse_for(), start);
                if (accept("check"))    return node<ast::Stmt>(parse_check(), start);
                if (at("{"))            return node<ast::Stmt>(parse_block(), start);

                if (accept("continue")) { accept(";"); return node<ast::Stmt>(ast::Continue{}, start); }
                if (accept("break"))    { accept(";"); return node<ast::Stmt>(ast::Break{}, start); }

                ast::ExprPtr expr = parse_expr();
                accept(";");

                return node<ast::Stmt>(ast::ExprStmt{std::move(expr)}, start);
            }

            ast::Block parse_block()
            {
                ast::Block block;

                if (!expect("{"))
                    return block;

                repeat([&] { return at("}") || is_declaration_start(); },
                       [&] { block.statements.push_back(parse_stmt()); });

                expect("}");
                return block;
            }

            ast::VarDecl parse_var()
            {
                const SourceSpan first_token = peek().span();

                ast::VarDecl var;
                var.pattern = parse_pattern();

                if (accept(":"))
                    var.type = parse_type();

                if (accept("="))
                    var.init = parse_expr();

                if (!var.init)
                {
                    if (!std::holds_alternative<ast::PatName>(var.pattern->kind))
                        error_at(first_token, "a pattern declaration needs an initializer");
                    else if (!var.type)
                        error_at(first_token, "variable needs a type or an initializer");
                }

                accept(";");
                return var;
            }

            ast::Return parse_return()
            {
                ast::Return ret;

                if (!at_boundary() && !is_statement_start())
                {
                    ret.reffed = !at_ref_lambda() && accept("ref");
                    ret.value = parse_expr();
                }

                accept(";");
                return ret;
            }

            ast::If parse_if()
            {
                ast::If stmt;
                stmt.cond = parse_expr();
                stmt.then_branch = parse_stmt();

                if (at("else"))
                {
                    const size_t else_start = begin();
                    bump();

                    stmt.else_branch = accept("if")
                        ? node<ast::Stmt>(parse_if(), else_start)
                        : parse_stmt();
                }

                return stmt;
            }

            ast::While parse_while()
            {
                ast::ExprPtr cond = parse_expr();
                return {std::move(cond), parse_stmt()};
            }

            ast::ForIn parse_for()
            {
                const bool reffed = accept("ref");
                std::string name = ident("loop variable name");
                expect("in");
                ast::ExprPtr iterable = parse_expr();

                return {std::move(name), reffed, std::move(iterable), parse_stmt()};
            }

            ast::Check parse_check()
            {
                ast::Check check{};
                check.expr = parse_expr();
                expect("=>");
                check.reffed = accept("ref");
                check.variable_name = ident("variable name");
                check.good_branch = parse_stmt();

                if (accept("else"))
                    check.bad_branch = parse_stmt();

                return check;
            }


            ast::ExprPtr parse_expr(int min_bp = 0)
            {
                ast::ExprPtr left = parse_primary();

                while (true)
                {
                    const Tok tok = peek();

                    if (tok.text == "(" || tok.text == "[" || tok.text == ".")
                    {
                        if (tok.text != "." && tok.newline_before)
                            break;

                        if (postfix_bp < min_bp)
                            break;

                        left = parse_postfix(std::move(left));
                    }
                    else if (tok.text == "as")
                    {
                        if (as_bp < min_bp)
                            break;

                        left = parse_as(std::move(left));
                    }
                    else if (const BinaryOpInfo* binary = find_binary(tok.text))
                    {
                        if (binary->left < min_bp)
                            break;

                        left = parse_binary(std::move(left), *binary);
                    }
                    else
                    {
                        break;
                    }
                }

                return left;
            }

            ast::ExprPtr parse_primary()
            {
                const Tok tok = peek();
                const size_t start = tok.start;

                switch (tok.kind)
                {
                    case TokKind::Number: return parse_number();
                    case TokKind::Format: return parse_format_string();
                    case TokKind::String: return node<ast::Expr>(ast::StringLit{parse_string()}, start);
                    default: break;
                }

                if (tok.text == "#") return parse_struct_literal();
                if (tok.text == "@") return parse_static_call();
                if (tok.text == "(") return parse_paren();
                if (tok.text == "|" || tok.text == "||") return parse_lambda(false);

                if (at_ref_lambda())
                {
                    bump(); // 'ref'
                    return parse_lambda(true);
                }

                if (accept("true"))  return node<ast::Expr>(ast::BoolLit{true}, start);
                if (accept("false")) return node<ast::Expr>(ast::BoolLit{false}, start);
                if (accept("none"))  return node<ast::Expr>(ast::NoneLit{}, start);

                if (at_ident())
                    return node<ast::Expr>(ast::Name{parse_path()}, start);

                if (tok.text == "^")
                {
                    bump();
                    ast::ExprPtr operand = parse_expr(assign_bp + 1);
                    return node<ast::Expr>(ast::Unary{ast::UnaryOp::Copy, std::move(operand)}, start);
                }

                if (tok.text == "-" || tok.text == "!")
                {
                    bump();
                    ast::ExprPtr operand = parse_expr(unary_bp);
                    return node<ast::Expr>(
                        ast::Unary{tok.text == "-" ? ast::UnaryOp::Neg : ast::UnaryOp::Not, std::move(operand)}, start);
                }

                if (tok.text == "&")
                {
                    bump();
                    ast::ExprPtr operand = parse_expr(unary_bp);
                    return node<ast::Expr>(ast::Unary{ast::UnaryOp::Ref, std::move(operand)}, start);
                }

                if (accept("["))
                {
                    auto elements = list("]", [&] { return parse_expr(); });
                    return node<ast::Expr>(ast::ArrayLit{std::move(elements)}, start);
                }

                expected("expression");
                return error_expr(start);
            }

            ast::ExprPtr parse_number()
            {
                const Tok tok = peek();
                bump();

                const std::string text(tok.text);
                const bool is_float = text.find('.') != std::string::npos;

                if (is_float)
                {
                    errno = 0;
                    const double value = std::strtod(text.c_str(), nullptr);

                    if (errno != ERANGE)
                        return node<ast::Expr>(ast::FloatLit{value}, tok.start);
                }
                else
                {
                    std::int64_t value = 0;
                    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);

                    if (error == std::errc{})
                        return node<ast::Expr>(ast::IntLit{value}, tok.start);
                }

                error_at(tok.span(), std::format("invalid numeric literal '{}'", text));
                return error_expr(tok.start);
            }

            ast::ExprPtr parse_paren()
            {
                const size_t start = begin();
                bump();

                ast::ExprPtr first = parse_expr();

                if (!accept(","))
                {
                    expect(")");
                    first->span = since(start);
                    return first;
                }

                auto elements = list(")", [&] { return parse_expr(); });
                elements.insert(elements.begin(), std::move(first));

                if (elements.size() < 2)
                    error_at(since(start), "a tuple needs at least 2 elements");

                return node<ast::Expr>(ast::TupleLit{std::move(elements)}, start);
            }

            ast::ExprPtr parse_struct_literal()
            {
                const size_t start = begin();
                bump();

                ast::StructLit lit;
                lit.type = parse_type();

                if (expect("{"))
                {
                    lit.fields = list("}", [&]
                    {
                        const size_t field_start = begin();

                        std::string name = ident("field name in struct literal");
                        expect("=");
                        ast::ExprPtr value = parse_expr(assign_bp + 1);

                        return ast::FieldInit{std::move(name), std::move(value), since(field_start)};
                    });
                }

                return node<ast::Expr>(std::move(lit), start);
            }

            ast::ExprPtr parse_static_call()
            {
                const size_t start = begin();
                bump();

                ast::StaticCall call;
                call.target = parse_type();
                expect(".");
                call.method = ident("function name");

                if (expect("("))
                    call.args = list(")", [&] { return parse_expr(); });

                return node<ast::Expr>(std::move(call), start);
            }

            ast::ExprPtr parse_lambda(bool reffed)
            {
                const size_t start = begin();

                ast::Lambda lambda;
                lambda.reffed = reffed;

                if (!accept("||")) // `||` means no params
                {
                    expect("|");

                    lambda.params = list("|", [&]
                    {
                        ast::Param param;
                        param.span = peek().span();
                        param.name = ident("parameter name");

                        if (accept(":"))
                            param.type = parse_type();

                        return param;
                    });
                }

                if (accept("->"))
                    lambda.return_type = parse_type();

                if (lambda.return_type || at("{"))
                {
                    lambda.body = parse_block();
                }
                else
                {
                    ast::ExprPtr value = parse_expr();
                    const SourceSpan span = value->span;

                    lambda.body.statements.push_back(
                        std::make_unique<ast::Stmt>(ast::Return{std::move(value), false}, span));
                }

                return node<ast::Expr>(std::move(lambda), start);
            }

            ast::ExprPtr parse_postfix(ast::ExprPtr target)
            {
                const size_t start = target->span.start;

                if (accept("("))
                {
                    auto args = list(")", [&] { return parse_expr(); });
                    return node<ast::Expr>(ast::Call{std::move(target), std::move(args)}, start);
                }

                if (accept("["))
                {
                    ast::ExprPtr indexer = parse_expr();
                    expect("]");
                    return node<ast::Expr>(ast::Index{std::move(target), std::move(indexer)}, start);
                }

                bump(); // '.'
                std::string name = ident("member name after '.'");
                return node<ast::Expr>(ast::Member{std::move(target), std::move(name)}, start);
            }

            ast::ExprPtr parse_as(ast::ExprPtr lhs)
            {
                const size_t start = lhs->span.start;
                bump();

                ast::TypeExprPtr type = parse_type();
                return node<ast::Expr>(ast::As{std::move(lhs), std::move(type)}, start);
            }

            ast::ExprPtr parse_binary(ast::ExprPtr lhs, const BinaryOpInfo& binary)
            {
                const size_t start = lhs->span.start;
                bump();

                ast::ExprPtr rhs = parse_expr(binary.right);

                if (binary.op == Op::Assign && std::holds_alternative<ast::TupleLit>(lhs->kind))
                    return node<ast::Expr>(ast::PatternAssign{to_place_pattern(std::move(lhs)), std::move(rhs)}, start);

                return node<ast::Expr>(ast::Binary{binary.op, std::move(lhs), std::move(rhs)}, start);
            }



            std::string unescape(size_t from, size_t to)
            {
                static constexpr std::pair<char, char> simple[] = {
                    {'n', '\n'}, {'t', '\t'}, {'\\', '\\'}, {'"', '"'}, {'\'', '\''}, {'{', '{'}
                };

                const std::string_view text = _cur.text();
                std::string out;

                for (size_t i = from; i < to; i++)
                {
                    if (text[i] != '\\')
                    {
                        out += text[i];
                        continue;
                    }

                    const size_t backslash = i;

                    if (++i >= to)
                        break;

                    const char e = text[i];

                    if (const auto found = std::ranges::find(simple, e, &std::pair<char, char>::first); found != std::end(simple))
                    {
                        out += found->second;
                    }
                    else if (e == 'x')
                    {
                        const int hi = i + 1 < to ? hex_value(text[i + 1]) : -1;
                        const int lo = i + 2 < to ? hex_value(text[i + 2]) : -1;

                        if (hi < 0 || lo < 0)
                        {
                            error_at(SourceSpan::between(backslash, i + 1), "'\\x' must be followed by two hex digits");
                            continue;
                        }

                        out += static_cast<char>(hi * 16 + lo);
                        i += 2;
                    }
                    else
                    {
                        error_at(SourceSpan::between(backslash, i + 1), std::format("invalid escape: '{}'", e));
                    }
                }

                return out;
            }

            std::string parse_string()
            {
                const Tok tok = peek();
                bump();

                if (!tok.closed)
                    error_at(tok.span(), "unterminated string");

                return unescape(tok.start + 1, tok.closed ? tok.end - 1 : tok.end);
            }

            ast::ExprPtr parse_format_string()
            {
                const Tok tok = peek();
                bump();

                if (!tok.closed)
                    error_at(tok.span(), "unterminated format string");

                const std::string_view text = _cur.text();
                const size_t content_end = tok.closed ? tok.end - 1 : tok.end;

                ast::ExprPtr result;

                auto append = [&](ast::ExprPtr piece)
                {
                    if (!result)
                    {
                        result = std::move(piece);
                        return;
                    }

                    const SourceSpan joined = SourceSpan::combine(result->span, piece->span);
                    result = std::make_unique<ast::Expr>(
                        ast::Binary{Op::Add, std::move(result), std::move(piece)}, joined);
                };

                auto append_text = [&](size_t from, size_t to)
                {
                    if (to > from)
                        append(std::make_unique<ast::Expr>(
                            ast::StringLit{unescape(from, to)}, SourceSpan::between(from, to)));
                };

                size_t piece_start = tok.start + 1;
                size_t i = piece_start;

                while (i < content_end)
                {
                    if (text[i] == '\\')
                    {
                        i += 2;
                        continue;
                    }

                    if (text[i] != '{')
                    {
                        i++;
                        continue;
                    }

                    append_text(piece_start, i);

                    const Scan scan = scan_interpolation(text, i, content_end);
                    const size_t expr_end = scan.closed ? scan.end - 1 : scan.end;

                    if (!scan.closed)
                        error_at(SourceSpan::between(i, scan.end), "expected '}' to end the interpolation");

                    Parser inner(Cursor(text, i + 1, expr_end), _errors);
                    ast::ExprPtr expr = inner.parse_expr();

                    if (!inner.at_end())
                        inner.error_here("expected '}' to end the interpolation");

                    const SourceSpan span = expr->span;
                    auto method = std::make_unique<ast::Expr>(ast::Member{std::move(expr), "to_string"}, span);
                    append(std::make_unique<ast::Expr>(ast::Call{std::move(method), {}}, span));

                    i = piece_start = scan.end;
                }

                append_text(piece_start, std::min(std::max(i, piece_start), content_end));

                if (!result)
                    result = std::make_unique<ast::Expr>(ast::StringLit{}, tok.span());

                result->span = tok.span();
                return result;
            }

        private:

            Tok peek(size_t ahead = 0) const
            {
                Cursor look = _cur;
                Tok tok = lex(look);

                while (ahead-- > 0)
                {
                    look.seek(tok.end);
                    tok = lex(look);
                }

                return tok;
            }

            size_t begin() const { return peek().start; }

            SourceSpan since(size_t start) const { return SourceSpan::between(start, _cur.pos()); }

            bool at(std::string_view text) const { return peek().text == text; }

            bool at_ident(size_t ahead = 0) const { return is_ident(peek(ahead)); }

            bool at_any(std::initializer_list<std::string_view> texts) const
            {
                const std::string_view text = peek().text;
                return std::ranges::any_of(texts, [&](std::string_view t) { return t == text; });
            }

            bool at_boundary() const { return at_end() || at_any({")", "]", "}", ";", "=>"}); }

            bool at_ref_lambda() const { return at("ref") && (peek(1).text == "|" || peek(1).text == "||"); }

            bool at_alias_decl() const { return at("type") && at_ident(1) && peek(2).text == "="; }

            bool is_statement_start() const
            {
                return at_any({"var", "return", "if", "while", "for", "check", "continue", "break", "{"});
            }

            bool starts_outer_declaration() const
            {
                return at_any({"struct", "enum", "interface", "import", "code"}) || at_alias_decl();
            }

            bool is_declaration_start() const { return at("fn") || starts_outer_declaration(); }

            void bump() { _cur.seek(peek().end); }

            bool accept(std::string_view text)
            {
                if (!at(text))
                    return false;

                bump();
                return true;
            }


            template<class Node, class Kind>
            std::unique_ptr<Node> node(Kind&& kind, size_t start)
            {
                return std::make_unique<Node>(std::forward<Kind>(kind), since(start));
            }

            static ast::ExprPtr error_expr(size_t at)
            {
                return std::make_unique<ast::Expr>(ast::Name{{"<error>"}}, SourceSpan{at, 0});
            }

            ast::TypeExprPtr error_type() const
            {
                return std::make_unique<ast::TypeExpr>(ast::NamedType{{"<error>"}}, SourceSpan{_cur.pos(), 0});
            }

            Path parse_path()
            {
                Path parts{ident("identifier")};

                while (accept("::"))
                    parts.push_back(ident("identifier after '::'"));

                return parts;
            }

            std::string ident(std::string_view what)
            {
                const Tok tok = peek();

                if (!is_ident(tok))
                {
                    expected(what);
                    return "<error>";
                }

                bump();
                return std::string(tok.text);
            }


            template<class Done, class One>
            void repeat(Done done, One parse_one)
            {
                while (!at_end() && !done())
                {
                    const size_t before = _cur.pos();
                    parse_one();

                    if (_cur.pos() == before)
                        bump();
                }
            }

            template<class Parse>
            std::vector<std::invoke_result_t<Parse&>> list(std::string_view close, Parse parse_item)
            {
                std::vector<std::invoke_result_t<Parse&>> items;

                repeat([&] { return at(close) || at_boundary(); }, [&]
                {
                    items.push_back(parse_item());

                    if (!accept(",") && !at(close) && !at_boundary())
                        expected(std::format("',' or '{}'", close));
                });

                expect(close);
                return items;
            }

            template<class Parse>
            void members(Parse parse_member)
            {
                if (!expect("{"))
                    return;

                repeat([&] { return at("}") || starts_outer_declaration(); }, parse_member);
                expect("}");
            }

            ast::DeclPtr skip_to_declaration()
            {
                while (!at_end() && !is_declaration_start())
                    bump();

                return nullptr;
            }


            void error_at(SourceSpan span, std::string message)
            {
                if (_errors.empty() || _errors.back().source.start != span.start)
                    _errors.push_back({span, std::move(message)});
            }

            void expected(std::string_view what)
            {
                if (peek().kind == TokKind::Comment)
                    return error_here({});

                error_at(SourceSpan{_cur.pos(), 1}, std::format("expected {}", what));
            }

            bool expect(std::string_view text)
            {
                if (accept(text))
                    return true;

                expected(std::format("'{}'", text));
                return false;
            }


            Cursor _cur;
            std::vector<ParseError>& _errors;
        };

        template<class T, class F>
        IntermediateParseOutput<T> run_fragment(std::string_view source, F parse_fragment)
        {
            IntermediateParseOutput<T> out;
            Parser parser(Cursor(source), out.errors);
            out.value = parse_fragment(parser);
            return out;
        }
    }


    ParseOutput parse(std::string_view source)
    {
        ParseOutput out;
        Parser parser(Cursor(source), out.errors);
        parser.parse_file(out);
        return out;
    }

    IntermediateParseOutput<ast::TypeExprPtr> parse_type(std::string_view source)
    {
        return run_fragment<ast::TypeExprPtr>(source, [](Parser& p) { return p.parse_type(); });
    }

    IntermediateParseOutput<ast::ExprPtr> parse_expr(std::string_view source)
    {
        return run_fragment<ast::ExprPtr>(source, [](Parser& p) { return p.parse_expr(); });
    }

    IntermediateParseOutput<ast::StmtPtr> parse_statement(std::string_view source)
    {
        return run_fragment<ast::StmtPtr>(source, [](Parser& p) { return p.parse_stmt(); });
    }

    IntermediateParseOutput<ast::DeclPtr> parse_decl(std::string_view source)
    {
        return run_fragment<ast::DeclPtr>(source, [](Parser& p) { return p.parse_decl(); });
    }
}