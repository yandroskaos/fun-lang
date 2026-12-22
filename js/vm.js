// A VM for the redesigned fun.
//
// Loading: every definition joins its verb: clauses (head => body ;), literals ('f = {...} ;),
// native clauses ('f : {...} = (#native lib= name=) ;) and aliases (name:type = T ;).
// Signatures and result types are promises checked before running, so the VM skips them;
// types in input patterns are matchers, and the VM checks them.
//
// Running: each body is compiled to a flat list of instructions. Frames hold (code, ip, env), and a call that is
// the last instruction of its frame replaces it, so every tail call runs in constant space. Builders mark the
// stack height ("the floor"): taking a value from below it is an error.

const fs = require("fs")
const { parse } = require("./parser")

// ---------------------------------------------------------------------------
// Values: numbers, strings and booleans are JavaScript's; lists are arrays
// ---------------------------------------------------------------------------

class Tag {
    constructor(name) { this.name = name }
}
const tags = new Map()
const tag = name => {
    if (!tags.has(name)) tags.set(name, new Tag(name))
    return tags.get(name)
}

class Obj {
    constructor(tag, fields) {
        this.tag = tag          // a Tag or null
        this.fields = fields    // a Map, in key order
    }
}

// A function: a set of clauses, with the environment a literal closes over (null for top-level verbs)
class Fn {
    constructor(name, clauses, env, literal) {
        this.name = name
        this.clauses = clauses
        this.env = env
        this.literal = literal  // a function literal binds rec
        this.native = null      // { arity, impl }: the native clause, tried when no clause in Fun matches
        this.special = null     // "apply" for '.
    }
}

const EOF = tag("#eof")
const NONE = tag("#none")
const OUTSIDE = tag("#outside")

class FunError extends Error {}
class NoMatch extends Error {}

function equal(a, b) {
    if (a === b) return true
    if (Array.isArray(a) && Array.isArray(b))
        return a.length === b.length && a.every((x, i) => equal(x, b[i]))
    if (a instanceof Obj && b instanceof Obj) {
        if (a.tag !== b.tag || a.fields.size !== b.fields.size) return false
        for (const [k, v] of a.fields)
            if (!b.fields.has(k) || !equal(v, b.fields.get(k))) return false
        return true
    }
    return false
}

function format(v, top = true) {
    if (typeof v === "string") return top ? v : JSON.stringify(v)
    if (typeof v === "number" || typeof v === "boolean") return String(v)
    if (v instanceof Tag) return v.name
    if (Array.isArray(v)) return "[" + v.map(x => format(x, false)).join(" ") + "]"
    if (v instanceof Obj) {
        const parts = []
        if (v.tag) parts.push(v.tag.name)
        for (const [k, x] of v.fields) parts.push(`${k}=${format(x, false)}`)
        return "(" + parts.join(" ") + ")"
    }
    if (v instanceof Fn) return v.name ? "'" + v.name : "{...}"
    return String(v)
}

// ---------------------------------------------------------------------------
// Natives: the JavaScript side of the prelude's (#native lib= name=) clauses
// ---------------------------------------------------------------------------

const numbers = f => ([a, b]) => {
    if (typeof a !== "number" || typeof b !== "number") throw new NoMatch()
    return [f(a, b)]
}
const ordered = f => ([a, b]) => {
    if (!((typeof a === "number" && typeof b === "number") || (typeof a === "string" && typeof b === "string")))
        throw new NoMatch()
    return [f(a, b)]
}

function readLine() {
    const byte = Buffer.alloc(1)
    const bytes = []
    for (;;) {
        let n
        try {
            n = fs.readSync(0, byte, 0, 1, null)
        } catch (e) {
            if (e.code === "EAGAIN") continue
            if (e.code === "EOF") n = 0
            else throw e
        }
        if (n === 0) {
            if (bytes.length === 0) return EOF
            break
        }
        if (byte[0] === 10) break
        bytes.push(byte[0])
    }
    return Buffer.from(bytes).toString("utf8").replace(/\r$/, "")
}

