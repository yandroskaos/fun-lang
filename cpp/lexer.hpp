#pragma once

// Tokens of the redesigned fun. The lexer is lazy (one token at a time) and cheap to copy,
// so the parser can copy it to look ahead, or restart it in the middle of a token (the ">" split rule).

#include <cstddef>
#include <string_view>

namespace fun {

enum class Tok {
    Eof, Error,
    Number, String,
    Id,          // name: letters, digits, "_" (true and false too: the parser makes them booleans)
    QName,       // 'name, 'sym, '. or '.x: a function, operator or accessor as a value
    Tag,         // #name
    Sym,         // a run of symbol characters <>=+-*/%!&| other than the three below: an operator name
    Arrow,       // =>
    Eq,          // =
    Bar,         // |
    LBrack, RBrack, LParen, RParen, LBrace, RBrace,
    Colon, Semi, Underscore,
    Dot,         // .
    Access,      // .x: a field accessor ("." stuck to a name)
    Ellipsis     // ...
};

struct Token {
    Tok kind = Tok::Eof;
    std::string_view text;     // points into the source
    std::size_t pos = 0;       // offset of text in the source
    int line = 1, col = 1;
    std::string_view error;    // for Tok::Error

    bool starts_with(char c) const { return kind == Tok::Sym && text.front() == c; }
};

class Lexer {
public:
    explicit Lexer(std::string_view src) : src_(src) {}

    Token next();

    // Restart at a position inside an already scanned token (the token can't span lines)
    void restart(std::size_t pos, int line, int col) {
        pos_ = pos;
        line_ = line;
        col_ = col;
    }

private:
    char at(std::size_t i = 0) const { return pos_ + i < src_.size() ? src_[pos_ + i] : '\0'; }
    void advance();
    std::string_view skip_blank();   // an error message, or empty
    Token make(Tok kind, std::size_t start, int line, int col) const;
    Token fail(std::string_view error, std::size_t start, int line, int col) const;

    std::string_view src_;
    std::size_t pos_ = 0;
    int line_ = 1, col_ = 1;
};

std::string_view describe(Tok kind);

}  // namespace fun
