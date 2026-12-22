// LL recursive-descent parser for the redesigned fun.
//
// One token of lookahead almost everywhere; two to tell a key in an object builder ("v= ...") from a name.
// Two places look further, with a copy of the lexer, and never consume anything:
//   - "{" in a body: is there a "=>" before the matching "}"? Then it's a function with clauses,
//     otherwise a block of code with no inputs (the cover grammar decision).
//   - a name in a head followed by "<": generic parameters (tree<t>:type) or an operator named "<"?
// In types, a token that starts with ">" or "<" is split (as C++11 does for ">>"): the parser takes
// one character and the lexer restarts right after it, so "swap:<u t>=>" and "tree<maybe<t>>" work.

#include <setjmp.h>
#include <stdbool.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include "lexer.h"
#include "parser.h"

struct Parser
{
    Lexer lexer;
    Token lookahead[2];  // tokens read but not taken yet: at most two
    int count;           // how many of them there are
    jmp_buf on_error;    // a syntax error prints its message and jumps back to parse_program
};
typedef struct Parser Parser;

// ---------------------------------------------------------------------------
// Tokens
// ---------------------------------------------------------------------------

// The token i places ahead (0 or 1), reading it from the lexer if it isn't read yet
static Token peek_at(Parser* const parser, int const i)
{
    while (parser->count <= i)
        parser->lookahead[parser->count++] = lexer_next(&parser->lexer);
    return parser->lookahead[i];
}

// The next token, without taking it
static Token peek(Parser* const parser)
{
    return peek_at(parser, 0);
}

// Is the next token of this kind?
static bool at(Parser* const parser, TokenKind const kind)
{
    return peek(parser).kind == kind;
}

// Takes the next token
static Token advance(Parser* const parser)
{
    Token token = peek(parser);
    parser->lookahead[0] = parser->lookahead[1];
    parser->count--;
    return token;
}

// Is the token's text exactly this? (Tokens point into the source and aren't terminated.)
static bool text_is(Token const token, char const* const text)
{
    return (int)strlen(text) == token.length && strncmp(token.start, text, (size_t)token.length) == 0;
}

// Prints "line L, column C: Syntax error: ..." and abandons the parse. A TOKEN_ERROR carries the lexer's own
// message; otherwise the message says what was expected and what was found instead.
static void error_at(Parser* const parser, Token const token, char const* const format, ...)
{
    printf("line %d, column %d: Syntax error: ", token.line, token.column);
    if (token.kind == TOKEN_ERROR)
    {
        printf("%s", token.error);
    }
    else
    {
        va_list args;
        va_start(args, format);
        vprintf(format, args);
        va_end(args);
        if (token.kind == TOKEN_END_OF_FILE)
            printf(", found the end of the file");
        else
            printf(", found '%.*s'", token.length, token.start);
    }
    printf("\n");
    longjmp(parser->on_error, 1);
}

// Takes a token of this kind, or reports what was expected
static Token expect(Parser* const parser, TokenKind const kind)
{
    if (!at(parser, kind))
        error_at(parser, peek(parser), "expected %s", token_kind_name(kind));
    return advance(parser);
}

// In types: does the next token start with c ('<' or '>')?
static bool at_char(Parser* const parser, char const character)
{
    Token token = peek(parser);
    return token.kind == TOKEN_SYMBOL && token.start[0] == character;
}

// In types: take one '<' or '>' from the next token, splitting it if it is longer (">=>", ">>", "<>")
static void expect_char(Parser* const parser, char const character)
{
    Token token = peek(parser);
    if (!(token.kind == TOKEN_SYMBOL && token.start[0] == character))
        error_at(parser, token, "expected '%c'", character);
    if (token.length == 1)
    {
        advance(parser);
        return;
    }
    // A symbol run never spans lines: restart the lexer one character in, and forget the lookahead
    lexer_restart(&parser->lexer, token.start + 1, token.line, token.column + 1);
    parser->count = 0;
}

// A node with the token's text and position
static Node* token_node(NodeKind const kind, Token const token)
{
    return node_text(kind, token.start, token.length, token.line, token.column);
}

// ---------------------------------------------------------------------------
// Looking further, with a copy of the lexer
// ---------------------------------------------------------------------------

// A fresh lexer starting at a token: scanning with it leaves the parser's own lexer and lookahead alone
static Lexer lexer_at(Token const token)
{
    return (Lexer){.source = token.start, .position = token.start, .line = token.line, .column = token.column};
}

