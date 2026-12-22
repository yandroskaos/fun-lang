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
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include "lexer.h"
#include "parser.h"

struct Parser
{
    Lexer lx;
    Token la[2];      // lookahead
    int count;        // tokens in la
    jmp_buf fail;
};
typedef struct Parser Parser;

// ---------------------------------------------------------------------------
// Tokens
// ---------------------------------------------------------------------------

static Token peek_at(Parser* p, int i)
{
    while (p->count <= i)
        p->la[p->count++] = lexer_next(&p->lx);
    return p->la[i];
}

static Token peek(Parser* p)
{
    return peek_at(p, 0);
}

static int at(Parser* p, TokKind kind)
{
    return peek(p).kind == kind;
}

static Token advance(Parser* p)
{
    Token t = peek(p);
    p->la[0] = p->la[1];
    p->count--;
    return t;
}

static int text_is(Token t, char const* s)
{
    return (int)strlen(s) == t.len && strncmp(t.start, s, (size_t)t.len) == 0;
}

static void error_at(Parser* p, Token t, char const* fmt, ...)
{
    printf("line %d, column %d: Syntax error: ", t.line, t.col);
    if (t.kind == T_ERROR)
    {
        printf("%s", t.error);
    }
    else
    {
        va_list args;
        va_start(args, fmt);
        vprintf(fmt, args);
        va_end(args);
        if (t.kind == T_EOF)
            printf(", found the end of the file");
        else
            printf(", found '%.*s'", t.len, t.start);
    }
    printf("\n");
    longjmp(p->fail, 1);
}

static Token expect(Parser* p, TokKind kind)
{
    if (!at(p, kind))
        error_at(p, peek(p), "expected %s", tok_kind_name(kind));
    return advance(p);
}

// In types: does the next token start with c ('<' or '>')?
static int at_char(Parser* p, char c)
{
    Token t = peek(p);
    return t.kind == T_SYM && t.start[0] == c;
}

// In types: take one '<' or '>' from the next token, splitting it if it is longer (">=>", ">>", "<>")
static void expect_char(Parser* p, char c)
{
    Token t = peek(p);
    if (!(t.kind == T_SYM && t.start[0] == c))
        error_at(p, t, "expected '%c'", c);
    if (t.len == 1)
    {
        advance(p);
        return;
    }
    // A symbol run never spans lines: restart the lexer one character in, and forget the lookahead
    lexer_restart(&p->lx, t.start + 1, t.line, t.col + 1);
    p->count = 0;
}

static Node* token_node(NodeKind kind, Token t)
{
    return node_text(kind, t.start, t.len, t.line, t.col);
}

// ---------------------------------------------------------------------------
// Looking further, with a copy of the lexer
// ---------------------------------------------------------------------------

static Lexer lexer_at(Token t)
{
    Lexer lx;
    lexer_init(&lx, t.start);
    lexer_restart(&lx, t.start, t.line, t.col);
    return lx;
}

// After "{": is there a "=>" at this level before the "}" (or ";") that ends it?
static int brace_has_arrow(Parser* p)
{
    Lexer lx = lexer_at(peek(p));
    int depth = 0;
    for (;;)
    {
        Token t = lexer_next(&lx);
        switch (t.kind)
        {
            case T_LBRACK:
            case T_LPAREN:
            case T_LBRACE:
                depth++;
                break;
            case T_RBRACK:
            case T_RPAREN:
                depth--;
                break;
            case T_RBRACE:
                if (depth == 0) return 0;
                depth--;
                break;
            case T_SEMI:
                if (depth == 0) return 0;
                break;
            case T_ARROW:
                if (depth == 0) return 1;
                break;
            case T_EOF:
            case T_ERROR:
                return 0;
            default:
                break;
        }
    }
}

// At a "<" after a name in a head: is it "<names> :" (generic parameters), rather than an operator named "<"?
static int at_generic_params(Parser* p)
{
    Token lt = peek(p);
    if (!(lt.kind == T_SYM && lt.start[0] == '<'))
        return 0;
    Lexer lx = lexer_at(lt);
    lexer_restart(&lx, lt.start + 1, lt.line, lt.col + 1);
    Token t = lexer_next(&lx);
    if (t.kind != T_ID)
        return 0;
    while (t.kind == T_ID)
        t = lexer_next(&lx);
    if (!(t.kind == T_SYM && t.start[0] == '>'))
        return 0;
    lexer_restart(&lx, t.start + 1, t.line, t.col + 1);
    return lexer_next(&lx).kind == T_COLON;
}