const NATIVES = {
    "core.add": ([a, b]) => {
        if (typeof a === "number" && typeof b === "number") return [a + b]
        if (typeof a === "string" && typeof b === "string") return [a + b]
        throw new NoMatch()
    },
    "core.sub": numbers((a, b) => a - b),
    "core.mul": numbers((a, b) => a * b),
    "core.div": numbers((a, b) => a / b),
    "core.mod": numbers((a, b) => a % b),
    "core.lt": ordered((a, b) => a < b),
    "core.gt": ordered((a, b) => a > b),
    "core.le": ordered((a, b) => a <= b),
    "core.ge": ordered((a, b) => a >= b),
    "core.eq": ([a, b]) => [equal(a, b)],
    "core.ne": ([a, b]) => [!equal(a, b)],
    "core.toString": ([v]) => [format(v)],
    "core.nth": ([l, i]) => {
        if (!Array.isArray(l) || typeof i !== "number") throw new NoMatch()
        return [Number.isInteger(i) && i >= 0 && i < l.length ? l[i] : OUTSIDE]
    },
    "core.setAt": ([l, i, v]) => {
        if (!Array.isArray(l) || !Number.isInteger(i) || i < 0 || i >= l.length) throw new NoMatch()
        const copy = l.slice()
        copy[i] = v
        return [copy]
    },
    "core.toNumber": ([s]) => {
        if (typeof s !== "string") throw new NoMatch()
        return [/^\s*-?\d+(\.\d+)?\s*$/.test(s) ? Number(s) : NONE]
    },
    "io.show": ([v], vm) => {
        vm.write(format(v) + "\n")
        return []
    },
    "io.readLine": () => [readLine()],
}

// ---------------------------------------------------------------------------
// Environments: names bound by patterns, each a noun (pushes) or a verb (calls)
// ---------------------------------------------------------------------------

class Env {
    constructor(vars, parent) {
        this.vars = vars        // Map name -> { value, verb }
        this.parent = parent
    }
    lookup(name) {
        for (let e = this; e; e = e.parent) {
            const v = e.vars.get(name)
            if (v) return v
        }
        return null
    }
}

// ---------------------------------------------------------------------------
// Compiling patterns
// ---------------------------------------------------------------------------
// A pattern: { bind, verb, type, sub }
//   bind: the name it binds (null for _), verb: bound with ' (only matches functions)
//   type: a type node to match, sub: { k: "lit", value } | { k: "list", before, rest, after } | { k: "object", ... }

function literalValue(n) {
    switch (n.kind) {
        case "Number": return Number(n.text)
        case "String": return n.text.slice(1, -1)
        case "Bool": return n.text === "true"
        case "Tag": return tag(n.text)
    }
    return undefined
}

function fail(n, message) {
    throw new FunError(`line ${n.line}, column ${n.col}: ${message}`)
}

function compilePattern(item, names) {
    const p = { bind: null, verb: false, type: item.a || null, sub: null }
    if (item.text) {
        if (item.text.startsWith("'")) {
            p.bind = item.text.slice(1)
            p.verb = true
        } else if (item.text !== "_") {
            p.bind = item.text
        }
    }
    if (item.b) p.sub = compileSub(item.b, names)
    if (p.bind) names.push(p.bind)
    return p
}

function compileSub(v, names) {
    const lit = literalValue(v)
    if (lit !== undefined) return { k: "lit", value: lit }
    switch (v.kind) {
        case "Any":
            return null
        case "Name":                       // =name: binds the same value under another name
            names.push(v.text)
            return { k: "alias", name: v.text }
        case "List": {
            const sub = { k: "list", before: [], rest: null, after: [], hasRest: false }
            for (const kid of v.kids) {
                if (kid.kind === "Repeat") {
                    if (sub.hasRest) fail(kid, "a list pattern can have only one ...")
                    sub.hasRest = true
                    sub.rest = compilePattern(kid.a, names)
                } else {
                    (sub.hasRest ? sub.after : sub.before).push(compilePattern(kid, names))
                }
            }
            return sub
        }
        case "Object": {
            const sub = { k: "object", tag: null, fields: [], rest: null, hasRest: false }
            for (const kid of v.kids) {
                if (kid.kind === "Repeat") {
                    if (sub.hasRest) fail(kid, "an object pattern can have only one ...")
                    sub.hasRest = true
                    sub.rest = compilePattern(kid.a, names)
                } else if (!kid.text && kid.b && kid.b.kind === "Tag") {
                    sub.tag = tag(kid.b.text)
                } else if (kid.text && kid.text !== "_" && !kid.text.startsWith("'")) {
                    // (x): key x, bound to x; (x=p): bound to p; (x=0), (pos=(...)): the field must match
                    const p = { bind: kid.text, verb: false, type: kid.a || null, sub: null }
                    if (kid.b && kid.b.kind === "Name") p.bind = kid.b.text
                    else if (kid.b) {
                        p.bind = null
                        p.sub = compileSub(kid.b, names)
                    }
                    if (p.bind) names.push(p.bind)
                    if (sub.fields.some(f => f.key === kid.text)) fail(kid, `the key ${kid.text} appears twice`)
                    sub.fields.push({ key: kid.text, p })
                } else {
                    fail(kid, "an object pattern holds keys, a tag and one ...")
                }
            }
            return sub
        }
    }
    fail(v, "this kind of pattern isn't supported yet")
}

