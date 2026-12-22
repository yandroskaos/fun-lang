#ifndef FUN_LEXER_H
#define FUN_LEXER_H

// Tokens of the redesigned fun. The lexer is lazy (one token at a time) and its state is a plain struct,
// so the parser can copy it to look ahead, or restart it in the middle of a token (the ">" split rule).

enum TokenKind
{
    TOKEN_END_OF_FILE,
    TOKEN_ERROR,
    TOKEN_NUMBER,
    TOKEN_STRING,
    TOKEN_IDENTIFIER,          // name: letters, digits, "_" (true and false too: the parser makes them booleans)
    TOKEN_QUOTED_NAME,       // 'name, 'symbol, '. or '.x: a function, operator or accessor as a value
    TOKEN_TAG,         // #name
    TOKEN_SYMBOL,         // a run of symbol characters <>=+-*/%!&| other than the three below: an operator name
    TOKEN_ARROW,       // =>
    TOKEN_EQUALS,          // =
    TOKEN_BAR,         // |
    TOKEN_LEFT_BRACKET,
    TOKEN_RIGHT_BRACKET,
    TOKEN_LEFT_PARENTHESIS,
    TOKEN_RIGHT_PARENTHESIS,
    TOKEN_LEFT_BRACE,
    TOKEN_RIGHT_BRACE,
    TOKEN_COLON,
    TOKEN_SEMICOLON,
    TOKEN_UNDERSCORE,
    TOKEN_DOT,         // .
    TOKEN_ACCESS,      // .x: a field accessor ("." stuck to a name)
    TOKEN_ELLIPSIS     // ...
};
typedef enum TokenKind TokenKind;

struct Token
{
    TokenKind kind;
    char const* start;   // points into the source; not terminated
    int length;
    int line;
    int column;
    char const* error;   // for TOKEN_ERROR
};
typedef struct Token Token;

struct Lexer
{
    char const* source;
    char const* position;
    int line;
    int column;
};
typedef struct Lexer Lexer;

void lexer_init(Lexer* const lexer, char const* const source);
Token lexer_next(Lexer* const lexer);
// Restart the lexer at a position inside an already scanned token (the token can't span lines)
void lexer_restart(Lexer* const lexer, char const* const at, int const line, int const column);
char const* token_kind_name(TokenKind const kind);
#endif
