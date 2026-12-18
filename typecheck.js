// Checks before running: each definition body is simulated with types instead of values,
// and errors that are certain are reported with their position.
//
// What is known:
//   - literals have their type, [...] is a list, {...} an object, 'name a function
//   - pattern variables have the type their pattern gives: n@number makes n a number, [x xs...] makes xs a list, {a:1} makes a a number
//     (and, for a declared function, the type its declaration gives)
//   - operators and show follow rules.js, the same rules the runtime checks use
//   - a call to a declared function takes the values its declaration says, and leaves its results
//   - "main" starts with an empty stack (unless something else calls it)
//   - a definition with an effect (its own "-> results", or its function's declaration) starts with an empty stack:
//     it can only use its inputs, and what it leaves must be its results
// What is not known, so the simulation forgets the stack and goes on:
//   - what a call to an undeclared user function leaves, and what "." runs
//   - inside a quotation, what a variable whose value may be code does
// Unknown types are never an error: only errors that would certainly happen when the code runs are reported.

const {rules, typesAccepted, resultType: ruleResultType} = require('./rules')
const {formatItem, typeName, joinAnd, countValues, formatPatterns, formatSignature} = require('./format')
const {astGetFunction, astGetDeclaration, position, typeNames, isTypeName, patternAccepts} = require('./ast')

const knownTypes = ["number", "string", "bool", "list", "object", "function", "operator"]

// Type a pattern guarantees for the value it matches, or null (variables and "_" match anything).
// The type name "function" also matches operators: its type is "function", which fits both.
const patternType = pattern =>
    pattern.type == "typed" ? typeNames[pattern.data][0] :
    knownTypes.includes(pattern.type) ? pattern.type : null

// The type of a result (-> ...): a type name, the type a name stands for (or null), a list, an object,
// or something callable ([a -> b], a list or a function: not known which)
const resultType = (result, typeOfName) => {
    switch (result.type) {
        case "typed":    return typeNames[result.data][0] ?? null
        case "variable": return typeOfName(result.data) ?? null
        case "list":     return "list"
        case "object":   return "object"
    }
    return null
}

const isVoid = pattern => pattern.type == "typed" && pattern.data == "void"

// Does a value of type "actual" fit where type "expected" is required?
const fits = (expected, actual) => expected == actual || (expected == "function" && actual == "operator")

// Types of the variables a definition's patterns bind
function bindPatterns(patterns, vars, parentType = null) {
    for (const pattern of patterns) {
        // p... : each name p binds holds all the values it matched, in a list (or object) like the parent
        if (pattern.type == "repeat") {
            const inner = pattern.data
            if (inner.type == "variable")
                vars[inner.data] = parentType
            if (inner.bind)
                vars[inner.bind] = parentType
            continue
        }
        // Object keys ({a:1}) and name@ (l@[...], n@number): the name has the type of what it matches
        if ("name" in pattern && pattern.name != "_" && !isTypeName(pattern.name))
            vars[pattern.name] = patternType(pattern)
        if (pattern.bind)
            vars[pattern.bind] = patternType(pattern)
        if (pattern.type == "variable")
            vars[pattern.data] = null
        if (pattern.type == "list" || pattern.type == "object")
            bindPatterns(pattern.data, vars, pattern.type)
    }
    return vars
}

const article = type => /^[aeiou]/.test(typeName(type)) ? "an" : "a"

// How a value is described in messages: its source when known ("a = " (string), xs (list)), or its type
const describe = item =>
    item.desc ? (item.type ? `${item.desc} (${typeName(item.type)})` : item.desc) :
    item.type ? `${article(item.type)} ${typeName(item.type)}` : "a value"