// ---------------------------------------------------------------------------
// Compiling bodies to instructions
// ---------------------------------------------------------------------------

function compileClause(patternItems, bodyKids, at) {
    const names = []
    const patterns = patternItems.map(item => compilePattern(item, names))
    const seen = new Set()
    let eqCount = 0                        // repeated names: each repetition is an equality, more specific
    for (const n of names) {
        if (seen.has(n)) eqCount++
        seen.add(n)
    }
    const code = []
    for (const kid of bodyKids) compileExpr(kid, code)
    return { arity: patterns.length, patterns, eqCount, bound: seen, code, line: at.line, col: at.col }
}

// The names a literal's clauses use and don't bind, nested literals included. rec is always the literal's own.
function freeNames(clauses) {
    const out = new Set()
    for (const c of clauses) {
        const add = name => { if (name !== "rec" && !c.bound.has(name)) out.add(name) }
        for (const i of c.code) {
            if (i.op === "word" || i.op === "qname") add(i.name)
            if (i.op === "closure") for (const name of i.clauses.free) add(name)
        }
    }
    return out
}

function compileFunction(n) {
    const clauses = n.kind === "Block"
        ? [compileClause([], n.kids, n)]
        : n.kids.map(c => compileClause(c.a.kids, c.b.kids, c))
    clauses.free = freeNames(clauses)
    return clauses
}

const ins = (op, n, extra = {}) => ({ op, line: n.line, col: n.col, ...extra })

function compileExpr(n, code) {
    const lit = literalValue(n)
    if (lit !== undefined) {
        code.push(ins("push", n, { value: lit }))
        return
    }
    switch (n.kind) {
        case "Name":
            code.push(n.text === "." ? ins("apply", n) : ins("word", n, { name: n.text }))
            return
        case "QName":
            code.push(ins("qname", n, { name: n.text.slice(1) }))
            return
        case "Access":
            code.push(ins("access", n, { key: n.text.slice(1) }))
            return
        case "Spread":
            code.push(ins("spread", n))
            return
        case "List":
            code.push(ins("mark", n))
            for (const kid of n.kids) compileExpr(kid, code)
            code.push(ins("list", n))
            return
        case "Object":
            compileObjectBuilder(n, code)
            return
        case "Func":
        case "Block":
            code.push(ins("closure", n, { clauses: compileFunction(n) }))
            return
        case "Typed":                       // :type=value: the type is a promise
            compileExpr(n.b, code)
            return
    }
    fail(n, "this can't be run yet")
}

// (tag  spreads...  key= code  name...  key= code ...)
// Before the first key: code that leaves the tag, and computed spreads (code then ...). Written keys win over
// spreads wherever they are, and between spreads the later one wins.
function compileObjectBuilder(n, code) {
    code.push(ins("obj_begin", n))
    let before = true
    const keys = new Set()
    for (const kid of n.kids) {
        if (kid.kind === "Field") {
            if (keys.has(kid.text)) fail(kid, `the key ${kid.text} appears twice`)
            keys.add(kid.text)
            if (before) code.push(ins("obj_tag", kid))
            before = false
            for (const k of kid.kids) compileExpr(k, code)
            code.push(ins("field", kid, { key: kid.text }))
        } else if (kid.kind === "Spread") {
            if (kid.a) code.push(ins("word", kid.a, { name: kid.a.text }))
            code.push(ins("obj_spread", kid))
        } else {
            compileExpr(kid, code)
        }
    }
    if (before) code.push(ins("obj_tag", n))
    code.push(ins("obj_end", n))
}

// ---------------------------------------------------------------------------
// Types at runtime: a matcher checks everything bounded by the type, without iterating over repetitions
// ---------------------------------------------------------------------------