// ---------------------------------------------------------------------------
// Grammar
// ---------------------------------------------------------------------------

static Node* parse_item(Parser* p, int allow_repeat);
static Node* parse_value(Parser* p);
static Node* parse_type(Parser* p);
static Node* parse_expr(Parser* p);
static Node* parse_function(Parser* p, Token open);

// Literals shared by patterns, values, types and bodies; NULL if the token isn't one
static Node* parse_literal(Parser* p)
{
    Token t = peek(p);
    switch (t.kind)
    {
        case T_NUMBER: advance(p); return token_node(N_NUMBER, t);
        case T_STRING: advance(p); return token_node(N_STRING, t);
        case T_TAG: advance(p); return token_node(N_TAG, t);
        case T_QNAME: advance(p); return token_node(N_QNAME, t);
        case T_ID:
            if (text_is(t, "true") || text_is(t, "false"))
            {
                advance(p);
                return token_node(N_BOOL, t);
            }
            return NULL;
        default:
            return NULL;
    }
}

// --- Patterns: [items] and (items) -----------------------------------------

static Node* parse_structure_pattern(Parser* p, NodeKind kind, TokKind close)
{
    Token open = advance(p);
    Node* n = node_new(kind, open.line, open.col);
    while (!at(p, close))
        node_add(n, parse_item(p, 1));
    advance(p);
    return n;
}

// The value of an item, after "=" (or a bare literal or structure)
static Node* parse_value(Parser* p)
{
    Token t = peek(p);
    Node* lit = parse_literal(p);
    if (lit)
        return lit;
    switch (t.kind)
    {
        case T_ID: advance(p); return token_node(N_NAME, t);    // {x=p}: renames
        case T_UNDERSCORE: advance(p); return node_new(N_ANY, t.line, t.col);
        case T_LBRACK: return parse_structure_pattern(p, N_LIST, T_RBRACK);
        case T_LPAREN: return parse_structure_pattern(p, N_OBJECT, T_RPAREN);
        case T_LBRACE: advance(p); return parse_function(p, t);
        default: error_at(p, t, "expected a value"); return NULL;
    }
}

static int is_type_name(Node* type, char const* name)
{
    return type && type->kind == N_TNAME && type->count == 0 && strcmp(type->text, name) == 0;
}

// name:type=value, every part optional; "p..." when allowed (inside lists and objects)
static Node* parse_item(Parser* p, int allow_repeat)
{
    Token t = peek(p);
    Node* item = node_new(N_ITEM, t.line, t.col);

    switch (t.kind)
    {
        case T_ID:
            if (text_is(t, "true") || text_is(t, "false"))
            {
                item->b = parse_literal(p);
                break;
            }
            advance(p);
            item->text = token_node(N_NAME, t)->text;
            // tree<t>:type = ... : generic parameters
            if (at_generic_params(p))
            {
                item->params = node_new(N_SEQ, t.line, t.col);
                expect_char(p, '<');
                while (!at_char(p, '>'))
                    node_add(item->params, token_node(N_TNAME, expect(p, T_ID)));
                expect_char(p, '>');
            }
            break;
        case T_QNAME:       // 'fact : type = value
        case T_SYM:         // an operator as the name of a definition: (#vec ...) (#vec ...) + => ...
            advance(p);
            item->text = token_node(N_NAME, t)->text;
            break;
        case T_UNDERSCORE:
            advance(p);
            item->text = "_";
            break;
        case T_COLON:
        case T_EQ:
            break;
        case T_NUMBER:
        case T_STRING:
        case T_TAG:
        case T_LBRACK:
        case T_LPAREN:
        case T_LBRACE:
            item->b = parse_value(p);
            break;
        default:
            error_at(p, t, "expected a pattern");
    }

    // A bare literal or structure is the value already: no type or value after it
    if (!item->b)
    {
        if (at(p, T_COLON))
        {
            advance(p);
            item->a = parse_type(p);
        }
        if (at(p, T_EQ))
        {
            advance(p);
            // An alias (name:type = T) has a type as its value
            item->b = is_type_name(item->a, "type") ? parse_type(p) : parse_value(p);
        }
        if (!item->text && !item->a && !item->b)
            error_at(p, peek(p), "expected a name, a type or a value");
    }

    if (allow_repeat && at(p, T_ELLIPSIS))
    {
        Token dots = advance(p);
        Node* repeat = node_new(N_REPEAT, dots.line, dots.col);
        repeat->a = item;
        return repeat;
    }
    return item;
}

