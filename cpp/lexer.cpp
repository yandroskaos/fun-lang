#include "lexer.hpp"

#include <cctype>

namespace fun {

namespace {

bool is_symbol(char c) { return c != '\0' && std::string_view("<>=+-*/%!&|").contains(c); }
bool is_digit(char c) { return std::isdigit(static_cast<unsigned char>(c)); }
bool is_name_start(char c) { return std::isalpha(static_cast<unsigned char>(c)); }
bool is_name_char(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }

}  // namespace

void Lexer::advance() {
    if (at() == '\n') {
        line_++;
        col_ = 1;
    } else {
        col_++;
    }
    pos_++;
}

// Spaces, // comments and nested /* */ comments
std::string_view Lexer::skip_blank() {
    for (;;) {
        const char c = at();
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            advance();
        } else if (c == '/' && at(1) == '/') {
            while (at() != '\0' && at() != '\n')
                advance();
        } else if (c == '/' && at(1) == '*') {
            int depth = 0;
            do {
                if (at() == '\0')
                    return "unterminated comment";
                if (at() == '/' && at(1) == '*') {
                    depth++;
                    advance();
                    advance();
                } else if (at() == '*' && at(1) == '/') {
                    depth--;
                    advance();
                    advance();
                } else {
                    advance();
                }
            } while (depth > 0);
        } else {
            return {};
        }
    }
}

Token Lexer::make(Tok kind, std::size_t start, int line, int col) const {
    return Token{kind, src_.substr(start, pos_ - start), start, line, col, {}};
}

Token Lexer::fail(std::string_view error, std::size_t start, int line, int col) const {
    Token t = make(Tok::Error, start, line, col);
    t.error = error;
    return t;
}

Token Lexer::next() {
    const auto error = skip_blank();
    const auto start = pos_;
    const int line = line_, col = col_;
    const char c = at();

    if (!error.empty())
        return fail(error, start, line, col);
    if (c == '\0')
        return make(Tok::Eof, start, line, col);

    // Numbers: 12, 3.5, -1 (a "." is part of the number only when a digit follows; a "-" only when stuck to a digit)
    if (is_digit(c) || (c == '-' && is_digit(at(1)))) {
        if (c == '-') advance();
        while (is_digit(at())) advance();
        if (at() == '.' && is_digit(at(1))) {
            advance();
            while (is_digit(at())) advance();
        }
        return make(Tok::Number, start, line, col);
    }

    if (is_name_start(c)) {
        while (is_name_char(at())) advance();
        return make(Tok::Id, start, line, col);
    }

    if (c == '"') {
        advance();
        while (at() != '\0' && at() != '"' && at() != '\n') advance();
        if (at() != '"')
            return fail("unterminated string", start, line, col);
        advance();
        return make(Tok::String, start, line, col);
    }

    // #name
    if (c == '#') {
        advance();
        if (!is_name_start(at()))
            return fail("a tag needs a name after #", start, line, col);
        while (is_name_char(at())) advance();
        return make(Tok::Tag, start, line, col);
    }

    // 'name, 'sym, '.
    if (c == '\'') {
        advance();
        if (is_name_start(at())) {
            while (is_name_char(at())) advance();
        } else if (is_symbol(at())) {
            while (is_symbol(at())) advance();
        } else if (at() == '.') {
            advance();
            while (is_name_char(at())) advance();     // '.x: an accessor
        } else {
            return fail("' needs a function or operator name after it", start, line, col);
        }
        return make(Tok::QName, start, line, col);
    }

    // A run of symbols: =>, = and | are punctuation, anything else is an operator name
    if (is_symbol(c)) {
        while (is_symbol(at())) advance();
        Token t = make(Tok::Sym, start, line, col);
        if (t.text == "=>") t.kind = Tok::Arrow;
        else if (t.text == "=") t.kind = Tok::Eq;
        else if (t.text == "|") t.kind = Tok::Bar;
        return t;
    }

    if (c == '.') {
        if (at(1) == '.' && at(2) == '.') {
            advance();
            advance();
            advance();
            return make(Tok::Ellipsis, start, line, col);
        }
        advance();
        if (is_name_start(at())) {      // .x
            while (is_name_char(at())) advance();
            return make(Tok::Access, start, line, col);
        }
        return make(Tok::Dot, start, line, col);
    }

    advance();
    switch (c) {
        case '[': return make(Tok::LBrack, start, line, col);
        case ']': return make(Tok::RBrack, start, line, col);
        case '(': return make(Tok::LParen, start, line, col);
        case ')': return make(Tok::RParen, start, line, col);
        case '{': return make(Tok::LBrace, start, line, col);
        case '}': return make(Tok::RBrace, start, line, col);
        case ':': return make(Tok::Colon, start, line, col);
        case ';': return make(Tok::Semi, start, line, col);
        case '_':
            if (is_name_char(at()))
                return fail("names can't start with _", start, line, col);
            return make(Tok::Underscore, start, line, col);
        default:
            return fail("unknown character", start, line, col);
    }
}

std::string_view describe(Tok kind) {
    switch (kind) {
        case Tok::Eof: return "the end of the file";
        case Tok::Error: return "an error";
        case Tok::Number: return "a number";
        case Tok::String: return "a string";
        case Tok::Id: return "a name";
        case Tok::QName: return "a 'name";
        case Tok::Tag: return "a tag";
        case Tok::Sym: return "an operator";
        case Tok::Arrow: return "'=>'";
        case Tok::Eq: return "'='";
        case Tok::Bar: return "'|'";
        case Tok::LBrack: return "'['";
        case Tok::RBrack: return "']'";
        case Tok::LParen: return "'('";
        case Tok::RParen: return "')'";
        case Tok::LBrace: return "'{'";
        case Tok::RBrace: return "'}'";
        case Tok::Colon: return "':'";
        case Tok::Semi: return "';'";
        case Tok::Underscore: return "'_'";
        case Tok::Dot: return "'.'";
        case Tok::Access: return "an accessor";
        case Tok::Ellipsis: return "'...'";
    }
    return "?";
}

}  // namespace fun
