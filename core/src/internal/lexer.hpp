#ifndef FOO_LEXER_HPP
#define FOO_LEXER_HPP


#include <algorithm>
#include <string_view>

#include <foo/source.hpp>

#include <internal/cursor.hpp>


namespace foo
{
    enum class TokKind
    {
        End,
        Word,
        Number,
        String,
        Format,
        Punct,
        Other,
        Comment
    };

    struct Tok
    {
        TokKind kind = TokKind::End;
        size_t start = 0;
        size_t end = 0;
        std::string_view text;

        bool newline_before = false;
        bool closed = true;

        SourceSpan span() const { return SourceSpan::between(start, end); }
    };

    inline bool is_digit(char c) { return c >= '0' && c <= '9'; }

    inline bool is_ident_start(char c)
    {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
    }

    inline bool is_ident_part(char c) { return is_ident_start(c) || is_digit(c); }

    inline int hex_value(char c)
    {
        if (c >= '0' && c <= '9')
            return c - '0';

        if (c >= 'a' && c <= 'f')
            return c - 'a' + 10;

        if (c >= 'A' && c <= 'F')
            return c - 'A' + 10;

        return -1;
    }

    inline bool is_reserved(std::string_view word)
    {
        static constexpr std::string_view words[] = {
            "var", "fn", "struct", "enum", "interface", "ref",
            "if", "else", "while", "for", "in", "return",
            "true", "false", "import", "check", "as", "none",
            "priv", "break", "continue", "code"
        };

        return std::ranges::find(words, word) != std::end(words);
    }

    inline bool is_ident(const Tok& tok)
    {
        return tok.kind == TokKind::Word && !is_reserved(tok.text);
    }

    
    struct Scan
    {
        size_t end;
        bool closed;
    };

    inline Scan scan_interpolation(std::string_view text, size_t i, size_t limit);
    
    inline Scan scan_string(std::string_view text, size_t i, size_t limit)
    {
        const char quote = text[i++];

        while (i < limit && text[i] != '\n')
        {
            const char c = text[i];

            if (c == quote)
                return {i + 1, true};

            if (c == '\\')
                i += 2;
            else if (quote == '\'' && c == '{')
                i = scan_interpolation(text, i, limit).end;
            else
                i++;
        }

        return {std::min(i, limit), false};
    }
    
    inline Scan scan_interpolation(std::string_view text, size_t i, size_t limit)
    {
        int depth = 0;

        while (i < limit && text[i] != '\n')
        {
            const char c = text[i];

            if (c == '"' || c == '\'')
            {
                i = scan_string(text, i, limit).end;
                continue;
            }

            i++;

            if (c == '{')
                depth++;
            else if (c == '}' && --depth == 0)
                return {i, true};
        }

        return {std::min(i, limit), false};
    }

    
    inline Tok lex(const Cursor& cursor)
    {
        static constexpr std::string_view puncts[] = {
            "===", "!==", "..=",
            "..", "::", "->", "=>", "==", "!=", "<=", ">=", "&&", "||", "&=", "<<", ">>", "+=", "-=",
            "+", "-", "*", "/", "%", "=", "<", ">", "!", "|", "&", "?", ".", ",", ";", ":",
            "(", ")", "[", "]", "{", "}", "^", "#", "@", "~", "`"
        };

        const std::string_view text = cursor.text();
        const size_t limit = cursor.end();

        Tok tok;
        size_t i = cursor.pos();

        while (i < limit)
        {
            const char c = text[i];

            if (c == '\n')
            {
                tok.newline_before = true;
                i++;
            }
            else if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v')
            {
                i++;
            }
            else if (c == '/' && i + 1 < limit && text[i + 1] == '/')
            {
                while (i < limit && text[i] != '\n')
                    i++;
            }
            else if (c == '/' && i + 1 < limit && text[i + 1] == '*')
            {
                const size_t close = text.find("*/", i + 2);

                if (close == std::string_view::npos || close + 2 > limit)
                {
                    tok.kind = TokKind::Comment;
                    tok.start = i;
                    tok.end = limit;
                    tok.text = text.substr(i, 2);
                    tok.closed = false;
                    return tok;
                }

                if (text.substr(i, close - i).find('\n') != std::string_view::npos)
                    tok.newline_before = true;

                i = close + 2;
            }
            else
            {
                break;
            }
        }

        tok.start = i;
        tok.end = i;

        if (i >= limit)
            return tok;

        const char c = text[i];

        if (c == '"' || c == '\'')
        {
            const Scan scan = scan_string(text, i, limit);
            tok.kind = c == '"' ? TokKind::String : TokKind::Format;
            tok.end = scan.end;
            tok.closed = scan.closed;
        }
        else if (is_ident_start(c))
        {
            tok.kind = TokKind::Word;
            while (tok.end < limit && is_ident_part(text[tok.end]))
                ++tok.end;
        }
        else if (is_digit(c))
        {
            tok.kind = TokKind::Number;
            while (tok.end < limit && is_digit(text[tok.end]))
                ++tok.end;
            
            if (tok.end + 1 < limit && text[tok.end] == '.' && is_digit(text[tok.end + 1]))
                for (++tok.end; tok.end < limit && is_digit(text[tok.end]); ++tok.end) {}
        }
        else
        {
            tok.kind = TokKind::Other;
            tok.end = i + 1;

            for (std::string_view punct : puncts)
            {
                if (text.substr(i, punct.size()) == punct && i + punct.size() <= limit)
                {
                    tok.kind = TokKind::Punct;
                    tok.end = i + punct.size();
                    break;
                }
            }
        }

        tok.text = text.substr(tok.start, tok.end - tok.start);
        return tok;
    }
}


#endif //FOO_LEXER_HPP