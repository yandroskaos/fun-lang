#include <ctype.h>
#include <string.h>
#include "lexer.h"

void lexer_init(Lexer* lx, char const* src)
{
    lx->src = src;
    lx->pos = src;
    lx->line = 1;
    lx->col = 1;
}

void lexer_restart(Lexer* lx, char const* at, int line, int col)
{
    lx->pos = at;
    lx->line = line;
    lx->col = col;
}

static void advance(Lexer* lx)
{
    if (*lx->pos == '\n')
    {
        lx->line++;
        lx->col = 1;
    }
    else
    {
        lx->col++;
    }
    lx->pos++;
}

static int is_symbol(char c)
{
    return c != 0 && strchr("<>=+-*/%!&|", c) != NULL;
}

static int is_name_start(char c)
{
    return isalpha((unsigned char)c);
}
static int is_name_char(char c)
{
    return isalnum((unsigned char)c) || c == '_';
}

// Spaces, // comments and nested /* */ comments. Returns an error message for an unterminated comment.
static char const* skip_blank(Lexer* lx)
{
    for (;;)
    {
        char c = *lx->pos;
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
        {
            advance(lx);
        }
        else if (c == '/' && lx->pos[1] == '/')
        {
            while (*lx->pos && *lx->pos != '\n')
                advance(lx);
        }
        else if (c == '/' && lx->pos[1] == '*')
        {
            int depth = 0;
            do
            {
                if (*lx->pos == 0)
                    return "unterminated comment";
                if (lx->pos[0] == '/' && lx->pos[1] == '*')
                {
                    depth++;
                    advance(lx);
                    advance(lx);
                }
                else if (lx->pos[0] == '*' && lx->pos[1] == '/')
                {
                    depth--;
                    advance(lx);
                    advance(lx);
                }
                else
                {
                    advance(lx);
                }
            } while (depth > 0);
        }
        else
        {
            return NULL;
        }
    }
}

static Token make(Lexer* lx, TokKind kind, char const* start, int line, int col)
{
    Token t;
    t.kind = kind;
    t.start = start;
    t.len = (int)(lx->pos - start);
    t.line = line;
    t.col = col;
    t.error = NULL;
    return t;
}