function objectType(t) {
    if (t._compiled) return t._compiled
    const c = { tag: null, fields: [], hasRest: false }
    for (const kid of t.kids) {
        if (kid.kind === "Repeat") c.hasRest = true
        else if (!kid.text && kid.b && kid.b.kind === "Tag") c.tag = tag(kid.b.text)
        else if (kid.text) c.fields.push({ key: kid.text, type: kid.a })
    }
    return (t._compiled = c)
}

// ---------------------------------------------------------------------------
// Specificity: of the clauses that match, the most specific runs
// ---------------------------------------------------------------------------
// Comparisons give 1 (more specific), -1 (less), 0 (the same) or NaN (incomparable).

function combine(results) {
    let more = false, less = false
    for (const r of results) {
        if (Number.isNaN(r)) return NaN
        if (r > 0) more = true
        if (r < 0) less = true
    }
    if (more && less) return NaN
    return more ? 1 : less ? -1 : 0
}

const isLit = p => p.sub && p.sub.k === "lit"

function cmpPattern(p, q) {
    // A literal is a single value: more specific than anything else that matched it
    if (isLit(p) || isLit(q)) return isLit(p) && isLit(q) ? 0 : isLit(p) ? 1 : -1
    return combine([cmpSub(p.sub, q.sub), cmpType(p.type, q.type), p.verb === q.verb ? 0 : p.verb ? 1 : -1])
}

function cmpSub(a, b) {
    if (a && a.k === "alias") a = null
    if (b && b.k === "alias") b = null
    if (!a && !b) return 0
    if (!b) return 1
    if (!a) return -1
    if (a.k === "list" && b.k === "list") return cmpList(a, b)
    if (a.k === "object" && b.k === "object") return cmpObject(a, b)
    return NaN
}

function cmpList(a, b) {
    if (a.after.length || b.after.length) return NaN
    const fa = a.before.length, fb = b.before.length
    const results = []
    for (let i = 0; i < Math.min(fa, fb); i++) results.push(cmpPattern(a.before[i], b.before[i]))
    // Extra fixed items are more specific than the other's rest, unless that rest is typed and they aren't:
    // [x xs...] against [x:number...] is incomparable
    if (fa > fb) {
        results.push(1)
        for (let i = fb; i < fa; i++) if (b.hasRest) results.push(cmpPattern(a.before[i], b.rest))
    } else if (fa < fb) {
        results.push(-1)
        for (let i = fa; i < fb; i++) if (a.hasRest) results.push(cmpPattern(a.rest, b.before[i]))
    } else if (a.hasRest !== b.hasRest) {
        results.push(a.hasRest ? -1 : 1)      // [i] is more specific than [i is...]
    }
    if (a.hasRest && b.hasRest) results.push(cmpPattern(a.rest, b.rest))
    return combine(results)
}

function cmpObject(a, b) {
    const results = []
    if (a.tag !== b.tag) results.push(!b.tag ? 1 : !a.tag ? -1 : NaN)
    const bKeys = new Map(b.fields.map(f => [f.key, f.p]))
    const aKeys = new Set(a.fields.map(f => f.key))
    for (const f of a.fields) results.push(bKeys.has(f.key) ? cmpPattern(f.p, bKeys.get(f.key)) : 1)
    for (const f of b.fields) if (!aKeys.has(f.key)) results.push(-1)
    if (a.hasRest !== b.hasRest) results.push(a.hasRest ? -1 : 1)
    return combine(results)
}

function typeText(t) {
    return JSON.stringify(t, (k, v) => (k === "line" || k === "col" || k === "_compiled" ? undefined : v))
}

function cmpType(a, b) {
    if (!a && !b) return 0
    if (!b) return 1
    if (!a) return -1
    if (typeText(a) === typeText(b)) return 0
    if (b.kind === "TUnion" && b.kids.some(k => typeText(k) === typeText(a))) return 1
    if (a.kind === "TUnion" && a.kids.some(k => typeText(k) === typeText(b))) return -1
    return NaN
}

function cmpClause(a, b) {
    if (a.arity !== b.arity) return NaN
    const results = a.patterns.map((p, i) => cmpPattern(p, b.patterns[i]))
    results.push(Math.sign(a.eqCount - b.eqCount))
    return combine(results)
}

