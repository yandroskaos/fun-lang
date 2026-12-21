// Tokens of the redesigned fun. The lexer is lazy (one token at a time) and cheap to copy,
// so the parser can copy it to look ahead, or restart it in the middle of a token (the ">" split rule).

const SYMBOLS = "<>=+-*/%!&|"

const isSymbol = c => c !== undefined && c !== "" && SYMBOLS.includes(c)
const isDigit = c => c !== undefined && c >= "0" && c <= "9"
const isNameStart = c => c !== undefined && /^[A-Za-z]$/.test(c)
const isNameChar = c => c !== undefined && /^[A-Za-z0-9_]$/.test(c)

const DESCRIPTIONS = {
    eof: "the end of the file", error: "an error", number: "a number", string: "a string", id: "a name",
    qname: "a 'name", tag: "a tag", sym: "an operator", arrow: "'=>'", eq: "'='", bar: "'|'",
    lbrack: "'['", rbrack: "']'", lparen: "'('", rparen: "')'", lbrace: "'{'", rbrace: "'}'",
    colon: "':'", semi: "';'", underscore: "'_'", dot: "'.'", access: "an accessor", ellipsis: "'...'",
}

const PUNCTUATION = {
    "[": "lbrack", "]": "rbrack", "(": "lparen", ")": "rparen", "{": "lbrace", "}": "rbrace",
    ":": "colon", ";": "semi",
}

class Lexer {
    constructor(src, pos = 0, line = 1, col = 1) {
        this.src = src
        this.pos = pos
        this.line = line
        this.col = col
    }

    // Restart at a position inside an already scanned token (the token can't span lines)
    restart(pos, line, col) {
        this.pos = pos
        this.line = line
        this.col = col
    }

    at(i = 0) { return this.src[this.pos + i] }

    advance() {
        if (this.at() === "\n") {
            this.line++
            this.col = 1
        } else {
            this.col++
        }
        this.pos++
    }

    // Spaces, // comments and nested /* */ comments; returns an error message or null
    skipBlank() {
        for (;;) {
            const c = this.at()
            if (c === " " || c === "\t" || c === "\r" || c === "\n") {
                this.advance()
            } else if (c === "/" && this.at(1) === "/") {
                while (this.at() !== undefined && this.at() !== "\n") this.advance()
            } else if (c === "/" && this.at(1) === "*") {
                let depth = 0
                do {
                    if (this.at() === undefined) return "unterminated comment"
                    if (this.at() === "/" && this.at(1) === "*") {
                        depth++
                        this.advance(); this.advance()
                    } else if (this.at() === "*" && this.at(1) === "/") {
                        depth--
                        this.advance(); this.advance()
                    } else {
                        this.advance()
                    }
                } while (depth > 0)
            } else {
                return null
            }
        }
    }

    make(kind, start, line, col, error = null) {
        return { kind, text: this.src.slice(start, this.pos), pos: start, line, col, error }
    }

    next() {
        const error = this.skipBlank()
        const start = this.pos, line = this.line, col = this.col
        const c = this.at()

        if (error) return this.make("error", start, line, col, error)
        if (c === undefined) return this.make("eof", start, line, col)

        // Numbers: 12, 3.5, -1 (a "." is part of the number only when a digit follows; a "-" only when stuck to a digit)
        if (isDigit(c) || (c === "-" && isDigit(this.at(1)))) {
            if (c === "-") this.advance()
            while (isDigit(this.at())) this.advance()
            if (this.at() === "." && isDigit(this.at(1))) {
                this.advance()
                while (isDigit(this.at())) this.advance()
            }
            return this.make("number", start, line, col)
        }

        if (isNameStart(c)) {
            while (isNameChar(this.at())) this.advance()
            return this.make("id", start, line, col)
        }

        if (c === '"') {
            this.advance()
            while (this.at() !== undefined && this.at() !== '"' && this.at() !== "\n") this.advance()
            if (this.at() !== '"') return this.make("error", start, line, col, "unterminated string")
            this.advance()
            return this.make("string", start, line, col)
        }

        // #name
        if (c === "#") {
            this.advance()
            if (!isNameStart(this.at())) return this.make("error", start, line, col, "a tag needs a name after #")
            while (isNameChar(this.at())) this.advance()
            return this.make("tag", start, line, col)
        }

        // 'name, 'sym, '. and '.x
        if (c === "'") {
            this.advance()
            if (isNameStart(this.at())) {
                while (isNameChar(this.at())) this.advance()
            } else if (isSymbol(this.at())) {
                while (isSymbol(this.at())) this.advance()
            } else if (this.at() === ".") {
                this.advance()
                while (isNameChar(this.at())) this.advance()
            } else {
                return this.make("error", start, line, col, "' needs a function or operator name after it")
            }
            return this.make("qname", start, line, col)
        }

        // A run of symbols: =>, = and | are punctuation, anything else is an operator name
        if (isSymbol(c)) {
            while (isSymbol(this.at())) this.advance()
            const t = this.make("sym", start, line, col)
            if (t.text === "=>") t.kind = "arrow"
            else if (t.text === "=") t.kind = "eq"
            else if (t.text === "|") t.kind = "bar"
            return t
        }

        if (c === ".") {
            if (this.at(1) === "." && this.at(2) === ".") {
                this.advance(); this.advance(); this.advance()
                return this.make("ellipsis", start, line, col)
            }
            this.advance()
            if (isNameStart(this.at())) {      // .x
                while (isNameChar(this.at())) this.advance()
                return this.make("access", start, line, col)
            }
            return this.make("dot", start, line, col)
        }

        this.advance()
        if (PUNCTUATION[c]) return this.make(PUNCTUATION[c], start, line, col)
        if (c === "_") {
            if (isNameChar(this.at())) return this.make("error", start, line, col, "names can't start with _")
            return this.make("underscore", start, line, col)
        }
        return this.make("error", start, line, col, "unknown character")
    }
}

const describe = kind => DESCRIPTIONS[kind] || kind

module.exports = { Lexer, describe }