// After "{": is there a "=>" at this level before the "}" (or ";") that ends it?
static bool brace_has_arrow(Parser* const parser)
{
    Lexer lexer = lexer_at(peek(parser));
    int depth = 0;
    for (;;)
    {
        Token token = lexer_next(&lexer);
        switch (token.kind)
        {
            case TOKEN_LEFT_BRACKET:
            case TOKEN_LEFT_PARENTHESIS:
            case TOKEN_LEFT_BRACE:
                depth++;
                break;
            case TOKEN_RIGHT_BRACKET:
            case TOKEN_RIGHT_PARENTHESIS:
                depth--;
                break;
            case TOKEN_RIGHT_BRACE:
                if (depth == 0)
                    return false;
                depth--;
                break;
            case TOKEN_SEMICOLON:
                if (depth == 0)
                    return false;
                break;
            case TOKEN_ARROW:
                if (depth == 0)
                    return true;
                break;
            case TOKEN_END_OF_FILE:
            case TOKEN_ERROR:
                return false;
            default:
                break;
        }
    }
}

// At a "<" after a name in a head: is it "<names> :" (generic parameters), rather than an operator named "<"?
static bool at_generic_parameters(Parser* const parser)
{
    Token opening = peek(parser);
    if (!(opening.kind == TOKEN_SYMBOL && opening.start[0] == '<'))
        return false;
    Lexer lexer = lexer_at(opening);
    lexer_restart(&lexer, opening.start + 1, opening.line, opening.column + 1);
    Token token = lexer_next(&lexer);
    if (token.kind != TOKEN_IDENTIFIER)
        return false;
    while (token.kind == TOKEN_IDENTIFIER)
        token = lexer_next(&lexer);
    if (!(token.kind == TOKEN_SYMBOL && token.start[0] == '>'))
        return false;
    lexer_restart(&lexer, token.start + 1, token.line, token.column + 1);
    return lexer_next(&lexer).kind == TOKEN_COLON;
}

// ---------------------------------------------------------------------------
// Grammar
// ---------------------------------------------------------------------------

static Node* parse_item(Parser* const parser, bool const allow_repeat);
static Node* parse_value(Parser* const parser);
static Node* parse_type(Parser* const parser);
static Node* parse_expression(Parser* const parser);
static Node* parse_function(Parser* const parser, Token const open);

// Literals shared by patterns, values, types and bodies; NULL if the token isn't one
static Node* parse_literal(Parser* const parser)
{
    Token token = peek(parser);
    switch (token.kind)
    {
        case TOKEN_NUMBER: advance(parser); return token_node(NODE_NUMBER, token);
        case TOKEN_STRING: advance(parser); return token_node(NODE_STRING, token);
        case TOKEN_TAG: advance(parser); return token_node(NODE_TAG, token);
        case TOKEN_QUOTED_NAME: advance(parser); return token_node(NODE_QUOTED_NAME, token);
        case TOKEN_IDENTIFIER:
            if (text_is(token, "true") || text_is(token, "false"))
            {
                advance(parser);
                return token_node(NODE_BOOLEAN, token);
            }
            return NULL;
        default:
            return NULL;
    }
}

// --- Patterns: [items] and (items) -----------------------------------------

// [items] or (items), in heads; also object types, which share the syntax: (x:number y:number)
static Node* parse_structure_pattern(Parser* const parser, NodeKind const kind, TokenKind const close)
{
    Token open = advance(parser);
    Node* node = node_new(kind, open.line, open.column);
    while (!at(parser, close))
        node_add(node, parse_item(parser, true));
    advance(parser);
    return node;
}

// The value of an item, after "=" (or a bare literal or structure)
static Node* parse_value(Parser* const parser)
{
    Token token = peek(parser);
    Node* literal = parse_literal(parser);
    if (literal)
        return literal;
    switch (token.kind)
    {
        case TOKEN_IDENTIFIER: advance(parser); return token_node(NODE_NAME, token);    // {x=p}: renames
        case TOKEN_UNDERSCORE: advance(parser); return node_new(NODE_ANY, token.line, token.column);
        case TOKEN_LEFT_BRACKET: return parse_structure_pattern(parser, NODE_LIST, TOKEN_RIGHT_BRACKET);
        case TOKEN_LEFT_PARENTHESIS: return parse_structure_pattern(parser, NODE_OBJECT, TOKEN_RIGHT_PARENTHESIS);
        case TOKEN_LEFT_BRACE: advance(parser); return parse_function(parser, token);
        default: error_at(parser, token, "expected a value"); return NULL;
    }
}

// Is the type this plain name, without arguments? ("type" marks an alias: name:type = T)
static bool is_type_name(Node const* const type, char const* const name)
{
    return type && type->kind == NODE_TYPE_NAME && type->count == 0 && strcmp(type->text, name) == 0;
}

