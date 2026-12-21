// LL recursive-descent parser for the redesigned fun: a port of c/parser.c and cpp/parser.cpp,
// printing the same syntax tree.
//
// One token of lookahead almost everywhere; two in object builders, to tell a key ("v= ...") or an object
// spread ("rest...") from code. Two places look further, with a copy of the lexer, and never consume anything:
//   - "{" in a body: is there a "=>" before the matching "}"? Then it's a function with clauses,
//     otherwise a block of code with no inputs (the cover grammar decision).
//   - a name in a head followed by "<": generic parameters (tree<t>:type) or an operator named "<"?
// In types, a token that starts with ">" or "<" is split (as C++11 does for ">>"): the parser takes
// one character and the lexer restarts right after it, so "swap:<u t>=>" and "tree<maybe<t>>" work.

const { Lexer, describe } = require("./lexer")

class SyntaxError extends Error {
    constructor(message, line, col) {
        super(message)
        this.line = line
        this.col = col
    }
}

const node = (kind, t, text = null) => ({ kind, text, line: t.line, col: t.col, a: null, b: null, kids: [], params: null })
const tokenNode = (kind, t) => node(kind, t, t.text)
const startsWith = (t, c) => t.kind === "sym" && t.text[0] === c
const isTypeName = (type, name) => type && type.kind === "TName" && type.kids.length === 0 && type.text === name

class Parser {
    constructor(src) {
        this.src = src
        this.lexer = new Lexer(src)
        this.la = []
    }

    // --- Tokens ------------------------------------------------------------------

    peek(i = 0) {
        while (this.la.length <= i) this.la.push(this.lexer.next())
        return this.la[i]
    }

    at(kind) { return this.peek().kind === kind }

    advance() {
        const t = this.peek()
        this.la.shift()
        return t
    }

    fail(t, message) {
        let text = `line ${t.line}, column ${t.col}: Syntax error: `
        if (t.kind === "error") text += t.error
        else text += message + (t.kind === "eof" ? ", found the end of the file" : `, found '${t.text}'`)
        throw new SyntaxError(text, t.line, t.col)
    }

    expect(kind) {
        if (!this.at(kind)) this.fail(this.peek(), `expected ${describe(kind)}`)
        return this.advance()
    }

    atChar(c) { return startsWith(this.peek(), c) }

    // In types: take one '<' or '>' from the next token, splitting it if it is longer (">=>", ">>", "<>")
    expectChar(c) {
        const t = this.peek()
        if (!startsWith(t, c)) this.fail(t, `expected '${c}'`)
        if (t.text.length === 1) {
            this.advance()
            return
        }
        // A symbol run never spans lines: restart the lexer one character in, and forget the lookahead
        this.lexer.restart(t.pos + 1, t.line, t.col + 1)
        this.la = []
    }

    // --- Looking further, with a copy of the lexer ---------------------------------

    lexerAt(pos, line, col) { return new Lexer(this.src, pos, line, col) }

    // After "{": is there a "=>" at this level before the "}" (or ";") that ends it?
    braceHasArrow() {
        const first = this.peek()
        const lx = this.lexerAt(first.pos, first.line, first.col)
        let depth = 0
        for (;;) {
            switch (lx.next().kind) {
                case "lbrack": case "lparen": case "lbrace": depth++; break
                case "rbrack": case "rparen": depth--; break
                case "rbrace":
                    if (depth === 0) return false
                    depth--
                    break
                case "semi": if (depth === 0) return false; break
                case "arrow": if (depth === 0) return true; break
                case "eof": case "error": return false
            }
        }
    }

    // At a "<" after a name in a head: is it "<names> :" (generic parameters), rather than an operator named "<"?
    atGenericParams() {
        const lt = this.peek()
        if (!startsWith(lt, "<")) return false
        const lx = this.lexerAt(lt.pos + 1, lt.line, lt.col + 1)
        let t = lx.next()
        if (t.kind !== "id") return false
        while (t.kind === "id") t = lx.next()
        if (!startsWith(t, ">")) return false
        lx.restart(t.pos + 1, t.line, t.col + 1)
        return lx.next().kind === "colon"
    }

    // --- Grammar ---------------------------------------------------------------

    // Literals shared by patterns, values, types and bodies; null if the token isn't one
    literal() {
        const t = this.peek()
        switch (t.kind) {
            case "number": this.advance(); return tokenNode("Number", t)
            case "string": this.advance(); return tokenNode("String", t)
            case "tag": this.advance(); return tokenNode("Tag", t)
            case "qname": this.advance(); return tokenNode("QName", t)
            case "id":
                if (t.text === "true" || t.text === "false") {
                    this.advance()
                    return tokenNode("Bool", t)
                }
                return null
            default:
                return null
        }
    }

    // --- Patterns: [items] and (items) ------------------------------------------

    structurePattern(kind, close) {
        const n = node(kind, this.advance())
        while (!this.at(close)) n.kids.push(this.item(true))
        this.advance()
        return n
    }