// --- Types ------------------------------------------------------------------

static Node* parse_type_seq_until(Parser* p, TokKind close_kind, char close_char)
{
    Token t = peek(p);
    Node* seq = node_new(N_SEQ, t.line, t.col);
    for (;;)
    {
        if (close_char ? at_char(p, close_char) : at(p, close_kind))
            return seq;
        node_add(seq, parse_type(p));
    }
}

static Node* parse_type_primary(Parser* p)
{
    Token t = peek(p);
    Node* lit = parse_literal(p);
    if (lit)
    {
        Node* n = node_new(N_TLITERAL, t.line, t.col);
        n->a = lit;
        return n;
    }
    switch (t.kind)
    {
        case T_ID:
        {
            advance(p);
            Node* n = token_node(N_TNAME, t);
            if (at_char(p, '<'))
            {      // tree<number>
                expect_char(p, '<');
                while (!at_char(p, '>'))
                    node_add(n, parse_type(p));
                expect_char(p, '>');
            }
            return n;
        }
        case T_UNDERSCORE:
            advance(p);
            return token_node(N_TNAME, t);
        case T_LBRACK:
        {                // [number...], [t u], []
            advance(p);
            Node* n = node_new(N_TLIST, t.line, t.col);
            while (!at(p, T_RBRACK))
            {
                Node* type = parse_type(p);
                if (at(p, T_ELLIPSIS))
                {
                    Token dots = advance(p);
                    Node* repeat = node_new(N_REPEAT, dots.line, dots.col);
                    repeat->a = type;
                    type = repeat;
                }
                node_add(n, type);
            }
            advance(p);
            return n;
        }
        case T_LPAREN:
        {                // (x:number y:number), (#circle r:number)
            Node* n = parse_structure_pattern(p, N_TOBJECT, T_RPAREN);
            return n;
        }
        case T_LBRACE:
        {                // {number => number}
            advance(p);
            Node* n = node_new(N_TFUNC, t.line, t.col);
            n->a = parse_type_seq_until(p, T_ARROW, 0);
            expect(p, T_ARROW);
            n->b = parse_type_seq_until(p, T_RBRACE, 0);
            expect(p, T_RBRACE);
            return n;
        }
        case T_SYM:
            if (t.start[0] == '<')
            {    // <u t>, <>
                expect_char(p, '<');
                Node* n = node_new(N_TGROUP, t.line, t.col);
                while (!at_char(p, '>'))
                    node_add(n, parse_type(p));
                expect_char(p, '>');
                return n;
            }
            break;
        default:
            break;
    }
    error_at(p, t, "expected a type");
    return NULL;
}

static Node* parse_type(Parser* p)
{
    Node* first = parse_type_primary(p);
    if (!at(p, T_BAR))
        return first;
    Node* u = node_new(N_TUNION, first->line, first->col);
    node_add(u, first);
    while (at(p, T_BAR))
    {
        advance(p);
        node_add(u, parse_type_primary(p));
    }
    return u;
}

// --- Bodies -----------------------------------------------------------------

// Code until ";" (or "}" too, inside a function literal)
static Node* parse_body(Parser* p, int in_function)
{
    Token t = peek(p);
    Node* seq = node_new(N_SEQ, t.line, t.col);
    while (!at(p, T_SEMI) && !(in_function && at(p, T_RBRACE)))
        node_add(seq, parse_expr(p));
    return seq;
}

// After "{": clauses (patterns => body ; ...) if there is a "=>", otherwise a block with no inputs
static Node* parse_function(Parser* p, Token open)
{
    if (!brace_has_arrow(p))
    {
        Node* block = node_new(N_BLOCK, open.line, open.col);
        while (!at(p, T_RBRACE))
            node_add(block, parse_expr(p));
        advance(p);
        return block;
    }
    Node* fn = node_new(N_FUNC, open.line, open.col);
    for (;;)
    {
        Token start = peek(p);
        Node* clause = node_new(N_FCLAUSE, start.line, start.col);
        clause->a = node_new(N_SEQ, start.line, start.col);
        while (!at(p, T_ARROW))
        {
            if (at(p, T_SEMI) || at(p, T_RBRACE))
                error_at(p, peek(p), "every clause of a function with several clauses needs '=>'");
            node_add(clause->a, parse_item(p, 0));
        }
        advance(p);
        clause->b = parse_body(p, 1);
        node_add(fn, clause);
        if (at(p, T_SEMI))
            advance(p);
        if (at(p, T_RBRACE))
            break;
    }
    advance(p);
    return fn;
}