// ---------------------------------------------------------------------------
// Indexing clauses by their literals
// ---------------------------------------------------------------------------
// For a function whose clauses all take the same number of inputs, the index picks the input where most clauses
// have a literal, and groups the clauses by it. Each group keeps, in their original order, the clauses with that
// literal and those with no literal there. Literals are numbers, strings, booleans and tags: equal ones are ===,
// so they work as Map keys (tags are interned).

const isIndexKey = v => typeof v === "number" || typeof v === "string" || typeof v === "boolean" || v instanceof Tag

function buildIndex(clauses) {
    if (clauses.length < 2) return null
    const arity = clauses[0].arity
    if (arity === 0 || clauses.some(c => c.arity !== arity)) return null
    let position = -1, most = 0
    for (let p = 0; p < arity; p++) {
        const count = clauses.filter(c => isLit(c.patterns[p])).length
        if (count > most) {
            most = count
            position = p
        }
    }
    if (most === 0) return null
    const generic = clauses.filter(c => !isLit(c.patterns[position]))
    const buckets = new Map()
    for (const c of clauses) {
        if (!isLit(c.patterns[position])) continue
        const key = c.patterns[position].sub.value
        if (!buckets.has(key)) buckets.set(key, clauses.filter(d => !isLit(d.patterns[position]) || d.patterns[position].sub.value === key))
    }
    return { arity, position, buckets, generic }
}

// ---------------------------------------------------------------------------
// The VM
// ---------------------------------------------------------------------------

class VM {
    constructor({ write } = {}) {
        this.write = write || (s => fs.writeSync(1, s))
        this.globals = new Map()
        this.aliases = new Map()
        this.accessors = new Map()
        this.stack = []
        this.floor = 0
        this.marks = []
        this.builders = []
        this.frames = []
        this.applyFn = new Fn(".", [], null, false)
        this.applyFn.special = "apply"
    }

    verb(name) {
        if (!this.globals.has(name)) this.globals.set(name, new Fn(name, [], null, false))
        return this.globals.get(name)
    }

    // --- Loading ---------------------------------------------------------------

    load(src) {
        for (const def of parse(src).kids) {
            if (def.kind === "Clause") this.loadClause(def)
            else this.loadDecl(def)
        }
    }

    // inputs... name => body ;
    loadClause(def) {
        const items = def.a.kids
        const nameItem = items[items.length - 1]
        if (!nameItem.text || nameItem.text === "_" || nameItem.b)
            fail(nameItem, "a definition ends with the name it defines")
        const fn = this.verb(nameItem.text)
        fn.clauses.push(compileClause(items.slice(0, -1), def.b.kids, def))
        fn.clauses.index = undefined
    }

    loadDecl(def) {
        const items = def.a.kids
        if (items.length !== 1) return              // a head without a body: a promise
        const item = items[0]
        if (item.text && item.text.startsWith("'")) {
            const fn = this.verb(item.text.slice(1))
            if (!item.b) return                     // 'f : type ; a promise
            switch (item.b.kind) {
                case "Func":
                    for (const c of item.b.kids) fn.clauses.push(compileClause(c.a.kids, c.b.kids, c))
                    fn.clauses.index = undefined
                    return
                case "Block":
                    fn.clauses.push(compileClause([], item.b.kids, item.b))
                    fn.clauses.index = undefined
                    return
                case "Object":
                    fn.native = this.nativeClause(item)
                    return
            }
            fail(item.b, `'${fn.name} = needs a function literal or a native clause`)
        }
        if (item.text && item.a && item.a.kind === "TName" && item.a.text === "type" && item.b) {
            this.aliases.set(item.text, item.b)     // name:type = T ;
        }
        // anything else, like pi:number ; is a promise
    }

    // 'f : {ins => outs} = (#native lib="..." name="...") ;
    nativeClause(item) {
        const o = item.b
        const field = key => {
            const f = o.kids.find(k => k.text === key)
            return f && f.b ? literalValue(f.b) : undefined
        }
        const isNative = o.kids.some(k => !k.text && k.b && k.b.kind === "Tag" && k.b.text === "#native")
        if (!isNative) fail(o, "a clause given as an object must be (#native lib= name=)")
        if (!item.a || item.a.kind !== "TFunc") fail(item, "a native clause needs a signature, {inputs => results}")
        const key = `${field("lib")}.${field("name")}`
        const impl = NATIVES[key]
        if (!impl) fail(o, `there's no native ${key}`)
        return { arity: item.a.a.kids.length, impl }
    }

    // --- Running ---------------------------------------------------------------

