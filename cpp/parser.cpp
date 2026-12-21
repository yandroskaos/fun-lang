// LL recursive-descent parser for the redesigned fun.
//
// One token of lookahead almost everywhere; two in object builders, to tell a key ("v= ...") or an object
// spread ("rest...") from code. Two places look further, with a copy of the lexer, and never consume anything:
//   - "{" in a body: is there a "=>" before the matching "}"? Then it's a function with clauses,
//     otherwise a block of code with no inputs (the cover grammar decision).
//   - a name in a head followed by "<": generic parameters (tree<t>:type) or an operator named "<"?
// In types, a token that starts with ">" or "<" is split (as C++11 does for ">>"): the parser takes
// one character and the lexer restarts right after it, so "swap:<u t>=>" and "tree<maybe<t>>" work.

#include "parser.hpp"

#include <array>
#include <format>
#include <stdexcept>

#include "lexer.hpp"

namespace fun {

namespace {

struct SyntaxError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

NodePtr node(NodeKind kind, int line, int col) { return std::make_unique<Node>(kind, line, col); }
NodePtr node(NodeKind kind, const Token &t) { return node(kind, t.line, t.col); }
NodePtr token_node(NodeKind kind, const Token &t) {
    return std::make_unique<Node>(kind, t.line, t.col, std::string(t.text));
}

bool is_type_name(const Node *type, std::string_view name) {
    return type && type->kind == NodeKind::TName && type->kids.empty() && type->text == name;
}

class Parser {
public:
    explicit Parser(std::string_view src) : src_(src), lexer_(src) {}

    NodePtr program() {
        auto program = node(NodeKind::Program, 1, 1);
        while (!at(Tok::Eof))
            program->add(toplevel());
        return program;
    }

private:
    std::string_view src_;
    Lexer lexer_;
    std::array<Token, 2> la_{};   // lookahead
    int count_ = 0;               // tokens in la_

    // --- Tokens ----------------------------------------------------------------

    Token peek(int i = 0) {
        while (count_ <= i)
            la_[count_++] = lexer_.next();
        return la_[i];
    }

    bool at(Tok kind) { return peek().kind == kind; }

    Token advance() {
        Token t = peek();
        la_[0] = la_[1];
        count_--;
        return t;
    }

    [[noreturn]] void fail(const Token &t, std::string_view message) {
        auto text = std::format("line {}, column {}: Syntax error: ", t.line, t.col);
        if (t.kind == Tok::Error) {
            text += t.error;
        } else {
            text += message;
            text += t.kind == Tok::Eof ? std::string(", found the end of the file")
                                       : std::format(", found '{}'", t.text);
        }
        throw SyntaxError(text);
    }

    Token expect(Tok kind) {
        if (!at(kind))
            fail(peek(), std::format("expected {}", describe(kind)));
        return advance();
    }

    // In types: does the next token start with c ('<' or '>')?
    bool at_char(char c) { return peek().starts_with(c); }

    // In types: take one '<' or '>' from the next token, splitting it if it is longer (">=>", ">>", "<>")
    void expect_char(char c) {
        const Token t = peek();
        if (!t.starts_with(c))
            fail(t, std::format("expected '{}'", c));
        if (t.text.size() == 1) {
            advance();
            return;
        }
        // A symbol run never spans lines: restart the lexer one character in, and forget the lookahead
        lexer_.restart(t.pos + 1, t.line, t.col + 1);
        count_ = 0;
    }

    // --- Looking further, with a copy of the lexer ---------------------------------

    Lexer lexer_at(std::size_t pos, int line, int col) const {
        Lexer lx(src_);
        lx.restart(pos, line, col);
        return lx;
    }

    // After "{": is there a "=>" at this level before the "}" (or ";") that ends it?
    bool brace_has_arrow() {
        const Token first = peek();
        Lexer lx = lexer_at(first.pos, first.line, first.col);
        int depth = 0;
        for (;;) {
            switch (lx.next().kind) {
                case Tok::LBrack: case Tok::LParen: case Tok::LBrace:
                    depth++;
                    break;
                case Tok::RBrack: case Tok::RParen:
                    depth--;
                    break;
                case Tok::RBrace:
                    if (depth == 0) return false;
                    depth--;
                    break;
                case Tok::Semi:
                    if (depth == 0) return false;
                    break;
                case Tok::Arrow:
                    if (depth == 0) return true;
                    break;
                case Tok::Eof: case Tok::Error:
                    return false;
                default:
                    break;
            }
        }
    }

    // At a "<" after a name in a head: is it "<names> :" (generic parameters), rather than an operator named "<"?
    bool at_generic_params() {
        const Token lt = peek();
        if (!lt.starts_with('<'))
            return false;
        Lexer lx = lexer_at(lt.pos + 1, lt.line, lt.col + 1);
        Token t = lx.next();
        if (t.kind != Tok::Id)
            return false;
        while (t.kind == Tok::Id)
            t = lx.next();
        if (!t.starts_with('>'))
            return false;
        lx.restart(t.pos + 1, t.line, t.col + 1);
        return lx.next().kind == Tok::Colon;
    }