    // The value of an item, after "=" (or a bare literal or structure)
    value() {
        const t = this.peek()
        const lit = this.literal()
        if (lit) return lit
        switch (t.kind) {
            case "id": this.advance(); return tokenNode("Name", t)      // (x=p): renames
            case "underscore": this.advance(); return node("Any", t)
            case "lbrack": return this.structurePattern("List", "rbrack")
            case "lparen": return this.structurePattern("Object", "rparen")
            case "lbrace": this.advance(); return this.func(t)
            default: this.fail(t, "expected a value")
        }
    }

    // name:type=value, every part optional; "p..." when allowed (inside lists and objects)
    item(allowRepeat) {
        const t = this.peek()
        const item = node("Item", t)

        switch (t.kind) {
            case "id":
                if (t.text === "true" || t.text === "false") {
                    item.b = this.literal()
                    break
                }
                this.advance()
                item.text = t.text
                // tree<t>:type = ... : generic parameters
                if (this.atGenericParams()) {
                    item.params = node("Seq", t)
                    this.expectChar("<")
                    while (!this.atChar(">")) item.params.kids.push(tokenNode("TName", this.expect("id")))
                    this.expectChar(">")
                }
                break
            case "qname":     // 'fact : type = value
            case "sym":       // an operator as the name of a definition: (#vec ...) (#vec ...) + => ...
                this.advance()
                item.text = t.text
                break
            case "underscore":
                this.advance()
                item.text = "_"
                break
            case "colon":
            case "eq":
                break
            case "number": case "string": case "tag":
            case "lbrack": case "lparen": case "lbrace":
                item.b = this.value()
                break
            default:
                this.fail(t, "expected a pattern")
        }

        // A bare literal or structure is the value already: no type or value after it
        if (!item.b) {
            if (this.at("colon")) {
                this.advance()
                item.a = this.type()
            }
            if (this.at("eq")) {
                this.advance()
                // An alias (name:type = T) has a type as its value
                item.b = isTypeName(item.a, "type") ? this.type() : this.value()
            }
            if (!item.text && !item.a && !item.b) this.fail(this.peek(), "expected a name, a type or a value")
        }

        if (allowRepeat && this.at("ellipsis")) {
            const repeat = node("Repeat", this.advance())
            repeat.a = item
            return repeat
        }
        return item
    }

    // --- Types -----------------------------------------------------------------

    typeSeqUntil(close) {
        const seq = node("Seq", this.peek())
        while (!this.at(close)) seq.kids.push(this.type())
        return seq
    }

    // Type arguments or parameters between '<' and '>', with the split rule
    typeGroup(into) {
        this.expectChar("<")
        while (!this.atChar(">")) into.kids.push(this.type())
        this.expectChar(">")
    }

    typePrimary() {
        const t = this.peek()
        const lit = this.literal()
        if (lit) {
            const n = node("TLiteral", t)
            n.a = lit
            return n
        }
        switch (t.kind) {
            case "id": {                 // number, tree<number>
                this.advance()
                const n = tokenNode("TName", t)
                if (this.atChar("<")) this.typeGroup(n)
                return n
            }
            case "underscore":
                this.advance()
                return tokenNode("TName", t)
            case "lbrack": {             // [number...], [t u], []
                this.advance()
                const n = node("TList", t)
                while (!this.at("rbrack")) {
                    let element = this.type()
                    if (this.at("ellipsis")) {
                        const repeat = node("Repeat", this.advance())
                        repeat.a = element
                        element = repeat
                    }
                    n.kids.push(element)
                }
                this.advance()
                return n
            }
            case "lparen":               // (x:number y:number), (#circle r:number)
                return this.structurePattern("TObject", "rparen")
            case "lbrace": {             // {number => number}
                this.advance()
                const n = node("TFunc", t)
                n.a = this.typeSeqUntil("arrow")
                this.expect("arrow")
                n.b = this.typeSeqUntil("rbrace")
                this.expect("rbrace")
                return n
            }
            case "sym":
                if (startsWith(t, "<")) {   // <u t>, <>
                    const n = node("TGroup", t)
                    this.typeGroup(n)
                    return n
                }
                break
        }
        this.fail(t, "expected a type")
    }

    type() {
        const first = this.typePrimary()
        if (!this.at("bar")) return first
        const u = node("TUnion", first)
        u.kids.push(first)
        while (this.at("bar")) {
            this.advance()
            u.kids.push(this.typePrimary())
        }
        return u
    }

    // --- Bodies ----------------------------------------------------------------

    // Code until ";" (or "}" too, inside a function literal)
    body(inFunction) {
        const seq = node("Seq", this.peek())
        while (!this.at("semi") && !(inFunction && this.at("rbrace"))) seq.kids.push(this.expr())
        return seq
    }