// The stack while simulating: known items on top of either nothing (closed) or unknown values (open)
class TypeStack {
    // "inputsOnly": the stack of a definition with an effect, which can only use its inputs
    constructor(closed = false, inputsOnly = false) {
        this.items = []
        this.closed = closed
        this.inputsOnly = inputsOnly
    }
    // Why there are no more values, for messages
    get empty() {
        const has = this.items.length == 0 ? "the stack is empty" : `the stack has ${countValues(this.items.length)}`
        return this.inputsOnly ? `${has} (a definition with an effect can only use its inputs)` : has
    }
    push(type, desc = null) {
        this.items.push({type, desc})
    }
    // Takes n items, deepest first; values below the known ones are unknown
    take(n) {
        const known = this.items.splice(Math.max(0, this.items.length - n))
        const unknown = Array.from({length: n - known.length}, () => ({type: null, desc: null}))
        return unknown.concat(known)
    }
    // After code whose effect is not known, nothing is known about the stack
    forget() {
        this.items = []
        this.closed = false
    }
}

function checkTypes(ast) {
    const errors = []
    const error = (node, message) => errors.push(`${position(node)}${message}`)

    const isInternal = name => ast.internals.includes(name)

    // An operator or internal function, following rules.js
    function applyRule(name, node, stack) {
        const rule = rules[name]
        if (stack.closed && stack.items.length < rule.inputs) {
            error(node, `${name} needs ${countValues(rule.inputs)}, but ${stack.empty}`)
            return stack.forget()
        }
        const inputs = stack.take(rule.inputs)
        const types = inputs.map(input => input.type)
        if (!typesAccepted(rule, types)) {
            error(node, `Type error: ${name} needs ${rule.expected}, got ${joinAnd(inputs.map(describe))}`)
            return stack.forget()
        }
        if (rule.result == "unknown")
            return stack.forget()
        if (rule.result != null)
            stack.push(ruleResultType(rule, types))
    }

    // Could a definition's patterns match the stack, as far as it is known?
    function canMatch(patterns, stack) {
        const items = stack.items
        for (let i = 0; i < patterns.length; i++) {
            const index = items.length - patterns.length + i
            if (index < 0) {
                if (stack.closed)
                    return false
                continue
            }
            const accepts = patternAccepts(patterns[i])
            const actual = items[index].type
            if (accepts && actual && !accepts.includes(actual))
                return false
        }
        return true
    }

    // A call to a declared function: it takes the values its declaration says (with the types it says),
    // and leaves its results. A name used twice in the inputs, as in "a a eq", needs the same type both times.
    function callDeclared(decl, node, stack) {
        const n = decl.patterns.length
        if (stack.closed && stack.items.length < n) {
            error(node, `${decl.name} needs ${countValues(n)}, but ${stack.empty}`)
            return stack.forget()
        }
        const inputs = stack.take(n)
        const bound = {}
        let fits = true
        decl.patterns.forEach((pattern, i) => {
            const actual = inputs[i].type
            const accepts = patternAccepts(pattern)
            if (accepts && actual && !accepts.includes(actual))
                fits = false
            if (pattern.type == "variable" && actual) {
                if (bound[pattern.data] && bound[pattern.data] != actual)
                    fits = false
                bound[pattern.data] = actual
            }
        })
        if (!fits) {
            error(node, `Type error: ${decl.name} is declared as "${formatSignature(decl)}", got ${joinAnd(inputs.map(describe))}`)
            return stack.forget()
        }
        for (const result of decl.results)
            if (!isVoid(result))
                stack.push(resultType(result, name => bound[name]))
    }

    // A call to a user function: it must be able to match; what it leaves is not known
    function call(name, node, stack) {
        const decl = astGetDeclaration(ast, name)
        if (decl)
            return callDeclared(decl, node, stack)

        const defs = astGetFunction(ast, name)
        if (!defs.some(fn => canMatch(fn.patterns, stack))) {
            const most = Math.max(...defs.map(fn => fn.patterns.length))
            const shown = stack.items.slice(-most)
            const what = shown.length > 0 ? joinAnd(shown.map(describe)) : "an empty stack"
            error(node, `No stack match for function "${name}", called with ${what}`)
        }
        stack.forget()
    }

    // Simulates code: a definition body, or the contents of a quotation
    function simulate(exprs, stack, vars, inQuotation) {
        for (const expr of exprs) {
            switch (expr.type) {
                case "number":
                case "string":
                case "bool":
                    stack.push(expr.type, formatItem(expr))
                    break
                case "list":
                    // A quotation runs later, on a stack that is not known
                    simulate(expr.data, new TypeStack(), vars, true)
                    stack.push("list", formatItem(expr))
                    break
                case "object":
                    for (const field of expr.data)
                        if (field.type == "list")
                            simulate(field.data, new TypeStack(), vars, true)
                    stack.push("object", formatItem(expr))
                    break
                case "funcref":
                    stack.push("function", formatItem(expr))
                    break
                case "variable": {
                    const type = vars[expr.data] ?? null
                    // Inside a quotation a variable's value is used as code: a function or operator runs
                    if (inQuotation && (type == null || type == "function" || type == "operator"))
                        stack.forget()
                    else
                        stack.push(type, expr.data)
                    break
                }
                case "operator":
                    applyRule(expr.data, expr, stack)
                    break
                case "function":
                    if (isInternal(expr.data))
                        applyRule(expr.data, expr, stack)
                    else
                        call(expr.data, expr, stack)
                    break
            }
        }
    }

    // "main" starts with an empty stack, unless the program also calls it from somewhere else
    const callsMain = exprs => exprs.some(expr =>
        ((expr.type == "function" || expr.type == "funcref") && expr.data == "main") ||
        ((expr.type == "list" || expr.type == "object") && callsMain(expr.data)))
    const mainStartsEmpty = !ast.fns.some(fn => callsMain(fn.body))

    // What a definition leaves must be its results: as many as they are (when that is known), with their types
    function checkResults(fn, stack, results, from, typeOfName) {
        const expected = results.filter(result => !isVoid(result))
        const left = stack.items
        const wrongCount = stack.closed ? left.length != expected.length : left.length > expected.length
        const offset = expected.length - left.length
        const wrongType = !wrongCount && left.some((item, i) => {
            const type = resultType(expected[offset + i], typeOfName)
            return type && item.type && !fits(type, item.type)
        })
        if (wrongCount || wrongType) {
            const should = expected.length > 0 ? formatPatterns(expected) : "void"
            const leaves = left.length > 0 ? joinAnd(left.map(describe)) : "nothing"
            const unknown = stack.closed ? "" : " on top of values that are not known"
            error(fn, `Function "${fn.name}" should leave ${should}, as ${from} says, but this definition leaves ${leaves}${unknown}`)
        }
    }

    for (const fn of ast.fns) {
        const vars = bindPatterns(fn.patterns, {})
        const decl = astGetDeclaration(ast, fn.name)

        // A variable with no type of its own takes the type the declaration gives its input
        if (decl)
            decl.patterns.forEach((declared, i) => {
                const pattern = fn.patterns[i]
                const name = pattern && (pattern.type == "variable" ? pattern.data : pattern.bind)
                if (name && vars[name] == null)
                    vars[name] = resultType(declared, () => null)
            })

        const hasEffect = fn.results || decl
        const closed = hasEffect || (fn.name == "main" && fn.patterns.length == 0 && mainStartsEmpty)
        const stack = new TypeStack(closed, Boolean(hasEffect))
        simulate(fn.body, stack, vars, false)

        // Names in the definition's own results are its variables; in a declaration, they are types not known here
        if (fn.results)
            checkResults(fn, stack, fn.results, `its "-> ${formatPatterns(fn.results)}"`, name => vars[name])
        if (decl)
            checkResults(fn, stack, decl.results, `its declaration "${formatSignature(decl)}"`, () => null)
    }

    for (const message of errors)
        console.log(message)

    return errors.length == 0
}

module.exports = {
    checkTypes
}