// name:type=value, every part optional; "p..." when allowed (inside lists and objects)
static Node* parse_item(Parser* const parser, bool const allow_repeat)
{
    Token token = peek(parser);
    Node* item = node_new(NODE_ITEM, token.line, token.column);

    switch (token.kind)
    {
        case TOKEN_IDENTIFIER:
            if (text_is(token, "true") || text_is(token, "false"))
            {
                item->second = parse_literal(parser);
                break;
            }
            advance(parser);
            item->text = token_node(NODE_NAME, token)->text;
            // tree<t>:type = ... : generic parameters
            if (at_generic_parameters(parser))
            {
                item->parameters = node_new(NODE_SEQUENCE, token.line, token.column);
                expect_char(parser, '<');
                while (!at_char(parser, '>'))
                    node_add(item->parameters, token_node(NODE_TYPE_NAME, expect(parser, TOKEN_IDENTIFIER)));
                expect_char(parser, '>');
            }
            break;
        case TOKEN_QUOTED_NAME:       // 'fact : type = value
        case TOKEN_SYMBOL:         // an operator as the name of a definition: (#vec ...) (#vec ...) + => ...
            advance(parser);
            item->text = token_node(NODE_NAME, token)->text;
            break;
        case TOKEN_UNDERSCORE:
            advance(parser);
            item->text = "_";
            break;
        case TOKEN_COLON:
        case TOKEN_EQUALS:
            break;
        case TOKEN_NUMBER:
        case TOKEN_STRING:
        case TOKEN_TAG:
        case TOKEN_LEFT_BRACKET:
        case TOKEN_LEFT_PARENTHESIS:
        case TOKEN_LEFT_BRACE:
            item->second = parse_value(parser);
            break;
        default:
            error_at(parser, token, "expected a pattern");
    }

    // A bare literal or structure is the value already: no type or value after it
    if (!item->second)
    {
        if (at(parser, TOKEN_COLON))
        {
            advance(parser);
            item->first = parse_type(parser);
        }
        if (at(parser, TOKEN_EQUALS))
        {
            advance(parser);
            // An alias (name:type = T) has a type as its value
            item->second = is_type_name(item->first, "type") ? parse_type(parser) : parse_value(parser);
        }
        if (!item->text && !item->first && !item->second)
            error_at(parser, peek(parser), "expected a name, a type or a value");
    }

    if (allow_repeat && at(parser, TOKEN_ELLIPSIS))
    {
        Token dots = advance(parser);
        Node* repeat = node_new(NODE_REPEAT, dots.line, dots.column);
        repeat->first = item;
        return repeat;
    }
    return item;
}

// --- Types ------------------------------------------------------------------

// Types until a closing token: a token kind, or (when close_char is set) a '<' or '>' that may be stuck to more
static Node* parse_type_sequence_until(Parser* const parser, TokenKind const close_kind, char const close_char)
{
    Token token = peek(parser);
    Node* sequence = node_new(NODE_SEQUENCE, token.line, token.column);
    for (;;)
    {
        if (close_char ? at_char(parser, close_char) : at(parser, close_kind))
            return sequence;
        node_add(sequence, parse_type(parser));
    }
}