static Node* parse_expr(Parser* p)
{
    Token t = peek(p);
    Node* lit = parse_literal(p);
    if (lit)
        return lit;

    switch (t.kind)
    {
        case T_SYM:
            if (text_is(t, "->"))
            {     // -> p  or  -> <p q ...>: patterns, binding values from the stack
                advance(p);
                Node* n = node_new(N_BIND, t.line, t.col);
                if (at_char(p, '<'))
                {
                    expect_char(p, '<');
                    if (at_char(p, '>')) error_at(p, peek(p), "-> needs a pattern");
                    while (!at_char(p, '>'))
                    {
                        if (at(p, T_SEMI) || at(p, T_EOF)) error_at(p, peek(p), "expected '>'");
                        node_add(n, parse_item(p, 0));
                    }
                    expect_char(p, '>');
                }
                else
                {
                    node_add(n, parse_item(p, 0));
                }
                return n;
            }
            advance(p);
            return token_node(N_NAME, t);
        case T_ID:
            advance(p);
            return token_node(N_NAME, t);
        case T_DOT:
            advance(p);
            return token_node(N_NAME, t);
        case T_ACCESS:
            advance(p);
            return token_node(N_ACCESS, t);
        case T_ELLIPSIS:
            advance(p);
            return node_new(N_SPREAD, t.line, t.col);
        case T_LBRACK:
        {                // list builder
            advance(p);
            Node* n = node_new(N_LIST, t.line, t.col);
            while (!at(p, T_RBRACK))
                node_add(n, parse_expr(p));
            advance(p);
            return n;
        }
        case T_LPAREN:
        {                // object builder: key= code, until the next key=, name... or ")"
            advance(p);
            Node* n = node_new(N_OBJECT, t.line, t.col);
            Node* field = NULL;
            while (!at(p, T_RPAREN))
            {
                if (at(p, T_ID) && peek_at(p, 1).kind == T_EQ)
                {
                    Token key = advance(p);
                    advance(p);
                    field = token_node(N_FIELD, key);
                    node_add(n, field);
                }
                else if (at(p, T_ID) && peek_at(p, 1).kind == T_ELLIPSIS)
                {
                    // name... spreads an object, anywhere, and ends the current field
                    Token name = advance(p);
                    Token dots = advance(p);
                    Node* spread = node_new(N_SPREAD, dots.line, dots.col);
                    spread->a = token_node(N_NAME, name);
                    node_add(n, spread);
                    field = NULL;
                }
                else if (field)
                {
                    node_add(field, parse_expr(p));
                }
                else
                {
                    node_add(n, parse_expr(p));     // before any key: a tag
                }
            }
            advance(p);
            return n;
        }
        case T_LBRACE:
            advance(p);
            return parse_function(p, t);
        case T_COLON:
        {                 // :type=value, a typed anonymous literal
            advance(p);
            Node* n = node_new(N_TYPED, t.line, t.col);
            n->a = parse_type(p);
            expect(p, T_EQ);
            n->b = parse_value(p);
            return n;
        }
        default:
            error_at(p, t, "expected code");
            return NULL;
    }
}

// --- Top level --------------------------------------------------------------

// head => body ;   or   head ;
static Node* parse_toplevel(Parser* p)
{
    Token start = peek(p);
    Node* head = node_new(N_SEQ, start.line, start.col);
    while (!at(p, T_ARROW) && !at(p, T_SEMI))
    {
        if (at(p, T_EOF))
            error_at(p, peek(p), "expected '=>' or ';'");
        node_add(head, parse_item(p, 0));
    }
    if (head->count == 0)
        error_at(p, peek(p), "expected a definition");

    if (at(p, T_SEMI))
    {
        advance(p);
        Node* decl = node_new(N_DECL, start.line, start.col);
        decl->a = head;
        return decl;
    }
    advance(p);
    Node* clause = node_new(N_CLAUSE, start.line, start.col);
    clause->a = head;
    clause->b = parse_body(p, 0);
    expect(p, T_SEMI);
    return clause;
}

Node* parse_program(char const* src)
{
    Parser p;
    lexer_init(&p.lx, src);
    p.count = 0;
    if (setjmp(p.fail))
        return NULL;
    Node* program = node_new(N_PROGRAM, 1, 1);
    while (!at(&p, T_EOF))
        node_add(program, parse_toplevel(&p));
    return program;
}