    run(name = "main") {
        const fn = this.globals.get(name)
        if (!fn) throw new FunError(`there's no ${name} to run`)
        this.invoke(fn, { line: 1, col: 1 })
        this.execute()
    }

    error(at, message) {
        throw new FunError(`line ${at.line}, column ${at.col}: Runtime error: ${message}`)
    }

    pop(at) {
        if (this.stack.length <= this.floor) {
            this.error(at, this.stack.length ? "this takes a value from below the builder's mark" : "the stack is empty")
        }
        return this.stack.pop()
    }

    describeTop(n) {
        const values = this.stack.slice(Math.max(this.floor, this.stack.length - n))
        return values.length ? values.map(v => format(v, false)).join(" ") : "an empty stack"
    }

    // Calls fn on the stack: the most specific clause that matches runs; the native clause, if no other matches
    invoke(fn, at) {
        if (fn.special === "apply") {
            const f = this.pop(at)
            if (!(f instanceof Fn)) this.error(at, `. needs a function on top, found ${format(f, false)}`)
            return this.invoke(f, at)
        }
        const st = this.stack
        const available = st.length - this.floor
        let best = null, bestBindings = null, others = null
        for (const c of this.candidates(fn.clauses, available)) {
            if (c.arity > available) continue
            const b = this.matchClause(c, st.length - c.arity)
            if (!b) continue
            if (!best) {
                best = c
                bestBindings = b
            } else {
                (others || (others = [{ c: best, b: bestBindings }])).push({ c, b })
            }
        }
        // Only needed for errors: the most inputs a clause takes, and whether one would reach below the mark
        let maxArity = 0, belowMark = false
        if (others || !best) {
            for (const c of fn.clauses) {
                maxArity = Math.max(maxArity, c.arity)
                if (c.arity > available && c.arity <= st.length) belowMark = true
            }
        }
        if (others) {
            const winners = others.filter(m => others.every(o => o === m || cmpClause(m.c, o.c) === 1))
            if (winners.length !== 1) {
                const where = others.map(m => `line ${m.c.line}`).join(", ")
                this.error(at, `${fn.name || "the function"} is ambiguous for ${this.describeTop(maxArity)}: the clauses at ${where} all match`)
            }
            best = winners[0].c
            bestBindings = winners[0].b
        }
        if (!best) {
            if (fn.native && fn.native.arity <= available) return this.callNative(fn, at)
            if (fn.native) maxArity = Math.max(maxArity, fn.native.arity)
            if (belowMark || (fn.native && fn.native.arity <= st.length))
                this.error(at, `${fn.name || "the function"} takes values from below the builder's mark`)
            if (!fn.clauses.length && !fn.native) this.error(at, `${fn.name} has no clauses`)
            this.error(at, `no clause of ${fn.name || "the function"} matches ${this.describeTop(maxArity)}`)
        }
        st.length -= best.arity
        const env = new Env(bestBindings, fn.env)
        if (fn.literal) env.vars.set("rec", { value: fn, verb: true })
        // A tail call: the caller has nothing left to do, so its frame goes
        const caller = this.frames[this.frames.length - 1]
        if (caller && caller.ip >= caller.code.length) this.frames.pop()
        this.frames.push({ code: best.code, ip: 0, env })
    }

    // The clauses worth trying: with an index, those whose literal at the indexed input is the value there,
    // and those with no literal there. The others can't match, so the result is the same as trying them all.
    candidates(clauses, available) {
        if (clauses.index === undefined) clauses.index = buildIndex(clauses)
        const index = clauses.index
        if (!index || index.arity > available) return clauses
        const v = this.stack[this.stack.length - index.arity + index.position]
        return (isIndexKey(v) && index.buckets.get(v)) || index.generic
    }

    callNative(fn, at) {
        const { arity, impl } = fn.native
        const args = this.stack.slice(this.stack.length - arity)
        let results
        try {
            results = impl(args, this)
        } catch (e) {
            if (e instanceof NoMatch) this.error(at, `no clause of ${fn.name} matches ${this.describeTop(arity)}`)
            throw e
        }
        this.stack.length -= arity
        for (const r of results) this.stack.push(r)
    }

    matchClause(c, base) {
        const b = new Map()
        for (let i = 0; i < c.arity; i++)
            if (!this.match(c.patterns[i], this.stack[base + i], b)) return null
        return b
    }

