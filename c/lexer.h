#ifndef FUN_LEXER_H
#define FUN_LEXER_H

// Tokens of the redesigned fun. The lexer is lazy (one token at a time) and its state is a plain struct,
// so the parser can copy it to look ahead, or restart it in the middle of a token (the ">" split rule).

enum TokKind
{
    T_EOF,
    T_ERROR,
    T_NUMBER,
    T_STRING,
    T_ID,          // name: letters, digits, "_" (true and false too: the parser makes them booleans)
    T_QNAME,       // 'name, 'sym, '. or '.x: a function, operator or accessor as a value
    T_TAG,         // #name
    T_SYM,         // a run of symbol characters <>=+-*/%!&| other than the three below: an operator name
    T_ARROW,       // =>
    T_EQ,          // =
    T_BAR,         // |
    T_LBRACK,
    T_RBRACK,
    T_LPAREN,
    T_RPAREN,
    T_LBRACE,
    T_RBRACE,
    T_COLON,
    T_SEMI,
    T_UNDERSCORE,
    T_DOT,         // .
    T_ACCESS,      // .x: a field accessor ("." stuck to a name)
    T_ELLIPSIS     // ...
};
typedef enum TokKind TokKind;

struct Token
{
    TokKind kind;
    char const* start;   // points into the source; not terminated
    int len;
    int line;
    int col;
    char const* error;   // for T_ERROR
};
typedef struct Token Token;

struct Lexer
{
    char const* src;
    char const* pos;
    int line;
    int col;
};
typedef struct Lexer Lexer;

void lexer_init(Lexer* lx, char const* src);
Token lexer_next(Lexer* lx);

// Restart the lexer at a position inside an already scanned token (the token can't span lines)
void lexer_restart(Lexer* lx, char const* at, int line, int col);

char const* tok_kind_name(TokKind kind);

#endif