    // --- Grammar ---------------------------------------------------------------

    // Literals shared by patterns, values, types and bodies; null if the token isn't one
    NodePtr literal() {
        const Token t = peek();
        switch (t.kind) {
            case Tok::Number: advance(); return token_node(NodeKind::Number, t);
            case Tok::String: advance(); return token_node(NodeKind::String, t);
            case Tok::Tag:    advance(); return token_node(NodeKind::Tag, t);
            case Tok::QName:  advance(); return token_node(NodeKind::QName, t);
            case Tok::Id:
                if (t.text == "true" || t.text == "false") {
                    advance();
                    return token_node(NodeKind::Bool, t);
                }
                return nullptr;
            default:
                return nullptr;
        }
    }

    // --- Patterns: [items] and (items) ------------------------------------------

    NodePtr structure_pattern(NodeKind kind, Tok close) {
        auto n = node(kind, advance());
        while (!at(close))
            n->add(item(true));
        advance();
        return n;
    }

    // The value of an item, after "=" (or a bare literal or structure)
    NodePtr value() {
        const Token t = peek();
        if (auto lit = literal())
            return lit;
        switch (t.kind) {
            case Tok::Id:         advance(); return token_node(NodeKind::Name, t);   // (x=p): renames
            case Tok::Underscore: advance(); return node(NodeKind::Any, t);
            case Tok::LBrack:     return structure_pattern(NodeKind::List, Tok::RBrack);
            case Tok::LParen:     return structure_pattern(NodeKind::Object, Tok::RParen);
            case Tok::LBrace:     advance(); return function(t);
            default:              fail(t, "expected a value");
        }
    }

    // name:type=value, every part optional; "p..." when allowed (inside lists and objects)
    NodePtr item(bool allow_repeat) {
        const Token t = peek();
        auto item = node(NodeKind::Item, t);

        switch (t.kind) {
            case Tok::Id:
                if (t.text == "true" || t.text == "false") {
                    item->b = literal();
                    break;
                }
                advance();
                item->text = t.text;
                // tree<t>:type = ... : generic parameters
                if (at_generic_params()) {
                    item->params = node(NodeKind::Seq, t);
                    expect_char('<');
                    while (!at_char('>'))
                        item->params->add(token_node(NodeKind::TName, expect(Tok::Id)));
                    expect_char('>');
                }
                break;
            case Tok::QName:     // 'fact : type = value
            case Tok::Sym:       // an operator as the name of a definition: (#vec ...) (#vec ...) + => ...
                advance();
                item->text = t.text;
                break;
            case Tok::Underscore:
                advance();
                item->text = "_";
                break;
            case Tok::Colon:
            case Tok::Eq:
                break;
            case Tok::Number: case Tok::String: case Tok::Tag:
            case Tok::LBrack: case Tok::LParen: case Tok::LBrace:
                item->b = value();
                break;
            default:
                fail(t, "expected a pattern");
        }

        // A bare literal or structure is the value already: no type or value after it
        if (!item->b) {
            if (at(Tok::Colon)) {
                advance();
                item->a = type();
            }
            if (at(Tok::Eq)) {
                advance();
                // An alias (name:type = T) has a type as its value
                item->b = is_type_name(item->a.get(), "type") ? type() : value();
            }
            if (item->text.empty() && !item->a && !item->b)
                fail(peek(), "expected a name, a type or a value");
        }

        if (allow_repeat && at(Tok::Ellipsis)) {
            auto repeat = node(NodeKind::Repeat, advance());
            repeat->a = std::move(item);
            return repeat;
        }
        return item;
    }

    // --- Types -----------------------------------------------------------------

    NodePtr type_seq_until(Tok close) {
        auto seq = node(NodeKind::Seq, peek());
        while (!at(close))
            seq->add(type());
        return seq;
    }

    // Type arguments or parameters between '<' and '>', with the split rule
    void type_group(Node &into) {
        expect_char('<');
        while (!at_char('>'))
            into.add(type());
        expect_char('>');
    }

    NodePtr type_primary() {
        const Token t = peek();
        if (auto lit = literal()) {
            auto n = node(NodeKind::TLiteral, t);
            n->a = std::move(lit);
            return n;
        }
        switch (t.kind) {
            case Tok::Id: {                 // number, tree<number>
                advance();
                auto n = token_node(NodeKind::TName, t);
                if (at_char('<'))
                    type_group(*n);
                return n;
            }
            case Tok::Underscore:
                advance();
                return token_node(NodeKind::TName, t);
            case Tok::LBrack: {             // [number...], [t u], []
                advance();
                auto n = node(NodeKind::TList, t);
                while (!at(Tok::RBrack)) {
                    auto element = type();
                    if (at(Tok::Ellipsis)) {
                        auto repeat = node(NodeKind::Repeat, advance());
                        repeat->a = std::move(element);
                        element = std::move(repeat);
                    }
                    n->add(std::move(element));
                }
                advance();
                return n;
            }
            case Tok::LParen:               // (x:number y:number), (#circle r:number)
                return structure_pattern(NodeKind::TObject, Tok::RParen);
            case Tok::LBrace: {             // {number => number}
                advance();
                auto n = node(NodeKind::TFunc, t);
                n->a = type_seq_until(Tok::Arrow);
                expect(Tok::Arrow);
                n->b = type_seq_until(Tok::RBrace);
                expect(Tok::RBrace);
                return n;
            }
            case Tok::Sym:
                if (t.starts_with('<')) {   // <u t>, <>
                    auto n = node(NodeKind::TGroup, t);
                    type_group(*n);
                    return n;
                }
                break;
            default:
                break;
        }
        fail(t, "expected a type");
    }

