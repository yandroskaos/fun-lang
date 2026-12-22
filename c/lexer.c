// The lexer: turns source text into tokens, one at a time, on demand. Its whole state is a Lexer (where it is,
// and the line and column there), so copying a Lexer is a cheap bookmark the parser can use to look ahead.

#include <ctype.h>
#include <stdbool.h>
#include <string.h>
#include "lexer.h"

void lexer_init(Lexer* const lexer, char const* const source)
{
    *lexer = (Lexer){.source = source, .position = source, .line = 1, .column = 1};
}

void lexer_restart(Lexer* const lexer, char const* const at, int const line, int const column)
{
    lexer->position = at;
    lexer->line = line;
    lexer->column = column;
}

// One character forward, keeping the line and column that error messages report
static void advance(Lexer* const lexer)
{
    if (*lexer->position == '\n')
    {
        lexer->line++;
        lexer->column = 1;
    }
    else
    {
        lexer->column++;
    }
    lexer->position++;
}

// Characters that make up operator names; a run of them is one token, so <= or ++ are names like any other
static bool is_symbol(char const character)
{
    return character != 0 && strchr("<>=+-*/%!&|", character) != NULL;
}

// Names start with a letter (an initial _ is the wildcard, and a name can't start with it) and go on with
// letters, digits and _
static bool is_name_start(char const character)
{
    return isalpha((unsigned char)character);
}
static bool is_name_char(char const character)
{
    return isalnum((unsigned char)character) || character == '_';
}

// Spaces, // comments and nested /* */ comments. Returns an error message for an unterminated comment.
static char const* skip_blank(Lexer* const lexer)
{
    for (;;)
    {
        char character = *lexer->position;
        if (character == ' ' || character == '\t' || character == '\r' || character == '\n')
        {
            advance(lexer);
        }
        else if (character == '/' && lexer->position[1] == '/')
        {
            while (*lexer->position && *lexer->position != '\n')
                advance(lexer);
        }
        else if (character == '/' && lexer->position[1] == '*')
        {
            int depth = 0;
            do
            {
                if (*lexer->position == 0)
                    return "unterminated comment";
                if (lexer->position[0] == '/' && lexer->position[1] == '*')
                {
                    depth++;
                    advance(lexer);
                    advance(lexer);
                }
                else if (lexer->position[0] == '*' && lexer->position[1] == '/')
                {
                    depth--;
                    advance(lexer);
                    advance(lexer);
                }
                else
                {
                    advance(lexer);
                }
            } while (depth > 0);
        }
        else
        {
            return NULL;
        }
    }
}

// The token from start to where the lexer is now
static Token make_token(Lexer const* const lexer, TokenKind const kind, char const* const start, int const line, int const column)
{
    return (Token){.kind = kind, .start = start, .length = (int)(lexer->position - start), .line = line, .column = column};
}