    // After "{": clauses (patterns => body ; ...) if there is a "=>", otherwise a block with no inputs
    func(open) {
        if (!this.braceHasArrow()) {
            const block = node("Block", open)
            while (!this.at("rbrace")) block.kids.push(this.expr())
            this.advance()
            return block
        }
        const fn = node("Func", open)
        for (;;) {
            const start = this.peek()
            const clause = node("FClause", start)
            clause.a = node("Seq", start)
            while (!this.at("arrow")) {
                if (this.at("semi") || this.at("rbrace"))
                    this.fail(this.peek(), "every clause of a function with several clauses needs '=>'")
                clause.a.kids.push(this.item(false))
            }
            this.advance()
            clause.b = this.body(true)
            fn.kids.push(clause)
            if (this.at("semi")) this.advance()
            if (this.at("rbrace")) break
        }
        this.advance()
        return fn
    }

    // An object builder: key= code, until the next key=, name... or ")"
    objectBuilder(open) {
        const n = node("Object", open)
        let field = null
        while (!this.at("rparen")) {
            if (this.at("id") && this.peek(1).kind === "eq") {
                const key = this.advance()
                this.advance()
                field = tokenNode("Field", key)
                n.kids.push(field)
            } else if (this.at("id") && this.peek(1).kind === "ellipsis") {
                // name... spreads an object, anywhere, and ends the current field
                const name = this.advance()
                const spread = node("Spread", this.advance())
                spread.a = tokenNode("Name", name)
                n.kids.push(spread)
                field = null
            } else if (field) {
                field.kids.push(this.expr())
            } else {
                n.kids.push(this.expr())     // before any key: a tag, or code leaving an object to spread
            }
        }
        this.advance()
        return n
    }

    expr() {
        const t = this.peek()
        const lit = this.literal()
        if (lit) return lit

        switch (t.kind) {
            case "id": case "sym": case "dot":
                this.advance()
                return tokenNode("Name", t)
            case "access":
                this.advance()
                return tokenNode("Access", t)
            case "ellipsis":
                this.advance()
                return node("Spread", t)
            case "lbrack": {             // list builder
                this.advance()
                const n = node("List", t)
                while (!this.at("rbrack")) n.kids.push(this.expr())
                this.advance()
                return n
            }
            case "lparen":
                this.advance()
                return this.objectBuilder(t)
            case "lbrace":
                this.advance()
                return this.func(t)
            case "colon": {              // :type=value, a typed anonymous literal
                this.advance()
                const n = node("Typed", t)
                n.a = this.type()
                this.expect("eq")
                n.b = this.value()
                return n
            }
            default:
                this.fail(t, "expected code")
        }
    }

    // --- Top level ---------------------------------------------------------------

    // head => body ;   or   head ;
    toplevel() {
        const start = this.peek()
        const head = node("Seq", start)
        while (!this.at("arrow") && !this.at("semi")) {
            if (this.at("eof")) this.fail(this.peek(), "expected '=>' or ';'")
            head.kids.push(this.item(false))
        }
        if (head.kids.length === 0) this.fail(this.peek(), "expected a definition")

        if (this.at("semi")) {
            this.advance()
            const decl = node("Decl", start)
            decl.a = head
            return decl
        }
        this.advance()
        const clause = node("Clause", start)
        clause.a = head
        clause.b = this.body(false)
        this.expect("semi")
        return clause
    }

    program() {
        const program = node("Program", { line: 1, col: 1 })
        while (!this.at("eof")) program.kids.push(this.toplevel())
        return program
    }
}

const parse = src => new Parser(src).program()

// --- Printing, the same S-expressions as the C and C++ parsers -----------------------

function print(n) {
    if (!n) return "nil"
    const kids = () => n.kids.map(k => " " + print(k)).join("")
    const list = label => `(${label}${kids()})`
    const arrow = label => `(${label}${print(n.a)} => ${print(n.b)})`
    switch (n.kind) {
        case "Program": return n.kids.map(k => print(k) + "\n").join("")
        case "Clause": return arrow("clause ")
        case "Decl": return `(decl ${print(n.a)})`
        case "Seq": return "[" + n.kids.map(print).join(" ") + "]"
        case "Item": {
            let s = "(item"
            if (n.text) s += " " + n.text
            if (n.params) s += " <" + n.params.kids.map(k => " " + print(k)).join("") + " >"
            if (n.a) s += " :" + print(n.a)
            if (n.b) s += " =" + print(n.b)
            return s + ")"
        }
        case "Repeat": return `(... ${print(n.a)})`
        case "Name": case "QName": case "Access": case "Tag": case "Number": case "String": case "Bool":
            return n.text
        case "Any": return "_"
        case "List": return list("list")
        case "Object": return list("object")
        case "Field": return `(${n.text}=${kids()})`
        case "Spread": return n.a ? `(spread ${print(n.a)})` : "..."
        case "Func": return list("func")
        case "FClause": return arrow("")
        case "Block": return list("block")
        case "Typed": return `(typed :${print(n.a)} =${print(n.b)})`
        case "TName": return n.text + (n.kids.length ? "<" + kids() + " >" : "")
        case "TList": return list("tlist")
        case "TObject": return list("tobject")
        case "TFunc": return arrow("tfunc ")
        case "TGroup": return list("group")
        case "TUnion": return list("union")
        case "TLiteral": return print(n.a)
    }
    return "?"
}

module.exports = { parse, print, SyntaxError }