    NodePtr type() {
        auto first = type_primary();
        if (!at(Tok::Bar))
            return first;
        auto u = node(NodeKind::TUnion, first->line, first->col);
        u->add(std::move(first));
        while (at(Tok::Bar)) {
            advance();
            u->add(type_primary());
        }
        return u;
    }

    // --- Bodies ----------------------------------------------------------------

    // Code until ";" (or "}" too, inside a function literal)
    NodePtr body(bool in_function) {
        auto seq = node(NodeKind::Seq, peek());
        while (!at(Tok::Semi) && !(in_function && at(Tok::RBrace)))
            seq->add(expr());
        return seq;
    }

    // After "{": clauses (patterns => body ; ...) if there is a "=>", otherwise a block with no inputs
    NodePtr function(const Token &open) {
        if (!brace_has_arrow()) {
            auto block = node(NodeKind::Block, open);
            while (!at(Tok::RBrace))
                block->add(expr());
            advance();
            return block;
        }
        auto fn = node(NodeKind::Func, open);
        for (;;) {
            const Token start = peek();
            auto clause = node(NodeKind::FClause, start);
            clause->a = node(NodeKind::Seq, start);
            while (!at(Tok::Arrow)) {
                if (at(Tok::Semi) || at(Tok::RBrace))
                    fail(peek(), "every clause of a function with several clauses needs '=>'");
                clause->a->add(item(false));
            }
            advance();
            clause->b = body(true);
            fn->add(std::move(clause));
            if (at(Tok::Semi))
                advance();
            if (at(Tok::RBrace))
                break;
        }
        advance();
        return fn;
    }

    // An object builder: key= code, until the next key=, name... or ")"
    NodePtr object_builder(const Token &open) {
        auto n = node(NodeKind::Object, open);
        Node *field = nullptr;
        while (!at(Tok::RParen)) {
            if (at(Tok::Id) && peek(1).kind == Tok::Eq) {
                const Token key = advance();
                advance();
                field = n->add(token_node(NodeKind::Field, key));
            } else if (at(Tok::Id) && peek(1).kind == Tok::Ellipsis) {
                // name... spreads an object, anywhere, and ends the current field
                const Token name = advance();
                auto spread = node(NodeKind::Spread, advance());
                spread->a = token_node(NodeKind::Name, name);
                n->add(std::move(spread));
                field = nullptr;
            } else if (field) {
                field->add(expr());
            } else {
                n->add(expr());     // before any key: a tag
            }
        }
        advance();
        return n;
    }

    NodePtr expr() {
        const Token t = peek();
        if (auto lit = literal())
            return lit;

        switch (t.kind) {
            case Tok::Id:
            case Tok::Sym:
            case Tok::Dot:
                advance();
                return token_node(NodeKind::Name, t);
            case Tok::Access:
                advance();
                return token_node(NodeKind::Access, t);
            case Tok::Ellipsis:
                advance();
                return node(NodeKind::Spread, t);
            case Tok::LBrack: {             // list builder
                advance();
                auto n = node(NodeKind::List, t);
                while (!at(Tok::RBrack))
                    n->add(expr());
                advance();
                return n;
            }
            case Tok::LParen:
                advance();
                return object_builder(t);
            case Tok::LBrace:
                advance();
                return function(t);
            case Tok::Colon: {              // :type=value, a typed anonymous literal
                advance();
                auto n = node(NodeKind::Typed, t);
                n->a = type();
                expect(Tok::Eq);
                n->b = value();
                return n;
            }
            default:
                fail(t, "expected code");
        }
    }

    // --- Top level ---------------------------------------------------------------

    // head => body ;   or   head ;
    NodePtr toplevel() {
        const Token start = peek();
        auto head = node(NodeKind::Seq, start);
        while (!at(Tok::Arrow) && !at(Tok::Semi)) {
            if (at(Tok::Eof))
                fail(peek(), "expected '=>' or ';'");
            head->add(item(false));
        }
        if (head->kids.empty())
            fail(peek(), "expected a definition");

        if (at(Tok::Semi)) {
            advance();
            auto decl = node(NodeKind::Decl, start);
            decl->a = std::move(head);
            return decl;
        }
        advance();
        auto clause = node(NodeKind::Clause, start);
        clause->a = std::move(head);
        clause->b = body(false);
        expect(Tok::Semi);
        return clause;
    }
};

}  // namespace

std::expected<NodePtr, std::string> parse_program(std::string_view src) {
    try {
        return Parser(src).program();
    } catch (const SyntaxError &e) {
        return std::unexpected(e.what());
    }
}

}  // namespace fun