// The next token. The order of the tests matters: a number comes before the symbols, so -1 is a number while
// - alone (or a - followed by a space) is the operator. Errors come back as TOKEN_ERROR tokens, never as exits:
// the parser reports them with their position.
Token lexer_next(Lexer* const lexer)
{
    char const* error = skip_blank(lexer);
    char const* start = lexer->position;
    int line = lexer->line;
    int column = lexer->column;
    char character = *lexer->position;

    if (error)
    {
        Token token = make_token(lexer, TOKEN_ERROR, start, line, column);
        token.error = error;
        return token;
    }
    if (character == 0)
        return make_token(lexer, TOKEN_END_OF_FILE, start, line, column);

    // Numbers: 12, 3.5, -1 (a "." is part of the number only when a digit follows; a "-" only when stuck to a digit)
    if (isdigit((unsigned char)character) || (character == '-' && isdigit((unsigned char)lexer->position[1])))
    {
        if (character == '-')
            advance(lexer);
        while (isdigit((unsigned char)*lexer->position))
            advance(lexer);
        if (lexer->position[0] == '.' && isdigit((unsigned char)lexer->position[1]))
        {
            advance(lexer);
            while (isdigit((unsigned char)*lexer->position))
                advance(lexer);
        }
        return make_token(lexer, TOKEN_NUMBER, start, line, column);
    }

    if (is_name_start(character))
    {
        while (is_name_char(*lexer->position))
            advance(lexer);
        return make_token(lexer, TOKEN_IDENTIFIER, start, line, column);
    }

    // Strings: no escapes, and they can't span lines, so a missing " is reported on its own line
    if (character == '"')
    {
        advance(lexer);
        while (*lexer->position && *lexer->position != '"' && *lexer->position != '\n')
            advance(lexer);
        if (*lexer->position != '"')
        {
            Token token = make_token(lexer, TOKEN_ERROR, start, line, column);
            token.error = "unterminated string";
            return token;
        }
        advance(lexer);
        return make_token(lexer, TOKEN_STRING, start, line, column);
    }

    // #name
    if (character == '#')
    {
        advance(lexer);
        if (!is_name_start(*lexer->position))
        {
            Token token = make_token(lexer, TOKEN_ERROR, start, line, column);
            token.error = "a tag needs a name after #";
            return token;
        }
        while (is_name_char(*lexer->position))
            advance(lexer);
        return make_token(lexer, TOKEN_TAG, start, line, column);
    }

    // 'name, 'symbol, '.
    if (character == '\'')
    {
        advance(lexer);
        if (is_name_start(*lexer->position))
        {
            while (is_name_char(*lexer->position))
                advance(lexer);
        }
        else if (is_symbol(*lexer->position))
        {
            while (is_symbol(*lexer->position))
                advance(lexer);
        }
        else if (*lexer->position == '.')
        {
            advance(lexer);
            while (is_name_char(*lexer->position))
                advance(lexer);     // '.x: an accessor
        }
        else
        {
            Token token = make_token(lexer, TOKEN_ERROR, start, line, column);
            token.error = "' needs a function or operator name after it";
            return token;
        }
        return make_token(lexer, TOKEN_QUOTED_NAME, start, line, column);
    }

    // A run of symbols: =>, = and | are punctuation, anything else is an operator name
    if (is_symbol(character))
    {
        while (is_symbol(*lexer->position))
            advance(lexer);
        Token token = make_token(lexer, TOKEN_SYMBOL, start, line, column);
        if (token.length == 2 && start[0] == '=' && start[1] == '>')
            token.kind = TOKEN_ARROW;
        else if (token.length == 1 && character == '=')
            token.kind = TOKEN_EQUALS;
        else if (token.length == 1 && character == '|')
            token.kind = TOKEN_BAR;
        return token;
    }

    if (character == '.')
    {
        if (lexer->position[1] == '.' && lexer->position[2] == '.')
        {
            advance(lexer);
            advance(lexer);
            advance(lexer);
            return make_token(lexer, TOKEN_ELLIPSIS, start, line, column);
        }
        advance(lexer);
        if (is_name_start(*lexer->position))
        {      // .x
            while (is_name_char(*lexer->position))
                advance(lexer);
            return make_token(lexer, TOKEN_ACCESS, start, line, column);
        }
        return make_token(lexer, TOKEN_DOT, start, line, column);
    }

// Single-character punctuation
    advance(lexer);
    switch (character)
    {
        case '[': return make_token(lexer, TOKEN_LEFT_BRACKET, start, line, column);
        case ']': return make_token(lexer, TOKEN_RIGHT_BRACKET, start, line, column);
        case '(': return make_token(lexer, TOKEN_LEFT_PARENTHESIS, start, line, column);
        case ')': return make_token(lexer, TOKEN_RIGHT_PARENTHESIS, start, line, column);
        case '{': return make_token(lexer, TOKEN_LEFT_BRACE, start, line, column);
        case '}': return make_token(lexer, TOKEN_RIGHT_BRACE, start, line, column);
        case ':': return make_token(lexer, TOKEN_COLON, start, line, column);
        case ';': return make_token(lexer, TOKEN_SEMICOLON, start, line, column);
        case '_':
            if (is_name_char(*lexer->position))
            {
                Token token = make_token(lexer, TOKEN_ERROR, start, line, column);
                token.error = "names can't start with _";
                return token;
            }
            return make_token(lexer, TOKEN_UNDERSCORE, start, line, column);
    }
    Token token = make_token(lexer, TOKEN_ERROR, start, line, column);
    token.error = "unknown character";
    return token;
}

// How a kind of token reads in an error message: "expected a name", "expected ';'"
char const* token_kind_name(TokenKind const kind)
{
    switch (kind)
    {
        case TOKEN_END_OF_FILE: return "the end of the file";
        case TOKEN_ERROR: return "an error";
        case TOKEN_NUMBER: return "a number";
        case TOKEN_STRING: return "a string";
        case TOKEN_IDENTIFIER: return "a name";
        case TOKEN_QUOTED_NAME: return "a 'name";
        case TOKEN_TAG: return "a tag";
        case TOKEN_SYMBOL: return "an operator";
        case TOKEN_ARROW: return "'=>'";
        case TOKEN_EQUALS: return "'='";
        case TOKEN_BAR: return "'|'";
        case TOKEN_LEFT_BRACKET: return "'['";
        case TOKEN_RIGHT_BRACKET: return "']'";
        case TOKEN_LEFT_PARENTHESIS: return "'('";
        case TOKEN_RIGHT_PARENTHESIS: return "')'";
        case TOKEN_LEFT_BRACE: return "'{'";
        case TOKEN_RIGHT_BRACE: return "'}'";
        case TOKEN_COLON: return "':'";
        case TOKEN_SEMICOLON: return "';'";
        case TOKEN_UNDERSCORE: return "'_'";
        case TOKEN_DOT: return "'.'";
        case TOKEN_ACCESS: return "an accessor";
        case TOKEN_ELLIPSIS: return "'...'";
    }
    return "?";
}