Token lexer_next(Lexer* lx)
{
    char const* error = skip_blank(lx);
    char const* start = lx->pos;
    int line = lx->line;
    int col = lx->col;
    char c = *lx->pos;

    if (error)
    {
        Token t = make(lx, T_ERROR, start, line, col);
        t.error = error;
        return t;
    }
    if (c == 0)
        return make(lx, T_EOF, start, line, col);

    // Numbers: 12, 3.5, -1 (a "." is part of the number only when a digit follows; a "-" only when stuck to a digit)
    if (isdigit((unsigned char)c) || (c == '-' && isdigit((unsigned char)lx->pos[1])))
    {
        if (c == '-') advance(lx);
        while (isdigit((unsigned char)*lx->pos)) advance(lx);
        if (lx->pos[0] == '.' && isdigit((unsigned char)lx->pos[1]))
        {
            advance(lx);
            while (isdigit((unsigned char)*lx->pos)) advance(lx);
        }
        return make(lx, T_NUMBER, start, line, col);
    }

    if (is_name_start(c))
    {
        while (is_name_char(*lx->pos)) advance(lx);
        return make(lx, T_ID, start, line, col);
    }

    if (c == '"')
    {
        advance(lx);
        while (*lx->pos && *lx->pos != '"' && *lx->pos != '\n') advance(lx);
        if (*lx->pos != '"')
        {
            Token t = make(lx, T_ERROR, start, line, col);
            t.error = "unterminated string";
            return t;
        }
        advance(lx);
        return make(lx, T_STRING, start, line, col);
    }

    // #name
    if (c == '#')
    {
        advance(lx);
        if (!is_name_start(*lx->pos))
        {
            Token t = make(lx, T_ERROR, start, line, col);
            t.error = "a tag needs a name after #";
            return t;
        }
        while (is_name_char(*lx->pos)) advance(lx);
        return make(lx, T_TAG, start, line, col);
    }

    // 'name, 'sym, '.
    if (c == '\'')
    {
        advance(lx);
        if (is_name_start(*lx->pos))
        {
            while (is_name_char(*lx->pos)) advance(lx);
        }
        else if (is_symbol(*lx->pos))
        {
            while (is_symbol(*lx->pos)) advance(lx);
        }
        else if (*lx->pos == '.')
        {
            advance(lx);
            while (is_name_char(*lx->pos)) advance(lx);     // '.x: an accessor
        }
        else
        {
            Token t = make(lx, T_ERROR, start, line, col);
            t.error = "' needs a function or operator name after it";
            return t;
        }
        return make(lx, T_QNAME, start, line, col);
    }

    // A run of symbols: =>, = and | are punctuation, anything else is an operator name
    if (is_symbol(c))
    {
        while (is_symbol(*lx->pos)) advance(lx);
        Token t = make(lx, T_SYM, start, line, col);
        if (t.len == 2 && start[0] == '=' && start[1] == '>') t.kind = T_ARROW;
        else if (t.len == 1 && c == '=') t.kind = T_EQ;
        else if (t.len == 1 && c == '|') t.kind = T_BAR;
        return t;
    }

    if (c == '.')
    {
        if (lx->pos[1] == '.' && lx->pos[2] == '.')
        {
            advance(lx);
            advance(lx);
            advance(lx);
            return make(lx, T_ELLIPSIS, start, line, col);
        }
        advance(lx);
        if (is_name_start(*lx->pos))
        {      // .x
            while (is_name_char(*lx->pos)) advance(lx);
            return make(lx, T_ACCESS, start, line, col);
        }
        return make(lx, T_DOT, start, line, col);
    }

    advance(lx);
    switch (c)
    {
        case '[': return make(lx, T_LBRACK, start, line, col);
        case ']': return make(lx, T_RBRACK, start, line, col);
        case '(': return make(lx, T_LPAREN, start, line, col);
        case ')': return make(lx, T_RPAREN, start, line, col);
        case '{': return make(lx, T_LBRACE, start, line, col);
        case '}': return make(lx, T_RBRACE, start, line, col);
        case ':': return make(lx, T_COLON, start, line, col);
        case ';': return make(lx, T_SEMI, start, line, col);
        case '_':
            if (is_name_char(*lx->pos))
            {
                Token t = make(lx, T_ERROR, start, line, col);
                t.error = "names can't start with _";
                return t;
            }
            return make(lx, T_UNDERSCORE, start, line, col);
    }
    Token t = make(lx, T_ERROR, start, line, col);
    t.error = "unknown character";
    return t;
}

char const* tok_kind_name(TokKind kind)
{
    switch (kind)
    {
        case T_EOF: return "the end of the file";
        case T_ERROR: return "an error";
        case T_NUMBER: return "a number";
        case T_STRING: return "a string";
        case T_ID: return "a name";
        case T_QNAME: return "a 'name";
        case T_TAG: return "a tag";
        case T_SYM: return "an operator";
        case T_ARROW: return "'=>'";
        case T_EQ: return "'='";
        case T_BAR: return "'|'";
        case T_LBRACK: return "'['";
        case T_RBRACK: return "']'";
        case T_LPAREN: return "'('";
        case T_RPAREN: return "')'";
        case T_LBRACE: return "'{'";
        case T_RBRACE: return "'}'";
        case T_COLON: return "':'";
        case T_SEMI: return "';'";
        case T_UNDERSCORE: return "'_'";
        case T_DOT: return "'.'";
        case T_ACCESS: return "an accessor";
        case T_ELLIPSIS: return "'...'";
    }
    return "?";
}