// One type, without unions: a literal, a name with arguments, a list, an object, a function or a group
static Node* parse_type_primary(Parser* const parser)
{
    Token token = peek(parser);
    Node* literal = parse_literal(parser);
    if (literal)
    {
        Node* node = node_new(NODE_TYPE_LITERAL, token.line, token.column);
        node->first = literal;
        return node;
    }
    switch (token.kind)
    {
        case TOKEN_IDENTIFIER:
        {
            advance(parser);
            Node* node = token_node(NODE_TYPE_NAME, token);
            if (at_char(parser, '<'))
            {      // tree<number>
                expect_char(parser, '<');
                while (!at_char(parser, '>'))
                    node_add(node, parse_type(parser));
                expect_char(parser, '>');
            }
            return node;
        }
        case TOKEN_UNDERSCORE:
            advance(parser);
            return token_node(NODE_TYPE_NAME, token);
        case TOKEN_LEFT_BRACKET:
        {                // [number...], [t u], []
            advance(parser);
            Node* node = node_new(NODE_TYPE_LIST, token.line, token.column);
            while (!at(parser, TOKEN_RIGHT_BRACKET))
            {
                Node* type = parse_type(parser);
                if (at(parser, TOKEN_ELLIPSIS))
                {
                    Token dots = advance(parser);
                    Node* repeat = node_new(NODE_REPEAT, dots.line, dots.column);
                    repeat->first = type;
                    type = repeat;
                }
                node_add(node, type);
            }
            advance(parser);
            return node;
        }
        case TOKEN_LEFT_PARENTHESIS:
        {                // (x:number y:number), (#circle r:number)
            Node* node = parse_structure_pattern(parser, NODE_TYPE_OBJECT, TOKEN_RIGHT_PARENTHESIS);
            return node;
        }
        case TOKEN_LEFT_BRACE:
        {                // {number => number}
            advance(parser);
            Node* node = node_new(NODE_TYPE_FUNCTION, token.line, token.column);
            node->first = parse_type_sequence_until(parser, TOKEN_ARROW, 0);
            expect(parser, TOKEN_ARROW);
            node->second = parse_type_sequence_until(parser, TOKEN_RIGHT_BRACE, 0);
            expect(parser, TOKEN_RIGHT_BRACE);
            return node;
        }
        case TOKEN_SYMBOL:
            if (token.start[0] == '<')
            {    // <u t>, <>
                expect_char(parser, '<');
                Node* node = node_new(NODE_TYPE_GROUP, token.line, token.column);
                while (!at_char(parser, '>'))
                    node_add(node, parse_type(parser));
                expect_char(parser, '>');
                return node;
            }
            break;
        default:
            break;
    }
    error_at(parser, token, "expected a type");
    return NULL;
}

// A type: primaries separated by |, a union when there is more than one
static Node* parse_type(Parser* const parser)
{
    Node* first = parse_type_primary(parser);
    if (!at(parser, TOKEN_BAR))
        return first;
    Node* union_node = node_new(NODE_TYPE_UNION, first->line, first->column);
    node_add(union_node, first);
    while (at(parser, TOKEN_BAR))
    {
        advance(parser);
        node_add(union_node, parse_type_primary(parser));
    }
    return union_node;
}

// --- Bodies -----------------------------------------------------------------

// Code until ";" (or "}" too, inside a function literal)
static Node* parse_body(Parser* const parser, bool const in_function)
{
    Token token = peek(parser);
    Node* sequence = node_new(NODE_SEQUENCE, token.line, token.column);
    while (!at(parser, TOKEN_SEMICOLON) && !(in_function && at(parser, TOKEN_RIGHT_BRACE)))
        node_add(sequence, parse_expression(parser));
    return sequence;
}

// After "{": clauses (patterns => body ; ...) if there is a "=>", otherwise a block with no inputs
static Node* parse_function(Parser* const parser, Token const open)
{
    if (!brace_has_arrow(parser))
    {
        Node* block = node_new(NODE_BLOCK, open.line, open.column);
        while (!at(parser, TOKEN_RIGHT_BRACE))
            node_add(block, parse_expression(parser));
        advance(parser);
        return block;
    }
    Node* fn = node_new(NODE_FUNCTION, open.line, open.column);
    for (;;)
    {
        Token start = peek(parser);
        Node* clause = node_new(NODE_FUNCTION_CLAUSE, start.line, start.column);
        clause->first = node_new(NODE_SEQUENCE, start.line, start.column);
        while (!at(parser, TOKEN_ARROW))
        {
            if (at(parser, TOKEN_SEMICOLON) || at(parser, TOKEN_RIGHT_BRACE))
                error_at(parser, peek(parser), "every clause of a function with several clauses needs '=>'");
            node_add(clause->first, parse_item(parser, false));
        }
        advance(parser);
        clause->second = parse_body(parser, true);
        node_add(fn, clause);
        if (at(parser, TOKEN_SEMICOLON))
            advance(parser);
        if (at(parser, TOKEN_RIGHT_BRACE))
            break;
    }
    advance(parser);
    return fn;
}