    match(p, v, b) {
        if (p.verb && !(v instanceof Fn)) return false
        if (p.type && !this.matchType(p.type, v, 0)) return false
        if (p.sub && !this.matchSub(p.sub, v, b)) return false
        return this.bind(p.bind, p.verb, v, b)
    }

    // A name seen before in the same clause means the same value
    bind(name, verb, v, b) {
        if (!name) return true
        const seen = b.get(name)
        if (seen) return equal(seen.value, v)
        b.set(name, { value: v, verb })
        return true
    }

    matchSub(s, v, b) {
        switch (s.k) {
            case "lit":
                return equal(s.value, v)
            case "alias":
                return this.bind(s.name, false, v, b)
            case "list": {
                if (!Array.isArray(v)) return false
                const fixed = s.before.length + s.after.length
                if (s.hasRest ? v.length < fixed : v.length !== fixed) return false
                for (let i = 0; i < s.before.length; i++) if (!this.match(s.before[i], v[i], b)) return false
                const tail = v.length - s.after.length
                for (let i = 0; i < s.after.length; i++) if (!this.match(s.after[i], v[tail + i], b)) return false
                // The type of a repeated item is a promise: at runtime, matchers don't iterate over repetitions
                return !s.hasRest || this.bind(s.rest.bind, false, v.slice(s.before.length, tail), b)
            }
            case "object": {
                if (!(v instanceof Obj)) return false
                if (s.tag ? v.tag !== s.tag : v.tag && !s.hasRest) return false
                for (const f of s.fields) {
                    if (!v.fields.has(f.key) || !this.match(f.p, v.fields.get(f.key), b)) return false
                }
                if (!s.hasRest) return v.fields.size === s.fields.length
                const rest = new Map(v.fields)
                for (const f of s.fields) rest.delete(f.key)
                return this.bind(s.rest.bind, false, new Obj(s.tag ? null : v.tag, rest), b)
            }
        }
        return false
    }

    matchType(t, v, depth) {
        switch (t.kind) {
            case "TName":
                switch (t.text) {
                    case "number": return typeof v === "number"
                    case "string": return typeof v === "string"
                    case "boolean": return typeof v === "boolean"
                    case "_": case "type": return true
                }
                if (this.aliases.has(t.text))     // a recursive alias is checked one level deep
                    return depth > 0 || this.matchType(this.aliases.get(t.text), v, depth + 1)
                return true                       // a type variable: it only exists before running
            case "TLiteral":
                return equal(literalValue(t.a), v)
            case "TUnion":
                return t.kids.some(k => this.matchType(k, v, depth))
            case "TList": {
                if (!Array.isArray(v)) return false
                const r = t.kids.findIndex(k => k.kind === "Repeat")
                if (r < 0) return v.length === t.kids.length && t.kids.every((k, i) => this.matchType(k, v[i], depth))
                const after = t.kids.length - r - 1
                if (v.length < t.kids.length - 1) return false
                for (let i = 0; i < r; i++) if (!this.matchType(t.kids[i], v[i], depth)) return false
                for (let i = 0; i < after; i++)
                    if (!this.matchType(t.kids[r + 1 + i], v[v.length - after + i], depth)) return false
                return true
            }
            case "TObject": {
                if (!(v instanceof Obj)) return false
                const o = objectType(t)
                if (o.tag ? v.tag !== o.tag : v.tag && !o.hasRest) return false
                for (const f of o.fields) {
                    if (!v.fields.has(f.key)) return false
                    if (f.type && !this.matchType(f.type, v.fields.get(f.key), depth)) return false
                }
                return o.hasRest || v.fields.size === o.fields.length
            }
            case "TFunc":
                return v instanceof Fn
        }
        return false
    }

    accessor(key) {
        if (!this.accessors.has(key)) {
            const fn = new Fn("." + key, [], null, false)
            fn.native = { arity: 1, impl: ([o], vm) => [vm.field(o, key, vm.current)] }
            this.accessors.set(key, fn)
        }
        return this.accessors.get(key)
    }

    field(o, key, at) {
        if (!(o instanceof Obj)) this.error(at, `.${key} needs an object, found ${format(o, false)}`)
        if (!o.fields.has(key)) this.error(at, `${format(o, false)} has no ${key}`)
        return o.fields.get(key)
    }

