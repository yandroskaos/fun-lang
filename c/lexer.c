#include <ctype.h>
#include <string.h>
#include "lexer.h"

void lexer_init(Lexer* lexer, char const* source)
{
    lexer->source = source;
    lexer->position = source;
    lexer->line = 1;
    lexer->column = 1;
}

void lexer_restart(Lexer* lexer, char const* at, int line, int column)
{
    lexer->position = at;
    lexer->line = line;
    lexer->column = column;
}

static void advance(Lexer* lexer)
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

static int is_symbol(char character)
{
    return character != 0 && strchr("<>=+-*/%!&|", character) != NULL;
}

static int is_name_start(char character)
{
    return isalpha((unsigned char)character);
}
static int is_name_char(char character)
{
    return isalnum((unsigned char)character) || character == '_';
}

// Spaces, // comments and nested /* */ comments. Returns an error message for an unterminated comment.
static char const* skip_blank(Lexer* lexer)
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

static Token make_token(Lexer* lexer, TokenKind kind, char const* start, int line, int column)
{
    Token token;
    token.kind = kind;
    token.start = start;
    token.length = (int)(lexer->position - start);
    token.line = line;
    token.column = column;
    token.error = NULL;
    return token;
}

Token lexer_next(Lexer* lexer)
{
    char const* runtime_error = skip_blank(lexer);
    char const* start = lexer->position;
    int line = lexer->line;
    int column = lexer->column;
    char character = *lexer->position;

    if (runtime_error)
    {
        Token token = make_token(lexer, TOKEN_ERROR, start, line, column);
        token.error = runtime_error;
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

char const* token_kind_name(TokenKind kind)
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