// One element of a body: a literal, a word, an accessor, a builder, a function or block, -> bindings, or
// :type=value. A body is a flat sequence of these, run left to right on the stack.
static Node* parse_expression(Parser* const parser)
{
    Token token = peek(parser);
    Node* literal = parse_literal(parser);
    if (literal)
        return literal;

    switch (token.kind)
    {
        case TOKEN_SYMBOL:
            if (text_is(token, "->"))
            {     // -> p  or  -> <p q ...>: patterns, binding values from the stack
                advance(parser);
                Node* node = node_new(NODE_BIND, token.line, token.column);
                if (at_char(parser, '<'))
                {
                    expect_char(parser, '<');
                    if (at_char(parser, '>'))
                        error_at(parser, peek(parser), "-> needs a pattern");
                    while (!at_char(parser, '>'))
                    {
                        if (at(parser, TOKEN_SEMICOLON) || at(parser, TOKEN_END_OF_FILE))
                            error_at(parser, peek(parser), "expected '>'");
                        node_add(node, parse_item(parser, false));
                    }
                    expect_char(parser, '>');
                }
                else
                {
                    node_add(node, parse_item(parser, false));
                }
                return node;
            }
            advance(parser);
            return token_node(NODE_NAME, token);
        case TOKEN_IDENTIFIER:
            advance(parser);
            return token_node(NODE_NAME, token);
        case TOKEN_DOT:     // . alone: apply the function on top, a word like any other
            advance(parser);
            return token_node(NODE_NAME, token);
        case TOKEN_ACCESS:
            advance(parser);
            return token_node(NODE_ACCESS, token);
        case TOKEN_ELLIPSIS:     // ... in a list builder: spreads the list on top into the one being built
            advance(parser);
            return node_new(NODE_SPREAD, token.line, token.column);
        case TOKEN_LEFT_BRACKET:
        {                // list builder
            advance(parser);
            Node* node = node_new(NODE_LIST, token.line, token.column);
            while (!at(parser, TOKEN_RIGHT_BRACKET))
                node_add(node, parse_expression(parser));
            advance(parser);
            return node;
        }
        case TOKEN_LEFT_PARENTHESIS:
        {                // object builder: key= code, until the next key=, name... or ")"
            advance(parser);
            Node* node = node_new(NODE_OBJECT, token.line, token.column);
            Node* field = NULL;
            while (!at(parser, TOKEN_RIGHT_PARENTHESIS))
            {
                if (at(parser, TOKEN_IDENTIFIER) && peek_at(parser, 1).kind == TOKEN_EQUALS)
                {
                    Token key = advance(parser);
                    advance(parser);
                    field = token_node(NODE_FIELD, key);
                    node_add(node, field);
                }
                else if (at(parser, TOKEN_IDENTIFIER) && peek_at(parser, 1).kind == TOKEN_ELLIPSIS)
                {
                    // name... spreads an object, anywhere, and ends the current field
                    Token name = advance(parser);
                    Token dots = advance(parser);
                    Node* spread = node_new(NODE_SPREAD, dots.line, dots.column);
                    spread->first = token_node(NODE_NAME, name);
                    node_add(node, spread);
                    field = NULL;
                }
                else if (field)
                {
                    node_add(field, parse_expression(parser));
                }
                else
                {
                    node_add(node, parse_expression(parser));     // before any key: a tag
                }
            }
            advance(parser);
            return node;
        }
        case TOKEN_LEFT_BRACE:
            advance(parser);
            return parse_function(parser, token);
        case TOKEN_COLON:
        {                 // :type=value, a typed anonymous literal
            advance(parser);
            Node* node = node_new(NODE_TYPED, token.line, token.column);
            node->first = parse_type(parser);
            expect(parser, TOKEN_EQUALS);
            node->second = parse_value(parser);
            return node;
        }
        default:
            error_at(parser, token, "expected code");
            return NULL;
    }
}

// --- Top level --------------------------------------------------------------

// head => body ;   or   head ;
static Node* parse_top_level(Parser* const parser)
{
    Token start = peek(parser);
    Node* head = node_new(NODE_SEQUENCE, start.line, start.column);
    while (!at(parser, TOKEN_ARROW) && !at(parser, TOKEN_SEMICOLON))
    {
        if (at(parser, TOKEN_END_OF_FILE))
            error_at(parser, peek(parser), "expected '=>' or ';'");
        node_add(head, parse_item(parser, false));
    }
    if (head->count == 0)
        error_at(parser, peek(parser), "expected a definition");

    if (at(parser, TOKEN_SEMICOLON))
    {
        advance(parser);
        Node* decl = node_new(NODE_DECLARATION, start.line, start.column);
        decl->first = head;
        return decl;
    }
    advance(parser);
    Node* clause = node_new(NODE_CLAUSE, start.line, start.column);
    clause->first = head;
    clause->second = parse_body(parser, false);
    expect(parser, TOKEN_SEMICOLON);
    return clause;
}

// The whole program, or NULL after printing a syntax error (the first one: parsing stops there)
Node* parse_program(char const* const source)
{
    Parser parser = {0};
    lexer_init(&parser.lexer, source);
    if (setjmp(parser.on_error))
        return NULL;
    Node* program = node_new(NODE_PROGRAM, 1, 1);
    while (!at(&parser, TOKEN_END_OF_FILE))
        node_add(program, parse_top_level(&parser));
    return program;
}