    execute() {
        const frames = this.frames, st = this.stack
        while (frames.length) {
            const f = frames[frames.length - 1]
            if (f.ip >= f.code.length) {
                frames.pop()
                continue
            }
            const i = f.code[f.ip++]
            this.current = i
            switch (i.op) {
                case "push":
                    st.push(i.value)
                    break
                case "word": {
                    const local = f.env && f.env.lookup(i.name)
                    if (local) {
                        if (local.verb) this.invoke(local.value, i)
                        else st.push(local.value)
                    } else {
                        const fn = this.globals.get(i.name)
                        if (!fn) this.error(i, `unknown word ${i.name}`)
                        this.invoke(fn, i)
                    }
                    break
                }
                case "qname": {
                    if (i.name === ".") {
                        st.push(this.applyFn)
                    } else if (i.name.startsWith(".")) {
                        st.push(this.accessor(i.name.slice(1)))
                    } else {
                        const local = f.env && f.env.lookup(i.name)
                        if (local && !local.verb) this.error(i, `'${i.name}: ${i.name} is a value, not a verb`)
                        const fn = local ? local.value : this.globals.get(i.name)
                        if (!fn) this.error(i, `unknown word ${i.name}`)
                        st.push(fn)
                    }
                    break
                }
                case "apply": {
                    const fn = this.pop(i)
                    if (!(fn instanceof Fn)) this.error(i, `. needs a function on top, found ${format(fn, false)}`)
                    this.invoke(fn, i)
                    break
                }
                case "access":
                    st.push(this.field(this.pop(i), i.key, i))
                    break
                case "spread": {
                    const v = this.pop(i)
                    if (Array.isArray(v)) {
                        for (const x of v) st.push(x)
                    } else if (v instanceof Obj) {
                        this.error(i, "an object can only be spread in an object builder")
                    } else {
                        this.error(i, `... needs a list, found ${format(v, false)}`)
                    }
                    break
                }
                case "mark":
                    this.marks.push(this.floor)
                    this.floor = st.length
                    break
                case "list": {
                    const items = st.splice(this.floor)
                    this.floor = this.marks.pop()
                    st.push(items)
                    break
                }
                case "obj_begin":
                    this.marks.push(this.floor)
                    this.floor = st.length
                    this.builders.push({ tag: null, spreadTag: null, spread: new Map(), fields: new Map() })
                    break
                case "obj_spread": {
                    const v = this.pop(i)
                    if (!(v instanceof Obj)) this.error(i, `only objects can be spread here, found ${format(v, false)}`)
                    const b = this.builders[this.builders.length - 1]
                    for (const [k, x] of v.fields) b.spread.set(k, x)
                    if (v.tag) b.spreadTag = v.tag
                    break
                }
                case "obj_tag": {                   // what's left before the first key: the tag
                    const b = this.builders[this.builders.length - 1]
                    for (const v of st.splice(this.floor)) {
                        if (!(v instanceof Tag)) this.error(i, `before the first key, an object builder takes a tag or spreads, found ${format(v, false)}`)
                        if (b.tag) this.error(i, "an object has at most one tag")
                        b.tag = v
                    }
                    break
                }
                case "field": {
                    const left = st.length - this.floor
                    if (left !== 1) this.error(i, `${i.key}= must leave one value, it left ${left}`)
                    this.builders[this.builders.length - 1].fields.set(i.key, st.pop())
                    break
                }
                case "obj_end": {
                    const b = this.builders.pop()
                    const fields = new Map(b.spread)
                    for (const [k, x] of b.fields) fields.set(k, x)
                    this.floor = this.marks.pop()
                    st.push(new Obj(b.tag || b.spreadTag, fields))
                    break
                }
                case "closure": {
                    // A literal that uses none of the names bound around it needs no Env: it doesn't keep the
                    // caller's alive. The Envs around an instruction always bind the same names, so the answer is
                    // worked out once.
                    if (i.captures === undefined)
                        i.captures = !!f.env && [...i.clauses.free].some(name => f.env.lookup(name))
                    st.push(new Fn(null, i.clauses, i.captures ? f.env : null, true))
                    break
                }
                default:
                    throw new Error("unknown instruction " + i.op)
            }
        }
    }
}

const PRELUDE = fs.readFileSync(require("path").join(__dirname, "prelude.fun"), "utf8")

// Loads the prelude and a program, then runs main
function runProgram(src, options = {}) {
    const vm = new VM(options)
    vm.load(PRELUDE)
    vm.load(src)
    vm.run()
    return vm
}

module.exports = { VM, runProgram, FunError, format }
